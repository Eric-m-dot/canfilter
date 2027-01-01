# STM32F105 development

Work on `development`. The reference commit on `master` is `5a19bfb`. The target remains the STM32F105RCT6 board with the existing boot protocol. No target hardware was connected for this change.

## Roadmap

| Phase | Work | Status |
| --- | --- | --- |
| 1. Firmware reliability | Watchdog, reset causes, settings bounds and persistence, actual passthrough, ACC command age, pre-collision preservation, initial regression tests | Phase 1 reference at `873eeaf`. Phase 2 supersedes its single-page storage. |
| 2. Architecture | Separate CAN queues, diagnostics, transport and maintenance. Implement two-page settings, migration and update bounds. | [Implemented and host-tested](phase2.md). Physical validation is pending. |
| 3. Automated validation | Add capture replay, long-running queue saturation, interrupt scheduling and fault injection. Compare against known-good factory captures and supported controller versions. | [Host tests and synthetic replay implemented](phase3.md). Known-good factory captures and controller comparisons are pending. |
| 4. System validation | Measure watchdog recovery, flash timing and end-to-end CAN behavior on the existing STM32F105. | [Bench app](bench-app.md) and offline checks available. [Setup](bench.md), [procedures](phase4.md) and [run sheet](bench-run-template.md) ready. Physical tests pending. |
| 5. Optional custom PCB | Preserve the STM32F105RCT6 and evaluate passive two-port bypass with independent fault supervision. | [Feasibility and subphases](phase5.md) started. [Contact model and test matrix](phase5-validation.md) available. No PCB built or qualified. |

For each phase record modified files, behavior changes, test and build results, unresolved risks and remaining bench checks. Keep measured results separate from calculations and host simulations.

## Reproducing the checks

Run from the repository root with Python 3, a C11 compiler, GNU Make, Arm GNU tools and either PyCryptodome or cryptography installed. The host runner locates Visual Studio on Windows. Set `CC` to a native compiler executable if needed. The host tests mock Panda and require no CAN device.

```sh
python tests/run.py
make -C board -j4 BUILD_DIR=build/phase3-fixes-release
make -C board -j4 DEBUG=1 BUILD_DIR=build/phase3-fixes-debug
python tests/check_images.py board/build/phase3-fixes-release board/build/phase3-fixes-debug
```

Keep build directories separate. The normal Makefile defaults are `board/build` for release and `board/build/debug` for debug. The commands above preserve any older outputs already in the default directory. The legacy Python flasher still looks in the default release directory. Do not mistake an older binary there for a new test build.

Both configurations retain the project's existing development signing setup. “Release” selects the firmware build options, including the independent watchdog. It provides no production signing assurance. The image check examines container contents, symbol addresses, sizes and watchdog linkage. Actual bootstub acceptance remains a bench test.

## Optional Phase 5 feasibility

The [custom board study](phase5.md) is separate from Phase 4. The [switching study](phase5-switching.md) compares the mechanical reference with semiconductor paths under [13 reliability requirements](phase5.md#reliability-requirements). Run `python -B -m unittest discover -s tests -p "test_phase5*.py" -v` for 16 optional offline checks covering 256 relay combinations, 64 semiconductor switch combinations, transfer ordering and the proposed supervision policy. The results are independent of CAN hardware and do not measure reliability. The proposed supervision, firmware variant and PCB are future work. The current target, production code, build and default regression runner are unchanged.

## Phase 4 preparation

The [Python app](bench-app.md) covers calibration, 130 seconds of startup checks, S1–S3 and operator-confirmed shutdown using two CANable adapters. Run `python -B tests/test_bench.py` for offline application regressions. The main host suite includes them and replays the app's synthetic submissions through the compiled C gateway in normal and passthrough modes. That comparison checks all 400 markers and the diagnostic replies. Physical USB compatibility, capture completeness and on-wire timing remain unverified.

The plan covers the firmware at `67ee912`. Record the exact commit and image hashes used for each build. The README flags conflicting power instructions in the legacy diagram. This phase has made no changes to firmware, signing, configuration, target MCU or bootstub. Hardware timing markers, a verified board pinout, a suitable bench fixture and independent traces are still required. Keep completed records, scope files, flash backups and captures outside Git.

The host suite and both [synthetic comparisons](phase3.md#replay-a-capture-offline) passed again during preparation. Fresh release and debug builds passed the image checks with a 9,540-byte bootstub and signed applications of 19,324 and 19,240 bytes respectively. These are build and simulation results only. No physical case has been run.

## Phase 3 results

The [Phase 3 report](phase3.md) covers offline CAN replay, queue stress, reset persistence and fault injection. A combined CAN and timer fault exposed a stale heartbeat that could allow one extra watchdog reload. Both firmware builds and host suites passed after the correction.

## Phase 2 results (historical)

See the [Phase 2 report](phase2.md) for image sizes, test coverage and upgrade restrictions. The reproduction commands above use the current branch.

## Phase 1 results (historical)

| Files | Change and verification |
| --- | --- |
| `board/Core/Src/main.c`, `watchdog.c`, `operating_state.c` and corresponding headers | Health-gated reloads, corrected timing, reset flags, immediate temporary mode changes, deferred persistent saves and fault precedence. Tested with simulated ticks and mocked peripherals. |
| `configuration.c/.h`, `board/STM32F105RCTx_FLASH.ld` | Bounds-first scan, reserved final page and signing space, legacy record recovery and verified append. All 1,025 occupancies and 65,536 possible feature words checked. |
| `control.c/.h`, `main.c` | Per-command expiry, fixed-point speed, conservative input checks, direct versus translated source handling and factory pre-collision forwarding. Tested with synthetic traffic. |
| `board/CanFilter.ioc` | Aligned IWDG, TIM6 at 100 Hz, 500 kbit/s CAN timing and RX interrupts with the source. Selected fields checked as text. CubeMX regeneration was not run and may overwrite custom code. |
| `board/Makefile`, `board/scripts/` | Independent output trees, Windows Python support, dependency and version updates. Existing bootstub source and signing format retained. |
| `python/`, `scripts/get_state.py`, `scripts/set_features.py` | Health query, monotonic diagnostic timeouts and checked configuration acknowledgement. Use the branch-matched tool for saves. |
| `tests/` | Four C suites passed in both host modes with MSVC. Five Python checks passed. The ARM GCC 14.3.1 release and debug builds passed image checks. |

| Built image | BootStub | Signed application | First byte after application | IWDG |
| --- | ---: | ---: | --- | --- |
| Release | 8,892 B | 18,456 B | `0x08008818` | Enabled |
| Debug | 8,892 B | 18,384 B | `0x080087D0` | Disabled as in the original |

### Watchdog calculations and policy

The IWDG uses the LSI. The theoretical period is `(reload + 1) × divider / LSI frequency`. These times start from a reload and exclude startup, signature checks, application initialization and CAN recovery.

| LSI | Former divider 256, reload 2812 | Initial divider 4, reload 999 |
| --- | ---: | ---: |
| 60 kHz | 12.0021 s | 66.67 ms |
| 40 kHz | 18.0032 s | 100.00 ms |
| 30 kHz | 24.0043 s | 133.33 ms |

The 100 ms value is provisional. The application services both CAN queues and requests a 5 ms delay per loop. Reload requires SysTick progress and a new 10 ms TIM6 heartbeat, both controllers listening and outside bus-off, no flash busy flag, and progress on each nonempty RX FIFO and TX path. A TIM6 heartbeat expires 40 ms after the callback, even if another fault prevented the main loop from using it. A pending path with no progress for 40 ms blocks further reloads. The other bus cannot hide that stall. A watchdog reset can therefore take the stall detection interval plus the remaining watchdog period. Tests model delayed service and busy queues. Maximum real interrupt latency remains unknown.

Silence alone no longer triggers the old 120-second jump to the loader. An empty FIFO cannot distinguish an idle network from a disconnected wire. A controller may also be losing frames while counters still advance. Monitor error and overflow counts separately. Health checks do not prove end-to-end delivery. The existing bootstub counts starts in retained RAM. At 10 starts the app enters fault passthrough. At 20 the bootstub enters its loader. A healthy nonfault application clears the streak after two minutes. The count includes starts unrelated to watchdog expiry.

References from ST include the [STM32F105 datasheet, table 25](https://www.st.com/resource/en/datasheet/stm32f105rc.pdf#page=52), [RM0008 reset flags](https://www.st.com/resource/en/reference_manual/rm0008-.pdf#page=152), [RM0008 IWDG](https://www.st.com/resource/en/reference_manual/cd00171190.pdf#page=495) and [PM0075 flash programming](https://www.st.com/resource/en/programming_manual/pm0075-stm32f10xxx-flash-memory-programming-stmicroelectronics.pdf).

### Settings and maintenance

The [Phase 2 storage and recovery specification](phase2.md#storage-format) supersedes the original one-page layout. Phase 1 used the last 2 KiB page with one 16-bit mask per entry and stopped at capacity. The old allocation and test results remain available at commit `873eeaf`.

### CAN behavior under review

- Valid classic CAN frames preserve identifier format, remote flag and length, including zero. DLC above eight is rejected. Local management and diagnostic addresses remain reserved.
- External translated commands expire individually at 300 ms. A timer expiry or mode change clears pending commands. A missing translated command leaves the original radar frame intact. A valid direct non-cancel command already on the vehicle bus suppresses duplicates during its active window. A valid ACC cancel in either direction clears that window and the pending translation queue. A factory cancel always retains its original payload.
- Speed uses hundredths of km/h. Translated and stock rewrites require fresh speed, cruise, lockout and both pre-collision streams within 500 ms. The automatic stock rewrite leaves initialization frames alone regardless of gateway uptime. A five-byte hybrid indication with a valid checksum or the original eight-byte indication inhibits speed-lockout masking until control reset. See the [ACC regression checks](phase3.md#acc-regression-checks). The unintended synthetic lead path with `FAKELEAD` off was removed. The explicit option remains disabled by default.
- Radar pre-collision frames are no longer replaced or suppressed by the filter. A departure from either complete documented idle pattern inhibits ACC changes for five seconds. This conservative rule is not a validated AEB decoder. External transmitters can still send competing traffic directly onto the vehicle bus. Existing integrations relying on pre-collision substitution need review.
- The optional mirror yields the last mailbox. A rewritten frame must be handed directly to a free mailbox. Under congestion the unchanged original takes the software queue instead. Data already in a hardware mailbox can still be delayed by arbitration or retransmission. Queue overflow can still drop frames. Measure these effects before drawing safety conclusions.

### Diagnostics

Legacy ISO-TP service `0x02` stays 60 bytes. `CanFilter.get_health(panda)` or the `--health` option of `scripts/get_state.py` reads service `0x03`. It returns 12 bytes, little endian. Explicit requests work in passthrough and fault modes. The feature utility verifies a new sequence, requested mask, outcome and active mask. It rejects firmware lacking the new health reply.

| Byte | Meaning |
| --- | --- |
| 0 | Format version 1 |
| 1 | RCC_CSR bits 26–31 shifted down, low to high PIN, POWER, SOFTWARE, IWDG, WWDG, LOW_POWER. Captured before clearing. Several flags may coexist. |
| 2 | Retained boot count on entry |
| 3 | Actual state, 0 initializing, 1 normal, 2 passthrough, 3 maintenance, 4 fault |
| 4–5 | Boot load result and latest request result. Storage codes 0–12 are defined in `configuration.h`. Additional results are 128 none, 129 pending, 130 denied, 131 temporary. |
| 6 | Request sequence modulo 256 |
| 7 | Current watchdog blockers, bits 0–3 timer, CAN unavailable, flash busy, stalled path |
| 8–9 | Active feature mask |
| 10–11 | Last requested feature mask |
