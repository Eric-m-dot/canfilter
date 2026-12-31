"""Phase 5 bench expectations only. No timing, GPIO, firmware or CAN access."""
from dataclasses import dataclass, replace
from enum import Enum, auto
import unittest


class Route(Enum):
    UNKNOWN = auto()
    DIRECT = auto()  # Both wires restored AND both local branches isolated.
    MOVING = auto()
    FILTER = auto()  # Both local paths correct AND both direct links open.


class Stage(Enum):
    DISARMED = auto()
    TRANSFER = auto()
    PROVING = auto()
    ACTIVE = auto()
    TRIPPED = auto()


@dataclass(frozen=True)
class Sample:
    """Synthetic observations. The fixture must establish each one independently."""
    route: Route = Route.UNKNOWN
    rails_ok: bool = False
    reset_clear: bool = False
    watchdog_ok: bool = False
    application_ready: bool = False
    service: bool = False
    arm: bool = False
    acknowledge_fault: bool = False
    expired: bool = False  # Independent deadline for transfer, proof or liveness.
    stale_tx_cleared: bool = False
    delivery_ok: bool = False
    proof_sequence: int = 0  # Observer increments after a new bidirectional check.


class PermitModel:
    """External observer of the proposed policy. Commands never prove routing."""

    def __init__(self):
        self.stage = Stage.DISARMED
        self.arm_ready = False
        self.ack_ready = False
        self.last_proof = 0

    def observe(self, s):
        valid = (s.rails_ok and s.reset_clear and s.watchdog_ok and
                 s.application_ready and not s.service and not s.expired)
        direct = valid and s.route == Route.DIRECT
        fresh = s.proof_sequence > self.last_proof
        self.last_proof = max(self.last_proof, s.proof_sequence)
        if self.stage == Stage.TRIPPED:
            if direct and self.ack_ready and s.acknowledge_fault and not s.arm:
                self.stage = Stage.DISARMED
        elif self.stage == Stage.DISARMED:
            if direct and self.arm_ready and s.arm and not s.acknowledge_fault:
                self.stage = Stage.TRANSFER
        elif not valid or s.route == Route.UNKNOWN:
            self.stage = Stage.TRIPPED
        elif self.stage == Stage.TRANSFER:
            if s.route == Route.FILTER and s.stale_tx_cleared:
                self.stage = Stage.PROVING
        elif s.route != Route.FILTER or not s.stale_tx_cleared:
            self.stage = Stage.TRIPPED
        elif self.stage == Stage.PROVING and fresh:
            self.stage = Stage.ACTIVE if s.delivery_ok else Stage.TRIPPED
        elif self.stage == Stage.ACTIVE and (not s.delivery_ok or s.proof_sequence < self.last_proof):
            self.stage = Stage.TRIPPED

        self.ack_ready = (self.stage == Stage.TRIPPED and direct and
                          not s.acknowledge_fault and not s.arm)
        self.arm_ready = self.stage == Stage.DISARMED and direct and not s.arm
        # Expected (filter path requested, external transmit permitted).
        return (self.stage in (Stage.TRANSFER, Stage.PROVING, Stage.ACTIVE),
                self.stage in (Stage.PROVING, Stage.ACTIVE))


READY = Sample(route=Route.DIRECT, rails_ok=True, reset_clear=True,
               watchdog_ok=True, application_ready=True)
SETTLED = replace(READY, route=Route.FILTER, stale_tx_cleared=True)
PROVEN = replace(SETTLED, delivery_ok=True, proof_sequence=1)
OFF = (False, False)


class SupervisionTests(unittest.TestCase):
    def transferring(self):
        m = PermitModel()
        self.assertEqual(m.observe(READY), OFF)
        self.assertEqual(m.observe(replace(READY, arm=True)), (True, False))
        return m

    def test_held_arm_cannot_start_on_power_or_service_recovery(self):
        m = PermitModel()
        for s in (Sample(), READY, replace(READY, service=True), READY):
            self.assertEqual(m.observe(replace(s, arm=True)), OFF)
        self.assertEqual(m.stage, Stage.DISARMED)

    def test_mute_until_settled_and_prove_with_new_traffic(self):
        m = self.transferring()
        for route in Route.MOVING, Route.FILTER:
            self.assertEqual(m.observe(replace(READY, route=route)), (True, False))
        # A stale proof from before the first permitted TX cannot enter ACTIVE.
        self.assertEqual(m.observe(PROVEN), (True, True))
        self.assertEqual(m.stage, Stage.PROVING)
        for seq in (1, 0, 1):
            self.assertEqual(m.observe(replace(PROVEN, proof_sequence=seq)), (True, True))
            self.assertEqual(m.stage, Stage.PROVING)
        self.assertEqual(m.observe(replace(PROVEN, proof_sequence=2)), (True, True))
        self.assertEqual(m.stage, Stage.ACTIVE)

    def test_proof_failure_or_deadline_trips(self):
        for bad in (replace(PROVEN, expired=True),
                    replace(PROVEN, proof_sequence=2, delivery_ok=False)):
            m = self.transferring()
            m.observe(PROVEN)
            self.assertEqual(m.observe(bad), OFF)
            self.assertEqual(m.stage, Stage.TRIPPED)

    def test_supervision_failure_dominates_at_every_stage(self):
        faults = [dict(rails_ok=False), dict(reset_clear=False), dict(watchdog_ok=False),
                  dict(application_ready=False), dict(service=True), dict(expired=True),
                  dict(route=Route.UNKNOWN)]
        for count in range(3):
            for fault in faults:
                with self.subTest(steps=count, fault=fault):
                    m = self.transferring()
                    for s in (SETTLED, PROVEN)[:count]:
                        m.observe(s)
                    self.assertEqual(m.observe(replace(PROVEN, **fault)), OFF)
                    self.assertEqual(m.stage, Stage.TRIPPED)
                    self.assertEqual(m.observe(READY), OFF)
                    self.assertEqual(m.observe(replace(READY, arm=True)), OFF)

    def test_delivery_or_feedback_loss_with_valid_heartbeat(self):
        for bad in (SETTLED, replace(PROVEN, proof_sequence=0), replace(PROVEN, route=Route.MOVING),
                    replace(PROVEN, stale_tx_cleared=False), READY):
            m = self.transferring()
            m.observe(SETTLED)
            m.observe(PROVEN)
            self.assertEqual(m.observe(bad), OFF)
            self.assertEqual(m.stage, Stage.TRIPPED)

    def test_trip_requires_confirmed_bypass_review_then_new_arm(self):
        m = self.transferring()
        self.assertEqual(m.observe(replace(READY, reset_clear=False)), OFF)
        for s in (PROVEN, replace(READY, route=Route.UNKNOWN), replace(READY, arm=True), READY):
            self.assertEqual(m.observe(replace(s, acknowledge_fault=True)), OFF)
            self.assertEqual(m.stage, Stage.TRIPPED)
        self.assertEqual(m.observe(READY), OFF)
        self.assertEqual(m.observe(replace(READY, acknowledge_fault=True)), OFF)
        self.assertEqual(m.stage, Stage.DISARMED)
        self.assertEqual(m.observe(replace(READY, arm=True)), (True, False))
        m.observe(SETTLED)
        m.observe(PROVEN)
        self.assertEqual(m.stage, Stage.PROVING)
        m.observe(replace(PROVEN, proof_sequence=2))
        self.assertEqual(m.stage, Stage.ACTIVE)


if __name__ == '__main__':
    unittest.main()
