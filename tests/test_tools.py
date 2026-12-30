"""Offline checks for diagnostic framing, acknowledgement and project settings."""
from pathlib import Path
import contextlib
import io
import runpy
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch, Mock

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
with patch.dict(sys.modules, panda=Mock()):
    import python as client


def health(seq=0, result=128, mode=1, flags=0, active=0x64, requested=0):
    return struct.pack('<8BHH', 1, flags, 3, mode, 0, result, seq, 0, active, requested)


class DiagnosticTests(unittest.TestCase):
    def test_loader_transport_deadline(self):
        panda = Mock()
        loader = client.BootLoaderHandle(panda)
        with patch.object(client.time, 'monotonic', side_effect=[1.0, 3.1]):
            with self.assertRaises(TimeoutError):
                loader.controlRead(0xc0, 0xb0, 0, 0, 12, timeout=2)
        # Flow control then a two-frame reply using the actual client transport.
        data = bytes.fromhex('ffffb04f deadd00d 00400008')
        panda.can_recv.side_effect = [
            [(2, 0, bytes([0x30]) + bytes(7), 0)],
            [(2, 0, bytes([0x10, 12]) + data[:6], 0)],
            [(2, 0, bytes([0x21]) + data[6:] + bytes(1), 0)],
        ]
        self.assertEqual(loader.controlRead(0xc0, 0xb0, 0, 0, 12), data)

    def test_update_acknowledgement_and_relock(self):
        payload = struct.pack('<I', 20) + bytes(144)
        for failure in (None, 'erase', 'write', 'lock', 'length'):
            commands = []
            def ack(_, command, *args, **kwargs):
                commands.append(command)
                reply = bytearray(12)
                rejected = (failure, command) in [('erase', 0xb3), ('lock', 0xb4)]
                reply[1] = 0 if rejected else 0xff
                reply[2] = command
                if failure != 'length':
                    struct.pack_into('<I', reply, 8, 0x08004000 + len(payload))
                return reply
            loader = Mock()
            loader.controlRead.return_value = bytes(4) + bytes.fromhex('deadd00d')
            loader.controlWrite.side_effect = ack
            loader.bulkWrite.return_value = b'error' if failure == 'write' else b''
            with tempfile.TemporaryDirectory() as tmp, patch.object(client, 'BootLoaderHandle', return_value=loader), \
                    patch.object(client.time, 'sleep'), contextlib.redirect_stdout(io.StringIO()):
                image = Path(tmp) / 'input.bin'
                image.write_bytes(payload)
                if failure:
                    with self.assertRaises(RuntimeError):
                        client.CanFilter.flash(Mock(), image)
                    self.assertEqual(commands, [0xb1, 0xb3, 0xb4])
                else:
                    client.CanFilter.flash(Mock(), image)
                    self.assertEqual(commands, [0xb1, 0xb3, 0xb4, 0xd8])
                    self.assertEqual(loader.bulkWrite.call_count, 10)

    def test_invalid_firmware_rejected_before_device_access(self):
        panda = Mock()
        with tempfile.TemporaryDirectory() as tmp:
            image = Path(tmp) / 'input.bin'
            for contents in (b'', bytes(32768), struct.pack('<I', 4100) + bytes(256)):
                image.write_bytes(contents)
                with self.assertRaises(ValueError):
                    client.CanFilter.flash(panda, image)
                self.assertEqual(panda.mock_calls, [])

    def test_health(self):
        panda = Mock()
        data = health(255, 8, 4, 0x09, 0x10, 0x24)
        panda.can_recv.side_effect = [
            [(0x2A9, 0, bytes([0x10, 12]) + data[:6], 0)],
            [(0x2A9, 0, bytes([0x21]) + data[6:] + b'\0', 0)],
        ]
        decoded = client.CanFilter.get_health(panda)
        self.assertEqual(decoded['reset_causes'], ['PIN', 'IWDG'])
        self.assertEqual(decoded['mode'], 'FAULT')
        self.assertEqual(decoded['request_status'], 'PROGRAM_ERROR')
        self.assertEqual(decoded['active_features'], 0x10)
        self.assertEqual(decoded['requested_features'], 0x24)
        self.assertEqual(panda.can_send.call_count, 2)

    def test_legacy_and_invalid(self):
        for response in (b'\xff', b'', b'\x02' + bytes(11)):
            with patch.object(client.FilterHandle, 'transact', return_value=response):
                with self.assertRaises(ValueError):
                    client.CanFilter.get_health(Mock())
        with patch.object(client.FilterHandle, 'transact', return_value=bytes(60)):
            self.assertEqual(client.CanFilter.get_state(Mock())['cfg_version'], 0)

    def test_timeout(self):
        with patch.object(client.time, 'monotonic', side_effect=[1.0, 2.1]):
            with self.assertRaises(TimeoutError):
                client.CanFilter.get_health(Mock())

    def test_save_acknowledgement(self):
        def apply(responses):
            adapter = Mock()
            adapter.Panda.return_value.can_recv.return_value = []
            with patch.dict(sys.modules, panda=adapter, canfilter=client), \
                    patch.object(client.FilterHandle, 'transact', side_effect=responses), \
                    patch.object(client.time, 'sleep'), \
                    patch.object(sys, 'argv', ['set_features.py', 'PASSTHRU', '1']), \
                    contextlib.redirect_stdout(io.StringIO()) as output:
                runpy.run_path(str(ROOT / 'scripts/set_features.py'), run_name='__main__')
                return output.getvalue()
        self.assertIn('PASSTHROUGH', apply([health(255), health(0, 129), health(0, 0, 2, 0, 16, 16)]))
        with self.assertRaisesRegex(SystemExit, 'DENIED.*copy may have committed'):
            apply([health(), health(1, 130, requested=16)])
        with self.assertRaisesRegex(SystemExit, 'intervened'):
            apply([health(), health(2, 0, 2, 0, 16, 16)])


class ProjectTests(unittest.TestCase):
    def test_ioc(self):
        board = ROOT / 'board'
        raw = (board / 'CanFilter.ioc').read_text()
        params = dict(line.split('=', 1) for line in raw.splitlines() if '=' in line)
        app = (board / 'Core/Src/main.c').read_text(encoding='utf-8')
        header = (board / 'Core/Inc/watchdog.h').read_text()
        self.assertEqual(params['Mcu.UserName'], 'STM32F105RCTx')
        self.assertEqual(params['IWDG.Prescaler'], 'IWDG_PRESCALER_4')
        self.assertIn('hiwdg.Init.Prescaler = ' + params['IWDG.Prescaler'] + ';', app)
        self.assertIn('hiwdg.Init.Reload = WD_RELOAD;', app)
        self.assertIn('#define WD_RELOAD ' + params['IWDG.Reload'] + 'U', header)
        self.assertNotIn('WWDG_Init', raw)
        self.assertNotIn('TIM7', raw)
        for field in ('Period', 'Prescaler'):
            self.assertIn(f"htim6.Init.{field} = {params['TIM6.' + field]};", app)
        self.assertEqual(int(params['RCC.APB1TimFreq_Value']) /
                         (1 + int(params['TIM6.Period'])) / (1 + int(params['TIM6.Prescaler'])), 100)
        for i in (1, 2):
            key = f'CAN{i}.'
            self.assertIn(f"hcan{i}.Init.Prescaler = {params[key + 'Prescaler']};", app)
            self.assertIn(f"hcan{i}.Init.TimeSeg1 = {params[key + 'BS1']};", app)
            self.assertEqual(params[key + 'CalculateBaudRate'], '500000')


if __name__ == '__main__':
    unittest.main()
