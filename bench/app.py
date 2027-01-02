"""Application API. Keep bench evidence private and separate from source control."""
from contextlib import nullcontext
import csv
from dataclasses import dataclass
from datetime import datetime, timezone
import json
from pathlib import Path
import re
from threading import Event
from uuid import uuid4

from .acc import analyze_acc
from .engine import Failure, Runner
from .protocol import BITRATE, MASK_HELP, MASK_MODES, SCENARIOS, STARTUP_SECONDS, STOCK_MASK, Interrupted
from .report import render, render_acc
from .simulator import Simulator
from .usb import channels, discover, open_pair


def _check_mask(mask):
    if type(mask) is not int or mask not in MASK_MODES:
        raise ValueError(f"Supported masks are {MASK_HELP}.")
    return mask


def parse_mask(text):
    if not re.fullmatch(r"(?:0[xX])?[0-9a-fA-F]{1,4}", text):
        raise ValueError("Enter the expected mask in hexadecimal.")
    return _check_mask(int(text, 16))


@dataclass(frozen=True)
class Config:
    mode: str = "simulate"
    backend: str = "slcan"
    a: str = ""
    b: str = ""
    confirmed: bool = False
    scenario: str = "pass"
    expected_revision: str = ""
    expected_mask: int = STOCK_MASK

    def __post_init__(self):
        _check_mask(self.expected_mask)
        if self.mode == "simulate":
            if self.scenario not in SCENARIOS:
                raise ValueError("Unknown simulation scenario.")
            return
        if self.mode not in ("calibrate", "run") or self.scenario != "pass":
            raise ValueError("Only simulation supports injected faults.")
        if self.confirmed is not True:
            raise ValueError("Verify the isolated, disconnected bench before using USB.")
        channels(self.backend, self.a, self.b)
        if self.mode == "run":
            if not re.fullmatch(r"[0-9a-fA-F]{8}", self.expected_revision):
                raise ValueError("Enter the first eight hexadecimal digits of the installed build commit.")


def _destination(base, started):
    base = Path(base) if base is not None else Path.home() / "CANFilter-Private" / "bench" / "runs"
    base = base.resolve()
    if any((path / ".git").exists() for path in (base, *base.parents)):
        raise ValueError("Reports must stay outside any Git worktree.")
    folder = base / (started.strftime("%Y%m%dT%H%M%SZ-") + uuid4().hex[:8])
    folder.mkdir(parents=True, exist_ok=False)
    return folder


def _powered_test(runner, power, trace):
    """Keep both ACK peers open from the first prompt through explicit power-off."""
    runner.check_stop()
    state = runner.result["power"]
    on, off = Event(), Event()
    completed = False
    try:
        power("on", "Both adapters are open. Switch on the verified filter supply. "
              "Confirm when the board is powered and stable.", on)
        while not on.wait(0.05):
            runner.check_stop()
        state["on_confirmed"] = True
        runner.check_stop()
        runner.execute()
        trace.flush()
        completed = True
    finally:
        # The board can still send periodic status, even after a failed diagnostic.
        # Stop and window close never confirm power removal. Keep reading without
        # sending until the operator confirms, including after a USB/trace fault.
        status = "Checks complete." if completed else "Test interrupted."
        power("off", status + " Switch off the filter supply and verify power "
              "is removed. Keep both CANables connected until you confirm.", off)
        runner.stage = "Power off"
        try:
            while not off.wait(0.001):
                runner.listen(0.02, shutdown=True)
        except (Exception, KeyboardInterrupt):
            state["monitor_interrupted"] = True
            if completed:  # Preserve an earlier test failure if shutdown also fails.
                raise
        finally:
            # A broken read cannot safely be retried, but the remaining peer
            # still needs to stay open. Do not use the cancellation event here.
            off.wait()
            state["off_confirmed"] = True


def run(config, stop=None, progress=None, output=None, power=None):
    """For live tests power(phase, message, event) requests operator confirmation."""
    if config.mode == "run" and not callable(power):
        raise ValueError("A filter test requires interactive power confirmation.")
    started = datetime.now(timezone.utc)
    folder = _destination(output, started)
    simulated = config.mode == "simulate"
    stop = Event() if stop is None else stop
    result = dict(mode=config.mode, started_utc=started.isoformat(), bitrate=BITRATE,
                  backend="simulation" if simulated else config.backend,
                  scenario=config.scenario if simulated else "", cases=[], snapshots=[],
                  counts=dict(echo=0, status=0, error=0, other=0))
    if config.mode == "run":
        result["power"] = dict(on_confirmed=False, off_confirmed=False, monitor_interrupted=False)
    if config.mode != "calibrate":
        result["startup"] = dict(expected_revision="00000000" if simulated else config.expected_revision.lower(),
                                 expected_mask=config.expected_mask,
                                 required_s=STARTUP_SECONDS, elapsed_s=0,
                                 verdict="INCONCLUSIVE", detail="")
    verdict = "INCONCLUSIVE"
    observed_failure = None
    with (folder / "frames.csv").open("x", encoding="utf-8", newline="") as trace:
        writer = csv.writer(trace)
        writer.writerow(["elapsed_us", "stage", "port", "event", "can_id", "dlc", "data_hex",
                         "extended", "remote", "fd", "error", "echo"])
        trace.flush()
        try:
            if stop.is_set():
                raise Interrupted("Stopped before the run started.")
            connection = (nullcontext(Simulator(config.scenario, mask=config.expected_mask)) if simulated else
                          open_pair(config.backend, config.a, config.b, stop))
            with connection as link:
                runner = Runner(link, result, writer, stop, progress)
                try:
                    if config.mode == "run":
                        _powered_test(runner, power, trace)
                    else:
                        runner.execute()
                except Failure as exc:
                    # USB shutdown may raise another exception during __exit__.
                    observed_failure = str(exc)
                    raise
            if stop.is_set():
                raise Interrupted("Stopped before the run finished.")
            verdict = "PASS"
            reason = {"simulate": "Simulation passed. No hardware was tested.",
                      "calibrate": "Both directions matched on the calibration cable.",
                      "run": "Startup and all three forwarding checks passed. Power-off confirmed."}[config.mode]
        except Failure as exc:
            verdict, reason = "FAIL", str(exc)
        except Interrupted as exc:
            reason = str(exc)
        except ImportError:
            reason = "Missing driver package. Install bench/requirements.txt in the bench environment."
        except KeyboardInterrupt:
            reason = "Interrupted by operator."
        except Exception as exc:
            # USB errors can contain personal device identifiers and system paths.
            reason = f"Run interrupted ({type(exc).__name__}). Check drivers, USB and report storage."

    if observed_failure and verdict != "FAIL":
        verdict, reason = "FAIL", observed_failure + " Adapter cleanup was interrupted."
    if "startup" in result and not result["startup"]["detail"]:
        result["startup"].update(verdict=verdict, detail=reason)
    if result["cases"] and not result["cases"][-1]["detail"]:
        result["cases"][-1].update(verdict=verdict, detail=reason)
    result.update(verdict=verdict, reason=reason)
    return _save_report(folder, result, render)


def review_acc(ingress, egress, expected_mask, output=None, stop=None):
    """Review existing evidence without opening a CAN connection or copying the trace."""
    started = datetime.now(timezone.utc)
    result = analyze_acc(ingress, egress, expected_mask, stop)
    result["started_utc"] = started.isoformat()
    return _save_report(_destination(output, started), result, render_acc)


def _save_report(folder, result, renderer):
    (folder / "result.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    report = folder / "index.html"
    report.write_text(renderer(result), encoding="utf-8")
    return report, result


def worker(events, stop, config=None, backend=None, review=None):
    """Both front ends control the run on a worker thread via the same queue."""
    def progress(name, sent, expected):
        events.put(("progress", (name, sent, expected)))

    def power(phase, message, confirmation):
        events.put(("power", (phase, message, confirmation)))

    try:
        if review is not None:
            events.put(("done", review_acc(*review, stop=stop)))
        elif config is None:
            events.put(("devices", discover(backend)))
        else:
            events.put(("done", run(config, stop=stop, progress=progress, power=power)))
    except Exception as exc:
        events.put(("error", str(exc) or type(exc).__name__))
