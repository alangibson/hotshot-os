#!/usr/bin/env sh

# Run from this directory to test motor 1-4 using LinuxCNC stepgen
# and Raspberry Pi GPIO. Rotate one revolution clockwise (1), counterclockwise
# (-1), or clockwise then back to the starting position (0, the default),
# sampling TMC5160 StallGuard after each full-step command. Generate HAL files
# in tmp, run them with halrun, and disable the motor during cleanup.

set -eu

usage() {
  echo "usage: $0 <motor 1-4> [direction -1|0|1]" >&2
}

gpio_mask() {
  gpio="$1"
  if [ "$gpio" -lt 2 ]; then
    echo "GPIO$gpio is not supported by hal_pi_gpio masks" >&2
    exit 2
  fi
  echo $((1 << (gpio - 2)))
}

hex() {
  printf '0x%x' "$1"
}

motor="${1:-}"
direction="${2:-0}"
if [ "$#" -lt 1 ] || [ "$#" -gt 2 ]; then
  usage
  exit 2
fi

case "$motor" in
  1)
    step_gpio=17
    dir_gpio=18
    step_pin=11
    dir_pin=12
    ;;
  2)
    step_gpio=24
    dir_gpio=25
    step_pin=18
    dir_pin=22
    ;;
  3)
    step_gpio=4
    dir_gpio=5
    step_pin=07
    dir_pin=29
    ;;
  4)
    step_gpio=6
    dir_gpio=13
    step_pin=31
    dir_pin=33
    ;;
  *)
    usage
    exit 2
    ;;
esac

case "$direction" in
  -1)
    motion='ccw'
    ;;
  0)
    motion='both'
    ;;
  1)
    motion='cw'
    ;;
  *)
    usage
    exit 2
    ;;
esac

enable_gpio=27
enable_pin=13
all_gpio_mask=$((0x03ffffff))
dir_mask=$(($(gpio_mask "$step_gpio") | $(gpio_mask "$dir_gpio") | $(gpio_mask "$enable_gpio")))
exclude_mask=$((all_gpio_mask & ~dir_mask))
tmp_dir="tmp"
hal_file="$tmp_dir/rotate-motor-$motor.hal"
config_helper="./tmc5160-config"
motion_file="$tmp_dir/rotate-motor-$motor-motion.hal"
full_steps_per_rev=200
sg_sample_delay=0.05

cleanup() {
  "$config_helper" "$motor" disable >/dev/null 2>&1 || true
}

mkdir -p "$tmp_dir"
trap cleanup EXIT INT TERM

"$config_helper" "$motor" disable
# Stop here unless the socket holds a TMC5160 strapped for STEP/DIR.
"$config_helper" "$motor" status

position_for_full_step() {
  full_step="$1"
  awk -v step="$full_step" -v steps="$full_steps_per_rev" \
    'BEGIN { printf "%.6f", step / steps }'
}

append_sg_sample() {
  sample_direction="$1"
  full_step="$2"
  target="$3"

  cat >> "$motion_file" <<HAL
setp stepgen.0.position-cmd $target
loadusr -w sleep $sg_sample_delay
loadusr -w $config_helper $motor sg-result
HAL
}

append_cw_revolution() {
  step=1
  while [ "$step" -le "$full_steps_per_rev" ]; do
    append_sg_sample cw "$step" "$(position_for_full_step "$step")"
    step=$((step + 1))
  done
}

append_ccw_revolution() {
  step=1
  while [ "$step" -le "$full_steps_per_rev" ]; do
    append_sg_sample ccw "$step" "$(position_for_full_step "-$step")"
    step=$((step + 1))
  done
}

append_return_to_zero_revolution() {
  step=1
  while [ "$step" -le "$full_steps_per_rev" ]; do
    remaining=$((full_steps_per_rev - step))
    append_sg_sample ccw "$step" "$(position_for_full_step "$remaining")"
    step=$((step + 1))
  done
}

printf 'setp stepgen.0.position-cmd 0\n' > "$motion_file"

case "$motion" in
  cw)
    append_cw_revolution
    ;;
  ccw)
    append_ccw_revolution
    ;;
  both)
    append_cw_revolution
    append_return_to_zero_revolution
    ;;
esac

cat > "$hal_file" <<HAL
loadrt threads name1=base-thread period1=50000 name2=servo-thread period2=1000000
loadrt stepgen step_type=0 ctrl_type=p
loadrt hal_pi_gpio dir=$(hex "$dir_mask") exclude=$(hex "$exclude_mask")

addf stepgen.make-pulses base-thread
addf hal_pi_gpio.write base-thread
addf stepgen.capture-position servo-thread
addf stepgen.update-freq servo-thread

setp stepgen.0.steplen 5000
setp stepgen.0.stepspace 5000
setp stepgen.0.dirsetup 20000
setp stepgen.0.dirhold 20000
setp stepgen.0.position-scale 3200
setp stepgen.0.maxvel 0.5
setp stepgen.0.maxaccel 2.0

# Q302 inverts GPIO27: low disables, high enables through the E-stop relay.
setp hal_pi_gpio.pin-$enable_pin-out 0

net motor-step stepgen.0.step => hal_pi_gpio.pin-$step_pin-out
net motor-dir stepgen.0.dir => hal_pi_gpio.pin-$dir_pin-out

loadusr -w $config_helper $motor enable
setp hal_pi_gpio.pin-$enable_pin-out 1
setp stepgen.0.enable true
setp stepgen.0.position-cmd 0
start

source $motion_file

setp stepgen.0.enable false
setp hal_pi_gpio.pin-$enable_pin-out 0
loadusr -w $config_helper $motor disable
stop
unloadrt hal_pi_gpio
unloadrt stepgen
unloadrt threads
HAL

printf 'Motor %s: STEP GPIO%s, DIR GPIO%s, enable GPIO%s\n' \
  "$motor" "$step_gpio" "$dir_gpio" "$enable_gpio"
printf 'Direction: %s\n' "$direction"
printf 'HAL config: %s\n' "$hal_file"
halrun -f "$hal_file"
