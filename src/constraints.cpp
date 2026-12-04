#include "constraints.h"
#include "log.h"
#include <atomic>
#include <cstring>
#include <string>
#include <unordered_map>
#include <windows.h>
#include <vector>

namespace hsp {
using namespace ue;

namespace {
using NativeFn = void (*)(UObject* context, void* stack, void* result);
using StepFn = void (*)(void* frame, UObject* context, void* result);   // FFrame::Step (this = the frame)
constexpr uint32_t kFuncNative = 0x400;
constexpr uint8_t kEndFunctionParms = 0x16, kFloatConst = 0x1E, kByteConst = 0x24;   // UE 5.4 EExprToken
// FFrame (UE 5.4): FOutputDevice (0x10), Node, Object, Code. FFrame::Step's first instruction reads Code at +0x20.
constexpr size_t kFrameNode = 0x10, kFrameObject = 0x18, kFrameCode = 0x20;

enum Kind { kLimitX, kLimitY, kLimitZ, kDrive, kSwing1, kKinds };
const char* const kNames[kKinds] = {"SetLinearXLimit", "SetLinearYLimit", "SetLinearZLimit", "SetLinearDriveParams", "SetAngularSwing1Limit"};

// Offsets from the component to the values each setter writes (from the running build's reflection).
struct Layout {
    int32_t motion[3] = {-1, -1, -1};   // LinearLimit.XMotion / YMotion / ZMotion (1 byte)
    int32_t limit = -1;                 // LinearLimit.Limit (float)
    int32_t drive[3] = {-1, -1, -1};    // LinearDrive.XDrive / YDrive / ZDrive
    int32_t stiffness = -1, damping = -1, maxForce = -1;   // inside a ConstraintDrive (float)
    int32_t swingMotion = -1, swingDegrees = -1;           // ConeLimit.Swing1Motion (1 byte), Swing1LimitDegrees (float)
};
Layout g_l;
std::atomic<NativeFn> g_orig[kKinds];
StepFn g_step = nullptr;
std::atomic<bool> g_on{false};
std::atomic<int> g_frameOk{0};   // 0 = not checked yet, 1 = the frame layout checks out, -1 = it does not (thunks pass through)
std::atomic<uint64_t> g_calls{0}, g_skipped{0};

// The audit's P1-2 joint check: a skip only when the joint is not broken. IsBroken (the component's own function) is
// asked at most once a quarter second per joint; a joint that breaks in between is skipped as before, which is the same
// result (the values are unchanged, and a re-created joint is built from them).
struct Broken { uint64_t at; bool broken; };
std::unordered_map<UObject*, Broken> g_broken;   // game thread only (Blueprint calls)
std::atomic<uint64_t> g_brokenRuns{0};

bool JointBroken(UObject* comp) {
    const uint64_t now = GetTickCount64();
    auto it = g_broken.find(comp);
    if (it != g_broken.end() && now - it->second.at < 250) return it->second.broken;
    if (g_broken.size() > 4096) g_broken.clear();
    Call c(comp, "IsBroken");
    const bool broken = c.valid() && c.invoke() && c.get<bool>("ReturnValue");
    g_broken[comp] = Broken{now, broken};
    return broken;
}

bool SameFloat(const uint8_t* comp, int32_t off, const uint8_t* arg) { return std::memcmp(comp + off, arg, 4) == 0; }

bool Unchanged(Kind k, const uint8_t* c, const uint8_t (*a)[16]) {
    switch (k) {
    case kLimitX: case kLimitY: case kLimitZ:
        return c[g_l.motion[k]] == a[0][0] && SameFloat(c, g_l.limit, a[1]);
    case kDrive:
        for (int32_t d : g_l.drive)
            if (!SameFloat(c, d + g_l.stiffness, a[0]) || !SameFloat(c, d + g_l.damping, a[1]) || !SameFloat(c, d + g_l.maxForce, a[2])) return false;
        return true;
    case kSwing1:
        return c[g_l.swingMotion] == a[0][0] && SameFloat(c, g_l.swingDegrees, a[1]);
    default: return false;
    }
}

bool Live(const UObject* o, const char* cls) {
    if (!o) return false;
    const int32_t i = ObjectIndex(o);
    if (i < 0 || i >= ObjectCount() || ObjectAt(i) != o) return false;
    return !cls || ObjectName(reinterpret_cast<const UObject*>(ClassOf(o))) == cls;
}

// The first Blueprint call: Node is a function and Object an object, or the frame is not what this mod reads.
bool FrameOk(uint8_t* frame) {
    int state = g_frameOk.load(std::memory_order_acquire);
    if (state) return state > 0;
    const UObject* node = *reinterpret_cast<UObject**>(frame + kFrameNode);
    const UObject* obj = *reinterpret_cast<UObject**>(frame + kFrameObject);
    state = Live(node, "Function") && Live(obj, nullptr) ? 1 : -1;
    g_frameOk.store(state, std::memory_order_release);
    HSP_LOG("joints: Blueprint call frame %s", state > 0 ? "checks out; unchanged joint settings are skipped"
                                                       : "is not laid out as this mod expects; every joint call runs as the game made it");
    return state > 0;
}

void Run(Kind k, UObject* context, void* stack, void* result) {
    const NativeFn orig = g_orig[k].load(std::memory_order_acquire);
    uint8_t* const frame = static_cast<uint8_t*>(stack);
    uint8_t*& code = *reinterpret_cast<uint8_t**>(frame + kFrameCode);
    if (!g_on.load(std::memory_order_relaxed) || !context || !code || !FrameOk(frame)) return orig(context, stack, result);
    g_calls.fetch_add(1, std::memory_order_relaxed);
    UObject* const obj = *reinterpret_cast<UObject**>(frame + kFrameObject);
    uint8_t* const start = code;   // only for a call laid out differently
    alignas(16) uint8_t a[3][16] = {};
    const int n = k == kDrive ? 3 : 2;
    for (int i = 0; i < n; ++i) g_step(frame, obj, a[i]);
    if (*code == kEndFunctionParms && Unchanged(k, reinterpret_cast<const uint8_t*>(context), a) &&
        !(JointBroken(context) && (g_brokenRuns.fetch_add(1, std::memory_order_relaxed), true))) {
        ++code;   // P_FINISH
        g_skipped.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    if (*code != kEndFunctionParms) {   // not the call this mod knows: the original reads the parameters again
        code = start;
        return orig(context, stack, result);
    }
    // Changed: the original runs on the values already read, given back as constants, so each Blueprint argument is
    // evaluated once (the audit's P1-2). The game's code then continues after its own EX_EndFunctionParms.
    uint8_t lits[3 * 5 + 1];
    size_t at = 0;
    for (int i = 0; i < n; ++i) {
        const bool byte = k != kDrive && i == 0;
        lits[at++] = byte ? kByteConst : kFloatConst;
        std::memcpy(lits + at, a[i], byte ? 1 : 4);
        at += byte ? 1 : 4;
    }
    lits[at++] = kEndFunctionParms;
    uint8_t* const after = code + 1;
    code = lits;
    orig(context, stack, result);
    code = after;
}

template <int K> void Thunk(UObject* context, void* stack, void* result) { Run(Kind(K), context, stack, result); }
const NativeFn kThunks[kKinds] = {&Thunk<0>, &Thunk<1>, &Thunk<2>, &Thunk<3>, &Thunk<4>};

int32_t Member(const char* structName, const char* member, int32_t size) {
    FProperty* p = StructMember(FindStruct(structName), member);
    return p && (size < 0 || PropertySize(p) == size) ? PropertyOffset(p) : -1;
}

// The parameters a setter must have for the thunk to read them: sizes in order (1 = an enum byte, 4 = a float).
bool ParamsAre(UFunction* f, std::initializer_list<int32_t> sizes, std::string& seen) {
    const std::vector<FProperty*> ps = Params(f);
    bool ok = ps.size() == sizes.size();
    size_t i = 0;
    for (int32_t want : sizes) {
        if (i < ps.size()) {
            seen += (i ? ", " : "") + PropertyType(ps[i]) + " " + PropertyName(ps[i]);
            ok = ok && PropertySize(ps[i]) == want && PropertyArrayDim(ps[i]) == 1;
        }
        ++i;
    }
    return ok;
}
}  // namespace

bool ConstraintFixes::Install() {
    UClass* pcc = FindClass("PhysicsConstraintComponent");
    FProperty* inst = pcc ? FindProperty(pcc, "ConstraintInstance") : nullptr;
    g_step = reinterpret_cast<StepFn>(FrameStepAddress());
    if (!pcc || !inst || !g_step) { HSP_LOG("joints: %s missing; joint settings run as the game made them", !g_step ? "FFrame::Step" : "PhysicsConstraintComponent"); return false; }
    const int32_t base = PropertyOffset(inst);
    const int32_t profile = Member("ConstraintInstance", "ProfileInstance", -1);
    const int32_t linear = Member("ConstraintProfileProperties", "LinearLimit", -1);
    const int32_t cone = Member("ConstraintProfileProperties", "ConeLimit", -1);
    const int32_t drive = Member("ConstraintProfileProperties", "LinearDrive", -1);
    const int32_t limit = Member("LinearConstraint", "Limit", 4);
    const int32_t motion[3] = {Member("LinearConstraint", "XMotion", 1), Member("LinearConstraint", "YMotion", 1), Member("LinearConstraint", "ZMotion", 1)};
    const int32_t drives[3] = {Member("LinearDriveConstraint", "XDrive", -1), Member("LinearDriveConstraint", "YDrive", -1),
                               Member("LinearDriveConstraint", "ZDrive", -1)};
    g_l.stiffness = Member("ConstraintDrive", "Stiffness", 4);
    g_l.damping = Member("ConstraintDrive", "Damping", 4);
    g_l.maxForce = Member("ConstraintDrive", "MaxForce", 4);
    const int32_t swingDeg = Member("ConeConstraint", "Swing1LimitDegrees", 4);
    const int32_t swingMot = Member("ConeConstraint", "Swing1Motion", 1);
    bool ok = base >= 0 && profile >= 0 && linear >= 0 && cone >= 0 && drive >= 0 && limit >= 0 && swingDeg >= 0 && swingMot >= 0 &&
              g_l.stiffness >= 0 && g_l.damping >= 0 && g_l.maxForce >= 0;
    for (int i = 0; i < 3; ++i) ok = ok && motion[i] >= 0 && drives[i] >= 0;
    if (!ok) { HSP_LOG("joints: the constraint's settings are not laid out as this mod expects; joint settings run as the game made them"); return false; }
    const int32_t p = base + profile;
    for (int i = 0; i < 3; ++i) { g_l.motion[i] = p + linear + motion[i]; g_l.drive[i] = p + drive + drives[i]; }
    g_l.limit = p + linear + limit;
    g_l.swingMotion = p + cone + swingMot;
    g_l.swingDegrees = p + cone + swingDeg;
    UFunction* fns[kKinds] = {};
    std::string seen;
    for (int k = 0; k < kKinds; ++k) {
        fns[k] = FindFunction(pcc, kNames[k]);
        std::string params;
        const bool shape = fns[k] && OuterOf(reinterpret_cast<UObject*>(fns[k])) == reinterpret_cast<UObject*>(pcc) &&
                           (FunctionFlags(fns[k]) & kFuncNative) && FunctionNative(fns[k]) &&
                           (k == kDrive ? ParamsAre(fns[k], {4, 4, 4}, params) : ParamsAre(fns[k], {1, 4}, params));
        seen += std::string(k ? "; " : "") + kNames[k] + "(" + params + ")";
        if (!shape) { HSP_LOG("joints: %s is not the function this mod knows (%s); joint settings run as the game made them", kNames[k], params.c_str()); return false; }
    }
    for (int k = 0; k < kKinds; ++k) {
        void* cur = FunctionNative(fns[k]);
        g_orig[k].store(reinterpret_cast<NativeFn>(cur), std::memory_order_release);
        SetFunctionNative(fns[k], reinterpret_cast<void*>(kThunks[k]));
    }
    HSP_LOG("joints: on %s", seen.c_str());
    return true;
}

void ConstraintFixes::Pass() {
    const bool want = active_ && s_.unchangedJoints;
    if (want && !tried_) { tried_ = true; installed_ = Install(); }
    g_on.store(want && installed_, std::memory_order_relaxed);
}

ConstraintCounts ConstraintFixes::Counts() const {
    ConstraintCounts c;
    c.calls = g_calls.load(std::memory_order_relaxed);
    c.skipped = g_skipped.load(std::memory_order_relaxed);
    c.on = g_on.load(std::memory_order_relaxed) && g_frameOk.load() >= 0;
    return c;
}

}  // namespace hsp
