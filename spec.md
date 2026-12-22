# vboard — Virtual FPGA Board

> Status: specification / not yet implemented. `vboard` is a working name.

## 1. What it is

`vboard` is an open-source, standalone tool that lets you **run and play with an FPGA design without owning the board**.
You point it at a Verilog project, pick a board, and a window opens showing that board's peripherals
(VGA screen, switches, buttons, LEDs, 7-segment display, UART terminal), all wired to your design's
top-level ports and running your actual RTL cycle by cycle.

```
vboard run path/to/project --board zedboard
```

It is built on **Verilator** (Verilog → cycle-accurate C++), **SDL2** (window, pixels, keyboard) and
**Dear ImGui** (clickable controls).

## 2. Goals

- **Plug in any project with no glue code.** Wiring comes from the project's own `.xdc` constraints plus a board preset.
- **Run the real design.** The same Verilog that goes to Vivado runs unmodified; only vendor primitives are replaced by simulation stand-ins.
- **Behave like the hardware from the outside.** The VGA screen decodes HSYNC/VSYNC like a monitor, so bad timing looks bad, as it would on a real screen.
- **Interactive.** Flip switches, press buttons, type into the UART, pause, single-step, run in real time or as fast as possible.
- **Standalone and portable.** Its own repository, no dependency on any other personal tooling. Linux and macOS native, Windows via WSL2/MSYS2.
- **Useful for debugging.** Optional waveform dump (FST) viewable in GTKWave.

## 3. Non-goals

- Physical timing (gate/wire delays, setup/hold, metastability). Vivado's timing reports remain the authority.
- Analog behaviour (real VGA voltage levels, XADC).
- Zynq Processing System (ARM cores, DDR, PS peripherals). PL-only designs are supported.
- Encrypted vendor IP. Only IP with a stand-in model works.
- VHDL in the first versions (Verilator is Verilog/SystemVerilog only; see §12).

## 4. Usage

```
vboard run <project-dir> --board <name> [--top <module>] [--realtime | --fast] [--trace out.fst]
vboard run <project-dir> --headless --frames 10 --dump-frames out/   # no window; save VGA frames as PNG
vboard boards                                                         # list board presets
vboard check <project-dir> --board <name>                             # show resolved wiring, unknown modules, warnings
```

- `--top` defaults to `vboard.toml` setting, else the only module not instantiated by any other.
- Sources default to every `*.v` / `*.sv` under the project directory (testbenches excluded by name pattern `*_tb*`, `tb_*`, or a configured list).

## 5. Wiring: board presets + the project's XDC

The key idea: **nothing new has to be written per project**.

1. A **board preset** says what is physically on each FPGA pin.
2. The **project's XDC** says which top-level port goes to which pin (`PACKAGE_PIN`).
3. `vboard` joins them: port → pin → peripheral.

Rules:
- If a port is assigned several pins (e.g. a 1-bit `VGA_RED` constrained to four pins), the **last assignment wins**, matching Vivado.
- Pins of a vector port map bit by bit (`get_ports {led[3]}`).
- Unmapped input ports are tied to 0 and reported by `vboard check`; unmapped outputs are ignored.
- The `create_clock` period in the XDC is cross-checked against the preset's clock frequency.

### Board preset format (`boards/<name>.toml`)

```toml
name = "zedboard"
part = "xc7z020clg484-1"

[[clock]]
pin = "Y9"
freq_mhz = 100

[vga]
red   = ["V20", "U20", "V19", "V18"]    # LSB → MSB
green = ["AB22", "AA22", "AB21", "AA21"]
blue  = ["Y21", "Y20", "AB20", "AB19"]
hsync = "AA19"
vsync = "Y19"

[[switch]]   # repeated; order = SW0, SW1, ...
pin = "F22"
key = "1"

[[button]]
pin = "P16"
name = "BTNC"
key = "space"

[[led]]
pin = "T22"

# also: [seven_seg] (segments, anodes, active_low), [uart] (tx, rx), [pmod] ...
```

Initial presets: **ZedBoard**, **Nexys A7-100T**, **Basys 3**.

### Optional per-project override (`vboard.toml`)

```toml
top = "VGAController"
sources = ["Source"]
exclude = ["Testbenches"]
xdc = "Source/constraints.xdc"

[wire]                      # manual wiring if there is no XDC, or to override it
reset = "button:BTNC"
enable = "switch:0"
```

## 6. Architecture

```
project/ ─┬─ *.v ───────────────┐
          └─ *.xdc ─┐           │
boards/<b>.toml ────┴─► wiring ─┴─► glue generator ─► verilator --build ─► sim binary
                                                                             │
                          ┌──────────────── runtime (C++) ───────────────────┘
                          │  clock scheduler → model->eval() → peripherals
                          │        (sim thread)          │ frames / LEDs / UART
                          ▼                              ▼
                    controls (inputs)  ◄────  UI thread: SDL2 + Dear ImGui (60 fps)
```

1. **Wiring resolver**: parses XDC (`PACKAGE_PIN`, `create_clock`) and the preset; produces a port→peripheral map.
2. **Glue generator**: Verilator exposes ports as fixed C++ member names, so a generator writes a small C++ file binding `top->PORT` to generic peripheral handles. No hand-written C++ per project.
3. **Primitive library**: simulation-only Verilog stand-ins, selected by module name (§7).
4. **Verilator build**: `verilator --cc --build -O3` with the stand-ins and the generated glue; build cached per project (rebuild only when sources change).
5. **Clock scheduler**: one picosecond time base; every clock (board clocks + clocks produced by clock-manager stand-ins) toggles at its exact period; `eval()` after each edge set.
6. **Peripherals**: read outputs / drive inputs each cycle (§8).
7. **UI**: separate thread; reads finished frames and peripheral state, sends input changes back through a lock-free queue. A slow design never freezes the window.

## 7. Vendor primitive stand-ins

Behavioural models, matched by module name, replacing Xilinx primitives Verilator cannot compile.

| Primitive | Model | Phase |
|---|---|---|
| `MMCME2_BASE`, `MMCME2_ADV`, `PLLE2_BASE/ADV` | ideal clocks from `CLKFBOUT_MULT_F`, `DIVCLK_DIVIDE`, `CLKOUTn_DIVIDE`; `LOCKED` after a short delay | 1 |
| Clocking Wizard IP (`clk_wiz_*`) | same, parameters read from the IP's `.xci` | 3 |
| `RAMB18E1`, `RAMB36E1` | true dual port, `INIT_xx` / `INITP_xx`, all `READ_WIDTH`/`WRITE_WIDTH`, `DOA_REG`/`DOB_REG`, write modes | 1 (common modes), 3 (all) |
| `BUFG`, `BUFGCE`, `IBUF`, `OBUF`, `IBUFDS`… | pass-through / gated | 1 |
| XPM memories (`xpm_memory_*`), Block Memory Generator IP | behavioural RAM/ROM, `.coe` / `.mem` init | 3 |
| `DSP48E1` | common multiply/add/accumulate modes | 4 |

Unknown vendor modules are reported clearly by `vboard check` instead of failing deep inside Verilator.

## 8. Peripherals

- **VGA monitor**
  - Locks onto HSYNC/VSYNC, auto-detects polarity, measures line/frame lengths, finds the visible area from the blanking pattern (or a configured mode like `640x480@60`).
  - Samples colour at the pixel clock (configured, or the clock that toggles the colour pins).
  - Supports 1–8 bits per channel; displays "NO SIGNAL" / "OUT OF RANGE" like a real monitor.
  - Shows measured H/V frequency and resolution.
- **Switches**: toggle by click or key; state persists across restarts.
- **Buttons**: momentary; optional simulated contact bounce (configurable ms) to exercise debouncers.
- **LEDs**: brightness = duty cycle over the last frame (so PWM dimming shows).
- **7-segment**: handles multiplexed anodes and active-low wiring; persistence of vision emulated.
- **UART**: terminal panel; configurable baud; bytes from the design shown as text, typed text sent to RX.

## 9. Run controls & debugging

- Run / pause / single-step (one clock or one frame), reset button.
- Real-time mode (throttled to wall-clock) vs fast mode; live "simulated MHz" and FPS display.
- `--trace`: FST waveform dump, toggleable at runtime, optional time window.
- Headless mode for CI: run N frames, dump PNG frames, exit code reflects errors.

## 10. Performance targets

- Small designs (≤ 1k LUT-equivalent, e.g. a VGA test pattern / sprite demo): ≥ 25 MHz simulated → real-time 640×480@60.
- Medium designs (~10k LUT-equivalent): interactive (≥ 5 frames/s).
- Verilator multithreading (`--threads`) enabled when it helps.

## 11. Platforms & dependencies

- **Requires**: Verilator ≥ 5.0, C++17 compiler (gcc/clang), CMake ≥ 3.16, SDL2.
- **Bundled** (vendored in repo): Dear ImGui, a TOML parser, stb_image_write (PNG).
- **Linux / macOS**: native. **Windows**: WSL2 (primary) or MSYS2.
- Install: `git clone … && cmake -B build && cmake --build build && cmake --install build`.
- Later: release archives with the runtime prebuilt; optionally a bundled build including Verilator, or a Docker image.

## 12. Limitations

- No physical timing, analog behaviour, or metastability (see §3).
- VHDL: not in v1. Possible later by converting with GHDL + its Yosys plugin to Verilog first.
- Encrypted IP cannot be simulated; only stand-in-covered IP works.
- Zynq PS not emulated; PS-dependent designs won't run.

## 13. Repository layout

```
vboard/
├── spec.md
├── README.md
├── LICENSE                 # MIT or BSD-3-Clause
├── CMakeLists.txt
├── src/
│   ├── cli/                # argument parsing, project discovery
│   ├── wiring/             # XDC parser, preset loader, resolver
│   ├── gen/                # glue generator, verilator invocation, build cache
│   ├── runtime/            # clock scheduler, sim thread
│   ├── periph/             # vga, switch, button, led, sevenseg, uart
│   └── ui/                 # SDL2 + ImGui front end
├── primitives/xilinx/      # stand-in Verilog models
├── boards/                 # zedboard.toml, nexys-a7.toml, basys3.toml
├── examples/               # small reference designs (VGA pattern, counter on LEDs, UART echo)
├── third_party/            # imgui, toml parser, stb
└── tests/                  # unit tests + headless golden-frame tests
```

## 14. Testing

- Unit tests: XDC parser, wiring resolver, VGA decoder (synthetic sync streams), primitive stand-ins against small reference cases.
- Golden-frame tests: run the example designs headless, compare dumped frames to stored PNGs.
- Reference real-world design: the "VGA Driver – ZedBoard Port" project (MMCM + 16 RAMB18 + bouncing sprite + video), which must display correctly.

## 15. Milestones

| # | Scope | Done when |
|---|---|---|
| M1 | Glue generator, MMCM + RAMB18 + BUFG stand-ins, clock scheduler, VGA monitor, switches + reset, ZedBoard preset | The ZedBoard Port VGA project runs: image/video shown, sprite bounces, switches work; headless PNG dump works |
| M2 | XDC auto-wiring for any project, `vboard check`, Nexys A7 + Basys 3 presets, build cache | An unmodified Nexys project and a ZedBoard project both run with no `vboard.toml` |
| M3 | LEDs, 7-seg, buttons (+bounce), UART terminal, FST tracing, pause/step, real-time mode | Example designs for each peripheral pass golden tests |
| M4 | More primitives (PLLE2, all BRAM modes, XPM, clk_wiz, basic DSP48E1) | A set of typical course/lab projects runs unmodified |
| M5 (later) | Bitstream backend: load a `.bit` via Project X-Ray → FASM → netlist (symbiflow-xc-fasm2bels) → Verilator | The VGA project runs from its `.bit` file instead of source |

## 16. Prior art

- **RoaLogic virtualdevboard**: Verilator + wxWidgets virtual board framework (generic components, project-specific setup).
- **Makerchip Virtual FPGA Lab**: browser-based, Basys 3 / Nexys A7 visuals.
- **Vidbo**: web-socket virtual board (switches, LEDs, 7-seg).
- **ZipCPU vgasim**: VGA/HDMI output window for simulations.
- **Project X-Ray**, **symbiflow-xc-fasm2bels**, **nextpnr-xilinx**: building blocks for the M5 bitstream backend.

What sets `vboard` apart: **zero glue code via XDC + board presets**, a **monitor-accurate VGA decoder**, and **Xilinx primitive stand-ins** so real Vivado projects run unmodified.

## 17. License

Permissive (MIT or BSD-3-Clause), so others can use and extend it freely.
