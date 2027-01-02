#!/usr/bin/env python3
import argparse
from pathlib import Path
import sys
import time


def main():
  parser = argparse.ArgumentParser(description="Update the CAN filter on an isolated bench.")
  action = parser.add_mutually_exclusive_group(required=True)
  action.add_argument("image", type=Path, nargs="?", help="explicit firmware image to transfer")
  action.add_argument("--loader-only", action="store_true", help="enter the CAN loader without flashing")
  action.add_argument("--recover", action="store_true", help="enter the recovery bootloader without flashing")
  args = parser.parse_args()

  # Prefer this checkout when invoked by path from another working directory.
  sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
  from canfilter import CanFilter
  from panda import Panda

  if args.image is not None:
    try:
      code = CanFilter.load_firmware(args.image)
    except (OSError, ValueError) as exc:
      parser.error(str(exc))

  p = Panda()
  deadline = time.monotonic() + 1.0
  while p.can_recv():
    if time.monotonic() >= deadline:
      parser.error("CAN receive queue did not drain. Check bench isolation.")

  if args.image is not None:
    # Use the validated bytes even if the path changes after opening the adapter.
    CanFilter.flash(p, code)
  else:
    CanFilter.reset(p, enter_bootstub=args.loader_only, enter_bootloader=args.recover)


if __name__ == "__main__":
  main()

