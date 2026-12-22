#!/usr/bin/env bash
# Golden tests: run the example designs headless and compare against stored results.
#   tests/golden.sh <path-to-vboard> <repo-root> [--update]
# VBOARD_ARGS="--cxxrtl" runs the same checks on another backend (results must be identical).
# Optional: VBOARD_REF_PROJECT=<dir> also runs that project (e.g. the ZedBoard VGA reference design).
set -u
VBOARD=${1:?vboard binary}; ROOT=${2:?repo root}; UPDATE=${3:-}
EXTRA=(${VBOARD_ARGS:-})
vb() { local cmd=$1; shift; "$VBOARD" "$cmd" "$@" "${EXTRA[@]}"; }
GOLD="$ROOT/tests/golden"
OUT=$(mktemp -d); trap 'rm -rf "$OUT"' EXIT
fail=0

check_text() {  # name, expected file, actual output
    local name=$1 exp=$2 act=$3
    if [ "$UPDATE" = "--update" ]; then printf '%s\n' "$act" > "$exp"; echo "updated $name"; return; fi
    if [ "$act" == "$(cat "$exp")" ]; then echo "PASS $name"; else
        echo "FAIL $name"; diff <(cat "$exp") <(printf '%s\n' "$act") | sed 's/^/    /'; fail=1; fi
}
check_png() {   # name, expected png, actual png
    local name=$1 exp=$2 act=$3
    if [ "$UPDATE" = "--update" ]; then cp "$act" "$exp"; echo "updated $name"; return; fi
    if [ -f "$act" ] && cmp -s "$exp" "$act"; then echo "PASS $name"; else echo "FAIL $name ($act differs from $exp)"; fail=1; fi
}
filter() { grep -E '^(leds|7seg|uart|frame [0-9]+:)' | sed -E 's/  t=.*//'; }

# VGA test pattern (Basys 3): one frame, then the inverted picture with positive syncs
out=$(vb run "$ROOT/examples/vga_pattern" --headless --frames 1 --dump-frames "$OUT/vga" 2>&1) || { echo "$out"; fail=1; }
check_png vga_pattern "$GOLD/vga_pattern.png" "$OUT/vga/frame_0001.png"
out=$(vb run "$ROOT/examples/vga_pattern" --headless --frames 1 --set SW0=1 --set SW1=1 --dump-frames "$OUT/vga_inv" 2>&1) || { echo "$out"; fail=1; }
check_png vga_pattern_inverted "$GOLD/vga_pattern_inverted.png" "$OUT/vga_inv/frame_0001.png"

# LED counter + 7-segment (Nexys A7)
out=$(vb run "$ROOT/examples/led_counter" --headless --time-ms 10.5 \
      --set SW0=1 --set SW5=1 --set SW9=1 --set SW14=1 --set SW15=1 2>&1)
check_text led_counter "$GOLD/led_counter.txt" "$(printf '%s\n' "$out" | filter)"
# CPU_RESETN (active low) held until 5 ms: counter starts late
out=$(vb run "$ROOT/examples/led_counter" --headless --time-ms 10.5 --set CPU_RESETN=1 --at 5:CPU_RESETN=0 2>&1)
check_text led_counter_reset "$GOLD/led_counter_reset.txt" "$(printf '%s\n' "$out" | filter)"

# UART echo (Basys 3)
out=$(vb run "$ROOT/examples/uart_echo" --headless --time-ms 3 --uart-send 'abc!' 2>&1)
check_text uart_echo "$GOLD/uart_echo.txt" "$(printf '%s\n' "$out" | filter)"

# Optional reference project
if [ -n "${VBOARD_REF_PROJECT:-}" ]; then
    out=$(vb run "$VBOARD_REF_PROJECT" --headless --frames 3 --set SW0=1 --set SW1=1 --set SW3=1 \
          --set BTNC=1 --at 1:BTNC=0 --dump-frames "$OUT/ref" 2>&1)
    if [ -f "$OUT/ref/frame_0003.png" ]; then echo "PASS reference project ($VBOARD_REF_PROJECT)"; else
        echo "FAIL reference project"; printf '%s\n' "$out" | tail -5; fail=1; fi
fi
exit $fail
