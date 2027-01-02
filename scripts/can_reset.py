#!/usr/bin/env python3
import argparse
from pathlib import Path
import sys
import time


def main():
  parser = argparse.ArgumentParser(
    description="Request a filter reset on an isolated bench only. Disconnect the vehicle and other controllers. "
                "Use an adapter already authorized for bench maintenance.")
  parser.parse_args()

  sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
  from canfilter import CanFilter
  from panda import Panda

  p = Panda()
  deadline = time.monotonic() + 1.0
  while p.can_recv():
    if time.monotonic() >= deadline:
      sys.exit("CAN receive queue did not drain. Check bench isolation.")
  try:
    CanFilter.reset(p)
  except OSError as exc:
    sys.exit(f"Reset request unconfirmed. Check the isolated bench. {exc}")


if __name__ == "__main__":
  main()
