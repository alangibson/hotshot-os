#!/usr/bin/env python3
"""Read the arc-voltage MCP3202 ADC from Raspberry Pi SPI0.

The board's arc-voltage input (J1301) is 0-20 V for a cutter's divided
(CNC-port) arc voltage. It survives +/-400 V DC but does not measure raw arc
voltage. Scaling, as in the hotshot driver (hotshot-driver PRD.md section 8):

    j1301_volts = (code / 4096) * vref * 4.7727 * board_gain
    arc_volts   = j1301_volts * divider_ratio

Use --divider-ratio 1 to read the J1301 voltage directly (EOL fixture).
Run --self-test anywhere (no hardware) to check the decode and scaling.
"""

from __future__ import annotations

import argparse
import sys
import time


SPI_BUS = 0
SPI_DEVICE = 0  # CE0
# Through the board's optocouplers the fastest correct clock is 532-900 kHz
# (hotshot-board SPICE arc_spi); the MCP3202 needs at least 10 kHz.
DEFAULT_SPEED_HZ = 250_000
MIN_SPEED_HZ = 10_000
MAX_SPEED_HZ = 900_000
SPI_MODE = 0
DEFAULT_VREF = 5.0
DEFAULT_DIVIDER_RATIO = 50.0
DEFAULT_BOARD_GAIN = 1.0
DEFAULT_SAMPLES = 20
DEFAULT_DISCARD = 5
BOARD_RATIO = 4.7727  # (470k + 470k + 10k + 100k) / 220k
FULL_SCALE = 4096.0
SAT_CODE = 4092
NEAR_ZERO_CODE = 2
PLAUSIBLE_MIN_VOLTS = 50.0
PLAUSIBLE_MAX_VOLTS = 250.0
COMMAND = [0x01, 0xA0, 0x00]  # start, single-ended, CH0, MSB first


class NullBitError(ValueError):
    pass


def decode_mcp3202(response: list[int], invert_miso: bool) -> int:
    """Return the 12-bit code from a 3-byte response, checking the null bit."""
    mask = 0xFF if invert_miso else 0x00
    b1 = response[1] ^ mask
    b2 = response[2] ^ mask
    if b1 & 0x10:
        raise NullBitError(f"null bit is 1 (response {format_bytes(response)})")
    return ((b1 & 0x0F) << 8) | b2


def code_to_j1301_volts(code: float, vref: float, board_gain: float) -> float:
    return (code / FULL_SCALE) * vref * BOARD_RATIO * board_gain


def format_bytes(response: list[int]) -> str:
    return ",".join(f"0x{byte:02x}" for byte in response)


def warnings_for(code: float, arc_volts: float, cutting: bool) -> list[str]:
    out = []
    if code >= SAT_CODE:
        out.append("SATURATED: more than about 20 V at J1301 (open-circuit voltage or a raw connection?)")
    elif code <= NEAR_ZERO_CODE:
        out.append("NEAR ZERO: expected at idle; during a cut it means reversed wiring, "
                   "an open input, a dead SPI/opto link or an unpowered isolated side")
    if cutting and code < SAT_CODE and not PLAUSIBLE_MIN_VOLTS <= arc_volts <= PLAUSIBLE_MAX_VOLTS:
        out.append(f"IMPLAUSIBLE: {arc_volts:.1f} V is outside {PLAUSIBLE_MIN_VOLTS:.0f}-"
                   f"{PLAUSIBLE_MAX_VOLTS:.0f} V; check --divider-ratio against the cutter")
    return out


def self_test() -> int:
    def frame(code: int) -> list[int]:
        # as received by the Pi: the board inverts MISO
        return [0xFF, ~(0xE0 | (code >> 8)) & 0xFF, ~code & 0xFF]

    failures = 0

    def check(cond: bool, what: str) -> None:
        nonlocal failures
        if not cond:
            failures += 1
            print(f"FAIL {what}")

    for code in (0, 1, 2048, 3433, 4095):
        check(decode_mcp3202(frame(code), True) == code, f"decode {code}")
    check(decode_mcp3202([0, 0x0A, 0xBC], False) == 0xABC, "decode not inverted")
    try:
        decode_mcp3202([0, 0x10, 0], False)
        check(False, "null bit 1 rejected")
    except NullBitError:
        pass
    # Dead link: MISO pulled high reads 0 with a valid null bit
    check(decode_mcp3202([0xFF, 0xFF, 0xFF], True) == 0, "dead link reads 0")
    # 2048 -> 2.5 V at CH0 -> 11.932 V at J1301
    check(abs(code_to_j1301_volts(2048, 5.0, 1.0) - 2.5 * BOARD_RATIO) < 1e-9, "scale 2048")
    # -20 V full scale -> code 3432
    check(int(20 / BOARD_RATIO / 5 * FULL_SCALE) == 3432, "full-scale code")
    check(warnings_for(4095, 0, False)[0].startswith("SATURATED"), "saturation warning")
    check(warnings_for(0, 0, False)[0].startswith("NEAR ZERO"), "near-zero warning")
    check(any(w.startswith("IMPLAUSIBLE") for w in warnings_for(1300, 375.0, True)), "range warning")
    check(warnings_for(1300, 120.0, True) == [], "no warning in range")
    print("self-test: all passed" if not failures else f"self-test: {failures} failure(s)")
    return 1 if failures else 0


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="Read the arc-voltage MCP3202 ADC (SPI0 CE0) and scale it to arc volts."
    )
    parser.add_argument("--bus", type=int, default=SPI_BUS)
    parser.add_argument("--device", type=int, default=SPI_DEVICE)
    parser.add_argument("--speed-hz", type=int, default=DEFAULT_SPEED_HZ)
    parser.add_argument("--vref", type=float, default=DEFAULT_VREF)
    parser.add_argument("--divider-ratio", type=float, default=DEFAULT_DIVIDER_RATIO,
                        help="cutter CNC-port divider ratio (50 for 50:1; 1 reads J1301 volts)")
    parser.add_argument("--board-gain", type=float, default=DEFAULT_BOARD_GAIN,
                        help="per-board gain from the EOL fixture")
    parser.add_argument("--cutting", action="store_true",
                        help="a cut is in progress: warn on implausible arc volts")
    parser.add_argument("-n", "--samples", type=int, default=DEFAULT_SAMPLES)
    parser.add_argument("--discard", type=int, default=DEFAULT_DISCARD)
    parser.add_argument("--interval", type=float, default=0.1)
    parser.add_argument("--debug-raw", action="store_true")
    parser.add_argument("--no-invert-miso", dest="invert_miso", action="store_false", default=True)
    parser.add_argument("--self-test", action="store_true",
                        help="check decode and scaling without hardware, then exit")
    return parser.parse_args()


def main() -> int:
    args = parse_args()
    if args.self_test:
        return self_test()
    if args.samples < 1:
        raise SystemExit("--samples must be at least 1")
    if not 0 <= args.discard < args.samples:
        raise SystemExit("--discard must be at least 0 and less than --samples")
    if args.vref <= 0 or args.divider_ratio <= 0 or args.board_gain <= 0:
        raise SystemExit("--vref, --divider-ratio and --board-gain must be greater than 0")
    if not MIN_SPEED_HZ <= args.speed_hz <= MAX_SPEED_HZ:
        raise SystemExit(f"--speed-hz must be {MIN_SPEED_HZ}-{MAX_SPEED_HZ} "
                         "(MCP3202 minimum; optocoupler path maximum)")

    try:
        import spidev
    except ImportError as exc:
        raise SystemExit("This script must run on a Raspberry Pi with spidev installed.") from exc

    spi = spidev.SpiDev()
    try:
        spi.open(args.bus, args.device)
        spi.max_speed_hz = args.speed_hz
        spi.mode = SPI_MODE
        spi.cshigh = False
        spi.no_cs = False

        accepted, null_errors = [], 0
        for index in range(args.samples):
            response = spi.xfer2(list(COMMAND))
            debug = f" spi_response={format_bytes(response)}" if args.debug_raw else ""
            try:
                code = decode_mcp3202(response, args.invert_miso)
            except NullBitError as exc:
                null_errors += 1
                print(f"sample={index} ERROR {exc}")
                code = None
            if code is not None:
                j1301 = code_to_j1301_volts(code, args.vref, args.board_gain)
                arc = j1301 * args.divider_ratio
                print(f"sample={index} raw={code} j1301_volts={j1301:.4f} arc_volts={arc:.2f}{debug}")
                if index >= args.discard:
                    accepted.append(code)
            if index != args.samples - 1:
                time.sleep(args.interval)

        if not accepted:
            print(f"no valid samples ({null_errors} null-bit errors)")
            return 1
        avg = sum(accepted) / len(accepted)
        j1301 = code_to_j1301_volts(avg, args.vref, args.board_gain)
        arc = j1301 * args.divider_ratio
        print(f"average samples={len(accepted)} discarded={args.discard} "
              f"null_bit_errors={null_errors} raw={avg:.2f} j1301_volts={j1301:.4f} "
              f"divider_ratio={args.divider_ratio:g} board_gain={args.board_gain:.5f} "
              f"arc_volts={arc:.2f}")
        for warning in warnings_for(avg, arc, args.cutting):
            print(f"WARNING {warning}")
        return 1 if null_errors else 0
    finally:
        spi.close()


if __name__ == "__main__":
    sys.exit(main())
