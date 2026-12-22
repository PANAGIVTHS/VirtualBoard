module tb #(parameter RWA = 18, WWA = 18, RWB = 18, WWB = 18, MODE = "TDP", WMA = "WRITE_FIRST", WMB = "WRITE_FIRST", REGA = 0, REGB = 0)
  (input clk, input [13:0] aa, ab, input [15:0] da, db, input [1:0] pa, pb, input [1:0] wea, input [3:0] web,
   input ena, enb, rra, rrb, rga, rgb, cea, ceb, output mismatch);
  wire [15:0] o_doa, o_dob, n_doa, n_dob; wire [1:0] o_pa, o_pb, n_pa, n_pb;
  `define P .RAM_MODE(MODE), .READ_WIDTH_A(RWA), .WRITE_WIDTH_A(WWA), .READ_WIDTH_B(RWB), .WRITE_WIDTH_B(WWB), \
    .WRITE_MODE_A(WMA), .WRITE_MODE_B(WMB), .DOA_REG(REGA), .DOB_REG(REGB), .INIT_00(256'h0123456789abcdef_fedcba9876543210_5555aaaa3333cccc_0f0f0f0ff0f0f0f0), \
    .INIT_3F(256'hdeadbeef), .INITP_00(256'h1b), .SRVAL_A(18'h2a5a5), .SRVAL_B(18'h15a5a), .INIT_A(18'h3), .INIT_B(18'h7)
  `define C .ADDRARDADDR(aa), .ADDRBWRADDR(ab), .CLKARDCLK(clk), .CLKBWRCLK(clk), .DIADI(da), .DIBDI(db), .DIPADIP(pa), .DIPBDIP(pb), \
    .ENARDEN(ena), .ENBWREN(enb), .REGCEAREGCE(cea), .REGCEB(ceb), .RSTRAMARSTRAM(rra), .RSTRAMB(rrb), .RSTREGARSTREG(rga), .RSTREGB(rgb), .WEA(wea), .WEBWE(web)
  RAMB18E1_OLD #(`P) o (`C, .DOADO(o_doa), .DOBDO(o_dob), .DOPADOP(o_pa), .DOPBDOP(o_pb));
  RAMB18E1     #(`P) n (`C, .DOADO(n_doa), .DOBDO(n_dob), .DOPADOP(n_pa), .DOPBDOP(n_pb));
  assign mismatch = {o_doa, o_dob, o_pa, o_pb} != {n_doa, n_dob, n_pa, n_pb};
endmodule
