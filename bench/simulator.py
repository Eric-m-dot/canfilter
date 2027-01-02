"""Deterministic loopback model for testing the bench software without hardware."""
from collections import deque
from dataclasses import replace
from struct import pack, pack_into

from .protocol import (FLOW, HEALTH_VERSION, MASK_MODES, NORMAL_MASK, OPPOSITE, PASSTHROUGH_MASK,
                       REQUEST, RESPONSE, SAVE_TEMPORARY, STATUS, STOCK_MASK, Frame)


class Simulator:
    def __init__(self, scenario="pass", *, mask=STOCK_MASK):
        self.scenario = scenario
        self.mask = mask
        self.clock = 0.0
        self.events = deque()
        self.received = 0
        self.remaining = b""
        self.held = None

    def now(self):
        return self.clock

    def verify_connected(self):
        """Both virtual adapters stay connected throughout a simulation."""

    def queue(self, side, frame, delay=0.001):
        when = max(self.clock + delay, self.events[-1][0] if self.events else 0)
        self.events.append((when, side, frame))

    def poll(self, seconds):
        end = self.clock + seconds
        if self.events and self.events[0][0] <= end:
            self.clock, side, frame = self.events.popleft()
            return side, frame
        self.clock = end
        return None

    def state(self):
        state = bytearray(60)
        state[0] = 1
        state[1] = int(self.clock < 120) if MASK_MODES[self.mask] == 1 else 2
        pack_into("<H", state, 2, self.mask)
        # The temporary selection was made during the simulated quiet setup interval.
        uptime = self.clock + (2 if self.mask == PASSTHROUGH_MASK else 0)
        uptime_ms = int(1000 * uptime)
        pack_into("<I", state, 8, uptime_ms)
        pack_into("<I", state, 36, self.received)
        state[56:58] = bytes([2, 2])  # HAL_CAN_STATE_LISTENING
        # No controller on the isolated bench. FILTER keeps listening throughout.
        if self.mask == NORMAL_MASK:
            state[58] = 1
        return bytes(state)

    def health(self):
        temporary = self.mask == PASSTHROUGH_MASK
        # A blank unit boots STOCK. FILTER requires an explicit selection.
        loaded = 1 if self.mask == STOCK_MASK or temporary else 0
        return pack("<8BHH", HEALTH_VERSION, 0x02, 1, MASK_MODES[self.mask], loaded,
                    SAVE_TEMPORARY if temporary else 0x80, int(temporary), 0,
                    self.mask, self.mask if temporary else 0)

    def diagnostic(self, data):
        if data == FLOW:
            for seq, i in enumerate(range(0, len(self.remaining), 7), 1):
                part = bytes([0x20 + seq]) + self.remaining[i:i+7].ljust(7, bytes(1))
                self.queue("A", Frame(RESPONSE, part), 0.010 * seq)
            self.remaining = b""
        else:
            payload = self.state() if data[1] == 2 else self.health()
            self.remaining = payload[6:]
            if MASK_MODES[self.mask] == 1:
                self.queue("A", Frame(STATUS, bytes(8)))
            # Allow one simulated main-loop interval for the first response.
            self.queue("A", Frame(RESPONSE, bytes([0x10, len(payload)]) + payload[:6]), 0.005)

    def send(self, side, frame):
        self.received += 1
        self.queue(side, replace(frame, echo=True))
        if frame.identifier == REQUEST:
            self.diagnostic(frame.data)
            return

        peer = OPPOSITE[side]
        if frame.data == bytes.fromhex("A100000100000003"):
            if self.scenario == "drop":
                return
            if self.scenario == "duplicate":
                self.queue(peer, frame)
            if self.scenario == "corrupt":
                frame = replace(frame, data=b"X" + frame.data[1:])
            if self.scenario == "error":
                frame = replace(frame, error=True)
            if self.scenario == "reorder":
                self.held = frame
                return
        self.queue(peer, frame)
        if self.held:
            self.queue(peer, self.held)
            self.held = None
