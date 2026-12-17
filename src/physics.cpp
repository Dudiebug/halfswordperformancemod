#include "physics.h"
#include "log.h"
#include <windows.h>
#include <algorithm>
#include <cstdio>
#include <cwctype>
#include <string>
#include <thread>

namespace hsp {
using namespace ue;

namespace {
constexpr size_t kLoggedClasses = 3;   // the one-time fighter log: the hub mannequin and the fight's fighter classes
constexpr int kGameIslandMin = 50;   // the exe's default for both MinBodiesPerWorker and MinConstraintsPerWorker
constexpr const char* kIslandCvars[] = {
    "p.Chaos.Solver.IslandGroups.MinBodiesPerWorker",
    "p.Chaos.Solver.IslandGroups.MinConstraintsPerWorker"};
struct TArrayRaw { UObject** data; int32_t num, max; };
static_assert(sizeof(TArrayRaw) == 16, "TArray header");

struct SchedulingValue { const char* cvar; int value; };
constexpr SchedulingValue kScheduling[] = {
    {"p.Chaos.Solver.IslandGroups.WorkerMultiplier", 2},
    {"TaskGraph.UseDynamicPrioritization", 1},
    {"a.ParallelAnimUpdate", 1},
    {"a.ParallelAnimEvaluation", 1},
    {"a.ParallelAnimInterpolation", 1},
    {"a.ParallelBlendPhysics", 1},
    {"tick.HiPriSkinnedMeshes", 1},
};
constexpr int kSchedulingCount = int(sizeof kScheduling / sizeof kScheduling[0]);
ConsoleOverride g_islands[2], g_scheduling[kSchedulingCount];

void ApplyValue(UObject* gameMode, PhysicsFixes::Console console, const char* name, ConsoleOverride& state,
                bool enabled, int value) {
    if (!console) return;
    const auto result = state.Apply(enabled, value, [&](int& out) { return ReadConsoleInt(name, out); },
        [&](int target) {
            char cmd[128];
            std::snprintf(cmd, sizeof cmd, "%s %d", name, target);
            console(gameMode, cmd);
        });
    if (result == ConsoleOverride::Changed)
        HSP_LOG("physics: %s %d (original %d)", name, state.expected, state.original);
    else if (result == ConsoleOverride::Edited)
        HSP_LOG("physics: leaving %s at the externally selected value %d", name, state.expected);
    else if (result == ConsoleOverride::Unconfirmed) {
        static int warnings = 0;
        if (warnings++ < 12) HSP_LOG("physics: could not verify %s, will retry", name);
    }
}

bool Alive(UObject* o) { return o && !IsGarbage(o); }

UObject* Obj(UObject* o, const char* prop) {
    UObject* const* f = Field<UObject*>(o, prop);
    return f ? *f : nullptr;
}

bool CallBool(UObject* o, const char* fn) {
    Call c(o, fn);
    return c.valid() && c.invoke() && c.get<bool>("ReturnValue");
}

int CallByte(UObject* o, const char* fn) {
    Call c(o, fn);
    return c.valid() && c.invoke() ? int(c.get<uint8_t>("ReturnValue")) : -1;
}

bool Simulating(UObject* o) {
    Call c(o, "IsSimulatingPhysics");
    return c.valid() && c.setName("BoneName", FName{}).invoke() && c.get<bool>("ReturnValue");
}

// One of the fighter's own skeletal meshes: its collision, and of its bones how many have a physics body (a mass)
// and how many of those simulate. Reads only.
std::string MeshReport(UObject* m) {
    if (!Alive(m)) return "none";
    UClass* cls = ClassOf(m);
    // Every function and parameter checked first, so a name this build lacks gives one word instead of a line per bone.
    const struct { const char* fn; const char* param; size_t size; } need[] = {
        {"GetNumBones", "ReturnValue", 4}, {"GetBoneName", "BoneIndex", 4}, {"GetBoneMass", "BoneName", sizeof(FName)},
        {"GetBoneMass", "bScaleMass", 1},
        {"GetBoneMass", "ReturnValue", 4}, {"IsSimulatingPhysics", "BoneName", sizeof(FName)}};
    for (const auto& n : need) {
        UFunction* fn = FindFunction(cls, n.fn);
        FProperty* p = fn ? FindProperty(fn, n.param) : nullptr;
        if (!p || size_t(PropertySize(p)) != n.size) return std::string(n.fn) + " " + n.param + " MISSING";
    }
    char head[160];
    std::snprintf(head, sizeof head, "collision %d, object type %d, overlap events %d", CallByte(m, "GetCollisionEnabled"),
                  CallByte(m, "GetCollisionObjectType"), int(CallBool(m, "GetGenerateOverlapEvents")));
    Call n(m, "GetNumBones");
    if (!n.valid() || !n.invoke()) return std::string(head) + ", GetNumBones failed";
    const int32_t bones = n.get<int32_t>("ReturnValue");
    if (bones <= 0 || bones > 1024) return std::string(head) + ", no bones";
    int bodies = 0, simulating = 0;
    for (int32_t i = 0; i < bones; ++i) {
        Call bn(m, "GetBoneName");
        if (!bn.valid() || !bn.set<int32_t>("BoneIndex", i).invoke()) return std::string(head) + ", GetBoneName failed";
        const FName bone = bn.get<FName>("ReturnValue");
        Call mass(m, "GetBoneMass");
        if (!mass.valid() || !mass.set<FName>("BoneName", bone).set<bool>("bScaleMass", false).invoke()) continue;
        if (mass.get<float>("ReturnValue") <= 0) continue;
        ++bodies;
        Call sim(m, "IsSimulatingPhysics");
        simulating += sim.valid() && sim.set<FName>("BoneName", bone).invoke() && sim.get<bool>("ReturnValue");
    }
    char buf[256];
    std::snprintf(buf, sizeof buf, "%s, %d bones, %d with a body, %d simulating", head, bones, bodies, simulating);
    return buf;
}

// The engine's own choice for the scene solver (FChaosScene: TaskGraph when FApp::ShouldUseThreadingForPerformance,
// which is false only with -onethread or -noperfthreads, or on one core). The ini's DefaultThreadingModel is not read.
void LogSolverThreading() {
    std::wstring cmd = GetCommandLineW();
    for (auto& ch : cmd) ch = wchar_t(std::towlower(ch));
    const bool switchOff = cmd.find(L"onethread") != std::wstring::npos || cmd.find(L"noperfthreads") != std::wstring::npos;
    const unsigned cores = std::thread::hardware_concurrency();
    HSP_LOG("physics: scene solver %s (the engine's choice; %u logical cores%s)", switchOff || cores == 1 ? "single thread" : "on the task graph",
            cores, switchOff ? ", -onethread or -noperfthreads on the command line" : "");
}
}  // namespace

bool ReadConsoleInt(const std::string& cvar, int& out) {
    static UObject* ksl = nullptr;
    if (!ksl) if (UObject* c = FindObject("KismetSystemLibrary", "Class")) ksl = DefaultObject(reinterpret_cast<UClass*>(c));
    if (!ksl) return false;
    FStringArgHolder name(cvar);
    Call c(ksl, "GetConsoleVariableIntValue");
    if (!c.valid() || !c.set("VariableName", name.arg).invoke()) return false;
    out = c.get<int32_t>("ReturnValue");
    return true;
}

bool GameCvarValue(const std::string& cvar, int& out) {
    for (int i = 0; i < 2; ++i)
        if (cvar == kIslandCvars[i] && g_islands[i].captured) { out = g_islands[i].original; return true; }
    for (int i = 0; i < kSchedulingCount; ++i)
        if (cvar == kScheduling[i].cvar && g_scheduling[i].captured) { out = g_scheduling[i].original; return true; }
    return false;
}

bool PhysicsFixes::Prepare() {
    if (prepared_ && willie_ && ObjectAt(willieIndex_) != reinterpret_cast<UObject*>(willie_)) {   // a new level's class
        prepared_ = unusable_ = false;
        loggedClasses_.clear();
    }
    if (prepared_) return !unusable_;
    willie_ = FindClass("Willie_BP_C");
    UObject* gs = FindObject("GameplayStatics", "Class");
    if (!willie_ || !gs) return false;
    prepared_ = true;
    willieIndex_ = ObjectIndex(reinterpret_cast<UObject*>(willie_));
    statics_ = DefaultObject(reinterpret_cast<UClass*>(gs));
    unusable_ = !FindProperty(willie_, "Mesh");
    return !unusable_;
}

void PhysicsFixes::Islands(UObject* gameMode, Console console) {
    for (int i = 0; i < 2; ++i)
        ApplyValue(gameMode, console, kIslandCvars[i], g_islands[i], active_ && s_.physicsIslands, s_.islandMinPerWorker);
}

void PhysicsFixes::Scheduling(UObject* gameMode, Console console, bool frameEndFix) {
    schedulingOn_ = active_ && s_.threadScheduling;
    for (int i = 0; i < kSchedulingCount; ++i) {
        const SchedulingValue& v = kScheduling[i];
        const bool enabled = schedulingOn_ && SchedulingEligible(v.cvar, frameEndFix, s_.parallelBlendPhysics);
        ApplyValue(gameMode, console, v.cvar, g_scheduling[i], enabled, v.value);
    }
}

void PhysicsFixes::FixedStep() {
    const bool want = active_ && s_.fixedPhysicsStep;
    if (!want && !fixedOn_) return;
    UClass* cls = FindClass("PhysicsSettings");
    UObject* cdo = cls ? DefaultObject(cls) : nullptr;
    FProperty* async = cls ? FindProperty(cls, "bTickPhysicsAsync") : nullptr;
    FProperty* step = cls ? FindProperty(cls, "AsyncFixedTimeStepSize") : nullptr;
    if (!cdo || !async || !step || PropertySize(step) != 4) {
        if (fixedRead_ == 0) HSP_LOG("physics: fixed step settings MISSING; fixed_physics_step does nothing");
        fixedRead_ = -1;
        return;
    }
    uint8_t* base = reinterpret_cast<uint8_t*>(cdo);
    float* size = reinterpret_cast<float*>(base + PropertyOffset(step));
    if (fixedRead_ == 0) {
        GetBoolValue(async, base + PropertyOffset(async), asyncWas_);
        stepWas_ = *size;
        fixedRead_ = 1;
    }
    if (fixedRead_ < 0 || want == fixedOn_) return;
    SetBoolValue(async, base + PropertyOffset(async), want ? true : asyncWas_);
    *size = want ? 0.005f : stepWas_;
    fixedOn_ = want;
    HSP_LOG("physics: fixed step %s (bTickPhysicsAsync %d, step %.4f s; the game's: %d, %.4f s); takes effect on the next level load",
            want ? "on" : "off", int(want ? true : asyncWas_), double(want ? 0.005f : stepWas_), int(asyncWas_), double(stepWas_));
}

// Once per fighter class (up to kLoggedClasses), the first one wearing armour: what it has on its marker spheres, body and armour pieces, so their cost can be judged.
bool PhysicsFixes::LogFighter(UObject* fighter, UObject* body) {
    // Damage Marker Spheres is a 0.7 list (0.6.1.5's fighter has none): without it the line leaves the spheres out.
    const bool hasSpheres = FindProperty(ClassOf(fighter), "Damage Marker Spheres") != nullptr;
    const auto* spheres = hasSpheres ? static_cast<TArrayRaw*>(FieldPtr(fighter, "Damage Marker Spheres")) : nullptr;
    const auto* worn = static_cast<TArrayRaw*>(FieldPtr(fighter, "Worn Armor"));
    if (hasSpheres && (!spheres || spheres->num <= 0 || !spheres->data)) return false;   // not set up yet
    if (!worn || worn->num <= 0 || !worn->data) return false;                           // no armour on: wait for one that has
    if (!hasSpheres)
        HSP_LOG("physics: %s has no Damage Marker Spheres list in this build; body collision %d, overlap events %d",
                ObjectName(fighter).c_str(), CallByte(body, "GetCollisionEnabled"), int(CallBool(body, "GetGenerateOverlapEvents")));
    int collision[4] = {}, overlaps = 0, simulating = 0, other = 0;
    int type = -1;
    bool mixedTypes = false;
    for (int i = 0; spheres && i < spheres->num; ++i) {
        UObject* c = spheres->data[i];
        if (!Alive(c)) continue;
        const int ce = CallByte(c, "GetCollisionEnabled");
        if (ce >= 0 && ce < 4) ++collision[ce]; else ++other;
        overlaps += CallBool(c, "GetGenerateOverlapEvents");
        simulating += Simulating(c);
        const int t = CallByte(c, "GetCollisionObjectType");
        if (type < 0) type = t; else if (t != type) mixedTypes = true;
    }
    if (spheres)
        HSP_LOG("physics: %s marker spheres %d (collision none %d, query %d, physics %d, both %d, other %d; object type %d%s; overlap events %d; "
            "simulating %d); body collision %d, overlap events %d",
            ObjectName(fighter).c_str(), spheres->num, collision[0], collision[1], collision[2], collision[3], other, type,
            mixedTypes ? " and others" : "", overlaps, simulating, CallByte(body, "GetCollisionEnabled"), int(CallBool(body, "GetGenerateOverlapEvents")));
    for (int i = 0; worn && worn->data && i < worn->num; ++i) {
        UObject* p = worn->data[i];
        if (!Alive(p)) continue;
        HSP_LOG("physics: armour %s collision %d, object type %d, overlap events %d, simulating %d", ObjectName(p).c_str(),
                CallByte(p, "GetCollisionEnabled"), CallByte(p, "GetCollisionObjectType"), int(CallBool(p, "GetGenerateOverlapEvents")),
                int(Simulating(p)));
    }
    // The fighter's own meshes: does the gore skeleton (or the head, or the animation driver) carry physics bodies of
    // its own next to the body's? Willie_BP turns off collision between SK_Skeleton's and Mesh's bodies, so it may.
    for (const char* field : {"Mesh", "SK_Skeleton", "CharacterMesh_Head", "DriverSkeleton"})
        HSP_LOG("physics: %s %s", field, MeshReport(Obj(fighter, field)).c_str());
    return true;
}

// marker_spheres (the audit's P2-4): Willie_BP carries ~226 "DM Sphere <bone> N" SphereComponents on the body's bones.
// Damage reads only their locations, and a stuck weapon's box reads their overlaps (NOTES, 0.5.1): both go by the
// transform and the physics shape, not by the component's bounds, so the spheres can take the body's bounds
// (bUseAttachParentBound, an engine option) instead of working theirs out on every move. They already do not tick.
// The new bounds apply from the sphere's next move (every animated frame).
void PhysicsFixes::Spheres(const std::vector<UObject*>& fighters) {
    if (!sphereLooked_) {
        sphereLooked_ = true;
        parentBound_ = FindProperty(FindClass("SceneComponent"), "bUseAttachParentBound");
        sphereOk_ = parentBound_ != nullptr;
        HSP_LOG("physics: marker spheres %s", sphereOk_ ? "ready" : "MISSING (SceneComponent.bUseAttachParentBound)");
    }
    if (!sphereOk_) return;
    UClass* sphereCls = FindClass("SphereComponent");
    for (UObject* w : fighters) {
        if (!Alive(w) || std::find(sphereFighters_.begin(), sphereFighters_.end(), w) != sphereFighters_.end()) continue;
        UClass* cls = ClassOf(w);
        auto it = std::find_if(sphereFields_.begin(), sphereFields_.end(), [&](const auto& e) { return e.first == cls; });
        if (it == sphereFields_.end()) {
            std::vector<int32_t> offs;
            for (UClass* c = cls; c; c = SuperOf(c))
                for (FProperty* p : StructProperties(c))
                    if (PropertyName(p).rfind("DM Sphere", 0) == 0 && PropertySize(p) == 8) offs.push_back(PropertyOffset(p));
            sphereFields_.emplace_back(cls, std::move(offs));
            it = sphereFields_.end() - 1;
        }
        for (int32_t off : it->second) {
            UObject* sp = *reinterpret_cast<UObject**>(reinterpret_cast<uint8_t*>(w) + off);
            if (!Alive(sp) || ObjectAt(ObjectIndex(sp)) != sp || (sphereCls && ClassOf(sp) != sphereCls)) continue;
            uint8_t* v = reinterpret_cast<uint8_t*>(sp) + PropertyOffset(parentBound_);
            bool on = false;
            if (!GetBoolValue(parentBound_, v, on) || on) continue;   // already on: the game's, left alone
            if (SetBoolValue(parentBound_, v, true)) spheres_.push_back({sp, Sphere{ObjectIndex(sp), ClassOf(sp)}});
        }
        sphereFighters_.push_back(w);
    }
    // Fighters and spheres gone: forgotten.
    sphereFighters_.erase(std::remove_if(sphereFighters_.begin(), sphereFighters_.end(), [&](UObject* w) {
        return std::find(fighters.begin(), fighters.end(), w) == fighters.end(); }), sphereFighters_.end());
    spheres_.erase(std::remove_if(spheres_.begin(), spheres_.end(), [](const auto& e) {
        return ObjectAt(e.second.index) != e.first || ClassOf(e.first) != e.second.cls || IsGarbage(e.first); }), spheres_.end());
}

void PhysicsFixes::SpheresBack() {
    for (const auto& [sp, rec] : spheres_)
        if (ObjectAt(rec.index) == sp && ClassOf(sp) == rec.cls && !IsGarbage(sp))
            SetBoolValue(parentBound_, reinterpret_cast<uint8_t*>(sp) + PropertyOffset(parentBound_), false);
    spheres_.clear();
    sphereFighters_.clear();
}

void PhysicsFixes::Pass(UObject* gameMode, Console console, const std::vector<UObject*>& fighters, bool frameEndFix, bool benchmarking) {
    if (!threadingLogged_) { LogSolverThreading(); threadingLogged_ = true; }
    if (!benchmarking) {
        Islands(gameMode, console);
        Scheduling(gameMode, console, frameEndFix);
    }
    FixedStep();
    if (active_ && s_.markerSpheres) Spheres(fighters);
    else if (!spheres_.empty() || !sphereFighters_.empty()) SpheresBack();
    counts_.spheres = int(spheres_.size());
    counts_.islandMin = g_islands[0].captured ? g_islands[0].expected : kGameIslandMin;
    counts_.scheduling = schedulingOn_;
    if (loggedClasses_.size() >= kLoggedClasses || !Prepare()) return;
    for (size_t i = 0; i < fighters.size() && loggedClasses_.size() < kLoggedClasses; ++i) {
        UObject* w = fighters[i];
        UObject* body = Alive(w) ? Obj(w, "Mesh") : nullptr;
        if (!Alive(body)) continue;
        UClass* cls = ClassOf(w);
        if (std::find(loggedClasses_.begin(), loggedClasses_.end(), cls) != loggedClasses_.end()) continue;
        if (LogFighter(w, body)) loggedClasses_.push_back(cls);
    }
}

}  // namespace hsp
