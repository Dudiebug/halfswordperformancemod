// Scheduling benchmark (Ctrl + Alt + the menu key): tries engine settings that only change which threads run the work
// and in what order, never what is computed, against the settings in use, during a real fight.
//
// Each setting gets 3 s windows that alternate with 3 s windows of the settings in use (the first 0.5 s of a window is
// not counted, while the change settles), twice over in opposite order, so a fight getting busier or calmer weighs on
// both sides alike. A short fight or a stall restarts a pair. Travel and policy changes end the run.
// Stop restores only changes the bench still owns. Results include completed pairs only.
#pragma once
#include "ue/engine.h"
#include <string>
#include <vector>

namespace hsp {

class Bench {
public:
    using Console = void (*)(ue::UObject* worldContext, const char* command);
    bool Running() const { return running_; }
    // The parent supplies the crash-fix policy before handling keys and each frame.
    void SetPolicy(bool active, bool frameEndInstalled, bool blendOptIn);
    // Start or stop. Returns a line for the log.
    std::string Toggle(ue::UObject* gameMode, Console console);
    // Stop after a setting change. A stopped benchmark is already clean.
    void Cancel(ue::UObject* gameMode, Console console);
    // Every frame while running: frameMs is this frame's time, fighters the live fighter count.
    void Frame(ue::UObject* gameMode, Console console, double nowMs, double frameMs, int fighters);

private:
    struct Setting { std::string cvar; int value = 0; };
    struct CvarState {
        std::string cvar;
        int original = 0;
        int expected = 0;
    };
    struct Variant {
        std::string name;
        std::vector<Setting> set;
        double ms[2] = {}, baseMs[2] = {};   // per round: the variant's window and its paired window of the settings in use
        bool done[2] = {};
    };
    CvarState* State(const std::string& cvar);
    bool Verified() const;
    bool Apply(ue::UObject* gameMode, Console console, const Variant* v);
    void Restore(ue::UObject* gameMode, Console console);
    std::string Finish(ue::UObject* gameMode, Console console, const char* why);
    void StartWindow(double nowMs);

    bool running_ = false;
    std::vector<Variant> variants_;
    std::vector<CvarState> cvars_;
    size_t step_ = 0;            // index into the schedule: (round, variant, which half)
    double windowStart_ = 0, sum_ = 0;
    int frames_ = 0;
    bool spoiled_ = false;
    double pendingBase_ = 0;     // the first half's average, when the settings in use ran first
    double pendingVar_ = 0;
    bool policyActive_ = true;
    bool frameEndInstalled_ = false;
    bool blendOptIn_ = false;
    bool policyChanged_ = false;
};

}  // namespace hsp
