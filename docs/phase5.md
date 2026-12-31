# Optional Phase 5 | Custom STM32F105 board with passive CAN bypass

**Status — feasibility study on development.** The design goal is to reconnect the two external CAN wires, conductor for conductor, and isolate **both** filter ports when power or permission to filter is lost. The existing board, bootstub and firmware are unchanged. Phase 4 remains independent. The scope is an isolated bench prototype.

**First prototype recommendation.** Build a separate relay and supervisor test board before removing a single donor part. Use two TE IM03GR relays as the first bench candidate, one per port. Compare a single four-pole changeover. Both concepts can interrupt traffic, and neither guarantees recovery from every fault. Do not proceed to an integrated PCB if the allowed interruption or single-fault requirements cannot be met.

## Work breakdown and exit criteria

| Phase | Work and deliverables | Evidence needed to proceed |
| --- | --- | --- |
| 5.0 — Requirements | Define the installation environment, supply, harness, termination, controller combinations and acceptable interruption for each critical message. Record a direct-cable reference and [Phase 4](phase4.md) measurements. | Independent electrical and vehicle-safety review of the fault list, operating limits, allowed traffic and fallback behavior. Unknown deadlines stay open. |
| 5.1 — Donor evaluation | Keep one known-good filter intact. Inventory a separate donor, document component markings, schematic assumptions, connector orientation and rework history. Inventory new parts and the test equipment below. | Verify the exact STM32F105RCT6, clock, flash layout, programming access and recoverable backups. Resolve the [legacy power diagram warning](../README.md#wiring) independently. |
| 5.2 — Switching experiment | Review contact maps and failure modes. Build a standalone test board with simulated endpoints and replaceable filter-side loads. Characterize both relays, driver, suppression and termination with no MCU dependency. | [Tests B0–B3](phase5-validation.md) establish unpowered continuity, isolation, transfer behavior and failure limits. Resolve split-state risks before committing the layout. |
| 5.3 — Independent supervision | Prototype the voltage monitors, external watchdog, reset capture, fault latch, shared coil cutoff, transmitter inhibit and service interlock. Develop the optional firmware interface on a bench fixture. | B4–B6 demonstrate release without running application code, no unintended reinsertion and detection of the specified data-path faults. |
| 5.4 — Custom PCB revision A | Capture schematic and PCB, interface drawing, power and thermal budgets, design review, bill of materials with exact order codes, assembly and inspection plan. | Electrical and layout checks pass. Independent review signs off each relay orientation, harness pin, protection path, reset default, test point and open risk before fabrication. |
| 5.5 — Bring-up and integration | Build a small prototype lot. First prove passive continuity on each unpowered assembly. Then bring up rails, logic and SWD, test both CAN ports, enable the interlock and integrate the optional firmware. | Compare donor and fresh same-part builds. Repeat Phase 4 and B0–B8 with the final hardware and firmware. Investigate every unexpected transmission or loss. |
| 5.6 — Reliability and disposition | Run environmental, electrical, EMC and life tests against agreed limits. Update the failure analysis and manufacturing inspection fixture. | B9–B10 and a reviewed evidence package support a decision to revise, stop or seek separate system qualification. No automatic approval for vehicle use. |

5.0–5.2 can begin alongside Phase 4. The first design review can use schematic concepts and offline tests. Hardware acceptance requires actual measurements. Keep all captures, photos, completed test sheets, programming backups and manufacturing identifiers outside Git.

## How the contact paths work

A represents the simulated vehicle gateway. B represents the simulated radar. F1 and F2 are the two local CAN transceiver branches, including their local termination. The existing radar-to-camera link is out of scope.

```text
Coils OFF   A CANH ---- K1 NC ---- XH ---- K2 NC ---- B CANH
            A CANL ---- K1 NC ---- XL ---- K2 NC ---- B CANL
            F1 and F2 disconnected from the external pair

Coils ON    A pair ---- K1 NO ---- F1   STM32F105   F2 ---- K2 NO ---- B pair
            Two independent CAN segments. The MCU forwards eligible frames.
```

NC means normally closed with coil power absent. NO means normally open. This is a concept map, with no footprint or connector pin assignments. Each external wire is the common terminal of one transfer pole. Link the two NC sides by matching conductor only. Route the NO sides to their local CAN branches. Confirm break-before-make behavior with the supplier and on the bench. Never infer that four poles change position at the same instant.

| Approach | Assessment |
| --- | --- |
| One DPDT | Can switch both wires of one port or bridge two conductors. A filter port or load can remain on the restored network. Reject for complete two-port isolation. |
| Two monostable DPDTs | First test candidate. Four transfer poles fit the objective. Both NC contacts per conductor must close. A split state can break the direct path completely. |
| One monostable 4PDT | Compare one common actuator to reduce independent coil mismatch. Still test individual pole skew, sticking, contact overlap and the shared actuator failing. Require evidence of suitable low-level contacts, environment and availability. |
| Existing software passthrough | Useful Phase 4 reference. Depends on functioning MCU, power, transceivers and forwarding code. It cannot provide passive continuity. |

**Termination changes with the topology.** First map the actual endpoints with power removed. In a conventional two-end fixture, each active segment has one external 120 Ω end plus its local 120 Ω end. Bypass joins the two external ends, with both local ends disconnected. The expected total is approximately 60 Ω per complete bus. Leaving four such ends connected gives 30 Ω. Check waveforms and error counts in both modes. Confirm the actual harness before populating resistors. [TI physical-layer guidance](https://www.ti.com/lit/an/slla270/slla270.pdf#page=7)

Keep the direct path short and symmetric, away from converters and coil current loops. Minimize vias, stubs and shared failure points. Inventory every protection device, sense tap, choke, ground and supply path that remains connected in bypass. A shorted unswitched clamp, damaged connector or common PCB trace can still take down the direct path. Isolation here means separation of the local CAN branches. It does not imply galvanic isolation of power and ground.

## Candidate components and donor policy

| Item | Starting point | Decision before design freeze |
| --- | --- | --- |
| K1 and K2 | [TE Connectivity Axicom IM03GR, 1-1462037-4](https://www.te.com/en/product-1-1462037-4.html). Polarized monostable DPDT, gull-wing SMT, bifurcated gold-plated PdRu contacts. 5 V, 178 Ω, 140 mW nominal per coil. | Approximately 28 mA per coil, 56 mA and 280 mW for two at nominal voltage. Budget worst-case pickup, hold, release, thermal rise and supply tolerance separately. TE lists a general-purpose signal relay rated −40 to +85 °C. Automotive qualification for this order code remains unverified. |
| Four-pole comparison | [Panasonic NC4D-JP-DC5V](https://na.industrial.panasonic.com/products/relays-contactors/mechanical-power-relays/lineup/general/series/2102/model/2534) illustrates a single 4 Form C actuator with twin gold-clad contacts. | Bench comparison only. Its listed dust cover, +55 °C upper ambient limit and 720 mW coil make it a poor environmental fit. Keep the search for a qualified four-pole option open. |
| MCU | Reuse a verified **STM32F105RCT6** for a prototype. Compare a new, traceable part of the **same order code**. | ST lists an [industrial −40 to +85 °C part](https://estore.st.com/en/stm32f105rct6-cpn.html). Include self-heating and mounting location. Document any environment or qualification gap and stop if the retained part cannot meet the requirement. |
| CAN interfaces | Evaluate two new [TI TCAN1042V-Q1](https://www.ti.com/lit/ds/symlink/tcan1042v-q1.pdf) devices for 3.3 V logic interfacing, transmit inhibition, dominant timeout and low unpowered loading. Keep classic CAN at 500 kbit/s. | Check exact suffix, logic defaults, standby transitions, loss of each rail, EMC and CAN fault loading. A TXD timeout cannot isolate a shorted bus pin. |
| Supervision | Evaluate [TI TPS3850-Q1](https://www.ti.com/lit/ds/symlink/tps3850-q1.pdf#page=20) as one window watchdog and voltage monitor. Add independent coverage for the remaining rails, valid reset path and dropout latch. | Watchdog output is time-limited and goes high impedance during reset. A pull-up on WDO alone cannot grant permission to energize. Check behavior below valid supply and with supervisor power missing. |
| Power and enclosure | New protected input stage, regulators, coil drivers, suppression, rated passives, CAN protection, keyed sealed connectors, strain relief, enclosure and thermal management. | Derate against the measured installation profile. Include reverse polarity, cranking, overvoltage, load dump, overcurrent, ESD, ground offsets, backfeed, sleep current, condensation and vibration. Confirm a local power fault cannot remove the endpoints' supply. |

**Relay purchasing questions.** Request current drawing and datasheet revisions, contact sequence, maximum transfer and bounce over temperature and life, low-level contact resistance after aging, humidity, vibration and shock discontinuity data, and automotive customer qualification evidence for the exact part. Verify the bottom-view orientation against the [TE drawing](https://www.te.com/commerce/DocumentDelivery/DDEController?Action=srchrtrv&DocFormat=pdf&DocLang=English&DocNm=1462037-2&DocType=Customer+Drawing&PartCntxt=1-1462037-4). The [coil suppression method changes release dynamics](https://www.te.com/en/products/relays-and-contactors/electromechanical-relays/intersection/relay-coil-suppression-dc-relays.html?tab=pgp-product). Measure the complete driver and clamp. Neither a 2 A rating nor a sealed relay establishes CAN suitability or module ingress protection.

**Donor workflow.** Document pre-removal operation and flash condition. Verify read access and backups without changing protection or erasing the only working unit. Use controlled ESD-safe rework and inspect leads, package and solder joints under magnification. Reject damaged or uncertain parts. Test clock startup, SWD identity, reset, memory, flash journals and both CAN peripherals after assembly. Use new clock components, connectors and protective parts unless their history and specifications are defensible. Keep donor units identifiable as engineering samples. A recovered chip has unknown prior thermal stress and flash wear.

## What should control the bypass

**Filtering requires power.** A hardware path independent of the application removes coil drive on reset, undervoltage or watchdog failure. No GPIO level, boot delay, valid checksum or absence of traffic alone may grant active mode.

| State | Physical behavior and criteria |
| --- | --- |
| Unpowered, starting, bootloader, debug or service | Default both coils off. Inhibit both transmitters in hardware. No dependence on initialized GPIO. Keep local service access separate from the external harness. |
| Ready in bypass | Verify rails, reset release, board identity, clocks, valid configuration, watchdog timing and local self-tests. Isolated ports cannot prove external delivery yet. Require a deliberate bench arm action. |
| Transferring to active | Keep TX inhibited while contacts move. Confirm both active paths have settled independently of the coil command. Clear stale traffic. Capture any no-ACK retries. A transceiver in standby cannot provide a normal forwarding test. |
| Proving active paths | After settlement, permit TX provisionally under supervision for a bounded interval. Use fresh, expected traffic to verify both directions with active peers. On timeout, disagreement or a new fault, inhibit TX, release both relays and latch the fault. |
| Filtering | Keep permission only while the independent monitor and the application agree. Use a changing signal produced after successful main-loop health checks. Detect stuck, early and late pulses. Observe actual data-path progress, queue loss, controller errors and expected traffic separately. |
| Fault or loss of power | Inhibit TX and remove coil power without waiting for a software shutdown or reboot. Capture even a short reset pulse. Verify both restored wires and isolation independently. Report an unverified or failed transfer as such. |
| Recovery | Hold bypass across reboot, brownout and reset loops. Default to disarmed after a complete power cycle. For prototypes, require fault review and deliberate rearming on an isolated bench. Never chatter between modes or reinsert just because firmware restarted. |

Use a default-off hardware cutoff that can remove energy from both coils even if a local driver is stuck on. Analyze failure of the cutoff itself, common supplies and possible backfeed. Coil current and a software command cannot prove contact position. Evaluate independent contact feedback or bounded continuity monitoring that cannot load the restored bus. If actual routing cannot be confirmed, keep the result unknown and block reinsertion.

### Firmware work for the new board only

- Preserve the [existing clock and pin map](../board/CanFilter.ioc), [CAN remap](../board/Core/Src/stm32f1xx_hal_msp.c), SWD, bootstub, signed container and [256 KiB flash layout](phase2.md#storage-format). CAN1 uses PA11/PA12 and CAN2 uses PB5/PB6. Keep the 25 MHz external clock, 72 MHz CPU and 36 MHz APB1. Reserve separate pins for supervision and feedback after a full pin review.
- Add an explicit board variant with a verified hardware identifier. Unknown hardware stays disarmed. Protect existing boards from new pin assignments. [Early startup](../board/Core/Inc/early_init.h) floats GPIO and can reset again. The release watchdog starts later in [main.c](../board/Core/Src/main.c). Test both application and bootstub paths.
- Keep the internal IWDG. Its [health checks](../board/Core/Src/watchdog.c) can pass on a quiet bus or while frames are lost. Require independent evidence for the active permit. A timer-only heartbeat could continue through a forwarding failure. Specify how to detect a running but incorrect filter, and record limits on independent detection.
- On every transition invalidate queued and pending mailbox traffic, retry state, controller requests, status generation and diagnostic sessions before permitting TX again. Test reset at every transition. Hardware inhibition must still work if software never runs.
- Preserve v1 health replies. Add a separate service report for commanded mode, observed routing, fault reason, reset cause, rail status and counters. Keep fault recording bounded and outside the emergency path. A bypassed board loses external CAN diagnostics. Provide isolated SWD and local service CAN access. Require physical service authorization for writes and updates. Retire development signing keys before any release process.
- Review each external controller and software version independently. A direct controller request may already be on the vehicle-facing bus. Once the path reconnects, the filter no longer suppresses competing frames. Require evidence that other transmitters remain compatible or withdraw independently of the failed filter. Restoring wire continuity alone does not establish factory radar or braking behavior.

## Reliability improvements in priority order

1. **Protect the original path.** Keep radar power and its return independent of the filter regulator, fuse and relay coils. Analyze an input short against the upstream fuse and shared harness. Design a keyed passive service plug for a disconnected bench assembly so the reference path can be restored with the PCB removed. This is a service tool, separate from automatic bypass.
2. **Prevent a single fault from holding the relays on.** Review the shared cutoff and each driver together. Require cold-start and brownout testing with a stuck driver, missing logic supply and backfed debug connection. Put dedicated measurement points on both supplies, reset, watchdog, TX inhibits, coil returns and contact branches. Keep added capacitance and stubs within the signal budget.
3. **Make problems visible.** Log the reason for losing permission, counters just before the fault, hardware revision and software version through the isolated service path. Add separate indications for requested and independently verified routing. A dark LED or an energized coil cannot prove continuity.
4. **Design for the mounting location.** Use positive connector retention, cable strain relief and enclosure mounting that limits vibration at the relays. Compare condensation control and a compatible conformal coating. Qualify cleaning and coating with the relay supplier. Check regulator and coil heating in a closed enclosure and inspect solder joints after environmental exposure.
5. **Make each assembly reproducible.** Specify component provenance, approved substitutes and change control. Run the same automated unpowered continuity, isolation, watchdog dropout and CAN traffic checks before and after stress tests. Repeat the affected checks whenever the relay, driver, clamp, harness, enclosure or controller software changes.

## What to prepare next

For the first bench experiment use two new IM03GRs plus spare samples, a separate test board with accessible contact and coil test points, protected driver and supervisor prototypes, removable termination, two active CAN peers, a direct reference cable, a current-limited supply and a synchronized recorder. Reuse the [Phase 4 equipment](bench.md). Add low-level four-wire contact resistance measurement, differential and logic probes, and a controlled low-voltage fault fixture. Use a suitably equipped lab for transient, environmental and EMC work.

Deliver a revision-controlled schematic, PCB sources, fabrication and assembly outputs, BOM and substitutes, interface and mechanical drawings, power budget, failure analysis, firmware variant, programming and inspection instructions, host tests, bench procedures, and a decision log linking every requirement to evidence. Keep actual measurements private. The [validation plan](phase5-validation.md) lists the first tests and stop conditions.
