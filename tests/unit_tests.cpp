// Unit tests: XDC parser, board presets, wiring resolver, Verilog scanner, VGA monitor.
// Plain asserts, no framework: run the binary, non-zero exit on failure.
#include <cmath>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

#include "common/util.h"
#include "gen/build.h"
#include "gen/project.h"
#include "gen/verilog_scan.h"
#include "periph/vga.h"
#include "wiring/board.h"
#include "wiring/resolve.h"
#include "wiring/xdc.h"

using namespace vb;

static int failures = 0, checks = 0;
#define CHECK(c)                                                              \
    do {                                                                      \
        ++checks;                                                             \
        if (!(c)) {                                                           \
            ++failures;                                                       \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c); \
        }                                                                     \
    } while (0)
#define CHECK_EQ(a, b) CHECK((a) == (b))

static std::string pin_of(const Xdc& x, const char* port, int bit) {
    auto it = x.pins.find(Bind{port, bit});
    return it == x.pins.end() ? "" : it->second;
}

static void test_xdc() {
    Xdc x;
    x.parse(R"(## comment
set_property -dict { PACKAGE_PIN Y9 IOSTANDARD LVCMOS33 } [get_ports { clk }];
create_clock -add -name sys_clk -period 10.00 -waveform {0 5} [get_ports { clk }];
set_property -dict { PACKAGE_PIN V20 IOSTANDARD LVCMOS33 } [get_ports { VGA_RED }];
set_property -dict { PACKAGE_PIN V18 IOSTANDARD LVCMOS33 } [get_ports { VGA_RED }];
set_property PACKAGE_PIN U16 [get_ports {led[0]}]
set_property IOSTANDARD LVCMOS33 [get_ports {led[0]}]
set_property PACKAGE_PIN E19 [get_ports led[1]]
set_property -dict { PACKAGE_PIN W5 \
    IOSTANDARD LVCMOS33 } [get_ports clk2]
set_property CFGBVS VCCO [current_design];          #Set CFGBVS
#set_property PACKAGE_PIN XX [get_ports commented]
)",
            "t.xdc");
    CHECK_EQ(x.pins.size(), 5u);
    CHECK_EQ(pin_of(x, "clk", 0), "Y9");
    CHECK_EQ(pin_of(x, "VGA_RED", 0), "V18");  // last assignment wins
    CHECK_EQ(pin_of(x, "led", 0), "U16");
    CHECK_EQ(pin_of(x, "led", 1), "E19");
    CHECK_EQ(pin_of(x, "clk2", 0), "W5");
    CHECK(!!pin_of(x, "commented", 0).empty());
    CHECK_EQ(x.clocks.size(), 1u);
    CHECK(std::fabs(x.clocks[0].period_ns - 10.0) < 1e-9);
    CHECK_EQ(x.clocks[0].ports[0], "clk");
    CHECK(x.warnings.empty());
    auto notes = x.reassignment_notes();
    CHECK(notes.size() == 1 && notes[0].find("V20, V18") != std::string::npos);
}

static void test_bind() {
    auto b = Bind::parse("led[12]");
    CHECK(b && b->port == "led" && b->bit == 12);
    b = Bind::parse("clk");
    CHECK(b && b->port == "clk" && b->bit == 0);
    CHECK(!Bind::parse("x[a]"));
    CHECK_EQ(Bind::parse("sw[3]")->str(), "sw[3]");
}

static const char* kBoard = R"(
name = "test"
part = "xc7a35t"
[[clock]]
pin = "W5"
freq_mhz = 100
[vga]
red = ["R0", "R1", "R2", "R3"]
green = ["G0", "G1", "G2", "G3"]
blue = ["B0", "B1", "B2", "B3"]
hsync = "HS"
vsync = "VS"
[[switch]]
pin = "S0"
key = "1"
[[switch]]
pin = "S1"
[[button]]
name = "BTNC"
pin = "BC"
key = "space"
[[led]]
pin = "L0"
[[led]]
pin = "L1"
[seven_seg]
segments = ["A", "B", "C", "D", "E", "F", "G", "DP"]
anodes = ["AN0", "AN1"]
active_low = true
[uart]
tx = "TX"
rx = "RX"
)";

static void test_board_and_resolve() {
    std::string err;
    auto b = Board::parse(kBoard, &err);
    CHECK(b.has_value());
    if (!b) return;
    CHECK_EQ(b->switches.size(), 2u);
    CHECK_EQ(b->switches[0].name, "SW0");
    CHECK_EQ(b->buttons[0].name, "BTNC");
    CHECK_EQ(b->leds[1].name, "LD1");
    CHECK(std::fabs(b->clocks[0].freq_hz - 100e6) < 1);

    Xdc x;
    x.parse(R"(
set_property PACKAGE_PIN W5 [get_ports clk]
create_clock -period 8.0 [get_ports clk]
set_property PACKAGE_PIN R3 [get_ports {red}]
set_property PACKAGE_PIN HS [get_ports hs]
set_property PACKAGE_PIN VS [get_ports vs]
set_property PACKAGE_PIN S0 [get_ports {sw[0]}]
set_property PACKAGE_PIN S1 [get_ports {sw[1]}]
set_property PACKAGE_PIN L1 [get_ports {led[1]}]
set_property PACKAGE_PIN ZZ9 [get_ports nowhere]
set_property PACKAGE_PIN TX [get_ports txd]
)",
            "t.xdc");
    auto r = resolve_wiring(*b, x, {{"rst", "button:BTNC"}, {"led[0]", "led:0"}, {"sw[1]", "none"}});
    auto& w = r.wiring;
    CHECK_EQ(w.clocks[0].binds.size(), 1u);
    CHECK_EQ(w.vga.red[3].size(), 1u);
    CHECK(w.vga.red[0].empty());
    CHECK_EQ(w.vga.hsync[0].port, "hs");
    CHECK_EQ(w.switches[0].binds[0].str(), "sw[0]");
    CHECK(w.switches[1].binds.empty());  // removed by override
    CHECK_EQ(w.buttons[0].binds[0].port, "rst");
    CHECK_EQ(w.leds[0].binds[0].str(), "led[0]");
    CHECK_EQ(w.leds[1].binds[0].str(), "led[1]");
    CHECK_EQ(w.uart.tx[0].port, "txd");
    // the 8 ns vs 100 MHz clock mismatch is a warning; pin ZZ9 becomes an "other pin"
    CHECK_EQ(r.warnings.size(), 1u);
    CHECK(w.extra.size() == 1 && w.extra[0].name == "nowhere[0]" && w.extra[0].pin == "ZZ9");
    CHECK_EQ(board_match_score(*b, x), 8);

    // Wiring TOML round trip
    auto w2 = Wiring::from_toml(w.to_toml(), &err);
    CHECK(w2.has_value());
    if (w2) {
        CHECK_EQ(w2->to_toml(), w.to_toml());
        CHECK_EQ(w2->vga.red.size(), 4u);
        CHECK_EQ(w2->sevenseg.anodes.size(), 2u);
        CHECK(w2->sevenseg.seg_active_low);
    }
}

static void test_verilog_scan() {
    VerilogDB db;
    db.scan_text(R"(
`timescale 1ns/1ps
// module fake_in_comment(input a);
module top #(parameter W = 8) (input clk, input [3:0] sw, output reg [W-1:0] led, output hs);
  wire locked;
  /* sub u0(...) */
  sub #(.N(2)) u_sub (.clk(clk), .o(hs));
  MMCME2_BASE #(.CLKFBOUT_MULT_F(6.0)) mmcm (.CLKIN1(clk), .LOCKED(locked));
  always @(posedge clk) led <= sw;
  genvar i;
  generate for (i = 0; i < 2; i = i + 1) begin : g
    leaf l (.a(clk));
  end endgenerate
endmodule
module sub #(parameter N = 1) (clk, o);
  input clk;
  output [N-1:0] o;
  assign o = 0;
endmodule
module leaf(input a); endmodule
)",
                 "t.v");
    CHECK_EQ(db.modules.size(), 3u);
    auto roots = db.roots();
    CHECK(roots.size() == 1 && roots[0] == "top");
    auto& top = db.modules.at("top");
    CHECK_EQ(top.ports.size(), 4u);
    CHECK_EQ(top.ports[1].name, "sw");
    CHECK_EQ(top.ports[1].width, 4);
    CHECK_EQ(top.ports[2].dir, "output");
    CHECK(top.instantiates.count("sub"));
    CHECK(top.instantiates.count("leaf"));
    CHECK(top.instantiates.count("MMCME2_BASE"));
    auto u = db.undefined_from("top");
    CHECK(u.size() == 1 && u.count("MMCME2_BASE"));
    auto& sub = db.modules.at("sub");
    CHECK_EQ(sub.ports.size(), 2u);
    CHECK_EQ(sub.ports[0].dir, "input");
}

static void test_exclusion() {
    CHECK(is_excluded_file("Testbenches/VGA_tb.v", {}));
    CHECK(is_excluded_file("src/tb_top.v", {}));
    CHECK(is_excluded_file("proj.runs/impl_1/top_stub.v", {}));
    CHECK(!is_excluded_file("Source/VGA/VGAController.v", {}));
    CHECK(is_excluded_file("Source/old/x.v", {"old"}));
    CHECK(is_excluded_file("Source/x_old.v", {"*_old.v"}));
    CHECK(is_excluded_file("vboard/primitives/MY_IP.sv", {}));
}

static void test_model_header() {
    auto ports = parse_model_header(R"(
    VL_IN8(&clk,0,0);
    VL_OUT8(&VGA_RED,3,0);
    VL_IN16(&sw,15,0);
    VL_OUT(&count,31,0);
    VL_OUT64(&big,40,0);
    VL_INW(&wide,99,0,4);
    VL_INOUT8(&io,0,0);
)");
    CHECK_EQ(ports.size(), 7u);
    CHECK(ports[0].name == "clk" && ports[0].dir == "in" && ports[0].width == 1);
    CHECK(ports[1].name == "VGA_RED" && ports[1].dir == "out" && ports[1].width == 4);
    CHECK_EQ(ports[3].width, 32);
    CHECK_EQ(ports[4].width, 41);
    CHECK_EQ(ports[5].width, 100);
    CHECK_EQ(ports[6].dir, "inout");
}

static void test_vga_modes() {
    auto* m = match_vga_mode(31250.0, 521);
    CHECK(m && std::string(m->name) == "640x480@60 (521 lines)");
    m = match_vga_mode(31469.0, 525);
    CHECK(m && std::string(m->name) == "640x480@60");
    m = match_vga_mode(37879.0, 628);
    CHECK(m && std::string(m->name) == "800x600@60");
    CHECK(match_vga_mode(20000.0, 300) == nullptr);
}

// Drive the monitor with a synthetic 640x480@60 (25 MHz, 800x525) signal: a vertical colour bar
// pattern with negative syncs, and check the decoded frame.
static void test_vga_monitor() {
    uint8_t r = 0, g = 0, b = 0, hs = 1, vs = 1;
    auto pin = [](uint8_t* p, int bit) {
        PinRef x;
        x.p = p;
        x.mask = static_cast<uint8_t>(1 << bit);
        return x;
    };
    std::vector<PinRef> R, G, B;
    for (int i = 0; i < 4; ++i) {
        R.push_back(pin(&r, i));
        G.push_back(pin(&g, i));
        B.push_back(pin(&b, i));
    }
    FrameExchange fx;
    VgaMonitor mon(R, G, B, pin(&hs, 0), pin(&vs, 0), "", &fx);
    const uint64_t pix = 40000;  // 25 MHz
    uint64_t t = 0;
    Frame got;
    int frames_ok = 0;
    for (int frame = 0; frame < 5; ++frame) {
        for (int y = 0; y < 525; ++y) {
            for (int x = 0; x < 800; ++x) {
                // standard layout: visible 0..639, fp 16, sync 96, bp 48
                bool vis = x < 640 && y < 480;
                uint8_t nr = vis ? static_cast<uint8_t>((x / 80) & 0xF) : 0;
                uint8_t ng = vis ? static_cast<uint8_t>(y < 240 ? 0xF : 0) : 0;
                uint8_t nb = vis && x == 0 ? 0xF : 0;
                uint8_t nhs = (x >= 656 && x < 752) ? 0 : 1;
                uint8_t nvs = (y >= 490 && y < 492) ? 0 : 1;
                if (nr != r || ng != g || nb != b || nhs != hs || nvs != vs) {
                    r = nr;
                    g = ng;
                    b = nb;
                    hs = nhs;
                    vs = nvs;
                    mon.on_change(t);
                }
                t += pix;
            }
        }
        if (fx.take(got) && got.status == Frame::Ok) ++frames_ok;
    }
    CHECK(frames_ok >= 1);
    CHECK_EQ(got.w, 640);
    CHECK_EQ(got.h, 480);
    CHECK(!got.hs_active_high);
    CHECK(std::fabs(got.hfreq - 31250.0) < 1);
    if (got.w == 640 && got.h == 480) {
        auto px = [&](int x, int y) { return got.px[static_cast<size_t>(y) * 640 + static_cast<size_t>(x)]; };
        CHECK_EQ(px(0, 0), 0xFF00FFFFu);           // r=0, g=F, b=F at x=0
        CHECK_EQ(px(1, 0), 0xFF00FF00u);           // green only
        CHECK_EQ(px(85, 10), 0xFF11FF00u);         // r=1 (0x11), g=F
        CHECK_EQ(px(639, 479), 0xFF770000u);       // r=7, bottom half has no green
        CHECK_EQ(px(320, 239), 0xFF44FF00u);
        CHECK_EQ(px(320, 240), 0xFF440000u);
    }
    // Losing sync -> NO SIGNAL after the timeout
    mon.tick(t + 60ull * 1000 * 1000 * 1000);
    Frame f2;
    CHECK(fx.take(f2) && f2.status == Frame::NoSignal);
}

int main() {
    test_xdc();
    test_bind();
    test_board_and_resolve();
    test_verilog_scan();
    test_exclusion();
    test_model_header();
    test_vga_modes();
    test_vga_monitor();
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
