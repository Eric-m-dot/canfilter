#!/usr/bin/env python3
import argparse
from pathlib import Path
import sys
import time


def main():
  parser = argparse.ArgumentParser(
    description="Isolated bench only. Disconnect the vehicle, radar and other controllers. "
                "Use an adapter already authorized for bench diagnostics. Panda safety settings are left unchanged.")
  parser.add_argument("mode", choices=("STOCK", "FILTER", "PASSTHRU"),
                      help="factory ACC, automatic selection without a deadline after a cold boot, "
                           "or temporary diagnostic passthrough")
  parser.add_argument("save", choices=("0", "1"), help="0 for temporary use or 1 to save STOCK or FILTER")
  args = parser.parse_args()
  save = args.save == '1'
  if args.mode == 'PASSTHRU' and save:
    parser.error('Diagnostic PASSTHRU is temporary only')

  # Validate the entire request before importing the adapter or opening USB.
  sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
  from canfilter import (CanFilter, FEATURE_PASSTHRU, FILTER_PROFILE, STOCK_PROFILE,
                         HEALTH_VERSION, PROFILE_MODES)
  from panda import Panda

  features = {'STOCK': STOCK_PROFILE, 'FILTER': FILTER_PROFILE, 'PASSTHRU': FEATURE_PASSTHRU}[args.mode]
  expected_mode = PROFILE_MODES[features]
  p = Panda()
  deadline = time.monotonic() + 1.0
  while p.can_recv():
    if time.monotonic() >= deadline:
      sys.exit('CAN receive queue did not drain. Check bench isolation.')

  try:
    previous = CanFilter.set_features(p, features, save)
  except (ValueError, OSError) as exc:
    sys.exit(f'No configuration sent. Check the isolated bench and diagnostic connection. {exc}')
  deadline = time.monotonic() + 1.0
  # Keep the bus idle during a possible two-page erase and mirror repair.
  if save:
    time.sleep(0.20)
  warning = ' A copy may have committed. Check the boot load result and active settings after restart.' if save else ''
  while time.monotonic() < deadline:
    time.sleep(0.03)
    try:
      status = CanFilter.get_health(p)
    except (ValueError, OSError) as exc:
      sys.exit(f'Configuration unconfirmed ({exc}).{warning}')
    if status['health_version'] != HEALTH_VERSION:
      sys.exit(f'Configuration unconfirmed. Firmware health version changed.{warning}')
    if status['request_sequence'] == previous or status['request_status'] == 'PENDING':
      continue
    if status['request_sequence'] != (previous + 1) % 256 or status['requested_features'] != features:
      sys.exit('Another configuration request intervened. Check the active settings.')
    if (status['request_status'] != ('OK' if save else 'TEMPORARY') or
        status['active_features'] != features or status['mode'] != expected_mode):
      sys.exit(f"Configuration unconfirmed ({status['request_status']}). Active mode {status['mode']}.{warning}")
    print(f"{status['request_status']}   Profile {args.mode} (0x{features:04X})   Active mode {status['mode']}")
    if args.mode == 'FILTER':
      print("After a cold boot FILTER listens until a stream qualifies. Controller loss locks factory forwarding. "
            "Use get_state.py --health to check the selection.")
    break
  else:
    sys.exit('No configuration acknowledgement. Check the active settings.' + warning)


if __name__ == "__main__":
  main()
