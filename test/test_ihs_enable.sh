#!/usr/bin/env bash
# Enable IHS on BCM GPIO15 for twenty seconds, then disable it.
set -euo pipefail

cleanup() {
    echo "Disabling IHS: BCM GPIO15 (header pin 10) LOW"
    pinctrl set 15 op dl
    pinctrl get 15
}

trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

echo "Enabling IHS: BCM GPIO15 (header pin 10) HIGH"
pinctrl set 15 op dh
pinctrl get 15
echo "Holding IHS enabled for 20 seconds; K401 should be energized."
sleep 20
