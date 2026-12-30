#!/usr/bin/env python3
import sys
import time
from panda import Panda
from canfilter import CanFilter, FEATURE_LOCKSPEED, FEATURE_FAKELEAD, FEATURE_PASSTHRU, FEATURE_MIRROR_MSG, FEATURE_SET_DISTANCE

if __name__ == "__main__":

  if len(sys.argv) < 3:
    print(f'''usage:
    {sys.argv[0]} <features> <save-flash>
    feaures: LOCKSPEED,FAKELEAD,PASSTHRU,MIRRORMSG,DISTANCEREQ''')
    sys.exit(1)

  FEATURES = sys.argv[1].split(",")
  if sys.argv[2] not in ('0', '1'):
    sys.exit('save-flash must be 0 (temporary) or 1 (isolated bench)')
  save = sys.argv[2] == '1'
  features = 0
  for f in FEATURES:
    if f == 'LOCKSPEED':
      features |= FEATURE_LOCKSPEED
    elif f == 'FAKELEAD':
      features |= FEATURE_FAKELEAD
    elif f == 'PASSTHRU':
      features |= FEATURE_PASSTHRU
    elif f == 'MIRRORMSG':
      features |= FEATURE_MIRROR_MSG
    elif f == 'DISTANCEREQ':
      features |= FEATURE_SET_DISTANCE
    else:
      sys.exit(f"Unknown feature {f!r}")

  p = Panda()
  p.set_safety_mode(Panda.SAFETY_ALLOUTPUT)

  while 1:
    if len(p.can_recv()) == 0:
      break

  previous = CanFilter.get_health(p)['request_sequence']
  CanFilter.set_features(p, features, save)
  deadline = time.monotonic() + 1.0
  # Keep the bus idle during a possible two-page erase and mirror repair.
  if save:
    time.sleep(0.20)
  warning = ' A copy may have committed. Check the boot load result and active settings after restart.' if save else ''
  while time.monotonic() < deadline:
    time.sleep(0.03)
    status = CanFilter.get_health(p)
    if status['request_sequence'] == previous or status['request_status'] == 'PENDING':
      continue
    if status['request_sequence'] != (previous + 1) % 256 or status['requested_features'] != features:
      sys.exit('Another configuration request intervened. Check the active settings.')
    if status['request_status'] != ('OK' if save else 'TEMPORARY') or status['active_features'] != features:
      sys.exit(f"Configuration unconfirmed ({status['request_status']}). Active mode {status['mode']}.{warning}")
    print(f"{status['request_status']}   Active mode {status['mode']}")
    break
  else:
    sys.exit('No configuration acknowledgement. Check the active settings.' + warning)
