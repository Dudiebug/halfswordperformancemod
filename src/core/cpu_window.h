#pragma once
#include <cstdint>

namespace hsp::core {
struct CpuRequest {
    uint64_t id = 0;
    double endMs = 0, frameMs = 0;
    uint32_t gameThread = 0;
    bool active = false;
};

struct CpuWindow {
    CpuRequest last{};
    double sampledMs = 0;
    // A zero-average request seeds the baseline after a switch. A missed request breaks the interval too.
    double Advance(CpuRequest request, double now) {
        const bool paired = last.id && request.id == last.id + 1 && request.active == last.active &&
            request.gameThread == last.gameThread && request.frameMs > 0 &&
            request.endMs > sampledMs && now >= request.endMs;
        const double span = paired ? now - sampledMs : 0;
        last = request;
        sampledMs = now;
        return span;
    }
};
}  // namespace hsp::core
