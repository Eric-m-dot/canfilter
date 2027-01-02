"""Replay a two-bus ingress capture against the host build of the STM32 gateway."""
import argparse
from dataclasses import replace
from itertools import zip_longest
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

from capture import DEFAULT_INTERFACES, Frame, format_frame, read_capture
from run import GATEWAY, build, compiler


# Host-local binary exchange with replay_gateway.c, no implicit padding.
RECORD = struct.Struct('=QIBBBB8s')


def prepare(path, interfaces, stream, tail_ms):
    origin = None
    counts = [0, 0]
    for index, frame in enumerate(read_capture(path, interfaces), 1):
        if origin is None:
            origin = frame.timestamp_us
        elapsed = frame.timestamp_us - origin
        if elapsed // 1000 + tail_ms >= 1 << 32:
            raise ValueError(f'input frame {index} exceeds one 32-bit tick cycle')
        if (frame.bus == 0 and not frame.extended and not frame.remote
                and frame.can_id == 0x2A0 and frame.dlc == 8):
            raise ValueError(f'input frame {index} uses reserved reset/configuration ID 2A0')
        stream.write(RECORD.pack(elapsed, frame.can_id, frame.bus, frame.extended,
                                 frame.remote, frame.dlc, frame.data))
        counts[frame.bus] += 1
    if origin is None:
        raise ValueError('input capture has no frames')
    stream.seek(0)
    return origin, counts


def predictions(stream, origin):
    stream.seek(0)
    for record in iter(lambda: stream.read(RECORD.size), b''):
        if len(record) != RECORD.size:
            raise ValueError('truncated gateway output')
        elapsed, identifier, bus, extended, remote, dlc, data = RECORD.unpack(record)
        yield Frame(origin + elapsed, bus, identifier, bool(extended), bool(remote),
                    dlc, b'' if remote else data[:dlc])


def compare(actual, expected, interfaces, tolerance):
    def describe(frame):
        return format_frame(frame, interfaces) if frame else '<end of capture>'

    for index, (got, want) in enumerate(zip_longest(actual, expected), 1):
        if (got is None or want is None or abs(got.timestamp_us - want.timestamp_us) > tolerance
                or replace(got, timestamp_us=want.timestamp_us) != want):
            raise ValueError(f'output frame {index} differs\n'
                             f'  expected  {describe(want)}\n  actual    {describe(got)}')


def replay(args, worker=None):
    """Run a fresh gateway process per capture. Keep long traces off the Python heap."""
    if not 0 <= args.start_ms < 1 << 32:
        raise ValueError('--start-ms must fit an unsigned 32-bit tick')
    if not 0 <= args.tail_ms < 1 << 32:
        raise ValueError('--tail-ms must fit an unsigned 32-bit duration')
    if args.tolerance_us < 0 or (args.tolerance_us and not args.expect):
        raise ValueError('--tolerance-us requires --expect and a nonnegative value')
    if args.output and args.output.suffix.lower() == '.csv':
        raise ValueError('--output writes candump text, use a .candump path')

    with tempfile.TemporaryDirectory(prefix='canfilter-replay-') as tmp, \
            tempfile.TemporaryFile(dir=tmp) as source, tempfile.TemporaryFile(dir=tmp) as result:
        origin, received = prepare(args.capture, args.interfaces, source, args.tail_ms)
        if worker is None:
            worker = build(compiler(), tmp, 'replay_gateway', GATEWAY, False)
        process = subprocess.run([worker, args.mode, str(args.start_ms), str(args.tail_ms)],
                                 cwd=tmp, stdin=source, stdout=result, stderr=subprocess.PIPE)
        if process.returncode:
            reason = process.stderr.decode(errors='replace').strip()
            raise ValueError(reason or f'gateway worker exited with code {process.returncode}')
        if args.expect:
            compare(predictions(result, origin), read_capture(args.expect, args.interfaces),
                    args.interfaces, args.tolerance_us)
        submitted = [0, 0]
        for frame in predictions(result, origin):
            submitted[frame.bus] += 1
        if args.output:
            with args.output.open('x', encoding='utf-8', newline='\n') as out:
                for frame in predictions(result, origin):
                    print(format_frame(frame, args.interfaces), file=out)
        return received, submitted


def arguments(argv):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('capture', type=Path, help='ingress only, candump -L text or .csv')
    parser.add_argument('--mode', choices=['filter', 'stock', 'passthrough', 'normal'], default='filter',
                        help='Offline replay profile. The legacy name normal aliases filter.')
    parser.add_argument('--interfaces', nargs=2, metavar=('VEHICLE', 'RADAR'),
                        default=DEFAULT_INTERFACES, help='interface names in bus order')
    parser.add_argument('--start-ms', type=int, default=0, help='initial HAL tick, default 0')
    parser.add_argument('--tail-ms', type=int, default=0, help='simulate silence after the final input')
    parser.add_argument('--output', type=Path, help='create a new candump file of predicted submissions')
    parser.add_argument('--expect', type=Path, help='compare with ordered expected output frames')
    parser.add_argument('--tolerance-us', type=int, default=0, help='allowed time error per expected frame')
    return parser.parse_args(argv)


def main(argv=None, worker=None):
    args = arguments(argv)
    try:
        received, submitted = replay(args, worker)
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        print(f'Replay failed: {error}', file=sys.stderr)
        return 1
    print(f'Offline {args.mode} replay, {sum(received)} received, {sum(submitted)} submitted')
    for bus, name in enumerate(args.interfaces):
        print(f'  {name}  RX {received[bus]}  TX {submitted[bus]}')
    if args.expect:
        print(f'Matched {args.expect} within {args.tolerance_us} us per frame')
    return 0


if __name__ == '__main__':
    sys.exit(main())
