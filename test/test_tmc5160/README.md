# Standalone TMC5160 hardware tests

The TMC5160 twin of [`../test_tmc2130`](../test_tmc2130/README.md). These
tests use standard LinuxCNC `stepgen`, `hal_pi_gpio`, and `threads`, plus the
standalone `tmc5160-config.c` helper accessing Linux spidev. They do not load
or link the custom `hotshot` HAL driver.

Use this directory for TMC5160 SilentStepStick modules (ADI / Watterott V1.5,
BIGTREETECH TMC5160T / TMC5160T Pro) and `../test_tmc2130` for TMC2130
modules. Each helper checks `IOIN.VERSION` and refuses the other chip.

Run all commands below from `hotshot-os/test/test_tmc5160/`. Building requires
a C compiler and Linux SPI headers; hardware execution requires LinuxCNC on
the Raspberry Pi and access to GPIO and `/dev/spidev0.2` through `spidev0.5`.
The tests physically move motors.

Shared enable is BCM GPIO27 (physical header pin 13): high enables and low
disables. Board transistor Q302 inverts this signal through the E-stop relay
to the active-low EN inputs of all four modules. Both motion tests keep GPIO27
low when disabled and high during motion; the E-stop relay must be closed.

The helper is built locally with `make`; generated binaries and `tmp/` HAL
files are ignored by Git. The `make test.*` targets build the helper and check
shell syntax without running hardware tests.

## Identity and status

```sh
make
./tmc5160-config 1 status
```

`status` prints `IOIN` (VERSION, SD_MODE, DRV_ENN), `GSTAT` (reset, drv_err,
uv_cp), `GLOBALSCALER` and the `DRV_STATUS` fault flags, including short to
ground (`s2ga`/`s2gb`) and short to supply (`s2vsa`/`s2vsb`). It exits non-zero
unless the socket holds a TMC5160 (`VERSION` 0x30) with `SD_MODE` = 1
(STEP/DIR). A module strapped for its internal motion controller ignores
STEP/DIR. Both motion scripts run `status` first and stop before moving if it
fails.

`enable` repeats that check, then writes the same configuration as the
`hotshot` driver: GCONF, SHORT_CONF `0x00010606`, DRV_CONF `0x00000400` (weak
gate drive, 4-clock break-before-make, 150 C), GLOBALSCALER, IHOLD_IRUN,
TPOWERDOWN, TCOOLTHRS, COOLCONF (SGT), CHOPCONF (16 microsteps, interpolation).

## Current

Currents are in mA RMS, like the driver's HAL pins, set by environment:

| Variable | Default | Notes |
| --- | --- | --- |
| `HOTSHOT_RUN_CURRENT_MA` | 800 | capped at the 2900 mA board limit |
| `HOTSHOT_HOLD_CURRENT_MA` | 400 | |
| `HOTSHOT_RSENSE_MOHM` | 75 | module sense resistor |
| `HOTSHOT_SGT` | 10 | StallGuard threshold, -64..63 |

The helper picks `GLOBALSCALER` and `IRUN`/`IHOLD` with the driver's math
(800 mA gives `GLOBALSCALER` 67, `IRUN` 31) and prints them on `enable`. Out
of range values are reported and replaced by the default.

```sh
HOTSHOT_RUN_CURRENT_MA=1500 HOTSHOT_HOLD_CURRENT_MA=700 ./rotate-motor.sh 1
```

## Rotation

The motor rotation test rotates a selected motor one revolution in each
direction:

```sh
make test.rotate-motor
./rotate-motor.sh 1
```

The first argument is the motor number, `1` through `4`. The optional second
argument is direction: `0` or omitted moves both directions, `1` moves CW only,
and `-1` moves CCW only. The test uses 200 full steps per revolution and 16
microsteps, so each commanded revolution is 3200 STEP pulses.

To run the rotation test for all four motors on the Raspberry Pi from this
desktop checkout:

```sh
PI_HOST=admin@raspberrypi.fritz.box \
PI_DIR=/home/admin/hotshot/hotshot-os/test \
./pi-rotate-motors.sh
```

This script syncs this test directory to `$PI_DIR/test_tmc5160`, builds
`test.rotate-motor` on the Pi, then runs `./rotate-motor.sh` for motors 1, 2,
3, and 4. Motor `0` means all motors, `1` through `4` runs only that motor,
and direction uses the same `-1`, `0`, `1` values.

The rotation test is a motion smoke test. Its `DRV_STATUS` samples are taken
during short position moves and are not a good StallGuard calibration source.

## StallGuard calibration

```sh
make test.stallguard-velocity
./stallguard-velocity.sh 2 '8 9 10 11 12' 1
./stallguard-velocity.sh 2 '10' 1 0.75
```

Arguments are motor number, a quoted SGT list, direction, and optional velocity
in revolutions per second (default `0.5`). Each sample prints `tstep`, whether
it is inside the StallGuard velocity window, SGT, `sg_result`, raw
`drv_status`, the stall, standstill and stealthChop bits and the fault flags.
StallGuard2 works in spreadCycle only; `stealth` must read 0. TMC2130 SGT
values need not carry over (different current, MOSFET bridge and motor), so
calibrate per axis and speed. Use `sg_result` with debounce for
detection rather than relying only on the raw stall bit.

## Motor numbering

| Test motor | STEP GPIO | DIR GPIO | SPI CE |
| --- | --- | --- | --- |
| 1 | GPIO17 | GPIO18 | CE2 |
| 2 | GPIO24 | GPIO25 | CE3 |
| 3 | GPIO4 | GPIO5 | CE4 |
| 4 | GPIO6 | GPIO13 | CE5 |
