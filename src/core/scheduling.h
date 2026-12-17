// Shared policy for scheduling values that join the end-of-frame work list.
#pragma once
#include <optional>
#include <string_view>

namespace hsp {

inline bool SchedulingEligible(std::string_view cvar, bool frameEndInstalled, bool blendOptIn) {
    if ((cvar == "a.ParallelAnimEvaluation" || cvar == "a.ParallelBlendPhysics") && !frameEndInstalled) return false;
    if (cvar == "a.ParallelBlendPhysics" && !blendOptIn) return false;
    return true;
}

// A console value belongs to us only while it matches our last confirmed write.
// A stable policy costs no console calls. An intervening edit ends our ownership.
struct ConsoleOverride {
    int original = 0, expected = 0;
    bool captured = false, external = false;
    std::optional<int> pending;
    enum Result { Unchanged, Changed, Edited, Unconfirmed };

    template<class Read, class Write>
    Result Apply(bool enabled, int value, Read read, Write write) {
        if (external || (captured && !pending && expected == (enabled ? value : original))) return Unchanged;
        int current = 0;
        if (!read(current)) return Unconfirmed;
        if (!captured) {
            original = expected = current;
            captured = true;
        } else if (pending == current || (!enabled && current == original)) {
            expected = current;
        } else if (current != expected) {
            external = true;
            expected = current;
            return Edited;
        }
        pending.reset();
        const int target = enabled ? value : original;
        if (current == target) return Unchanged;
        write(target);
        if (!read(current)) { pending = target; return Unconfirmed; }
        if (current != target) return Unconfirmed;
        expected = target;
        return Changed;
    }
};

}  // namespace hsp
