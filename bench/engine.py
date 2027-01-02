"""Low-load, isolated Phase 4 checks shared by the desktop app and CLI."""
from .protocol import (CALIBRATION, FORWARDING, HEALTH_VERSION, IDS, MASK_MODES, NORMAL_MASK,
                       OPPOSITE, PASSTHROUGH_MASK, RESPONSE, SAVE_TEMPORARY,
                       STARTUP_SECONDS, STATUS, STOCK_MASK, Interrupted, permitted, query, snapshot)


# In firmware v1, status bytes 1..4 are the low bytes of these state counters.
ERROR_COUNTERS = ("rx_errors", "send_errors", "can_errors", "overflows")
# Only constrains when the bench begins observing a cold boot. Automatic
# controller selection in the gateway has no elapsed-time limit.
FIRST_SNAPSHOT_LIMIT_MS = 60_000


class Failure(Exception):
    """An observed violation, distinct from incomplete evidence."""


def check_filter_errors(values, *, has_baseline):
    for key, value in zip(ERROR_COUNTERS, values, strict=True):
        if value:
            if has_baseline:
                raise Failure(f"Filter counter changed during the test ({key}).")
            raise Interrupted(f"Filter already reports errors at startup ({key}).")


class Measurements:
    def __init__(self, stream):
        self.stream = stream
        self.seen = set()
        self.sent = self.invalid = self.duplicates = self.reordered = 0
        self.last = -1

    def observe(self, frame):
        number = int.from_bytes(frame.data[4:], "big")
        if not frame.classic() or number >= self.sent or frame != self.stream.frame(number):
            self.invalid += 1
            raise Failure("Unexpected payload, flags, DLC or unsent counter.")
        if number in self.seen:
            self.duplicates += 1
            raise Failure(f"Counter {number} arrived twice.")
        self.seen.add(number)
        if number < self.last:
            self.reordered += 1
            raise Failure(f"Counter {number} arrived after {self.last}.")
        self.last = number

    def summary(self):
        return dict(source=self.stream.source, expected=self.stream.count,
                    sent=self.sent, matched=len(self.seen), invalid=self.invalid,
                    missing=sorted(set(range(self.sent)) - self.seen),
                    duplicates=self.duplicates, reordered=self.reordered)


class Runner:
    def __init__(self, link, result, log, stop, progress):
        self.link, self.result, self.log = link, result, log
        self.stop, self.progress = stop, progress
        self.calibration = result["mode"] == "calibrate"
        self.start = link.now()
        self.stage = "preflight"
        self.submitted = 0
        self.last_state_submission = 0

    def check_stop(self):
        if self.stop.is_set():
            raise Interrupted("Stopped by operator. Unfinished checks need a new run.")

    def record(self, side, action, frame):
        self.log.writerow([round((self.link.now() - self.start) * 1e6), self.stage, side, action,
                           f"0x{frame.identifier:03X}", frame.dlc, frame.data.hex().upper(),
                           int(frame.extended), int(frame.remote), int(frame.fd),
                           int(frame.error), int(frame.echo)])

    def send(self, side, frame):
        self.check_stop()
        if not permitted(side, frame, self.calibration):
            raise Interrupted("Blocked a frame outside the bench test plan.")
        self.link.send(side, frame)
        self.submitted += 1
        self.record(side, "submit", frame)

    def listen(self, seconds, streams=None, diagnostic=False, *, shutdown=False):
        deadline = self.link.now() + seconds
        counts = self.result["counts"]
        while (left := deadline - self.link.now()) > 0:
            if not shutdown:
                self.check_stop()
            event = self.link.poll(left)
            if event is None:
                continue
            side, frame = event
            self.record(side, "receive", frame)
            if frame.error:
                counts["error"] += 1
                raise Failure(f"CAN error frame observed on {side}. Stop and check the setup.")
            if frame.echo:
                counts["echo"] += 1
                continue
            if side == "A" and not self.calibration and frame.classic():
                if frame.identifier == STATUS:
                    counts["status"] += 1
                    # Status can be the only evidence after the final state read.
                    # Zero low bytes never replace a full diagnostic check.
                    check_filter_errors(frame.data[1:5], has_baseline=bool(self.result["snapshots"]))
                    continue
                if diagnostic and frame.identifier == RESPONSE:
                    return frame.data
            source = OPPOSITE[side]
            if streams and source in streams and frame.identifier == IDS[source]:
                streams[source].observe(frame)
                continue
            counts["other"] += 1
            if shutdown and self.stop.is_set():
                # Cancellation can leave a reply or marker in flight. Record
                # it without triggering more flow control or ending reception.
                continue
            raise Interrupted(f"Unexpected traffic on {side}. Check isolation, mapping and echoes.")
        if diagnostic:
            raise Interrupted("No complete diagnostic reply on A. Check power, CAN1 and firmware.")
        if not shutdown:
            self.check_stop()

    def read_snapshot(self, stage, before=True):
        self.stage = stage
        # Keep state requests closest to the stream for a precise ingress count.
        replies = {}
        for service in ((3, 2) if before else (2, 3)):
            if service == 2:
                # The firmware captures RX on the state request, before flow
                # control. Count all submissions between successive state reads,
                # including the diagnostics between forwarding cases.
                state_submission = self.submitted + 1
            replies[service] = query(service, self.send, lambda: self.listen(0.75, diagnostic=True))
        current = snapshot(stage, replies[2], replies[3])
        history = self.result["snapshots"]
        previous = history[-1] if history else None
        history.append(current)
        if current.get("late_command"):
            raise Failure("A late ACC command was detected after stock forwarding was locked.")
        stable = ("revision", "health_version", "starts", "reset_flags", "mask", "mode",
                  "loaded", "save_result", "sequence", "requested_mask")
        if previous and (current["uptime_ms"] <= previous["uptime_ms"] or
                         any(current[k] != previous[k] for k in stable)):
            raise Failure("Filter restarted, uptime stalled or configuration changed.")
        check_filter_errors((current[key] for key in ERROR_COUNTERS), has_baseline=previous is not None)
        if previous:
            ingress = (current["received"] - previous["received"]) & 0xFFFFFFFF
            expected = state_submission - self.last_state_submission
            if ingress != expected:
                raise Interrupted(f"Filter RX delta was {ingress}, expected {expected} at {stage}.")
        self.last_state_submission = state_submission
        target = self.result["startup"]
        if current["revision"] != target["expected_revision"]:
            raise Interrupted("Filter revision differs from the expected build.")
        expected_mask = target["expected_mask"]
        if current["health_version"] != HEALTH_VERSION:
            raise Interrupted(f"The bench requires health version {HEALTH_VERSION}. Check the installed image.")
        if current["mask"] not in MASK_MODES:
            raise Interrupted(f"Unsupported filter feature mask 0x{current['mask']:04X}. Check firmware and settings.")
        if current["mask"] != expected_mask or current["mode"] != MASK_MODES[expected_mask]:
            raise Interrupted("Filter feature mask or operating mode differs from the intended setup.")
        if expected_mask == PASSTHROUGH_MASK and (current["save_result"] != SAVE_TEMPORARY or
                                                  current["requested_mask"] != PASSTHROUGH_MASK):
            raise Interrupted("Diagnostic PASSTHRU requires a matching temporary selection.")
        if current["save_result"] in (0, SAVE_TEMPORARY) and current["requested_mask"] != expected_mask:
            raise Interrupted("The requested profile differs from the active profile.")
        if current["save_result"] == 0x80 and current["loaded"] == 1 and expected_mask != STOCK_MASK:
            raise Interrupted("Blank storage requires STOCK unless a profile was explicitly selected.")
        # Health reports the retained count at entry, even after the firmware
        # clears the underlying streak. Cold starts can include software resets.
        if current["reset_flags"] & 0x18:  # IWDG or WWDG
            raise Interrupted("Watchdog reset flag present at startup. Investigate before testing.")
        if not 1 <= current["starts"] < 10 or current["blocked"]:
            raise Interrupted("Filter is not ready. Check the boot count and watchdog blockers.")
        if current["can1"] != 2 or current["can2"] != 2:  # HAL_CAN_STATE_LISTENING
            raise Interrupted("Both filter CAN controllers must be listening.")
        # OK/EMPTY/RECOVERED load and OK/NONE/TEMPORARY last request.
        if current["loaded"] not in (0, 1, 11) or current["save_result"] not in (0, 0x80, SAVE_TEMPORARY):
            raise Interrupted("Check configuration storage and the last save result.")
        # A marker-only run verifies the no-controller branch of automatic selection.
        expected_selection = "DISABLED"
        if expected_mask == NORMAL_MASK:
            if (current["starts"] != 1 or not (current["reset_flags"] & 0x02)
                    or current["reset_flags"] & 0x20):
                raise Interrupted("Automatic selection requires the first boot following a cold power-on reset.")
            if previous is None and current["uptime_ms"] >= FIRST_SNAPSHOT_LIMIT_MS:
                raise Interrupted("Start bench observation within the first minute. Repeat from power-on.")
            expected_selection = "LISTENING"
        if current["startup_selection"] != expected_selection:
            raise Failure(f"Expected {expected_selection} with no ACC controller. "
                          f"Observed {current['startup_selection']} at {current['uptime_ms']} ms.")
        return current

    def verify_startup(self):
        startup = self.result["startup"]
        try:
            self.listen(0.25)
            first = previous = self.read_snapshot("Startup 0 s")
            start = self.link.now()

            def check_deadline(second):
                if self.link.now() - start >= second + 1:
                    raise Interrupted("Gap in startup monitoring. Repeat with the host awake.")

            for second in range(STARTUP_SECONDS + 1):
                # Keep receiving on both ports between samples. Never turn a
                # suspended host's missed observations into a diagnostic burst.
                self.stage = "Startup"
                self.listen(start + second - self.link.now())
                check_deadline(second)
                if second and second % 10 == 0:
                    current = self.read_snapshot(f"Startup {second} s")
                    # Both clocks can advance together during a stalled read,
                    # including the last one before the forwarding tests.
                    check_deadline(second)
                    # Allow one second for sampling and clock differences.
                    advance = current["uptime_ms"] - first["uptime_ms"]
                    if abs(advance - (self.link.now() - start) * 1000) > 1000:
                        raise Interrupted("Filter uptime did not track the startup observation.")
                    previous = current
                startup["elapsed_s"] = second
                if self.progress:
                    self.progress("Startup", second, STARTUP_SECONDS)
                self.check_stop()
            if previous["uptime_ms"] < STARTUP_SECONDS * 1000:
                raise Interrupted("Filter uptime is too short for startup verification.")
            # After 120 s of healthy operation normal mode reports RESET. The
            # legacy state service reports PASSTHRU for temporary diagnostics.
            if previous["crash_state"] != (0 if previous["mode"] == 1 else 2):
                raise Interrupted("Unexpected firmware state after the 120-second checkpoint.")
        except (Failure, Interrupted) as exc:
            startup.update(verdict="FAIL" if isinstance(exc, Failure) else "INCONCLUSIVE", detail=str(exc))
            raise
        detail = "Expected build, configuration and healthy diagnostics verified."
        if startup["expected_mask"] == NORMAL_MASK:
            detail += " FILTER remained in LISTENING throughout the no-controller check."
        startup.update(verdict="PASS", detail=detail)

    def exercise(self, name, streams, expected):
        if not self.calibration:
            self.read_snapshot(name + " before")
            self.link.verify_connected()
        self.stage = name
        sent = 0
        for number in range(max(s.stream.count for s in streams.values())):
            for source, measurement in streams.items():
                self.send(source, measurement.stream.frame(number))
                measurement.sent += 1
                sent += 1
            if self.progress:
                self.progress(name, sent, expected)
            # Never catch up a delayed tick with a burst.
            self.listen(0.100, streams)
            if any(m.sent - 1 - m.last >= 3 for m in streams.values()):
                raise Interrupted("Three consecutive frames are unconfirmed. Check wiring and ACK.")
        self.listen(1.0, streams)
        if not self.calibration:
            self.read_snapshot(name + " after", before=False)
        if any(len(m.seen) != m.sent for m in streams.values()):
            if self.result["mode"] == "simulate":
                raise Failure("A simulated frame was missing at the opposite adapter.")
            raise Interrupted("Missing reception. Independent capture is needed to locate the loss.")

    def execute(self):
        if self.calibration:
            self.listen(0.25)
        else:
            self.verify_startup()
        for name, group in (CALIBRATION if self.calibration else FORWARDING).items():
            streams = {s.source: Measurements(s) for s in group}
            expected = sum(s.count for s in group)
            case = dict(name=name, expected=expected, verdict="INCONCLUSIVE", detail="")
            self.result["cases"].append(case)
            try:
                self.exercise(name, streams, expected)
                case.update(verdict="PASS", detail="Every frame matched once in order.")
            finally:
                summaries = [m.summary() for m in streams.values()]
                case.update(streams=summaries, sent=sum(s["sent"] for s in summaries),
                            matched=sum(s["matched"] for s in summaries))
