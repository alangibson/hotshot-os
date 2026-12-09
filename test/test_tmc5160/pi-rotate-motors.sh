#!/usr/bin/env sh
set -eu

PI_HOST="${PI_HOST:-operator@raspberrypi.local}"
PI_DIR="${PI_DIR:-/tmp}"
SSH_OPTS="${SSH_OPTS:--F /dev/null}"
REMOTE_TEST="./rotate-motor.sh"
motor_arg="${1:-0}"
direction_arg="${2:-0}"

usage() {
  echo "usage: $0 [motor 0-4] [direction -1|0|1]" >&2
}

if [ "$#" -gt 2 ]; then
  usage
  exit 2
fi

case "$motor_arg" in
  0)
    motors="1 2 3 4"
    ;;
  1|2|3|4)
    motors="$motor_arg"
    ;;
  *)
    usage
    exit 2
    ;;
esac

case "$direction_arg" in
  -1|0|1)
    ;;
  *)
    usage
    exit 2
    ;;
esac

ssh $SSH_OPTS "$PI_HOST" "mkdir -p '$PI_DIR/test_tmc5160'"
rsync -az \
  -e "ssh $SSH_OPTS" \
  --exclude '.git' \
  --exclude '*.o' \
  --exclude '*.so' \
  --exclude '*.sym' \
  --exclude '*.tmp' \
  --exclude '*.ver' \
  --exclude 'tmc5160-config' \
  --exclude 'tmp' \
  ./ "$PI_HOST:$PI_DIR/test_tmc5160/"

ssh $SSH_OPTS "$PI_HOST" "
  set -eu
  mkdir -p '$PI_DIR/test_tmc5160'
  cd '$PI_DIR/test_tmc5160'
  make test.rotate-motor
  rc=0
  for motor in $motors; do
    printf '\\n===== MOTOR %s DIRECTION %s =====\\n' \"\$motor\" '$direction_arg'
    '$REMOTE_TEST' \"\$motor\" '$direction_arg' || rc=1
  done
  exit \"\$rc\"
"
