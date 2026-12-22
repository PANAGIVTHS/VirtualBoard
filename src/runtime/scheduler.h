// Picosecond clock scheduler: every clock toggles at its exact period; all edges that fall on
// the same instant are applied together before a single eval().
#pragma once

#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

#include "runtime/pins.h"

namespace vb {

struct SimClock {
    std::string name;
    double period_ps = 0;
    double high_ps = 0;   // duty * period
    double first_ps = 0;  // time of the first rising edge
    std::vector<PinRef> targets;

    // state
    uint64_t k = 0;  // index of the next rising edge
    bool level = false;
    uint64_t next = 0;
    uint64_t rising_edges = 0;

    // Falling-edge skipping (see Sim::step): calibration state and the recorded state change.
    enum class Skip { Calibrating, Yes, No } skip = Skip::Calibrating;
    int calib_count = 0;
    int calib_restarts = 0;
    bool exact_fall_skip = false;  // every target is a port the model proved falling-edge inert
    std::vector<std::pair<uint32_t, uint8_t>> fall_writes;  // (byte offset in model state, value)

    void reset() {
        prepare();
        k = 0;
        level = false;
        rising_edges = 0;
        for (auto& t : targets) t.set(false);
        next = edge_time();
    }
    uint64_t edge_time() const {
        if (exact_) return first_i_ + k * period_i_ + (level ? high_i_ : 0);
        double t = first_ps + static_cast<double>(k) * period_ps + (level ? high_ps : 0.0);
        return static_cast<uint64_t>(std::llround(t));
    }
    // Integer fast path when period, high time and first edge are whole picoseconds.
    void prepare() {
        auto whole = [](double v) { return v >= 0 && std::fabs(v - std::round(v)) < 1e-9; };
        exact_ = whole(period_ps) && whole(high_ps) && whole(first_ps);
        period_i_ = static_cast<uint64_t>(std::llround(period_ps));
        high_i_ = static_cast<uint64_t>(std::llround(high_ps));
        first_i_ = static_cast<uint64_t>(std::llround(first_ps));
    }
    bool exact_ = false;
    uint64_t period_i_ = 0, high_i_ = 0, first_i_ = 0;
    // Apply the edge at `next` and schedule the following one.
    void toggle() {
        level = !level;
        if (targets.size() == 1) targets[0].set(level);
        else
            for (auto& t : targets) t.set(level);
        if (level) {
            ++rising_edges;
        } else {
            ++k;
        }
        next = edge_time();
    }
};

struct SimEvent {
    uint64_t time;
    PinRef pin;
    bool value;
    std::string what;
};

class Scheduler {
public:
    std::vector<SimClock> clocks;
    std::vector<SimEvent> events;  // one-shot pin changes (e.g. MMCM LOCKED)
    uint64_t now = 0;

private:
    uint64_t next_ = std::numeric_limits<uint64_t>::max();

public:

    void reset() {
        now = 0;
        for (auto& c : clocks) c.reset();
        recompute();
    }
    // Earliest pending edge or event. Cached: recomputed by advance_to() and add_event().
    uint64_t next_time() const { return next_; }
    void recompute() {
        uint64_t t = std::numeric_limits<uint64_t>::max();
        for (auto& c : clocks)
            if (c.next < t) t = c.next;
        for (auto& e : events)
            if (e.time < t) t = e.time;
        next_ = t;
    }
    void add_event(SimEvent e) {
        events.push_back(std::move(e));
        recompute();
    }
    // What happened in the last advance_to(): when the slot held exactly one edge and it was a
    // falling edge, `lone_falling` is that clock's index, otherwise -1.
    int lone_falling = -1;

    // Apply everything due at `t`. Returns false when nothing is scheduled.
    bool advance_to(uint64_t t) {
        if (t == std::numeric_limits<uint64_t>::max()) return false;
        // Fast path: a single clock, no one-shot events (the usual board-clock-only design).
        if (clocks.size() == 1 && events.empty()) {
            SimClock& c = clocks[0];
            c.toggle();
            lone_falling = c.level ? -1 : 0;
            next_ = c.next;
            now = t;
            return true;
        }
        int edges = 0, falling = -1;
        uint64_t nt = std::numeric_limits<uint64_t>::max();
        for (size_t i = 0; i < clocks.size(); ++i) {
            auto& c = clocks[i];
            while (c.next == t) {
                c.toggle();
                ++edges;
                if (!c.level) falling = static_cast<int>(i);
            }
            if (c.next < nt) nt = c.next;
        }
        bool any_event = false;
        if (!events.empty())
        for (size_t i = 0; i < events.size();) {
            if (events[i].time <= t) {
                events[i].pin.set(events[i].value);
                events.erase(events.begin() + static_cast<long>(i));
                any_event = true;
            } else {
                ++i;
            }
        }
        for (auto& e : events)
            if (e.time < nt) nt = e.time;
        next_ = nt;
        lone_falling = (edges == 1 && falling >= 0 && !any_event) ? falling : -1;
        now = t;
        return true;
    }
};

}  // namespace vb
