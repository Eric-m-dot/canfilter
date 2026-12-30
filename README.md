# canfilter

This development branch targets the existing STM32F105 Toyota TSS-P radar gateway. The original firmware is preserved on `master` at `5a19bfb`.

**Bench development only.** Neither the new behavior nor compatibility with any vehicle or external controller has been established. The original targets were selected Camry and C-HR models without a separate DSU. The original author reported braking limitations on LE/SE vehicles.

See the [development roadmap and test results](docs/development.md) for build instructions, tests, changes to the CAN interface and remaining checks. The [Phase 3 replay guide](docs/phase3.md) includes offline examples for candump and CSV captures. The [bench record](docs/bench.md) is reserved for physical measurements.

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
Please check pictures in board/resources. The radar has 2 can buses, CAN2 (not the bus between radar and camera) is what we are going to intercept.
The CAN1 on filter board should be connected to CAN gateway(the car), CAN2 to be connected to radar CAN2.
Double check the wiring, especially GND and 12V pins, or you will fry your radar!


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
The bootloader supports upgradeing over CAN bus. You can upgrade the FW with your C2/C3. You will have to stop pandad.py and boardd first.
Turn on the car into accessory mode, so that the intercepter is powered on with rader. use enter_canloader.py script to load new FW.
The board supports auto FW upgrading. If commaai accepts this, this function can be added to stock OP, to re-flash the FW on-demand.

## Feature switches

- `LOCKSPEED` applies the firmware's low-speed lockout logic. Signal units and threshold behavior require bench checks.
- `FAKELEAD` enables simulated lead indications. It is disabled by default. Synthetic indications can misrepresent the actual driving environment.
- `PASSTHRU` stops normal ACC changes and unsolicited status reports. Explicit diagnostics remain available.
- `MIRRORMSG` copies valid radar ACC frames for logging when transmit capacity permits.
- `DISTANCEREQ` passes the radar's distance request into translated ACC messages.

## License
Code in this repository is released under the MIT license.

USING ANYTHING FROM THIS REPOSITY IS AT YOUR OWN RISK!


