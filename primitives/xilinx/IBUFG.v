// vboard simulation stand-in (behavioural, not the vendor model). See primitives/README.md.
module IBUFG #(
  parameter CAPACITANCE = "DONT_CARE",
  parameter IBUF_DELAY_VALUE = "0",
  parameter IBUF_LOW_PWR = "TRUE",
  parameter IFD_DELAY_VALUE = "AUTO",
  parameter IOSTANDARD = "DEFAULT"
) (output O, input I);
  assign O = I;
endmodule
