"""Start the desktop bench or run a single plan from the command line."""
import argparse
from queue import Empty, SimpleQueue
import signal
import sys
from threading import Event, Thread
import time

from .app import Config, discover, parse_mask, review_acc, run, worker
from .protocol import MASK_HELP, SCENARIOS, STOCK_MASK


def _confirm_power(phase, message, confirmation, stop):
    token = phase.upper()
    print(message, flush=True)
    while phase == "off" or not stop.is_set():
        try:
            # Only interrupt the blocking read. Repeated Ctrl+C during cleanup
            # or retry must not unwind the console that owns the OFF prompt.
            previous = signal.getsignal(signal.SIGINT)
            try:
                signal.signal(signal.SIGINT, signal.default_int_handler)
                answer = input(f"Type {token} to confirm > ").strip().upper()
            finally:
                signal.signal(signal.SIGINT, previous)
            if answer == token:
                confirmation.set()
                return
            if phase == "on":
                stop.set()
        except (KeyboardInterrupt, EOFError, OSError):
            if phase == "on":
                stop.set()
            else:
                print("Power-off confirmation is still required.", file=sys.stderr)
                time.sleep(0.25)


def _live(config):
    if not sys.stdin.isatty() or not sys.stdout.isatty():
        raise ValueError("Use an interactive terminal to confirm filter power on and off.")
    events, stop = SimpleQueue(), Event()
    # Keep the USB owner out of the signal path. Ctrl+C requests cancellation
    # but must never discard the power-off prompt or unwind an open adapter.
    def cancel(signum, frame):
        stop.set()

    previous = signal.signal(signal.SIGINT, cancel)
    try:
        print("Keep the filter OFF while both CANables open. Ctrl+C stops test traffic.", flush=True)
        Thread(target=worker, args=(events, stop, config)).start()
        while True:
            try:
                kind, data = events.get(timeout=0.1)
            except Empty:
                continue
            if kind == "power":
                _confirm_power(*data, stop)
            elif kind == "progress":
                name, count, total = data
                if name == "Startup" and count % 10 == 0:
                    print(f"Startup    {count}/{total} seconds", flush=True)
                elif name != "Startup" and count == total:
                    print(f"{name}    {count}/{total} sent", flush=True)
            elif kind == "error":
                raise OSError(data)
            else:
                return data
    finally:
        signal.signal(signal.SIGINT, previous)


def main():
    parser = argparse.ArgumentParser(prog="python -m bench", description="Phase 4 isolated STM32F105 CAN bench")
    commands = parser.add_subparsers(dest="mode")
    commands.add_parser("gui", help="open the desktop app in simulation mode (default)")
    sim = commands.add_parser("simulate", help="test the runner without USB devices")
    sim.add_argument("--scenario", choices=SCENARIOS, default="pass")
    review = commands.add_parser("check-acc", help="V1e offline field review, no USB", allow_abbrev=False)
    review.add_argument("--mask", required=True, type=parse_mask,
                        help=f"Recorded profile. {MASK_HELP}. For FILTER, use only captures taken while LISTENING.")
    review.add_argument("--ingress", required=True, help="Synchronized filter inputs in candump -L or CSV")
    review.add_argument("--egress", required=True, help="Synchronized filter outputs in candump -L or CSV")
    for mode, help_text in (("devices", "list candidates without sending CAN frames"),
                            ("calibrate", "check a direct cable with the filter removed"),
                            ("run", "test CAN1 (A) and CAN2 (B) on separate buses")):
        cmd = commands.add_parser(mode, help=help_text, allow_abbrev=False)
        cmd.add_argument("--backend", required=True, choices=("slcan", "gs_usb"))
        if mode != "devices":
            for side in ("a", "b"):
                cmd.add_argument("--" + side, required=True, help="COM port or gs_usb index")
            cmd.add_argument("--isolated", required=True, action="store_true", dest="confirmed",
                             help="confirm isolated bench wiring, no vehicle or live ECUs")
        if mode == "run":
            cmd.add_argument("--revision", required=True, dest="expected_revision",
                             help="first eight hex digits of the installed release commit")
    for cmd in (sim, commands.choices["run"]):
        cmd.add_argument("--mask", default=STOCK_MASK, type=parse_mask, dest="expected_mask",
                         help=f"Expected profile only. {MASK_HELP}. Default 0x{STOCK_MASK:04X}.")
    args = parser.parse_args()
    if args.mode in (None, "gui"):
        from .gui import launch
        launch()
        return 0
    if args.mode == "devices":
        try:
            devices = discover(args.backend)
        except Exception as exc:
            print(f"Discovery failed ({type(exc).__name__}). Check drivers and USB.", file=sys.stderr)
            return 2
        print("Candidates (verify A and B manually)", ", ".join(devices) or "none")
        return 0 if len(devices) >= 2 else 2
    try:
        if args.mode == "check-acc":
            path, result = review_acc(args.ingress, args.egress, args.mask)
        else:
            config = Config(**vars(args))
            path, result = _live(config) if config.mode == "run" else run(config)
    except (ValueError, OSError) as exc:
        parser.error(str(exc))
    if "startup" in result:
        startup = result["startup"]
        print("Startup", startup["verdict"], f'{startup["elapsed_s"]}/{startup["required_s"]} seconds')
    for case in result["cases"]:
        note = " " + case["detail"] if args.mode == "check-acc" and case["seen"] else ""
        print(case["name"], case["verdict"], f'{case["matched"]}/{case["expected"]} matched{note}')
    print(result["verdict"], result["reason"])
    print(path)
    return {"PASS": 0, "FAIL": 1, "INCONCLUSIVE": 2}[result["verdict"]]


if __name__ == "__main__":
    raise SystemExit(main())
