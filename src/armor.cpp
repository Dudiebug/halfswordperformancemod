#include "armor.h"
#include "log.h"
#include <algorithm>
#include <cmath>

namespace hsp {
using namespace ue;

namespace {
constexpr float kArmorBoundsScale = 1.0f;
struct TArrayRaw { UObject** data; int32_t num, max; };
static_assert(sizeof(TArrayRaw) == 16, "TArray header");

bool Alive(UObject* o) { return o && !IsGarbage(o); }

UObject* CallAttachParent(UObject* comp) {
    Call c(comp, "GetAttachParent");
    return c.valid() && c.invoke() ? c.get<UObject*>("ReturnValue") : nullptr;
}

bool SetLeader(UObject* piece, UObject* leader) {
    Call c(piece, "SetLeaderPoseComponent");
    if (!c.valid()) return false;
    c.set<UObject*>("NewLeaderBoneComponent", leader);
    c.set<bool>("bForceUpdate", leader != nullptr);
    c.set<bool>("bInFollowerShouldTickPose", false);
    return c.invoke();
}

bool SetBoundsScale(UObject* comp, float scale) {
    Call c(comp, "SetBoundsScale");
    return c.valid() && c.set<float>("NewBoundsScale", scale).invoke();
}

bool SetCastShadow(UObject* comp, bool on) {
    Call c(comp, "SetCastShadow");
    return c.valid() && c.set<bool>("NewCastShadow", on).invoke();
}

bool Near(double a, double b) { return std::fabs(a - b) < 1e-3; }

// The game's bounds for a body are 1000x (radius ~940 m: never culled, its shadow always drawn). Its physics bodies
// give bounds that follow the ragdoll; 2x leaves room for a limb that is between two bone updates.
constexpr float kBodyBoundsScale = 2.0f;
// Only the skeleton. The head (CharacterMesh_Head) is left to the game since 0.6.2: blunt hits paint it and squash it
// with morph targets, and the game's vertex paint tasks are where its own crashes are; a leader pose head may add to them.
constexpr const char* kFollower = "SK_Skeleton";
}  // namespace

bool ArmorFixes::Prepare() {
    if (prepared_ && willie_ && ObjectAt(willieIndex_) != reinterpret_cast<UObject*>(willie_)) {
        prepared_ = unusable_ = false;
        pieces_.clear();
        farFighters_.clear();
        bodies_.clear();
        watched_.clear();
        hair_.clear();
        paintClass_ = nullptr;
        paintOk_ = false;
    }
    if (prepared_) return !unusable_;
    willie_ = FindClass("Willie_BP_C");
    UObject* gs = FindObject("GameplayStatics", "Class");
    if (!willie_ || !gs) return false;   // not loaded yet: asked again next pass
    prepared_ = true;
    willieIndex_ = ObjectIndex(reinterpret_cast<UObject*>(willie_));
    statics_ = DefaultObject(reinterpret_cast<UClass*>(gs));
    // Every name this mod passes, checked once against the running build (a missing one = that fix stays off).
    UClass* skel = FindClass("SkeletalMeshComponent");
    UFunction* leader = skel ? FindFunction(skel, "SetLeaderPoseComponent") : nullptr;
    const bool leaderOk = leader && FindProperty(leader, "NewLeaderBoneComponent") && FindProperty(leader, "bForceUpdate") &&
                          FindProperty(leader, "bInFollowerShouldTickPose");
    UClass* prim = FindClass("PrimitiveComponent");
    UFunction* scale = prim ? FindFunction(prim, "SetBoundsScale") : nullptr;
    const bool boundsOk = scale && FindProperty(scale, "NewBoundsScale") && FindProperty(prim, "BoundsScale");
    if (UObject* ks = FindObject("KismetSystemLibrary", "Class")) kismet_ = DefaultObject(reinterpret_cast<UClass*>(ks));
    const bool armorOk = FindProperty(willie_, "Worn Armor") && FindProperty(willie_, "Mesh");
    HSP_LOG("armour: SetLeaderPoseComponent %s, SetBoundsScale %s, Worn Armor %s",
            leaderOk ? "ok" : "MISSING", boundsOk ? "ok" : "MISSING", armorOk ? "ok" : "MISSING");
    unusable_ = !armorOk || !leaderOk || !boundsOk;
    FProperty* worn = FindProperty(willie_, "Worn Armor");
    wornOffset_ = worn && PropertyType(worn) == "ArrayProperty" ? PropertyOffset(worn) : -1;
    FProperty* parent = FindProperty(FindClass("SceneComponent"), "AttachParent");
    parentOffset_ = parent && PropertySize(parent) == 8 ? PropertyOffset(parent) : -1;
    // Willie_BP sets these while it changes a fighter's armour or cuts a part off, and checks them before it touches
    // armour itself; this mod checks them too before it binds or lets go of a piece. Each one missing only drops itself.
    busyProps_.clear();
    std::string busyNames;
    for (const char* name : {"Dismemberment In Process", "Armor Swap In Process", "Setup Armor in Process"}) {
        FProperty* b = FindProperty(willie_, name);
        const bool ok = b && PropertyType(b) == "BoolProperty";
        if (ok) {
            // Through GetBoolValue, so a bitfield bool works too: kept as the property for each read.
            busyProps_.push_back(b);
        }
        busyNames += std::string(busyNames.empty() ? "" : ", ") + name + (ok ? "" : " MISSING");
    }
    // The vertex paint component and the meshes its tasks are on (those tasks read the meshes' bones on worker threads).
    paintOk_ = false;
    FProperty* pc = FindProperty(willie_, "BPC_RuntimeVertexPaintAndDetectionComponent");
    paintCompOffset_ = pc && PropertySize(pc) == 8 ? PropertyOffset(pc) : -1;
    HSP_LOG("armour: guards %s; vertex paint component %s", busyNames.c_str(), paintCompOffset_ >= 0 ? "ok" : "MISSING");
    UClass* groom = FindClass("GroomComponent");
    UClass* comp = FindClass("ActorComponent");
    visibleProp_ = FindProperty(FindClass("SceneComponent"), "bVisible");
    hairOk_ = groom && FindFunction(groom, "SetEnableSimulation") && comp && FindFunction(comp, "SetComponentTickEnabled") &&
              FindFunction(comp, "IsComponentTickEnabled") && visibleProp_ && FindProperty(willie_, "Hair") && FindProperty(willie_, "Player");
    if (s_.helmetHair) HSP_LOG("armour: helmet hair test %s", hairOk_ ? "ready" : "MISSING");
    if (unusable_) HSP_LOG("armour: this game build differs from the one the mod knows; armour fixes off");
    // The optional parts: each one missing only turns its own setting off.
    rtParam_.clear();
    if (UFunction* rt = prim ? FindFunction(prim, "SetVisibleInRayTracing") : nullptr) {
        const std::vector<FProperty*> ps = Params(rt);
        if (ps.size() == 1 && FindProperty(prim, "bVisibleInRayTracing")) rtParam_ = PropertyName(ps[0]);
    }
    FProperty* tickOpt = skel ? FindProperty(skel, "VisibilityBasedAnimTickOption") : nullptr;
    tickOptOk_ = tickOpt && PropertySize(tickOpt) == 1;
    const bool followersOk = skel && FindProperty(skel, "AnimClass") && FindProperty(prim, "AttachSocketName") &&
                             FindProperty(willie_, kFollower);
    HSP_LOG("armour: SetVisibleInRayTracing %s, VisibilityBasedAnimTickOption %s, skeleton mesh %s",
            rtParam_.empty() ? "MISSING" : rtParam_.c_str(), tickOptOk_ ? "ok" : "MISSING", followersOk ? "ok" : "MISSING");
    followersOk_ = followersOk;
    skelClass_ = skel;
    if (UClass* actor = FindClass("Actor")) components_ = PreparedCall(actor, "K2_GetComponentsByClass", {"ComponentClass", "ReturnValue"});
    uroOk_ = skel && components_.valid() && FindProperty(skel, "bEnableUpdateRateOptimizations");
    HSP_LOG("armour: update rate optimisation switch %s", uroOk_ ? "ok" : "MISSING");
    return !unusable_;
}

UObject* ArmorFixes::Parent(UObject* comp) const {
    if (!comp) return nullptr;
    if (parentOffset_ >= 0) return *reinterpret_cast<UObject* const*>(reinterpret_cast<const uint8_t*>(comp) + parentOffset_);
    return CallAttachParent(comp);
}

// The piece is still the object first seen at its slot (a freed piece's memory is never read: the slot is checked first).
bool ArmorFixes::PieceAlive(UObject* piece, const Piece& rec) const {
    return piece && rec.index >= 0 && ObjectAt(rec.index) == piece && ClassOf(piece) == rec.cls && !IsGarbage(piece);
}

bool ArmorFixes::Busy(UObject* fighter) const {
    for (FProperty* p : busyProps_) {
        bool on = false;
        if (GetBoolValue(p, reinterpret_cast<uint8_t*>(fighter) + PropertyOffset(p), on) && on) return true;
    }
    return false;
}

std::vector<UObject*> ArmorFixes::Painting(UObject* fighter) {
    if (paintCompOffset_ < 0) return {};
    UObject* comp = *reinterpret_cast<UObject* const*>(reinterpret_cast<const uint8_t*>(fighter) + paintCompOffset_);
    if (!Alive(comp)) return {};
    if (ClassOf(comp) != paintClass_) {   // prepared once per class (the first fighter's, again after a level change)
        paintClass_ = ClassOf(comp);
        paintOk_ = false;
        paintTasks_ = PreparedCall(paintClass_, "GetCurrentTasksMeshComponents", {"ReturnValue"});
        UFunction* fn = paintTasks_.function();
        FProperty* ret = fn ? FindProperty(fn, "ReturnValue") : nullptr;
        FProperty* inner = ArrayInner(ret);
        paintOk_ = paintTasks_.valid() && inner && PropertyType(inner) == "ObjectProperty" && PropertySize(inner) == 8;
        HSP_LOG("armour: vertex paint tasks' meshes %s", paintOk_ ? "readable (pieces being painted are left alone)" : "MISSING");
    }
    if (!paintOk_ || !paintTasks_.invoke(comp)) return {};
    const TArrayRaw a = paintTasks_.take<TArrayRaw>(0);
    if (!a.data || a.num <= 0 || a.num > 4096) return {};
    return std::vector<UObject*>(a.data, a.data + a.num);
}

// A piece that left its body (cut off with a limb or the head, or dropped) stops following the body's pose.
void ArmorFixes::LetGo(UObject* piece, Piece& rec) {
    if (rec.scale > 0 && SetBoundsScale(piece, rec.scale)) rec.scale = 0;
    SetLeader(piece, nullptr);
    rec.leader = false;
}

bool ArmorFixes::HairVisible(UObject* hair) const {
    bool v = true;
    return !visibleProp_ || !GetBoolValue(visibleProp_, reinterpret_cast<uint8_t*>(hair) + PropertyOffset(visibleProp_), v) || v;
}

void ArmorFixes::HairOn(UObject* hair) {
    Call(hair, "SetEnableSimulation").set<bool>("bInEnableSimulation", true).invoke();
    Call(hair, "SetComponentTickEnabled").set<bool>("bEnabled", true).invoke();
}

// helmet_hair (a test): Willie_BP hides the hair under a helmet (SetVisibility false) but leaves it simulating. The
// fighter's own camera code is the only other caller of SetEnableSimulation, and only for the player, so only other
// fighters are touched. Back on when the hair shows again (Frame) or the setting goes off.
void ArmorFixes::HelmetHair(UObject* w) {
    if (!hairOk_) return;
    bool player = true;
    if (!GetBool(w, "Player", player) || player) return;
    UObject* const* f = Field<UObject*>(w, "Hair");
    UObject* hair = f ? *f : nullptr;
    if (!Alive(hair) || hair_.count(hair) || HairVisible(hair)) return;
    bool ticking = false;
    {
        Call t(hair, "IsComponentTickEnabled");
        ticking = t.valid() && t.invoke() && t.get<bool>("ReturnValue");
    }
    if (!ticking) return;   // the game stopped it itself: left alone
    if (!Call(hair, "SetEnableSimulation").set<bool>("bInEnableSimulation", false).invoke()) return;
    Call(hair, "SetComponentTickEnabled").set<bool>("bEnabled", false).invoke();
    hair_[hair] = Hair{ObjectIndex(hair), ClassOf(hair)};
}

bool ArmorFixes::CameraLocation(UObject* gameMode, FVector& out) {
    Call cm(statics_, "GetPlayerCameraManager");
    if (!cm.valid() || !cm.set<UObject*>("WorldContextObject", gameMode).set<int32_t>("PlayerIndex", 0).invoke()) return false;
    UObject* cam = cm.get<UObject*>("ReturnValue");
    if (!Alive(cam)) return false;
    Call loc(cam, "GetCameraLocation");
    if (!loc.valid() || !loc.invoke()) return false;
    out = loc.get<FVector>("ReturnValue");
    return true;
}

void ArmorFixes::FixPiece(UObject* piece, UObject* body, Piece& rec, bool wantShadow) {
    // A piece the game moves off the body (a helmet onto a cut-off head) keeps following the body's bones under leader
    // pose: it stays at the neck while the head flies (double heads). Off the body, leader pose is undone.
    const bool onBody = Parent(piece) == body;
    const bool wantLeader = active_ && s_.armorLeaderPose && (onBody || !rec.leader);
    if (wantLeader && !rec.leader) {
        // Only a piece the game attached to the body itself (a cut-off limb's or a dropped piece's is left alone).
        if (onBody && SetLeader(piece, body)) {
            rec.leader = true;
        } else if (failures_ < 5) {
            ++failures_;
            HSP_LOG("armour: %s not on its fighter's body; left as the game set it up", ObjectName(piece).c_str());
        }
    } else if (!wantLeader && rec.leader) {
        if (rec.scale > 0 && SetBoundsScale(piece, rec.scale)) rec.scale = 0;
        SetLeader(piece, nullptr);
        rec.leader = false;
    }
    // The game gives each piece 10x bounds (its own box at the body's root would miss a fighter lying down). Under
    // leader pose the piece's bounds come from the body's physics bodies, so they need no margin.
    const bool wantBounds = rec.leader && s_.armorBounds;
    if (wantBounds && rec.scale == 0) {
        const float* scale = Field<float>(piece, "BoundsScale");
        if (scale && *scale > kArmorBoundsScale) {
            const float was = *scale;
            if (SetBoundsScale(piece, kArmorBoundsScale)) rec.scale = was;
        }
    } else if (!wantBounds && rec.scale > 0 && SetBoundsScale(piece, rec.scale)) {
        rec.scale = 0;
    }
    const bool wantOff = active_ && s_.shadowTrim && !wantShadow;
    if (wantOff != rec.shadowOff && SetCastShadow(piece, !wantOff)) rec.shadowOff = wantOff;
    // Out of hardware ray tracing: Lumen's reflections and GI skip the piece (its ray tracing geometry is rebuilt every
    // frame it moves). A piece the game already keeps out is left alone, so turning this on again restores only ours.
    if (rtParam_.empty()) return;
    const bool wantRtOff = active_ && !s_.armorRayTracing;
    if (wantRtOff && !rec.rtOff) {
        bool visible = false;
        if (GetBool(piece, "bVisibleInRayTracing", visible) && visible) {
            Call c(piece, "SetVisibleInRayTracing");
            if (c.valid() && c.set<bool>(rtParam_, false).invoke()) rec.rtOff = true;
        }
    } else if (!wantRtOff && rec.rtOff) {
        Call c(piece, "SetVisibleInRayTracing");
        if (c.valid() && c.set<bool>(rtParam_, true).invoke()) rec.rtOff = false;
    }
}

// The body's bounds. VisibilityBasedAnimTickOption goes to AlwaysTickPoseAndRefreshBones first: with bounds that can
// leave the screen, the default (AlwaysTickPose) would stop refreshing the bones of a body nobody sees, and the
// armour following it would freeze. Undone in the other order.
void ArmorFixes::FixBody(UObject* body, Body& rec) {
    const bool want = active_ && s_.bodyBounds && tickOptOk_;
    uint8_t* tick = tickOptOk_ ? Field<uint8_t>(body, "VisibilityBasedAnimTickOption") : nullptr;
    const float* scale = Field<float>(body, "BoundsScale");
    if (want && tick && scale && *scale > kBodyBoundsScale) {   // also when the game set its 1000x again
        const float was = *scale;
        if (rec.tick < 0) { rec.tick = *tick; *tick = 0; }
        if (SetBoundsScale(body, kBodyBoundsScale) && rec.scale == 0) rec.scale = was;
    } else if (!want && (rec.scale > 0 || rec.tick >= 0)) {
        if (rec.scale > 0 && SetBoundsScale(body, rec.scale)) rec.scale = 0;
        if (rec.scale == 0 && rec.tick >= 0 && tick) { *tick = uint8_t(rec.tick); rec.tick = -1; }
    }
}

// SK_Skeleton. Only when the mesh copies the body's pose the way armour does:
// a CopyPose anim blueprint, attached to the body at its root with no offset. Anything else is logged and left alone.
// Tight body bounds let the engine's update rate optimisation (URO) run: it is kept per actor and the 1000x bounds
// pinned it to every frame. Once it skips frames, the head and the dismembered parts (ABP_CopyPose, copying the body
// bone by bone) copy a pose that is out of date, and a dismembered corpse's head floats off its neck. So while the
// body's bounds are this mod's, every skeletal mesh on the fighter updates every frame, as it did with the game's
// bounds. Parts added later (dismemberment) are caught on the next pass. Put back when the bounds are.
void ArmorFixes::FixUro(UObject* fighter, Body& rec) {
    const bool want = active_ && s_.bodyBounds && uroOk_ && rec.scale > 0;
    if (want) {
        components_.put<UClass*>(0, skelClass_);
        if (!components_.invoke(fighter)) return;
        const TArrayRaw a = components_.take<TArrayRaw>(1);
        if (!a.data || a.num <= 0 || a.num > 4096) return;
        const std::vector<UObject*> meshes(a.data, a.data + a.num);
        for (UObject* m : meshes) {
            bool on = false;
            if (!Alive(m) || !GetBool(m, "bEnableUpdateRateOptimizations", on) || !on) continue;
            if (SetBool(m, "bEnableUpdateRateOptimizations", false)) rec.uro.emplace_back(m, ObjectIndex(m));
        }
        return;
    }
    for (const auto& [m, index] : rec.uro)
        if (ObjectAt(index) == m && Alive(m)) SetBool(m, "bEnableUpdateRateOptimizations", true);
    rec.uro.clear();
}

void ArmorFixes::FixFollower(UObject* fighter, UObject* body, Body& rec) {
    UObject* const* field = Field<UObject*>(fighter, kFollower);
    UObject* m = field ? *field : nullptr;
    UObject*& done = rec.follower;
    if (done && done != m) done = nullptr;   // the game replaced the mesh: the old one is gone
    const bool want = active_ && s_.headLeaderPose && followersOk_;
    if (!Alive(m) || !followersOk_) return;
    if (!want && done && SetLeader(m, nullptr)) done = nullptr;
    // The game moved the skeleton off the body after it was bound: it no longer follows the body's bones.
    if (done && Parent(m) != body && SetLeader(m, nullptr)) {
        done = nullptr;
        HSP_LOG("follower: %s left its body; it follows its own pose again", ObjectName(fighter).c_str());
        return;
    }
    if (done || (!want && followerLogged_)) return;
    UClass* const* anim = Field<UClass*>(m, "AnimClass");
    const std::string animName = anim && *anim ? ObjectName(reinterpret_cast<UObject*>(*anim)) : "none";
    const FName* socket = Field<FName>(m, "AttachSocketName");
    const FVector* loc = Field<FVector>(m, "RelativeLocation");
    const FRotator* rot = Field<FRotator>(m, "RelativeRotation");
    const FVector* sc = Field<FVector>(m, "RelativeScale3D");
    const bool parentOk = Parent(m) == body;
    const bool socketOk = socket && socket->index == 0;
    const bool offsetOk = loc && rot && sc && Near(loc->x, 0) && Near(loc->y, 0) && Near(loc->z, 0) && Near(rot->pitch, 0) &&
                          Near(rot->yaw, 0) && Near(rot->roll, 0) && Near(sc->x, 1) && Near(sc->y, 1) && Near(sc->z, 1);
    const bool copyPose = animName.find("CopyPose") != std::string::npos;
    if (!followerLogged_) {
        followerLogged_ = true;
        HSP_LOG("follower: %s anim %s, on the body %s, socket %s, offset %s", kFollower, animName.c_str(), parentOk ? "yes" : "no",
                socketOk ? "none" : socket ? NameToString(*socket).c_str() : "?", offsetOk ? "none" : "yes");
    }
    if (want && copyPose && parentOk && socketOk && offsetOk && SetLeader(m, body)) done = m;
}

// Every 10 s, one fighter: where the game's bounds for the body and for one leader-pose piece sit. With armor_bounds=1
// the piece's centre should follow the body's when the fighter is down; if it stays at the capsule, the 10x was needed.
// The first time, also what the body's 1000x bounds (Willie_BP Set Up) may be covering for.
void ArmorFixes::LogBounds(UObject* fighter, UObject* body, UObject* piece) {
    if (!kismet_) return;
    auto bounds = [&](UObject* c, FVector& o, double& r) {
        Call b(kismet_, "GetComponentBounds");
        if (!b.valid() || !b.set<UObject*>("Component", c).invoke()) return false;
        o = b.get<FVector>("Origin");
        r = b.get<float>("SphereRadius");
        return true;
    };
    FVector bo{}, po{};
    double br = 0, pr = 0;
    if (!bounds(body, bo, br) || !bounds(piece, po, pr)) return;
    const float* bs = Field<float>(body, "BoundsScale");
    const float* ps = Field<float>(piece, "BoundsScale");
    const uint8_t* bt = Field<uint8_t>(body, "VisibilityBasedAnimTickOption");
    HSP_LOG("bounds: %s body (%.0f %.0f %.0f) r %.0f scale %.1f tick %d; %s (%.0f %.0f %.0f) r %.0f scale %.1f",
            ObjectName(fighter).c_str(), bo.x, bo.y, bo.z, br, bs ? *bs : -1.0f, bt ? *bt : -1, ObjectName(piece).c_str(), po.x, po.y,
            po.z, pr, ps ? *ps : -1.0f);
    if (loggedBody_) return;
    loggedBody_ = true;
    UObject* const* driverField = Field<UObject*>(fighter, "DriverSkeleton");
    for (UObject* m : {body, driverField ? *driverField : nullptr}) {
        if (!Alive(m)) continue;
        const uint8_t* tick = Field<uint8_t>(m, "VisibilityBasedAnimTickOption");
        const int32_t* lod = Field<int32_t>(m, "ForcedLodModel");
        bool uro = false;
        const bool uroOk = GetBool(m, "bEnableUpdateRateOptimizations", uro);
        HSP_LOG("bounds: %s VisibilityBasedAnimTickOption %d, bEnableUpdateRateOptimizations %d, ForcedLodModel %d",
                ObjectName(m).c_str(), tick ? *tick : -1, uroOk ? uro : -1, lod ? *lod : -1);
    }
}

void ArmorFixes::Pass(UObject* gameMode, const std::vector<UObject*>& fighters) {
    if (!Prepare()) return;
    FVector cam{};
    const bool haveCam = s_.shadowTrim && active_ && CameraLocation(gameMode, cam);
    std::unordered_map<UObject*, Piece> seen;
    std::unordered_map<UObject*, bool> far;
    std::unordered_map<UObject*, Body> bodies;
    std::unordered_map<UObject*, std::vector<UObject*>> painting;   // fighter -> meshes its paint tasks are on now
    std::unordered_map<UObject*, bool> busy;                         // fighter -> its armour is being changed now
    std::vector<Watched> watched;
    ArmorCounts n;
    bool logged = false;
    auto isPainted = [&](UObject* w, UObject* piece) {
        auto it = painting.find(w);
        return it != painting.end() && std::find(it->second.begin(), it->second.end(), piece) != it->second.end();
    };
    for (UObject* w : fighters) {
        if (!Alive(w)) continue;
        ++n.fighters;
        // The game's own switch, set again on every pass; turned on again in the menu, set back to the game's default.
        if (!s_.vertexPaint) paintTouched_ = SetBool(w, "Force Disable Vertex Paint", true) || paintTouched_;
        else if (paintTouched_) SetBool(w, "Force Disable Vertex Paint", false);
        UObject* const* meshField = Field<UObject*>(w, "Mesh");
        UObject* body = meshField ? *meshField : nullptr;
        auto* worn = static_cast<TArrayRaw*>(FieldPtr(w, "Worn Armor"));
        watched.push_back({w, ObjectIndex(w), ClassOf(w), worn && worn->data ? worn->num : 0});
        const bool changing = Busy(w);
        busy[w] = changing;
        if (changing) {
            // Willie_BP is in the middle of cutting a part off or changing armour: everything stays as it is until it
            // is done (the next pass looks again).
            ++busySkips_;
            if (auto bt = bodies_.find(w); bt != bodies_.end()) bodies[w] = bt->second;
            if (auto ft = farFighters_.find(w); ft != farFighters_.end()) far[w] = ft->second;
            for (const auto& [piece, rec] : pieces_)
                if (rec.fighter == w) seen[piece] = rec;
            continue;
        }
        if (!Alive(body)) continue;
        {
            auto bt = bodies_.find(w);
            Body brec = bt == bodies_.end() || bt->second.mesh != body ? Body{} : bt->second;
            brec.mesh = body;
            FixBody(body, brec);
            FixFollower(w, body, brec);
            FixUro(w, brec);
            n.bodyBounds += brec.scale > 0;
            n.uroOff += int(brec.uro.size());
            n.headLeader += brec.follower != nullptr;
            bodies[w] = brec;
        }
        if (active_ && s_.helmetHair) HelmetHair(w);
        if (!worn || !worn->data || worn->num <= 0 || worn->num > 256) continue;

        bool shadow = true;
        if (haveCam) {
            Call at(w, "K2_GetActorLocation");
            if (at.valid() && at.invoke()) {
                const FVector p = at.get<FVector>("ReturnValue");
                const double m = std::sqrt((p.x - cam.x) * (p.x - cam.x) + (p.y - cam.y) * (p.y - cam.y) + (p.z - cam.z) * (p.z - cam.z)) / 100.0;
                auto it = farFighters_.find(w);
                shadow = core::ShadowWanted(it == farFighters_.end() || !it->second, m, s_.shadowTrimMeters);
            }
        }
        far[w] = !shadow;
        painting[w] = Painting(w);
        // Copied first: a call below could run game code that changes the array.
        const std::vector<UObject*> list(worn->data, worn->data + worn->num);
        for (UObject* piece : list) {
            if (!Alive(piece) || seen.count(piece)) continue;
            auto it = pieces_.find(piece);
            const bool known = it != pieces_.end() && PieceAlive(piece, it->second);
            Piece rec = known ? it->second : Piece{};
            if (!known) { rec.index = ObjectIndex(piece); rec.cls = ClassOf(piece); }
            rec.fighter = w;
            if (isPainted(w, piece)) {
                // A vertex paint task reads this piece's bones on a worker thread right now: its leader is not changed under it.
                ++paintSkips_;
            } else {
                FixPiece(piece, body, rec, shadow);
            }
            seen[piece] = rec;
            ++n.pieces;
            n.leader += rec.leader;
            n.shadowOff += rec.shadowOff;
            n.rtOff += rec.rtOff;
        }
        if (!logged && passes_ % 40 == 0 && !list.empty()) {
            auto it = seen.find(list.front());
            if (it != seen.end() && it->second.leader) { LogBounds(w, body, list.front()); logged = true; }
        }
    }
    // A piece no longer worn (cut off with its limb or head, or dropped) is let go of its body's pose. One that is gone
    // (its slot holds something else) is dropped without being read.
    for (auto& [piece, rec] : pieces_) {
        if (!rec.leader || seen.count(piece) || !PieceAlive(piece, rec)) continue;
        if ((busy.count(rec.fighter) && busy[rec.fighter]) || isPainted(rec.fighter, piece)) {
            seen[piece] = rec;   // its fighter's armour is being changed, or it is being painted: next pass
            continue;
        }
        LetGo(piece, rec);
    }
    if (!active_ || !s_.helmetHair) {
        for (const auto& [hair, rec] : hair_)
            if (ObjectAt(rec.index) == hair && ClassOf(hair) == rec.cls && !IsGarbage(hair)) HairOn(hair);
        hair_.clear();
    }
    n.hairOff = int(hair_.size());
    ++passes_;
    pieces_.swap(seen);
    farFighters_.swap(far);
    bodies_.swap(bodies);
    watched_.swap(watched);
    n.busySkips = busySkips_;
    n.paintSkips = paintSkips_;
    n.fastLetGo = fastLetGo_;
    counts_ = n;
}

void ArmorFixes::Frame() {
    for (auto it = hair_.begin(); it != hair_.end();) {
        UObject* hair = it->first;
        if (ObjectAt(it->second.index) != hair || ClassOf(hair) != it->second.cls || IsGarbage(hair)) { it = hair_.erase(it); continue; }
        if (HairVisible(hair)) { HairOn(hair); it = hair_.erase(it); continue; }   // the helmet came off: this frame
        ++it;
    }
    if (!prepared_ || unusable_ || wornOffset_ < 0 || watched_.empty()) return;
    for (Watched& f : watched_) {
        UObject* w = ObjectAt(f.index);
        if (w != f.fighter || ClassOf(w) != f.cls || IsGarbage(w)) continue;
        const auto* worn = reinterpret_cast<const TArrayRaw*>(reinterpret_cast<const uint8_t*>(w) + wornOffset_);
        const int32_t num = worn->data ? worn->num : 0;
        const bool shorter = num < f.worn;
        f.worn = num;
        if (!shorter || num < 0 || num > 256 || Busy(w)) continue;
        // A piece left this fighter's Worn Armor since the last look: the ones following the body that are not in it
        // any more are let go now.
        const std::vector<UObject*> list(worn->data, worn->data + num);
        std::vector<UObject*> painted;
        bool paintedRead = false;
        for (auto& [piece, rec] : pieces_) {
            if (rec.fighter != w || !rec.leader || std::find(list.begin(), list.end(), piece) != list.end()) continue;
            if (!PieceAlive(piece, rec)) continue;
            if (!paintedRead) { painted = Painting(w); paintedRead = true; }
            if (std::find(painted.begin(), painted.end(), piece) != painted.end()) continue;   // the pass tries again
            LetGo(piece, rec);
            ++fastLetGo_;
        }
    }
}

}  // namespace hsp
