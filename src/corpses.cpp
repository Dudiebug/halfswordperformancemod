#include "corpses.h"
#include "log.h"
#include <algorithm>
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
}  // namespace

bool CorpseFixes::Prepare() {
    if (prepared_ && willie_ && ObjectAt(willieIndex_) != reinterpret_cast<UObject*>(willie_)) {
        prepared_ = unusable_ = false;
        off_.clear();
        watch_.clear();
        logged_ = 0;
    }
    if (prepared_) return !unusable_;
    willie_ = FindClass("Willie_BP_C");
    UObject* gs = FindObject("GameplayStatics", "Class");
    if (!willie_ || !gs) return false;
    prepared_ = true;
    willieIndex_ = ObjectIndex(reinterpret_cast<UObject*>(willie_));
    statics_ = DefaultObject(reinterpret_cast<UClass*>(gs));
    allActors_ = PreparedCall(reinterpret_cast<UClass*>(gs), "GetAllActorsOfClass", {"WorldContextObject", "ActorClass", "OutActors"});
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
    const bool fnOk = prim && FindFunction(prim, "IsAnyRigidBodyAwake") && actor && FindFunction(actor, "SetActorTickEnabled") &&
                      FindProperty(FindFunction(actor, "SetActorTickEnabled"), "bEnabled") && FindFunction(actor, "IsActorTickEnabled") &&
                      timeline && FindFunction(timeline, "IsPlaying");
    unusable_ = !allActors_.valid() || !baseTick_ || !propsOk || !fnOk;
    UClass* comp = FindClass("ActorComponent");
    UFunction* setTick = comp ? FindFunction(comp, "SetComponentTickEnabled") : nullptr;
    FProperty* tonus = FindProperty(willie_, "All Body Tonus");
    driverOk_ = setTick && FindProperty(setTick, "bEnabled") && FindFunction(comp, "IsComponentTickEnabled") && tonus && PropertySize(tonus) == 8;
    HSP_LOG("corpses: %s; animation driver pause %s", unusable_ ? "this game build differs from the one the mod knows; corpse fix off" : "corpse fix ready",
            driverOk_ ? "ready" : "MISSING");
    return !unusable_;
}

// The ragdoll (or the animation driver) has a body awake, or the fighter is no longer dead: its tick has work to do.
bool CorpseFixes::Awake(UObject* f) {
    bool ded = false;
    if (!GetBool(f, "DED", ded) || !ded) return true;
    UObject* body = Obj(f, "Mesh");
    if (!Alive(body) || CallBool(body, "IsAnyRigidBodyAwake")) return true;
    UObject* driver = Obj(f, "DriverSkeleton");
    return Alive(driver) && CallBool(driver, "IsAnyRigidBodyAwake");
}

bool CorpseFixes::Settled(UObject* f, Snapshot& snap, std::string& why) {
    bool player = true;
    if (!GetBool(f, "Player", player) || player) { why = "player"; return false; }   // the player's own body is never touched
    bool ded = false;
    if (!GetBool(f, "DED", ded) || !ded) { why = "not dead"; snap.still = 0; return false; }
    UObject* body = Obj(f, "Mesh");
    if (!Alive(body) || CallBool(body, "IsAnyRigidBodyAwake")) { why = "body awake"; snap.still = 0; return false; }
    UObject* driver = Obj(f, "DriverSkeleton");
    if (Alive(driver) && CallBool(driver, "IsAnyRigidBodyAwake")) { why = "animation driver awake"; snap.still = 0; return false; }
    UObject* death = Obj(f, "Death Timeline");
    if (Alive(death) && CallBool(death, "IsPlaying")) { why = "death timeline playing"; snap.still = 0; return false; }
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
    if (off_.empty()) return;
    off_.erase(std::remove_if(off_.begin(), off_.end(), [&](Off& o) {
        UObject* f = Resolve(o);
        if (!f) return true;
        if (!Awake(f)) return false;
        Wake(o, f);
        return true;
    }), off_.end());
}

void CorpseFixes::WakeAll() {
    for (Off& o : off_)
        if (UObject* f = Resolve(o)) Wake(o, f);
    off_.clear();
    watch_.clear();
}

void CorpseFixes::SetActive(bool on) {
    active_ = on;
    if (!on) WakeAll();
}

void CorpseFixes::Pass(UObject* gameMode) {
    if (!s_.corpseSleep || !active_) { if (!off_.empty() || !watch_.empty()) WakeAll(); counts_ = {}; return; }
    if (!Prepare()) return;
    allActors_.put<UObject*>(0, gameMode).put<UClass*>(1, willie_);
    if (!allActors_.invoke(statics_)) return;
    const TArrayRaw found = allActors_.take<TArrayRaw>(2);
    const std::vector<UObject*> fighters(found.data, found.data + (found.data && found.num > 0 ? found.num : 0));
    // Corpses already asleep follow corpse_anim as it is now.
    const bool anim = s_.corpseAnim;
    for (Off& o : off_)
        if (UObject* f = Resolve(o)) { if (anim) PauseDriver(o, f); else ResumeDriver(o, f); }
    std::unordered_map<UObject*, Snapshot> watch;
    CorpseCounts n;
    for (UObject* f : fighters) {
        if (!Alive(f)) continue;
        bool ded = false;
        if (!GetBool(f, "DED", ded) || !ded) continue;
        ++n.dead;
        if (std::any_of(off_.begin(), off_.end(), [&](const Off& o) { return o.obj == f; })) continue;
        UClass* cls = ClassOf(f);
        auto it = watch_.find(f);
        Snapshot snap = it == watch_.end() ? Snapshot{} : it->second;
        std::string why;
        bool settled = false;
        if (FindFunction(cls, "ReceiveTick") != baseTick_) why = "its class has its own tick";   // left alone
        else if (!CallBool(f, "IsActorTickEnabled")) why = "the game turned its tick off";      // never re-enabled
        else settled = Settled(f, snap, why);
        if (!settled) {
            ++snap.passes;
            if (logged_ < kMaxLogs && snap.logged < 3 && snap.passes == kLogAtPasses[snap.logged]) {
                ++snap.logged;
                ++logged_;
                HSP_LOG("corpses: %s dead %d s, still ticking: %s", ObjectName(f).c_str(), snap.passes / 4, why.c_str());
            }
            watch[f] = snap;
            continue;
        }
        if (!Call(f, "SetActorTickEnabled").set<bool>("bEnabled", false).invoke()) continue;
        off_.push_back({f, ObjectIndex(f), cls});
        if (anim) PauseDriver(off_.back(), f);
    }
    watch_.swap(watch);
    n.tickOff = int(off_.size());
    n.animOff = int(std::count_if(off_.begin(), off_.end(), [](const Off& o) { return o.driver != nullptr; }));
    counts_ = n;
}

}  // namespace hsp
