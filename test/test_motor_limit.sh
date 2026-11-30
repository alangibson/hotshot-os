#!/usr/bin/env bash
# Sample NC motor limit inputs on the spi0.6 MCP23S17, ten seconds per switch.
set -euo pipefail

usage() {
    echo "usage: $0 [limit 0-4] (0 or omitted: test all four in sequence)" >&2
}

limit="${1:-0}"
if (( $# > 1 )); then
    usage
    exit 2
fi
case "${limit}" in
    0) limits=(1 2 3 4) ;;
    1|2|3|4) limits=("${limit}") ;;
    *) usage; exit 2 ;;
esac

command -v gpioget >/dev/null || {
    echo "gpioget is required (install the gpiod package; libgpiod 2.x)." >&2
    exit 1
}

# GPIO chip numbers can change; identify the chip by its SPI parent device.
gpiochip=""
for chip in /dev/gpiochip*; do
    [[ -e "${chip}" && ! -L "${chip}" ]] || continue
    major_minor=$(stat -c '%t:%T' "${chip}")
    major=$((16#${major_minor%:*}))
    minor=$((16#${major_minor#*:}))
    sys_path=$(readlink -f "/sys/dev/char/${major}:${minor}" || true)
    if [[ "${sys_path}" == *"/spi0.6/gpiochip"* ]]; then
        gpiochip="${chip}"
        break
    fi
done
if [[ -z "${gpiochip}" ]]; then
    echo "MCP23S17 GPIO chip for spi0.6 not found; check the overlay and kernel driver." >&2
    exit 1
fi

for limit in "${limits[@]}"; do
    # Board switches 1-4 map to GPB4-GPB7, offsets 12-15 (not BCM GPIOs).
    offset=$((limit + 11))
    printf '\nLimit %d: %s GPB%d (offset %d), sampling for 10 seconds\n' \
        "${limit}" "${gpiochip}" "$((limit + 3))" "${offset}"
    for ((sample = 1; sample <= 10; sample++)); do
        state=$(gpioget --chip "${gpiochip}" --numeric "${offset}")
        case "${state}" in
            0) description="not triggered; NC loop healthy" ;;
            1) description="triggered or loop open/unplugged" ;;
            *) echo "Invalid GPIO value for limit ${limit}: ${state}" >&2; exit 1 ;;
        esac
        printf 'Limit %d [%02d/10]: %s — %s\n' "${limit}" "${sample}" "${state}" "${description}"
        sleep 1
    done
done
