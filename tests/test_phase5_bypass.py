"""Optional Phase 5 concept checks. Ideal switches only, no hardware or CAN I/O."""
from collections import Counter
from itertools import permutations, product
import unittest


# One changeover per conductor per port. Each tuple is (common, NC, NO).
# A/B are the external ports, X is the unpowered link and F1/F2 are internal.
POLES = (
    ('AH', 'XH', 'F1H'),
    ('AL', 'XL', 'F1L'),
    ('BH', 'XH', 'F2H'),
    ('BL', 'XL', 'F2L'),
)
STATES = ('NC', 'NO', 'open', 'both')
BYPASS = ('NC',) * 4
ACTIVE = ('NO',) * 4


# Six independent bidirectional switches. The first two conduct at zero power.
DIRECT = (('AH', 'BH'), ('AL', 'BL'))
LOCAL = (('AH', 'F1H'), ('AL', 'F1L'), ('BH', 'F2H'), ('BL', 'F2L'))


def continuity(pins, links):
    """Join conducting paths. No impedance, device physics or timing model."""
    nets = {pin: {pin} for pin in pins}

    for a, b in links:
        merged = nets[a] | nets[b]
        for pin in merged:
            nets[pin] = merged
    return nets


def connected_pins(states, extra_links=()):
    if len(states) != len(POLES) or any(s not in STATES for s in states):
        raise ValueError('one state required for each transfer pole')
    links = list(extra_links)
    for (common, nc, no), state in zip(POLES, states):
        if state in ('NC', 'both'):
            links.append((common, nc))
        if state in ('NO', 'both'):
            links.append((common, no))
    return continuity((pin for pole in POLES for pin in pole), links)


def switch_nets(closed):
    return continuity((pin for pair in DIRECT + LOCAL for pin in pair), closed)


def direct_path(nets):
    """Classify the external path. Continuity alone cannot prove isolation."""
    high = nets['AH']
    low = nets['AL']
    if high & low or nets['BH'] & nets['BL']:
        return 'short'
    wires = int('BH' in high) + int('BL' in low)
    if wires < 2:
        return 'one wire' if wires else 'neither wire'
    if (high | low) & {'F1H', 'F1L', 'F2H', 'F2L'}:
        return 'filter attached'
    return 'isolated bypass'


class BypassContacts(unittest.TestCase):
    def test_unpowered_continuity_with_fault_on_filter_side(self):
        nets = connected_pins(BYPASS, [('F1H', 'F1L'), ('F2H', 'F2L')])
        self.assertEqual(nets['AH'], {'AH', 'XH', 'BH'})
        self.assertEqual(nets['AL'], {'AL', 'XL', 'BL'})
        self.assertEqual(direct_path(nets), 'isolated bypass')

    def test_active_ports_are_separate(self):
        nets = connected_pins(ACTIVE)
        for pin, local in [('AH', 'F1H'), ('AL', 'F1L'), ('BH', 'F2H'), ('BL', 'F2L')]:
            self.assertEqual(nets[pin], {pin, local})

    def test_mismatched_relay_positions_break_both_wires(self):
        for states in (('NC', 'NC', 'NO', 'NO'), ('NO', 'NO', 'NC', 'NC')):
            self.assertEqual(direct_path(connected_pins(states)), 'neither wire')

    def test_one_abnormal_pole_prevents_clean_bypass(self):
        for i in range(4):
            for state, expected in [('NO', 'one wire'), ('open', 'one wire'),
                                    ('both', 'filter attached')]:
                with self.subTest(pole=i, state=state):
                    contacts = list(BYPASS)
                    contacts[i] = state
                    self.assertEqual(direct_path(connected_pins(contacts)), expected)

    def test_contact_combinations_are_cases_not_probabilities(self):
        results = Counter(direct_path(connected_pins(s)) for s in product(STATES, repeat=4))
        self.assertEqual(results, {'isolated bypass': 1, 'filter attached': 15,
                                   'one wire': 96, 'neither wire': 144})

    def test_unswitched_short_defeats_bypass(self):
        for short in [('AH', 'AL'), ('BH', 'BL'), ('XH', 'XL')]:
            self.assertEqual(direct_path(connected_pins(BYPASS, [short])), 'short')


class IndependentSwitches(unittest.TestCase):
    def test_six_path_matrix(self):
        paths = DIRECT + LOCAL
        results = Counter()
        for bits in product((False, True), repeat=len(paths)):
            closed = [path for path, on in zip(paths, bits) if on]
            results[direct_path(switch_nets(closed))] += 1
        self.assertEqual(results, {'isolated bypass': 1, 'filter attached': 15,
                                   'one wire': 32, 'neither wire': 16})

    def test_all_single_faults_in_bypass(self):
        self.assertEqual(direct_path(switch_nets(DIRECT)), 'isolated bypass')
        for stuck in DIRECT + LOCAL:
            with self.subTest(stuck=stuck):
                nets = switch_nets(set(DIRECT) ^ {stuck})
                expected = 'one wire' if stuck in DIRECT else 'filter attached'
                self.assertEqual(direct_path(nets), expected)

    def test_all_single_faults_in_active(self):
        def separated(nets):
            return all(nets[external] == {external, local} for external, local in LOCAL)

        self.assertTrue(separated(switch_nets(LOCAL)))
        for stuck in DIRECT + LOCAL:
            with self.subTest(stuck=stuck):
                self.assertFalse(separated(switch_nets(set(LOCAL) ^ {stuck})))

    def test_strict_break_before_make_in_both_directions(self):
        # Conservative rule: every old path must open before ANY new one closes.
        # Each path changes exactly once. Orders are not equally likely outcomes.
        for old, new in ((DIRECT, LOCAL), (LOCAL, DIRECT)):
            clean = 0
            for order in permutations(old + new):
                closed = set(old)
                for path in order:
                    closed ^= {path}
                    if closed.intersection(old) and closed.intersection(new):
                        break
                else:
                    self.assertEqual(closed, set(new))
                    clean += 1
            self.assertEqual(clean, 48)  # 2! * 4! out of 6! possible orders


if __name__ == '__main__':
    unittest.main()
