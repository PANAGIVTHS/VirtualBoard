// Nexys A7 LED / 7-segment demo.
//  LED[7:0]   binary millisecond counter (CPU_RESETN clears it, BTNC freezes it)
//  LED[14:8]  follow SW[14:8]
//  LED[15]    25 % PWM, so it appears dimmed
//  7-segment  digits 3..0 show SW[15:0] in hex (multiplexed, 4 kHz per digit), digits 7..4 off
module led_counter (
    input             CLK100MHZ,
    input             CPU_RESETN,
    input             BTNC,
    input      [15:0] SW,
    output     [15:0] LED,
    output reg [7:0]  AN,
    output reg [6:0]  SEG,   // {CG, CF, CE, CD, CC, CB, CA}
    output            DP
);
    reg [16:0] tick = 0;
    reg [7:0]  count = 0;
    always @(posedge CLK100MHZ) begin
        if (!CPU_RESETN) begin
            tick <= 0;
            count <= 0;
        end else if (tick == 17'd99999) begin
            tick <= 0;
            if (!BTNC) count <= count + 8'd1;
        end else begin
            tick <= tick + 17'd1;
        end
    end

    reg [1:0] pwm = 0;
    always @(posedge CLK100MHZ) pwm <= pwm + 2'd1;

    assign LED = {pwm == 2'd0, SW[14:8], count};

    // 7-segment multiplexing: one digit every 2^13 cycles (~82 us)
    reg [14:0] scan = 0;
    always @(posedge CLK100MHZ) scan <= scan + 15'd1;
    wire [1:0] digit = scan[14:13];
    wire [3:0] nib = SW[digit * 4 +: 4];
    reg  [6:0] font;
    always @(*) begin
        case (nib)  // segments gfedcba, active high
            4'h0: font = 7'h3F; 4'h1: font = 7'h06; 4'h2: font = 7'h5B; 4'h3: font = 7'h4F;
            4'h4: font = 7'h66; 4'h5: font = 7'h6D; 4'h6: font = 7'h7D; 4'h7: font = 7'h07;
            4'h8: font = 7'h7F; 4'h9: font = 7'h6F; 4'hA: font = 7'h77; 4'hB: font = 7'h7C;
            4'hC: font = 7'h39; 4'hD: font = 7'h5E; 4'hE: font = 7'h79; default: font = 7'h71;
        endcase
    end
    always @(posedge CLK100MHZ) begin
        AN  <= ~(8'b1 << digit);  // active low
        SEG <= ~font;             // active low
    end
    assign DP = 1'b1;  // off
endmodule
