import binascii
import time

DEBUG = False

def panda_send(panda, addr, dat, bus):
  #if addr in (673, 681, 1, 2):
  #  print(f"SEND: bus: {bus}, addr: {addr}, data: {binascii.hexlify(dat)}")
  panda.can_send(addr, dat, bus)

def panda_recv(panda):
  x = panda.can_recv()
  #for y in x:
    #print(f"RECV: bus: {y[3]}, addr: {y[0]}, data: {binascii.hexlify(y[2])}")
  #  if y[0] in (673, 681, 1, 2):
  #    print(f"RECV: bus: {y[3]}, addr: {y[0]}, data: {binascii.hexlify(y[2])}")
  return x

def msg(x):
  if DEBUG:
    print("S:", binascii.hexlify(x))
  if len(x) <= 7:
    ret = bytes([len(x)]) + x
  else:
    assert False
  return ret.ljust(8, b"\x00")

kmsgs = []
def recv(panda, cnt, addr, nbus, deadline=None):
  global kmsgs
  ret = []

  while len(ret) < cnt:
    if deadline is not None and time.monotonic() >= deadline:
      raise TimeoutError("CAN filter diagnostic timeout")
    kmsgs += panda_recv(panda)
    nmsgs = []
    for ids, ts, dat, bus in kmsgs:
      if ids == addr and bus == nbus and len(ret) < cnt:
        ret.append(dat)
      else:
        # leave around
        nmsgs.append((ids, ts, dat, bus))
    kmsgs = nmsgs[-256:]
  return ret

def isotp_recv_subaddr(panda, addr, bus, sendaddr, subaddr, deadline=None):
  msg = recv(panda, 1, addr, bus, deadline)[0]

  # TODO: handle other subaddr also communicating
  assert msg[0] == subaddr

  if msg[1] & 0xf0 == 0x10:
    # first
    tlen = ((msg[1] & 0xf) << 8) | msg[2]
    dat = msg[3:]

    # 0 block size?
    CONTINUE = bytes([subaddr]) + b"\x30" + b"\x00" * 6
    panda_send(panda, sendaddr, CONTINUE, bus)

    idx = 1
    for mm in recv(panda, (tlen - len(dat) + 5) // 6, addr, bus, deadline):
      assert mm[0] == subaddr
      assert mm[1] == (0x20 | (idx & 0xF))
      dat += mm[2:]
      idx += 1
  elif msg[1] & 0xf0 == 0x00:
    # single
    tlen = msg[1] & 0xf
    dat = msg[2:]
  else:
    print(binascii.hexlify(msg))
    assert False

  return dat[0:tlen]

# **** import below this line ****

def isotp_send(panda, x, addr, bus=0, recvaddr=None, subaddr=None, rate=None, deadline=None):
  if recvaddr is None:
    recvaddr = addr + 8

  if len(x) <= 7 and subaddr is None:
    panda_send(panda, addr, msg(x), bus)
  elif len(x) <= 6 and subaddr is not None:
    panda_send(panda, addr, bytes([subaddr]) + msg(x)[0:7], bus)
  else:
    if subaddr is not None:
      ss = bytes([subaddr, 0x10 + (len(x) >> 8), len(x) & 0xFF]) + x[0:5]
      x = x[5:]
    else:
      ss = bytes([0x10 + (len(x) >> 8), len(x) & 0xFF]) + x[0:6]
      x = x[6:]
    idx = 1
    sends = []
    while len(x) > 0:
      if subaddr is not None:
        sends.append(((bytes([subaddr, 0x20 + (idx & 0xF)]) + x[0:6]).ljust(8, b"\x00")))
        x = x[6:]
      else:
        sends.append(((bytes([0x20 + (idx & 0xF)]) + x[0:7]).ljust(8, b"\x00")))
        x = x[7:]
      idx += 1

    # actually send
    panda_send(panda, addr, ss, bus)
    prefix = b"" if subaddr is None else bytes([subaddr])
    offset = 0
    while offset < len(sends):
      rr = recv(panda, 1, recvaddr, bus, deadline)[0]
      if len(rr) < len(prefix) + 3 or not rr.startswith(prefix + b"\x30"):
        raise ValueError("Expected ISO-TP clear-to-send frame")
      block_size = rr[len(prefix) + 1] or len(sends)
      block = sends[offset:offset + block_size]
      if len(block) > 1 and rate is None:
        panda.can_send_many([(addr, None, s, bus) for s in block])
      else:
        for dat in block:
          panda_send(panda, addr, dat, bus)
          if rate is not None:
            time.sleep(rate)
      offset += len(block)

def isotp_recv(panda, addr, bus=0, sendaddr=None, subaddr=None, bs=0, st=0, deadline=None):
  if sendaddr is None:
    sendaddr = addr - 8

  if subaddr is not None:
    dat = isotp_recv_subaddr(panda, addr, bus, sendaddr, subaddr, deadline)
  else:
    msg = recv(panda, 1, addr, bus, deadline)[0]

    if msg[0] & 0xf0 == 0x10:
      # first
      tlen = ((msg[0] & 0xf) << 8) | msg[1]
      dat = msg[2:]

      # consecutive
      idx = 1
      if bs > 0:
        CONTINUE = bytes([0x30, bs, st]) + b"\x00" * 5
        while (tlen - len(dat) + 6) // 7 > 0:
          panda_send(panda, sendaddr, CONTINUE, bus)
          cnt = min((tlen - len(dat) + 6) // 7, bs)
          for mm in recv(panda, cnt, addr, bus, deadline):
            assert mm[0] == (0x20 | (idx & 0xF))
            dat += mm[1:]
            idx += 1
      else:
        CONTINUE = b"\x30" + b"\x00" * 7
        panda_send(panda, sendaddr, CONTINUE, bus)
        for mm in recv(panda, (tlen - len(dat) + 6) // 7, addr, bus, deadline):
          assert mm[0] == (0x20 | (idx & 0xF))
          dat += mm[1:]
          idx += 1

    elif msg[0] & 0xf0 == 0x00:
      # single
      tlen = msg[0] & 0xf
      dat = msg[1:]
    else:
      assert False
    dat = dat[0:tlen]

  if DEBUG:
    print("R:", binascii.hexlify(dat))

  return dat
