# Standalone TMC2130 hardware tests

These tests use standard LinuxCNC `stepgen`, `hal_pi_gpio`, and `threads`,
plus the standalone `tmc2130-config.c` helper accessing Linux spidev. They do
not load or link the custom `hotshot` HAL driver.

For TMC5160 modules (the preferred driver) use
[`../test_tmc5160`](../test_tmc5160/README.md) instead.

Run all commands below from `hotshot-os/test/test_tmc2130/`. Building requires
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

The motor rotation test uses LinuxCNC `stepgen` and `hal_pi_gpio` to rotate a
selected motor one revolution in each direction:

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
PI_HOST=operator@raspberrypi.local \
PI_DIR=/home/operator/hotshot-os \
./pi-rotate-motors.sh
```

This script syncs this test directory, builds `test.rotate-motor` on the Pi, then runs
`./rotate-motor.sh` for motors 1, 2, 3, and 4. It also accepts optional
arguments: motor `0` means all motors, motor `1` through `4` runs only that
motor, and direction uses the same `-1`, `0`, `1` values.

The rotation test is a motion smoke test. It also prints TMC2130 `DRV_STATUS`
samples, but those samples are taken during short position moves and are not a
good StallGuard calibration source.

For StallGuard calibration, use the constant-velocity test:

```sh
make test.stallguard-velocity
./stallguard-velocity.sh 2 '8 9 10 11 12' 1
```

Arguments are motor number, a quoted SGT list, direction, and optional velocity
in revolutions per second. The default velocity is `0.5` rev/s. Real machine
speed is controlled by LinuxCNC, so use the optional velocity argument only to
characterize StallGuard behavior at a known test speed:

```sh
./stallguard-velocity.sh 2 '10' 1 0.75
```

The helper prints `tstep`, whether the sample is inside the StallGuard velocity
window, the configured SGT, `sg_result`, raw `drv_status`, raw TMC stall bit,
and standstill bit. `HOTSHOT_SGT`, `HOTSHOT_RUN_CURRENT`, and
`HOTSHOT_HOLD_CURRENT` may be set to override the helper defaults during tests.
Start with `SGT=10` and run current `16`, then calibrate per axis and machine
speed. Use `sg_result` with debounce for detection rather than relying only on
the raw TMC stall bit.

