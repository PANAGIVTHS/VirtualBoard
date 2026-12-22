#!/usr/bin/env bash
# Randomized equivalence check of primitives/xilinx/RAMB18E1.sv against the reference model:
# both run side by side under Verilator for 200k random cycles per configuration and every output
# is compared each cycle. Same-address accesses from both ports in one cycle are excluded (Xilinx
# defines those reads as undefined "collisions").
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
NEW=$HERE/../../primitives/xilinx/RAMB18E1.sv
WORK=$(mktemp -d); trap 'rm -rf "$WORK"' EXIT
cfgs=(
  "-GRWA=1 -GWWA=1 -GRWB=1 -GWWB=1"
  "-GRWA=2 -GWWA=2 -GRWB=4 -GWWB=4"
  "-GRWA=9 -GWWA=9 -GRWB=18 -GWWB=18"
  "-GRWA=18 -GWWA=18 -GRWB=18 -GWWB=18 -GREGA=1 -GREGB=1"
  "-GRWA=1 -GWWA=18 -GRWB=18 -GWWB=1"
  "-GRWA=18 -GWWA=18 -GRWB=9 -GWWB=9 -GWMA='\"READ_FIRST\"' -GWMB='\"NO_CHANGE\"'"
  "-GRWA=4 -GWWA=4 -GRWB=2 -GWWB=2 -GWMA='\"NO_CHANGE\"' -GWMB='\"READ_FIRST\"' -GREGA=1"
  "-GMODE='\"SDP\"' -GRWA=36 -GWWB=36 -GRWB=0 -GWWA=0"
  "-GMODE='\"SDP\"' -GRWA=36 -GWWB=36 -GRWB=0 -GWWA=0 -GREGA=1"
  "-GMODE='\"SDP\"' -GRWA=18 -GWWB=18 -GRWB=0 -GWWA=0"
  "-GMODE='\"SDP\"' -GRWA=1 -GWWB=36 -GRWB=0 -GWWA=0"
  "-GRWA=1 -GWWA=0 -GRWB=0 -GWWB=0"
  "-GRWA=18 -GWWA=18 -GRWB=18 -GWWB=0"
)
fail=0; k=0
for c in "${cfgs[@]}"; do
  k=$((k + 1))
  eval verilator --cc --exe --build -O2 -Wno-fatal -Wno-lint -Wno-style --x-initial 0 --x-assign 0 --top-module tb \
    $c "$HERE/tb.sv" "$HERE/RAMB18E1_reference.sv" "$NEW" "$HERE/main.cpp" --Mdir "$WORK/o$k" -o t > "$WORK/b$k.log" 2>&1 \
    || { echo "BUILD FAILED [$c]"; fail=1; continue; }
  r=$("$WORK/o$k/t" | tail -1)
  echo "[$c] $r"
  case "$r" in ok:*) ;; *) fail=1 ;; esac
done
exit $fail
