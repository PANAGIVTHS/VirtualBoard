// vboard simulation stand-in (behavioural, not the vendor model). See primitives/README.md.
module OBUF #(parameter CAPACITANCE = "DONT_CARE", parameter integer DRIVE = 12, parameter IOSTANDARD = "DEFAULT",
              parameter SLEW = "SLOW") (output O, input I);
  assign O = I;
endmodule
