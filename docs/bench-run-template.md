# Phase 4 | Private run sheet

Copy this blank form outside Git before use. Keep a copy for each setup. Preserve raw evidence alongside it. Never put completed records, test data, board dumps or photos in the checkout.

## Run identity and limits

| Field | Record before starting |
| --- | --- |
| Run ID, operator, date/time and time zone | |
| Board revision, MCU marking, flash size, clock source and temperature | |
| Connector orientation, supply and ground evidence, verified input range | |
| Bootstub / application commit, SHA-256, signed length, release or instrumented, changes | |
| Backup location, recovery verification and page hashes where applicable | |
| Power supply settings, limit, fuse, measured input, rails, startup and idle current | |
| CAN adapter, driver, software and peer versions, A/B mapping, ACK policy | |
| Bare port and assembled resistance in Ω for A and B, termination locations | |
| Bit timing, reference ground checks, capture clock, drift, time resolution and uncertainty | |
| Probe points, marker meaning, capture depth and measured overhead | |
| Mode, initial mask, boot flags, count, uptime, load result and blockers | |
| Expected traffic profile, burst sizes, latency and outage limits, basis for each limit | |

## Physical test register

Record PASS, FAIL, BLOCKED, INCONCLUSIVE or NOT RUN. Use one row per trial if outcomes differ. Keep calculations and host predictions separate from measurements.

| ID | Case | Status | Evidence file or reason |
| --- | --- | --- | --- |
| Setup | Power, calibration, termination, expected revision and mask, 130-second startup verdict | NOT RUN | |
| S1 | A to B, 100 numbered frames | NOT RUN | |
| S2 | B to A, 100 numbered frames | NOT RUN | |
| S3 | Both directions, 100 each | NOT RUN | |
| V1 | Mode, format and forwarding | NOT RUN | |
| V1a | Startup and hybrid hint variants | NOT RUN | |
| V1b | Radar and pre-collision integrity | NOT RUN | |
| V1c | Priority and cancellation | NOT RUN | |
| V1d | Expiry and congestion | NOT RUN | |
| Reference | Paired factory and controller comparison | NOT RUN | |
| V2 | Expected load, bursts and separate overload | NOT RUN | |
| V3 | Watchdog expiry, recovery and total interruption | NOT RUN | |
| V4 | CAN faults, stale heartbeat, retained starts and recovery | NOT RUN | |
| V5 | Save admission, migration, rollover, timing and FIFO collision | NOT RUN | |
| V6 | Interrupted writes, mirror repair and compatible updates | NOT RUN | |
| Close | Test senders stopped, filter power removed before adapter release, evidence preserved | NOT RUN | |

## Trial detail

Duplicate for each case, run and direction. Use consistent units and the same clock origin. Use “unobserved” for missing readings. Never substitute zero.

| Field | Measured or observed |
| --- | --- |
| Case, trial, direction, stimulus, expected result and reference | |
| Capture filenames, clock alignment, recorder drops, errors and retries | |
| Load A/B %, probe spacing, offered, confirmed ingress and matched egress counts | |
| Missing, duplicates, corrupt, reordered, first affected sequence and trace offset | |
| Latency, loop gap, ISR latency, mailbox delay and maximum queue depth | |
| State counters before/after, FIFO0/FIFO1 flags, bus-off duration and blockers | |
| LSI Hz, start, last reload, fault onset, reset assertion, flags and mode on return | |
| Last correct output, first fresh input and first matching output per direction | |
| Expiry, recovery, total gap, longest healthy reload gap and uncertainty | |
| Page A/B hashes, generation, commit state, mask, result, sequence and lock state before/after | |
| Erase, program, verification, full save and next reload times, observed cut stage and rail behavior | |
| Outcome against limits, deviation, immediate action and retest ID | |

## Review

- Raw measurements and worst trace locations
- Calculated comparisons, uncertainty, min/median/max and sample counts
- Offline predictions, differences and open questions
- Outstanding cases, stop conditions, restoration check, reviewer and date
