// Game-free part of frame_end_fix v2 (core/frame_end_patch.h has the patch; src/patches.cpp calls this from the game's
// end-of-frame loop; tests/test_core.cpp runs it on a made-up set).
//
// The set is ComponentsThatNeedPreEndOfFrameSync (World+0x278), a TSet<UActorComponent*>. The layout below is what
// the game's own walk reads (exe+0x37388E3 .. +0x373893B and the iterator at exe+0x1153390):
//   +0x00 element data (16 bytes an element, the component pointer first), +0x08 ArrayNum,
//   +0x10 the allocation bits inline (4 dwords), +0x20 the bits on the heap (null while inline), +0x28 NumBits.
// A component: +0x08 ObjectFlags (bit 30 = garbage: the game skips the call but still clears the mark),
// +0x8C bit 2 = marked for the sync, vtable slot 0x310 = OnPreEndOfFrameSync.
//
// What the game does: for each member in slot order, if not garbage call OnPreEndOfFrameSync, then clear the mark;
// afterwards the set is emptied. A callback can change the set while the game's iterator walks it; that is where
// the crashes are. Drain instead copies the members out, then runs the callbacks from the copy, checking before each
// one that the component is still in the set at the same slot and still marked (one a callback removed is skipped,
// as the game's walk skips it). Members added during a pass are picked up by the next pass, so every member gets its
// sync and its mark cleared before the game empties the set (a mark left set would stop the component from ever
// joining the set again). It never frees, adds or removes anything itself: emptying stays the game's own code.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

namespace hsp::core::frame_end {

inline constexpr size_t kSetData = 0x00, kSetBitsInline = 0x10, kSetBitsHeap = 0x20, kSetNumBits = 0x28;
inline constexpr size_t kElementSize = 16;
inline constexpr size_t kCompFlags = 0x08, kCompMark = 0x8C;
inline constexpr uint8_t kMarkBit = 0x04;
inline constexpr uint32_t kGarbageFlag = 0x40000000;
inline constexpr size_t kSyncSlot = 0x310 / 8;
inline constexpr int kMaxPasses = 16;           // members a callback adds are synced in the next pass; this many at most
inline constexpr int32_t kMaxBits = 1 << 20;    // a NumBits past this is not a set this code understands

struct DrainStats {
    int passes = 0;       // passes that found work (1 = nothing joined the set during the callbacks)
    int synced = 0;       // callbacks run
    int notObjects = 0;   // members that were not live objects (left alone; the game would have crashed on them)
    bool capped = false;  // kMaxPasses reached: the rest had their mark cleared without a callback
    bool badSet = false;  // the set's header did not make sense: nothing done (the game then empties it)
};

template <class T> inline T Get(const void* base, size_t off) { T v; std::memcpy(&v, static_cast<const uint8_t*>(base) + off, sizeof v); return v; }

// The member at slot i of the set as it is now, or nullptr (no such slot, or the slot is free).
inline uint8_t* MemberAt(const uint8_t* set, int32_t i) {
    const int32_t bits = Get<int32_t>(set, kSetNumBits);
    if (i < 0 || i >= bits) return nullptr;
    const uint32_t* heap = Get<const uint32_t*>(set, kSetBitsHeap);
    const uint32_t* words = heap ? heap : reinterpret_cast<const uint32_t*>(set + kSetBitsInline);
    if (!(words[i >> 5] & (1u << (i & 31)))) return nullptr;
    const uint8_t* data = Get<const uint8_t*>(set, kSetData);
    return data ? Get<uint8_t*>(data, size_t(i) * kElementSize) : nullptr;
}

// isObject(const uint8_t*): the pointer is a live object, checked before any of the component's fields are read.
// isObject itself reads the object index at +0x0C, so the pointer must be mapped: an allocated slot holds what the
// engine stored there. What the HSMMod reports crashed on is caught before that read: exe+0x373890A read 0x7, i.e.
// the {-1,-1} free-list link of a slot removed during the walk (MemberAt re-checks the slot's bit right before use,
// and a pointer that size fails the shape test); exe+0x373891C called through a vtable of -1, a freed component
// (still mapped memory; its object array slot no longer points at it).
// sync(uint8_t*): runs the component's OnPreEndOfFrameSync.
// batch: reused between calls so a frame allocates nothing.
template <class IsObject, class Sync>
DrainStats Drain(uint8_t* set, std::vector<std::pair<int32_t, uint8_t*>>& batch, IsObject isObject, Sync sync) {
    DrainStats st;
    for (int pass = 0; pass < kMaxPasses; ++pass) {
        const int32_t bits = Get<int32_t>(set, kSetNumBits);
        if (bits < 0 || bits > kMaxBits || (bits > 0 && !Get<const uint8_t*>(set, kSetData))) { st.badSet = true; return st; }
        batch.clear();
        for (int32_t i = 0; i < bits; ++i) {
            uint8_t* c = MemberAt(set, i);
            if (!c) continue;
            if (!isObject(c)) { if (pass == 0) ++st.notObjects; continue; }
            if (c[kCompMark] & kMarkBit) batch.emplace_back(i, c);
        }
        if (batch.empty()) return st;
        ++st.passes;
        if (pass == kMaxPasses - 1) {   // something keeps adding: no more callbacks, but no mark left behind either
            st.capped = true;
            for (const auto& [i, c] : batch) c[kCompMark] = uint8_t(c[kCompMark] & ~kMarkBit);
            return st;
        }
        for (const auto& [i, c] : batch) {
            if (MemberAt(set, i) != c || !(c[kCompMark] & kMarkBit)) continue;   // left the set during an earlier callback
            if (!(Get<uint32_t>(c, kCompFlags) & kGarbageFlag)) { sync(c); ++st.synced; }
            c[kCompMark] = uint8_t(c[kCompMark] & ~kMarkBit);
        }
    }
    return st;
}

}  // namespace hsp::core::frame_end
