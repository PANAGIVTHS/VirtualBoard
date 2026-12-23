#!/usr/bin/env bash
# Run a project on the Verilator and the CXXRTL backend with the same inputs and compare every
# observable output (VGA frames byte for byte, LEDs, 7-segment, UART, other pins).
#   tests/compare_backends.sh <vboard> <project-dir> [run options...]
# Exit status: 0 identical, 1 different, 2 a backend failed. Prints timing for both.
set -u
VBOARD=$1; PROJ=$2; shift 2
OUT=$(mktemp -d); trap 'rm -rf "$OUT"' EXIT
filter() { grep -E '^(leds|7seg|uart|other pins|frame [0-9]+:)' | sed -E 's/  t=.*//'; }
timeout ${VBOARD_TIMEOUT:-900} "$VBOARD" run "$PROJ" --headless "$@" --dump-frames "$OUT/v" > "$OUT/v.txt" 2>&1; rv=$?
timeout ${VBOARD_TIMEOUT:-900} "$VBOARD" run "$PROJ" --headless --cxxrtl "$@" --dump-frames "$OUT/c" > "$OUT/c.txt" 2>&1; rc=$?
tv=$(grep -o "simulated .* real time" "$OUT/v.txt" | head -1); tc=$(grep -o "simulated .* real time" "$OUT/c.txt" | head -1)
name=$(basename "$PROJ")
if ! grep -q "^simulated" "$OUT/v.txt" || ! grep -q "^simulated" "$OUT/c.txt"; then
    echo "FAILED-RUN $name (verilator rc=$rv, cxxrtl rc=$rc)"
    grep -hE "error|ERROR|Assert" "$OUT/v.txt" "$OUT/c.txt" | head -4 | sed 's/^/    /'
    exit 2
fi
diffs=0
if ! diff <(filter < "$OUT/v.txt") <(filter < "$OUT/c.txt") > "$OUT/d.txt"; then diffs=1; fi
nf=0
for f in "$OUT"/v/*.png; do
    [ -e "$f" ] || continue
    nf=$((nf + 1))
    cmp -s "$f" "$OUT/c/$(basename "$f")" || { diffs=1; echo "    frame $(basename "$f") differs" >> "$OUT/d.txt"; }
done
if grep -q "falling back to the default Verilator backend" "$OUT/c.txt"; then
    why=$(grep -m1 "warning: --cxxrtl: " "$OUT/c.txt" | sed 's/.*warning: --cxxrtl: //')
    echo "FALLBACK $name (CXXRTL not used: $why)"
    exit 0
fi
if [ $diffs = 0 ]; then
    echo "IDENTICAL $name ($nf frames + text)  verilator: ${tv#simulated }  |  cxxrtl: ${tc#simulated }"
    exit 0
fi
echo "DIFFERENT $name  verilator: ${tv#simulated }  |  cxxrtl: ${tc#simulated }"
head -12 "$OUT/d.txt" | sed 's/^/    /'
exit 1
