#include "corpses.h"
#include "log.h"
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace hsp {
using namespace ue;

namespace {
constexpr int kStillPasses = 4;   // 1 s of passes with nothing changing
// A corpse that is still ticking says why at 10, 30 and 60 s (passes are 250 ms), at most kMaxLogs lines a level.
constexpr int kLogAtPasses[] = {40, 120, 240};
constexpr int kMaxLogs = 30;
struct TArrayRaw { UObject** data; int32_t num, max; };
const char* const kWatched[] = {"Health", "Temperature", "Bleeding", "Consciousness", "Volume Gurgling", "All Body Tonus"};
constexpr int kWatchedCount = int(sizeof kWatched / sizeof kWatched[0]);
static_assert(kWatchedCount == 6, "CorpseFixes::Snapshot holds one value per watched property");

bool Alive(UObject* o) { return o && !IsGarbage(o); }

UObject* Obj(UObject* o, const char* prop) {
    UObject* const* f = Field<UObject*>(o, prop);
    return f ? *f : nullptr;
}

bool CallBool(UObject* o, const char* fn) {
    Call c(o, fn);
    return c.valid() && c.invoke() && c.get<bool>("ReturnValue");
}

bool BoneBool(UObject* m, const char* fn, FName bone) {
    Call c(m, fn);
    return c.valid() && c.set<FName>("BoneName", bone).invoke() && c.get<bool>("ReturnValue");
}

// For the "still ticking" line of a corpse whose bodies are awake: of a skeletal mesh's bones, how many simulate,
// how many report awake (and of those, how many do not simulate: kinematic or fixed bodies report awake too), and the
// fastest awake body. Tells apart a ragdoll that is still moving, one that is still but never put to sleep, and one
// kept "awake" only by bodies that are not simulated. Diagnostic only: reads, changes nothing.
std::string BodyReport(UObject* m) {
    if (!Alive(m)) return "none";
    // Every function and parameter checked first, so a name this build lacks gives one word instead of a line per bone.
    UClass* cls = ClassOf(m);
    const struct { const char* fn; const char* param; } need[] = {
        {"GetNumBones", "ReturnValue"}, {"GetBoneName", "BoneIndex"}, {"IsSimulatingPhysics", "BoneName"},
        {"RigidBodyIsAwake", "BoneName"}, {"GetPhysicsLinearVelocity", "BoneName"}};
    for (const auto& n : need) {
        UFunction* fn = FindFunction(cls, n.fn);
        if (!fn || !FindProperty(fn, n.param)) return std::string(n.fn) + " MISSING";
    }
    Call n(m, "GetNumBones");
    if (!n.valid() || !n.invoke()) return "GetNumBones MISSING";
    const int32_t bones = n.get<int32_t>("ReturnValue");
    if (bones <= 0 || bones > 1024) return "no bones";
    int simulating = 0, awake = 0, awakeFixed = 0;
    double fastest = 0;
    std::string fastestBone;
    for (int32_t i = 0; i < bones; ++i) {
        Call bn(m, "GetBoneName");
        if (!bn.valid() || !bn.set<int32_t>("BoneIndex", i).invoke()) return "GetBoneName MISSING";
        const FName bone = bn.get<FName>("ReturnValue");
        const bool sim = BoneBool(m, "IsSimulatingPhysics", bone);
        const bool on = BoneBool(m, "RigidBodyIsAwake", bone);
        simulating += sim;
        if (!on) continue;
        ++awake;
        awakeFixed += !sim;
        Call v(m, "GetPhysicsLinearVelocity");
        if (!v.valid() || !v.set<FName>("BoneName", bone).invoke()) continue;
        const FVector vel = v.get<FVector>("ReturnValue");
        const double speed = std::sqrt(vel.x * vel.x + vel.y * vel.y + vel.z * vel.z);
        if (speed > fastest) { fastest = speed; fastestBone = NameToString(bone); }
    }
    char buf[256];
    snprintf(buf, sizeof buf, "%d bones, %d simulating, %d awake (%d of them not simulating), fastest awake %.1f cm/s%s%s",
             bones, simulating, awake, awakeFixed, fastest,
             fastestBone.empty() ? "" : " at ", fastestBone.c_str());
    return buf;
}

// corpse_still_speed: the bones of a skeletal mesh whose bodies simulate (empty when a function is missing).
std::vector<FName> SimulatedBones(UObject* m) {
    std::vector<FName> out;
    if (!Alive(m)) return out;
    UClass* cls = ClassOf(m);
    for (const char* fn : {"GetNumBones", "GetBoneName", "IsSimulatingPhysics", "GetPhysicsLinearVelocity"})
        if (!FindFunction(cls, fn)) return out;
    Call n(m, "GetNumBones");
    if (!n.valid() || !n.invoke()) return out;
    const int32_t bones = n.get<int32_t>("ReturnValue");
    if (bones <= 0 || bones > 1024) return out;
    for (int32_t i = 0; i < bones; ++i) {
        Call bn(m, "GetBoneName");
        if (!bn.valid() || !bn.set<int32_t>("BoneIndex", i).invoke()) return {};
        const FName bone = bn.get<FName>("ReturnValue");
        if (BoneBool(m, "IsSimulatingPhysics", bone)) out.push_back(bone);
    }
    return out;
}

// The fastest of those bodies, in cm/s (a body whose velocity cannot be read counts as fast). velocity: the prepared
// PrimitiveComponent.GetPhysicsLinearVelocity (BoneName, ReturnValue); it runs every frame on corpses gone still by speed.
double Fastest(PreparedCall& velocity, UObject* m, const std::vector<FName>& bones) {
    if (!Alive(m)) return 1e9;
    double fastest = 0;
    for (const FName& bone : bones) {
        if (!velocity.valid() || !velocity.put<FName>(0, bone).invoke(m)) return 1e9;
        const FVector vel = velocity.take<FVector>(1);
        fastest = std::max(fastest, std::sqrt(vel.x * vel.x + vel.y * vel.y + vel.z * vel.z));
    }
    return fastest;
}
}  // namespace

bool CorpseFixes::Prepare() {
    if (prepared_ && willie_ && ObjectAt(willieIndex_) != reinterpret_cast<UObject*>(willie_)) {
        prepared_ = unusable_ = false;
        off_.clear();
        sleeping_.Clear();
        watch_.clear();
        logged_ = 0;
        passes_ = 0;
    }
    if (prepared_) return !unusable_;
    willie_ = FindClass("Willie_BP_C");
    UObject* gs = FindObject("GameplayStatics", "Class");
    if (!willie_ || !gs) return false;
    prepared_ = true;
    willieIndex_ = ObjectIndex(reinterpret_cast<UObject*>(willie_));
    statics_ = DefaultObject(reinterpret_cast<UClass*>(gs));
    baseTick_ = FindFunction(willie_, "ReceiveTick");
    if (baseTick_ && OuterOf(reinterpret_cast<UObject*>(baseTick_)) != reinterpret_cast<UObject*>(willie_)) baseTick_ = nullptr;
    bool propsOk = true;
    for (const char* p : {"DED", "Player", "Death Timeline", "Mesh", "DriverSkeleton"})
        if (!FindProperty(willie_, p)) { HSP_LOG("corpses: %s MISSING", p); propsOk = false; }
    for (const char* p : kWatched)
        if (!FindProperty(willie_, p) || PropertySize(FindProperty(willie_, p)) != 8) { HSP_LOG("corpses: %s MISSING", p); propsOk = false; }
    UClass* prim = FindClass("PrimitiveComponent");
    UClass* actor = FindClass("Actor");
    UClass* timeline = FindClass("TimelineComponent");
    velocity_ = prim ? PreparedCall(prim, "GetPhysicsLinearVelocity", {"BoneName", "ReturnValue"}) : PreparedCall();
    awake_ = prim ? PreparedCall(prim, "IsAnyRigidBodyAwake", {"ReturnValue"}) : PreparedCall();
    const bool fnOk = prim && FindFunction(prim, "IsAnyRigidBodyAwake") && actor && FindFunction(actor, "SetActorTickEnabled") &&
                      FindProperty(FindFunction(actor, "SetActorTickEnabled"), "bEnabled") && FindFunction(actor, "IsActorTickEnabled") &&
                      timeline && FindFunction(timeline, "IsPlaying");
    unusable_ = !baseTick_ || !propsOk || !fnOk;
    sleep_ = prim ? PreparedCall(prim, "PutRigidBodyToSleep", {"BoneName"}) : PreparedCall();
    sleepOk_ = sleep_.valid();
    UClass* comp = FindClass("ActorComponent");
    UFunction* setTick = comp ? FindFunction(comp, "SetComponentTickEnabled") : nullptr;
    FProperty* tonus = FindProperty(willie_, "All Body Tonus");
    driverOk_ = setTick && FindProperty(setTick, "bEnabled") && FindFunction(comp, "IsComponentTickEnabled") && tonus && PropertySize(tonus) == 8;
    HSP_LOG("corpses: %s; animation driver pause %s", unusable_ ? "this game build differs from the one the mod knows; corpse fix off" : "corpse fix ready",
            driverOk_ ? "ready" : "MISSING");
    if (s_.corpseStillSpeed > 0)   // corpse_still_speed would otherwise do nothing without a word
        HSP_LOG("corpses: still under %g cm/s counts as still: %s; put to sleep: %s", s_.corpseStillSpeed,
                velocity_.valid() ? "ready" : "off (GetPhysicsLinearVelocity MISSING)", sleepOk_ ? "ready" : "MISSING");
    return !unusable_;
}

// The ragdoll (or the animation driver) has a body awake, or the fighter is no longer dead: its tick has work to do.
// The audit's P2-3: resolved once; the plain call only if that failed.
bool CorpseFixes::BodyAwake(UObject* mesh) {
    if (!awake_.valid()) return CallBool(mesh, "IsAnyRigidBodyAwake");
    return awake_.invoke(mesh) && awake_.take<bool>(0);
}

bool CorpseFixes::Awake(UObject* f, const Off& o) {
    bool ded = false;
    if (!GetBool(f, "DED", ded) || !ded) return true;
    UObject* body = Obj(f, "Mesh");
    if (!Alive(body)) return true;
    UObject* driver = Obj(f, "DriverSkeleton");
    if (o.speed > 0)   // went still by speed: a hit, a kick or a weapon landing on it speeds a body up
        return Fastest(velocity_, body, o.bodyBones) >= 2 * o.speed ||
               (Alive(driver) && Fastest(velocity_, driver, o.driverBones) >= 2 * o.speed);
    if (BodyAwake(body)) return true;
    return Alive(driver) && BodyAwake(driver);
}

bool CorpseFixes::Sleeping(UObject* f, UClass* cls) const {
    const int32_t index = ObjectIndex(f);
    if (!sleeping_.UsesIndex())
        return std::any_of(off_.begin(), off_.end(), [&](const Off& o) { return o.obj == f && o.index == index && o.cls == cls; });
    return sleeping_.Contains({f, index, cls});
}

void CorpseFixes::AddSleeping(const Off& o) {
    if (off_.size() < core::CorpseMembership::kIndexThreshold) return;
    if (!sleeping_.UsesIndex()) {
        sleeping_.Rebuild(off_.begin(), off_.end(), [&](const Off& value) { return Identity(value); });
        return;
    }
    sleeping_.Add(Identity(o));
}

void CorpseFixes::SyncSleepingIndex() {
    if (!sleeping_.UsesIndex() && off_.size() < core::CorpseMembership::kIndexThreshold) return;
    sleeping_.Rebuild(off_.begin(), off_.end(), [&](const Off& value) { return Identity(value); });
}

// The engine still calls a body awake: with corpse_still_speed, still enough when every simulated body of the body
// and the driver moves slower than that. A body with no simulated bones (nothing to measure) never counts as still.
bool CorpseFixes::StillEnough(UObject* f, Snapshot& snap, std::string& why) {
    const double limit = s_.corpseStillSpeed;
    if (limit <= 0 || !velocity_.valid()) return false;
    UObject* body = Obj(f, "Mesh");
    UObject* driver = Obj(f, "DriverSkeleton");
    if (!snap.bonesKnown) {
        snap.bodyBones = SimulatedBones(body);
        snap.driverBones = SimulatedBones(driver);
        snap.bonesKnown = true;
    }
    if (snap.bodyBones.empty()) return false;
    const double fast = std::max(Fastest(velocity_, body, snap.bodyBones), Alive(driver) ? Fastest(velocity_, driver, snap.driverBones) : 0.0);
    if (fast < limit) return true;
    char buf[64];
    snprintf(buf, sizeof buf, "moving %.1f cm/s", fast);
    why = buf;
    return false;
}

bool CorpseFixes::Settled(UObject* f, Snapshot& snap, std::string& why) {
    bool player = true;
    if (!GetBool(f, "Player", player) || player) { why = "player"; return false; }   // the player's own body is never touched
    bool ded = false;
    if (!GetBool(f, "DED", ded) || !ded) { why = "not dead"; snap.still = 0; return false; }
    UObject* body = Obj(f, "Mesh");
    if (!Alive(body)) { why = "body awake"; snap.still = 0; return false; }
    UObject* driver = Obj(f, "DriverSkeleton");
    // Before the bodies: the simulated bones are listed once (corpse_still_speed), after the death animation.
    UObject* death = Obj(f, "Death Timeline");
    if (Alive(death) && CallBool(death, "IsPlaying")) { why = "death timeline playing"; snap.still = 0; return false; }
    const bool bodyAwake = BodyAwake(body);
    const bool driverAwake = Alive(driver) && BodyAwake(driver);
    snap.byspeed = false;
    if (bodyAwake || driverAwake) {
        std::string slow;
        if (!StillEnough(f, snap, slow)) {
            why = !slow.empty() ? slow : bodyAwake ? "body awake" : "animation driver awake";
            snap.still = 0;
            return false;
        }
        snap.byspeed = true;
    }
    double now[kWatchedCount];
    for (int i = 0; i < kWatchedCount; ++i) {
        const double* v = Field<double>(f, kWatched[i]);
        if (!v) { why = "value missing"; return false; }
        now[i] = *v;
    }
    why.clear();
    for (int i = 0; i < kWatchedCount; ++i)
        if (now[i] != snap.v[i]) {
            char buf[96];
            snprintf(buf, sizeof buf, "%s%s %.4g", why.empty() ? "changing: " : ", ", kWatched[i], now[i]);
            why += buf;
        }
    snap.still = why.empty() ? snap.still + 1 : 0;
    std::copy(now, now + kWatchedCount, snap.v);
    if (why.empty() && snap.still < kStillPasses) why = "settling";
    return snap.still >= kStillPasses;
}

// Only on a corpse at rest whose muscle tone is 0, and only a tick that was on (one the game turned off stays off).
void CorpseFixes::PauseDriver(Off& o, UObject* f) {
    if (o.driver || !driverOk_) return;
    const double* tonus = Field<double>(f, "All Body Tonus");
    UObject* d = Obj(f, "DriverSkeleton");
    if (!tonus || *tonus != 0 || !Alive(d) || !CallBool(d, "IsComponentTickEnabled")) return;
    if (Call(d, "SetComponentTickEnabled").set<bool>("bEnabled", false).invoke()) o.driver = d;
}

void CorpseFixes::ResumeDriver(Off& o, UObject* f) {
    if (!o.driver) return;
    UObject* d = Obj(f, "DriverSkeleton");
    if (d == o.driver && Alive(d)) Call(d, "SetComponentTickEnabled").set<bool>("bEnabled", true).invoke();
    o.driver = nullptr;
}

void CorpseFixes::Wake(Off& o, UObject* f) {
    ResumeDriver(o, f);
    Call(f, "SetActorTickEnabled").set<bool>("bEnabled", true).invoke();
}

UObject* CorpseFixes::Resolve(const Off& o) const {
    UObject* now = ObjectAt(o.index);
    return now == o.obj && ClassOf(now) == o.cls && !IsGarbage(now) ? now : nullptr;
}

void CorpseFixes::Frame() {
    // The membership index is only a Pass() discovery aid. Keep resolving each
    // sleeping corpse and running its wake test on every frame.
    if (off_.empty()) return;
    const std::size_t oldSize = off_.size();
    off_.erase(std::remove_if(off_.begin(), off_.end(), [&](Off& o) {
        UObject* f = Resolve(o);
        if (!f) return true;
        if (!Awake(f, o)) return false;
        if (o.speed > 0 && logged_ < kMaxLogs) {   // a corpse stopped by speed that flaps shows here
            ++logged_;
            UObject* d = Obj(f, "DriverSkeleton");
            HSP_LOG("corpses: %s woke %.1f s after its tick stopped (body %.1f cm/s, driver %.1f cm/s)", ObjectName(f).c_str(),
                    (passes_ - o.offPass) / 4.0, Fastest(velocity_, Obj(f, "Mesh"), o.bodyBones), Alive(d) ? Fastest(velocity_, d, o.driverBones) : 0.0);
        }
        Wake(o, f);
        return true;
    }), off_.end());
    if (off_.size() != oldSize) SyncSleepingIndex();
}

void CorpseFixes::WakeAll() {
    for (Off& o : off_)
        if (UObject* f = Resolve(o)) Wake(o, f);
    off_.clear();
    sleeping_.Clear();
    watch_.clear();
}

void CorpseFixes::SetActive(bool on) {
    active_ = on;
    if (!on) WakeAll();
}

void CorpseFixes::Pass(const std::vector<UObject*>& fighters) {
    if (!s_.corpseSleep || !active_) { if (!off_.empty() || !watch_.empty()) WakeAll(); counts_ = {}; return; }
    if (!Prepare()) return;
    ++passes_;
    // Corpses already asleep follow corpse_anim as it is now.
    const bool anim = s_.corpseAnim;
    for (Off& o : off_) {
        UObject* f = Resolve(o);
        if (!f) continue;
        if (anim) PauseDriver(o, f); else ResumeDriver(o, f);
        // Went still by speed and the engine has since put it to sleep too: from now on the engine's awake flag
        // wakes it, as for any other corpse (cheaper than reading every body's speed each frame).
        if (o.speed <= 0) continue;
        UObject* body = Obj(f, "Mesh");
        UObject* driver = Obj(f, "DriverSkeleton");
        if (!Alive(body) || BodyAwake(body)) continue;
        // The body alone is logged: the driver's bodies may never report asleep (kinematic ones count as awake).
        const bool driverAwake = Alive(driver) && BodyAwake(driver);
        if (!o.bodyAsleep && logged_ < kMaxLogs) {
            ++logged_;
            HSP_LOG("corpses: %s body fell asleep %.1f s after its tick stopped (animation driver %s)", ObjectName(f).c_str(),
                    (passes_ - o.offPass) / 4.0, driverAwake ? "still awake" : "asleep too");
        }
        o.bodyAsleep = true;
        if (!driverAwake) o.speed = 0;
    }
    std::unordered_map<UObject*, Snapshot> watch;
    CorpseCounts n;
    for (UObject* f : fighters) {
        if (!Alive(f)) continue;
        bool ded = false;
        if (!GetBool(f, "DED", ded) || !ded) continue;
        ++n.dead;
        UClass* cls = ClassOf(f);
        if (Sleeping(f, cls)) continue;
        auto it = watch_.find(f);
        Snapshot snap = it == watch_.end() ? Snapshot{} : it->second;
        std::string why;
        bool settled = false;
        if (FindFunction(cls, "ReceiveTick") != baseTick_) why = "its class has its own tick";   // left alone
        else if (!CallBool(f, "IsActorTickEnabled")) why = "the game turned its tick off";      // never re-enabled
        else settled = Settled(f, snap, why);
        if (!settled) {
            ++snap.passes;
            if (why != "player" && logged_ < kMaxLogs && snap.logged < 3 && snap.passes == kLogAtPasses[snap.logged]) {
                ++snap.logged;
                ++logged_;
                HSP_LOG("corpses: %s dead %d s, still ticking: %s", ObjectName(f).c_str(), snap.passes / 4, why.c_str());
                if (why == "body awake" || why == "animation driver awake" || why.rfind("moving ", 0) == 0) {
                    const double* tonus = Field<double>(f, "All Body Tonus");
                    UObject* d = Obj(f, "DriverSkeleton");
                    HSP_LOG("corpses: %s body: %s; animation driver: %s, tick %s; tone %.3g", ObjectName(f).c_str(),
                            BodyReport(Obj(f, "Mesh")).c_str(), BodyReport(d).c_str(),
                            Alive(d) ? (CallBool(d, "IsComponentTickEnabled") ? "on" : "off") : "-", tonus ? *tonus : -1.0);
                }
            }
            watch[f] = snap;
            continue;
        }
        if (!Call(f, "SetActorTickEnabled").set<bool>("bEnabled", false).invoke()) continue;
        off_.push_back({f, ObjectIndex(f), cls, nullptr, 0, {}, {}, passes_, false});
        AddSleeping(off_.back());
        if (snap.byspeed) {
            Off& o = off_.back();
            o.speed = s_.corpseStillSpeed;
            o.bodyBones = snap.bodyBones;
            o.driverBones = snap.driverBones;
            // Every body already moves slower than corpse_still_speed: put to sleep now, so the engine's awake flag
            // (cheap) wakes it from here on instead of reading every bone's speed each frame. A hit, a kick or a grab
            // wakes the bodies, and Frame turns the tick back on the same frame.
            int slept = 0;
            if (sleepOk_) {
                // One call per simulated bone (the bones measured above): this build has only the per-bone function.
                const std::pair<UObject*, const std::vector<FName>*> meshes[] = {{Obj(f, "Mesh"), &o.bodyBones},
                                                                                {Obj(f, "DriverSkeleton"), &o.driverBones}};
                for (const auto& [m, bones] : meshes) {
                    if (!Alive(m) || bones->empty()) continue;
                    bool all = true;
                    for (const FName& bone : *bones) all = sleep_.put<FName>(0, bone).invoke(m) && all;
                    if (all) ++slept;
                }
            }
            if (logged_ < kMaxLogs) {
                ++logged_;
                HSP_LOG("corpses: %s still (every body under %g cm/s, %zu + %zu bodies measured) while the engine calls it awake; tick off, %d meshes put to sleep",
                        ObjectName(f).c_str(), o.speed, o.bodyBones.size(), o.driverBones.size(), slept);
            }
        }
        if (anim) PauseDriver(off_.back(), f);
    }
    watch_.swap(watch);
    n.tickOff = int(off_.size());
    n.animOff = int(std::count_if(off_.begin(), off_.end(), [](const Off& o) { return o.driver != nullptr; }));
    counts_ = n;
}

}  // namespace hsp
