#include "Vtb.h"
#include "verilated.h"
#include <cstdio>
#include <random>
int main() {
  VerilatedContext ctx; Vtb t(&ctx); std::mt19937 rng(42);
  long bad = 0, n = 200000;
  for (long i = 0; i < n; ++i) {
    t.aa = rng() & 0x3fff; t.ab = rng() & 0x3fff;
    if ((rng() & 7) == 0) { t.aa &= 0x7f; t.ab &= 0x7f; }  // dense region, read back what was written
    // No same-word access from both ports in one cycle: Xilinx defines that as a collision with
    // undefined read data, so the two models may legitimately differ there.
    if ((t.aa >> 5) == (t.ab >> 5)) t.ab ^= 0x2000;
    t.da = rng(); t.db = rng(); t.pa = rng() & 3; t.pb = rng() & 3;
    t.wea = rng() & 3; t.web = rng() & 15; if (rng() & 1) { t.wea = 0; t.web = 0; }
    t.ena = (rng() & 7) != 0; t.enb = (rng() & 7) != 0;
    t.rra = (rng() & 31) == 0; t.rrb = (rng() & 31) == 0; t.rga = (rng() & 31) == 0; t.rgb = (rng() & 31) == 0;
    t.cea = rng() & 1; t.ceb = rng() & 1;
    t.clk = 0; t.eval(); t.clk = 1; t.eval();
    if (t.mismatch && bad++ < 3) printf("  mismatch at cycle %ld\n", i);
  }
  printf("%s: %ld cycles, %ld mismatching\n", bad ? "FAIL" : "ok", n, bad);
  return bad != 0;
}
