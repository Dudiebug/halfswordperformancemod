// Game-free part of the end-of-frame crash fix (frame_end_fix; src/patches.cpp applies it, tests/test_core.cpp tests it).
//
// The game crashes at exe+0x11533B1 (EXCEPTION_ACCESS_VIOLATION on the game thread, often on a hard hit) in the
// engine's UWorld::SendAllEndOfFrameUpdates. That function walks the set of components that need a sync before the
// frame ends (World+0x278) and calls each one's OnPreEndOfFrameSync. The loop takes its end index once, before it starts,
// and stops only when the iterator EQUALS it. When a component joins the set during the walk (the set grows), the
// iterator stops at the new size instead, never meets the old end, and walks on past the set's bit array one dword per
// turn until it reads an unmapped page (a report's registers: 11 bits, word 0x3B56). Development builds of the engine
// catch this with "container changed during iteration"; the shipping exe has no such check.
//
// The fix changes the loop's exit test (16 bytes) to compare against the set's live size instead:
//   game:  cmp ecx,r14d / jne body / cmp [rbp-70h],r15 / jne body / cmp rax,rdi / je exit
//   fixed: cmp ecx,[rdi+28h] / jl body / jmp exit / 9-byte nop
// rdi holds the set (non-volatile, untouched in the loop) and [rdi+28h] is its bit array's NumBits, the field the iterator
// itself stops at. With no component added the loop runs exactly as before (its end is NumBits, and the array and set
// checks are always true); with one added, that component gets its sync and its flag cleared in the same walk, and the
// set is emptied after, as usual (what the loop does with a correct end; not checked against the engine's source).
// Plan B, if a crash elsewhere follows: keep the old end but stop at or past it (41 3B CE 7C 0B EB 4A + nop9), which
// skips a component added mid-walk (its flag stays set until it unregisters).
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>

namespace hsp::core::frame_end {

// The loop from 0x37388DA to 0x373893C in the exe of builds 26641406 to 26820056 (one match in .text). The 16 bytes
// changed and the rel32 of the iterator's call are wildcards, so the code is found whether or not it is fixed already.
inline constexpr const char* kPattern =
    "4C 8B 74 24 58 49 C1 EE 20 48 63 4D 9C 48 8B 45 80 ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? 48 8B 00 48 03 C9 "
    "48 8B 1C C8 48 85 DB 74 1F 8B 43 08 C1 E8 1E F6 D0 A8 01 74 0C 48 8B 03 48 8B CB FF 90 10 03 00 00 80 A3 8C 00 00 "
    "00 FB 8B 45 8C 48 8D 4D 88 F7 D0 21 45 98 E8 ?? ?? ?? ?? EB A7";
inline constexpr size_t kOffset = 0x11;   // the exit test's place in the pattern (exe+0x37388EB)
inline constexpr size_t kSize = 16;
inline constexpr uint8_t kGame[kSize] = {0x41, 0x3B, 0xCE, 0x75, 0x0B, 0x4C, 0x39, 0x7D, 0x90, 0x75, 0x05, 0x48, 0x3B, 0xC7, 0x74, 0x41};
inline constexpr uint8_t kFixed[kSize] = {0x3B, 0x4F, 0x28, 0x7C, 0x0B, 0xEB, 0x4A, 0x66, 0x0F, 0x1F, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00};

enum class State { Game, Fixed, Other };   // Other: neither (another mod changed them): leave them alone

inline State Look(const uint8_t* at) {
    if (std::memcmp(at, kGame, kSize) == 0) return State::Game;
    if (std::memcmp(at, kFixed, kSize) == 0) return State::Fixed;
    return State::Other;
}

// The bytes to write to get `want` from what is there now, or nullptr when nothing is to be written.
inline const uint8_t* ToWrite(State now, bool want) {
    if (now == State::Game && want) return kFixed;
    if (now == State::Fixed && !want) return kGame;
    return nullptr;
}


// ---------------------------------------------------------------------------------------------------------------------
// v2 (0.7.3, `frame_end_fix=1` with `frame_end_drain=1`, the default): the whole walk, not just its exit test.
//
// v1 stops the walk at the set's live end, but the callbacks still run while the game's iterator walks the live set,
// so anything a callback does to the set (a dismembered part removed or added, a nested sync that empties it) lands
// under the iterator. HSMMod reports also crash one step earlier, inside the walk: exe+0x373890A (the component's
// flags read from a pointer that is not a component) and exe+0x373891C (its OnPreEndOfFrameSync called through a bad
// vtable). None of those reports ran v1 (0.7.2 was never public), so whether v1 already stops them is not known.
//
// v2 replaces the 89 bytes of the walk (exe+0x37388E3 .. +0x373893B, the loop head to its jump back) with a call into
// this mod and a jump to the game's own code after the loop (exe+0x373893C, which empties the set when it is not empty):
//   mov rcx,rdi / mov rax,<Drain> / call rax / jmp exe+0x373893C / nops
// Drain (core/frame_end_drain.h) copies the set's members out first and runs the callbacks from that copy, so the
// set can change under a callback without the walk reading it. Nothing branches into those bytes from outside them
// (tools/check_frame_end_fix.py checks every branch of the function's code), and no scratch register is read after the
// loop before it is written again (checked by hand on builds 26641406 and 26820056).
inline constexpr const char* kPatternV2 =
    "4C 8B 74 24 58 49 C1 EE 20 "
    "?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? "
    "?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? "
    "?? ?? ?? ?? ?? ?? ?? ?? ?? "
    "8B 47 08 4C 8B BC 24 C8 01 00 00 3B 47 34 74 2C 48 8B CF E8 ?? ?? ?? ?? 8B 47 0C 44 89 67 08 85 C0 79 0A 33 D2 48 8B CF "
    "E8 ?? ?? ?? ?? C7 47 30 FF FF FF FF 44 89 67 34 44 89 67 28";
inline constexpr size_t kV2Offset = 9;      // the walk's first byte in kPatternV2 (exe+0x37388E3)
inline constexpr size_t kV2Size = 0x59;     // 89 bytes, up to the game's code after the loop (exe+0x373893C)
inline constexpr size_t kV2V1At = 8;        // where v1's 16 bytes sit inside these 89
// The game's 89 bytes; the rel32 of the iterator's call (offset 0x53) is build dependent.
inline constexpr const char* kGameWalk =
    "48 63 4D 9C 48 8B 45 80 41 3B CE 75 0B 4C 39 7D 90 75 05 48 3B C7 74 41 48 8B 00 48 03 C9 48 8B 1C C8 48 85 DB 74 1F "
    "8B 43 08 C1 E8 1E F6 D0 A8 01 74 0C 48 8B 03 48 8B CB FF 90 10 03 00 00 80 A3 8C 00 00 00 FB 8B 45 8C 48 8D 4D 88 F7 "
    "D0 21 45 98 E8 ?? ?? ?? ?? EB A7";

// The v2 bytes for a Drain function at `drain`.
inline void MakeV2(uint64_t drain, uint8_t out[kV2Size]) {
    std::memset(out, 0x90, kV2Size);
    const uint8_t head[3] = {0x48, 0x89, 0xF9};   // mov rcx, rdi (the set)
    std::memcpy(out, head, 3);
    out[3] = 0x48; out[4] = 0xB8;                  // mov rax, imm64
    std::memcpy(out + 5, &drain, 8);
    out[13] = 0xFF; out[14] = 0xD0;                // call rax
    out[15] = 0xEB; out[16] = uint8_t(kV2Size - 17);   // jmp to the end of the 89 bytes (0x48)
}

enum class Walk { Game, V1, V2, Other };   // Other: a v2 of another Drain, or bytes another mod wrote

inline bool GameWalkMatches(const uint8_t* at) {
    size_t i = 0;
    for (const char* p = kGameWalk; *p && i < kV2Size; ++i) {
        while (*p == ' ') ++p;
        if (p[0] != '?') {
            const unsigned v = unsigned(std::strtoul(std::string(p, 2).c_str(), nullptr, 16));
            if (at[i] != v) return false;
        }
        p += 2;
    }
    return i == kV2Size;
}

inline Walk LookWalk(const uint8_t* at, uint64_t drain) {
    uint8_t v2[kV2Size];
    MakeV2(drain, v2);
    if (std::memcmp(at, v2, kV2Size) == 0) return Walk::V2;
    if (GameWalkMatches(at)) return Walk::Game;
    uint8_t copy[kV2Size];
    std::memcpy(copy, at, kV2Size);
    if (std::memcmp(copy + kV2V1At, kFixed, kSize) == 0) {
        std::memcpy(copy + kV2V1At, kGame, kSize);
        if (GameWalkMatches(copy)) return Walk::V1;
    }
    return Walk::Other;
}

}  // namespace hsp::core::frame_end
