// Physics work that gives the same result for less, run with the armour pass (every 250 ms).
//
// Island groups: Chaos solves each island (bodies joined by contacts or constraints) on its own, so how many workers
// share them changes nothing in the answer. The game ships the engine minimum of 50 bodies / 50 constraints per worker;
// a fighter is about 25 bodies, so a fight of 8 rarely gets more than one or two workers. The two console variables
// (ECVF_Default, not cheats) are set lower while this is on and each returns to its captured game value when it is off.
//
// Thread scheduling (thread_scheduling): settings that only change which thread runs work, and when. Animation update,
// evaluation, interpolation and physics blending on worker threads (the engine keeps an Anim Blueprint that is not
// thread safe on the game thread, so the pose is the same), two island groups per physics worker, skinned meshes in the
// high priority tick group and task priorities raised for work something waits on. A profile under Proton showed the
// frame bound by threads waiting on each other (game thread about half busy, GPU 45%), not by any one of them. Each
// value is read once before the mod first sets it, and put back when the setting or the fixes are turned off.
//
// Threading model: nothing to change. The engine makes the scene solver TaskGraph whenever the app is multithreaded
// (the ini's DefaultThreadingModel=SingleThread is not read for it); the log says which one this run got.
//
// Damage marker spheres and armour pieces: left alone. The stuck-weapon box (Constraint_Weapon_Stuck_BP) collects the
// fighter's components it overlaps, by their bone and HP tags, for dismemberment, so their overlap events are read.
// Their collision, object type, overlap events and simulation are logged once for the first fighter wearing armour.
//
// Since 0.7.3 a.ParallelAnimEvaluation and a.ParallelBlendPhysics are set only while frame_end_fix is in place (both make
// more components join the end-of-frame sync list the crash fix protects), and a.ParallelBlendPhysics only with
// parallel_blend_physics=1 (off by default; 0.6.0-0.7.2 set it with the rest).
//
// Fixed physics step (fixed_physics_step, a test, off by default): UPhysicsSettings' bTickPhysicsAsync on with a 5 ms
// AsyncFixedTimeStepSize, written to the settings object; the engine reads them when it makes a level's physics scene,
// so it takes effect on the next level load. Not the same result: per-tick forces land on the next fixed step.
#pragma once
#include "core/perf_core.h"
#include "core/scheduling.h"
#include "ue/engine.h"
#include <cstdint>
#include <string>
#include <vector>

namespace hsp {

struct PhysicsCounts { int islandMin = 0; bool scheduling = false; int spheres = 0; };

// The observed value of a console variable before this mod changed it. False if unavailable.
bool GameCvarValue(const std::string& cvar, int& out);
// A console variable's current value (KismetSystemLibrary.GetConsoleVariableIntValue).
bool ReadConsoleInt(const std::string& cvar, int& out);
class PhysicsFixes {
public:
    explicit PhysicsFixes(const core::Settings& s) : s_(s) {}   // s is read on every pass: the menu changes it live
    // console: runs a console command (world context = the game mode).
    using Console = void (*)(ue::UObject* worldContext, const char* command);
    // frameEndFix: the end-of-frame crash fix is in place (the scheduling values that feed that loop wait for it).
    // benchmarking: leave island and scheduling CVars to Bench while its pinned window is active.
    void Pass(ue::UObject* gameMode, Console console, const std::vector<ue::UObject*>& fighters, bool frameEndFix,
              bool benchmarking = false);
    void SetActive(bool on) { active_ = on; }   // false: everything put back on the next pass (the A/B key)
    PhysicsCounts Counts() const { return counts_; }

private:
    bool Prepare();
    void Islands(ue::UObject* gameMode, Console console);
    void Scheduling(ue::UObject* gameMode, Console console, bool frameEndFix);
    void FixedStep();
    void Spheres(const std::vector<ue::UObject*>& fighters);
    void SpheresBack();
    bool LogFighter(ue::UObject* fighter, ue::UObject* body);   // false: not set up yet, nothing logged

    const core::Settings& s_;
    bool active_ = true;
    bool prepared_ = false, unusable_ = false, threadingLogged_ = false;
    ue::UClass* willie_ = nullptr;
    int32_t willieIndex_ = -1;
    ue::UObject* statics_ = nullptr;
    bool schedulingOn_ = false;   // the scheduling values are the mod's (false: the game's own)
    // fixed_physics_step: the settings object's values before this mod changed them (read once).
    int fixedRead_ = 0;           // 0 not read, 1 read, -1 not in this build
    bool fixedOn_ = false, asyncWas_ = false;
    float stepWas_ = 0;
    // marker_spheres: per fighter class, the offsets of its "DM Sphere ..." component fields; the spheres this mod set.
    struct Sphere { int32_t index; ue::UClass* cls; };
    std::vector<std::pair<ue::UClass*, std::vector<int32_t>>> sphereFields_;
    std::vector<std::pair<ue::UObject*, Sphere>> spheres_;
    std::vector<ue::UObject*> sphereFighters_;   // fighters already done
    ue::FProperty* parentBound_ = nullptr;
    bool sphereOk_ = false, sphereLooked_ = false;
    std::vector<ue::UClass*> loggedClasses_;   // fighter classes already described in the log
    PhysicsCounts counts_;
};

}  // namespace hsp
