"""Two independent python-can devices. Import USB dependencies only on request."""
from contextlib import ExitStack, contextmanager
import os
import re
import time

from .protocol import BITRATE, Frame, Interrupted


def _devices():
    if os.name == "nt":
        import libusb_package
        if libusb_package.get_libusb1_backend() is None:
            raise RuntimeError("libusb is unavailable. Check the WinUSB driver.")
    from gs_usb.gs_usb import GsUsb
    return [(d.bus, d.address) for d in GsUsb.scan()]


def discover(backend):
    try:
        if backend == "slcan":
            from serial.tools import list_ports
            return [port.device for port in sorted(list_ports.comports())]
        if backend == "gs_usb":
            return [str(i) for i in range(len(_devices()))]
    except ImportError as exc:
        raise RuntimeError("Install bench/requirements.txt in the bench environment.") from exc
    raise ValueError("Choose slcan or gs_usb.")


def channels(backend, a, b):
    if backend == "slcan":
        ports = []
        for name in (a, b):
            if re.fullmatch(r"COM[1-9][0-9]*", name, re.I):
                ports.append(name.upper())
            elif os.name != "nt" and re.fullmatch(r"/dev/(tty|cu)[A-Za-z0-9_.-]+", name):
                ports.append(name)
            else:
                raise ValueError("Select a local COM or serial device for each adapter.")
    elif backend == "gs_usb":
        if not all(re.fullmatch(r"0|[1-9][0-9]*", s) for s in (a, b)):
            raise ValueError("Choose two numeric gs_usb device indices, starting at 0.")
        ports = [int(a), int(b)]
    else:
        raise ValueError("Choose slcan or gs_usb.")
    if ports[0] == ports[1]:
        raise ValueError("A and B must be distinct physical adapters.")
    return ports


class Pair:
    now = staticmethod(time.monotonic)

    def __init__(self, buses, message, backend):
        self.buses = buses
        self.message = message
        self.backend = backend
        self.index = 0
        self.next_check = 0

    def verify_connected(self):
        # gs-usb 0.3.1 treats all USB read errors as empty polls, including
        # removal of the quiet B peer. Probe each open handle without rescanning
        # or sending a CAN frame. USB presence alone cannot prove a CAN ACK.
        if self.backend == "gs_usb":
            for side, bus in self.buses.items():
                device = bus.gs_usb.gs_usb
                try:
                    # Standard device GET_STATUS with a bounded USB timeout.
                    reply = device.ctrl_transfer(0x80, 0, data_or_wLength=2, timeout=100)
                except OSError as exc:
                    raise Interrupted(f"USB status check failed on {side}. Check both adapters.") from exc
                if len(reply) != 2:
                    raise Interrupted(f"Incomplete USB status on {side}. Check both adapters.")
        self.next_check = self.now() + 1.0

    def send(self, side, frame):
        msg = self.message(arbitration_id=frame.identifier, is_extended_id=False,
                           data=frame.data, dlc=8, check=True)
        self.buses[side].send(msg, timeout=0.25)

    def poll(self, seconds):
        if self.backend == "gs_usb" and self.now() >= self.next_check:
            self.verify_connected()
        # At 10 Hz per source a single reader alternating short waits keeps both
        # interfaces drained. In python-can 4.6.1 exactly 0 requests a single
        # 1 ms gs_usb read. Positive timeouts can retry with a sub-ms remainder
        # that rounds to an indefinitely blocking libusb timeout.
        side = ("A", "B")[self.index]
        self.index ^= 1
        timeout = 0.0 if self.backend == "gs_usb" else min(0.003, seconds)
        msg = self.buses[side].recv(timeout=timeout)
        if msg is not None:
            return side, Frame(msg.arbitration_id, bytes(msg.data), msg.dlc, msg.is_extended_id,
                               msg.is_remote_frame, msg.is_fd, msg.is_error_frame, not msg.is_rx)
        return None


@contextmanager
def open_pair(backend, a, b, stop):
    import can
    ports = channels(backend, a, b)
    if backend == "slcan":
        choices = discover(backend)
        if not all(port in choices for port in ports):
            raise Interrupted("Serial adapter absent. Check both COM assignments and firmware.")
        configs = [dict(channel=p, tty_baudrate=115200, listen_only=False) for p in ports]
    else:
        # Resolve both indices once. Opening by physical location also avoids the
        # index-based rescan and restart in python-can 4.6.1 shutdown.
        devices = _devices()
        if max(ports) >= len(devices):
            raise Interrupted("Selected gs_usb device absent. Refresh the adapter list.")
        locations = [devices[p] for p in ports]
        if len(set(locations)) != 2 or any(None in loc for loc in locations):
            raise Interrupted("USB device locations are ambiguous. Check drivers and reconnect.")
        configs = [dict(channel=p, bus=bus, address=addr)
                   for p, (bus, addr) in zip(ports, locations)]
    with ExitStack() as stack:
        buses = {}
        for side, config in zip(("A", "B"), configs):
            if stop.is_set():
                raise Interrupted("Cancelled before opening both adapters.")
            bus = can.Bus(interface=backend, bitrate=BITRATE, ignore_config=True, **config)
            # Release handles even if a disconnected adapter fails shutdown.
            if backend == "gs_usb":
                from usb.util import dispose_resources
                stack.callback(dispose_resources, bus.gs_usb.gs_usb)
            else:
                stack.callback(bus.serialPortOrig.close)
            stack.callback(bus.shutdown)
            buses[side] = bus
        pair = Pair(buses, can.Message, backend)
        pair.verify_connected()
        yield pair
        pair.verify_connected()
