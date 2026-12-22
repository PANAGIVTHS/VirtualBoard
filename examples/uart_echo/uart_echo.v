// Basys 3 UART echo at 115200 baud: prints "hello" after reset, then echoes every byte it
// receives with lower-case letters turned into upper case. LED[7:0] shows the last byte.
module uart_echo #(parameter integer CLKS_PER_BIT = 868) (  // 100 MHz / 115200
    input            clk,
    input            btnC,
    input            RsRx,
    output reg       RsTx = 1'b1,
    output reg [7:0] led = 8'd0
);
    // ---------------- receiver
    reg [1:0]  rx_sync = 2'b11;
    reg [9:0]  rx_cnt = 0;
    reg [3:0]  rx_bit = 0;
    reg [7:0]  rx_shift = 0;
    reg        rx_busy = 0;
    reg        rx_valid = 0;
    always @(posedge clk) begin
        rx_sync <= {rx_sync[0], RsRx};
        rx_valid <= 1'b0;
        if (!rx_busy) begin
            if (!rx_sync[1]) begin  // start bit
                rx_busy <= 1'b1;
                rx_cnt <= CLKS_PER_BIT / 2;
                rx_bit <= 0;
            end
        end else if (rx_cnt == CLKS_PER_BIT - 1) begin
            rx_cnt <= 0;
            rx_bit <= rx_bit + 4'd1;
            if (rx_bit >= 4'd1 && rx_bit <= 4'd8) rx_shift <= {rx_sync[1], rx_shift[7:1]};
            if (rx_bit == 4'd9) begin
                rx_busy <= 1'b0;
                rx_valid <= rx_sync[1];  // valid stop bit
            end
        end else begin
            rx_cnt <= rx_cnt + 10'd1;
        end
    end

    // ---------------- small FIFO of bytes to send
    reg [7:0] fifo [0:15];
    reg [3:0] wr = 0, rd = 0;
    wire [7:0] upper = (rx_shift >= "a" && rx_shift <= "z") ? rx_shift - 8'd32 : rx_shift;
    reg [2:0] hello_i = 0;
    reg       hello_done = 0;
    wire [7:0] hello_c = hello_i == 0 ? "h" : hello_i == 1 ? "e" : hello_i == 2 ? "l" : hello_i == 3 ? "l" :
                         hello_i == 4 ? "o" : 8'h0A;
    always @(posedge clk) begin
        if (btnC) begin
            hello_i <= 0;
            hello_done <= 0;
        end else if (!hello_done) begin
            fifo[wr] <= hello_c;
            wr <= wr + 4'd1;
            hello_i <= hello_i + 3'd1;
            if (hello_i == 3'd5) hello_done <= 1'b1;
        end else if (rx_valid) begin
            fifo[wr] <= upper;
            wr <= wr + 4'd1;
            led <= rx_shift;
        end
    end

    // ---------------- transmitter
    reg [9:0] tx_cnt = 0;
    reg [3:0] tx_bit = 0;
    reg [9:0] tx_frame = 10'h3FF;
    reg       tx_busy = 0;
    always @(posedge clk) begin
        if (!tx_busy) begin
            RsTx <= 1'b1;
            if (rd != wr) begin
                tx_frame <= {1'b1, fifo[rd], 1'b0};
                rd <= rd + 4'd1;
                tx_busy <= 1'b1;
                tx_cnt <= 0;
                tx_bit <= 0;
            end
        end else begin
            RsTx <= tx_frame[tx_bit];
            if (tx_cnt == CLKS_PER_BIT - 1) begin
                tx_cnt <= 0;
                if (tx_bit == 4'd9) tx_busy <= 1'b0;
                else tx_bit <= tx_bit + 4'd1;
            end else begin
                tx_cnt <= tx_cnt + 10'd1;
            end
        end
    end
endmodule
