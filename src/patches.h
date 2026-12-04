// The end-of-frame crash fix (frame_end_fix): the game's one machine-code change this mod makes, in the loop of
// UWorld::SendAllEndOfFrameUpdates that crashes at exe+0x11533B1 / 0x373890A / 0x373891C when the set it walks changes
// under it. What and why: core/frame_end_patch.h (v1, v2) and core/frame_end_drain.h (what v2 runs instead of the walk).
//
// v2 (frame_end_drain=1, the default) replaces the 89-byte walk with a call into Drain; v1 (frame_end_drain=0, or an
// exe where v2's longer pattern is not found) changes only the 16-byte exit test. Written from the game mode's tick on
// the game thread, the only thread that runs that loop, never from inside it (a write is put off while Drain is on the
// stack), so no thread is in those bytes while they change. Bytes that are neither the game's nor this mod's (another
// mod's) are left alone. Put back when the setting or the fixes are off.
#pragma once
#include <cstdint>

namespace hsp {

struct FrameEndCounts {
    uint64_t frames = 0;        // walks run by Drain
    uint64_t extraPasses = 0;   // passes after the first: components that joined the set during a callback
    uint64_t notObjects = 0;    // set members that were not live objects (the game would have crashed on them)
    uint64_t capped = 0, badSet = 0;
};

class FrameEndFix {
public:
    bool Find();                        // once, on the mod's thread before the tick is installed: finds the loop in .text
    void Frame(bool want, bool drain);  // game thread, every game mode tick
    FrameEndCounts Counts() const;
    const char* Mode() const { return mode_; }   // "v2", "v1", "off", or why it is not applied

private:
    void Write(const uint8_t* bytes, uint8_t* at, size_t size);
    uint8_t* walk_ = nullptr;     // v2's 89 bytes (nullptr: v2's pattern not found)
    uintptr_t walkRva_ = 0;
    uint8_t game_[0x59] = {};     // the game's 89 bytes, read before anything was written
    uint8_t* exit_ = nullptr;     // v1's 16 bytes
    uintptr_t exitRva_ = 0;
    bool looked_ = false, gaveUp_ = false;
    int now_ = 0;                 // what this mod has in place: 0 nothing, 1 v1, 2 v2
    const char* mode_ = "off";
};

}  // namespace hsp
