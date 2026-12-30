"""Synthetic capture parser checks. No CAN device is opened."""
from pathlib import Path
import tempfile
import unittest

from capture import Frame, format_frame, read_capture


HEADER = 'timestamp_us,bus,can_id,extended,remote,dlc,data\n'


class CaptureTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.directory = Path(tmp.name)

    def parse(self, text, suffix='.log', interfaces=('can0', 'can1')):
        path = self.directory / ('example' + suffix)
        path.write_text(text, encoding='utf-8')
        return list(read_capture(path, interfaces))

    def test_integer_timestamps_and_stable_ties(self):
        frames = self.parse('\ufeff# synthetic log\n\n'
                            '(9007199254.740993)  vehicle  07f#00aa\n'
                            '(9007199254.740993)  radar    0000007f#\n'
                            '(9007199254.740994)\tradar\t123#R8\n',
                            interfaces=('vehicle', 'radar'))
        self.assertEqual(frames, [
            Frame(9007199254740993, 0, 0x7f, False, False, 2, b'\x00\xaa'),
            Frame(9007199254740993, 1, 0x7f, True, False, 0, b''),
            Frame(9007199254740994, 1, 0x123, False, True, 8, b''),
        ])
        self.assertEqual(format_frame(frames[1], ('vehicle', 'radar')),
                         '(9007199254.740993) radar 0000007F#')
        self.assertEqual(format_frame(frames[0]), '(9007199254.740993) can0 07F#00AA')

    def test_classic_frame_roundtrip(self):
        frames = []
        for bus in (0, 1):
            for identifier, extended in ((0, False), (0x7ff, False), (0, True), (0x1fffffff, True)):
                for remote in (False, True):
                    for dlc in range(9):
                        data = b'' if remote else bytes(range(dlc))
                        frames.append(Frame(len(frames), bus, identifier, extended, remote, dlc, data))
        rendered = '\n'.join(map(format_frame, frames))
        self.assertEqual(self.parse(rendered), frames)
        self.assertEqual(format_frame(self.parse('(1.1) can0 112#R0')[0]), '(1.100000) can0 112#R')
        self.assertEqual(self.parse('# no transmissions\n'), [])

    def test_csv_matches_candump(self):
        frames = self.parse(HEADER + '10,0,0x001,0,0,1,"aA"\n'
                            '50,radar,7FF,1,1,4,\n'
                            '50,1,1FFFFFFF,1,0,0,\n',
                            '.CSV', ('vehicle', 'radar'))
        self.assertEqual(frames, self.parse('(0.000010) can0 001#AA\n'
                                            '(0.00005) can1 000007FF#R4\n'
                                            '(0.00005) can1 1FFFFFFF#'))
        self.assertEqual(self.parse(HEADER, '.csv'), [])

    def test_reject_invalid_records(self):
        for record in ('can2 123#', 'can0 0123#FF', 'can0 800#', 'can0 20000000#',
                       'can0 80000001#', 'can0 40000001#', 'can0 123##0FF',
                       'can0 123#112233445566778899', 'can0 123#1', 'can0 123#Z1',
                       'can0 123#R9', 'can0 123#R1FF', 'can0 123#00 11', 'can0 123#AA RX'):
            with self.subTest(record=record), self.assertRaisesRegex(ValueError, 'example.log:2:'):
                self.parse(f'# malformed\n(0.000000) {record}')

    def test_reject_invalid_time_or_order(self):
        for stamp in ('-1', '+2', '.01', '1.', '0.0000001', 'NaN', '18446744073709.551616'):
            with self.subTest(stamp=stamp), self.assertRaises(ValueError):
                self.parse(f'({stamp}) can0 001#')
        with self.assertRaisesRegex(ValueError, 'example.log:3:.*backwards'):
            self.parse('(1) can1 012#\n\n(0.999999) can0 122#')
        with self.assertRaisesRegex(ValueError, 'example.csv:3:.*backwards'):
            self.parse(HEADER + '1,1,122,0,0,0,\n0,0,122,0,0,0,\n', '.csv')

    def test_reject_invalid_csv(self):
        for header in ('', 'time,bus,id,data\n', HEADER.replace('can_id', 'id')):
            with self.subTest(header=header), self.assertRaisesRegex(ValueError, 'example.csv:1:'):
                self.parse(header, '.csv')
        for record in ('0,0,1,0,1,1,AA', '1,0,1,0,0,0', '0,0,100,0,0,1,',
                       '0,0,800,0,0,0,', '0,0,20000000,1,0,0,', '0,1,1,2,0,0,',
                       '0,0,1,0,2,0,', '0,2,1,0,0,0,', '0,1,1,0,0,9,', '0,1,1,0,0,1,"00',
                       '18446744073709551616,0,1,0,0,0,', '1.0,0,1,0,0,0,', '0,0,-1,0,0,0,'):
            with self.subTest(record=record), self.assertRaisesRegex(ValueError, 'example.csv:2:'):
                self.parse(HEADER + record, '.csv')

    def test_reject_ambiguous_interfaces(self):
        for names in (('a',), ('a', 'a'), ('', 'x'), ('a b', 'c'), ('1', '0')):
            with self.subTest(names=names), self.assertRaises(ValueError):
                self.parse('', interfaces=names)


if __name__ == '__main__':
    unittest.main()
