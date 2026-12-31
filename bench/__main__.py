"""Start the desktop bench or run a single plan from the command line."""
import argparse
import sys

from .app import Config, discover, run
from .protocol import SCENARIOS


def main():
    parser = argparse.ArgumentParser(prog="python -m bench", description="Phase 4 isolated STM32F105 CAN bench")
    commands = parser.add_subparsers(dest="mode")
    commands.add_parser("gui", help="open the desktop app in simulation mode (default)")
    sim = commands.add_parser("simulate", help="test the runner without USB devices")
    sim.add_argument("--scenario", choices=SCENARIOS, default="pass")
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
        path, result = run(Config(**vars(args)))
    except (ValueError, OSError) as exc:
        parser.error(str(exc))
    for case in result["cases"]:
        print(case["name"], case["verdict"], f'{case["matched"]}/{case["expected"]} matched')
    print(result["verdict"], result["reason"])
    print(path)
    return {"PASS": 0, "FAIL": 1, "INCONCLUSIVE": 2}[result["verdict"]]


if __name__ == "__main__":
    raise SystemExit(main())
