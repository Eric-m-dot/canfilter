import struct
import sys
import os
import time
import binascii
from .isotp import isotp_send, isotp_recv
from panda import Panda

__version__ = '0.0.1'

BASEDIR = os.path.join(os.path.dirname(os.path.realpath(__file__)), "../")
DEFAULT_FW_FN = os.path.join(BASEDIR, "board", "build", "CanFilter.bin.signed")

CAN_FILTER_ISOTP_RX = 0x2A1
CAN_FILTER_ISOTP_TX = 0x2A9

CAN_FILTER_ADDR_MAGIC = 0x2A0

FEATURE_LOCKSPEED = 4
FEATURE_FAKELEAD  = 8
FEATURE_PASSTHRU  = 16
FEATURE_MIRROR_MSG = 32
FEATURE_SET_DISTANCE= 64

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
  @staticmethod
  def reset(panda, enter_bootstub=False, enter_bootloader=False):
    print(f"reset: bootstub {enter_bootstub}, bootloader {enter_bootloader}")
    panda.set_safety_mode(Panda.SAFETY_ALLOUTPUT, True)
    if enter_bootloader:
      panda.can_send(CAN_FILTER_ADDR_MAGIC, b"\xce\xfa\xad\xde\x1e\x0b\xb0\x02", 0)
    else:
      if enter_bootstub:
        panda.can_send(CAN_FILTER_ADDR_MAGIC, b"\xce\xfa\xad\xde\x1e\x0b\xb0\x0a", 0)
      else:
        # reset only
        panda.can_send(CAN_FILTER_ADDR_MAGIC, b"\xce\xfa\xad\xde\x1e\x0b\xb0\x01", 0)

  @staticmethod
  def flash(panda, fw=None):
    # The installed loader may predate the two-page reservation. Reject a
    # malformed or oversized transfer before resetting or unlocking the board.
    with open(DEFAULT_FW_FN if fw is None else fw, "rb") as image:
      code = image.read(32768)
    if (len(code) < 16 + 128 or len(code) >= 32768 or len(code) % 4 or
        struct.unpack_from("<I", code)[0] != len(code) - 128):
      raise ValueError("Invalid signed image length for the STM32F105 CAN loader")

    # set heartbeat_engaged=True, all controls_allowed will be set to false in 3 seconds
    panda.send_heartbeat(True)

    # set alloutput, disble heartbeat
    panda.set_safety_mode(Panda.SAFETY_ALLOUTPUT, True)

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
    print("flash: resetting")
    try:
      handle.controlWrite(Panda.REQUEST_IN, 0xd8, 0, 0, b'', timeout=2)
    except Exception:
      pass

  @staticmethod
  def get_signature_from_firmware():
    f = open(DEFAULT_FW_FN, 'rb')
    f.seek(-128, 2)  # Seek from end of file
    return f.read(128)

  @staticmethod
  def get_log(panda):
    ch = FilterHandle(panda)
    dat = b'\x00'
    panda.set_safety_mode(Panda.SAFETY_ALLOUTPUT, True)
    return ch.transact(dat)

  @staticmethod
  def get_signature(panda):
    ch = FilterHandle(panda)
    dat = b'\x01'
    panda.set_safety_mode(Panda.SAFETY_ALLOUTPUT, True)
    return ch.transact(dat)

  @staticmethod
  def get_state(panda):
    ch = FilterHandle(panda)
    dat = b'\x02'
    panda.set_safety_mode(Panda.SAFETY_ALLOUTPUT, True)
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
          for f in fl:
            if (f[0] & r[i]) != 0:
              d[x[1]][f[1]] = True
            else:
              d[x[1]][f[1]] = False
        else:
          d[x[1]] = r[i]

        i += 1

    return d

  @staticmethod
  def get_health(panda):
    """Read the Phase 1 diagnostic extension without changing legacy get_state()."""
    data = FilterHandle(panda).transact(bytes([3]))
    if len(data) != 12 or data[0] != 1:
      raise ValueError("Unsupported CAN filter health response")
    _, flags, count, mode, loaded, result, seq, blocked, active, requested = struct.unpack('<8BHH', data)
    causes = ('PIN', 'POWER', 'SOFTWARE', 'IWDG', 'WWDG', 'LOW_POWER')
    states = ('INITIALIZING', 'NORMAL', 'PASSTHROUGH', 'MAINTENANCE', 'FAULT')
    codes = dict(enumerate(('OK', 'EMPTY', 'FULL', 'CORRUPT', 'INVALID', 'LAYOUT_ERROR',
                            'UNLOCK_ERROR', 'ERASE_ERROR', 'PROGRAM_ERROR', 'VERIFY_ERROR',
                            'LOCK_ERROR', 'RECOVERED', 'CONTEXT_ERROR')))
    codes.update({128: 'NONE', 129: 'PENDING', 130: 'DENIED', 131: 'TEMPORARY'})
    return {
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
    v = struct.pack('>BH', save, features)
    d = b"\xce\xfa\xad\xde\x1f" + v
    panda.can_send(CAN_FILTER_ADDR_MAGIC, d, 0)

