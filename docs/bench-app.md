# Phase 4 | Two-CANable bench app

Run the [desktop launcher](../Start-Bench.cmd) from the checkout or use `python -B -m bench`. It starts in **Simulation** with USB closed. Run **Clean forwarding** to see a 400-frame pass, then try **Missing frame** for a failure at S1 counter 3. **Open report** displays a printable HTML file with links to the frame log and machine-readable result.

**Isolated lab use only.** Leave the vehicle, radar, comma device and other ECUs disconnected. Read the [bench setup and power warning](bench.md) before connecting hardware. The legacy drawing conflicts with its power instructions. Verify the pinout and input limits independently for the exact board. Software cannot verify wiring, isolation, termination or power.

## Set up the PC

Use Python 3.10 or newer with Tk. Simulation and the offline tests use the standard library. The Windows launcher looks for the private environment below, then falls back to `python` on PATH. To create the environment on a new machine, run these commands from the repository root in PowerShell. Keep the private folder outside all repositories.

```powershell
$envDir = Join-Path $HOME 'CANFilter-Private\bench\app-env'
python -m venv $envDir
$py = Join-Path $envDir 'Scripts\python.exe'
& $py -m pip install -r bench/requirements.txt
& $py -m pip check
& $py -B -m bench gui
```

Use two USB-connected CANable PRO V2.0 adapters with the **same firmware interface**. Check the vendor documentation for the particular units. The [CANable project](https://canable.io/) lists several variants. Names alone do not establish firmware, galvanic isolation or termination. No flashing or driver changes are performed by the app.

| Windows presentation | Choose in the app | How to select A and B |
| --- | --- | --- |
| Two serial ports with [SLCAN](https://python-can.readthedocs.io/en/v4.6.1/interfaces/slcan.html) firmware | SLCAN | Choose distinct COM ports. Refresh lists all serial ports, including unrelated devices. The serial setting is 115200. |
| Two [candleLight / gs_usb](https://python-can.readthedocs.io/en/v4.6.1/interfaces/gs_usb.html) interfaces with compatible WinUSB access | candleLight | Select distinct zero-based indices. The app resolves the current USB bus and address of each before opening either. |

Identify and label the adapters individually before wiring. Recheck assignments after reconnecting. USB order can change. Close other CAN software first. If mapping or firmware is uncertain, stop before confirming. Both channels operate in active classic CAN at 500 kbit/s.

## First physical session

1. **Calibrate the adapters.** Follow [step 2](bench.md#2-check-the-two-adapters-before-introducing-the-filter). With the filter removed, A and B share one correctly terminated cable. Select **Adapter calibration**, choose the interface, click **Refresh**, select A and B and confirm the isolated wiring. Click **Calibrate adapters**. Require 10/10 in both directions, C1 then C2. Resolve any loss or error before proceeding.
2. **Prepare the filter with power off.** After calibration, wait for the app to release the adapters. Follow [steps 3–4](bench.md#3-map-the-unpowered-filter-and-terminate-both-networks) for mapping, termination, supply checks and build identification. Connect A only to CAN1 and B only to CAN2. Keep a private [run sheet](bench-run-template.md). Leave the supply off for the standalone test.
3. **Identify the expected build.** Select **Filter test**, refresh and verify the adapter assignments. Enter the first eight hexadecimal digits of the commit used to build the installed release. Use the recorded build, which can differ from the current checkout. The default mask `0x0064` expects normal mode. If the board was deliberately configured differently, enter that exact hexadecimal mask. Bit `0x0010` selects passthrough. These fields only specify what to verify. They never change the board.
4. **Open both adapters first.** Confirm isolation, supply checks and power off, then click **Test filter**. Wait for **Confirm filter power ON** before enabling the verified supply. Check the current and rails manually. Click **Filter is ON** once stable. If anything looks wrong, switch off immediately and press **Stop**.
5. **Observe startup and forwarding.** Leave the PC awake and both CANables connected. The app checks startup for 130 seconds before running the [S1–S3 cases](bench.md#5-prove-forwarding-at-low-load). Allow about three minutes plus operator time. No second diagnostic client is needed.
6. **Power down before releasing either port.** At **Confirm filter power OFF**, switch off the supply and verify power is removed. Click **Filter is OFF** to release the adapters and finish the report. This step also applies after a failed check, **Stop**, or closing the window during the powered session. If the board was never turned on, verify it is still off. Do not force-quit the app or disconnect USB while the board is powered.
7. **Review the report.** Save the report path on the private run sheet. After a fault, investigate the first affected counter and repeat calibration before increasing load.

**Why the ports stay open.** The [firmware](../board/Core/Src/main.c) can continue sending `0x2A8` on CAN1 once it has received a diagnostic request. Closing its only active peer while the board remains powered can leave transmissions pending and trigger the watchdog. The app stops host submissions, keeps the same two active handles open and continues reading while it waits for the operator. Driver calls can delay a stop. There is no automatic power-off timeout. If a driver fails, the app retains any available handle until confirmation. A USB loss, host crash or forced termination can interrupt acknowledgement. Remove filter power immediately if the session is lost.

## Startup verification

After 250 ms of listening, the app reads firmware v1 health and state. It listens on both ports and repeats the pair every 10 seconds through 130 seconds, for 14 snapshots. Only read-only diagnostics and their flow-control frames are submitted during this interval. Even a board already reporting a long uptime must complete the entire observation. Simulation uses a virtual clock.

- The reported revision, mode and mask must match the intended build and setup. Both CAN controllers must be listening. Load, save and watchdog state must be healthy. A watchdog reset flag, existing RX, TX or CAN errors, or a software overflow blocks forwarding.
- A stable boot count of 1–9 is allowed. The entry count can include earlier boots. Changes to the revision, boot count, reset flags or configuration stop the run. The normal-mode state must show that the 120-second checkpoint cleared. Passthrough reports its own state code.
- Each startup interval must account for exactly four diagnostic requests and flow-control frames combined. Uptime must advance with the host clock and reach at least 130,000 ms. The app rejects a missed one-second observation tick or a clock difference over one second. These are screening limits. The app does not verify electrical supply stability or every watchdog reload.
- Both candleLight USB handles are checked with a read-only [USB status request](https://github.com/pyusb/pyusb/blob/master/usb/control.py) at opening, periodically while polling, before each forwarding case and before normal release. This helps detect disconnection on a quiet bus. It cannot establish CAN acknowledgement.

## Forwarding checks

| Case | Adapter A sends | Adapter B sends | Expected matches |
| --- | --- | --- | --- |
| C1, C2 | 10 in C1 | 10 in C2 | 20 on a single cable |
| S1 | 100 | — | 100 on B |
| S2 | — | 100 | 100 on A |
| S3 | 100 | 100 | 100 on each |

The sender uses only standard DLC 8 markers `0x123` from A and `0x456` from B, plus read-only filter diagnostics on A during filter tests. Calibration tags are `A1000000` and `B2000000`. Each marker ends with a big-endian sequence starting at zero. Active streams send once per nominal 100 ms tick, with a one-second drain after each case. Scheduling can stretch on a busy PC. S3 submits the pair back-to-back. The app never bridges ports, replays vehicle logs, changes settings or sends boot or reset commands.

## What the report means

- **PASS** means every submitted marker arrived once, in order, at the opposite port with the expected ID, flags, length and payload. Filter runs also require matching ingress counts and stable firmware health. Simulation exercises the same checks against a software model.
- **FAIL** identifies an observed discrepancy such as duplicate, out-of-order or invalid data, a reported CAN error, a reset or a new filter error. Injected simulation faults also fail. A failure does not by itself identify the faulty component.
- **INCONCLUSIVE** means the test stopped or lacked trustworthy evidence. Examples include missing USB receptions, unexpected traffic, missing diagnostics, unresolved channel mapping and cancellation. Three consecutive unconfirmed markers stop further transmissions. A failed or inconclusive case ends the sequence. Only started cases appear. Missing counters refer to submitted frames.

Before each filter case the app reads [health then state](phase4.md#measurement-rules), and reads state then health afterward. These version 1 services use ISO-TP request `0x2A1` and response `0x2A9`. An older or unresponsive filter cannot pass. The two state readings bracket the test markers, the first state flow-control frame and the second state request. Expected firmware RX deltas are 102, 102 and 202. Periodic `0x2A8` status and flagged TX echoes are counted separately.

**Startup verification** has its own verdict, elapsed time and expected settings. Power confirmations record operator actions. A successful startup alone does not pass a forwarding case. The build revision is a short identifier shared by debug and release builds of the same commit. Verify the installed image and hash independently.

Each run saves `index.html`, `result.json` and `frames.csv` under `$HOME\CANFilter-Private\bench\runs` in a unique UTC directory. A destination inside a Git checkout is rejected. The CSV records host submission and receive times relative to the start, A/B, stage, flags, DLC, ID and bytes. Keep the entire directory private. Adapter serial numbers and port names are omitted.

**Limits.** Host timestamps and [candleLight echoes](https://github.com/candle-usb/candleLight_fw#limitations) cannot establish on-wire completion or latency. Drivers can hide errors and drops. The app checks low-load forwarding and the counters it can observe. Use independent capture to check ACK, retries and capture loss before accepting a physical baseline. Hardware timing, controlled fault injection, storage and the remaining [V1–V6 procedures](phase4.md) still require separate validation.

## Command line

The same runner works without opening a window. Use the private interpreter from setup for hardware. Simulation scenarios are `pass`, `drop`, `duplicate`, `corrupt`, `reorder` and `error`.

```powershell
python -B tests/test_bench.py
python -B -m bench simulate
python -B -m bench simulate --scenario duplicate
& $py -B -m bench devices --backend slcan
& $py -B -m bench devices --backend gs_usb
```

The following are **separate live examples for different wiring**. Substitute verified assignments and execute only the command matching the isolated setup. For candleLight use `--backend gs_usb --a 0 --b 1` if those indices are correct.

```powershell
# Direct cable only, filter absent
& $py -B -m bench calibrate --backend slcan --a COM3 --b COM4 --isolated
```

```powershell
# Two separate buses, verified filter still OFF
$revision = Read-Host "First eight hex digits of the installed release commit"
& $py -B -m bench run --backend slcan --a COM3 --b COM4 --isolated --revision $revision --mask 0x0064
```

`run` requires an interactive terminal with input and output attached. Type `ON` only after both adapters open and the filter is powered. Type `OFF` only after verifying power removal. Ctrl+C requests a stop. It cannot confirm power-off. Simulation and direct-cable calibration skip both prompts.

Tests return exit code 0 for PASS, 1 for FAIL and 2 for INCONCLUSIVE or invalid arguments. A driver failure never starts a simulation. A rejected setup or unwritable destination can prevent report creation.
