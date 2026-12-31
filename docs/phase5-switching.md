# Phase 5.2 | Choosing a bypass switch

**Recommendation for the first bench comparison.** Keep the two [IM03GR](https://www.te.com/en/product-1-1462037-4.html) changeovers as the mechanical reference. Evaluate a separate, normally conducting semiconductor path if eliminating moving contacts matters. A normally closed photorelay is an intermediate option if solid-state relays are acceptable. No candidate has demonstrated lower system risk or an acceptable interruption on this board. Retain the STM32F105RCT6 and the [independent supervision requirements](phase5.md#reliability-requirements) for every option.

## The deciding test

Remove **all** local energy, including the controller, switch bias, isolated supplies, debugger and any stored charge. The two simulated endpoints must still communicate directly, H to H and L to L. Both local transceivers, their termination and failed local loads must be isolated. Repeat with one supply present at a time. An electronic component described as “normally closed” may only be closed at logic zero **while powered**. Check the actual unpowered specification.

| Option | Potential advantage | Limit and decision |
| --- | --- | --- |
| Permanently connected factory pair with a receive-only monitor | No transfer, no switchover gap, no dependency on active forwarding | Strongest continuity option if monitoring alone is acceptable. An attached tap still needs fault isolation. A monitor cannot perform the existing inline filtering function. |
| Two monostable DPDTs or one four-pole changeover | Direct metallic path with no coil energy, simple to inspect on a fixture | Reference for inline operation. Measure release, bounce, wear and pole skew. A stuck pole can defeat bypass. The [contact study](phase5.md#how-the-contact-paths-work) explains why one DPDT is insufficient. |
| Depletion-mode MOSFET network | Fully relay-free, no mechanical bounce, potentially faster operation | **Lead relay-free experiment.** Needs bidirectional blocking, a defined default gate bias, matched on-resistance and independent control of local disconnects. Assess resistance and off-state coupling before building a full matrix. |
| Normally closed optical MOS switches | No moving contacts, optically isolated control and normally conducting outputs available | A solid-state relay. Compare as a separate experiment. Verify load-side capacitance, temperature, input aging, release times and partial power. Optical control isolation alone says nothing about leakage between the two CAN segments. |
| Standard powered analog multiplexer | Compact, fast control when powered | Reject as the sole direct path if it opens at zero supply. For example the [TI TMUX741xF family, section 9.3.2.2](https://www.ti.com/lit/ds/symlink/tmux7412f.pdf#page=33) presents high impedance when unpowered. Its protected logic does not restore continuity. |
| Redundant powered gateway, standby transceivers or hold-up supply | Can cover some processor failures or brief dips | Additional support only. A [TCAN1042V-Q1](https://www.ti.com/lit/ds/symlink/tcan1042v-q1.pdf#page=20) is designed to load the bus lightly when unpowered. It cannot join two disconnected wires. A finite energy reserve eventually runs out. |

## Component screening

These examples illustrate tradeoffs. None is a selection for production or a substitute for a matched pair of transceivers. Use manufacturer test conditions when comparing numbers.

| Device | Published characteristics | Implication for the fixture |
| --- | --- | --- |
| [Infineon BSP149](https://www.infineon.com/part/BSP149) | AEC-Q101 depletion MOSFET. At zero gate-to-source voltage and 70 mA, the [datasheet](https://www.infineon.com/assets/row/public/documents/24/49/infineon-bsp149-ds-en.pdf#page=2) lists 1.7 Ω typical and 3.5 Ω maximum at 25 °C. | For two opposed devices per wire the simple sum of those maxima is 7 Ω per conductor, 14 Ω around the differential loop. This is a **screening estimate**. Reverse conduction, bias and temperature require measurement. The lower resistance at 10 V gate bias is irrelevant to the zero-power requirement. |
| [Toshiba TLP4590A](https://toshiba.semicon-storage.com/info/TLP4590A_datasheet_en_20230601.pdf?did=70530&prodName=TLP4590A#page=4) | Form B, 0.6 Ω maximum in connection A at 1.2 A, 550 pF typical output capacitance. Published output on/off maxima are 2/3 ms under the specified test circuit at 25 °C. | Lower resistance candidate. Check whether the open direct links couple edges between the two active networks. A semiconductor switch can still take milliseconds to transfer. |
| [Toshiba TLP4176A](https://toshiba.semicon-storage.com/info/TLP4176A_datasheet_en_20211215.pdf?did=65816&prodName=TLP4176A#page=3) | Form B, 2.5 Ω maximum at 0.5 A, 100 pF typical output capacitance. | Lower capacitance comparison. Check the added loss and conductor mismatch at actual CAN current and over temperature. |

Both Toshiba output capacitances are typical at 25 °C, 0 V output bias, 1 MHz and 5 mA LED current. Use the capacitance **across the open output**, distinct from the much smaller control-to-output capacitance. Report any coupling seen by the opposite receiver. [Toshiba explains the resistance and capacitance tradeoff](https://toshiba.semicon-storage.com/ap-en/semiconductor/knowledge/faq/opto/opto-048.html). Automotive suitability of the photorelays remains unverified. A qualified discrete transistor alone cannot qualify the switch network.

## Six independent paths

For this comparison each path represents one bidirectional switching function. An implementation may require several components per path. A and B are the external connectors. F1 and F2 include the local transceivers and any local termination.

| Path group | Count | No local power or settled bypass | Settled active filter |
| --- | ---: | --- | --- |
| A–B direct paths, one per conductor | 2 | Conduct | Block both directions |
| A–F1 and B–F2 local paths, one per conductor per port | 4 | Block both directions | Conduct |

A single MOSFET's body diode can conduct when its channel is off. Evaluate [opposed devices for reverse blocking](https://www.ti.com/lit/pdf/ssztbs2#page=2) as one possible bidirectional switch. The depletion-channel control must turn the direct link off relative to a moving signal potential and release it at zero bias. Check floating gates, stored charge, partial supplies, reverse current and loss of the bias circuit. Reject a design that needs powered logic to complete fallback after the source disappears.

Use a conservative **break-before-make** rule for the experiment. Inhibit both transmitters in hardware. Require every old path to open before the first new path closes. Verify a defined non-overlap interval over tolerance, temperature, aging and all supply decay rates. Then prove the final route independently. A long open interval can also be unacceptable. Apply the full interruption budget in [B2](phase5-validation.md#physical-test-matrix). A firmware delay cannot control unpowered sequencing.

## What would justify switching away from the reference

1. **Screen one pair first.** Compare a direct cable, the unpowered mechanical fixture and one candidate bypass pair on the same terminated 500 kbit/s bench. Retain the [Phase 4 endpoint mapping](bench.md#3-map-the-unpowered-filter-and-terminate-both-networks). Measure each conductor in both directions at representative signal levels, across the agreed common-mode range and temperature. Capture differential margin, symmetry, dominant/recessive levels, edges, ringing, ACKs and errors.
2. **Test the off state.** Exercise independent traffic on opposite sides, including simultaneous edges. Measure cross-coupling and leakage with the opposite segment idle and active, then with representative local loads isolated. Record receiver outputs and false transitions. DC continuity testing alone misses capacitive coupling.
3. **Test the complete matrix.** Measure all six paths, TX inhibits and actual rail profiles on a shared clock. Repeat transitions, reset, rapid and slow collapse, partial bias and every single stuck-open or stuck-conducting path. Verify direct continuity and branch isolation separately. Check local termination removal in bypass. Use a controlled lab fixture.
4. **Compare results under equal conditions.** Apply [B0–B10](phase5-validation.md#physical-test-matrix) and R01–R13 to both options. Document the worst outage including retries, signal margins, power, thermal rise, cycle life, failure coverage, environmental evidence, assembly complexity and cost. Keep hardware results outside Git. Prefer an alternative only if it meets all approved limits and improves a measured weakness without introducing an unacceptable failure mode. If neither meets the requirements, stop the inline design.
