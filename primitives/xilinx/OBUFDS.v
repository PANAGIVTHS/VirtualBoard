// vboard simulation stand-in (behavioural, not the vendor model). See primitives/README.md.
module OBUFDS #(parameter CAPACITANCE = "DONT_CARE", parameter IOSTANDARD = "DEFAULT", parameter SLEW = "SLOW")
  (output O, output OB, input I);
  assign O = I;
  assign OB = ~I;
endmodule
