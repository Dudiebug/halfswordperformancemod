#include "patches.h"
#include "core/frame_end_drain.h"
#include "core/frame_end_patch.h"
#include "log.h"
#include "ue/engine.h"
#include "util/hsm_sigscan.h"
#include <windows.h>
#include <atomic>
#include <cstdio>
#include <cstring>

namespace hsp {
namespace fe = core::frame_end;

namespace {
std::atomic<uint64_t> g_frames{0}, g_extra{0}, g_notObjects{0}, g_capped{0}, g_badSet{0};
std::atomic<int> g_inDrain{0};   // Drain is on the game thread's stack: the patch must not change under its return address

bool IsObject(const uint8_t* c) {
    const uintptr_t a = reinterpret_cast<uintptr_t>(c);
    if (a < 0x10000 || (a & 7) || a >= 0x800000000000ull) return false;
    const auto* o = reinterpret_cast<const ue::UObject*>(c);
    return ue::ObjectAt(ue::ObjectIndex(o)) == o;
}

void Sync(uint8_t* c) {
    using Fn = void (*)(void*);
    void** vtable = *reinterpret_cast<void***>(c);
    reinterpret_cast<Fn>(vtable[fe::kSyncSlot])(c);
}

// Called by the patched loop with the set (rdi). Game thread.
void Drain(uint8_t* set) {
    static thread_local std::vector<std::pair<int32_t, uint8_t*>> batch;
    g_inDrain.fetch_add(1, std::memory_order_relaxed);
    const fe::DrainStats st = fe::Drain(set, batch, IsObject, Sync);
    g_inDrain.fetch_sub(1, std::memory_order_relaxed);
    g_frames.fetch_add(1, std::memory_order_relaxed);
    if (st.passes > 1) g_extra.fetch_add(uint64_t(st.passes - 1), std::memory_order_relaxed);
    if (st.notObjects) g_notObjects.fetch_add(uint64_t(st.notObjects), std::memory_order_relaxed);
    if (st.capped) g_capped.fetch_add(1, std::memory_order_relaxed);
    if (st.badSet) g_badSet.fetch_add(1, std::memory_order_relaxed);
}

std::string Hex(const uint8_t* p, size_t n) {
    std::string s;
    char b[4];
    for (size_t i = 0; i < n; ++i) { std::snprintf(b, sizeof b, "%02X ", p[i]); s += b; }
    return s;
}
}  // namespace

bool FrameEndFix::Find() {
    looked_ = true;
    const ue::TextSection t = ue::Text();
    if (!t.at) { gaveUp_ = true; mode_ = "no .text"; return false; }
    const util::sig::Hits h2 = util::sig::Find(t.at, t.size, util::sig::Parse(fe::kPatternV2));
    if (h2.count == 1) {
        walk_ = t.at + h2.first + fe::kV2Offset;
        walkRva_ = t.rva + h2.first + fe::kV2Offset;
        // v1's 16 bytes are inside v2's 89: the same place whichever is used.
        exit_ = walk_ + fe::kV2V1At;
        exitRva_ = walkRva_ + fe::kV2V1At;
        if (fe::LookWalk(walk_, reinterpret_cast<uint64_t>(&Drain)) == fe::Walk::Game) std::memcpy(game_, walk_, sizeof game_);
        else walk_ = nullptr;   // not the game's bytes (another mod's): v2 is not written over them
    } else {
        const util::sig::Hits h = util::sig::Find(t.at, t.size, util::sig::Parse(fe::kPattern));
        if (h.count == 1) {
            exit_ = t.at + h.first + fe::kOffset;
            exitRva_ = t.rva + h.first + fe::kOffset;
        }
    }
    if (!walk_ && !exit_) {
        HSP_LOG("frame end fix: the end-of-frame loop was found %s in this exe; not applied", h2.count ? "more than once" : "nowhere");
        gaveUp_ = true;
        mode_ = "loop not found";
        return false;
    }
    HSP_LOG("frame end fix: loop at exe+0x%llx; %s", (unsigned long long)exitRva_,
            walk_ ? "the whole walk can be replaced (v2)" : "only the exit test can be changed (v1)");
    return true;
}

void FrameEndFix::Write(const uint8_t* bytes, uint8_t* at, size_t size) {
    DWORD old = 0, tmp = 0;
    if (!VirtualProtect(at, size, PAGE_EXECUTE_READWRITE, &old)) {
        HSP_LOG("frame end fix: could not make the loop writable (error %lu); not applied", GetLastError());
        gaveUp_ = true;
        mode_ = "not writable";
        return;
    }
    std::memcpy(at, bytes, size);
    VirtualProtect(at, size, old, &tmp);
    FlushInstructionCache(GetCurrentProcess(), at, size);
}

void FrameEndFix::Frame(bool want, bool drain) {
    if (!looked_) Find();
    if (gaveUp_) return;
    const int target = !want ? 0 : (drain && walk_) ? 2 : exit_ ? 1 : 0;
    if (!target && !now_) return;
    if (g_inDrain.load(std::memory_order_relaxed)) return;   // the next tick
    const uint64_t drainAddr = reinterpret_cast<uint64_t>(&Drain);
    // What is there now must be what this mod left (or the game's): anything else is another mod's and stays.
    bool ours = false;
    if (walk_) {
        const fe::Walk w = fe::LookWalk(walk_, drainAddr);
        ours = (now_ == 0 && w == fe::Walk::Game) || (now_ == 1 && w == fe::Walk::V1) || (now_ == 2 && w == fe::Walk::V2);
    } else {
        const fe::State s = fe::Look(exit_);
        ours = (now_ == 0 && s == fe::State::Game) || (now_ == 1 && s == fe::State::Fixed);
    }
    if (!ours) {
        HSP_LOG("frame end fix: exe+0x%llx holds %s: not what this mod left there (another mod changed it); left alone",
                (unsigned long long)exitRva_, Hex(exit_, fe::kSize).c_str());
        gaveUp_ = true;
        mode_ = "changed by another mod";
        return;
    }
    // Scheduling and the benchmark depend on the fix still being installed, even without a settings change.
    if (target == now_) return;
    // Back to the game's bytes first, then the wanted fix over them.
    if (now_ == 2 || (now_ == 1 && walk_)) { if (walk_) Write(game_, walk_, sizeof game_); }
    else if (now_ == 1) Write(fe::kGame, exit_, fe::kSize);
    if (gaveUp_) return;
    if (target == 2) {
        uint8_t v2[fe::kV2Size];
        fe::MakeV2(drainAddr, v2);
        Write(v2, walk_, fe::kV2Size);
    } else if (target == 1) {
        Write(fe::kFixed, exit_, fe::kSize);
    }
    if (gaveUp_) return;
    now_ = target;
    mode_ = target == 2 ? "v2" : target == 1 ? "v1" : "off";
    if (target == 2) HSP_LOG("frame end fix: on, v2 (exe+0x%llx: the walk runs from a copy of the set)", (unsigned long long)walkRva_);
    else if (target == 1) HSP_LOG("frame end fix: on, v1 (exe+0x%llx: the walk stops at the set's live end)%s", (unsigned long long)exitRva_,
                                  walk_ ? "" : "; v2's pattern is not in this exe");
    else HSP_LOG("frame end fix: off (exe+0x%llx), the game's bytes put back", (unsigned long long)exitRva_);
}

FrameEndCounts FrameEndFix::Counts() const {
    FrameEndCounts c;
    c.frames = g_frames.load(std::memory_order_relaxed);
    c.extraPasses = g_extra.load(std::memory_order_relaxed);
    c.notObjects = g_notObjects.load(std::memory_order_relaxed);
    c.capped = g_capped.load(std::memory_order_relaxed);
    c.badSet = g_badSet.load(std::memory_order_relaxed);
    return c;
}

}  // namespace hsp
