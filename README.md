# canfilter

This development branch targets the existing STM32F105 Toyota TSS-P radar gateway. The original firmware is preserved on `master` at `5a19bfb`.

**Bench development only.** Neither the new behavior nor compatibility with any vehicle or external controller has been established. The original targets were selected Camry and C-HR models without a separate DSU. The original author reported braking limitations on LE/SE vehicles.

See the [development roadmap and test results](docs/development.md) for build instructions and interface changes. The [Phase 3 replay guide](docs/phase3.md) includes offline examples. Start [Phase 4 bench testing](docs/bench.md) with the equipment list, power checks and first forwarding test. Physical results are pending.

The [Phase 4 Python app](docs/bench-app.md) automates two-CANable calibration, 130-second startup verification, numbered forwarding tests and private reports. Live filter sessions keep both adapters open until power-off is confirmed. Open [Start-Bench.cmd](Start-Bench.cmd) on Windows or run `python -B -m bench simulate` for an offline example. Live tests require an isolated bench.

[Optional Phase 5](docs/phase5.md) evaluates a separate custom STM32F105 board that would reconnect the two external CAN wires and disconnect both filter ports on loss of power or a detected fault. Review the [switching alternatives](docs/phase5-switching.md), [13 reliability requirements](docs/phase5.md#reliability-requirements) and [validation plan](docs/phase5-validation.md). The existing board has no such verified hardware bypass.

![Radar Interceptor](https://github.com/Smartype/canfilter/blob/master/board/resources/radar-interceptor.jpg?raw=true)

## Features

- Bidirectional classic CAN forwarding, including standard, extended, remote and zero-length frames.
- Software passthrough, fault handling and on-demand diagnostics. Local management and diagnostic requests remain reserved.
- Conditional ACC processing with age checks for external requests and vehicle inputs. Factory pre-collision frames pass through unchanged by the filtering logic.
- Persistent configuration on an isolated bench only. Read the [Phase 2 save conditions](docs/phase2.md#maintenance-and-recovery) before using the configuration utility.
- Existing signed container format with additional bounds checks in the Phase 2 bootstub. The original installation notes below describe the hardware and tooling. No hardware installation or upgrade was tested during development.

## Phase 2 settings compatibility

The first persistent save begins migration to two mirrored pages. Loading settings alone does not migrate them. Even an unconfirmed save can leave a valid new copy. **Older firmware cannot safely interpret the new format.** Preserve a separate legacy backup if rollback is needed. A full-chip erase destroys both copies. See [storage layout, recovery and update compatibility](docs/phase2.md).

## Wiring

**Do not use `board/resources/wiring.jpg` to connect power.** Its drawing and written splice instructions disagree about supply and ground. Verify the exact board revision, connector orientation, rated input, ground and polarity independently before energizing it. The legacy photos show more than one board.

On the isolated bench, CAN1 represents the vehicle gateway and CAN2 represents the radar's gateway-facing port. The separate radar-to-camera link is outside this setup. Use separate CAN peers with the vehicle, radar and driver assistance devices disconnected. Follow the [bench setup](docs/bench.md) before attempting any programming.


## Flashing

These original instructions are for initial installation on a blank board. A mass erase is destructive. Do not use it to migrate or preserve configuration.
The board comes with flash read out protection, you will need STM32 ST-LINK Utility to unlock it first. then you can make flash or make flash-bootloader.

1. To put the device to DEBUG mode, first connect NRST to GND, power it and then disconnect NRST.
2. Disable Read Out Protection in Target/Option Bytes.. in STM32 ST-LINK Utility
3. Erase chip
4. Flash

```sh
st-info --probe
st-flash write BootStub.bin  0x8000000
st-flash write CanFilter.bin.signed 0x8004000
```

## Upgrading

The [original upgrade notes](https://github.com/Smartype/canfilter#upgrading) describe a manually initiated firmware transfer and propose future host integration. The [CAN loader utility](scripts/enter_canloader.py) targets the filter's STM32. Updating sunnypilot is a separate operation. Review the [loader and settings compatibility limits](docs/phase2.md#update-boundaries) before any isolated bench work.

### If detection changes after a sunnypilot update

In sunnypilot 2026.003.000 the [Toyota interface](https://github.com/sunnypilot/sunnypilot/blob/8d2472d0a59297ace880facc6fd11d2d1eba6c78/opendbc_repo/opendbc/car/toyota/interface.py#L134-L182) checks for the mirror frame `0x2AA` on bus 0 during identification on supported no-DSU platforms. This firmware only sends that mirror in normal mode with mirroring enabled, valid radar ACC input and sufficient transmit capacity. A missing frame alone cannot establish that the filter lost its settings.

sunnypilot [clears the Alpha Longitudinal preference](https://github.com/sunnypilot/sunnypilot/blob/8d2472d0a59297ace880facc6fd11d2d1eba6c78/openpilot/selfdrive/selfdrived/selfdrived.py#L125-L127) when the feature is unavailable. This can also happen during a drive without a filter. The [software updater](https://github.com/sunnypilot/sunnypilot/blob/8d2472d0a59297ace880facc6fd11d2d1eba6c78/openpilot/system/updated/updated.py#L373-L386) can replace local edits to its checkout and dependencies. Avoid relying on local patches or automatic re-enablement. The [comma 4 interface](https://github.com/sunnypilot/sunnypilot/blob/8d2472d0a59297ace880facc6fd11d2d1eba6c78/openpilot/selfdrive/ui/mici/layouts/settings/developer.py#L20-L26) warns that Alpha Longitudinal may disable automatic emergency braking.

Compare startup logs, identified vehicle, software revision, filter detection and longitudinal availability before considering firmware changes. Check the filter's [boot and configuration diagnostics](docs/development.md#diagnostics) separately on an isolated bench. Keep real logs and derived captures outside Git. Only the synthetic examples in [the replay guide](docs/phase3.md) are intended for version control.

## Feature switches

- `LOCKSPEED` applies the firmware's low-speed lockout logic. Signal units and threshold behavior require bench checks.
- `FAKELEAD` enables simulated lead indications. It is disabled by default. Synthetic indications can misrepresent the actual driving environment.
- `PASSTHRU` stops normal ACC changes and unsolicited status reports. Explicit diagnostics remain available.
- `MIRRORMSG` copies valid radar ACC frames for logging when transmit capacity permits.
- `DISTANCEREQ` passes the radar's distance request into translated ACC messages.

## License
Code in this repository is released under the MIT license.

USING ANYTHING FROM THIS REPOSITY IS AT YOUR OWN RISK!


