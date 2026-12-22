// vboard simulation stand-in (behavioural, not the vendor model). See primitives/README.md.
// Clock enable is sampled while the clock is low, so the output never glitches.
module BUFGCE #(
  parameter CE_TYPE = "SYNC",
  parameter [0:0] IS_CE_INVERTED = 1'b0,
  parameter [0:0] IS_I_INVERTED = 1'b0,
  parameter SIM_DEVICE = "7SERIES"
) (output O, input CE, input I);
  wire i = I ^ IS_I_INVERTED;
  reg ce_q = 1'b0;
  always @(negedge i) ce_q <= CE ^ IS_CE_INVERTED;
  assign O = i & ce_q;
endmodule
