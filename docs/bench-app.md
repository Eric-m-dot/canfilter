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
2. **Separate the networks.** Wait for the app to release both ports. Remove power before rewiring. Complete the mapping, termination, power, firmware identity and startup checks in [steps 3–4](bench.md#3-map-the-unpowered-filter-and-terminate-both-networks), including the 130-second observation. Keep a private [run sheet](bench-run-template.md). The app does not automate these checks.
3. **Test the filter.** A goes only to CAN1, B only to CAN2. Each segment has its own termination. Select **Filter test**, refresh and recheck the selected channels. Confirm again, then click **Test filter**. The app checks for unexpected traffic for 250 ms, queries the firmware and runs the [S1–S3 cases](bench.md#5-prove-forwarding-at-low-load). Allow roughly 35–45 seconds. Compare the reported revision, operating mode and feature mask with your recorded build and intended setup.
4. **Review the result.** Open the report, record the path privately and follow the [shutdown procedure](bench.md#6-close-the-session). **Stop** requests cancellation and waits for driver cleanup. A USB call can delay shutdown. Wait for completion before changing connections. After a fault, investigate the first affected counter and repeat calibration before increasing the load.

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

Before each filter case the app reads [health then state](phase4.md#measurement-rules), and reads state then health afterward. These version 1 services use ISO-TP request `0x2A1` and response `0x2A9`. Normal and passthrough modes are accepted. An older or unresponsive filter cannot pass. The two state readings bracket the test markers, the first state flow-control frame and the second state request. Expected firmware RX deltas are 102, 102 and 202. Periodic `0x2A8` status and flagged TX echoes are counted separately.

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
# Two separate buses through the verified filter
& $py -B -m bench run --backend slcan --a COM3 --b COM4 --isolated
```

Tests return exit code 0 for PASS, 1 for FAIL and 2 for INCONCLUSIVE or invalid arguments. A driver failure never starts a simulation. A rejected setup or unwritable destination can prevent report creation.
