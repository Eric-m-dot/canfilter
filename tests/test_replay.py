"""End-to-end replay checks against a freshly built native gateway."""
from contextlib import redirect_stderr, redirect_stdout
import csv
from dataclasses import replace
import io
from itertools import product
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

from capture import Frame, format_frame, read_capture
import replay

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from bench import app
from bench.acc import analyze_acc
from bench.protocol import FLOW, REQUEST, RESPONSE, STATUS, query, request, snapshot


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
        # never a replacement for a forwarded factory frame.
        profiles = [('passthrough', 12, False, False)]
        if not self.reference_acc:
            profiles.extend([('normal', 15, True, True), ('stock', 13, False, True),
                             ('filter', 15, True, True)])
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

    def test_v1e_acc_compatibility_profiles(self):
        profiles = [('passthrough', 0x10, False)]
        if not self.reference_acc:
            profiles.extend([('filter', 0x60, True), ('stock', 0, False)])
        cells = list(product((1, 2), range(4), (1, 2)))
        inputs, mirrors = [], []
        for index, (acc_type, press, lockout) in enumerate(cells):
            # A fresh vehicle sample precedes each radar frame. Vary the
            # neighboring bits to catch masks that include DISTANCE or MINI_CAR.
            t = index * 30000
            bits = lockout << 5
            flags = (acc_type << 6) | ((index % 4) << 4) | press
            # Checksum seeds are the two address bytes plus DLC for each ID.
            pcm = bytes([0, bits, 0, 0, 0, 0, 0, (0xDC + bits) & 255])
            radar = bytes([0, 0, flags, 0, 0, 0, 0, (0x4E + flags) & 255])
            mirror = radar[:7] + bytes([(0xB4 + flags) & 255])
            inputs.append(Frame(t, 0, 0x1D3, False, False, 8, pcm))
            inputs.append(Frame(t + 1000, 1, 0x343, False, False, 8, radar))
            mirrors.append(Frame(t + 1000, 0, 0x2AA, False, False, 8, mirror))

        source = self.write('ingress', ''.join(format_frame(f) + '\n' for f in inputs))
        originals = [replace(f, bus=1 - f.bus) for f in inputs]
        for mode, mask, mirrored in profiles:
            with self.subTest(mode=mode):
                output = self.root / mode
                self.cli(source, '--mode', mode, '--output', output)
                frames = list(read_capture(output))
                self.assertEqual([f for f in frames if f.can_id not in (STATUS, 0x2AA)], originals)
                self.assertEqual([f for f in frames if f.can_id == 0x2AA], mirrors if mirrored else [])
                result = analyze_acc(source, output, mask)
                self.assertEqual(result['verdict'], 'PASS', result['reason'])
                self.assertCountEqual([(c['acc_type'], c['allow_long_press'], c['lockout'],
                                        c['seen'], c['matched'], c['verdict']) for c in result['cases']],
                                      [(*key, 1, 1, 'PASS') for key in cells])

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
        profiles = ['passthrough'] if self.reference_acc else ['stock', 'passthrough']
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
                self.assertFalse(any(f.can_id == 0x2AA for f in frames))

    def test_cancel_before_controller_continues_or_stops(self):
        # Both cases qualify at 70 ms and have identical inputs through 101 ms.
        # The FILTER deadline stays anchored at the 70 ms non-cancel. Only
        # another non-cancel can move it. The host reference releases at once.
        prefix = '''(0.000) can0 0B4#00000000000000BC
(0.001) can0 1D2#00000000000000DB
(0.002) can0 1D3#00000000000000DC
(0.003) can1 283#0000000000008C
(0.004) can1 344#0000010000000050
(0.010) can0 343#000040000000008E
(0.040) can0 343#000040000000008E
(0.070) can0 343#000040000000008E
(0.071) can1 343#000040000100008F
(0.100) can0 343#000040010000008F
(0.101) can1 343#000040000100008F
'''
        for name, command, expected in [('stops', '', [370000]),
                                        ('continues', '(0.130) can0 343#000040000000008E\n', [])]:
            with self.subTest(name=name):
                samples = [131000, 369000, 370000]
                source = self.write(name, prefix + command + ''.join(
                    f'(0.{t:06d}) can1 343#000040000100008F\n' for t in samples))
                path = self.root / (name + '.out')
                self.cli(source, '--start-ms', 3000, '--output', path)
                frames = list(read_capture(path))
                mirrors = [71000, 101000, *samples]
                if self.reference_acc:
                    expected = [101000, *samples] if name == 'stops' else [101000]
                elif name == 'stops':
                    mirrors.pop()  # Loss locks stock forwarding and stops identification.
                self.assertEqual([(f.bus, f.timestamp_us, f.data.hex()) for f in frames if f.can_id == 0x343],
                                 [(0, t, '000040000100008f') for t in expected])
                self.assertEqual([f.timestamp_us for f in frames if f.can_id == 0x2AA], mirrors)
                if not self.reference_acc:
                    self.assertEqual([f.data[7] & 31 for f in frames if f.can_id == STATUS],
                                     [13 if name == 'stops' else 7])

    def startup_trace(self, start_ms, commands, samples, ready_ms=0):
        # Drive the compiled gateway and read its actual ISO-TP state. Times
        # below are relative to start_ms, which is the initial gateway uptime.
        inputs = [(ready_ms, 0, 0x0B4, '00000000000000BC'), (ready_ms, 0, 0x1D2, '00000000000000DB'),
                  (ready_ms, 0, 0x1D3, '00000000000000DC'), (ready_ms, 1, 0x283, '0000000000008C'),
                  (ready_ms, 1, 0x344, '0000010000000050')]
        inputs.extend((ms, 0, 0x343, payload) for ms, payload in commands)
        inputs.extend((ms, 1, 0x343, '000040000100008F') for ms in samples)
        end = samples[-1] + 1
        inputs.extend([(end, 0, REQUEST, request(2).hex()), (end + 10, 0, REQUEST, FLOW.hex())])
        records = b''.join(replay.RECORD.pack(ms * 1000, identifier, bus, 0, 0, len(payload) // 2,
                                              bytes.fromhex(payload))
                           for ms, bus, identifier, payload in sorted(inputs))
        proc = subprocess.run([self.worker, 'filter', str(start_ms), '100'], cwd=self.root,
                              input=records, check=True, stdout=subprocess.PIPE)
        frames = list(replay.predictions(io.BytesIO(proc.stdout), 0))
        replies = iter(f.data for f in frames if f.bus == 0 and f.can_id == RESPONSE)
        state = query(2, lambda *_: None, replies.__next__)
        self.assertIsNone(next(replies, None))
        self.assertEqual(int.from_bytes(state[8:12], 'little'), (start_ms + end) % (1 << 32))
        self.assertEqual(state[2:4], bytes([0x64 if self.reference_acc else 0x60, 0]))
        for frame in frames:
            if frame.can_id in (0x343, 0x2AA):
                payload = '000040000100008F' if frame.can_id == 0x343 else '00004000010000F5'
                self.assertEqual(frame, Frame(frame.timestamp_us, 0, frame.can_id, False, False, 8,
                                              bytes.fromhex(payload)))
        originals = [f.timestamp_us for f in frames if f.can_id == 0x343]
        mirrors = [f.timestamp_us for f in frames if f.can_id == 0x2AA]
        return originals, mirrors, tuple(state[58:60])

    def test_qualification_independent_of_uptime(self):
        # Exercise the old deadline on both sides, a delayed first command
        # and an otherwise healthy sequence that crosses the HAL tick wrap.
        commands = [(t, '000040000000008E') for t in (10, 40, 70, 100, 130, 160)]
        samples = [11, 41, 71, 101, 131, 161]
        all_frames = [t * 1000 for t in samples]
        for start in (59929, 59930, 59931, 60000, 65000, 2**32 - 50):
            with self.subTest(start=start):
                observed = self.startup_trace(start, commands, samples)
                expected = ([], all_frames, (0, 0)) if self.reference_acc else (all_frames[:2], all_frames, (2, 0))
                self.assertEqual(observed, expected)

    def test_qualification_after_long_listening(self):
        # Actually run TIM6 and watchdog servicing past 60 seconds. Factory
        # traffic continues before and after the original cutoff.
        samples = [1, 59999, 60000, 64999, 65011, 65041, 65071, 65101]
        times = [t * 1000 for t in samples]
        commands = [(t, '000040000000008E') for t in (65010, 65040, 65070)]
        observed = self.startup_trace(0, commands, samples, ready_ms=65000)
        expected = (times[:4], times, (0, 0)) if self.reference_acc else (times[:6], times, (2, 0))
        self.assertEqual(observed, expected)

    def test_identical_radar_payloads_cannot_qualify(self):
        # Only the input controller distinguishes these byte-identical frames.
        # No assertion about the physical sender is possible from the payload.
        samples = [10, 40, 70, 101, 131, 161]
        times = [t * 1000 for t in samples]
        for count in range(4):
            with self.subTest(vehicle_frames=count):
                commands = [(t, '000040000100008F') for t in (100, 130, 160)[:count]]
                observed = self.startup_trace(65000, commands, samples)
                if self.reference_acc:
                    expected = (times[:3] if count else times, times, (0, 0))
                else:
                    expected = (times[:5], times, (2, 0)) if count == 3 else (times, times, (1, 0))
                self.assertEqual(observed, expected)

    def test_startup_without_controller(self):
        # A stream of valid cancel requests cannot claim control, even after
        # the former cutoff. Identification copies continue during listening.
        samples = [21, 51, 99, 100, 131, 161]
        times = [t * 1000 for t in samples]
        for commands in ([], [(t, '000040010000008F') for t in (20, 50, 80, 110, 140)]):
            with self.subTest(cancel_only=bool(commands)):
                observed = self.startup_trace(59900, commands, samples)
                expected = (times, times, (0, 0) if self.reference_acc else (1, 0))
                self.assertEqual(observed, expected)

    def test_startup_incomplete_stream(self):
        samples = [101, 131, 161]
        mirrors = [t * 1000 for t in samples]
        direct = '000040000000008E'
        for interruption in ('000040010000008F', '000040000000008F'):  # Cancel or bad checksum.
            with self.subTest(interruption=interruption):
                commands = [(10, direct), (40, direct), (70, interruption),
                            (100, direct), (130, direct), (160, direct)]
                observed = self.startup_trace(0, commands, samples)
                expected = ([], mirrors, (0, 0)) if self.reference_acc else (mirrors[:2], mirrors, (2, 0))
                self.assertEqual(observed, expected)

    def test_controller_loss_prevents_reacquisition(self):
        # The loss lock is independent of boot uptime. A cancel after
        # expiry must not trigger the late non-cancel indication.
        samples = [71, 369, 370, 381, 411, 441]
        commands = [(t, '000040000000008E') for t in (10, 40, 70, 380, 410, 440)]
        times = [t * 1000 for t in samples]
        for start in (0, 59700, 65000, 2**32 - 200):
            with self.subTest(start=start):
                cancel_only = self.startup_trace(start, commands[:3] + [(380, '000040010000008F')], samples)
                observed = self.startup_trace(start, commands, samples)
                if self.reference_acc:
                    self.assertEqual(cancel_only, (times[2:], times, (0, 0)))
                    self.assertEqual(observed, ([370000], times, (0, 0)))
                else:
                    self.assertEqual(cancel_only, (times[2:], times[:2], (4, 0)))
                    self.assertEqual(observed, (times[2:], times[:2], (4, 1)))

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
            profiles.append(("stock", 1, 0))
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
                    self.assertEqual(sample["health_version"], 1 if self.reference_acc else 6)
                    # The marker-only cold boot must remain in LISTENING
                    # for the full 130 s when automatic selection is enabled.
                    selection = 1 if not self.reference_acc and mask == 0x60 else 0
                    self.assertEqual(state[58:60], bytes([selection, 0]))
                    self.assertEqual((sample["mode"], sample["mask"]), (code, mask))
                    if code == 2:
                        self.assertEqual((health[5], health[10:12]), (0x83, bytes([0x10, 0])))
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

    def synthetic_acc(self, name, vehicle_frames, radar_frame, start_ms=0, radar_ms=10):
        # Construct synthetic inputs only. Observe the genuine ACC frame separately
        # from the optional mirror and any periodic status.
        source = self.write(name, f'''(0) can0 0B4#00000000000000BC
(0) can0 1D2#00000000000000DB
(0) can0 1D3#00000000000000DC
(0) can1 283#0000000000008C
(0) can1 344#0000010000000050
{vehicle_frames}
(0.{radar_ms:03d}) can1 343#{radar_frame}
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
            # Raw lockout 3 at startup. Include type 1 and 2 with long press 3.
            for payload in ('1234000000000094', '0000430000000091', '00008300000000d1'):
                with self.subTest(start=start, payload=payload):
                    actual = self.synthetic_acc(f'init{start}-{payload}', '(0) can0 1D3#006000000000003C',
                                                payload, start)
                    self.assertEqual(actual, [payload])

    def test_cancel_does_not_claim_direct_control(self):
        payload = '00504000000000de'
        actual = self.synthetic_acc('isolated', '''(0.005) can0 343#000040010000008F
(0.010) can0 343#000040010000008F''', payload)
        self.assertEqual(actual, [payload])
        actual = self.synthetic_acc('in_stream', '''(0.005) can0 343#000040000000008E
(0.035) can0 343#000040000000008E
(0.065) can0 343#0000400200000090
(0.070) can0 343#000040010000008F
(0.070) can0 343#000040010000008F''', payload, radar_ms=70)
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
        version_flags = '0100' if self.reference_acc else '0602'
        expected = self.write('reply', f'(0.005000) can0 2A9#100C{version_flags}01010080\n')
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
