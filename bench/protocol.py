"""The complete transmit vocabulary of the bench application."""
from dataclasses import dataclass
from struct import unpack_from

BITRATE = 500_000
STARTUP_SECONDS = 130
STOCK_MASK = 0x0000
NORMAL_MASK = 0x0060  # FILTER. Both persistent profiles use operating mode 1.
PASSTHROUGH_MASK = 0x0010
MASK_MODES = {STOCK_MASK: 1, NORMAL_MASK: 1, PASSTHROUGH_MASK: 2}
MASK_NAMES = {STOCK_MASK: "STOCK (factory ACC)", NORMAL_MASK: "FILTER (automatic)",
              PASSTHROUGH_MASK: "PASSTHRU (temporary)"}
MASK_HELP = ", ".join(f"0x{mask:04X} {name}" for mask, name in MASK_NAMES.items())
HEALTH_VERSION = 6
SELECTIONS = ("DISABLED", "LISTENING", "FILTER", "STOCK_TIMEOUT", "STOCK_LOSS", "STOCK_RESET")
SAVE_TEMPORARY = 0x83
IDS = {"A": 0x123, "B": 0x456}
OPPOSITE = {"A": "B", "B": "A"}
REQUEST, RESPONSE, STATUS = 0x2A1, 0x2A9, 0x2A8
LENGTHS = {2: 60, 3: 12}
FLOW = bytes.fromhex("30000A0000000000")  # One block, 10 ms separation.
SCENARIOS = ("pass", "drop", "duplicate", "corrupt", "reorder", "error")


class Interrupted(Exception):
    """The available evidence is insufficient to complete this check."""


@dataclass(frozen=True)
class Frame:
    identifier: int
    data: bytes
    dlc: int = 8
    extended: bool = False
    remote: bool = False
    fd: bool = False
    error: bool = False
    echo: bool = False

    def classic(self):
        return (self.dlc == len(self.data) == 8 and not
                (self.extended or self.remote or self.fd or self.error or self.echo))


@dataclass(frozen=True)
class Stream:
    source: str
    tag: bytes
    count: int

    def frame(self, number):
        return Frame(IDS[self.source], self.tag + number.to_bytes(4, "big"))


CALIBRATION = {
    "C1": (Stream("A", bytes.fromhex("A1000000"), 10),),
    "C2": (Stream("B", bytes.fromhex("B2000000"), 10),),
}
FORWARDING = {
    "S1": (Stream("A", bytes.fromhex("A1000001"), 100),),
    "S2": (Stream("B", bytes.fromhex("B2000002"), 100),),
    "S3": (Stream("A", bytes.fromhex("A1000003"), 100),
           Stream("B", bytes.fromhex("B2000003"), 100)),
}


def request(service):
    if service not in LENGTHS:
        raise ValueError("Unsupported diagnostic service")
    return bytes([1, service]) + bytes(6)


def permitted(side, frame, calibration):
    if not frame.classic():
        return False
    if not calibration and frame.identifier == REQUEST:
        return side == "A" and frame.data in (request(2), request(3), FLOW)
    cases = CALIBRATION if calibration else FORWARDING
    number = int.from_bytes(frame.data[4:], "big")
    return any(side == stream.source and number < stream.count and frame == stream.frame(number)
               for group in cases.values() for stream in group)


def query(service, send, receive):
    """Read the fixed-length state or health reply, including offline references."""
    send("A", Frame(REQUEST, request(service)))
    first = receive()
    length = LENGTHS[service]
    if first[:2] != bytes([0x10, length]):
        raise Interrupted("Unexpected diagnostic length or first frame.")
    send("A", Frame(REQUEST, FLOW))
    payload = bytearray(first[2:])
    seq = 1
    while len(payload) < length:
        part = receive()
        if part[0] != 0x20 + seq:
            raise Interrupted("Diagnostic sequence mismatch.")
        payload.extend(part[1:])
        seq += 1
    versions = (1, 2, 3, 4, 5, HEALTH_VERSION) if service == 3 else (1,)
    if payload[0] not in versions:
        raise Interrupted("Unsupported diagnostic format.")
    return bytes(payload[:length])


def snapshot(stage, state, health):
    if state[2:4] != health[8:10]:
        raise Interrupted("State and health feature masks disagree.")
    selection = {}
    # Health v5 added selection fields. Only v5 could emit STOCK_TIMEOUT.
    if health[0] in (5, HEALTH_VERSION):
        reserved = health[0] == HEALTH_VERSION and state[58] == 3
        if reserved or state[58] >= len(SELECTIONS) or state[59] & ~1:
            raise Interrupted("Unknown startup selection or late command flags.")
        selection = dict(startup_selection=SELECTIONS[state[58]], late_command=bool(state[59]))
    return dict(stage=stage, revision=state[4:8].hex(), health_version=health[0],
                mode=health[3], crash_state=state[1],
                can1=state[56], can2=state[57],
                loaded=health[4], save_result=health[5], sequence=health[6], blocked=health[7],
                requested_mask=int.from_bytes(health[10:12], "little"),
                starts=health[2], reset_flags=health[1], mask=int.from_bytes(health[8:10], "little"),
                **selection,
                **{name: unpack_from("<I", state, offset)[0] for name, offset in (
                    ("uptime_ms", 8), ("rx_errors", 28), ("send_errors", 32),
                    ("received", 36), ("can_errors", 48), ("overflows", 52))})
