"""End-to-end replay checks against a freshly built native gateway."""
from contextlib import redirect_stderr, redirect_stdout
import io
from pathlib import Path
import sys
import tempfile
import unittest

from capture import read_capture
import replay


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
