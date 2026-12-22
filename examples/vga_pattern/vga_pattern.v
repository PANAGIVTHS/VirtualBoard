// 640x480@60 test pattern for the Basys 3: colour bars, a grey ramp and a white frame.
// The 25 MHz pixel rate comes from a clock enable on the 100 MHz board clock (no MMCM needed).
// SW0 inverts the picture, SW1 swaps the sync polarity (the monitor follows), btnC resets.
module vga_pattern (
    input            clk,
    input            btnC,
    input      [1:0] sw,
    output reg [3:0] vgaRed,
    output reg [3:0] vgaGreen,
    output reg [3:0] vgaBlue,
    output reg       Hsync,
    output reg       Vsync
);
    reg [1:0] div = 2'd0;
    reg [9:0] hc = 10'd0, vc = 10'd0;
    wire pix = div == 2'd3;

    always @(posedge clk) begin
        div <= div + 2'd1;
        if (btnC) begin
            hc <= 0;
            vc <= 0;
        end else if (pix) begin
            if (hc == 10'd799) begin
                hc <= 0;
                vc <= (vc == 10'd524) ? 10'd0 : vc + 10'd1;
            end else begin
                hc <= hc + 10'd1;
            end
        end
    end

    wire visible = hc < 10'd640 && vc < 10'd480;
    wire border  = hc == 10'd0 || hc == 10'd639 || vc == 10'd0 || vc == 10'd479;
    reg  [11:0] rgb;

    always @(*) begin
        if (border) rgb = 12'hFFF;
        else if (vc < 10'd320) begin
            case (hc[9:7])  // 128-pixel colour bars
                3'd0: rgb = 12'hFFF;
                3'd1: rgb = 12'hFF0;
                3'd2: rgb = 12'h0FF;
                3'd3: rgb = 12'h0F0;
                default: rgb = 12'hF0F;
            endcase
        end else begin
            rgb = {3{hc[9:6]}};  // grey ramp, 16 steps of 40 px
        end
        if (sw[0]) rgb = ~rgb;
    end

    always @(posedge clk) if (pix) begin
        {vgaRed, vgaGreen, vgaBlue} <= visible ? rgb : 12'h000;
        Hsync <= (hc >= 10'd656 && hc < 10'd752) ^ ~sw[1];   // active low unless SW1
        Vsync <= (vc >= 10'd490 && vc < 10'd492) ^ ~sw[1];
    end
endmodule
