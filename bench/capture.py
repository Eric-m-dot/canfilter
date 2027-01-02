"""Streaming, file-only classic CAN capture I/O for replay and bench review.

Read timestamped candump -L text or, for .csv paths, the exact CSV_HEADER
below. CSV timestamps are integer microseconds. Bus is 0/1 or the configured
interface, ID and data are hexadecimal, flags are 0/1 and DLC is decimal.
Remote frames have an empty data field and retain their requested DLC.
"""
import csv
from dataclasses import dataclass
from pathlib import Path
import re
from typing import Iterator


CSV_HEADER = ('timestamp_us', 'bus', 'can_id', 'extended', 'remote', 'dlc', 'data')
DEFAULT_INTERFACES = ('can0', 'can1')
_DUMP = re.compile(r'\(([0-9]+)(?:\.([0-9]{1,6}))?\)\s+(\S+)\s+([0-9a-fA-F]{3}|[0-9a-fA-F]{8})#(\S*)')


@dataclass(frozen=True)
class Frame:
    timestamp_us: int
    bus: int
    can_id: int
    extended: bool
    remote: bool
    dlc: int
    data: bytes

    def __post_init__(self):
        if not 0 <= self.timestamp_us < 1 << 64:
            raise ValueError('timestamp outside unsigned 64-bit range')
        if self.bus not in (0, 1):
            raise ValueError('bus must be 0 or 1')
        if not 0 <= self.can_id <= (0x1FFFFFFF if self.extended else 0x7FF):
            raise ValueError('CAN ID exceeds its width or contains unsupported flags')
        if not 0 <= self.dlc <= 8:
            raise ValueError('classic CAN DLC must be 0 through 8')
        if len(self.data) != (0 if self.remote else self.dlc):
            raise ValueError('payload length does not match DLC and remote flag')


def _interfaces(names):
    if (len(names) != 2 or names[0] == names[1] or
            any(not re.fullmatch(r'[^\s,#]+', name) or name in ('0', '1') for name in names)):
        raise ValueError('provide two distinct nonnumeric interface names without spaces, commas or #')
    return {name: bus for bus, name in enumerate(names)}


def _bus(name, mapping):
    if name not in mapping:
        raise ValueError(f'unknown interface {name!r}')
    return mapping[name]


def _data(text):
    if not re.fullmatch(r'(?:[0-9a-fA-F]{2}){0,8}', text):
        raise ValueError('expected zero through eight contiguous hex bytes')
    return bytes.fromhex(text)


def _dump_frame(line, mapping):
    match = _DUMP.fullmatch(line)
    if not match:
        raise ValueError('expected a timestamped candump -L record with a 3- or 8-digit ID')
    seconds, fraction, interface, identifier, text = match.groups()
    timestamp = int(seconds) * 1_000_000 + int((fraction or '').ljust(6, '0'))
    if text.startswith('#'):
        raise ValueError('CAN FD is unsupported')
    remote = bool(re.fullmatch('[Rr][0-8]?', text))
    payload = b'' if remote else _data(text)
    dlc = int(text[1:] or '0') if remote else len(payload)
    return Frame(timestamp, _bus(interface, mapping), int(identifier, 16),
                 len(identifier) == 8, remote, dlc, payload)


def _csv_frame(row, mapping):
    if len(row) != len(CSV_HEADER):
        raise ValueError('expected seven CSV fields')
    stamp, bus, identifier, extended, remote, dlc, text = row
    if not re.fullmatch('[0-9]+', stamp):
        raise ValueError('timestamp_us must be nonnegative integer microseconds')
    if not re.fullmatch(r'(?:0[xX])?[0-9a-fA-F]{1,8}', identifier):
        raise ValueError('can_id must be hexadecimal')
    if extended not in ('0', '1') or remote not in ('0', '1'):
        raise ValueError('extended and remote must be 0 or 1')
    if not re.fullmatch('[0-8]', dlc):
        raise ValueError('classic CAN DLC must be 0 through 8')
    number = int(bus) if bus in ('0', '1') else _bus(bus, mapping)
    return Frame(int(stamp), number, int(identifier, 16), extended == '1',
                 remote == '1', int(dlc), _data(text))


def read_capture(path, interfaces=DEFAULT_INTERFACES) -> Iterator[Frame]:
    """Yield frames in file order. Equal timestamps preserve the original tie order."""
    path = Path(path)
    mapping = _interfaces(interfaces)
    is_csv = path.suffix.lower() == '.csv'
    need_header = is_csv
    previous = -1
    with path.open(encoding='utf-8-sig') as stream:
        for number, raw in enumerate(stream, 1):
            line = raw.strip()
            if not line or line.startswith('#'):
                continue
            try:
                if is_csv:
                    row = next(csv.reader([line], strict=True))
                    if need_header:
                        if tuple(row) != CSV_HEADER:
                            raise ValueError(f'expected CSV header {",".join(CSV_HEADER)}')
                        need_header = False
                        continue
                    frame = _csv_frame(row, mapping)
                else:
                    frame = _dump_frame(line, mapping)
                if frame.timestamp_us < previous:
                    raise ValueError('capture timestamps moved backwards')
            except (ValueError, csv.Error) as error:
                raise ValueError(f'{path}:{number}: {error}') from error
            previous = frame.timestamp_us
            yield frame
    if need_header:
        raise ValueError(f'{path}:1: missing CSV header')


def format_frame(frame, interfaces=DEFAULT_INTERFACES):
    """Return a single candump -L line without a trailing newline."""
    _interfaces(interfaces)
    seconds, fraction = divmod(frame.timestamp_us, 1_000_000)
    identifier = f'{frame.can_id:08X}' if frame.extended else f'{frame.can_id:03X}'
    payload = ('R' + (str(frame.dlc) if frame.dlc else '')) if frame.remote else frame.data.hex().upper()
    return f'({seconds}.{fraction:06d}) {interfaces[frame.bus]} {identifier}#{payload}'
