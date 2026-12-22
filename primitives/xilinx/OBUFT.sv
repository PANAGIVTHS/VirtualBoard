// vboard simulation stand-in (behavioural, not the vendor model). See primitives/README.md.
module OBUFT #(parameter CAPACITANCE = "DONT_CARE", parameter integer DRIVE = 12, parameter IOSTANDARD = "DEFAULT",
               parameter SLEW = "SLOW") (output O, input I, input T);
  assign O = T ? 1'bz : I;
endmodule
