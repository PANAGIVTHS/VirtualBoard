#include "ui/ui.h"

#include <SDL.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <deque>
#include <thread>

#include "common/util.h"
#include "imgui.h"
#include "imgui_impl_sdl2.h"
#include "imgui_impl_sdlrenderer2.h"
#include "periph/io.h"
#include "ui/png.h"

namespace vb {

namespace {

struct KeyBinding {
    SDL_Keycode key = SDLK_UNKNOWN;
    int index = -1;
    bool is_button = false;
};

SDL_Keycode key_from_name(const std::string& n) {
    if (n.empty()) return SDLK_UNKNOWN;
    SDL_Keycode k = SDL_GetKeyFromName(n.c_str());
    if (k == SDLK_UNKNOWN && n.size() > 1) {
        std::string cap = n;
        cap[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(cap[0])));
        k = SDL_GetKeyFromName(cap.c_str());
    }
    return k;
}

ImU32 led_color(float b) {
    b = std::clamp(b, 0.f, 1.f);
    int r = static_cast<int>(30 + 60 * b), g = static_cast<int>(40 + 215 * b), bl = static_cast<int>(30 + 40 * b);
    return IM_COL32(r, g, bl, 255);
}

ImU32 seg_color(float b) {
    b = std::clamp(b, 0.f, 1.f);
    return IM_COL32(static_cast<int>(45 + 210 * b), static_cast<int>(20 + 40 * b), static_cast<int>(20 + 30 * b), 255);
}

void draw_digit(ImDrawList* dl, ImVec2 o, float w, float h, const float* seg) {
    float t = 4.f, m = 3.f;
    ImVec2 p[6] = {{o.x + m, o.y}, {o.x + w - m, o.y}, {o.x + w, o.y + m}, {o.x + w, o.y + h / 2 - m},
                   {o.x + w, o.y + h / 2 + m}, {o.x + w, o.y + h - m}};
    (void)p;
    struct L {
        ImVec2 a, b;
    };
    L segs[7] = {
        {{o.x + m, o.y}, {o.x + w - m, o.y}},                          // a
        {{o.x + w, o.y + m}, {o.x + w, o.y + h / 2 - m}},              // b
        {{o.x + w, o.y + h / 2 + m}, {o.x + w, o.y + h - m}},          // c
        {{o.x + m, o.y + h}, {o.x + w - m, o.y + h}},                  // d
        {{o.x, o.y + h / 2 + m}, {o.x, o.y + h - m}},                  // e
        {{o.x, o.y + m}, {o.x, o.y + h / 2 - m}},                      // f
        {{o.x + m, o.y + h / 2}, {o.x + w - m, o.y + h / 2}},          // g
    };
    for (int s = 0; s < 7; ++s) dl->AddLine(segs[s].a, segs[s].b, seg_color(seg[s]), t);
    dl->AddCircleFilled({o.x + w + 6, o.y + h}, 2.5f, seg_color(seg[7]));
}

const char* status_text(const Frame& f) {
    switch (f.status) {
    case Frame::NoSignal: return "NO SIGNAL";
    case Frame::OutOfRange: return "OUT OF RANGE";
    default: return "";
    }
}

}  // namespace

int run_ui(Sim& sim, const UiOptions& opt) {
    SimShared& sh = sim.shared();
    const Wiring& w = sim.wiring();

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER) != 0) {
        error("SDL_Init failed: %s (use --headless without a display)", SDL_GetError());
        return 1;
    }
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "0");
    SDL_Window* win = SDL_CreateWindow(opt.title.c_str(), SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 1280, 860,
                                       SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
    if (!win) {
        error("cannot open a window: %s", SDL_GetError());
        SDL_Quit();
        return 1;
    }
    SDL_Renderer* ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_PRESENTVSYNC | SDL_RENDERER_ACCELERATED);
    if (!ren) ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_SOFTWARE);
    if (!ren) {
        error("cannot create a renderer: %s", SDL_GetError());
        SDL_DestroyWindow(win);
        SDL_Quit();
        return 1;
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 0;
    style.FrameRounding = 3;
    ImGui_ImplSDL2_InitForSDLRenderer(win, ren);
    ImGui_ImplSDLRenderer2_Init(ren);

    // Key bindings from the board preset
    std::vector<KeyBinding> keys;
    for (size_t i = 0; i < w.switches.size() && i < 64; ++i)
        if (auto k = key_from_name(w.switches[i].key)) keys.push_back({k, static_cast<int>(i), false});
    for (size_t i = 0; i < w.buttons.size() && i < 64; ++i)
        if (auto k = key_from_name(w.buttons[i].key)) keys.push_back({k, static_cast<int>(i), true});

    std::thread sim_thread([&sim] { sim.thread_main(); });

    auto bump_inputs = [&] { sh.input_seq.fetch_add(1, std::memory_order_release); };
    auto toggle_switch = [&](int i) {
        sh.switches.fetch_xor(1ull << i);
        bump_inputs();
    };
    uint64_t mouse_buttons = 0, key_buttons = 0;
    auto update_buttons = [&] {
        uint64_t v = mouse_buttons | key_buttons;
        if (sh.buttons.load() != v) {
            sh.buttons = v;
            bump_inputs();
        }
    };

    SDL_Texture* tex = nullptr;
    int tex_w = 0, tex_h = 0;
    Frame frame;
    std::deque<double> frame_times;
    std::string uart_text;
    char uart_input[256] = {0};
    bool uart_newline = true;
    bool ps2_capture = sh.ps2_wired;  // keyboard -> PS/2 by default when a PS/2 port is wired
    std::vector<std::string> report = sim.port_report();
    int ui_frames = 0;
    bool running = true;

    while (running) {
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            ImGui_ImplSDL2_ProcessEvent(&ev);
            if (ev.type == SDL_QUIT) running = false;
            if (ev.type == SDL_WINDOWEVENT && ev.window.event == SDL_WINDOWEVENT_CLOSE &&
                ev.window.windowID == SDL_GetWindowID(win))
                running = false;
            bool text_focus = io.WantTextInput;
            if ((ev.type == SDL_KEYDOWN || ev.type == SDL_KEYUP) && !text_focus) {
                SDL_Keycode k = ev.key.keysym.sym;
                bool down = ev.type == SDL_KEYDOWN;
                bool control_key = k == SDLK_F5 || k == SDLK_F6 || k == SDLK_F7 || k == SDLK_F8;
                if (down && !ev.key.repeat) {
                    if (k == SDLK_F5) sh.paused = !sh.paused.load();
                    if (k == SDLK_F6) sh.step_clocks++;
                    if (k == SDLK_F7) sh.step_frames++;
                    if (k == SDLK_F8) sh.restart = true;
                }
                if (ps2_capture && sh.ps2_wired && !control_key) {
                    // Keyboard goes to the design as PS/2 scan codes (typematic repeat included).
                    std::string name = lower(SDL_GetKeyName(k));
                    auto bytes = down ? ps2_make_code(name) : ps2_break_code(name);
                    std::string out;
                    for (auto b : bytes) out += static_cast<char>(b);
                    if (!out.empty()) sh.ps2.push_rx_text(out);
                    continue;
                }
                for (auto& kb : keys) {
                    if (kb.key != k) continue;
                    if (kb.is_button) {
                        if (down) key_buttons |= 1ull << kb.index;
                        else key_buttons &= ~(1ull << kb.index);
                    } else if (down && !ev.key.repeat) {
                        toggle_switch(kb.index);
                    }
                }
            }
        }
        update_buttons();

        // New frame from the monitor?
        if (sh.frames.take(frame)) {
            if (frame.status == Frame::Ok) {
                double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
                frame_times.push_back(now);
                while (!frame_times.empty() && now - frame_times.front() > 1.0) frame_times.pop_front();
                if (!tex || tex_w != frame.w || tex_h != frame.h) {
                    if (tex) SDL_DestroyTexture(tex);
                    tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, frame.w, frame.h);
                    tex_w = frame.w;
                    tex_h = frame.h;
                }
                if (tex) SDL_UpdateTexture(tex, nullptr, frame.px.data(), frame.w * 4);
            }
        }
        {
            std::string s = sh.uart.take_from_fpga();
            for (char c : s) {
                if (c == '\r') continue;
                uart_text += c;
            }
            if (uart_text.size() > 64 * 1024) uart_text.erase(0, uart_text.size() - 48 * 1024);
        }
        {
            std::lock_guard<std::mutex> l(sh.log_mu);
            for (auto& s : sh.log) report.push_back(s);
            sh.log.clear();
        }

        ImGui_ImplSDLRenderer2_NewFrame();
        ImGui_ImplSDL2_NewFrame();
        ImGui::NewFrame();

        const ImGuiViewport* vp = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(vp->WorkPos);
        ImGui::SetNextWindowSize(vp->WorkSize);
        ImGui::Begin("vboard", nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                         ImGuiWindowFlags_NoBringToFrontOnFocus);

        const float side_w = 330.f;
        float io_h = 0;
        io_h += w.leds.empty() ? 0 : 52;
        io_h += (w.sevenseg.present && !w.sevenseg.anodes.empty()) ? 80 : 0;
        io_h += w.switches.empty() ? 0 : 74;
        io_h += w.buttons.empty() ? 0 : 66;
        io_h += w.extra.empty() ? 0 : 66;
        ImVec2 avail = ImGui::GetContentRegionAvail();

        // ---------------------------------------------------------------- left: monitor + board I/O
        ImGui::BeginChild("left", ImVec2(avail.x - side_w, 0), ImGuiChildFlags_None,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        {
            ImVec2 la = ImGui::GetContentRegionAvail();
            float mon_h = std::max(120.f, la.y - io_h - 24);
            ImVec2 p0 = ImGui::GetCursorScreenPos();
            ImDrawList* dl = ImGui::GetWindowDrawList();
            // bezel
            dl->AddRectFilled(p0, {p0.x + la.x, p0.y + mon_h}, IM_COL32(28, 28, 30, 255), 8.f);
            ImVec2 s0{p0.x + 14, p0.y + 14}, s1{p0.x + la.x - 14, p0.y + mon_h - 14};
            dl->AddRectFilled(s0, s1, IM_COL32(0, 0, 0, 255));
            if (frame.status == Frame::Ok && tex) {
                float sw = s1.x - s0.x, shh = s1.y - s0.y;
                float scale = std::min(sw / tex_w, shh / tex_h);  // nearest-neighbour scaling (hint set above)
                float iw = tex_w * scale, ih = tex_h * scale;
                ImVec2 i0{s0.x + (sw - iw) / 2, s0.y + (shh - ih) / 2};
                dl->AddImage(static_cast<ImTextureID>(reinterpret_cast<intptr_t>(tex)), i0, {i0.x + iw, i0.y + ih});
            } else {
                const char* st = status_text(frame);
                std::string sub;
                if (frame.status == Frame::OutOfRange)
                    sub = strprintf("H %.2f kHz   V %.2f Hz   %d lines", frame.hfreq / 1e3, frame.vfreq, frame.lines);
                ImVec2 c{(s0.x + s1.x) / 2, (s0.y + s1.y) / 2};
                ImVec2 ts = ImGui::CalcTextSize(st);
                float bw = std::max(ts.x, ImGui::CalcTextSize(sub.c_str()).x) + 40;
                dl->AddRectFilled({c.x - bw / 2, c.y - 28}, {c.x + bw / 2, c.y + 28}, IM_COL32(20, 30, 80, 255), 4);
                dl->AddRect({c.x - bw / 2, c.y - 28}, {c.x + bw / 2, c.y + 28}, IM_COL32(120, 140, 220, 255), 4);
                dl->AddText({c.x - ts.x / 2, c.y - (sub.empty() ? ts.y / 2 : ts.y)}, IM_COL32(230, 230, 240, 255), st);
                if (!sub.empty()) {
                    ImVec2 ss = ImGui::CalcTextSize(sub.c_str());
                    dl->AddText({c.x - ss.x / 2, c.y + 4}, IM_COL32(180, 190, 220, 255), sub.c_str());
                }
            }
            // power LED
            dl->AddCircleFilled({p0.x + la.x - 24, p0.y + mon_h - 7}, 3.f,
                                frame.status == Frame::Ok ? IM_COL32(60, 220, 90, 255) : IM_COL32(230, 160, 40, 255));
            ImGui::Dummy(ImVec2(la.x, mon_h + 6));

            // LEDs
            if (!w.leds.empty()) {
                ImVec2 o = ImGui::GetCursorScreenPos();
                float step = std::min(44.f, (la.x - 10) / static_cast<float>(w.leds.size()));
                for (size_t i = 0; i < w.leds.size(); ++i) {
                    size_t idx = w.leds.size() - 1 - i;  // highest on the left, like the boards
                    float x = o.x + 10 + i * step + step / 2;
                    bool wired = !w.leds[idx].binds.empty();
                    dl->AddCircleFilled({x, o.y + 12}, 8.f, led_color(sh.leds.get(idx)));
                    if (!wired) dl->AddCircle({x, o.y + 12}, 8.f, IM_COL32(80, 80, 80, 255));
                    ImVec2 ts = ImGui::CalcTextSize(w.leds[idx].name.c_str());
                    dl->AddText({x - ts.x / 2, o.y + 24}, IM_COL32(150, 150, 150, 255), w.leds[idx].name.c_str());
                }
                ImGui::Dummy(ImVec2(la.x, 52));
            }
            // 7-segment
            if (w.sevenseg.present && !w.sevenseg.anodes.empty()) {
                ImVec2 o = ImGui::GetCursorScreenPos();
                size_t nd = w.sevenseg.anodes.size();
                float dw = 30, dh = 50, gap = 16;
                dl->AddRectFilled({o.x + 6, o.y}, {o.x + 16 + nd * (dw + gap), o.y + dh + 20}, IM_COL32(15, 15, 15, 255), 4);
                for (size_t i = 0; i < nd; ++i) {
                    size_t d = nd - 1 - i;  // digit 0 is rightmost
                    float segb[8];
                    for (int s = 0; s < 8; ++s) segb[s] = sh.seg.get(d * 8 + static_cast<size_t>(s));
                    draw_digit(dl, {o.x + 16 + i * (dw + gap), o.y + 10}, dw, dh, segb);
                }
                ImGui::Dummy(ImVec2(la.x, 80));
            }
            // Switches
            if (!w.switches.empty()) {
                ImVec2 o = ImGui::GetCursorScreenPos();
                uint64_t sw = sh.switches.load();
                float step = std::min(44.f, (la.x - 10) / static_cast<float>(w.switches.size()));
                for (size_t i = 0; i < w.switches.size(); ++i) {
                    size_t idx = w.switches.size() - 1 - i;
                    float x = o.x + 10 + i * step + (step - 18) / 2;
                    bool on = (sw >> idx) & 1;
                    ImGui::SetCursorScreenPos({x, o.y});
                    ImGui::PushID(static_cast<int>(idx));
                    if (ImGui::InvisibleButton("sw", {18, 36})) toggle_switch(static_cast<int>(idx));
                    if (ImGui::IsItemHovered()) {
                        std::string tip = w.switches[idx].name;
                        if (!w.switches[idx].key.empty()) tip += "  key: " + w.switches[idx].key;
                        tip += w.switches[idx].binds.empty() ? "\n(not wired)" : "\n-> " + w.switches[idx].binds[0].str();
                        ImGui::SetTooltip("%s", tip.c_str());
                    }
                    ImGui::PopID();
                    bool wired = !w.switches[idx].binds.empty();
                    dl->AddRectFilled({x, o.y}, {x + 18, o.y + 36}, IM_COL32(50, 50, 55, 255), 3);
                    float ky = on ? o.y + 3 : o.y + 19;
                    dl->AddRectFilled({x + 3, ky}, {x + 15, ky + 14},
                                      on ? IM_COL32(235, 235, 235, 255) : IM_COL32(150, 150, 150, 255), 2);
                    if (!wired) dl->AddRect({x, o.y}, {x + 18, o.y + 36}, IM_COL32(90, 60, 60, 255), 3);
                    ImVec2 ts = ImGui::CalcTextSize(w.switches[idx].name.c_str());
                    dl->AddText({x + 9 - ts.x / 2, o.y + 40}, IM_COL32(150, 150, 150, 255), w.switches[idx].name.c_str());
                }
                ImGui::SetCursorScreenPos({o.x, o.y + 74});
                ImGui::Dummy(ImVec2(1, 0));
            }
            // Buttons
            if (!w.buttons.empty()) {
                ImVec2 o = ImGui::GetCursorScreenPos();
                uint64_t now_pressed = 0;
                for (size_t i = 0; i < w.buttons.size(); ++i) {
                    float x = o.x + 10 + i * 64;
                    ImGui::SetCursorScreenPos({x, o.y});
                    ImGui::PushID(1000 + static_cast<int>(i));
                    ImGui::InvisibleButton("btn", {40, 40});
                    bool active = ImGui::IsItemActive();
                    if (ImGui::IsItemHovered()) {
                        std::string tip = w.buttons[i].name;
                        if (!w.buttons[i].key.empty()) tip += "  key: " + w.buttons[i].key + " (hold)";
                        tip += w.buttons[i].binds.empty() ? "\n(not wired)" : "\n-> " + w.buttons[i].binds[0].str();
                        ImGui::SetTooltip("%s", tip.c_str());
                    }
                    ImGui::PopID();
                    if (active) now_pressed |= 1ull << i;
                    bool down = ((mouse_buttons | key_buttons) >> i) & 1;
                    dl->AddRectFilled({x, o.y}, {x + 40, o.y + 40}, IM_COL32(60, 60, 64, 255), 4);
                    dl->AddCircleFilled({x + 20, o.y + 20}, down ? 12.f : 14.f,
                                        down ? IM_COL32(90, 90, 95, 255) : IM_COL32(25, 25, 28, 255));
                    ImVec2 ts = ImGui::CalcTextSize(w.buttons[i].name.c_str());
                    dl->AddText({x + 20 - ts.x / 2, o.y + 44}, IM_COL32(150, 150, 150, 255), w.buttons[i].name.c_str());
                }
                mouse_buttons = now_pressed;
                ImGui::SetCursorScreenPos({o.x, o.y + 66});
                ImGui::Dummy(ImVec2(1, 0));
            }
            // Other pins: constrained pins without a board peripheral (Pmod, RGB LED, ...)
            if (!w.extra.empty()) {
                ImVec2 o = ImGui::GetCursorScreenPos();
                dl->AddText({o.x + 10, o.y}, IM_COL32(150, 150, 150, 255), "Other pins");
                uint64_t ex = sh.extra_in.load();
                float x = o.x + 10;
                for (size_t i = 0; i < w.extra.size() && i < 64; ++i) {
                    const auto& e = w.extra[i];
                    int dir = i < sh.extra_dir.size() ? sh.extra_dir[i] : 0;
                    ImVec2 ts = ImGui::CalcTextSize(e.name.c_str());
                    float cw = std::max(ts.x, 18.f) + 12;
                    if (x + cw > o.x + la.x) break;
                    float cx = x + cw / 2, y = o.y + 18;
                    if (dir == 1) {  // design input: toggle
                        bool on = (ex >> i) & 1;
                        ImGui::SetCursorScreenPos({cx - 9, y});
                        ImGui::PushID(2000 + static_cast<int>(i));
                        if (ImGui::InvisibleButton("x", {18, 24})) {
                            sh.extra_in.fetch_xor(1ull << i);
                            bump_inputs();
                        }
                        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s on pin %s (design input, click to toggle)", e.name.c_str(), e.pin.c_str());
                        ImGui::PopID();
                        dl->AddRectFilled({cx - 9, y}, {cx + 9, y + 24}, IM_COL32(50, 50, 55, 255), 3);
                        float ky = on ? y + 2 : y + 12;
                        dl->AddRectFilled({cx - 6, ky}, {cx + 6, ky + 10}, on ? IM_COL32(235, 235, 235, 255) : IM_COL32(150, 150, 150, 255), 2);
                    } else {  // design output (or unconnected): indicator
                        dl->AddCircleFilled({cx, y + 12}, 7.f, dir == 2 ? led_color(sh.extra_out.get(i)) : IM_COL32(40, 40, 40, 255));
                        ImGui::SetCursorScreenPos({cx - 8, y + 4});
                        ImGui::PushID(3000 + static_cast<int>(i));
                        ImGui::InvisibleButton("o", {16, 16});
                        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s on pin %s (%s)", e.name.c_str(), e.pin.c_str(), dir == 2 ? "design output" : "not connected");
                        ImGui::PopID();
                    }
                    dl->AddText({cx - ts.x / 2, y + 28}, IM_COL32(150, 150, 150, 255), e.name.c_str());
                    x += cw;
                }
                ImGui::SetCursorScreenPos({o.x, o.y + 66});
                ImGui::Dummy(ImVec2(1, 0));
            }
        }
        ImGui::EndChild();
        ImGui::SameLine();

        // ---------------------------------------------------------------- right: controls
        ImGui::BeginChild("side", ImVec2(0, 0), ImGuiChildFlags_Borders);
        {
            ImGui::TextUnformatted(w.board.c_str());
            ImGui::Separator();
            bool paused = sh.paused.load();
            if (sh.finished) ImGui::TextColored({1, 0.6f, 0.3f, 1}, "$finish reached");
            if (ImGui::Button(paused ? "Run (F5)" : "Pause (F5)", {150, 0})) sh.paused = !paused;
            ImGui::SameLine();
            if (ImGui::Button("Restart (F8)", {-1, 0})) sh.restart = true;
            if (ImGui::Button("Step clock (F6)", {150, 0})) sh.step_clocks++;
            ImGui::SameLine();
            if (ImGui::Button("Step frame (F7)", {-1, 0})) sh.step_frames++;
            if (sh.ps2_wired) {
                ImGui::Checkbox("Keyboard -> PS/2", &ps2_capture);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("On: your keyboard is the board's PS/2 keyboard (F5-F8 stay run controls).\n"
                                      "Off: keys toggle switches and press buttons.");
            }
            bool rt = sh.realtime.load();
            if (ImGui::Checkbox("Real time", &rt)) sh.realtime = rt;
            ImGui::SameLine();
            bool tr = sh.tracing.load();
            if (ImGui::Checkbox("FST trace", &tr)) sh.trace_request = tr ? 1 : 2;

            ImGui::Separator();
            double t = static_cast<double>(sh.sim_ps.load()) * 1e-12;
            ImGui::Text("Simulated time  %.6f s", t);
            const auto& clocks = sim.clocks();
            if (!clocks.empty())
                ImGui::Text("Clock           %.2f of %.6g MHz", sh.clock_mhz.load(), 1e6 / clocks[0].period_ps);
            ImGui::Text("Speed           %.4fx real time", sh.speed.load());
            ImGui::Text("Monitor         %.1f frames/s", static_cast<double>(frame_times.size()));
            if (frame.status == Frame::Ok) {
                ImGui::Text("Mode            %s", frame.mode.c_str());
                ImGui::Text("H / V           %.3f kHz / %.2f Hz", frame.hfreq / 1e3, frame.vfreq);
                ImGui::Text("Sync polarity   H%c V%c", frame.hs_active_high ? '+' : '-', frame.vs_active_high ? '+' : '-');
            } else {
                ImGui::Text("Monitor         %s", status_text(frame));
            }

            if (w.uart.present) {
                ImGui::Separator();
                ImGui::Text("UART  %d baud", w.uart.baud);
                ImGui::BeginChild("uart", ImVec2(0, 160), ImGuiChildFlags_Borders);
                ImGui::TextUnformatted(uart_text.c_str());
                if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY()) ImGui::SetScrollHereY(1.0f);
                ImGui::EndChild();
                ImGui::SetNextItemWidth(-60);
                bool send = ImGui::InputText("##tx", uart_input, sizeof uart_input, ImGuiInputTextFlags_EnterReturnsTrue);
                ImGui::SameLine();
                send |= ImGui::Button("Send");
                ImGui::Checkbox("append \\r\\n", &uart_newline);
                if (send) {
                    std::string s = uart_input;
                    if (uart_newline) s += "\r\n";
                    sh.uart.push_rx_text(s);
                    uart_input[0] = 0;
                    ImGui::SetKeyboardFocusHere(-1);
                }
            }

            ImGui::Separator();
            if (ImGui::CollapsingHeader("Wiring")) {
                for (auto& [b, what] : w.all_binds()) ImGui::Text("%-14s %s", b.str().c_str(), what.c_str());
            }
            if (ImGui::CollapsingHeader("Log", ImGuiTreeNodeFlags_DefaultOpen)) {
                ImGui::BeginChild("log", ImVec2(0, 0));
                for (auto& l : report) {
                    if (starts_with(l, "warning")) ImGui::TextColored({1, 0.75f, 0.3f, 1}, "%s", l.c_str());
                    else ImGui::TextWrapped("%s", l.c_str());
                }
                ImGui::EndChild();
            }
        }
        ImGui::EndChild();
        ImGui::End();

        ImGui::Render();
        SDL_SetRenderDrawColor(ren, 18, 18, 20, 255);
        SDL_RenderClear(ren);
        ImGui_ImplSDLRenderer2_RenderDrawData(ImGui::GetDrawData(), ren);

        ++ui_frames;
        if (opt.quit_after_frames > 0 && ui_frames >= opt.quit_after_frames) {
            if (!opt.screenshot.empty()) {
                int ww, hh;
                SDL_GetRendererOutputSize(ren, &ww, &hh);
                Frame shot;
                shot.w = ww;
                shot.h = hh;
                shot.px.resize(static_cast<size_t>(ww) * static_cast<size_t>(hh));
                if (SDL_RenderReadPixels(ren, nullptr, SDL_PIXELFORMAT_ARGB8888, shot.px.data(), ww * 4) == 0)
                    write_png(opt.screenshot, shot);
            }
            running = false;
        }
        SDL_RenderPresent(ren);
        if (opt.quit_after_frames > 0) std::this_thread::sleep_for(std::chrono::milliseconds(16));
    }

    sh.quit = true;
    sim_thread.join();

    if (tex) SDL_DestroyTexture(tex);
    ImGui_ImplSDLRenderer2_Shutdown();
    ImGui_ImplSDL2_Shutdown();
    ImGui::DestroyContext();
    SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(win);
    SDL_Quit();
    return 0;
}

}  // namespace vb
