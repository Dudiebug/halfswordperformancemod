// Dead fighters stop ticking.
//
// Willie_BP_C::ReceiveTick costs about 1 ms a frame per fighter and keeps running after Death() (which sets DED but
// never turns the tick off): physics handle targets, ~23 physical animation settings, the movement mode, health,
// temperature, bleeding and the gurgle volume are all set again every frame. On a corpse whose ragdoll has gone to
// sleep and whose values have stopped changing, all of that writes what is already there. This turns the actor tick
// off on exactly those fighters and back on, before the next frame's tick, as soon as the body wakes (a hit, a
// kick, a weapon landing on it) or DED is cleared. A fighter class with a ReceiveTick of its own is left alone.
//
// corpse_anim: the corpse's DriverSkeleton runs ABP_Willie (the fighter's whole animation graph, ~600 Blueprint input
// evaluations an update) every frame; the body copies its pose, but a dead body's ragdoll is fully simulated and its
// muscle tone is 0 once the death timeline has finished, so that pose moves nothing. Its component tick is turned off
// with the actor's (only when it was on and the tone is 0) and back on first when the corpse wakes. Its physics bodies
// and the body's own physics are untouched.
#pragma once
#include "core/corpse_membership.h"
#include "core/perf_core.h"
#include "ue/engine.h"
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace hsp {

struct CorpseCounts { int dead = 0, tickOff = 0, animOff = 0; };

class CorpseFixes {
public:
    explicit CorpseFixes(const core::Settings& s) : s_(s) {}   // s is read on every pass: the menu changes it live
    void Pass(const std::vector<ue::UObject*>& fighters);   // every 250 ms: finds still corpses and turns their tick off
    void Frame();                       // every frame: turns the tick back on for any of them that woke up
    void SetActive(bool on);            // false: every corpse this mod stopped ticks again (the A/B key)
    CorpseCounts Counts() const { return counts_; }

private:
    // driver: the DriverSkeleton whose component tick this mod turned off (nullptr = none).
    // speed: corpse_still_speed when the engine still called its bodies awake as it went still (0 = it was asleep);
    // then it wakes on bodies (bones below) moving at twice that, not on the engine's awake flag.
    // offPass: passes_ when its tick went off; bodyAsleep: the "body fell asleep" line was written.
    struct Off { ue::UObject* obj; int32_t index; ue::UClass* cls; ue::UObject* driver = nullptr; double speed = 0;
                 std::vector<ue::FName> bodyBones, driverBones; int offPass = 0; bool bodyAsleep = false; };
    // The values the tick still advances on a corpse. Equal on kStillPasses passes in a row = it has settled.
    // passes/logged: how long it has been watched, and how many "still ticking" lines it has had (the in-game check).
    // bodyBones/driverBones: the simulated bones of the body and the driver (corpse_still_speed only, found once).
    struct Snapshot { double v[6] = {}; int still = 0; int passes = 0; int logged = 0;    // v: one per kWatched
                      bool bonesKnown = false, byspeed = false; std::vector<ue::FName> bodyBones, driverBones; };
    bool Prepare();
    bool Settled(ue::UObject* f, Snapshot& snap, std::string& why);   // why: what keeps it awake
    bool Awake(ue::UObject* f, const Off& o);
    bool StillEnough(ue::UObject* f, Snapshot& snap, std::string& why);   // corpse_still_speed: awake bodies slow enough
    core::CorpseIdentity Identity(const Off& o) const { return {o.obj, o.index, o.cls}; }
    bool Sleeping(ue::UObject* f, ue::UClass* cls) const;
    void AddSleeping(const Off& o);
    void SyncSleepingIndex();
    void Wake(Off& o, ue::UObject* f);
    void PauseDriver(Off& o, ue::UObject* f);
    void ResumeDriver(Off& o, ue::UObject* f);
    void WakeAll();
    ue::UObject* Resolve(const Off& o) const;

    const core::Settings& s_;
    bool active_ = true;
    bool prepared_ = false, unusable_ = false, driverOk_ = false;
    bool sleepOk_ = false;   // PrimitiveComponent.PutRigidBodyToSleep found
    ue::UClass* willie_ = nullptr;
    int32_t willieIndex_ = -1;
    ue::UFunction* baseTick_ = nullptr;   // Willie_BP_C's own ReceiveTick
    ue::UObject* statics_ = nullptr;
    ue::PreparedCall sleep_;              // PrimitiveComponent.PutRigidBodyToSleep(BoneName): the build has no PutAllRigidBodiesToSleep
    ue::PreparedCall awake_;              // PrimitiveComponent.IsAnyRigidBodyAwake (every frame per sleeping corpse)
    bool BodyAwake(ue::UObject* mesh);
    ue::PreparedCall velocity_;           // PrimitiveComponent.GetPhysicsLinearVelocity (corpse_still_speed)
    std::vector<Off> off_;
    core::CorpseMembership sleeping_;
    std::unordered_map<ue::UObject*, Snapshot> watch_;   // dead fighters not asleep yet, rebuilt every pass
    CorpseCounts counts_;
    int logged_ = 0;   // "still ticking" lines this level (capped)
    int passes_ = 0;   // passes this level
};

}  // namespace hsp
