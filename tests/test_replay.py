"""End-to-end replay checks against a freshly built native gateway."""
from contextlib import redirect_stderr, redirect_stdout
import csv
import io
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

from capture import read_capture
import replay

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from bench import app
from bench.protocol import FLOW, REQUEST, RESPONSE, STATUS, query, snapshot


FIXTURES = Path(__file__).resolve().parent / 'fixtures'


class ReplayTests(unittest.TestCase):
    worker = None

    @classmethod
    def setUpClass(cls):
        if cls.worker is None:
            directory = tempfile.TemporaryDirectory()
            cls.addClassCleanup(directory.cleanup)
            cls.worker = replay.build(replay.compiler(), directory.name, 'replay_gateway',
                                      replay.GATEWAY, False)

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

    def test_normal_output(self):
        expected = FIXTURES / 'normal.expected.candump'
        out = self.root / 'output.candump'
        summary = self.cli(FIXTURES / 'normal.candump', '--expect', expected, '--output', out)
        self.assertIn('12 received, 15 submitted', summary)
        self.assertEqual(list(read_capture(expected)), list(read_capture(out)))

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
        for mode, code in (("normal", 1), ("passthrough", 2)):
            with self.subTest(mode=mode):
                # Start the gateway at boot, including the 120 s healthy checkpoint.
                proc = subprocess.run([self.worker, mode, "0", "100"], cwd=self.root,
                                      input=records, check=True, stdout=subprocess.PIPE)
                frames = list(replay.predictions(io.BytesIO(proc.stdout), 0))
                self.assertTrue(all(f.dlc == 8 and not f.remote and not f.extended for f in frames))
                self.assertEqual([(f.bus, f.can_id, f.data) for f in frames
                                  if f.can_id not in (RESPONSE, STATUS)], expected)
                self.assertEqual(any(f.can_id == STATUS for f in frames), mode == "normal")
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
                    self.assertEqual((sample["mode"], sample["mask"]),
                                     (code, 0x64 if code == 1 else 0x10))
                    self.assertEqual((sample["revision"], sample["starts"], sample["blocked"]),
                                     ("01020304", 1, 0))
                    self.assertEqual((sample["can1"], sample["can2"]), (2, 2))
                    # Health request + flow, then state request at the snapshot.
                    # No ordinary traffic may precede the final startup sample.
                    self.assertEqual(sample["received"], 4 * i + 3)
                    startup.append(sample["uptime_ms"])
                    # State byte 1 clears at the healthy checkpoint in normal mode.
                    # Passthrough always reports its own state code.
                    expected_crash = int(sample["uptime_ms"] < 120000) if mode == "normal" else 2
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
        # All five required observations at 0 ms. Only the first radar ACC
        # frame may be rewritten, even though both pass the checksum test.
        path = self.write('age', '''(0) can0 0B4#0000000000138800
(0) can0 1D2#0000000000000000
(0) can0 1D3#0000000000000000
(0) can1 283#0000000000008C
(0) can1 344#0000010000000050
(0.499999) can1 343#00008000000000CE
(0.500000) can1 343#00008000000000CE
''')
        output = self.root / 'predicted'
        self.cli(path, '--start-ms', 2**32 - 100, '--output', output)
        frames = list(read_capture(output))
        self.assertEqual([(f.timestamp_us, f.data.hex()) for f in frames if f.can_id == 0x343],
                         [(499999, '000041000000008f'), (500000, '00008000000000ce')])
        self.assertEqual([f.timestamp_us for f in frames if f.can_id == 0x2A8], [200000, 400000])

    def synthetic_acc(self, name, vehicle_frames, radar_frame, start_ms=0):
        # Construct synthetic inputs only. Observe the genuine ACC frame separately
        # from the optional mirror and any periodic status.
        source = self.write(name, f'''(0) can0 0B4#0000000000000000
(0) can0 1D2#0000000000000000
(0) can0 1D3#0000000000000000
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
                self.assertEqual(actual, ['00006120000000cf' if hybrid else '000041000000008f'])

    def test_initialization_keeps_factory_payload(self):
        for start in (0, 800, 1800, 5000):
            with self.subTest(start=start):
                payload = '1234000000000094'
                actual = self.synthetic_acc(f'init{start}', '(0) can0 1D3#0060000000000000',
                                            payload, start)
                self.assertEqual(actual, [payload])

    def test_cancel_does_not_claim_direct_control(self):
        payload = '00504000000000de'
        actual = self.synthetic_acc('cancel', '''(0.005) can0 343#0000400200000090
(0.010) can0 343#000040010000008F
(0.010) can0 343#000040010000008F''', payload)
        self.assertEqual(actual, [payload])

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
        expected = self.write('reply', '(0.005000) can0 2A9#100C010001010080\n')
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
    if len(sys.argv) > 1 and not sys.argv[1].startswith('-'):
        ReplayTests.worker = Path(sys.argv.pop(1)).resolve()
    unittest.main()
