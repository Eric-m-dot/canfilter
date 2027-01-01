# Phase 4 | STM32F105 bench setup

**Status — software available. No physical measurements yet.** The first session checks whether the existing STM32F105RCT6 filter can pass numbered frames between two isolated CAN networks. Leave the vehicle, radar, other ECUs and comma device disconnected throughout. Use synthetic traffic. The later [validation procedures](phase4.md) cover measurements and controlled faults. Copy the [blank run sheet](bench-run-template.md) outside Git before recording anything.

For two CANable PRO V2.0 adapters, use the [Python bench app](bench-app.md) for calibration in step 2 and one continuous filter session from step 4.5 through power-off. Run its simulation before wiring. Keep the manual power, firmware and instrumentation checks below.

> **Stop before applying power.** The drawing and splice instructions in `board/resources/wiring.jpg` disagree about supply and ground. Neither the correct power pins nor the board operating limits have been verified here. Obtain a pinout and rated input range for the exact PCB revision and check them against the physical board. Treat the [RC board photo](../board/resources/board-rct6.jpg) only as an identification aid. Do not assume a pad marked VBAT is a supply input or a debugger voltage reference.

## Equipment for the first session

| Quantity | What to have | What to check before buying |
| --- | --- | --- |
| 1 | Existing filter with STM32F105RCT6, two CAN transceivers and a matching breakout harness | Photograph both faces and markings. Confirm the RC part, 256 KiB flash, 25 MHz external clock, connector keying and power documentation. The RB photo shows another variant. |
| 1 | Regulated, adjustable, current-limited DC bench supply with output switch and current display | Must cover the **verified module input** and startup demand. Use insulated fused leads sized for the harness and load. Set limits from the board documentation. No vehicle battery or guessed supply setting. |
| 1 set | Digital multimeter, insulated clips, labelled leads, nonconductive support and eye protection | Need DC volts, resistance and continuity. Use resistance/continuity only with all power removed. |
| 2 channels | Active high-speed USB-CAN interface with classic CAN 2.0A/B at 500 kbit/s, TX/RX logging and error reporting | One dual-channel unit or two independent single-channel units. Prefer isolated channels. A [PCAN-USB Pro FD](https://www.peak-system.com/products/hardware/external-pc-interfaces/pcan-usb-pro-fd/?L=1&Y=1) is an example. Use **classic** mode. Check connector power options, termination, channel timing and driver support. |
| 2 sets | Short twisted pairs, signal-reference leads and breakouts matching the adapters and board | Each segment gets two 120 Ω ends **in total**. Have up to four removable terminators available. Count any built into the filter, cable or adapter. |
| 1 | PC with drivers, two-channel CAN monitor and sender, Python 3, Git and the [build tools](development.md#reproducing-the-checks) | Need selectable channels, incremental data or an explicit send list, TX confirmation, capture export and loss counters. For diagnostics add a tested ISO-TP client. Prove software support before buying an interface. |
| 1 if programming or verifying via SWD | STM32-compatible probe, matching breakout and STM32CubeProgrammer | Example [STLINK-V3MINIE, UM2910 p. 11](https://www.st.com/resource/en/user_manual/um2910-stlinkv3minie-debuggerprogrammer-tiny-probe-for-stm32-microcontrollers-stmicroelectronics.pdf#page=11). Verify probe voltage compatibility, target voltage sense, GND, SWDIO, SWCLK and NRST individually. A USB-to-serial cable cannot substitute for SWD. |

**Borrow or rent later.** For [timing and fault tests](phase4.md) use a deep-memory oscilloscope or mixed-signal recorder with at least four synchronous channels, CAN decode, two suitable differential CAN probes and logic probes for reset and markers. Plan extra synchronized channels for supply rails, flash markers and internal timing. A practical starting point for CAN decode is 10 MS/s per active channel or better with enough memory for the entire reboot. Check actual resolution and probe ratings. Faster internal events need separate qualification.

For interruption tests, use a matching expendable STM32F105 board, verified recovery probe, triggered DC power switch with a defined off interval, independent rail capture and a fixture capable of bounded CAN faults. Add an active acknowledgement peer per segment for continuous traffic during reset, or a verified one-shot sender and error recorder. Use a qualified chamber and temperature probe only for documented environmental limits. No hardware changes to the filter are part of this plan.

## First session

### 1. Prepare the record and images

From the `canfilter` root in PowerShell, check that `git status -sb` shows `development`. Create one private folder per run. Keep logs, completed worksheets, photos, dumps and backups there, outside the checkout. Stop if this destination is within any Git worktree. The blank template in the checkout must stay blank. Do not put real traffic in `tests/fixtures`.

```powershell
$run = Join-Path $HOME ("CANFilter-Private\bench\" + (Get-Date -Format "yyyyMMdd-HHmmss"))
New-Item -ItemType Directory -Path $run -ErrorAction Stop
Copy-Item -LiteralPath docs/bench-run-template.md -Destination (Join-Path $run "run.md")
git rev-parse HEAD
python tests/run.py
make -B -C board -j4 BUILD_DIR=build/phase4-release
make -B -C board -j4 DEBUG=1 BUILD_DIR=build/phase4-debug
python tests/check_images.py board/build/phase4-release board/build/phase4-debug
Get-FileHash -Algorithm SHA256 -Path board/build/phase4-release/BootStub.bin,board/build/phase4-release/CanFilter.bin.signed
```

Run one command at a time and stop on any error. Record the commit, any local source changes and the hashes. Use a shell with GNU Make, Arm GNU tools, a native C11 compiler and the project's Python dependencies available. These checks run without a connected device. The new output directories avoid stale default binaries. Use **release** for measurements. Debug omits the hardware watchdog.

### 2. Check the two adapters before introducing the filter

1. With power removed, temporarily connect the two adapter channels to **one** short, correctly terminated calibration link. Leave the filter out. Follow the adapter manuals for signal ground and disable auxiliary power outputs.
2. Select active classic CAN, 500 kbit/s on each. Disable CAN FD, silent mode, loopback, bridging, automatic responses and previous cyclic sends. The active [firmware settings](../board/Core/Src/main.c) use 36 MHz / (9 × 8) = 500 kbit/s, sample point 87.5%, SJW 1 time quantum. Use compatible bit timing.
3. Start logging on both channels. Send ten standard `0x123` frames from A and ten `0x456` frames from B, one sender at a time. Verify ten opposite-channel receptions each, no error frames and no drops. Identify local TX echoes. Record whether TX timestamps represent submission or actual transmission. Check clock offset and drift with a common recorded signal before and after timing runs.
4. Stop sending, power down, disconnect the calibration link and clear queued transmissions. Leave the channels on **separate networks** for every filter test. Label both cables.

### 3. Map the unpowered filter and terminate both networks

```text
    A   vehicle simulator       filter board        radar simulator   B
  [120]==== CAN H/L ==== [120] CAN1 | CAN2 [120] ==== CAN H/L ==== [120]
          network A          bus 0  | bus 1           network B
```

Each `[120]` represents an endpoint termination, including any internal one. The vertical line separates two buses. It makes no claim about galvanic isolation. The drawing omits power and signal reference wiring.

1. Remove DC, USB, SWD and other possible sources of power. Verify zero voltage. Check board ground against a known ground point and verify the supply path, harness polarity, connector face and rating using independent documentation for this revision. If anything disagrees or appears shorted, **stop**.
2. Measure resistance H-to-L on each bare filter port and each adapter separately. Identify any existing termination. Connect A high to C1H, A low to C1L, B high to C2H and B low to C2L **only after confirming those labels**. Connect the specified signal reference on each segment. Never join the two CAN pairs.
3. With everything still unpowered, measure H-to-L on each assembled bus. Two conventional 120 Ω ends in parallel read about 60 Ω. About 120 Ω suggests a missing end and about 40 Ω suggests a third. Resolve unexpected readings against the circuit before proceeding. Both peers must actively acknowledge frames. [Kvaser termination checks](https://kvaser.com/developer-blog/how-to-test-your-can-termination-works-correctly/) and [ACK requirements](https://kvaser.com/knowledge-base/get-error-frames/)

### 4. Power up and establish firmware identity

1. Set and meter the documented module input voltage with the board disconnected. Switch the output off, set a documented current limit, fit the fuse and check polarity at the mating plug. Confirm that USB, CAN accessories and SWD cannot backfeed the filter. Avoid grounding a CAN line through a scope clip. Keep protective earth intact and use suitable differential probes. [Tektronix measurement guidance](https://download.tek.com/document/3AW_19134_2_MR_Letter.pdf)
2. Connect with power off. Start logging with both adapters active and no periodic senders. Enable the supply. Record startup and steady current, board input and identified regulated rail. **Switch off immediately** for unexpected heat, odor, current limiting, abnormal rails or repeated resets. Correct the cause before trying again.
3. Verify device identity, installed bootstub and application. Use SWD readback only where permitted. Preserve a recoverable backup of the installed flash, settings and relevant option-byte values before any programming. If protected, unknown or irreplaceable, stop before writing. Do not unlock read protection, mass erase or follow the README's historical blank-board steps.
4. If already provisioned, compare with the recorded build. For a verified, writable **test** unit needing provisioning, use a reviewed, compatible flash procedure. Confirm `BootStub.bin` at `0x08000000` and `CanFilter.bin.signed` at `0x08004000`. Check the erase preview excludes both [settings pages](phase2.md#storage-format) from `0x0803F000` through `0x0803FFFF`, verify both images and disconnect the debugger with power off. Stop if the loader, key, address range or rollback plan is uncertain. The build uses the development signing key.
5. Start a fresh standalone boot with the filter supply initially off. For the [bench app](bench-app.md#first-physical-session), enter the installed build revision and expected mask. Wait until the app has opened both adapters and prompted for power before enabling the verified supply. Use its startup checks or a [validated diagnostic client](phase4.md#measurement-rules) to record state and health. Check that state bytes 4–7 match the first eight hexadecimal digits of the build commit. Blank storage should select normal mode (1) and mask `0x0064`. A previously configured board can legitimately differ. Observe 130 seconds with no ordinary traffic. Check uptime advances, the intended mode and mask are active, and no new errors or unplanned resets occur. Diagnostics can trigger periodic status. Keep both adapters active through power-off. If identity or health cannot be confirmed, the app blocks the forwarding checks. Investigate before trying again.

### 5. Prove forwarding at low load

Run each row separately. Start both captures first. Use standard data frames with DLC 8. Encode a four-byte stream tag followed by an unsigned four-byte big-endian counter from 0 to 99. Send one frame per active source every 100 ms for ten seconds. Wait one second for the last frame to drain, then save both traces.

| Run | A sends | B sends | Required opposite-port receptions |
| --- | --- | --- | --- |
| S1 | `0x123`, tag `A1 00 00 01` | None | 100 on B |
| S2 | None | `0x456`, tag `B2 00 00 02` | 100 on A |
| S3 | `0x123`, tag `A1 00 00 03` | `0x456`, tag `B2 00 00 03` | 100 on B and 100 on A |

For example, the first two S1 payloads are `A1 00 00 01 00 00 00 00` and `A1 00 00 01 00 00 00 01`. The sender must increment the last four bytes. A single repeated payload cannot prove ordering.

**Pass each row** only if all scheduled frames were transmitted successfully and each appears exactly once, in sequence, with the correct identifier, flags, DLC and bytes on the opposite bus. Require zero new CAN errors, overflows, unplanned resets or capture loss. Exclude local echoes and account separately for diagnostics and generated status. Missing source evidence or a recorder overrun makes the run inconclusive. A missing confirmed frame with complete capture fails the run.

### 6. Close the session

Read final counters, stop sending and let queues drain. Keep both active adapters connected while disabling filter power. Confirm rails have discharged before confirming power-off in the app. Wait for both adapters to close before moving leads. Follow this order even if the session fails or is cancelled. Save the traces and the completed worksheet privately. For failures, preserve the first unexpected sequence and both surrounding traces. Repeat calibration and check channel mapping, ACK mode and termination before escalating load. Only proceed to [Phase 4 validation](phase4.md) once the baseline is repeatable and the applicable prerequisites are met. No part of this procedure establishes suitability for vehicle use.
