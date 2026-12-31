"""Offline application regressions. No physical adapters or vehicle traces."""
from contextlib import nullcontext, redirect_stderr, redirect_stdout
import csv
from dataclasses import replace
import io
import json
from pathlib import Path
import struct
import sys
import tempfile
from threading import Event
import unittest
from unittest.mock import Mock, patch

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from bench import app, usb
from bench import __main__ as cli
from bench.engine import Failure, Measurements
from bench.protocol import (FLOW, FORWARDING, REQUEST, RESPONSE, Frame, Interrupted,
                            permitted, query, request)
from bench.simulator import Simulator


def live(mode="run", **kwargs):
    return app.Config(mode=mode, confirmed=True, a="COM3", b="COM4", **kwargs)


class BenchTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.output = Path(temp.name)
        opening = patch.object(app, "open_pair")
        self.open_pair = opening.start()
        self.addCleanup(opening.stop)

    def exercise(self, config=app.Config(), **kwargs):
        path, result = app.run(config, output=self.output, **kwargs)
        self.assertEqual(path.parent.parent, self.output.resolve())
        self.assertEqual(result, json.loads(path.with_name("result.json").read_text()))
        html = path.read_text(encoding="utf8")
        self.assertIn(result["verdict"], html)
        self.assertIn('href="frames.csv"', html)
        self.assertIn('href="result.json"', html)
        self.assertEqual("SIMULATION ONLY" in html, config.mode == "simulate")
        with path.with_name("frames.csv").open(newline="") as f:
            rows = list(csv.DictReader(f))
        self.tx = [row for row in rows if row["event"] == "submit"]
        return result

    def fake_run(self, link, mode="run", **kwargs):
        self.open_pair.return_value = nullcontext(link)
        return self.exercise(live(mode), **kwargs)

    def test_full_plan_and_artifacts(self):
        events = []
        result = self.exercise(progress=lambda *args: events.append(args))
        self.open_pair.assert_not_called()
        self.assertEqual(result["verdict"], "PASS")
        self.assertEqual([c["matched"] for c in result["cases"]], [100, 100, 200])
        self.assertEqual(events[-1], ("S3", 200, 200))
        self.assertEqual(result["counts"]["echo"], 424)
        self.assertEqual(result["counts"]["status"], 12)
        self.assertEqual(len(self.tx), 424)
        self.assertEqual({r["can_id"] for r in self.tx}, {"0x123", "0x456", "0x2A1"})
        snapshots = result["snapshots"]
        self.assertEqual(len(snapshots), 6)
        self.assertEqual([end["received"] - start["received"]
                          for start, end in zip(snapshots[::2], snapshots[1::2])], [102, 102, 202])
        for stage, can_id, port, tag in (("S1", "0x123", "A", "A1000001"),
                                        ("S2", "0x456", "B", "B2000002"),
                                        ("S3", "0x123", "A", "A1000003"),
                                        ("S3", "0x456", "B", "B2000003")):
            stream = [r for r in self.tx if r["stage"] == stage and r["port"] == port]
            self.assertEqual([r["data_hex"] for r in stream], [tag + f"{i:08X}" for i in range(100)])
            self.assertTrue(all(r["can_id"] == can_id and r["dlc"] == "8" for r in stream))
            self.assertEqual(int(stream[-1]["elapsed_us"]) - int(stream[0]["elapsed_us"]), 9900000)

    def test_injected_failures(self):
        for scenario, field in (("duplicate", "duplicates"), ("corrupt", "invalid"),
                                ("reorder", "reordered"), ("drop", "missing"), ("error", "error")):
            with self.subTest(scenario=scenario):
                result = self.exercise(app.Config(scenario=scenario))
                self.assertEqual(result["verdict"], "FAIL")
                self.assertEqual(len(result["cases"]), 1)
                case = result["cases"][0]
                self.assertEqual(case["verdict"], "FAIL")
                if field == "error":
                    self.assertEqual(result["counts"]["error"], 1)
                else:
                    self.assertEqual(case["streams"][0][field], [3] if field == "missing" else 1)

    def test_calibration_has_no_diagnostics(self):
        result = self.fake_run(Simulator(), "calibrate")
        self.assertEqual(result["verdict"], "PASS")
        self.assertEqual(result["snapshots"], [])
        self.assertEqual([(c["name"], c["matched"]) for c in result["cases"]], [("C1", 10), ("C2", 10)])
        self.assertEqual([r["can_id"] for r in self.tx], ["0x123"]*10 + ["0x456"]*10)

    def test_usb_loss_is_not_proof_of_filter_failure(self):
        result = self.fake_run(Simulator("drop"))
        self.assertEqual(result["verdict"], "INCONCLUSIVE")
        self.assertEqual(result["cases"][0]["streams"][0]["missing"], [3])

    def test_preflight_and_wrong_topology(self):
        link = Simulator()
        link.queue("A", Frame(0x100, bytes(8)))
        self.assertEqual(self.fake_run(link)["verdict"], "INCONCLUSIVE")
        self.assertFalse(self.tx)
        link = Simulator()
        link.send = lambda side, frame: link.queue("B", frame)
        self.assertEqual(self.fake_run(link)["verdict"], "INCONCLUSIVE")
        self.assertEqual([r["can_id"] for r in self.tx], ["0x2A1"])

    def test_echo_never_counts_as_delivery(self):
        link = Simulator()
        link.send = lambda side, frame: link.queue("B", replace(frame, echo=True))
        result = self.fake_run(link, "calibrate")
        self.assertEqual(result["verdict"], "INCONCLUSIVE")
        self.assertEqual(len(self.tx), 3)
        self.assertEqual(result["cases"][0]["matched"], 0)

    def test_stop_mid_case_and_before_open(self):
        stop = Event()
        result = self.exercise(stop=stop, progress=lambda *args: stop.set())
        self.assertEqual(result["verdict"], "INCONCLUSIVE")
        self.assertEqual(result["cases"][0]["sent"], 1)
        self.assertEqual(self.exercise(live(), stop=stop)["verdict"], "INCONCLUSIVE")
        self.open_pair.assert_not_called()

    def test_setup_failure_is_redacted(self):
        self.open_pair.side_effect = OSError("private-serial-123")
        result = self.exercise(live())
        self.assertEqual(result["verdict"], "INCONCLUSIVE")
        self.assertNotIn("private-serial", json.dumps(result))
        self.assertNotIn("COM3", json.dumps(result))
        self.assertFalse(self.tx)

    def test_reject_checkout_and_nested_worktrees_before_open(self):
        (self.output / ".git").touch()
        for folder in (self.output / "logs", ROOT):
            with self.assertRaises(ValueError):
                app.run(live(), output=folder)
        self.open_pair.assert_not_called()

    def test_missing_or_invalid_diagnostics(self):
        for frame in (None, Frame(RESPONSE, bytes(8), extended=True),
                      Frame(RESPONSE, bytes(7), dlc=7), Frame(RESPONSE, bytes(8), remote=True)):
            link = Simulator()
            link.diagnostic = lambda data: link.queue("A", frame) if frame else None
            self.assertEqual(self.fake_run(link)["verdict"], "INCONCLUSIVE")
            self.assertEqual(len(self.tx), 1)

    def test_reset_counters_and_ingress(self):
        for offset, expected in ((8, "FAIL"), (28, "FAIL"), (32, "FAIL"), (48, "FAIL"),
                                 (52, "FAIL"), (36, "INCONCLUSIVE")):
            with self.subTest(offset=offset):
                link = Simulator()
                original = link.state

                def changed():
                    state = bytearray(original())
                    if link.received > 100:
                        struct.pack_into("<I", state, offset, 1)
                    return bytes(state)

                link.state = changed
                self.assertEqual(self.fake_run(link)["verdict"], expected)
                self.assertTrue(all(row["stage"] != "S2" for row in self.tx))

    def test_unhealthy_board_stops_before_markers(self):
        link = Simulator()
        original = link.diagnostic

        def unhealthy(data):
            original(data)
            if data == request(3):
                link.remaining = b"\0\1" + link.remaining[2:]  # watchdog blocked

        link.diagnostic = unhealthy
        self.assertEqual(self.fake_run(link)["verdict"], "INCONCLUSIVE")
        self.assertEqual({r["can_id"] for r in self.tx}, {"0x2A1"})


class InterfaceTests(unittest.TestCase):
    def test_cli_requires_confirmation_and_returns_verdict(self):
        with patch.object(cli, "run") as run, redirect_stdout(io.StringIO()), redirect_stderr(io.StringIO()):
            for mode in ("calibrate", "run"):
                args = ["bench", mode, "--backend", "slcan", "--a", "COM3", "--b", "COM4"]
                with patch.object(sys, "argv", args), self.assertRaises(SystemExit) as exc:
                    cli.main()
                self.assertEqual(exc.exception.code, 2)
            run.assert_not_called()
            for verdict, code in (("PASS", 0), ("FAIL", 1), ("INCONCLUSIVE", 2)):
                run.return_value = ("index.html", dict(verdict=verdict, reason="", cases=[]))
                with patch.object(sys, "argv", ["bench", "simulate"]):
                    self.assertEqual(cli.main(), code)

    def test_reject_unsafe_or_ambiguous_settings(self):
        with self.assertRaises(ValueError):
            app.Config("run", a="COM3", b="COM4")
        with self.assertRaises(ValueError):
            live(scenario="drop")
        for backend, a, b in (("gs_usb", "0", "0"), ("gs_usb", "-1", "0"),
                              ("slcan", "COM3", "com3"), ("slcan", "socket://host", "COM1"),
                              ("slcan", "COM3@9600", "COM1"), ("virtual", "0", "1")):
            with self.assertRaises(ValueError):
                usb.channels(backend, a, b)

    def test_tx_vocabulary_and_matcher(self):
        stream = FORWARDING["S1"][0]
        frame = stream.frame(0)
        self.assertTrue(permitted("A", frame, False))
        for illegal in (Frame(0x2A0, bytes(8)), Frame(REQUEST, bytes(8)), stream.frame(100),
                        replace(frame, identifier=0x456), replace(frame, extended=True)):
            self.assertFalse(permitted("A", illegal, False))
        for data in (request(2), request(3), FLOW):
            self.assertTrue(permitted("A", Frame(REQUEST, data), False))
            self.assertFalse(permitted("B", Frame(REQUEST, data), False))
            self.assertFalse(permitted("A", Frame(REQUEST, data), True))
        for change in (dict(dlc=7), dict(remote=True), dict(extended=True), dict(fd=True),
                       dict(error=True), dict(data=stream.frame(1).data)):
            measurement = Measurements(stream)
            measurement.sent = 1
            with self.assertRaises(Failure):
                measurement.observe(replace(frame, **change))

    def test_diagnostic_sequence_and_version(self):
        first = bytes.fromhex("100c010001010180")
        last = bytes.fromhex("2100006400000000")
        for pair in ((first, b"\x22" + last[1:]), (first[:2] + bytes(6), last), (bytes(8),)):
            with self.assertRaises(Interrupted):
                query(3, Mock(), iter(pair).__next__)

    def test_serial_partial_open_releases_first_handle(self):
        driver = Mock()
        a = Mock()
        driver.Bus.side_effect = [a, OSError()]
        with patch.dict(sys.modules, can=driver), patch.object(usb, "discover", return_value=["COM3", "COM4"]):
            with self.assertRaises(OSError), usb.open_pair("slcan", "COM3", "COM4", Event()):
                self.fail("Both adapters must open")
        a.shutdown.assert_called_once()
        a.serialPortOrig.close.assert_called_once()
        self.assertEqual(driver.Bus.call_args.kwargs["bitrate"], 500000)

    def test_gs_usb_driver_selection_and_echo(self):
        driver, util = Mock(), Mock()
        a, b = Mock(), Mock()
        driver.Bus.side_effect = [a, b]
        a.recv.return_value = Mock(arbitration_id=0x123, data=bytes(8), dlc=8, is_extended_id=False,
                                   is_remote_frame=False, is_fd=False, is_error_frame=False, is_rx=False)
        b.recv.return_value = None
        modules = {"can": driver, "usb": Mock(), "usb.util": util}
        with patch.dict(sys.modules, modules), patch.object(usb, "_devices", return_value=[(3, 8), (3, 6)]):
            with usb.open_pair("gs_usb", "1", "0", Event()) as pair:
                self.assertTrue(pair.poll(0.0014)[1].echo)
                a.recv.assert_called_once_with(timeout=0.0)
                self.assertIsNone(pair.poll(0.01))
                pair.send("B", FORWARDING["S2"][0].frame(0))
                b.send.assert_called_once()
        self.assertEqual([c.kwargs["address"] for c in driver.Bus.call_args_list], [6, 8])
        self.assertEqual(util.dispose_resources.call_count, 2)
        a.shutdown.assert_called_once()
        b.shutdown.assert_called_once()


if __name__ == "__main__":
    unittest.main()
