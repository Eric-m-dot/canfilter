"""Offline application regressions. No physical adapters or vehicle traces."""
from contextlib import contextmanager, nullcontext, redirect_stderr, redirect_stdout
import csv
from dataclasses import replace
import io
import json
from pathlib import Path
from queue import SimpleQueue
import struct
import sys
import tempfile
from threading import Event, Thread
import unittest
from unittest.mock import Mock, patch

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from bench import app, usb
from bench import __main__ as cli
from bench.engine import Failure, Measurements
from bench.protocol import (FLOW, FORWARDING, REQUEST, RESPONSE, STATUS, Frame, Interrupted,
                            permitted, query, request, snapshot)
from bench.simulator import Simulator


def live(mode="run", **kwargs):
    if mode == "run":
        kwargs.setdefault("expected_revision", "00000000")
    return app.Config(mode=mode, confirmed=True, a="COM3", b="COM4", **kwargs)


def alter_reply(link, service, offset, data, after=0):
    """Inject firmware v1 payload bytes before the simulator builds its ISO-TP frames."""
    original = getattr(link, service)

    def reply():
        payload = bytearray(original())
        if link.now() >= after:
            payload[offset:offset + len(data)] = data
        return bytes(payload)

    setattr(link, service, reply)


class BenchTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.output = Path(temp.name)
        opening = patch.object(app, "open_pair")
        self.open_pair = opening.start()
        self.addCleanup(opening.stop)

    def exercise(self, config=app.Config(), **kwargs):
        if config.mode == "run":
            kwargs["power"] = lambda phase, message, confirmation: confirmation.set()
        path, result = app.run(config, output=self.output, **kwargs)
        self.assertEqual(path.parent.parent, self.output.resolve())
        self.assertEqual(result, json.loads(path.with_name("result.json").read_text()))
        html = path.read_text(encoding="utf8")
        self.html = html
        self.assertIn(result["verdict"], html)
        self.assertIn('href="frames.csv"', html)
        self.assertIn('href="result.json"', html)
        self.assertEqual("SIMULATION ONLY" in html, config.mode == "simulate")
        with path.with_name("frames.csv").open(newline="") as f:
            rows = list(csv.DictReader(f))
        self.tx = [row for row in rows if row["event"] == "submit"]
        return result

    def fake_run(self, link, mode="run", **settings):
        self.open_pair.return_value = nullcontext(link)
        return self.exercise(live(mode, **settings))

    def test_full_plan_and_artifacts(self):
        events = []
        result = self.exercise(progress=lambda *args: events.append(args))
        self.open_pair.assert_not_called()
        self.assertEqual(result["verdict"], "PASS")
        self.assertEqual(result["startup"]["expected_mask"], 0x0000)
        self.assertEqual({(s["mask"], s["mode"], s["health_version"]) for s in result["snapshots"]},
                         {(0x0000, 1, 6)})
        self.assertEqual([c["matched"] for c in result["cases"]], [100, 100, 200])
        self.assertEqual(events[-1], ("S3", 200, 200))
        self.assertEqual(result["counts"]["echo"], 480)
        self.assertEqual(result["counts"]["status"], 40)
        self.assertEqual(len(self.tx), 480)
        self.assertEqual({r["can_id"] for r in self.tx}, {"0x123", "0x456", "0x2A1"})
        snapshots = result["snapshots"][-7:]  # Final startup sample through S3.
        self.assertEqual(len(snapshots), 7)
        self.assertEqual([end["received"] - start["received"]
                          for start, end in zip(snapshots, snapshots[1:])], [4, 102, 6, 102, 6, 202])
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
        self.assertNotIn("startup", result)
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
        result = self.exercise(stop=stop, progress=lambda stage, *_: stage == "S1" and stop.set())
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
                app.run(live(), output=folder, power=Mock())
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

    def test_ingress_discrepancies_between_stages_stop_before_markers(self):
        # Each startup snapshot takes four submissions. Each completed
        # single-direction case adds 100 markers and two snapshots.
        for stage, completed in (("S1", 56), ("S2", 164), ("S3", 272)):
            for change in (1, -1):
                with self.subTest(stage=stage, change=change):
                    link = Simulator()
                    send = link.send

                    def shift_counter(side, frame):
                        if link.received == completed:
                            link.send = send
                            link.received += change
                        send(side, frame)

                    link.send = shift_counter
                    result = self.fake_run(link)
                    self.assertEqual(result["verdict"], "INCONCLUSIVE")
                    self.assertIn("RX delta", result["reason"])
                    self.assertEqual(result["cases"][-1]["name"], stage)
                    self.assertEqual(result["cases"][-1]["sent"], 0)

    def test_ingress_wrap_between_startup_and_s1(self):
        link = Simulator()
        # RX at the last startup state request is 0xffffffff.
        link.received = 0xFFFFFFFF - 55
        send = link.send

        def wrap_counter(side, frame):
            if link.received == 0xFFFFFFFF:
                link.received = -1
            send(side, frame)

        link.send = wrap_counter
        self.assertEqual(self.fake_run(link)["verdict"], "PASS")

    def test_status_after_final_state_read_can_fail_s3(self):
        for offset, key in enumerate(("rx_errors", "send_errors", "can_errors", "overflows"), 1):
            with self.subTest(counter=key):
                link = Simulator()
                health = link.health

                def late_error():
                    if link.received == 479:  # Last health request, after S3 state.
                        data = bytearray(8)
                        data[offset] = 1
                        link.queue("A", Frame(STATUS, bytes(data)))
                    return health()

                link.health = late_error
                result = self.fake_run(link)
                self.assertEqual(result["verdict"], "FAIL")
                self.assertIn(key, result["reason"])
                self.assertEqual(result["counts"]["error"], 0)  # No CAN error frame.
                self.assertEqual([c["verdict"] for c in result["cases"]], ["PASS", "PASS", "FAIL"])

    def test_status_error_before_initial_snapshot_blocks_baseline(self):
        link = Simulator()
        link.queue("A", Frame(STATUS, bytes.fromhex("5200000100000000")))
        result = self.fake_run(link)
        self.assertEqual(result["verdict"], "INCONCLUSIVE")
        self.assertIn("can_errors", result["reason"])
        self.assertFalse(self.tx)

    def assert_startup_blocked(self, result, verdict="INCONCLUSIVE"):
        self.assertEqual(result["verdict"], verdict)
        self.assertEqual(result["startup"]["verdict"], verdict)
        self.assertTrue(result["startup"]["detail"])
        self.assertFalse(result["cases"])
        self.assertEqual({r["can_id"] for r in self.tx}, {"0x2A1"})

    def test_startup_window_precedes_all_markers(self):
        link = Simulator()
        events = []
        self.open_pair.return_value = nullcontext(link)
        result = self.exercise(live(), progress=lambda *args: events.append(args))
        self.assertEqual(result["verdict"], "PASS")
        startup = result["startup"]
        self.assertEqual(startup["verdict"], "PASS")
        self.assertEqual(startup["required_s"], 130)
        self.assertGreaterEqual(startup["elapsed_s"], 130)
        self.assertEqual(startup["expected_revision"], "00000000")
        self.assertEqual(startup["expected_mask"], 0x0000)
        self.assertEqual(events[:131], [("Startup", i, 130) for i in range(131)])
        self.assertEqual(events[131], ("S1", 1, 100))
        boot = result["snapshots"][:-6]
        self.assertEqual(len(boot), 14)
        self.assertLess(boot[0]["uptime_ms"], 1000)
        self.assertGreaterEqual(boot[-1]["uptime_ms"] - boot[0]["uptime_ms"], 130000)
        for prev, current in zip(boot, boot[1:]):
            self.assertEqual(current["received"] - prev["received"], 4)
            self.assertAlmostEqual(current["uptime_ms"] - prev["uptime_ms"], 10000, delta=150)
        first = next(i for i, row in enumerate(self.tx) if row["can_id"] != "0x2A1")
        self.assertGreaterEqual(int(self.tx[first]["elapsed_us"]) - int(self.tx[0]["elapsed_us"]), 130_000_000)
        self.assertEqual([row["data_hex"] for row in self.tx[:first]],
                         [p.hex().upper() for p in (request(3), FLOW, request(2), FLOW)] * 15)
        self.assertTrue(all(row["port"] == "A" for row in self.tx[:first]))

    def test_startup_wrong_firmware_or_intended_settings(self):
        for settings in (dict(expected_revision="deadbeef"), dict(expected_mask=0x0010), dict(expected_mask=0x0060)):
            with self.subTest(settings=settings):
                self.assert_startup_blocked(self.fake_run(Simulator(), **settings))
                self.assertEqual(len(self.tx), 4)

    def test_old_firmware_with_matching_mask_cannot_pass_startup(self):
        for version in (1, 2, 3, 4, 5):
            for mask in (0, 0x0060, 0x0010):
                with self.subTest(version=version, mask=mask):
                    link = Simulator(mask=mask)
                    alter_reply(link, "health", 0, bytes([version]))
                    result = self.fake_run(link, expected_mask=mask)
                    self.assert_startup_blocked(result)
                    self.assertIn("health version 6", result["reason"])
                    self.assertEqual("startup_selection" in result["snapshots"][0], version == 5)
                    self.assertEqual("late_command" in result["snapshots"][0], version == 5)
                    self.assertEqual(len(self.tx), 4)

    def test_startup_blocks_legacy_masks_even_when_diagnostics_agree(self):
        for mask in (0x0004, 0x0020, 0x0040, 0x0064, 0x0074, 0x00B0, 0x0100):
            with self.subTest(mask=mask):
                link = Simulator()
                alter_reply(link, "state", 2, struct.pack("<H", mask))
                alter_reply(link, "health", 8, struct.pack("<H", mask))
                result = self.fake_run(link)
                self.assert_startup_blocked(result)
                self.assertIn(f"Unsupported filter feature mask 0x{mask:04X}", result["reason"])
                self.assertEqual(len(self.tx), 4)

    def test_simulated_profiles_keep_transmit_plan_read_only(self):
        baseline = None
        for mask, mode, label in ((0x0000, 1, "STOCK (factory ACC)"), (0x0060, 1, "FILTER (automatic)"),
                                  (0x0010, 2, "PASSTHRU (temporary)")):
            with self.subTest(mask=mask):
                result = self.exercise(app.Config(expected_mask=mask))
                self.open_pair.assert_not_called()
                self.assertEqual(result["verdict"], "PASS")
                self.assertEqual(result["counts"]["status"], 40 if mode == 1 else 0)
                self.assertEqual({(s["mask"], s["mode"]) for s in result["snapshots"]}, {(mask, mode)})
                self.assertIn(f"<td>{label}</td><td>0x{mask:04X}</td>", self.html)
                self.assertFalse(any(s["late_command"] for s in result["snapshots"]))
                selections = [s["startup_selection"] for s in result["snapshots"]]
                if mask == 0x0060:
                    self.assertEqual(selections, ["LISTENING"] * 20)
                    self.assertIn("<td>LISTENING</td>", self.html)
                    self.assertNotIn("<td>STOCK_TIMEOUT</td>", self.html)
                else:
                    self.assertEqual(set(selections), {"DISABLED"})
                if mask == 0x0010:
                    self.assertEqual({(s["requested_mask"], s["save_result"]) for s in result["snapshots"]},
                                     {(0x0010, 0x83)})
                else:
                    self.assertEqual({(s["loaded"], s["save_result"]) for s in result["snapshots"]},
                                     {(1 if mask == 0 else 0, 0x80)})
                requests = [(r["port"], r["can_id"], r["data_hex"]) for r in self.tx]
                if baseline is None:
                    baseline = requests
                self.assertEqual(requests, baseline)

    def test_filter_listens_without_a_deadline_and_rejects_unknown_state(self):
        link = Simulator(mask=0x0060)
        for clock in (0, 59.999, 60, 130, 3600, 86400):
            link.clock = clock
            sample = snapshot("test", link.state(), link.health())
            self.assertEqual(sample["startup_selection"], "LISTENING")
        for code, name in ((2, "FILTER"), (4, "STOCK_LOSS"), (5, "STOCK_RESET")):
            state = link.state()[:58] + bytes((code, int(code != 2)))
            sample = snapshot("test", state, link.health())
            self.assertEqual(sample["startup_selection"], name)
            self.assertIs(sample["late_command"], code != 2)
        for offset, value in ((58, 3), (58, 6), (59, 2)):
            link = Simulator(mask=0x0060)
            alter_reply(link, "state", offset, bytes([value]))
            self.assert_startup_blocked(self.fake_run(link, expected_mask=0x0060))

    def test_stock_timeout_is_readable_only_on_v5(self):
        link = Simulator(mask=0x0060)
        old_health = b"\x05" + link.health()[1:]
        state = link.state()[:58] + b"\x03\x00"
        self.assertEqual(snapshot("test", state, old_health)["startup_selection"], "STOCK_TIMEOUT")
        with self.assertRaises(Interrupted):
            snapshot("test", state, link.health())

    def test_filter_requires_cold_selection_observation(self):
        for flags in (0, 1, 4, 0x22):
            with self.subTest(flags=flags):
                link = Simulator(mask=0x0060)
                alter_reply(link, "health", 1, bytes([flags]))
                self.assert_startup_blocked(self.fake_run(link, expected_mask=0x0060))
        link = Simulator(mask=0x0060)
        alter_reply(link, "health", 2, b"\x02")
        self.assert_startup_blocked(self.fake_run(link, expected_mask=0x0060))
        link = Simulator(mask=0x0060)
        link.clock = 60
        result = self.fake_run(link, expected_mask=0x0060)
        self.assert_startup_blocked(result)
        self.assertIn("bench observation", result["reason"])
        self.assertEqual(result["snapshots"][0]["startup_selection"], "LISTENING")
        link = Simulator(mask=0x0060)
        alter_reply(link, "health", 1, b"\x07")  # POR plus PIN and software
        self.assertEqual(self.fake_run(link, expected_mask=0x0060)["verdict"], "PASS")

    def test_unexpected_selection_and_late_commands_fail(self):
        for mask, after, code in ((0, 0, 1), (0x10, 0, 1), (0x60, 0, 2), (0x60, 0, 5),
                                  (0x60, 60, 2), (0x60, 70, 4)):
            with self.subTest(mask=mask, after=after, code=code):
                link = Simulator(mask=mask)
                alter_reply(link, "state", 58, bytes([code]), after=after)
                self.assert_startup_blocked(self.fake_run(link, expected_mask=mask), "FAIL")
        for after in (65, 131):
            with self.subTest(after=after):
                link = Simulator(mask=0x0060)
                alter_reply(link, "state", 58, b"\x04\x01", after=after)
                result = self.fake_run(link, expected_mask=0x0060)
                self.assertEqual(result["verdict"], "FAIL")
                self.assertIn("late ACC command", result["reason"])
                self.assertTrue(result["snapshots"][-1]["late_command"])
                self.assertIn("<td>STOCK_LOSS</td><td>Yes</td>", self.html)

    def test_inconsistent_mask_mode_or_temporary_selection_stops_before_markers(self):
        for mask, mode in ((0x0010, 1), (0x0060, 2), (0x0010, 5), (0x0060, 5), (0, 5)):
            with self.subTest(mask=mask, mode=mode):
                link = Simulator(mask=mask)
                alter_reply(link, "health", 3, bytes([mode]))
                self.assert_startup_blocked(self.fake_run(link, expected_mask=mask))
        for offset, data in ((5, b"\x80"), (5, b"\0"), (10, b"\x00\0"), (10, b"\xB0\0")):
            with self.subTest(offset=offset, data=data):
                link = Simulator(mask=0x0010)
                alter_reply(link, "health", offset, data)
                result = self.fake_run(link, expected_mask=0x0010)
                self.assert_startup_blocked(result)
                self.assertIn("temporary selection", result["reason"])

    def test_filter_requires_saved_or_explicit_selection(self):
        link = Simulator(mask=0x0060)
        alter_reply(link, "health", 4, b"\x01")  # EMPTY, no request at boot
        self.assert_startup_blocked(self.fake_run(link, expected_mask=0x0060))
        for result in (0, 0x83):
            with self.subTest(save_result=result):
                link = Simulator(mask=0x0060)
                alter_reply(link, "health", 4, bytes([1, result, 1]))
                self.assert_startup_blocked(self.fake_run(link, expected_mask=0x0060))
                link = Simulator(mask=0x0060)
                alter_reply(link, "health", 4, bytes([1, result, 1]))
                alter_reply(link, "health", 10, b"\x60\0")
                self.assertEqual(self.fake_run(link, expected_mask=0x0060)["verdict"], "PASS")

    def test_startup_matching_passthrough_and_retained_boot_count(self):
        link = Simulator(mask=0x0010)
        # PIN, POR and software reset flags can coexist on a healthy boot.
        alter_reply(link, "health", 1, bytes([7, 3]))
        alter_reply(link, "state", 4, bytes.fromhex("deadbeef"))
        result = self.fake_run(link, expected_revision="deadbeef", expected_mask=0x0010)
        self.assertEqual(result["verdict"], "PASS")
        self.assertEqual(result["snapshots"][-1]["mode"], 2)

    def test_startup_unsafe_baseline(self):
        # Include nonzero high bytes on each cumulative error counter.
        for offset in (28, 32, 48, 52):
            with self.subTest(counter=offset):
                link = Simulator()
                alter_reply(link, "state", offset, struct.pack("<I", 256))
                self.assert_startup_blocked(self.fake_run(link))
        for offset, value in ((1, 0x0A), (1, 0x10), (2, 10), (3, 2), (3, 4),
                              (4, 3), (5, 0x81), (7, 8)):
            with self.subTest(health=offset, value=value):
                link = Simulator()
                alter_reply(link, "health", offset, bytes([value]))
                self.assert_startup_blocked(self.fake_run(link))
        for offset in (56, 57):
            with self.subTest(controller=offset):
                link = Simulator()
                alter_reply(link, "state", offset, b"\x00")
                self.assert_startup_blocked(self.fake_run(link))

    def test_startup_changes_in_last_interval(self):
        for service, offset, data in (("health", 0, b"\x02"), ("health", 1, b"\x04"), ("health", 2, b"\x02"),
                                      ("state", 4, b"\x77"), ("state", 8, bytes(4)),
                                      ("state", 48, b"\x01")):
            with self.subTest(service=service, offset=offset):
                link = Simulator()
                alter_reply(link, service, offset, data, after=125)
                self.assert_startup_blocked(self.fake_run(link), "FAIL")
        link = Simulator()
        alter_reply(link, "state", 36, struct.pack("<I", 100), after=125)
        self.assert_startup_blocked(self.fake_run(link))

    def test_startup_requires_healthy_checkpoint_in_normal_mode(self):
        link = Simulator()
        alter_reply(link, "state", 1, b"\x01")  # CRASH_STATE_PENDING never clears.
        self.assert_startup_blocked(self.fake_run(link))

    def test_startup_monitors_both_ports_between_snapshots(self):
        for side, frame, verdict in (("A", Frame(0, bytes(8), error=True), "FAIL"),
                                     ("B", Frame(0x123, bytes(8)), "INCONCLUSIVE")):
            with self.subTest(side=side):
                link = Simulator()
                self.open_pair.return_value = nullcontext(link)

                def inject(stage, seconds, required):
                    if stage == "Startup" and seconds == 65:
                        link.queue(side, frame)

                self.assert_startup_blocked(self.exercise(live(), progress=inject), verdict)
                self.assertLess(link.now(), 66)

    def test_startup_requires_continuous_observation_and_advancing_board_clock(self):
        link = Simulator()
        self.open_pair.return_value = nullcontext(link)

        def suspended(stage, seconds, required):
            if stage == "Startup" and seconds == 65:
                link.clock += 15

        self.assert_startup_blocked(self.exercise(live(), progress=suspended))
        self.assertEqual(len(self.tx), 7 * 4)  # No burst to replace the missed samples.
        # Still monotonically increasing, but several seconds behind the host.
        link = Simulator()
        alter_reply(link, "state", 8, struct.pack("<I", 126000), after=125)
        self.assert_startup_blocked(self.fake_run(link))

    def test_stop_during_startup(self):
        stop = Event()

        def progress(stage, elapsed, required):
            if stage == "Startup" and elapsed == 65:
                stop.set()

        result = self.exercise(stop=stop, progress=progress)
        self.assert_startup_blocked(result)
        self.assertEqual(result["startup"]["elapsed_s"], 65)

    def test_pause_during_startup_snapshot_even_when_clocks_agree(self):
        for second in (10, 130):
            with self.subTest(second=second):
                link = Simulator()
                send = link.send

                def stall(side, frame):
                    if link.received == 4 * (second // 10):
                        # The simulator uses this clock for both host and firmware.
                        link.clock += 1.7
                    send(side, frame)

                link.send = stall
                result = self.fake_run(link)
                self.assert_startup_blocked(result)
                self.assertIn("Gap in startup monitoring", result["reason"])
                self.assertEqual(result["snapshots"][-1]["stage"], f"Startup {second} s")


class PoweredSessionTests(unittest.TestCase):
    """Use real worker events and a virtual clock. Never open a physical USB port."""

    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.output = Path(temp.name)
        self.link = Simulator()
        self.closed = Event()
        self.stop = Event()
        self.events = SimpleQueue()

        @contextmanager
        def connected(*args):
            try:
                yield self.link
            finally:
                self.closed.set()

        for mock in (patch.object(app, "open_pair", side_effect=connected),
                     patch.object(app, "_destination", return_value=self.output)):
            mock.start()
            self.addCleanup(mock.stop)

    def prompt(self, expected):
        while True:
            kind, data = self.events.get(timeout=3)
            if kind != "progress":
                break
        self.assertEqual(kind, "power")
        phase, message, confirmation = data
        self.assertEqual(phase, expected)
        self.assertFalse(self.closed.is_set())
        self.assertFalse(confirmation.is_set())
        return confirmation

    def start(self, **kwargs):
        self.thread = Thread(target=app.worker, args=(self.events, self.stop, live(**kwargs)), daemon=True)
        self.thread.start()
        on = self.prompt("on")
        self.assertEqual(self.link.received, 0)
        return on

    def finish(self, off, verdict):
        sent = self.link.received
        self.assertFalse(self.closed.is_set())
        self.assertFalse((self.output / "result.json").exists())
        off.set()
        self.thread.join(timeout=3)
        self.assertFalse(self.thread.is_alive())
        self.assertTrue(self.closed.is_set())
        self.assertEqual(self.link.received, sent)
        kind, (path, result) = self.events.get(timeout=1)
        self.assertEqual(kind, "done")
        self.assertEqual(result["verdict"], verdict)
        self.assertTrue(result["power"]["off_confirmed"])
        self.assertEqual(result, json.loads(path.with_name("result.json").read_text()))
        html = path.read_text(encoding="utf8")
        self.assertIn("Power off confirmed", html)
        self.assertIn("Startup verification", html)
        with path.with_name("frames.csv").open(newline="") as trace:
            shutdown = [row for row in csv.DictReader(trace) if row["stage"] == "Power off"]
        self.assertTrue(all(row["event"] == "receive" for row in shutdown))
        return result

    def test_pass_keeps_receiving_until_explicit_off(self):
        self.start().set()
        off = self.prompt("off")
        self.assertEqual(self.link.received, 480)
        self.wait_for_shutdown_frame("A", Frame(0x2A8, bytes(8)))
        result = self.finish(off, "PASS")
        self.assertEqual(result["counts"]["status"], 41)
        self.assertTrue(result["power"]["on_confirmed"])
        self.assertFalse(result["power"]["monitor_interrupted"])

    def wait_for_shutdown_frame(self, side, frame):
        # Synchronize on consumption rather than a wall-clock sleep. The worker
        # continues receiving while the operator considers the OFF prompt.
        read = Event()
        poll = self.link.poll

        def deliver(seconds):
            self.link.poll = poll
            read.set()
            return side, frame

        self.link.poll = deliver
        self.assertTrue(read.wait(2))
        self.assertFalse(self.closed.is_set())

    def test_cancel_before_power_on_still_requires_off(self):
        stale_on = self.start()
        self.stop.set()
        off = self.prompt("off")
        stale_on.set()
        result = self.finish(off, "INCONCLUSIVE")
        self.assertFalse(result["power"]["on_confirmed"])
        self.assertEqual(self.link.received, 0)

    def test_cancel_during_startup_keeps_pair_open(self):
        poll = self.link.poll

        def cancel(seconds):
            if self.link.now() > 35:
                self.stop.set()
            return poll(seconds)

        self.link.poll = cancel
        self.start().set()
        off = self.prompt("off")
        self.wait_for_shutdown_frame("A", Frame(RESPONSE, bytes(8)))
        result = self.finish(off, "INCONCLUSIVE")
        self.assertFalse(result["power"]["monitor_interrupted"])
        self.assertTrue(result["power"]["on_confirmed"])
        self.assertEqual(result["startup"]["verdict"], "INCONCLUSIVE")
        self.assertFalse(result["cases"])

    def test_setup_mismatch_waits_for_power_off(self):
        self.start(expected_revision="DEADBEEF").set()
        result = self.finish(self.prompt("off"), "INCONCLUSIVE")
        self.assertEqual(result["startup"]["expected_revision"], "deadbeef")
        self.assertFalse(result["cases"])

    def test_forwarding_fault_holds_ports(self):
        self.link.scenario = "duplicate"
        self.start().set()
        result = self.finish(self.prompt("off"), "FAIL")
        self.assertEqual(result["cases"][0]["verdict"], "FAIL")
        self.assertEqual(result["startup"]["verdict"], "PASS")

    def test_cleanup_error_preserves_observed_failure(self):
        @contextmanager
        def broken_cleanup(*args):
            try:
                yield self.link
            finally:
                self.closed.set()
                raise OSError("private serial details")

        app.open_pair.side_effect = broken_cleanup
        self.link.scenario = "error"
        self.start().set()
        result = self.finish(self.prompt("off"), "FAIL")
        self.assertIn("CAN error frame", result["reason"])
        self.assertIn("cleanup", result["reason"])
        self.assertEqual(result["cases"][0]["verdict"], "FAIL")
        self.assertNotIn("private serial", json.dumps(result))

    def test_lost_adapter_keeps_remaining_peer_open_and_redacts_error(self):
        retried = Event()

        def lost(seconds):
            if self.link.poll.call_count >= 2:
                retried.set()
            raise OSError("USB serial 123")

        self.link.poll = Mock(side_effect=lost)
        self.start().set()
        off = self.prompt("off")
        self.assertTrue(retried.wait(2))
        result = self.finish(off, "INCONCLUSIVE")
        self.assertTrue(result["power"]["monitor_interrupted"])
        self.assertNotIn("USB serial", json.dumps(result))

    def test_error_during_shutdown_prevents_pass(self):
        self.start().set()
        off = self.prompt("off")
        self.wait_for_shutdown_frame("B", Frame(0, b"", dlc=0, error=True))
        result = self.finish(off, "FAIL")
        self.assertEqual(result["counts"]["error"], 1)
        self.assertTrue(result["power"]["monitor_interrupted"])

    def test_filter_status_error_during_shutdown_prevents_pass(self):
        self.start().set()
        off = self.prompt("off")
        self.wait_for_shutdown_frame("A", Frame(STATUS, bytes.fromhex("120000010000a0e0")))
        result = self.finish(off, "FAIL")
        self.assertIn("can_errors", result["reason"])
        self.assertEqual(result["counts"]["status"], 41)
        self.assertEqual(result["counts"]["error"], 0)

    def test_control_inputs_required_before_open(self):
        for revision in ("", "1234567", "12345678a", "1234567z", " 12345678"):
            with self.assertRaises(ValueError):
                live(expected_revision=revision)
        for mask in (-4, 0x80, 0x01, 0x04, 0x20, 0x40, 0x64, 0x74, 0xB0, 0x10064, "0x64", False):
            with self.assertRaises(ValueError):
                live(expected_mask=mask)
        self.assertEqual(app.parse_mask("0000"), 0)
        self.assertEqual(app.parse_mask("0060"), 0x60)
        self.assertEqual(app.parse_mask("0x0010"), 0x10)
        for mask in ("-0x01", "0064", "0x0074", "0x00b0", "0x00B4", "0x0030"):
            with self.assertRaises(ValueError):
                app.parse_mask(mask)
        with self.assertRaises(ValueError):
            app.run(live())
        with patch.object(sys.stdin, "isatty", return_value=False), self.assertRaises(ValueError):
            cli._live(live())
        with (patch.object(sys.stdin, "isatty", return_value=True), redirect_stdout(io.StringIO()),
              self.assertRaises(ValueError)):
            cli._live(live())
        app.open_pair.assert_not_called()

    def test_cli_requires_explicit_off_even_after_interrupt(self):
        answers = [KeyboardInterrupt, "", KeyboardInterrupt, EOFError, "on", "off"]
        with (patch.object(sys.stdin, "isatty", return_value=True),
              patch("builtins.input", side_effect=answers) as read,
              patch.object(cli.time, "sleep"), redirect_stdout(io.StringIO()), redirect_stderr(io.StringIO()),
              patch.object(sys.stdout, "isatty", return_value=True)):
            path, result = cli._live(live())
        self.assertEqual(read.call_count, len(answers))
        self.assertTrue(self.closed.is_set())
        self.assertEqual(self.link.received, 0)
        self.assertTrue(result["power"]["off_confirmed"])
        self.assertFalse(result["power"]["on_confirmed"])
        self.assertEqual(result["verdict"], "INCONCLUSIVE")

    def test_cli_live_success(self):
        args = ["bench", "run", "--backend", "slcan", "--a", "COM3", "--b", "COM4",
                "--revision", "00000000", "--isolated"]
        with (patch.object(sys.stdin, "isatty", return_value=True), patch.object(sys, "argv", args),
              patch("builtins.input", side_effect=["on", "off"]), redirect_stdout(io.StringIO()) as output,
              patch.object(sys.stdout, "isatty", return_value=True)):
            self.assertEqual(cli.main(), 0)
        self.assertIn("130/130 seconds", output.getvalue())
        self.assertIn("Power-off confirmed", output.getvalue())
        self.assertTrue(self.closed.is_set())


class InterfaceTests(unittest.TestCase):
    def test_cli_profiles_for_simulation_and_live_expectations(self):
        with (patch.object(cli, "run") as offline, patch.object(cli, "_live") as powered,
              redirect_stdout(io.StringIO())):
            offline.return_value = powered.return_value = ("index.html", dict(verdict="PASS", reason="", cases=[]))
            for mode, call in (("simulate", offline), ("run", powered)):
                args = ["bench", mode]
                if mode == "run":
                    args += ["--backend", "slcan", "--a", "COM3", "--b", "COM4", "--revision", "00000000", "--isolated"]
                for mask in (None, "0x0060", "0000", "0010"):
                    argv = args + (["--mask", mask] if mask else [])
                    with self.subTest(mode=mode, mask=mask), patch.object(sys, "argv", argv):
                        self.assertEqual(cli.main(), 0)
                        self.assertEqual(call.call_args.args[0].expected_mask, int(mask or "00", 16))

    def test_cli_rejects_legacy_masks_before_power_or_usb(self):
        args = ["bench", "run", "--backend", "slcan", "--a", "COM3", "--b", "COM4",
                "--revision", "00000000", "--isolated", "--mask"]
        with patch.object(cli, "_live") as powered, redirect_stderr(io.StringIO()):
            for mask in ("0x0064", "0074", "00b0"):
                with patch.object(sys, "argv", [*args, mask]), self.assertRaises(SystemExit) as exc:
                    cli.main()
                self.assertEqual(exc.exception.code, 2)
            powered.assert_not_called()

    def test_cli_requires_confirmation_and_returns_verdict(self):
        with (patch.object(cli, "run") as run, patch.object(cli, "_live") as powered,
              redirect_stdout(io.StringIO()), redirect_stderr(io.StringIO())):
            for mode in ("calibrate", "run"):
                args = ["bench", mode, "--backend", "slcan", "--a", "COM3", "--b", "COM4"]
                if mode == "run":
                    args.extend(("--revision", "00000000"))
                with patch.object(sys, "argv", args), self.assertRaises(SystemExit) as exc:
                    cli.main()
                self.assertEqual(exc.exception.code, 2)
            run.assert_not_called()
            powered.assert_not_called()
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
        last = bytes.fromhex("2100000000000000")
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
        for bus in (a, b):
            bus.gs_usb.gs_usb.ctrl_transfer.return_value = bytes(2)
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

    def test_quiet_gs_usb_disconnect_is_detected_without_can_sends(self):
        a, b = Mock(), Mock()
        a.recv.return_value = b.recv.return_value = None
        a.gs_usb.gs_usb.ctrl_transfer.return_value = bytes(2)
        b.gs_usb.gs_usb.ctrl_transfer.side_effect = [bytes(2), OSError("private USB details")]
        pair = usb.Pair({"A": a, "B": b}, Mock(), "gs_usb")
        pair.now = Mock(return_value=0)
        pair.verify_connected()
        self.assertIsNone(pair.poll(0.01))
        pair.now.return_value = 1
        with self.assertRaisesRegex(Interrupted, "status check failed on B"):
            pair.poll(0.01)
        for bus in (a, b):
            bus.gs_usb.gs_usb.ctrl_transfer.assert_called_with(0x80, 0, data_or_wLength=2, timeout=100)
            self.assertEqual(bus.gs_usb.gs_usb.ctrl_transfer.call_count, 2)
            bus.send.assert_not_called()


if __name__ == "__main__":
    unittest.main()
