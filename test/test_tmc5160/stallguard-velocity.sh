#!/usr/bin/env sh
set -eu

usage() {
  echo "usage: $0 <motor 1-4> [sgt-list] [direction -1|1] [velocity-rev-s]" >&2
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
sgt_list="${2:--64 -48 -32 -16 0 4 8 10 12 14 16 20 24 32}"
direction="${3:-1}"
speed="${4:-0.5}"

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
  -1|1)
    ;;
  *)
    usage
    exit 2
    ;;
esac

case "$speed" in
  ''|*[!0-9.]*)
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
hal_file="$tmp_dir/stallguard-velocity-$motor.hal"
motion_file="$tmp_dir/stallguard-velocity-$motor-motion.hal"
config_helper="./tmc5160-config"

cleanup() {
  "$config_helper" "$motor" disable >/dev/null 2>&1 || true
}

mkdir -p "$tmp_dir"
trap cleanup EXIT INT TERM

"$config_helper" "$motor" disable
# Stop here unless the socket holds a TMC5160 strapped for STEP/DIR.
"$config_helper" "$motor" status

{
  for sgt in $sgt_list; do
    printf 'loadusr -w %s %s set-sgt %s\n' "$config_helper" "$motor" "$sgt"
    printf 'loadusr -w sleep 0.25\n'
    i=1
    while [ "$i" -le 20 ]; do
      printf 'loadusr -w %s %s sg-result %s\n' "$config_helper" "$motor" "$sgt"
      printf 'loadusr -w sleep 0.03\n'
      i=$((i + 1))
    done
  done
} > "$motion_file"

velocity=$(awk -v dir="$direction" -v speed="$speed" \
  'BEGIN { printf "%.6f", dir * speed }')
maxvel=$(awk -v speed="$speed" \
  'BEGIN { printf "%.6f", speed < 0.1 ? 0.1 : speed }')

cat > "$hal_file" <<HAL
loadrt threads name1=base-thread period1=50000 name2=servo-thread period2=1000000
loadrt stepgen step_type=0 ctrl_type=v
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
setp stepgen.0.maxvel $maxvel
setp stepgen.0.maxaccel 2.0

# Q302 inverts GPIO27: low disables, high enables through the E-stop relay.
setp hal_pi_gpio.pin-$enable_pin-out 0

net motor-step stepgen.0.step => hal_pi_gpio.pin-$step_pin-out
net motor-dir stepgen.0.dir => hal_pi_gpio.pin-$dir_pin-out

loadusr -w $config_helper $motor enable
setp hal_pi_gpio.pin-$enable_pin-out 1
setp stepgen.0.enable true
setp stepgen.0.velocity-cmd $velocity
start

source $motion_file

setp stepgen.0.velocity-cmd 0
loadusr -w sleep 0.25
setp stepgen.0.enable false
setp hal_pi_gpio.pin-$enable_pin-out 0
loadusr -w $config_helper $motor disable
stop
unloadrt hal_pi_gpio
unloadrt stepgen
unloadrt threads
HAL

printf 'Motor %s constant-velocity StallGuard sweep\n' "$motor"
printf 'Direction: %s\n' "$direction"
printf 'Velocity: %s rev/s\n' "$speed"
printf 'SGT values: %s\n' "$sgt_list"
printf 'HAL config: %s\n' "$hal_file"
halrun -f "$hal_file"
