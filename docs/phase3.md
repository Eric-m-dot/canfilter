# Phase 3 automated validation

The target remains the STM32F105RCT6. All CAN traffic in the checked-in fixtures is synthetic. The tests use the application callbacks and a mock HAL on the host. No device was flashed. Factory captures, external controller versions and physical measurements remain outstanding.

## Replay a capture offline

Run these commands from the repository root with Python 3 and a native C11 compiler. The runner can locate Visual Studio on Windows. The [full suite and firmware build commands](development.md#reproducing-the-checks) also run these comparisons.

```sh
python tests/replay.py tests/fixtures/normal.candump --expect tests/fixtures/normal.expected.candump
python tests/replay.py tests/fixtures/passthrough.csv --mode passthrough --expect tests/fixtures/passthrough.expected.candump
```

Use `--output predicted.candump` to create a new file of predicted HAL submissions. Existing files are protected. The tool compiles a fresh host worker and uses temporary files for the input and output records. It opens no CAN interface.

### Input and comparison rules

- Use a single time-ordered stream of **incoming** frames. Bus 0 (`can0`) is the vehicle side and bus 1 (`can1`) is the radar side. Override names with `--interfaces vehicle radar`. A log of both buses that includes the gateway's own transmissions will replay those transmissions as new inputs. Separate the ingress records first.
- Timestamped `candump -L` text accepts up to six fractional digits. Use three hexadecimal ID digits for standard frames and eight for extended frames. Examples include `(1.000001) can0 123#AABB`, `(1.000002) can1 00000123#` and `(1.000003) can1 123#R4`.
- Files ending in `.csv` require the header `timestamp_us,bus,can_id,extended,remote,dlc,data`. Use integer microseconds, a bus number or name, hex ID, 0/1 flags, decimal DLC and contiguous hex data. A remote frame keeps its requested DLC and has empty data. Both formats ignore blank lines and lines beginning with `#`.
- The parser rejects decreasing timestamps, unknown interfaces, CAN FD, invalid lengths and out-of-range IDs. Replay also rejects empty inputs and vehicle-side standard data frames at `0x2A0` with DLC 8, which the application reserves for reset and configuration. A run including its tail must fit within one 32-bit millisecond tick cycle.
- Supply an independent egress reference with `--expect` in either format on the same time base. Replay checks frame count, order, bus, identifier, format, remote flag, DLC, payload and timestamp. The default time tolerance is zero. `--tolerance-us N` allows an absolute timestamp difference of up to N microseconds per frame. A mismatch reports the first differing frame and exits with a failure status. A successful run without an expected file only establishes that the worker ran and its internal checks passed.

### Timing model

Each input starts a fresh process with the default features in normal mode or the forced passthrough flag in passthrough mode. The first timestamp establishes elapsed time zero. Use `--start-ms` to offset the simulated HAL tick, including for rollover tests. It does not restore prior traffic history. Output timestamps retain the capture's original time base.

The scheduler runs TIM6 every 10 ms and the main loop every 5 ms. At a tie it runs the timer first, then the loop, then incoming frames in file order. The input ends at the last record. Use `--tail-ms 5` to allow a further loop pass, for example when a diagnostic response is queued on the last input. Remaining queued submissions cause an error. Longer tails can include periodic status frames. Diagnostic build metadata and boot state come from the mock.

The output time is when the HAL accepts a transmit request. The replay model completes mailboxes immediately after each event. It cannot measure arbitration, physical latency, interrupt preemption or actual delivery. Separate tests withhold completions and inject failures.

## Findings and coverage

Fault injection exposed a watchdog issue. After a CAN outage, an unused TIM6 heartbeat could allow one extra reload even if TIM6 had stopped for 40 ms. The same issue arose when the main loop first observed a delayed heartbeat. The callback now records its HAL tick. A heartbeat aged 40 ms or more sets `WD_NO_TIMER` and prevents reloading until a fresh interrupt arrives. The watchdog period, flash layout and boot protocol are unchanged.

| Files | Checks and results |
| --- | --- |
| `board/Core/Src/main.c`, `watchdog.c`, `board/Core/Inc/watchdog.h`, `tests/test_watchdog.c` | Heartbeat age, delayed service and tick rollover. The release build enforces the reload decision. Debug records health without refreshing hardware. |
| `tests/capture.py`, `replay.py`, `replay_gateway.c`, `fixtures/`, `test_capture.py`, `test_replay.py` | Matched all 15 expected submissions for 12 normal-mode inputs and all 5 for 5 passthrough inputs. Covered a changed pre-collision payload with an unchanged checksum, ACC mirroring, malformed ACC frames, timeouts, timestamp ties, tick rollover, diagnostic queueing and intentional comparison failures. |
| `tests/test_saturation.c` | Both directions, 3 simulated mailboxes and 255 software queue slots per direction. Over 12,000 load cycles plus boundary tests, 384,777 arrivals produced 284,503 completions and 100,274 deliberately induced overflow drops per build. Verified each accepted submission in order, checked counters after each action and drained both queues. |
| `tests/test_faults.c`, `tests/mocks/gateway_mock.h`, `gateway_fixture.h`, `tests/test_gateway.c` | Withheld RX interrupts and TX completions, injected mailbox aborts, bus-off, flash busy, HAL errors, stalled clocks and delayed service. Checked diagnostic flags, recovery and modeled reset counts through fault passthrough at boot 10. Reset timings use the 30, 40 and 60 kHz LSI calculations. |
| `tests/test_maintenance.c`, existing `tests/test_configuration.c` | Interrupted a mirrored save, repaired the second copy, reloaded the retained journal across simulated watchdog and cold boots, and checked rejection after fatal maintenance errors. Existing tests passed for all 1,025 legacy occupancies and 134 simulated power cuts. |
| `tests/run.py` | Nine C suites and eleven replay tests passed in each host configuration. Seven capture parser tests and eight Python tool tests also passed. |

## ACC regression checks

The host tests in `test_control.c`, `test_gateway.c` and `test_replay.py` exercise the logic in `control.c`, `control.h` and `main.c`. Only synthetic examples belong in the repository.

- **Hybrid indication.** A standard vehicle-side `0x245` with five bytes must pass the Toyota checksum calculated with length five. The original eight-byte hint remains supported. This latch only inhibits speed-lockout masking. It cannot identify a vehicle by itself. Corrupt short frames, other lengths, remote frames, extended frames and radar-side lookalikes cannot set the latch. A synthetic low-speed type 2 case exercises its effect.
- **Initialization.** The old clock-based sequence replaced factory ACC data while lockout was 3. Automatic stock processing now preserves those frames, including across tick wrap and mode changes. This removes the former startup emulation for all platforms. The separate explicit direct and translated protocols keep their existing precedence.
- **Cancellation.** A validated `0x343` with CANCEL_REQ (byte 3, bit 0, zero-based) releases both command sources and expires the reported command timer. Vehicle-side cancellation is already on that bus. A radar-side cancel keeps its payload and checksum even with a pending controller command. The optional mirror retains its normal capacity checks. A cut-in indication alone does not cancel. Tests cover repeated requests, invalid inputs, mailbox congestion and ordinary direct command expiry. This change cannot withdraw a transmission already given to a hardware mailbox.

## STM32F105 build results

| Configuration | Bootstub bytes | Signed application bytes | First free address | Hardware watchdog linked |
| --- | ---: | ---: | --- | --- |
| Release | 9,540 | 19,324 | `0x08008B7C` | Yes |
| Debug | 9,540 | 19,240 | `0x08008B28` | No |

Both builds passed `tests/check_images.py`, including the reserved settings pages and signed container layout. These use the existing development signing setup.

## Remaining validation

Acquire paired, independently identified ingress and egress captures for each supported vehicle and controller revision. Record the time base, feature mask, mode, source direction, controller versions and any capture losses. Separate expected filtering changes from unexpected omissions, duplicates or payload changes. Preserve independently reviewed references for regression tests.

The [bench record](bench.md) tracks the outstanding physical tests, including worst-case interrupt load, flash stalls, combined faults, watchdog timing, recovery and CAN delivery. Host results provide no vehicle-operation validation.
