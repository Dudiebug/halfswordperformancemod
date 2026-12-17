// Game-free bytecode shape checks (unit-tested in tests/test_core.cpp).
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>

namespace hsp::core {

struct TickCopy {
    uint64_t slot = 0, delta = 0;   // addresses of the two independently verified FloatProperties
    const uint8_t* graph = nullptr;
    int32_t graphBytes = 0;
};

// UE 5.4 on Win64. Only an empty return or one local DeltaSeconds copy into an unused persistent slot
// qualifies. Never follow a pointer taken from script bytes. Unknown shapes run through the VM.
inline bool BodyOnlyStoresParams(const uint8_t* b, int32_t n, TickCopy known = {}) {
    if (!b || n < 3) return false;
    constexpr uint8_t local = 0x00, ret = 0x04, nothing = 0x0B, end = 0x53, wire = 0x5A, trace = 0x5E, store = 0x64;
    int32_t i = 0;
    auto skipTrace = [&] { while (i < n && (b[i] == trace || b[i] == wire)) ++i; };
    skipTrace();
    if (i < n && b[i] == store) {
        if (n - i < 21 || !known.slot || !known.delta || known.slot == known.delta ||
            !known.graph || known.graphBytes < 1 || known.graph[known.graphBytes - 1] != end) return false;
        if (b[i + 9] != local || std::memcmp(b + i + 1, &known.slot, 8) || std::memcmp(b + i + 10, &known.delta, 8))
            return false;
        // A reference anywhere in the ubergraph could consume the stored value. False positives only cost a tick.
        const auto* limit = known.graph + known.graphBytes;
        if (std::search(known.graph, limit, b + i + 1, b + i + 9) != limit) return false;
        i += 18;
        skipTrace();
    }
    return n - i == 3 && b[i] == ret && b[i + 1] == nothing && b[i + 2] == end;
}

constexpr bool SkipTick(bool verified, bool active, bool enabled) {
    return verified && active && enabled;
}

}  // namespace hsp::core
