#pragma once

#include <cstdint>

namespace hsp::core {

// Reflection can tell us that a queue is empty, busy, or unavailable. A known busy queue is safe for a
// different component, while an unavailable result is never safe to treat as idle.
enum class ArmorQuery { Unknown, Idle, Busy };

inline bool ArmorCanTouch(ArmorQuery busy, ArmorQuery paint, bool piecePainted) {
    return busy == ArmorQuery::Idle && paint != ArmorQuery::Unknown && !piecePainted;
}

inline bool ArmorPaintOverrideWanted(bool active, bool vertexPaint) { return active && !vertexPaint; }

// Only flags that started on can be owned. Successful restores are never replayed on a retry.
struct ArmorOverrides {
    bool leader = false, shadowOff = false, rtOff = false;
    float scale = 0;

    bool Owned() const { return leader || scale > 0 || shadowOff || rtOff; }

    template<class Detach, class Bounds, class Shadow, class RayTracing>
    bool Restore(Detach detach, Bounds bounds, Shadow shadow, RayTracing rayTracing) {
        if (leader && detach()) leader = false;
        if (scale > 0 && bounds(scale)) scale = 0;
        if (shadowOff && shadow()) shadowOff = false;
        if (rtOff && rayTracing()) rtOff = false;
        return !Owned();
    }
};

inline bool ValidArmorArray(int32_t num, int32_t max, bool hasData, int32_t limit) {
    return num >= 0 && max >= 0 && num <= max && num <= limit && (num == 0 || hasData);
}

// Pass runs at 250 ms. Stable fighters therefore enumerate components at most once per second;
// immediate invalidation and a bounded retry still take the next eligible pass.
inline bool UroScanDue(bool want, bool immediate, bool scanned, int64_t pass, int64_t retryAt, int64_t lastScan) {
    return want && (immediate || (pass >= retryAt && (!scanned || pass >= lastScan + 4)));
}

}  // namespace hsp::core
