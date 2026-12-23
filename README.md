# vboard: a virtual FPGA board

`vboard` runs your Verilog design on a simulated development board. Point it at a project and pick a
board (or let it guess). A window then shows the board's VGA screen, switches, buttons, LEDs,
7-segment display and UART terminal, all wired to your design's top-level ports and driven by your
real RTL, cycle by cycle, through [Verilator](https://verilator.org).

```
vboard run                     # in your project folder; or: vboard run path/to/project
```

No glue code is needed. The wiring comes from the project's own `.xdc` (`PACKAGE_PIN`) plus a
board preset that says what is on each pin. Xilinx primitives such as `MMCME2_BASE`, `RAMB18E1`
and `BUFG` are replaced by simulation stand-ins, so the same sources you give Vivado run
unmodified.

See [spec.md](spec.md) for the full design and roadmap.

## Status

| Area | State |
|---|---|
| XDC + preset auto-wiring, `vboard.toml` overrides, `vboard check` | done |
| Verilator build (fresh each run, nothing cached), generated glue | done |
| Picosecond clock scheduler, MMCM / PLL stand-ins (ideal clocks, LOCKED) | done |
| RAMB18E1 (all TDP widths, SDP 36, output registers, write modes), BUFG/BUFGCE/BUFGMUX/BUFR/IBUF/OBUF/... | done |
| VGA monitor (sync lock, polarity and mode detection, NO SIGNAL / OUT OF RANGE) | done |
| Switches, buttons, LEDs (PWM brightness), 7-segment (multiplexing), UART terminal, PS/2 keyboard | done |
| Pins without a board peripheral (Pmod, RGB LED, ...) shown as generic toggles / indicators ("Other pins") | done |
| Run / pause / step clock / step frame / restart, real-time vs fast, FST tracing | done |
| Headless mode: frames to PNG, scripted inputs, UART input, exit codes | done |
| Presets: ZedBoard, Nexys A7-100T, Basys 3 | done |
| Button contact bounce, RAMB36E1, XPM memories, clk_wiz `.xci`, DSP48E1 | not yet (M3/M4) |

## Install

You need Verilator ≥ 5.0, CMake, a C++ compiler and SDL2:

```
sudo apt install verilator cmake g++ libsdl2-dev      # Debian / Ubuntu / WSL2
brew install verilator cmake sdl2                     # macOS
```

Then, once:

```
git clone <this repo> && cd vboard && ./install.sh
```

This installs the `vboard` command into `~/.local/bin` (pass another prefix as the first
argument). After that, from any project folder:

```
cd path/to/my-project
vboard run
```

Developers can also build in place with `cmake -B build && cmake --build build -j` and use
`build/vboard`.

## Usage

```
vboard boards                                   # list presets
vboard check <project> [--board B] [--top M]    # resolved wiring, stand-ins used, unknown modules
vboard run   <project> [--board B] [--top M] [--fast | --realtime] [--trace out.fst]
vboard run   <project> --headless --frames 10 --dump-frames out/
```

- Sources: every `*.v` / `*.sv` under the project. Testbenches (`*_tb*`, `tb_*`, `Testbench(es)/`),
  Vivado output (`*.runs`, `*.sim`, `*_stub.v`, `*_sim_netlist.v`) and dot-directories are skipped.
  Files that only redefine an already-seen module are skipped with a warning.
- Top module: `--top`, else `top` in `vboard.toml`, else the only module nobody instantiates (ties
  are broken by how well the ports match the XDC).
- Board: `--board`, else `board` in `vboard.toml`, else guessed from the XDC's pins.
- Constraints: every `*.xdc` in the project; if none is committed, Vivado's own copy under
  `*.runs/` is used. `.v` files are parsed as Verilog-2005 and `.sv` as SystemVerilog, like Vivado.
- Modules the design needs but the project folder lacks are looked up in neighbouring folders
  (Vivado projects often reference sources from elsewhere), with a note saying where each came from.
- Pins the preset has no peripheral for appear under "Other pins": a toggle for each design input
  and an indicator for each design output.
- Unwired inputs read 0; unwired outputs are ignored. A port constrained to several pins uses the
  last one, as in Vivado.

Window keys: each switch and button has a key from the preset (hover over it to see it), F5
run/pause, F6 step one clock, F7 step one frame, F8 restart. Switch positions are
remembered per project (in `~/.config/vboard/state/`).

Headless extras (for CI and scripted checks):

```
--set SW0=1               initial switch position / held button
--at 2.5:BTNC=0           change an input at 2.5 ms of simulated time
--uart-send 'hello\n'     type into the UART
--ps2-type 'w{up}{enter}' type on the PS/2 keyboard
--time-ms 20              simulated time limit
```

At the end the final LED state, the decoded 7-segment digits and the UART output are printed.
The exit code is 2 when fewer frames than requested arrived.

### Experimental: `--cxxrtl` (faster backend)

`vboard run --cxxrtl` compiles the design with [Yosys CXXRTL](https://yosyshq.readthedocs.io/projects/yosys/en/latest/cmd/write_cxxrtl.html)
instead of Verilator. It needs `yosys` and `yosys-config` on `PATH` (or `VBOARD_CXXRTL_INCLUDE`
pointing at `<yosys datdir>/include/backends/cxxrtl/runtime`). Treat it like `-O3`: often faster,
less battle-tested.

- Typically 1.3–2.5x faster on single-clock designs. For a 100 MHz-clocked design it lowers the
  per-cycle overhead. On designs with several clocks and a lot of logic it can be slower, because
  CXXRTL evaluates the whole design on every clock edge.
- Falling edges of board clocks are skipped when the generated code proves they do nothing.
- When CXXRTL cannot simulate a design exactly, vboard says why and falls back to Verilator. That
  covers syntax Yosys does not accept, `always` blocks on both edges, clocks generated by
  flip-flops (e.g. `div <= ~div` used as a clock), and bidirectional `inout` ports (no tri-state).
- Designs with very large combinational logic (big unrolled loops) are much slower on CXXRTL,
  because it recomputes everything on every edge; vboard warns when that is likely.
- Both backends compile the same code: `SYNTHESIS` is not defined on either. Add
  `defines = ["SYNTHESIS"]` to `vboard.toml` to simulate a design's synthesis branch.
- `tests/compare_backends.sh <vboard> <project> [options]` runs a project on both backends and
  compares every frame and output byte for byte.
- Not yet supported with `--cxxrtl`: `--trace`, `$display`/`$finish`.

### Per-project overrides: `vboard.toml`

```toml
top = "VGAController"
board = "zedboard"
sources = ["Source"]          # default: the whole project directory
exclude = ["old", "*_bak.v"]
xdc = ["Source/constraints.xdc"]
defines = ["SIMULATION"]
verilator_args = ["-Wno-WIDTH"]

[wire]                        # extra or replacement wiring (also works with no XDC)
reset = "button:BTNC"
"led[0]" = "led:0"
enable = "switch:0"
debug = "none"                # disconnect

[vga]
mode = "640x480@60"           # force the monitor mode instead of auto-detecting it
```

Wire targets: `clock[:i]`, `switch:i|name`, `button:i|name`, `led:i|name`, `vga:red|green|blue[:bit]`,
`vga:hsync`, `vga:vsync`, `seg:a..g|dp`, `anode:i`, `uart:tx|rx`, `none`.

### Add-ons: your own primitives, IP and boards

Anything vendor- or board-specific is a plain file, so you can add what vboard lacks without
changing it:

- **Primitive / IP stand-ins**: a behavioural Verilog model named after the module it replaces
  (`MYIP.sv` for `module MYIP`), in `<project>/vboard/primitives/` (this project),
  `~/.config/vboard/primitives/` (all projects), or a folder listed in `vboard.toml`
  (`primitives = ["models"]`). These are searched before vboard's built-in `primitives/xilinx/`,
  so they can also override a built-in model. `vboard check` names every missing module and where
  to put its model.
- **Boards**: `<project>/vboard/boards/<name>.toml` or `~/.config/vboard/boards/<name>.toml`, in
  the same format as the built-in presets. They show up in `vboard boards` and in board guessing.

### Board presets

`boards/<name>.toml` lists the clock, VGA, switch, button, LED, 7-segment and UART pins. Adding a
board means writing one of these files. Set `VBOARD_BOARDS=<dir>` to use your own directory.

## How it works

1. The resolver joins preset and XDC: port bit → package pin → peripheral.
2. Verilator builds the design together with the stand-ins in `primitives/xilinx` (only the ones
   the design uses) into a simulator, in a temporary folder that is deleted when the simulator
   exits (kept when the build fails, so its logs can be read; `VBOARD_KEEP_BUILD=1` always keeps it).
   A small generated C++ file exposes the model's ports to the runtime.
3. The runtime (`libvboard_rt`) toggles every clock at its exact period on a picosecond time base.
   Board clocks drive top-level ports. MMCM/PLL stand-ins register their outputs through DPI, and
   the scheduler toggles them directly. Edges at the same instant share one `eval()`.
4. Peripherals observe output changes in simulated time. The VGA monitor measures HSYNC/VSYNC
   like a real monitor, so bad timing shows up as OUT OF RANGE or a shifted picture.
5. The UI runs on its own thread, so a slow design never freezes the window.

Performance is set by Verilator: about 60 ns per `eval()` for small designs on one thread. A design
clocked from a 100 MHz board clock runs at roughly 5–15 MHz of board clock: a few VGA frames
per second. Interactive, but not real time. Most designs only use rising edges, yet Verilator
needs an `eval()` on every falling edge as well. vboard checks at start-up, per clock, that a
falling edge changes nothing but Verilator's bookkeeping, then replays that change instead of
calling `eval()`. It re-checks every 1024th edge and falls back to full evals if anything differs.
This is opt-in (`--fast-edges`) because it is verified rather than proven exact: logic that uses
a clock's level combinationally could be wrong for up to 1023 edges before the re-check. Designs with heavy per-cycle logic (e.g. big nested
loops in a clocked block) are much slower.

## Tests

```
ctest --test-dir build --output-on-failure
VBOARD_REF_PROJECT=<dir> tests/golden.sh build/vboard .    # also run a reference project
tests/golden.sh build/vboard . --update                    # re-record golden output
```

## License

MIT. See [LICENSE](LICENSE). Vendored libraries keep their own licenses (see `third_party/README.md`).
