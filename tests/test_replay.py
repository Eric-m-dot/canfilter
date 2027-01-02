"""End-to-end replay checks against a freshly built native gateway."""
from contextlib import redirect_stderr, redirect_stdout
import csv
from dataclasses import replace
import io
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

from capture import Frame, format_frame, read_capture
import replay

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from bench import app
from bench.protocol import FLOW, REQUEST, RESPONSE, STATUS, query, snapshot


FIXTURES = Path(__file__).resolve().parent / 'fixtures'


class ReplayTests(unittest.TestCase):
    worker = None
    reference_acc = False

    @classmethod
    def setUpClass(cls):
        if cls.worker is None:
            directory = tempfile.TemporaryDirectory()
            cls.addClassCleanup(directory.cleanup)
            cls.worker = replay.build(replay.compiler(), directory.name, 'replay_gateway',
                                      replay.GATEWAY, False, reference_acc=cls.reference_acc)

    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)

    def write(self, name, text):
        path = self.root / name
        path.write_text(text, encoding='utf-8')
        return path

    def cli(self, *args, failure=None):
        log = io.StringIO()
        with redirect_stdout(log), redirect_stderr(log):
            result = replay.main([str(arg) for arg in args], self.worker)
        self.assertEqual(result, 1 if failure else 0, log.getvalue())
        if failure:
            self.assertIn(failure, log.getvalue())
        return log.getvalue()

    def normal_input(self):
        # The original synthetic fixture predates vehicle checksum validation.
        # Supply the three known test checksums without changing the fixture.
        checksums = {0x0B4: 0x57, 0x1D2: 0xDB, 0x1D3: 0xDC}
        frames = []
        for frame in read_capture(FIXTURES / 'normal.candump'):
            if frame.bus == 0 and frame.can_id in checksums:
                frame = replace(frame, data=frame.data[:-1] + bytes([checksums[frame.can_id]]))
            frames.append(format_frame(frame))
        return self.write('normal-input', '\n'.join(frames) + '\n')

    def test_normal_output(self):
        source = self.normal_input()
        # Specify the two valid radar samples independently of the gateway.
        # Only the first precedes the PCS hold. The historical path rewrites
        # that sample and submits its mirrors before the originals.
        frames = []
        for frame in read_capture(source):
            forwarded = replace(frame, bus=1 - frame.bus)
            if frame.timestamp_us == 12200001:
                frames.append(Frame(frame.timestamp_us, 0, STATUS, False, False, 8,
                                    bytes.fromhex('52000000000000DE')))
            if frame.can_id == 0x343 and frame.timestamp_us in (12030001, 12190001):
                mirror = replace(forwarded, can_id=0x2AA, data=bytes.fromhex('0000800000000034'))
                if self.reference_acc and frame.timestamp_us == 12030001:
                    forwarded = replace(forwarded, data=bytes.fromhex('000041000000008F'))
                frames.extend((mirror, forwarded) if self.reference_acc else (forwarded, mirror))
            else:
                frames.append(forwarded)
        expected = self.write('expected', ''.join(format_frame(f) + '\n' for f in frames))
        out = self.root / 'output.candump'
        summary = self.cli(source, '--expect', expected, '--output', out)
        self.assertIn('12 received, 15 submitted', summary)
        self.assertEqual(list(read_capture(expected)), list(read_capture(out)))

    def test_factory_acc_profiles(self):
        # Independently check both buses. A mirror is additional identification,
        # never a replacement for a factory frame in either passthrough mode.
        profiles = [('passthrough', 12, False, False)]
        if not self.reference_acc:
            profiles.extend([('normal', 15, True, True), ('stock', 13, False, True),
                             ('stock-mirror', 14, True, False)])
        source = self.normal_input()
        originals = [(f.timestamp_us, f.data) for f in read_capture(source) if f.can_id == 0x343]
        for profile, count, mirror, status in profiles:
            with self.subTest(profile=profile):
                path = self.root / profile
                self.cli(source, '--mode', profile, '--output', path)
                frames = list(read_capture(path))
                self.assertEqual(len(frames), count)
                self.assertEqual([(f.timestamp_us, f.data) for f in frames if f.bus == 0 and f.can_id == 0x343],
                                 originals)
                self.assertEqual([(f.timestamp_us, f.data.hex()) for f in frames if f.bus == 0 and f.can_id == 0x2AA],
                                 [(t, '0000800000000034') for t in (12030001, 12190001)] if mirror else [])
                self.assertEqual(any(f.can_id == STATUS for f in frames), status)
                self.assertFalse(any(f.can_id == 0x2FF for f in frames))

    def test_stock_and_passthrough_directions(self):
        # A factory-only capture can make these profiles look identical.
        # Include vehicle-side control traffic and time for a status tick.
        source = self.write('directions', '''(0.000) can0 343#000040010000008F
(0.001) can0 2A2#00004001000000ED
(0.002) can0 2A3#0000010000000050
(0.003) can0 283#0000000000008C
(0.004) can0 344#0000010000000050
(0.005) can0 123#0102
(0.006) can1 343#00008000000000CE
(0.007) can1 283#0000000000008C
(0.008) can1 344#0000010000000050
''')
        profiles = ['passthrough'] if self.reference_acc else ['stock', 'passthrough', 'stock-mirror']
        for mode in profiles:
            with self.subTest(mode=mode):
                path = self.root / mode
                self.cli(source, '--mode', mode, '--tail-ms', 210, '--output', path)
                frames = list(read_capture(path))
                self.assertEqual([(f.timestamp_us, f.bus, f.can_id, f.data) for f in frames
                                  if f.can_id not in (STATUS, 0x2AA)],
                                 [(f.timestamp_us, 1 - f.bus, f.can_id, f.data) for f in read_capture(source)
                                  if mode != 'stock' or f.bus == 1 or f.can_id == 0x123])
                self.assertEqual([(f.bus, f.timestamp_us) for f in frames if f.can_id == STATUS],
                                 [(0, 200000)] if mode == 'stock' else [])
                self.assertEqual([(f.bus, f.data.hex()) for f in frames if f.can_id == 0x2AA],
                                 [(0, '0000800000000034')] if mode == 'stock-mirror' else [])

    def test_cancel_before_controller_continues_or_stops(self):
        # Both cases have identical inputs through 41 ms. The filter has no
        # way to know at 41 ms whether the next direct command will arrive.
        # The FILTER deadline stays anchored at the 10 ms non-cancel. Only
        # another non-cancel can move it. The host reference releases at once.
        prefix = '''(0.000) can0 0B4#00000000000000BC
(0.001) can0 1D2#00000000000000DB
(0.002) can0 1D3#00000000000000DC
(0.003) can1 283#0000000000008C
(0.004) can1 344#0000010000000050
(0.010) can0 343#000040000000008E
(0.011) can1 343#000040000100008F
(0.040) can0 343#000040010000008F
(0.041) can1 343#000040000100008F
'''
        for name, command, expected in [('stops', '', [310000]),
                                        ('continues', '(0.070) can0 343#000040000000008E\n', [])]:
            with self.subTest(name=name):
                samples = [71000, 309000, 310000]
                source = self.write(name, prefix + command + ''.join(
                    f'(0.{t:06d}) can1 343#000040000100008F\n' for t in samples))
                path = self.root / (name + '.out')
                self.cli(source, '--start-ms', 3000, '--output', path)
                frames = list(read_capture(path))
                if self.reference_acc:
                    expected = [41000, *samples] if name == 'stops' else [41000]
                self.assertEqual([(f.bus, f.timestamp_us, f.data.hex()) for f in frames if f.can_id == 0x343],
                                 [(0, t, '000040000100008f') for t in expected])
                self.assertEqual([f.timestamp_us for f in frames if f.can_id == 0x2AA], [11000, 41000, *samples])
                if not self.reference_acc:
                    self.assertEqual([f.data[7] & 31 for f in frames if f.can_id == STATUS],
                                     [19 if name == 'stops' else 13])

    def test_bench_plan_against_native_firmware(self):
        # Replay only the app's synthetic submissions. All replies and status
        # below come from the compiled gateway, independently of the Python model.
        report, result = app.run(app.Config(), output=self.root)
        self.assertEqual(result["verdict"], "PASS")
        self.assertEqual(result["startup"]["verdict"], "PASS")
        records = bytearray()
        expected = []
        flow_times = []
        with report.with_name("frames.csv").open(newline="") as trace:
            for row in csv.DictReader(trace):
                if row["event"] != "submit":
                    continue
                bus = int(row["port"] == "B")
                identifier, data = int(row["can_id"], 16), bytes.fromhex(row["data_hex"])
                records.extend(replay.RECORD.pack(int(row["elapsed_us"]), identifier, bus, 0, 0, 8, data))
                if identifier != REQUEST:
                    expected.append((1 - bus, identifier, data))
                elif data == FLOW:
                    flow_times.append(int(row["elapsed_us"]))
        self.assertEqual(len(expected), 400)
        profiles = [("normal", 1, 0x64 if self.reference_acc else 0x60), ("passthrough", 2, 0x10)]
        if not self.reference_acc:
            profiles.extend([("stock", 1, 0), ("stock-mirror", 5, 0xB0)])
        for mode, code, mask in profiles:
            with self.subTest(mode=mode):
                # Start the gateway at boot, including the 120 s healthy checkpoint.
                proc = subprocess.run([self.worker, mode, "0", "100"], cwd=self.root,
                                      input=records, check=True, stdout=subprocess.PIPE)
                frames = list(replay.predictions(io.BytesIO(proc.stdout), 0))
                self.assertTrue(all(f.dlc == 8 and not f.remote and not f.extended for f in frames))
                self.assertEqual([(f.bus, f.can_id, f.data) for f in frames
                                  if f.can_id not in (RESPONSE, STATUS)], expected)
                self.assertEqual(any(f.can_id == STATUS for f in frames), code == 1)
                # Simulated flow control must never precede the gateway's first reply.
                first_frames = [f.timestamp_us for f in frames if f.can_id == RESPONSE and f.data[0] == 0x10]
                self.assertEqual(len(first_frames), len(flow_times))
                self.assertTrue(all(first <= flow for first, flow in zip(first_frames, flow_times)))
                replies = iter(f.data for f in frames if f.bus == 0 and f.can_id == RESPONSE)

                def read(service):
                    return query(service, lambda *_: None, replies.__next__)

                startup = []
                for i in range(14):
                    health, state = read(3), read(2)
                    sample = snapshot("startup", state, health)
                    self.assertEqual(sample["health_version"], 1 if self.reference_acc else 3)
                    self.assertEqual((sample["mode"], sample["mask"]), (code, mask))
                    if code == 5:
                        self.assertEqual((health[5], health[10:12]), (0x83, bytes([0xB0, 0])))
                    self.assertEqual((sample["revision"], sample["starts"], sample["blocked"]),
                                     ("01020304", 1, 0))
                    self.assertEqual((sample["can1"], sample["can2"]), (2, 2))
                    # Health request + flow, then state request at the snapshot.
                    # No ordinary traffic may precede the final startup sample.
                    self.assertEqual(sample["received"], 4 * i + 3)
                    startup.append(sample["uptime_ms"])
                    # State byte 1 clears at the healthy checkpoint in normal mode.
                    # Passthrough always reports its own state code.
                    expected_crash = int(sample["uptime_ms"] < 120000) if code == 1 else 2
                    self.assertEqual(state[1], expected_crash)
                self.assertTrue(all(a < b for a, b in zip(startup, startup[1:])))
                self.assertGreaterEqual(startup[-1] - startup[0], 130000)

                for n in (100, 100, 200):
                    health = read(3)
                    before = snapshot("before", read(2), health)
                    after = snapshot("after", read(2), read(3))
                    self.assertEqual((before["mode"], after["mode"]), (code, code))
                    self.assertEqual(after["received"] - before["received"], n + 2)
                    self.assertGreater(after["uptime_ms"], before["uptime_ms"])
                self.assertIsNone(next(replies, None))

    def test_passthrough_across_tick_wrap(self):
        self.cli(FIXTURES / 'passthrough.csv', '--mode', 'passthrough',
                 '--start-ms', 2**32 - 16, '--expect', FIXTURES / 'passthrough.expected.candump')

    def test_input_age_boundary_across_tick_wrap(self):
        # Only the historical reference rewrites a frame with fresh inputs.
        path = self.write('age', '''(0) can0 0B4#0000000000138857
(0) can0 1D2#00000000000000DB
(0) can0 1D3#00000000000000DC
(0) can1 283#0000000000008C
(0) can1 344#0000010000000050
(0.499999) can1 343#00008000000000CE
(0.500000) can1 343#00008000000000CE
''')
        output = self.root / 'predicted'
        self.cli(path, '--start-ms', 2**32 - 100, '--output', output)
        frames = list(read_capture(output))
        first = '000041000000008f' if self.reference_acc else '00008000000000ce'
        self.assertEqual([(f.timestamp_us, f.data.hex()) for f in frames if f.can_id == 0x343],
                         [(499999, first), (500000, '00008000000000ce')])
        self.assertEqual([f.timestamp_us for f in frames if f.can_id == 0x2A8], [200000, 400000])

    def synthetic_acc(self, name, vehicle_frames, radar_frame, start_ms=0):
        # Construct synthetic inputs only. Observe the genuine ACC frame separately
        # from the optional mirror and any periodic status.
        source = self.write(name, f'''(0) can0 0B4#00000000000000BC
(0) can0 1D2#00000000000000DB
(0) can0 1D3#00000000000000DC
(0) can1 283#0000000000008C
(0) can1 344#0000010000000050
{vehicle_frames}
(0.010) can1 343#{radar_frame}
''')
        out = self.root / (name + '.out')
        self.cli(source, '--start-ms', start_ms, '--output', out)
        frames = [f for f in read_capture(out) if f.bus == 0]
        self.assertEqual(sum(f.can_id == 0x2AA for f in frames), 1)
        return [f.data.hex() for f in frames if f.can_id == 0x343]

    def test_hybrid_frame_format(self):
        # Low-speed type 2 puts the speed-lockout mask on the exercised path.
        for i, (frame, hybrid) in enumerate([
            ('can0 245#0102030456', True), ('can0 245#0102030457', False),
            ('can0 245#01020304', False), ('can1 245#0102030456', False),
            ('can0 00000245#0102030456', False), ('can0 245#R5', False),
            ('can0 245#0102030405060708', True),
        ]):
            with self.subTest(frame=frame):
                actual = self.synthetic_acc(f'hybrid{i}', '(0) ' + frame, '0000A0200000000E')
                legacy = '00006120000000cf' if hybrid else '000041000000008f'
                self.assertEqual(actual, [legacy if self.reference_acc else '0000a0200000000e'])

    def test_initialization_keeps_factory_payload(self):
        for start in (0, 800, 1800, 5000):
            with self.subTest(start=start):
                payload = '1234000000000094'
                actual = self.synthetic_acc(f'init{start}', '(0) can0 1D3#006000000000003C',
                                            payload, start)
                self.assertEqual(actual, [payload])

    def test_cancel_does_not_claim_direct_control(self):
        payload = '00504000000000de'
        actual = self.synthetic_acc('isolated', '''(0.005) can0 343#000040010000008F
(0.010) can0 343#000040010000008F''', payload)
        self.assertEqual(actual, [payload])
        actual = self.synthetic_acc('in_stream', '''(0.005) can0 343#0000400200000090
(0.010) can0 343#000040010000008F
(0.010) can0 343#000040010000008F''', payload)
        self.assertEqual(actual, [payload] if self.reference_acc else [])

    def test_timestamp_tolerance_only(self):
        path = self.write('input', '(1.000001) vehicle 010#AA\n')
        names = ['--interfaces', 'vehicle', 'radar']
        expected = self.write('expected.csv',
                              'timestamp_us,bus,can_id,extended,remote,dlc,data\n1000006,radar,010,0,0,1,AA\n')
        self.cli(path, *names, '--expect', expected, '--tolerance-us', 5)
        self.cli(path, *names, '--expect', expected, '--tolerance-us', 4, failure='output frame 1')
        for suffix in ('vehicle 010#AA', 'radar 00000010#AA', 'radar 010#AB', 'radar 011#AA',
                       'radar 010#R1', 'radar 010#AABB'):
            with self.subTest(suffix=suffix):
                other = self.write('other', f'(1.000001) {suffix}\n')
                self.cli(path, *names, '--expect', other, '--tolerance-us', 1000,
                         failure='output frame 1')

    def test_order_and_frame_count(self):
        path = self.write('input', '(1) can0 010#01\n(1) can0 010#02\n')
        for order, index in [('21', 1), ('1', 2), ('122', 3)]:
            with self.subTest(order=order):
                expected = self.write('expected', ''.join(f'(1) can1 010#0{n}\n' for n in order))
                self.cli(path, '--expect', expected, failure=f'output frame {index}')

    def test_consumed_frame(self):
        source = self.write('input', '(0) can0 343#00008000000000CE\n')
        expected = self.write('empty', '')
        self.assertIn('0 submitted', self.cli(source, '--expect', expected))

    def test_diagnostic_response_waits_for_main_loop(self):
        source = self.write('query', '(0) can0 2A1#0103000000000000\n')
        version = 1 if self.reference_acc else 3
        expected = self.write('reply', f'(0.005000) can0 2A9#100C{version:02X}0001010080\n')
        self.cli(source, '--tail-ms', 4, failure='still queued')
        self.cli(source, '--tail-ms', 5, '--expect', expected)

    def test_invalid_inputs_and_existing_output(self):
        out = self.root / 'predicted'
        for contents, message in [('', 'no frames'), ('(1) can0 123#AA\n(0) can0 123#BB', 'backwards'),
                                  ('(2) can0 2A0#0000000000000000', 'reserved'),
                                  ('(0) can0 000#\n(4294968) can1 000#', 'tick cycle')]:
            path = self.write('input', contents)
            self.cli(path, '--output', out, failure=message)
            self.assertFalse(out.exists())
        path = self.write('input', '(1) can0 123#AA\n')
        self.cli(path, '--output', path, failure='Replay failed')
        self.assertEqual(path.read_text(), '(1) can0 123#AA\n')
        self.cli(path, '--start-ms', 2**32, failure='--start-ms')
        self.cli(path, '--tail-ms', -1, failure='--tail-ms')
        self.cli(path, '--tolerance-us', 1, failure='--tolerance-us')


if __name__ == '__main__':
    if '--reference-acc' in sys.argv:
        ReplayTests.reference_acc = True
        sys.argv.remove('--reference-acc')
    if len(sys.argv) > 1 and not sys.argv[1].startswith('-'):
        ReplayTests.worker = Path(sys.argv.pop(1)).resolve()
    unittest.main()
