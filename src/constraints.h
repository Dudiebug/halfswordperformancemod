// Joint settings that did not change are not set again (unchanged_joints).
//
// Willie_BP's tick sets the hand and weapon constraints' limits and drive every frame while a weapon is held
// (SetLinearXLimit / YLimit / ZLimit, SetLinearDriveParams, SetAngularSwing1Limit), nearly always to the values they
// already have. Each call takes the physics scene's write lock and sends the joint's settings to the physics thread
// again. The component keeps the values it last set (ConstraintInstance.ProfileInstance), and every one of these setters
// writes them there first; when a call's values are already exactly there (bit for bit), the setter would write the same
// values again, so the mod skips it. Any other call runs as the game made it.
//
// How: UFunction::Func of each of the five functions is swapped for a thunk that reads the call's parameters from the
// Blueprint's bytecode with the engine's own FFrame::Step, then either steps past the call or rewinds and calls the
// original. Calls from C++ (no bytecode) always go to the original. Swapped once and never back: turned off, the thunks
// pass every call straight through.
#pragma once
#include "core/perf_core.h"
#include "ue/engine.h"
#include <cstdint>

namespace hsp {

struct ConstraintCounts { uint64_t calls = 0, skipped = 0; bool on = false; };

class ConstraintFixes {
public:
    explicit ConstraintFixes(const core::Settings& s) : s_(s) {}   // s is read on every pass: the menu changes it live
    void Pass();                         // every 250 ms: installs once, follows the setting
    void SetActive(bool on) { active_ = on; }
    ConstraintCounts Counts() const;     // Blueprint calls and skips since the start

private:
    bool Install();
    const core::Settings& s_;
    bool active_ = true;
    bool tried_ = false, installed_ = false;
};

}  // namespace hsp
