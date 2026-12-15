// Game-free bytecode shape checks (unit-tested in tests/test_core.cpp).
#pragma once
#include <cstdint>

namespace hsp::core {

// True when a compiled Blueprint body (UE 5.4 bytecode, object and property pointers 8 bytes) only copies its
// parameters into the persistent frame and returns: what BP_HalfSwordGameMode_C::ReceiveTick does in the 0.7 builds
// (it stores DeltaSeconds and nothing reads it). Any other instruction (a call, a jump, a write to the actor, an
// ubergraph call) means the body does work and must run. Unknown or cut-off bytes count as work.
inline bool BodyOnlyStoresParams(const uint8_t* b, int32_t n) {
    if (!b || n <= 0) return false;
    constexpr uint8_t kLocalVariable = 0x00, kInstanceVariable = 0x01, kDefaultVariable = 0x02, kReturn = 0x04,
                      kNothing = 0x0B, kLocalOutVariable = 0x48, kEndOfScript = 0x53, kWireTracepoint = 0x5A,
                      kTracepoint = 0x5E, kLetValueOnPersistentFrame = 0x64;
    constexpr int32_t kPtr = 8;
    int32_t i = 0;
    // A value the store or the return may read: a variable (its property pointer follows) or nothing.
    const auto value = [&]() -> bool {
        if (i >= n) return false;
        const uint8_t op = b[i++];
        if (op == kNothing) return true;
        if (op == kLocalVariable || op == kInstanceVariable || op == kDefaultVariable || op == kLocalOutVariable) {
            if (n - i < kPtr) return false;
            i += kPtr;
            return true;
        }
        return false;
    };
    bool returned = false;
    while (i < n) {
        const uint8_t op = b[i++];
        if (op == kEndOfScript) return i == n && returned;
        if (returned) return false;   // nothing but the end may follow the return
        if (op == kWireTracepoint || op == kTracepoint) continue;
        if (op == kLetValueOnPersistentFrame) {
            if (n - i < kPtr) return false;
            i += kPtr;
            if (!value()) return false;
            continue;
        }
        if (op == kReturn) {
            if (!value()) return false;
            returned = true;
            continue;
        }
        return false;
    }
    return false;
}

}  // namespace hsp::core
