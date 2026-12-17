// Small policies shared by the render pass and its offline tests.
#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace hsp::core::render_scan {

// Empty decal scans are useful while a level is settling, but a level with no fighter decals should not pay for a
// component walk every 250 ms. A discovery event calls Due(true), and the capped skip keeps a periodic fallback.
class EmptyScanBackoff {
public:
    static constexpr int kWarmupEmptyScans = 4;
    // Passes run every 250 ms. Seven skipped passes keeps a new decal on an existing fighter below two seconds.
    static constexpr int kMaxSkipPasses = 7;

    bool Due(bool immediate = false) {
        if (immediate) {
            skip_ = 0;
            return true;
        }
        if (skip_ > 0) {
            --skip_;
            return false;
        }
        return true;
    }

    void Result(size_t found) {
        if (found != 0) {
            emptyScans_ = 0;
            skip_ = 0;
            return;
        }
        if (emptyScans_ < kWarmupEmptyScans + 6)
            ++emptyScans_;
        if (emptyScans_ < kWarmupEmptyScans) return;
        const int shift = std::min(emptyScans_ - kWarmupEmptyScans, 5);
        skip_ = std::min(kMaxSkipPasses, 1 << shift);
    }

    void Reset() { emptyScans_ = 0; skip_ = 0; }
    int emptyScans() const { return emptyScans_; }
    int skipPasses() const { return skip_; }

private:
    int emptyScans_ = 0;
    int skip_ = 0;
};

// Reflection identities are stronger than a raw pointer. The engine can reuse an address after garbage collection, so a
// cached material is usable only when its object-array slot and class still agree with the cached values.
template<class T, class C>
struct Identity {
    T object{};
    int32_t index = -1;
    C cls{};
};

template<class T, class C>
inline bool SameIdentity(const Identity<T, C>& a, const Identity<T, C>& b) {
    return a.object && a.object == b.object && a.index >= 0 && a.index == b.index && a.cls && a.cls == b.cls;
}

// Even unchanged identities get a fresh name check every eight seconds.
constexpr bool ReuseClassification(bool sameChain, uint64_t classified, uint64_t now) {
    return sameChain && now - classified < 32;
}

}  // namespace hsp::core::render_scan
