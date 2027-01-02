"""V1e file-only review of synchronized, low-load factory forwarding traces."""
from collections import Counter, deque
from heapq import merge
from itertools import product

from .capture import read_capture
from .engine import Failure
from .protocol import Interrupted, MASK_MODES, NORMAL_MASK, STATUS

PCM, ACC, MIRROR = 0x1D3, 0x343, 0x2AA
MATRIX = tuple(product((1, 2), range(4), (1, 2)))
# Recorded sunnypilot d2e21adc Toyota SMART_DSU path only. Never a rewrite rule.
REFERENCE = dict(revision="d2e21adc", path="Toyota SMART_DSU", acc_type=1, allow_long_press=1)


def _valid(frame):
    checksum = frame.dlc + (frame.can_id >> 8) + (frame.can_id & 255) + sum(frame.data[:7])
    return frame.data[7] == (checksum & 255)


def _fields(frame):
    if frame.can_id == PCM:
        return {"LOW_SPEED_LOCKOUT": (frame.data[1] >> 5) & 3}
    return {"ACC_TYPE": frame.data[2] >> 6, "ALLOW_LONG_PRESS": frame.data[2] & 3}


def _records(path, incoming):
    try:
        for frame in read_capture(path):
            yield frame.timestamp_us, incoming, frame
    except (OSError, ValueError) as exc:
        # Parser exceptions can contain paths and untrusted trace text.
        side = "ingress" if incoming else "egress"
        raise Interrupted(f"Unreadable or malformed {side} capture. Check format and time order.") from exc


def _case(key, seen, matched):
    acc_type, press, lockout = key
    differences = []
    if acc_type != REFERENCE["acc_type"]:
        differences.append("ACC_TYPE")
    if press != REFERENCE["allow_long_press"]:
        differences.append("ALLOW_LONG_PRESS")
    detail = ("Different from the reference command in " + " and ".join(differences) + "."
              if differences else "Both fields match the reference command.")
    if lockout == 2:
        detail += " Low-speed lockout is asserted. Keep the restriction intact."
    return dict(name=f"Type {acc_type} / LP {press} / L {lockout}", acc_type=acc_type,
                allow_long_press=press, lockout=lockout, reference_differences=differences,
                expected=max(1, seen), seen=seen, matched=matched, detail=detail,
                verdict="PASS" if seen and matched == seen else "INCONCLUSIVE")


def analyze_acc(ingress, egress, expected_mask, stop=None):
    """Compare each output stream in order. Different IDs can win arbitration in either order."""
    if type(expected_mask) is not int or expected_mask not in MASK_MODES:
        raise ValueError("Unsupported V1e profile.")
    mirror = expected_mask == NORMAL_MASK
    pending = {PCM: deque(), ACC: deque(), MIRROR: deque()}
    seen, forwarded, copied = Counter(), Counter(), Counter()
    latest_pcm = None
    pcm_count = status_count = 0
    verdict = "INCONCLUSIVE"
    problem = None
    try:
        # Stable merge gives ingress precedence on ties, including host replay submissions.
        records = merge(_records(ingress, True), _records(egress, False), key=lambda r: r[0])
        for timestamp, incoming, frame in records:
            if stop is not None and stop.is_set():
                raise Interrupted("Stopped before the comparison finished.")
            identifier = frame.can_id
            classic = not frame.extended and not frame.remote and frame.dlc == 8
            if incoming:
                if not classic or (frame.bus, identifier) not in ((0, PCM), (1, ACC)):
                    raise Interrupted("Use only vehicle A 0x1D3 and radar B 0x343 standard DLC 8 inputs.")
                if not _valid(frame):
                    raise Interrupted(f"Invalid ingress checksum on 0x{identifier:03X}.")
                if identifier == PCM:
                    latest_pcm = frame
                    pending[PCM].append((frame, None))
                    continue
                if latest_pcm is None or timestamp - latest_pcm.timestamp_us >= 500_000:
                    raise Interrupted("Missing or stale vehicle 0x1D3 before radar 0x343.")
                fields = _fields(frame)
                key = (fields["ACC_TYPE"], fields["ALLOW_LONG_PRESS"], _fields(latest_pcm)["LOW_SPEED_LOCKOUT"])
                if key not in MATRIX:
                    raise Interrupted("Input ACC_TYPE or LOW_SPEED_LOCKOUT is outside the V1e matrix.")
                seen[key] += 1
                pending[ACC].append((frame, key))
                if mirror:
                    pending[MIRROR].append((frame, key))
                continue

            output_bus = 1 if identifier == PCM else 0
            if not classic or frame.bus != output_bus:
                raise Failure(f"Wrong output bus, flags or length on 0x{identifier:03X}.")
            if identifier == STATUS and MASK_MODES[expected_mask] == 1:
                if any(frame.data[1:5]):
                    raise Failure("Filter status reports an error or overflow.")
                status_count += 1
                continue
            if not pending.get(identifier):
                raise Failure(f"Unexpected, duplicate or premature output 0x{identifier:03X}.")
            original, problem = pending[identifier][0]
            if not _valid(frame):
                raise Failure(f"Invalid egress checksum on 0x{identifier:03X}.")
            # Bytes 0..6 and the ID-specific checksum also cover neighboring flags.
            if frame.data[:7] != original.data[:7]:
                actual = _fields(frame)
                changes = [f"{field} {value} to {actual[field]}" for field, value in _fields(original).items()
                           if value != actual[field]]
                detail = ", ".join(changes) or "Other payload bits differ"
                raise Failure(f"Changed or reordered 0x{identifier:03X} payload. {detail}.")
            pending[identifier].popleft()
            if identifier == PCM:
                pcm_count += 1
            elif identifier == ACC:
                forwarded[problem] += 1
            else:
                copied[problem] += 1
            problem = None
        if stop is not None and stop.is_set():
            raise Interrupted("Stopped before the comparison finished.")
        for identifier, queue in pending.items():
            if queue:
                problem = queue[0][1]
                raise Failure(f"Missing {len(queue)} expected 0x{identifier:03X} outputs in the low-load trace.")
        if len(seen) < len(MATRIX):
            raise Interrupted(f"Only {len(seen)}/{len(MATRIX)} combinations observed. Complete V1e coverage required.")
        verdict = "PASS"
        reason = "All 16 combinations preserved. Vehicle and Alpha compatibility remain unverified."
    except Failure as exc:
        verdict, reason = "FAIL", str(exc)
    except Interrupted as exc:
        reason = str(exc)

    cases = []
    for key in MATRIX:
        matched = min(forwarded[key], copied[key]) if mirror else forwarded[key]
        case = _case(key, seen[key], matched)
        if problem == key:
            case.update(verdict=verdict, detail=reason)
        elif pending[PCM]:
            case.update(verdict="INCONCLUSIVE", detail="Incomplete lockout evidence.")
        cases.append(case)
    return dict(mode="check-acc", expected_mask=expected_mask, mirror_required=mirror,
                verdict=verdict, reason=reason, cases=cases, pcm_matched=pcm_count,
                status_count=status_count, reference=REFERENCE.copy(), compatibility="UNVERIFIED")
