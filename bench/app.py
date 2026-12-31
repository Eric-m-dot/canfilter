"""Application API. Keep bench evidence private and separate from source control."""
from contextlib import nullcontext
import csv
from dataclasses import dataclass
from datetime import datetime, timezone
import json
from pathlib import Path
from threading import Event
from uuid import uuid4

from .engine import Failure, Runner
from .protocol import BITRATE, SCENARIOS, Interrupted
from .report import render
from .simulator import Simulator
from .usb import channels, discover, open_pair


@dataclass(frozen=True)
class Config:
    mode: str = "simulate"
    backend: str = "slcan"
    a: str = ""
    b: str = ""
    confirmed: bool = False
    scenario: str = "pass"

    def __post_init__(self):
        if self.mode == "simulate":
            if self.scenario not in SCENARIOS:
                raise ValueError("Unknown simulation scenario.")
            return
        if self.mode not in ("calibrate", "run") or self.scenario != "pass":
            raise ValueError("Only simulation supports injected faults.")
        if self.confirmed is not True:
            raise ValueError("Verify the isolated, disconnected bench before using USB.")
        channels(self.backend, self.a, self.b)


def _destination(base, started):
    base = Path(base) if base is not None else Path.home() / "CANFilter-Private" / "bench" / "runs"
    base = base.resolve()
    if any((path / ".git").exists() for path in (base, *base.parents)):
        raise ValueError("Reports must stay outside any Git worktree.")
    folder = base / (started.strftime("%Y%m%dT%H%M%SZ-") + uuid4().hex[:8])
    folder.mkdir(parents=True, exist_ok=False)
    return folder


def run(config, stop=None, progress=None, output=None):
    """Run one test plan. Never substitute a simulation for a missing USB device."""
    started = datetime.now(timezone.utc)
    folder = _destination(output, started)
    simulated = config.mode == "simulate"
    stop = Event() if stop is None else stop
    result = dict(mode=config.mode, started_utc=started.isoformat(), bitrate=BITRATE,
                  backend="simulation" if simulated else config.backend,
                  scenario=config.scenario if simulated else "", cases=[], snapshots=[],
                  counts=dict(echo=0, status=0, error=0, other=0))
    verdict = "INCONCLUSIVE"
    with (folder / "frames.csv").open("x", encoding="utf-8", newline="") as trace:
        writer = csv.writer(trace)
        writer.writerow(["elapsed_us", "stage", "port", "event", "can_id", "dlc", "data_hex",
                         "extended", "remote", "fd", "error", "echo"])
        trace.flush()
        try:
            if stop.is_set():
                raise Interrupted("Stopped before the run started.")
            connection = (nullcontext(Simulator(config.scenario)) if simulated else
                          open_pair(config.backend, config.a, config.b, stop))
            with connection as link:
                Runner(link, result, writer, stop, progress).execute()
            if stop.is_set():
                raise Interrupted("Stopped before the run finished.")
            verdict = "PASS"
            reason = {"simulate": "Simulation passed. No hardware was tested.",
                      "calibrate": "Both directions matched on the calibration cable.",
                      "run": "All three forwarding checks passed with stable filter diagnostics."}[config.mode]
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

    if result["cases"] and not result["cases"][-1]["detail"]:
        result["cases"][-1].update(verdict=verdict, detail=reason)
    result.update(verdict=verdict, reason=reason)
    (folder / "result.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    report = folder / "index.html"
    report.write_text(render(result), encoding="utf-8")
    return report, result
