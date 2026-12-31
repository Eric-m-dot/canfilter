# Phase 5 | Bypass tests and release criteria

**Planning only.** No physical switch, PCB or vehicle validation has been performed. The [13 reliability requirements](phase5.md#reliability-requirements) identify the acceptance checks for both candidates. Follow the [Phase 5 concept](phase5.md) and the [Phase 4 equipment and power checks](bench.md). Work only on an isolated, current-limited fixture with synthetic traffic and no vehicle, radar, driver assistance hardware or actuators connected. Do not induce electrical faults by shorting live buses. Represent contact and wiring defects with a controlled test fixture or the offline model.

## First experiment without a donor

These steps describe the mechanical reference. For the [semiconductor fixture](phase5-switching.md#six-independent-paths), substitute bias and control measurements for coil observations and monitor all six switching paths. Confirm the actual conductive state with the filter unpowered. Use independent instruments on the fixture.

1. **Define the baseline.** Label the gateway simulator A and radar simulator B. Connect them through a known direct cable with the correct endpoint termination. Configure active classic CAN at 500 kbit/s. Run the numbered S1, S2 and S3 sequences from [Phase 4](bench.md#5-prove-forwarding-at-low-load). Save actual transmissions, opposite-end receipts, retries, errors and capture losses. This is one physical network. Use a common timebase and identify TX echoes. Do not have the host bridge the channels.
2. **Inspect the passive test board.** Disconnect every source of power, including probes that can supply current. Verify zero voltage. Check coil polarity, contact identity, connector orientation and each conductor against an independent drawing review. Measure H-to-H and L-to-L continuity, unintended cross-connections, and isolation from each local branch. Account for intentional paths through termination when measuring. Check bare contacts first, then the assembled network.
3. **Prove the unpowered state.** Replace the direct cable with the unpowered test board. Leave the local transceiver branches disconnected initially, then fit the representative local loads. Repeat S1–S3 and compare against the direct cable. Confirm traffic flows without a bootstub, watchdog, processor or coil supply.
4. **Prove the active state.** Start with the two local branches as test loads and transmitters inhibited. Verify correct pairing and separation. For traffic tests provide one active, acknowledging peer on each local branch or connect the known-good filter on the fixture. Each isolated network must have its own ACK source and correct termination. Never count a frame observed only on its source bus as a forwarded frame.
5. **Measure transitions.** Record both directions of transfer, initially idle, then with benign numbered traffic. Test the actual driver and clamp. Observe both coils and all four contacts with independent instrumentation. Record any opening, overlap, bounce, skew and later retries. Emulate mixed contact states with power off before energizing the controlled fault fixture. Stop on an unexpected conductive path, rail disturbance or oscillation.
6. **Decide before layout.** Review the matrix below. A single non-returning pole can defeat the proposed bypass. If continued communication through that failure is required, the simple design fails the requirement. Revise the topology or stop. Detecting a failure does not restore a broken circuit.

## Offline checks

Run from the repository root with Python 3. All 16 checks use only the standard library, open no device and remain separate from `tests/run.py`.

```sh
python -B -m unittest discover -s tests -p "test_phase5*.py" -v
```

### Mechanical changeovers

The first six [switch tests](../tests/test_phase5_bypass.py) cover passive continuity with isolated internal shorts, active separation, one relay in each position, one abnormal pole, exhaustive contact states and an unswitched short. Each of four changeovers may select NC, select NO, open both or bridge both. The enumeration covers faults and hypothetical intermediate states. It does not predict their probability, duration or mechanical feasibility.

| Conductive paths in the ideal model | Combinations out of 256 |
| --- | ---: |
| Both direct wires with both filter branches isolated | 1 |
| Both direct wires with at least one filter conductor attached | 15 |
| Only one direct wire | 96 |
| Neither direct wire, including the intended active state | 144 |

In the commanded unpowered position, forcing any one pole to NO or open leaves only one direct wire. Bridging either throw to the other can preserve continuity while defeating isolation. A complete relay stuck active opposite a released relay can interrupt both wires. A linked four-pole actuator can change which intermediate positions occur, but the model cannot establish mechanical coupling, fault independence or protection against welding. It omits resistance, termination, PCB leakage, timing and CAN signaling.

### Independent semiconductor paths

Four more switch tests evaluate the [six-path proposal](phase5-switching.md#six-independent-paths). Across 64 ideal combinations, one gives isolated bypass, 15 leave a local branch connected to the direct pair, 32 give one direct wire and 16 give neither. With each of the six paths individually stuck in the opposite state, both the active and bypass requests can fail. In particular, one local path stuck on can leave the direct pair intact while exposing it to a failed filter.

The ordering test enumerates 720 sequences **per direction**, assuming each path changes once with no simultaneous edges. Only 48 orders per direction satisfy the conservative rule that all old paths open before any new path closes. These counts describe combinations, not probabilities. They cannot rank reliability across topologies. The all-open interval interrupts communication. Measure its duration under loss of power, including the effects of gate charge, changing bias and incomplete switching.

### Supervision

Six [policy tests](../tests/test_phase5_supervision.py) exercise R01–R05 with synthetic samples. The observer checks power and reset, a separately assessed watchdog window, service state, independent route confirmation and a deadline. Missing evidence during startup keeps the prototype disarmed. Evidence loss during active use trips it. TX remains inhibited through switching and until stale traffic is cleared. A bounded proving interval then permits new traffic. Require a new bidirectional proof sequence after that interval begins. A new failed proof trips immediately in the model. A stale success cannot authorize sustained filtering. A held acknowledgement cannot clear a trip. Require verified direct routing, a fresh acknowledgement and a separate arm action.

This model accepts externally supplied observations and deadlines. It cannot measure elapsed time, detect a lying sensor, persist across actual loss of power, drive switches or implement an independent safety circuit. A supervisor with no power cannot confirm bypass. Record routing externally and review every cold start before arming.

## Physical test matrix

All rows are **NOT RUN**. Specify acceptance limits and evidence sources before testing. Use PASS, FAIL, BLOCKED or INCONCLUSIVE separately for each row and each fault. A confirmed unsafe state is a finding even when the test method works perfectly.

| ID | Conditions to exercise | Required evidence or reason to stop |
| --- | --- | --- |
| B0 | Direct cable, service plug with PCB absent, unpowered board, isolated local branch loads and wrong orientation checks | Verified topology and correct termination. No external supply dependency, extra loading, polarity swap or backfeed. |
| B1 | Powered, disarmed, arming and steady active states | Measure actual routing, low-level resistance in each direction, differential waveforms and coupling into the other network. Verify both networks in active mode and direct continuity in bypass. No added losses in steady state. |
| B2 | Each direction of transfer, asynchronous start, busy traffic, repeated loss and restoration of power | Measure timing below. Verify no overlap of direct and local paths. Require bounded interruption, no persistent bus-off or stale replay, no filter transmission in bypass and no repeated switching. |
| B3 | One relay late, stuck, welded, open or bridged pole, loss of one coil, failed common cutoff, shorted driver, shorted local or unswitched protection | Distinguish successful isolation from detected failure. Inject missing, frozen and contradictory feedback and a stuck semiconductor path. Verify unknown routing prevents rearm. Document each uncovered fault. Block progression if a required path or isolation guarantee fails. |
| B4 | Held reset, short reset pulse, internal watchdog reset, lost clock, stalled boot, missing application, loader, debug, early/late/frozen heartbeat | Check default-off from the start, actual loss of coil or bias drive and latched disarm through recovery. Run with the MCU absent. Verify a hung program or static output cannot hold the filter active. |
| B5 | Loss of input, coil rail, MCU rail or supervisor supply separately. Slow ramps, brownouts, short interruptions, partial power via service ports and independent loss of switch bias | Record supply, reset, TX enable and contact states on a shared clock. No chatter, phantom power, automatic rearming or endpoint supply collapse caused by the board. |
| B6 | One silent port, no ACK, bus-off, dominant TXD, frozen RX, TX stall, queue loss, valid heartbeat with deliberately wrong or missing output | Differentiate a quiet but healthy bus from missing required traffic. Verify independent detection and transfer within budget for covered faults. Keep undetectable or semantically incorrect output as an open hazard. |
| B7 | Paused and pending TX, active controller simulator, startup, pre-collision traffic, reset mid-frame, return to direct path | Compare with the independent reference. Check for competing senders, obsolete requests, duplicates, unintended filter messages and changed ordering. Block any controller combination that depends on the failed filter to silence another transmitter. |
| B8 | Settings migration, interrupted write, incompatible update, software passthrough, service session and retained reset streak | Verify bypass during reset and local service without external management traffic or backfeed. Test a full, corrupt or interrupted history log. Verify prior records, unchanged settings journals during logging and unchanged dropout timing. Rerun [Phase 4](phase4.md) using isolated local access for service tests. |
| B9 | Component and lot variation, repeated transfers, long energized soak, cold pickup, hot release, vibration, mechanical shock, moisture, reverse polarity, load dump, other supply transients, ESD and EMC | Use qualified lab equipment and mounting-specific limits. Monitor continuity during exposure and repeat B0–B8 afterward. Compare resistance, temperature, interruption and release drift against predeclared limits. |
| B10 | Repeatable assembly and end-of-line test, including negative fixture and service plug checks | Verify board identity, traceability, workmanship, image identity, rails, isolation, both port directions, independent dropout and restoration on each assembly. Record rejected units and failure analysis. |

## Timing and evidence

Capture the first physical fault, first detection, TX inhibited, coil or bias power removed, **last** path stable after switching, first valid post-transfer ingress and first correct corresponding receipt. Use independent probes, a shared timebase and sequenced fresh traffic. In direct mode the two endpoints observe the same physical frame. In active mode the gateway sends a new frame. Do not apply the active forwarding latency formula to the direct cable.

- **Detection delay** runs from fault onset to detection. Check the earliest and latest valid heartbeat intervals under Phase 4 peak load, real oscillator tolerances and power transitions.
- **Transfer time** runs from the dropout command to stable direct continuity and isolation on every pole. Capture command-to-TX-inhibit separately. Repeat across driver, suppression, voltage and temperature extremes.
- **System recovery** runs from fault onset to the first correct fresh receipt in each direction. Include detection, transfer, resynchronization, arbitration, retries and next-input wait. Record the last-good to first-good gap and lost sequence numbers separately.
- **Acceptance** requires measured worst cases plus uncertainty within the approved per-message limits. No fixed outage budget has been established. The nominal 100 ms internal watchdog and relay catalog times cannot set that budget. If there is no feasible window between normal operation and the required reaction time, revise the design.

For each trial extend the [private run sheet](bench-run-template.md) with the PCB and fixture revisions, switch lots, drive, bias and clamp details, fault type and injection time, requested versus measured routing, all timing markers, per-direction losses, trace locations, limits, reviewer and disposition. Keep completed records and real-world data outside Git. Firmware logs alone cannot prove recovery with the board unpowered.

## Qualification planning

Have an independent reviewer define the system boundary, hazards and acceptable fault response using the [ISO 26262 concept phase](https://www.iso.org/standard/68385.html) as a reference. Record failure modes, effects, detection coverage, common causes and residual risk. No safety integrity level or automotive qualification is claimed.

Agree with the test lab on applicable editions, mounting class, severities and acceptance limits before exposure. Review [electrical loads](https://www.iso.org/standard/76119.html), [supply transients](https://www.iso.org/standard/50925.html), [mechanical loads](https://www.iso.org/standard/77579.html), [climatic loads](https://www.iso.org/standard/77580.html), [ESD](https://www.iso.org/standard/79094.html), [radiated immunity](https://www.iso.org/standard/68557.html) and [emissions](https://webstore.iec.ch/en/publication/64645). Component data cannot establish conformity of an assembled module, harness or vehicle.
