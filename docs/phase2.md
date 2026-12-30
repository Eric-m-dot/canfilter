# Phase 2 implementation report

The target remains the STM32F105RCT6. This branch builds and runs host simulations. No physical measurements, on-device update, or vehicle validation have been performed. See [reproduction commands](development.md#reproducing-the-checks) and the [separate bench record](bench.md).

## Storage format

On the 256 KiB target the application starts at `0x08004000`. The final 4 KiB are reserved for settings.

| Page | First byte | Last byte | Purpose |
| --- | --- | --- | --- |
| A | `0x0803F000` | `0x0803F7FF` | Initial migration destination and first journal |
| B | `0x0803F800` | `0x0803FFFF` | Phase 1 settings until migration, then second journal |

Each page holds 128 records of 16 bytes. Fields are little endian. The firmware scans the entire page, verifies individual records and skips consumed slots. A torn slot is never intentionally programmed a second time.

| Offset | Bytes | Contents |
| --- | ---: | --- |
| 0 | 2 | Magic `0xC35A` |
| 2 | 2 | Format `0x0100` |
| 4 | 4 | Generation, starting at 1 and wrapping modulo 2³² |
| 8 | 2 | Feature mask, allowed bits `0x007C` |
| 10 | 2 | Bitwise complement of the mask |
| 12 | 2 | CRC-16/CCITT-FALSE of bytes 0–11, polynomial `0x1021`, initial `0xFFFF`, no reflection or final XOR |
| 14 | 2 | Commit marker `0x0000`, written last after readback of the preceding halfwords |

The CRC detects accidental corruption. The record format provides no authentication. With matching copies, a changed request appends to A and then B. An unchanged mirrored save writes nothing. Normal use amortizes one erase per page across 128 saves, with fewer available slots after interrupted writes. When a target is full or requires reclamation, erase only that page and check all 1,024 halfwords before attempting a new record. The peer remains readable. Each operation ends by relocking flash.

### Migration and rollback

- Boot reads legacy masks in B without writing flash. Blank storage selects the original `0x0064` default. A trailing invalid legacy word can be skipped after a valid one. A legacy word torn into another valid mask remains undetectable.
- The first explicit persistent save, even of an unchanged legacy value, creates a committed record on A. The next step must rediscover that record before reclaiming B. Empty B needs no erase. B then receives the same generation and mask. This also handles 1,024 existing legacy entries.
- The newer valid generation wins. Equal generations with different values, exactly half-range sequence differences and intact but unsupported versions produce a fault. Unrecognized storage without a trustworthy copy also produces a fault. A recognizable interrupted first append with no prior settings falls back to defaults.
- **The migration is one way.** A master or Phase 1 application may interpret journal halfwords as old settings. Back up the legacy page and feature mask before migration if rollback is required. A compatible restore must remove the journals and restore the legacy layout on an isolated fixture. No automated downgrade is provided.

## Maintenance and recovery

Only use persistent configuration on an isolated bench with CAN acknowledgement. A quiet bus cannot establish physical isolation. The original acceptance window begins at 2 s and closes at 60 s of firmware uptime, or permanently for this boot when operational traffic appears. Temporary changes still apply immediately without writing. A fault overrides feature requests.

The interrupt callback records one request. The main loop checks controller health, queues, diagnostics and errors. Each step needs fresh watchdog progress. One step can erase one page **or** append one record. The firmware checks HSI readiness and admission again before flash access, including before each programming operation. No flash routine reloads the watchdog. The next step waits for a new healthy checkpoint. Four steps cover both pages full. The request timeout is 250 ms of firmware ticks. In-progress diagnostic traffic may delay a subsequent step within that limit. Operational traffic, loss of health or closing of the bench window prevents further steps.

**A failed acknowledgement does not prove the old value is still persistent.** The active runtime mask changes only after both copies verify. If the first record commits and the second fails, the newer mask can load on reboot with `RECOVERED`. Check the active mask and boot load result after any uncertain save. Repeat the intended save on an isolated bench to restore a missing mirror. With matching older copies and damaged trailing entries the previous valid value can also report `RECOVERED`.

The 60-byte state and 12-byte health replies retain their layouts. A multi-step save reports `PENDING` until it succeeds, fails or is denied. The new `CONFIG_PENDING` value is internal. The 8-bit request counter in diagnostics is distinct from the 32-bit persistent generation. See [diagnostic fields](development.md#diagnostics).

### Timing limits

The initial 5 ms limit to begin flash work after a healthy checkpoint, 1 ms requested delay between maintenance iterations and 100 ms nominal release watchdog are provisional. The minimum calculated watchdog period is 66.67 ms. The STM32F105 datasheet gives a maximum halfword programming time of 70 µs. Its erase-time row is labeled 1 KiB while the connectivity-line memory layout uses 2 KiB pages. Measure full-page erases on this board. Firmware ticks may undercount wall time while flash fetches stall. [STM32F105 datasheet, tables 25 and 29](https://www.st.com/resource/en/datasheet/stm32f105rc.pdf#page=54) and [PM0075, pages 9–10](https://www.st.com/resource/en/programming_manual/pm0075-stm32f10xxx-flash-memory-programming-stmicroelectronics.pdf#page=9)

## Update boundaries

The linker checks the bootstub, signed application end and two reserved pages. Firmware computes the last two pages from the reported 64, 128 or 256 KiB density. Reject unknown sizes and overlap before access. Only the 256 KiB RC layout was linked. Density tests alone do not establish board compatibility.

The revised bootstub checks the signed image length against the detected layout. CAN erasure remains size-based with a strict transfer limit below 32 KiB. Sector erasure was already disabled. Every program block must fit inside the requested, successfully erased range. The client validates size before device access and checks acknowledgements and the final program address. Old bootstubs do not gain these protections from an application-only update. External programmers and mass erase can still destroy both copies.

## Changes and verification

| Area | Files and checks |
| --- | --- |
| Persistence | `configuration.c/.h`, `flash_layout.h`, `test_configuration.c`. All 1,025 legacy occupancies, all feature words, CRC, 128 individual bit errors with and without a peer, sequence wrap and ambiguity, HAL failures, wear, retry and 134 simulated interruptions during or just after programming and erasure. |
| Scheduling | `operating_state.c/.h`, `maintenance.c/.h`, `main.c`, `test_maintenance.c`, `test_gateway.c`. Actual store with mocked HAL plus callback tests for successive checkpoints, bench lockout, failure, timeouts and recovery. |
| CAN and diagnostics | `can_queue`, `isotp`, `diagnostics` modules and `test_transport.c`. Queue capacity and wrap, diagnostic layouts, all 256 supported transport lengths, invalid sequences and stalled transfers. The application transport expires inactive sessions after 1 s. |
| Update path | `flasher.h`, `bootstub.c`, linker script, `python/`, `scripts/set_features.py`, `test_flash_layout.c`, `test_tools.py`, `check_images.py`. Loader bounds at three densities, mocked failures, acknowledgement and cross-platform timeout handling. |
| Build | `board/Makefile` and `tests/run.py`. Seven C suites passed in optimized and debug host modes with MSVC. Eight Python checks passed. Both Arm GCC builds passed linked image and signed container layout checks. |

| STM32F105 build | Bootstub bytes | Signed application bytes | First free address | Independent watchdog |
| --- | ---: | ---: | --- | --- |
| Release | 9,540 | 19,256 | `0x08008B38` | Enabled |
| Debug | 9,540 | 19,244 | `0x08008B2C` | Disabled |

Host power cuts model a partially programmed word or a partially erased page, then restart with the retained flash contents. They do not reproduce all possible electrical faults. Still pending are real reset timing, worst-case loop latency, rollover under power loss, end-to-end CAN behavior, update compatibility and verification of factory pre-collision traffic on the bench.
