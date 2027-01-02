"""Offline checks for diagnostic framing, acknowledgement and project settings."""
from pathlib import Path
import contextlib
import io
import runpy
import struct
import sys
import tempfile
import unittest
from unittest.mock import call, patch, Mock

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
with patch.dict(sys.modules, panda=Mock()):
    import python as client


def health(seq=0, result=128, mode=1, flags=0, active=0, requested=0, version=6):
    return struct.pack('<8BHH', version, flags, 3, mode, 0, result, seq, 0, active, requested)


class DiagnosticTests(unittest.TestCase):
    def test_empty_log_and_nonempty_logs(self):
        for response, expected in ((b'\x00', b''), (b'log', b'log'), (b'\x00a', b'\x00a')):
            with patch.object(client.FilterHandle, 'transact', return_value=response) as transact:
                self.assertEqual(client.CanFilter.get_log(Mock()), expected)
                transact.assert_called_once_with(b'\x00')

    def test_subaddress_and_selected_bus(self):
        panda = Mock()
        client.isotp_send(panda, b'hi', 42, bus=3, subaddr=1)
        panda.can_send.assert_called_once_with(42, b'\x01\x02hi' + bytes(4), 3)
        for subaddr in (None, 0, 1):
            panda = Mock()
            prefix = b'' if subaddr is None else bytes([subaddr])
            fc = (prefix + b'\x30\x01\x00').ljust(8, b'\x00')
            panda.can_recv.side_effect = [[(50, 0, fc, 3)], [(50, 0, fc, 3)]]
            payload = bytes(range(16))
            client.isotp_send(panda, payload, 42, bus=3, subaddr=subaddr)
            frames = [entry.args for entry in panda.can_send.call_args_list]
            self.assertEqual([(addr, bus) for addr, _, bus in frames], [(42, 3)] * 3)
            self.assertEqual([data[:len(prefix) + 1] for _, data, _ in frames],
                             [prefix + bytes([pci]) for pci in (0x10, 0x21, 0x22)])
            self.assertEqual(panda.can_recv.call_count, 2)
            self.assertEqual(panda.can_send_many.call_count, 0)

    def test_subaddress_receive_deadline(self):
        panda = Mock()
        panda.can_recv.return_value = [(50, 0, b'\x00\x10\x08' + bytes(5), 3)]
        with patch.object(client.time, 'monotonic', side_effect=[1.0, 2.1]):
            with self.assertRaises(TimeoutError):
                client.isotp_recv(panda, 50, bus=3, subaddr=0, deadline=2.0)
        panda.can_send.assert_called_once_with(42, b'\x00\x30' + bytes(6), 3)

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
        with self.assertRaises(TypeError):
            client.CanFilter.flash(panda)
        with self.assertRaises(ValueError):
            client.CanFilter.flash(panda, None)
        with tempfile.TemporaryDirectory() as tmp:
            image = Path(tmp) / 'input.bin'
            for contents in (b'', bytes(32768), struct.pack('<I', 4100) + bytes(256)):
                image.write_bytes(contents)
                with self.assertRaises(ValueError):
                    client.CanFilter.flash(panda, image)
                self.assertEqual(panda.mock_calls, [])

    def run_bench_cli(self, adapter, script, *args):
        with patch.dict(sys.modules, panda=adapter, canfilter=client), \
                patch.object(sys, 'path', list(sys.path)), \
                patch.object(sys, 'argv', [script, *args]), \
                contextlib.redirect_stdout(io.StringIO()) as output, contextlib.redirect_stderr(io.StringIO()):
            runpy.run_path(str(ROOT / 'scripts' / script), run_name='__main__')
            return output.getvalue()

    def run_loader_cli(self, adapter, *args):
        return self.run_bench_cli(adapter, 'enter_canloader.py', *args)

    def test_query_helpers_preserve_adapter_policy(self):
        adapter = Mock()
        panda = adapter.Panda.return_value
        panda.can_recv.return_value = []
        with patch.object(client.FilterHandle, 'transact',
                          side_effect=[b'log', bytes(128), b'\x01' + bytes(59), health()]) as transact:
            self.assertEqual(client.CanFilter.get_log(panda), b'log')
            self.assertEqual(client.CanFilter.get_signature(panda), bytes(128))
            output = self.run_bench_cli(adapter, 'get_state.py', '--health')
            self.assertIn('cfg_version', output)
            self.assertIn("'health_version': 6", output)
            self.assertIn("'startup_selection': 'DISABLED'", output)
            self.assertIn("'late_command': False", output)
            self.assertEqual(transact.call_args_list, [call(bytes([i])) for i in range(4)])
        self.assertEqual(panda.method_calls, [call.can_recv()])

    def test_startup_selection_depends_on_paired_health(self):
        state = b'\x01\x00\x60\x00' + bytes(54)
        names = ('DISABLED', 'LISTENING', 'FILTER', 'STOCK_TIMEOUT', 'STOCK_LOSS', 'STOCK_RESET')
        for version in (5, 6):
            for code, name in enumerate(names):
                late = int(code >= 3)
                with self.subTest(version=version, code=code), patch.object(client.FilterHandle, 'transact',
                        side_effect=[state + bytes([code, late]), health(active=0x60, version=version)]) as request:
                    if version == 6 and code == 3:
                        with self.assertRaisesRegex(ValueError, 'startup selection'):
                            client.CanFilter.get_state(Mock(), include_health=True)
                        continue
                    result = client.CanFilter.get_state(Mock(), include_health=True)
                    self.assertEqual(request.call_args_list, [call(b'\x02'), call(b'\x03')])
                    self.assertEqual(result['startup_selection'], name)
                    self.assertIs(result['late_command'], bool(late))
                    self.assertEqual(result['health']['active_features'], 0x60)
        for version in (1, 2, 3, 4):
            with self.subTest(version=version), patch.object(client.FilterHandle, 'transact',
                    side_effect=[state + b'\xff\xff', health(version=version, active=0x60)]):
                result = client.CanFilter.get_state(Mock(), include_health=True)
                self.assertNotIn('startup_selection', result)
                self.assertNotIn('late_command', result)
        with patch.object(client.FilterHandle, 'transact', return_value=state + b'\x04\x01') as request:
            self.assertNotIn('startup_selection', client.CanFilter.get_state(Mock()))
            request.assert_called_once_with(b'\x02')

    def test_paired_read_rejects_incompatible_state(self):
        for payload in (bytes(60), b'\x01\x00\x60' + bytes(57),
                        b'\x01' + bytes(57) + b'\x06\x00', b'\x01' + bytes(57) + b'\x00\x02'):
            with self.subTest(payload=payload), patch.object(client.FilterHandle, 'transact',
                    side_effect=[payload, health()]), self.assertRaises(ValueError):
                client.CanFilter.get_state(Mock(), include_health=True)

    def test_reset_cli_reports_unconfirmed_and_preserves_adapter_policy(self):
        adapter = Mock()
        panda = adapter.Panda.return_value
        panda.can_recv.return_value = []
        with self.assertRaises(ValueError):
            client.CanFilter.reset(panda, enter_bootstub=True, enter_bootloader=True)
        self.assertEqual(panda.mock_calls, [])
        output = self.run_bench_cli(adapter, 'can_reset.py')
        self.assertIn('Reset unconfirmed', output)
        self.assertEqual(panda.method_calls, [call.can_recv(), call.can_send(0x2A0, bytes.fromhex('cefaadde1e0bb001'), 0)])

    def test_query_and_reset_stop_on_bad_arguments_or_busy_bus(self):
        for script in ('get_state.py', 'can_reset.py'):
            adapter = Mock()
            with self.assertRaises(SystemExit) as error:
                self.run_bench_cli(adapter, script, '--unexpected')
            self.assertEqual(error.exception.code, 2)
            adapter.Panda.assert_not_called()
            panda = adapter.Panda.return_value
            panda.can_recv.return_value = [object()]
            with patch.object(client.time, 'monotonic', side_effect=[1.0, 2.1]), \
                    self.assertRaisesRegex(SystemExit, 'queue did not drain'):
                self.run_bench_cli(adapter, script)
            self.assertEqual(panda.method_calls, [call.can_recv()])

    def test_query_and_reset_do_not_retry_on_denial(self):
        for script in ('get_state.py', 'can_reset.py'):
            adapter = Mock()
            panda = adapter.Panda.return_value
            panda.can_recv.return_value = []
            panda.can_send.side_effect = PermissionError('blocked by adapter')
            with self.assertRaisesRegex(SystemExit, 'blocked by adapter'):
                self.run_bench_cli(adapter, script)
            panda.can_send.assert_called_once()
            panda.set_safety_mode.assert_not_called()
            panda.send_heartbeat.assert_not_called()

    def test_updater_cli_rejects_before_opening_panda(self):
        adapter = Mock()
        with tempfile.TemporaryDirectory() as tmp:
            missing = str(Path(tmp) / 'missing.bin')
            bad = Path(tmp) / 'bad.bin'
            bad.write_bytes(bytes(148))
            for args in ([], [missing], [str(bad)], ['--recover', missing],
                         ['--loader-only', str(bad)], ['--loader-only', '--recover']):
                with self.assertRaises(SystemExit) as error:
                    self.run_loader_cli(adapter, *args)
                self.assertEqual(error.exception.code, 2)
                adapter.Panda.assert_not_called()

    def test_updater_cli_uses_preflight_bytes_and_requests_loader_once(self):
        adapter = Mock()
        panda = Mock()
        panda.can_recv.return_value = []
        payload = struct.pack('<I', 20) + bytes(144)
        with tempfile.TemporaryDirectory() as tmp, patch.object(client.time, 'sleep'), \
                patch.object(client, 'BootLoaderHandle') as loader:
            path = Path(tmp) / 'selected image.bin'
            path.write_bytes(payload)
            def connect():
                path.write_bytes(b'changed after preflight')
                return panda
            adapter.Panda.side_effect = connect
            handle = loader.return_value
            handle.controlRead.return_value = bytes(4) + bytes.fromhex('deadd00d')
            handle.controlWrite.side_effect = lambda _, cmd, *args, **kwargs: (
                bytes([0, 0xff, cmd]) + bytes(5) + struct.pack('<I', 0x08004000 + len(payload)))
            handle.bulkWrite.return_value = b''
            output = self.run_loader_cli(adapter, '--', str(path))
            self.assertIn('Reset unconfirmed. Verify application startup', output)
            panda.set_safety_mode.assert_not_called()
            panda.send_heartbeat.assert_not_called()
            panda.can_send.assert_called_once_with(0x2A0, bytes.fromhex('cefaadde1e0bb00a'), 0)
            self.assertEqual(b''.join(entry.args[1] for entry in handle.bulkWrite.call_args_list), payload)

    def test_updater_loader_only_is_explicit(self):
        for mode, suffix in (('--loader-only', 0x0a), ('--recover', 0x02)):
            adapter = Mock()
            panda = adapter.Panda.return_value
            panda.can_recv.return_value = []
            with patch.object(client.CanFilter, 'flash') as flash:
                self.assertIn('Reset unconfirmed', self.run_loader_cli(adapter, mode))
                flash.assert_not_called()
            panda.set_safety_mode.assert_not_called()
            panda.send_heartbeat.assert_not_called()
            panda.can_send.assert_called_once_with(0x2A0, bytes.fromhex('cefaadde1e0bb0') + bytes([suffix]), 0)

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
        for response in (b'\xff', b'', b'\x07' + bytes(11)):
            with patch.object(client.FilterHandle, 'transact', return_value=response):
                with self.assertRaises(ValueError):
                    client.CanFilter.get_health(Mock())
        for size in (0, 59, 61):
            with patch.object(client.FilterHandle, 'transact', return_value=bytes(size)):
                with self.assertRaisesRegex(ValueError, 'state length'):
                    client.CanFilter.get_state(Mock())
        with patch.object(client.FilterHandle, 'transact', return_value=bytes(60)):
            self.assertEqual(client.CanFilter.get_state(Mock())['cfg_version'], 0)
        with patch.object(client.FilterHandle, 'transact', return_value=b'\x01\x00\x64\x00' + bytes(56)):
            self.assertEqual(client.CanFilter.get_state(Mock())['features'], {
                'LOCKSPEED': True, 'FAKELEAD': False, 'PASSTHRU': False, 'MIRRORMSG': True, 'DISTANCEREQ': True,
            })

    def test_timeout(self):
        with patch.object(client.time, 'monotonic', side_effect=[1.0, 2.1]):
            with self.assertRaises(TimeoutError):
                client.CanFilter.get_health(Mock())

    def run_feature_cli(self, adapter, args, responses=()):
        adapter.Panda.return_value.can_recv.return_value = []
        with patch.dict(sys.modules, panda=adapter, canfilter=client), \
                patch.object(client.FilterHandle, 'transact', side_effect=responses), \
                patch.object(client.time, 'sleep'), patch.object(sys, 'path', list(sys.path)), \
                patch.object(sys, 'argv', ['set_features.py', *args]), \
                contextlib.redirect_stdout(io.StringIO()) as output, contextlib.redirect_stderr(io.StringIO()):
            runpy.run_path(str(ROOT / 'scripts/set_features.py'), run_name='__main__')
            return output.getvalue()

    def test_feature_cli_rejects_unsupported_requests_before_adapter_access(self):
        for args in ([], ['STOCK'], ['STOCK', '2'], ['STOCK', '0', 'extra'], ['PASSTHRU,STOCK', '1'],
                     ['PASSTHRU', '1'], ['STOCKMIRROR', '0'],
                     ['STOCKMIRROR', '1'], ['STOCKMIRROR,FILTER', '0'], ['FILTER,STOCK', '0'],
                     ['LOCKSPEED', '1'], ['FAKELEAD', '0'], ['MIRRORMSG', '0'], ['DISTANCEREQ', '1'],
                     ['LOCKSPEED,MIRRORMSG,DISTANCEREQ', '1'], ['PASSTHRU,MIRRORMSG', '0'], ['0x0064', '1']):
            adapter = Mock()
            with self.subTest(args=args), self.assertRaises(SystemExit) as error:
                self.run_feature_cli(adapter, args)
            self.assertEqual(error.exception.code, 2)
            adapter.Panda.assert_not_called()

    def test_feature_api_rejects_invalid_masks_and_save_flags(self):
        panda = Mock()
        for mask in (4, 8, 32, 64, 0x64, 0x30, 0x74, 0x80, 0xB0, 0xB4, 0xF0, -1, 0x10000, False, 0.0):
            for save in (False, True):
                with self.assertRaises(ValueError):
                    client.CanFilter.set_features(panda, mask, save)
        with self.assertRaisesRegex(ValueError, 'temporary only'):
            client.CanFilter.set_features(panda, 0x10, True)
        for save in (2, -1, '1', 0.0):
            with self.assertRaises(ValueError):
                client.CanFilter.set_features(panda, 0, save)
        self.assertEqual(panda.mock_calls, [])

    def test_feature_cli_preserves_adapter_policy_and_checks_mode(self):
        for name, mask, mode in (('FILTER', 0x60, 1), ('STOCK', 0, 1), ('PASSTHRU', 16, 2)):
            for save in ((0,) if name == 'PASSTHRU' else (0, 1)):
                adapter = Mock()
                result = health(1, 0 if save else 131, mode, active=mask, requested=mask)
                output = self.run_feature_cli(adapter, [name, str(save)], [health(active=0x60), result])
                self.assertIn(f"Profile {name} (0x{mask:04X})", output)
                panda = adapter.Panda.return_value
                panda.can_send.assert_called_once_with(0x2A0, bytes.fromhex('cefaadde1f') + bytes([save, 0, mask]), 0)
                panda.set_safety_mode.assert_not_called()
                panda.send_heartbeat.assert_not_called()
        with self.assertRaisesRegex(SystemExit, 'unconfirmed'):
            self.run_feature_cli(Mock(), ['STOCK', '0'], [health(), health(1, 131, 4, active=0)])

    def test_old_health_with_matching_mask_is_read_only(self):
        for version in (1, 2, 3, 4, 5):
            with patch.object(client.FilterHandle, 'transact', return_value=health(version=version)):
                self.assertEqual(client.CanFilter.get_health(Mock())['health_version'], version)
            with self.assertRaisesRegex(SystemExit, 'Firmware health version changed'):
                self.run_feature_cli(Mock(), ['STOCK', '0'], [health(), health(1, 131, version=version)])
        for first in (health(version=1), health(version=2), health(version=3), health(version=4), health(version=5),
                      health(active=0x64),
                      health(active=16, mode=1), health(active=0x60, mode=5), health(active=0xB0, mode=2),
                      health(active=0xB0, mode=5)):
            adapter = Mock()
            with self.assertRaisesRegex(SystemExit, 'No configuration sent'):
                self.run_feature_cli(adapter, ['STOCK', '0'], [first])
            adapter.Panda.return_value.can_send.assert_not_called()

    def test_legacy_stock_mirror_is_read_only(self):
        with patch.object(client.FilterHandle, 'transact', return_value=b'\x01\x02\xb0\x00' + bytes(56)):
            self.assertTrue(client.CanFilter.get_state(Mock())['features']['STOCKMIRROR'])
        with patch.object(client.FilterHandle, 'transact', return_value=health(mode=5, active=0xB0, version=3)):
            self.assertEqual(client.CanFilter.get_health(Mock())['mode'], 'STOCK_MIRROR')
        for version in (4, 5, 6):
            with patch.object(client.FilterHandle, 'transact', return_value=health(mode=5, active=0xB0, version=version)):
                self.assertEqual(client.CanFilter.get_health(Mock())['mode'], 'UNKNOWN')

    def test_feature_acknowledgement_requires_exact_mode_and_mask(self):
        with self.assertRaisesRegex(SystemExit, 'unconfirmed'):
            self.run_feature_cli(Mock(), ['PASSTHRU', '0'],
                                 [health(), health(1, 131, mode=1, active=0x10, requested=0x10)])
        # Both STOCK and FILTER report normal mode. Check the mask as well.
        with self.assertRaisesRegex(SystemExit, 'unconfirmed'):
            self.run_feature_cli(Mock(), ['FILTER', '0'], [health(), health(1, 131, active=0, requested=0x60)])

    def test_diagnostic_passthrough_exit_and_firmware_denials(self):
        initial = health(result=131, mode=2, active=0x10, requested=0x10)
        for name, mask in (('STOCK', 0), ('FILTER', 0x60)):
            output = self.run_feature_cli(Mock(), [name, '1'],
                                          [initial, health(1, 0, active=mask, requested=mask)])
            self.assertIn(f'OK   Profile {name}', output)
        for start, target, requested in ((initial, 'FILTER', 0x60), (health(), 'PASSTHRU', 0x10)):
            adapter = Mock()
            denied = health(1, 130, mode=start[3], active=int.from_bytes(start[8:10], 'little'), requested=requested)
            with self.assertRaisesRegex(SystemExit, 'DENIED'):
                self.run_feature_cli(adapter, [target, '0'], [start, denied])
            adapter.Panda.return_value.can_send.assert_called_once()

    def test_feature_cli_stops_on_missing_health(self):
        adapter = Mock()
        for first in (TimeoutError(), b'', health(mode=4), health(result=129)):
            with self.assertRaisesRegex(SystemExit, 'No configuration sent'):
                self.run_feature_cli(adapter, ['STOCK', '1'], [first])
        adapter.Panda.return_value.can_recv.side_effect = [[object()]]
        with patch.object(client.time, 'monotonic', side_effect=[1.0, 2.1]), \
                self.assertRaisesRegex(SystemExit, 'queue did not drain'):
            self.run_feature_cli(adapter, ['STOCK', '1'])
        adapter.Panda.return_value.can_send.assert_not_called()
        adapter.Panda.return_value.set_safety_mode.assert_not_called()
        with self.assertRaisesRegex(SystemExit, 'unconfirmed.*copy may have committed'):
            self.run_feature_cli(Mock(), ['STOCK', '1'], [health(), TimeoutError()])

    def test_save_acknowledgement(self):
        def apply(responses):
            return self.run_feature_cli(Mock(), ['FILTER', '1'], responses)
        self.assertIn('FILTER', apply([health(255), health(0, 129), health(0, 0, active=0x60, requested=0x60)]))
        with self.assertRaisesRegex(SystemExit, 'DENIED.*copy may have committed'):
            apply([health(), health(1, 130, requested=0x60)])
        with self.assertRaisesRegex(SystemExit, 'intervened'):
            apply([health(), health(2, 0, active=0x60, requested=0x60)])
        with self.assertRaisesRegex(SystemExit, 'unconfirmed'):
            apply([health(), health(1, 131, active=0x60, requested=0x60)])


class ProjectTests(unittest.TestCase):
    def test_startup_order(self):
        board = ROOT / 'board'
        assembly = (board / 'startup_stm32f105xc.s').read_text()
        self.assertLess(assembly.index('bcc FillZerobss'), assembly.index('bl __initialize_hardware_early'))
        early = (board / 'Core/Inc/early_init.h').read_text()
        self.assertNotIn('HAL_Init()', early)
        app = (board / 'Core/Src/main.c').read_text(encoding='utf-8').split('int main(void)', 1)[1]
        steps = ['startup_clock()', 'MX_IWDG_Init();', 'MX_CAN1_Init();', 'MX_CAN2_Init();',
                 'HAL_CAN_Start(&hcan1)', 'HAL_CAN_Start(&hcan2)', 'disable_interrupts();',
                 'HAL_CAN_ActivateNotification(&hcan1', 'HAL_CAN_ActivateNotification(&hcan2',
                 'watchdog_start(&watchdog', 'enable_interrupts();']
        positions = [app.index(step) for step in steps]
        self.assertEqual(positions, sorted(positions))
        loader = (board / 'Core/Inc/flasher.h').read_text().split('void soft_flasher_start(void)', 1)[1]
        self.assertLess(loader.index('enable_interrupts();'), loader.index('MX_CAN1_Init();'))
        self.assertLess(loader.index('HAL_CAN_Start(&hcan1)'), loader.index('disable_interrupts();'))

    def test_transmit_order_after_low_mailbox_refill(self):
        # RM0008 section 24.7.2. Model a still-pending older ACC frame in
        # mailbox 2 and a newer cancel in the just-freed mailbox 0. Mailbox 1
        # is already transmitting. Hardware timing is outside this model.
        app = (ROOT / 'board/Core/Src/main.c').read_text(encoding='utf-8')
        pending = [(2, 0x343, 1), (0, 0x343, 2)]  # mailbox, identifier, request number
        def order(use_fifo):
            key = (lambda m: m[2]) if use_fifo else (lambda m: (m[1], m[0]))
            return [m[2] for m in sorted(pending, key=key)]
        self.assertEqual(order(False), [2, 1])
        for bus in (1, 2):
            assignment = f'hcan{bus}.Init.TransmitFifoPriority = '
            self.assertEqual(app.count(assignment), 1)
            setting = app.split(assignment)[1].split(';')[0]
            self.assertEqual(order(setting == 'ENABLE'), [1, 2])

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
            self.assertIn('TransmitFifoPriority', params[key + 'IPParameters'].split(','))
            self.assertEqual(params[key + 'TransmitFifoPriority'], 'ENABLE')
            self.assertIn(f"hcan{i}.Init.Prescaler = {params[key + 'Prescaler']};", app)
            self.assertIn(f"hcan{i}.Init.TimeSeg1 = {params[key + 'BS1']};", app)
            self.assertEqual(params[key + 'CalculateBaudRate'], '500000')


if __name__ == '__main__':
    unittest.main()
