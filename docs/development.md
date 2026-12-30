# STM32F105 development

Work on `development`. The reference commit on `master` is `5a19bfb`. The target remains the STM32F105RCT6 board and its existing bootstub. No target hardware was connected for this change.

## Roadmap

| Phase | Work | Status |
| --- | --- | --- |
| 1. Firmware reliability | Watchdog, reset causes, settings bounds and persistence, actual passthrough, ACC command age, pre-collision preservation, initial regression tests | Implemented for bench review. Full-page updates stop at capacity. |
| 2. Architecture | Extend the operating state module and separate diagnostics, CAN queues and transport from main. Evaluate redundant storage and power interruption before changing allocation. | The minimum maintenance gate and separate configuration, control and watchdog modules were brought forward to prevent writes from CAN interrupts. |
| 3. Automated validation | Add capture replay, long-running queue saturation, interrupt scheduling and fault injection. Compare against known-good factory captures and supported controller versions. | Host tests already exercise the individual modules and actual application callbacks. No physical timing conclusions follow from those tests. |
| 4. System validation | Measure watchdog recovery, flash timing and end-to-end CAN behavior on the existing STM32F105. | [Bench record](bench.md) pending. |

For each phase record modified files, behavior changes, test and build results, unresolved risks and remaining bench checks. Keep measured results separate from calculations and host simulations.

## Reproducing the checks

Run from the repository root with Python 3, a C11 compiler, GNU Make, Arm GNU tools and either PyCryptodome or cryptography installed. The host runner locates Visual Studio on Windows. Set `CC` to a native compiler executable if needed. The host tests mock Panda and require no CAN device.

```sh
python tests/run.py
make -C board -j4 BUILD_DIR=build/phase1-release
make -C board -j4 DEBUG=1 BUILD_DIR=build/phase1-debug
python tests/check_images.py board/build/phase1-release board/build/phase1-debug
```

Keep build directories separate. The normal Makefile defaults are `board/build` for release and `board/build/debug` for debug. The commands above preserve any older outputs already in the default directory. The legacy Python flasher still looks in the default release directory. Do not mistake an older binary there for a new test build.

Both configurations retain the project's existing development signing setup. “Release” selects the firmware build options, including the independent watchdog. It provides no production signing assurance. The image check examines container contents, symbol addresses, sizes and watchdog linkage. Actual bootstub acceptance remains a bench test.

## Phase 1 results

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

The 100 ms value is provisional. The application services both CAN queues and requests a 5 ms delay per loop. Reload requires SysTick progress and a new 10 ms TIM6 heartbeat, both controllers listening and outside bus-off, no flash busy flag, and progress on each nonempty RX FIFO and TX path. A pending path with no progress for 40 ms blocks further reloads. The other bus cannot hide that stall. A watchdog reset can therefore take the stall detection interval plus the remaining watchdog period. Tests model delayed service and busy queues. Maximum real interrupt latency remains unknown.

Silence alone no longer triggers the old 120-second jump to the loader. An empty FIFO cannot distinguish an idle network from a disconnected wire. A controller may also be losing frames while counters still advance. Monitor error and overflow counts separately. Health checks do not prove end-to-end delivery. The existing bootstub counts starts in retained RAM. At 10 starts the app enters fault passthrough. At 20 the bootstub enters its loader. A healthy nonfault application clears the streak after two minutes. The count includes starts unrelated to watchdog expiry.

References from ST include the [STM32F105 datasheet, table 25](https://www.st.com/resource/en/datasheet/stm32f105rc.pdf#page=52), [RM0008 reset flags](https://www.st.com/resource/en/reference_manual/rm0008-.pdf#page=152), [RM0008 IWDG](https://www.st.com/resource/en/reference_manual/cd00171190.pdf#page=495) and [PM0075 flash programming](https://www.st.com/resource/en/programming_manual/pm0075-stm32f10xxx-flash-memory-programming-stmicroelectronics.pdf).

### Settings and maintenance

The F105RCT6 configuration page spans `0x0803F800` through `0x0803FFFF`. It holds 1,024 two-byte records. The last halfword starts at `0x0803FFFE`. The scan never reads `0x08040000`. The linker reserves the page, checks the extra 136 bytes added by signing and excludes the bootstub's retained RAM from normal allocation. At runtime the reported 64, 128 or 256 KiB flash size determines the page. An overlapping image or unknown size produces a layout fault. Smaller variants still require independent RAM and boot compatibility checks.

The existing 16-bit little-endian feature format and mask `0x007C` remain. Empty storage selects `0x0064`. An invalid trailing word is skipped when an earlier valid value exists. A gap followed by data or entirely invalid data causes fault passthrough. A torn word that happens to form another valid mask is undetectable in the legacy format.

* Temporary requests apply immediately without changing flash. Invalid bits or save selectors are rejected. Fault passthrough takes precedence over configuration.
* Persistent requests are for an isolated, acknowledged bench bus only. The initial policy accepts requests from 2 s until just before 60 s after startup, provided no operational traffic has appeared on either interface since boot. Explicit management and diagnostic exchanges are excluded. A stationary vehicle is not sufficient. Silence does not prove physical isolation.
* Only one save may be pending. The receive callback records it. Main waits for the next healthy checkpoint, rejects busy queues, hardware mailboxes, CAN errors or unfinished diagnostic traffic, and enters maintenance. A second check precedes flash unlock. Interrupt-context writes are rejected. The firmware never refreshes the watchdog inside a flash operation.
* Unchanged settings require no write. A successful append requires HAL success, readback and relocking. Only a confirmed save applies the new active features. On failure the old runtime settings remain. A lock error, layout error or corrupt page forces fault passthrough. Check stored state after any uncertain write or reset.
* Full pages return `FULL` for changed settings. The application deliberately does not erase the only valid copy. A host-only rollover experiment checks erase failures, partial erases and the loss window after erase. A watchdog reset does not itself erase flash. Interruption during programming or erasure can compromise storage.

**Phase 2 storage decision.** The measured build sizes leave space in the 256 KiB layout for another 2 KiB page at `0x0803F000`. This address is not allocated to configuration yet. The existing loader erases by image size and also supports sector erasure. An older image or external programmer can overwrite either page. Before migration, check both erase paths, every supported flash density, downgrade behavior and linker bounds. Evaluate versioned records with sequence numbers, integrity checks and a final commit marker. Verify the new copy before reclaiming an old page. Test power cuts at each write and erase boundary, sequence wrap, and wear distribution.

### CAN behavior under review

- Valid classic CAN frames preserve identifier format, remote flag and length, including zero. DLC above eight is rejected. Local management and diagnostic addresses remain reserved.
- External translated commands expire individually at 300 ms. A timer expiry or mode change clears pending commands. A missing translated command leaves the original radar frame intact. A valid direct command already present on the vehicle bus still suppresses a duplicate during its active window.
- Speed uses hundredths of km/h. Translated and stock rewrites require fresh speed, cruise, lockout and both pre-collision streams within 500 ms. The startup sequence is confined to the first two seconds at zero speed with cruise inactive and no indicated radar fault or cut-in. These are provisional limits. The unintended synthetic lead path with `FAKELEAD` off was removed. The explicit option remains disabled by default.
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
