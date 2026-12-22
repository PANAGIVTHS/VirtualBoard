// vboard simulation stand-in (behavioural, not the vendor model). See primitives/README.md.
module BUFR #(parameter BUFR_DIVIDE = "BYPASS", parameter SIM_DEVICE = "7SERIES") (output O, input CE, input CLR, input I);
  localparam integer DIV = (BUFR_DIVIDE == "BYPASS") ? 1 : (BUFR_DIVIDE == "2") ? 2 : (BUFR_DIVIDE == "3") ? 3 :
                           (BUFR_DIVIDE == "4") ? 4 : (BUFR_DIVIDE == "5") ? 5 : (BUFR_DIVIDE == "6") ? 6 :
                           (BUFR_DIVIDE == "7") ? 7 : (BUFR_DIVIDE == "8") ? 8 : 1;
  generate if (DIV == 1) begin : g_bypass
    assign O = I & CE;
  end else begin : g_div
    reg [3:0] cnt = 4'd0;
    reg q = 1'b0;
    always @(posedge I or posedge CLR)
      if (CLR) begin cnt <= 4'd0; q <= 1'b0; end
      else if (CE) begin
        if (cnt == DIV - 1) cnt <= 4'd0; else cnt <= cnt + 4'd1;
        q <= (cnt < DIV / 2) ? 1'b0 : 1'b1;
      end
    assign O = q;
  end endgenerate
endmodule
