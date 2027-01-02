import struct
import sys
import os
import time
import binascii
from .isotp import isotp_send, isotp_recv
from panda import Panda

__version__ = '0.0.1'

BASEDIR = os.path.join(os.path.dirname(os.path.realpath(__file__)), "../")
# Kept for callers that import the legacy path. Updates require an explicit image.
DEFAULT_FW_FN = os.path.join(BASEDIR, "board", "build", "CanFilter.bin.signed")

CAN_FILTER_ISOTP_RX = 0x2A1
CAN_FILTER_ISOTP_TX = 0x2A9

CAN_FILTER_ADDR_MAGIC = 0x2A0

FEATURE_LOCKSPEED = 4
FEATURE_FAKELEAD  = 8
FEATURE_PASSTHRU  = 16
FEATURE_MIRROR_MSG = 32
FEATURE_SET_DISTANCE= 64

HEALTH_VERSION = 6
_STARTUP_SELECTIONS = ('DISABLED', 'LISTENING', 'FILTER', 'STOCK_TIMEOUT', 'STOCK_LOSS', 'STOCK_RESET')
STOCK_PROFILE = 0
FILTER_PROFILE = FEATURE_MIRROR_MSG | FEATURE_SET_DISTANCE
_LEGACY_STOCK_MIRROR = 0x00B0  # Read-only decoding of older firmware.
PROFILE_MODES = {
  STOCK_PROFILE: 'NORMAL',
  FILTER_PROFILE: 'NORMAL',
  FEATURE_PASSTHRU: 'PASSTHROUGH',
}

def panda_isotp_send(pd, addr, dat, bus, recvaddr=None, subaddr=None):
  return isotp_send(pd, dat, addr, bus, recvaddr, subaddr)

def panda_isotp_recv(pd, addr, bus=0, sendaddr=None, subaddr=None, bs=0, st=0):
  return isotp_recv(pd, addr, bus, sendaddr, subaddr, bs, st)

class BootLoaderHandle(object):
  def __init__(self, panda):
    self.panda = panda

  def transact(self, dat, timeout=0):
    # Bound both the initial flow-control wait and the final reply. The
    # process-wide SIGALRM used by the old client is unavailable on Windows.
    deadline = time.monotonic() + (timeout or 1.0)
    isotp_send(self.panda, dat, 1, 0, recvaddr=2, deadline=deadline)
    return isotp_recv(self.panda, 2, 0, sendaddr=1, bs=1, st=20, deadline=deadline)

  def controlWrite(self, request_type, request, value, index, data, timeout=0):
    # ignore data in reply, panda doesn't use it
    return self.controlRead(request_type, request, value, index, 0, timeout)

  def controlRead(self, request_type, request, value, index, length, timeout=0):
    dat = struct.pack("<HHBBHHH", 0, 0, request_type, request, value, index, length)
    return self.transact(dat, timeout)

  def bulkWrite(self, endpoint, data, timeout=0):
    if len(data) > 0x10:
      raise ValueError("Data must not be longer than 0x10")
    dat = struct.pack("<HH", endpoint, len(data)) + data
    return self.transact(dat, timeout)

  def bulkRead(self, endpoint, length, timeout=0):
    dat = struct.pack("<HH", endpoint, 0)
    return self.transact(dat, timeout)

class FilterHandle(object):
  def __init__(self, panda):
    self.panda = panda

  def transact(self, dat):
    panda_isotp_send(self.panda, CAN_FILTER_ISOTP_RX, dat, 0, recvaddr=CAN_FILTER_ISOTP_TX)

    return isotp_recv(self.panda, CAN_FILTER_ISOTP_TX, 0, sendaddr=CAN_FILTER_ISOTP_RX,
                      bs=1, st=20, deadline=time.monotonic() + 1.0)


class CanFilter(object):
  """Isolated bench client. All operations use the adapter's existing permissions."""

  @staticmethod
  def reset(panda, enter_bootstub=False, enter_bootloader=False):
    """Submit a reset request. This protocol has no reset acknowledgement."""
    if enter_bootstub and enter_bootloader:
      raise ValueError("Choose only one reset target")
    if enter_bootloader:
      target, command = "recovery loader", 0x02
    elif enter_bootstub:
      target, command = "CAN loader", 0x0a
    else:
      target, command = "application", 0x01
    panda.can_send(CAN_FILTER_ADDR_MAGIC, b"\xce\xfa\xad\xde\x1e\x0b\xb0" + bytes([command]), 0)
    print(f"Reset request submitted for the {target}. Reset unconfirmed. Verify startup on the isolated bench.")

  @staticmethod
  def load_firmware(fw):
    """Check the container size and return the exact bytes to transfer."""
    # The installed loader may predate the two-page reservation. Reject a
    # malformed or oversized transfer before resetting or unlocking the board.
    if fw is None:
      raise ValueError("An explicit firmware image is required")
    if isinstance(fw, bytes):
      code = fw
    else:
      with open(os.fspath(fw), "rb") as image:
        code = image.read(32768)
    if (len(code) < 16 + 128 or len(code) >= 32768 or len(code) % 4 or
        struct.unpack_from("<I", code)[0] != len(code) - 128):
      raise ValueError("Invalid signed image length for the STM32F105 CAN loader")
    return code

  @staticmethod
  def flash(panda, fw):
    """Transfer an explicit image path or preloaded image bytes."""
    code = CanFilter.load_firmware(fw)

    CanFilter.reset(panda, enter_bootstub=True)
    time.sleep(0.5)

    handle = BootLoaderHandle(panda)
    # confirm flasher is present
    print("flash: check flasher is present")
    fr = handle.controlRead(Panda.REQUEST_IN, 0xb0, 0, 0, 0xc)
    if fr[4:8] != b"\xde\xad\xd0\x0d":
      raise RuntimeError("CAN loader did not respond as expected")

    def checked_write(command, value=0):
      reply = handle.controlWrite(Panda.REQUEST_IN, command, value, 0, b'', timeout=2)
      if len(reply) != 12 or reply[1] != 0xff or reply[2] != command:
        raise RuntimeError(f"CAN loader rejected operation {command:#x}")
      return reply

    try:
      checked_write(0xb1)
      checked_write(0xb3, len(code))
      for i in range(0, len(code), 16):
        sys.stdout.write(f"\rflash: {100 * i // len(code)}% ")
        if handle.bulkWrite(2, code[i:i + 16], timeout=5):
          raise RuntimeError(f"CAN loader rejected firmware at byte {i}")
    finally:
      locked = checked_write(0xb4)
    if struct.unpack_from("<I", locked, 8)[0] != 0x08004000 + len(code):
      raise RuntimeError("CAN loader reported an incomplete transfer")
    sys.stdout.write("\rflash: 100%\n")

    # reset
    try:
      handle.controlWrite(Panda.REQUEST_IN, 0xd8, 0, 0, b'', timeout=2)
    except TimeoutError:
      # The loader may restart before returning an acknowledgement.
      print("No reply to the reset request.")
    print("Reset unconfirmed. Verify application startup on the isolated bench.")

  @staticmethod
  def get_signature_from_firmware(fw):
    return CanFilter.load_firmware(fw)[-128:]

  @staticmethod
  def get_log(panda):
    ch = FilterHandle(panda)
    dat = b'\x00'
    data = ch.transact(dat)
    return b'' if data == b'\x00' else data

  @staticmethod
  def get_signature(panda):
    ch = FilterHandle(panda)
    dat = b'\x01'
    return ch.transact(dat)

  @staticmethod
  def get_state(panda, *, include_health=False):
    """Read state. Paired health v5 or v6 identifies the selection fields in the old padding."""
    ch = FilterHandle(panda)
    dat = b'\x02'
    st = ch.transact(dat)
    fmt = [
      ('B', 'cfg_version'),
      ('B', 'crash_state'),
      ('H', 'features'),

      ('4s', 'git_version'),
      ('I', 'uptime_millis'),
      ('I', 'acc_ctrl_timeout'),
      ('I', 'aeb_timeout'),
      ('I', 'pre_colli_timeout'),
      ('I', 'pre_colli_2_timeout'),
      ('I', 'can_rx_errs'),
      ('I', 'can_send_errs'),
      ('I', 'can_rx_cnt'),
      ('I', 'can_tx_cnt'),
      ('I', 'can_txd_cnt'),
      ('I', 'can_err_cnt'),
      ('I', 'can_overflow_cnt'),

      ('B', 'can1_state'),
      ('B', 'can2_state'),
      ('x', 'pad'),
      ('x', 'pad'),
    ]

    # little endian with no padding
    f = '<'
    for x in fmt:
      f = f + x[0]
    if len(st) != struct.calcsize(f):
      raise ValueError("Invalid CAN filter state length")
    r = struct.unpack(f, st)

    i = 0
    d = {}
    for x in fmt:
      if x[0] != 'x':
        if x[1] == 'git_version':
          d[x[1]] = binascii.b2a_hex(r[i]).decode()
        elif x[1] == 'features':
          fl = [
            (FEATURE_LOCKSPEED, "LOCKSPEED"),
            (FEATURE_FAKELEAD, "FAKELEAD"),
            (FEATURE_PASSTHRU, "PASSTHRU"),
            (FEATURE_MIRROR_MSG, "MIRRORMSG"),
            (FEATURE_SET_DISTANCE, "DISTANCEREQ")
          ]

          d[x[1]] = {}
          if r[i] == _LEGACY_STOCK_MIRROR:
            d[x[1]]["STOCKMIRROR"] = True
          for f in fl:
            if (f[0] & r[i]) != 0:
              d[x[1]][f[1]] = True
            else:
              d[x[1]][f[1]] = False
        else:
          d[x[1]] = r[i]

        i += 1

    if include_health:
      health = CanFilter.get_health(panda)
      if health['active_features'] != r[2]:
        raise ValueError('State and health feature masks disagree')
      d['health'] = health
      if health['health_version'] in (5, HEALTH_VERSION):
        # Only v5 could lock to stock on a startup timeout. Its code stays reserved.
        reserved = health['health_version'] == HEALTH_VERSION and st[58] == 3
        if st[0] != 1 or reserved or st[58] >= len(_STARTUP_SELECTIONS) or st[59] & ~1:
          raise ValueError('Unsupported state version, startup selection or late command flags')
        d['startup_selection'] = _STARTUP_SELECTIONS[st[58]]
        d['late_command'] = bool(st[59])
    return d

  @staticmethod
  def get_health(panda):
    """Read the Phase 1 diagnostic extension without changing legacy get_state()."""
    data = FilterHandle(panda).transact(bytes([3]))
    if len(data) != 12 or data[0] not in (1, 2, 3, 4, 5, HEALTH_VERSION):
      raise ValueError("Unsupported CAN filter health response")
    _, flags, count, mode, loaded, result, seq, blocked, active, requested = struct.unpack('<8BHH', data)
    causes = ('PIN', 'POWER', 'SOFTWARE', 'IWDG', 'WWDG', 'LOW_POWER')
    states = ('INITIALIZING', 'NORMAL', 'PASSTHROUGH', 'MAINTENANCE', 'FAULT')
    if data[0] < 4:
      states += ('STOCK_MIRROR',)
    codes = dict(enumerate(('OK', 'EMPTY', 'FULL', 'CORRUPT', 'INVALID', 'LAYOUT_ERROR',
                            'UNLOCK_ERROR', 'ERASE_ERROR', 'PROGRAM_ERROR', 'VERIFY_ERROR',
                            'LOCK_ERROR', 'RECOVERED', 'CONTEXT_ERROR')))
    codes.update({128: 'NONE', 129: 'PENDING', 130: 'DENIED', 131: 'TEMPORARY'})
    return {
      'health_version': data[0],
      'reset_causes': [name for bit, name in enumerate(causes) if flags & (1 << bit)],
      'boot_count': count,
      'mode': states[mode] if mode < len(states) else 'UNKNOWN',
      'load_status': codes.get(loaded, 'UNKNOWN'),
      'request_status': codes.get(result, 'UNKNOWN'),
      'request_sequence': seq,
      'watchdog_blocked': blocked,
      'active_features': active,
      'requested_features': requested,
    }

  @staticmethod
  def set_features(panda, features, save):
    """Request one exact profile on an isolated bench. The firmware checks its quiet window."""
    if type(features) is not int or features not in PROFILE_MODES:
      raise ValueError("Choose STOCK, FILTER or diagnostic PASSTHRU")
    if type(save) not in (bool, int) or save not in (0, 1):
      raise ValueError("Save must be 0 (temporary) or 1 (flash)")
    if save and features not in (STOCK_PROFILE, FILTER_PROFILE):
      raise ValueError("Diagnostic PASSTHRU is temporary only")
    initial = CanFilter.get_health(panda)
    if initial['health_version'] != HEALTH_VERSION:
      raise ValueError(f"Configuration requires firmware with health version {HEALTH_VERSION}")
    if PROFILE_MODES.get(initial['active_features']) != initial['mode'] or initial['request_status'] == 'PENDING':
      raise ValueError("Check the current feature mask, operating mode and pending save")
    v = struct.pack('>BH', save, features)
    d = b"\xce\xfa\xad\xde\x1f" + v
    panda.can_send(CAN_FILTER_ADDR_MAGIC, d, 0)
    return initial['request_sequence']

