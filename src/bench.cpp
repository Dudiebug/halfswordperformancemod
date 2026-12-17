#include "bench.h"
#include "log.h"
#include "physics.h"
#include <cstdio>
#include <vector>

namespace hsp {
using namespace ue;

namespace {
constexpr int kRounds = 2;
constexpr double kWindowMs = 3000, kSettleMs = 500;

// Only settings that move work between threads or reorder it; none changes a result. Islands are solved one by one
// whichever worker takes them, animation update and evaluation give the same pose on a worker as on the game thread
// (the engine keeps an Anim Blueprint that is not thread safe on the game thread), and priorities only reorder tasks.
// The mod sets most of these by default (physics_islands, thread_scheduling): one already in use is measured the other
// way round, against the game's own value.
struct Candidate { const char* name; const char* cvars[2]; int value; };
constexpr Candidate kCandidates[] = {
    {"physics islands from 8 bodies per worker", {"p.Chaos.Solver.IslandGroups.MinBodiesPerWorker", "p.Chaos.Solver.IslandGroups.MinConstraintsPerWorker"}, 8},
    {"physics islands from 16 bodies per worker", {"p.Chaos.Solver.IslandGroups.MinBodiesPerWorker", "p.Chaos.Solver.IslandGroups.MinConstraintsPerWorker"}, 16},
    {"two physics island groups per worker", {"p.Chaos.Solver.IslandGroups.WorkerMultiplier", nullptr}, 2},
    {"task priority raised per task (dynamic prioritization)", {"TaskGraph.UseDynamicPrioritization", nullptr}, 1},
    {"animation update on worker threads", {"a.ParallelAnimUpdate", nullptr}, 1},
    {"animation evaluation on worker threads", {"a.ParallelAnimEvaluation", nullptr}, 1},
    {"animation interpolation on worker threads", {"a.ParallelAnimInterpolation", nullptr}, 1},
    {"physics blending on worker threads", {"a.ParallelBlendPhysics", nullptr}, 1},
    {"skinned meshes tick at high priority", {"tick.HiPriSkinnedMeshes", nullptr}, 1},
};

void AddReason(std::string& list, const char* name, const char* reason) {
    if (!list.empty()) list += ", ";
    list += name;
    list += " (";
    list += reason;
    list += ")";
}
}  // namespace

Bench::CvarState* Bench::State(const std::string& cvar) {
    for (CvarState& state : cvars_)
        if (state.cvar == cvar) return &state;
    return nullptr;
}

void Bench::SetPolicy(bool active, bool frameEndInstalled, bool blendOptIn) {
    const bool changed = policyActive_ != active || frameEndInstalled_ != frameEndInstalled || blendOptIn_ != blendOptIn;
    policyActive_ = active;
    frameEndInstalled_ = frameEndInstalled;
    blendOptIn_ = blendOptIn;
    if (running_ && changed) policyChanged_ = true;
}

// Check both ends of each window. A changed value invalidates the pair even on the final frame.
bool Bench::Verified() const {
    for (const CvarState& state : cvars_) {
        int current = 0;
        if (!ReadConsoleInt(state.cvar, current) || current != state.expected) return false;
    }
    return true;
}

bool Bench::Apply(UObject* gameMode, Console console, const Variant* v) {
    if (!console || !Verified()) return false;
    for (CvarState& state : cvars_) {
        int target = state.original;
        if (v)
            for (const Setting& setting : v->set)
                if (setting.cvar == state.cvar) { target = setting.value; break; }
        if (state.expected == target) continue;
        if (target && !SchedulingEligible(state.cvar, frameEndInstalled_, blendOptIn_)) return false;
        char cmd[160];
        std::snprintf(cmd, sizeof cmd, "%s %d", state.cvar.c_str(), target);
        console(gameMode, cmd);
        int after = 0;
        if (!ReadConsoleInt(state.cvar, after)) {
            // Restore will re-read first. A failed read does not mean the write failed.
            if (target != state.original) state.expected = target;
            return false;
        }
        if (after != target) return false;
        state.expected = after;
    }
    return true;
}

void Bench::Restore(UObject* gameMode, Console console) {
    if (!console) return;
    for (CvarState& state : cvars_) {
        if (state.expected == state.original) continue;
        // Never re-enable evaluation or blending after losing a prerequisite.
        if (state.original && !SchedulingEligible(state.cvar, frameEndInstalled_, blendOptIn_)) continue;
        int current = 0;
        if (!ReadConsoleInt(state.cvar, current) || current != state.expected) {
            HSP_LOG("bench: left %s alone after an unrelated edit", state.cvar.c_str());
            continue;
        }
        const int restore = state.original;
        char cmd[160];
        std::snprintf(cmd, sizeof cmd, "%s %d", state.cvar.c_str(), restore);
        console(gameMode, cmd);
        int after = 0;
        if (!ReadConsoleInt(state.cvar, after) || after != restore) {
            HSP_LOG("bench: could not verify restoring %s", state.cvar.c_str());
            continue;
        }
        state.expected = after;
    }
}

void Bench::StartWindow(double nowMs) {
    windowStart_ = nowMs;
    sum_ = 0;
    frames_ = 0;
    spoiled_ = false;
}

std::string Bench::Toggle(UObject* gameMode, Console console) {
    if (running_) return Finish(gameMode, console, "stopped early");
    variants_.clear();
    cvars_.clear();
    if (!policyActive_) return "bench: fixes are off";

    std::string skipped;
    for (const Candidate& c : kCandidates) {
        bool eligible = true;
        for (const char* cv : c.cvars)
            if (cv && !SchedulingEligible(cv, frameEndInstalled_, blendOptIn_)) eligible = false;
        if (!eligible) {
            AddReason(skipped, c.name, "policy does not permit it");
            continue;
        }

        Variant v;
        v.name = c.name;
        bool same = true, ok = true;
        for (const char* cv : c.cvars) {
            if (!cv) continue;
            CvarState* state = State(cv);
            if (!state) {
                int current = 0;
                if (!ReadConsoleInt(cv, current)) { ok = false; break; }
                cvars_.push_back(CvarState{cv, current, current});
                state = &cvars_.back();
            }
            Setting setting;
            setting.cvar = cv;
            setting.value = c.value;
            same = same && state->original == setting.value;
            v.set.push_back(std::move(setting));
        }
        if (!ok) {
            AddReason(skipped, c.name, "not readable");
            continue;
        }
        if (same) {   // already in use: try the game's own value instead
            bool back = true;
            for (Setting& setting : v.set) {
                int gameValue = 0;
                CvarState* state = State(setting.cvar);
                if (!state || !GameCvarValue(setting.cvar, gameValue) || gameValue == state->original) {
                    back = false;
                    break;
                }
                setting.value = gameValue;
            }
            if (back) {
                v.name += " (in use; measured: the game's own " + std::to_string(v.set[0].value) + ")";
                same = false;
            }
        }
        if (same) {
            AddReason(skipped, c.name, "already so");
            continue;
        }
        variants_.push_back(std::move(v));
    }
    std::string list;
    for (const Variant& v : variants_)
        for (const Setting& setting : v.set) {
            const CvarState* state = State(setting.cvar);
            if (!state) continue;
            list += (list.empty() ? "" : ", ") + setting.cvar + " " + std::to_string(state->original) + "->" + std::to_string(setting.value);
        }
    if (variants_.empty()) {
        cvars_.clear();
        return "bench: nothing to try (" + skipped + ")";
    }
    running_ = true;
    step_ = 0;
    windowStart_ = 0;   // the first frame starts the first window
    sum_ = 0;
    frames_ = 0;
    spoiled_ = false;
    pendingBase_ = pendingVar_ = 0;
    policyChanged_ = false;
    char b[160];
    std::snprintf(b, sizeof b, "bench: started, %zu settings, about %.0f s of fighting with 2 or more fighters (Ctrl+Alt+F9 stops); ",
                  variants_.size(), variants_.size() * 2 * kRounds * kWindowMs / 1000);
    return b + list + (skipped.empty() ? "" : "; skipped: " + skipped);
}

void Bench::Cancel(UObject* gameMode, Console console) {
    if (!running_) return;
    const std::string msg = Finish(gameMode, console, "cancelled");
    HSP_LOG("%s", msg.c_str());
}

void Bench::Frame(UObject* gameMode, Console console, double nowMs, double frameMs, int fighters) {
    if (!running_) return;
    if (policyChanged_ || !policyActive_) {
        const std::string msg = Finish(gameMode, console, "policy changed");
        HSP_LOG("%s", msg.c_str());
        return;
    }
    const size_t n = variants_.size();
    const size_t round = step_ / (2 * n), v = (step_ / 2) % n, half = step_ % 2;
    const bool variantFirst = round % 2 == 1;
    const bool isVariant = (half == 0) == variantFirst;
    if (windowStart_ == 0) {
        if (!Apply(gameMode, console, isVariant ? &variants_[v] : nullptr)) {
            const std::string msg = Finish(gameMode, console, "configuration changed or a CVar write was refused");
            HSP_LOG("%s", msg.c_str());
            return;
        }
        StartWindow(nowMs);
        return;
    }
    if (frameMs > 1000 || fighters < 2) spoiled_ = true;
    if (nowMs - windowStart_ >= kSettleMs) { sum_ += frameMs; ++frames_; }
    if (nowMs - windowStart_ < kWindowMs) return;
    if (spoiled_ || frames_ < 10) {
        if (half == 1) --step_;   // run the pair again from its first half
        windowStart_ = 0;
        return;
    }
    if (!Verified()) {
        HSP_LOG("%s", Finish(gameMode, console, "configuration changed during a window").c_str());
        return;
    }
    const double avg = sum_ / frames_;
    if (half == 0) {
        (isVariant ? pendingVar_ : pendingBase_) = avg;
    } else {
        Variant& x = variants_[v];
        x.ms[round] = isVariant ? avg : pendingVar_;
        x.baseMs[round] = isVariant ? pendingBase_ : avg;
        x.done[round] = true;
    }
    ++step_;
    windowStart_ = 0;
    if (step_ >= kRounds * 2 * n) {
        const std::string msg = Finish(gameMode, console, "done");
        HSP_LOG("%s", msg.c_str());
    }
}

std::string Bench::Finish(UObject* gameMode, Console console, const char* why) {
    Restore(gameMode, console);
    running_ = false;
    policyChanged_ = false;
    HSP_LOG("bench: %s", why);
    std::string out = "bench: results (lower ms is faster; each against the settings in use in the windows next to it)";
    for (const Variant& v : variants_) {
        double ms = 0, base = 0;
        int k = 0;
        for (int r = 0; r < kRounds; ++r)
            if (v.done[r]) { ms += v.ms[r]; base += v.baseMs[r]; ++k; }
        char b[256];
        if (!k) std::snprintf(b, sizeof b, "\n  %s: not measured", v.name.c_str());
        else if (base == 0)
            std::snprintf(b, sizeof b, "\n  %s: %.2f ms vs %.2f ms (comparison unavailable, %d of %d pairs)", v.name.c_str(), ms / k, base / k, k, kRounds);
        else
            std::snprintf(b, sizeof b, "\n  %s: %.2f ms vs %.2f ms (%+.1f%%, %d of %d pairs)", v.name.c_str(), ms / k, base / k,
                          100.0 * (ms - base) / base, k, kRounds);
        out += b;
    }
    variants_.clear();
    cvars_.clear();
    return out;
}

}  // namespace hsp
