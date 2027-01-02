#!/usr/bin/env python3
import argparse
from pathlib import Path
import pprint
import sys
import time


def main():
  parser = argparse.ArgumentParser(
    description="Query filter diagnostics on an isolated bench only. Disconnect the vehicle and other controllers. "
                "Use an adapter already authorized for bench diagnostics.")
  parser.add_argument("--health", action="store_true", help="also query the health extension")
  args = parser.parse_args()

  sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
  from canfilter import CanFilter
  from panda import Panda

  p = Panda()
  deadline = time.monotonic() + 1.0
  while p.can_recv():
    if time.monotonic() >= deadline:
      sys.exit("CAN receive queue did not drain. Check bench isolation.")
  try:
    pprint.pprint(CanFilter.get_state(p))
    if args.health:
      pprint.pprint(CanFilter.get_health(p))
  except (OSError, ValueError) as exc:
    sys.exit(f"Diagnostic query failed on the isolated bench. {exc}")


if __name__ == "__main__":
  main()
