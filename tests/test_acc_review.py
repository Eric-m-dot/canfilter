"""V1e evidence quality, verdicts and USB isolation."""
from contextlib import redirect_stdout, redirect_stderr
import io
import json
from pathlib import Path
from queue import SimpleQueue
import sys
import tempfile
from threading import Event
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from bench import __main__ as cli, app
from bench.acc import analyze_acc
from bench.protocol import Frame, permitted


# Type 2 / long press 3 / lockout 2. The mirror wins arbitration.
INPUT = """timestamp_us,bus,can_id,extended,remote,dlc,data
0,0,1D3,0,0,8,004000000000001C
1000,1,343,0,0,8,00008300000000D1
"""
OUTPUT = """(0.000500) can1 1D3#004000000000001C
(0.001500) can0 2AA#0000830000000037
(0.002000) can0 343#00008300000000D1
"""


class AccReviewTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.ingress = self.root / "private-input.csv"
        self.egress = self.root / "private-output.candump"
        self.traces()
        for target in ("open_pair", "discover", "run"):
            guard = patch.object(app, target, side_effect=AssertionError("Unexpected adapter or runner"))
            mock = guard.start()
            self.addCleanup(guard.stop)
            self.addCleanup(mock.assert_not_called)

    def traces(self, inputs=INPUT, outputs=OUTPUT):
        self.ingress.write_text(inputs, encoding="utf-8")
        self.egress.write_text(outputs, encoding="utf-8")

    def check(self, verdict, issue, mask=0x60):
        result = analyze_acc(self.ingress, self.egress, mask)
        self.assertEqual(result["verdict"], verdict, result["reason"])
        self.assertIn(issue, result["reason"])
        self.assertEqual(result["compatibility"], "UNVERIFIED")
        return result

    def test_partial_coverage_and_distinct_reference_comparison(self):
        result = self.check("INCONCLUSIVE", "1/16")
        self.assertEqual(result["pcm_matched"], 1)
        self.assertEqual(len(result["cases"]), 16)
        case, = [case for case in result["cases"] if case["seen"]]
        self.assertEqual((case["acc_type"], case["allow_long_press"], case["lockout"]), (2, 3, 2))
        self.assertEqual(case["matched"], 1)
        self.assertEqual(case["reference_differences"], ["ACC_TYPE", "ALLOW_LONG_PRESS"])
        self.assertIn("lockout is asserted", case["detail"])
        matches = [(c["acc_type"], c["allow_long_press"]) for c in result["cases"]
                   if not c["reference_differences"]]
        self.assertEqual(matches, [(1, 1), (1, 1)])

    def test_corrupt_changed_or_missing_output(self):
        for old, new, issue in [
                ("8300000000D1", "8200000000D0", "ALLOW_LONG_PRESS 3 to 2"),
                ("830000000037", "4300000000F7", "ACC_TYPE 2 to 1"),
                ("830000000037", "930000000047", "Other payload bits"),
                ("004000000000001C", "00200000000000FC", "LOW_SPEED_LOCKOUT"),
                ("00000037", "000000D1", "checksum"), ("000000D1", "000000D2", "checksum"),
                ("can0 343", "can1 343", "bus"), ("can0 343", "can0 00000343", "flags"),
                ("0.001500", "0.000700", "premature"), ("2AA#", "2FF#", "Unexpected"),
                (OUTPUT.splitlines(True)[1], "", "Missing 1 expected 0x2AA"),
                (OUTPUT.splitlines(True)[2], "", "Missing 1 expected 0x343"),
                (OUTPUT.splitlines(True)[0], "", "Missing 1 expected 0x1D3")]:
            with self.subTest(change=new, issue=issue):
                self.traces(outputs=OUTPUT.replace(old, new))
                self.check("FAIL", issue)
        self.traces(outputs=OUTPUT + OUTPUT.splitlines(True)[-1])
        self.check("FAIL", "duplicate")

    def test_unsupported_or_incomplete_inputs(self):
        for inputs, issue in [
                (INPUT.replace("1000,", "500000,"), "stale"),
                (INPUT.replace("000000D1", "000000D2"), "checksum"),
                (INPUT.replace("1,343", "0,343"), "vehicle A"),
                (INPUT.replace("1,343", "0,2A2"), "vehicle A"),
                (INPUT.replace("8300000000D1", "030000000051"), "outside"),
                (INPUT.replace("1D3", "invalid"), "malformed")]:
            with self.subTest(issue=issue):
                self.traces(inputs, "")
                self.check("INCONCLUSIVE", issue)
        self.traces(INPUT.splitlines(True)[0], "")
        self.check("INCONCLUSIVE", "0/16")

    def test_quiet_profile_and_error_status(self):
        self.check("FAIL", "0x2AA", 0x10)
        self.check("FAIL", "0x2AA", 0)
        with self.assertRaises(ValueError):
            analyze_acc(self.ingress, self.egress, 0xB0)
        self.traces(outputs=OUTPUT + "(0.003000) can0 2A8#0001000000000000\n")
        self.check("FAIL", "error")
        self.traces(outputs=OUTPUT.replace(OUTPUT.splitlines(True)[1], "") + "(0.003000) can0 2A8#0000000000000000\n")
        self.check("FAIL", "0x2A8", 0x10)
        self.check("INCONCLUSIVE", "1/16", 0)

    def test_cli_worker_and_private_reports(self):
        args = ["bench", "check-acc", "--ingress", str(self.ingress), "--egress", str(self.egress)]
        with patch.object(Path, "home", return_value=self.root), redirect_stdout(io.StringIO()) as stdout:
            for extra in ([], ["--mask", "0064"], ["--mask", "00b0"], ["--mask", "60", "--backend", "slcan"]):
                with patch.object(sys, "argv", args + extra), redirect_stderr(io.StringIO()), \
                        self.assertRaises(SystemExit):
                    cli.main()
            with patch.object(sys, "argv", args + ["--mask", "60"]):
                self.assertEqual(cli.main(), 2)
            self.assertIn("1/16", stdout.getvalue())
            with patch.object(sys, "argv", args + ["--mask", "00"]):
                self.assertEqual(cli.main(), 1)
            for stopped in (True, False):
                stop, events = Event(), SimpleQueue()
                if stopped:
                    stop.set()
                else:
                    self.traces("private-secret", OUTPUT)
                app.worker(events, stop, review=(self.ingress, self.egress, 0x60))
                kind, (path, result) = events.get_nowait()
                self.assertEqual(kind, "done")
                self.assertIn("Stopped" if stopped else "malformed", result["reason"])
                self.assertEqual({p.name for p in path.parent.iterdir()}, {"index.html", "result.json"})
                html = path.read_text(encoding="utf-8")
                raw = path.with_name("result.json").read_text(encoding="utf-8")
                self.assertEqual(result, json.loads(raw))
                for token in ("private-", "00008300000000D1", "frames.csv"):
                    self.assertNotIn(token, html + raw)
                for token in ("ALLOW_LONG_PRESS", "ACC_TYPE", "INCONCLUSIVE", "d2e21adc"):
                    self.assertIn(token, html)
        (self.root / ".git").mkdir()
        with self.assertRaises(ValueError):
            app.review_acc(self.ingress, self.egress, 0x60, output=self.root)

    def test_live_transmit_boundary(self):
        for side in ("A", "B"):
            for calibration in (True, False):
                for identifier in (0x1D3, 0x343, 0x2AA, 0x2A2):
                    self.assertFalse(permitted(side, Frame(identifier, bytes(8)), calibration))
        with self.assertRaises(ValueError):
            app.Config(mode="check-acc", confirmed=True, a="COM1", b="COM2")


if __name__ == "__main__":
    unittest.main()
