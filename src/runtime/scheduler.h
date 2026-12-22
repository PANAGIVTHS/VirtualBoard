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

    void reset() {
        k = 0;
        level = false;
        rising_edges = 0;
        for (auto& t : targets) t.set(false);
        next = edge_time();
    }
    uint64_t edge_time() const {
        double t = first_ps + static_cast<double>(k) * period_ps + (level ? high_ps : 0.0);
        return static_cast<uint64_t>(std::llround(t));
    }
    // Apply the edge at `next` and schedule the following one.
    void toggle() {
        level = !level;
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

    void reset() {
        now = 0;
        for (auto& c : clocks) c.reset();
    }
    uint64_t next_time() const {
        uint64_t t = std::numeric_limits<uint64_t>::max();
        for (auto& c : clocks)
            if (c.next < t) t = c.next;
        for (auto& e : events)
            if (e.time < t) t = e.time;
        return t;
    }
    // Apply everything due at `t`. Returns false when nothing is scheduled.
    bool advance_to(uint64_t t) {
        if (t == std::numeric_limits<uint64_t>::max()) return false;
        for (auto& c : clocks)
            while (c.next == t) c.toggle();
        for (size_t i = 0; i < events.size();) {
            if (events[i].time <= t) {
                events[i].pin.set(events[i].value);
                events.erase(events.begin() + static_cast<long>(i));
            } else {
                ++i;
            }
        }
        now = t;
        return true;
    }
};

}  // namespace vb
