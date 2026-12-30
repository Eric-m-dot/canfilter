# STM32F105 bench record

**No measurements yet.** Use an isolated bench with independent time capture on both CAN interfaces. Keep logs and timestamps together with the exact firmware commit, clock configuration, target marking, supply, temperature, bootstub version, feature mask and test fixture. The [development log](development.md) contains the separate calculations and simulated checks.

| Check | What to record | Measured result |
| --- | --- | --- |
| Release watchdog expiry | LSI frequency, final refresh to reset edge, RCC flags, range across trials | Pending |
| Recovery | Reset edge to first correct forwarding in each direction, including boot verification | Pending |
| Total interruption | Last correct frame before reset to first after recovery, losses, duplicates and ordering | Pending |
| Repeated resets | Retained count, fault mode, loader threshold and clean-run recovery | Pending |
| Peak CAN traffic | Maximum loop time, interrupt latency, refresh gap, mailbox delay, error and overflow counts | Pending |
| Combined faults | Stop TIM6 while a controller is offline. Recover the controller after the heartbeat expires and record the final reload, watchdog blockers, reset and resumption of traffic. Repeat with delayed main-loop service. | Pending |
| Controller faults | Silent bus, bus-off, stalled mailbox, stopped RX processing, recovery and any reset loops | Pending |
| Configuration | Program and readback timing, watchdog margin, FIFO overrun and rejection once ordinary traffic begins | Pending |
| Page erase and watchdog | Measure each 2 KiB erase, longest complete checkpoint gap, pending interrupts, flash stall and time to the next reload during full rollover. Repeat at temperature and voltage limits. | Pending |
| Migration and rollover | Use a disposable fixture with a recoverable backup. Capture both raw pages after migration, simultaneous full pages, sequence wrap and mirror repair. Confirm the newest verified copy survives. | Pending |
| Bootstub compatibility | Verify old and new loader/application combinations that support the same settings format. Verify an application-only update preserves both pages. Record the exact loader revision and container size. | Pending |
| Interrupted saves | Power and watchdog interruptions during each erase, program and commit stage, including the gap between copies. Compare prior settings, loaded result and effective mode after reboot. | Pending |
| Hybrid and initialization | Confirm the vehicle variant independently. Verify both supported lengths, checksum failures, cold and warm power sequencing, lockout transitions and unchanged factory initialization payloads. | Pending |
| ACC cancellation | Observe both directions with independent timestamps. Check the next factory ACC after repeated cancels, stale translations, competing direct commands and mailbox congestion. | Pending |
| Factory communication | Compare captured radar and pre-collision traffic with input, byte order, cadence and delivery under load. Check external controller coexistence, missing inputs and mode changes. | Pending |

For comparisons with [offline replay](phase3.md), keep separate ingress and egress records on a common clock. Identify the source of each frame, controller revision, capture loss and clock offset. Compare on-wire ordering and timing separately from host submission order.

Keep the 100 ms setting provisional until measured worst-case delays and recovery behavior are understood. Record discrepancies and unresolved failures before considering any other use.
