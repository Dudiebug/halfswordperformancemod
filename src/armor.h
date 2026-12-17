// The armour fixes, run on the game thread a few times a second.
//
// The game gives each worn armour piece its own SkeletalMeshComponent running ABP_CopyPose, an anim blueprint whose
// only node copies the body's pose bone by bone every frame, and scales the piece's bounds by 10 (Willie_BP
// "Set Up Armor"). A fully armoured fighter has 10-20+ such pieces. Leader pose (SetLeaderPoseComponent) makes a piece
// reuse the body's bone transforms with no anim instance update or evaluation, and bounds taken from the body let
// the renderer cull armour off screen. Both are undone by clearing the leader again (the piece's own anim instance
// is never removed), which the A/B key does live.
//
// The same pass handles the fighter's own meshes when their settings are on: the body's 1000x bounds (Willie_BP
// "Set Up"), the skeleton mesh (leader pose, as for armour), and armour in hardware ray tracing.
#pragma once
#include "core/armor_policy.h"
#include "core/perf_core.h"
#include "ue/engine.h"
#include <cstdint>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace hsp {

struct ArmorCounts { int fighters = 0, pieces = 0, leader = 0, shadowOff = 0, rtOff = 0, bodyBounds = 0, headLeader = 0, uroOff = 0;
                     // since the start: passes a fighter was left alone (armour changing), pieces left alone while painted,
                     // pieces let go of the body's pose within the frame they left it, and the lifecycle queries that were
                     // unavailable. URO scans are deliberately sparse on stable fighters.
                     int64_t busySkips = 0, paintSkips = 0, fastLetGo = 0, busyUnknown = 0, paintUnknown = 0, restoreRetries = 0,
                             uroScans = 0, uroScanSkips = 0;
                     int hairOff = 0; };

class ArmorFixes {
public:
    explicit ArmorFixes(const core::Settings& s) : s_(s) {}   // s is read on every pass: the menu changes it live
    // gameMode: the ticking BP_HalfSwordGameMode_C (world context); fighters: this pass's live Willie_BP_C actors.
    // Cheap when there is nothing new.
    void Pass(ue::UObject* gameMode, const std::vector<ue::UObject*>& fighters);
    // Every frame: a fighter whose Worn Armor got shorter since the last look has the pieces that left it let go of
    // the body's pose now, not at the next pass (a cut-off helmet otherwise stays on the neck for up to 250 ms).
    void Frame();
    void SetActive(bool on) { active_ = on; }   // false: every fix undone on the next pass (the A/B key)
    bool Active() const { return active_; }
    ArmorCounts Counts() const { return counts_; }

private:
    using QueryState = core::ArmorQuery;
    struct PaintQuery { QueryState state = QueryState::Unknown; std::vector<ue::UObject*> meshes; };

    struct Piece : core::ArmorOverrides {
        int32_t index = -1;
        ue::UClass* cls = nullptr;
        ue::UObject* fighter = nullptr;
        int32_t fighterIndex = -1;
        ue::UClass* fighterClass = nullptr;
        ue::UObject* leaderBody = nullptr;
    };
    // A fighter's own meshes. scale/tick: the body's BoundsScale and VisibilityBasedAnimTickOption before this mod
    // changed them (0 / -1 = untouched). follower: the SK_Skeleton made to follow the body.
    // uro: the fighter's skeletal meshes whose update rate optimisation this mod turned off (object, its array slot).
    struct Body { ue::UObject* mesh = nullptr; float scale = 0; int tick = -1; ue::UObject* follower = nullptr;
                  std::vector<std::pair<ue::UObject*, int32_t>> uro; uint64_t wornKey = 0; uint64_t generation = 0;
                  int64_t uroLastScan = -4; int64_t uroRetryAt = 0; bool uroScanned = false; };
    struct VertexPaintRecord { bool original = false; int32_t index = -1; ue::UClass* cls = nullptr; };
    bool Prepare();
    bool CameraLocation(ue::UObject* gameMode, ue::FVector& out);
    void FixPiece(ue::UObject* piece, ue::UObject* body, Piece& rec, bool wantShadow);
    void LogBounds(ue::UObject* fighter, ue::UObject* body, ue::UObject* piece);   // for the in-game check of armor_bounds
    void FixBody(ue::UObject* body, Body& rec);
    void FixFollower(ue::UObject* fighter, ue::UObject* body, Body& rec);
    void FixUro(ue::UObject* fighter, Body& rec, bool immediate);
    bool PieceAlive(ue::UObject* piece, const Piece& rec) const;
    bool OwnerAlive(const Piece& rec) const;
    bool OwnerMatches(const Piece& rec, ue::UObject* fighter) const;
    ue::UObject* Parent(ue::UObject* comp) const;
    // The game is changing this fighter's armour (dismemberment, armour swap or set-up in progress): leave it alone.
    QueryState Busy(ue::UObject* fighter) const;
    // Meshes the game's vertex paint tasks are working on for this fighter right now (worker threads read their bones).
    PaintQuery Painting(ue::UObject* fighter);
    bool LetGo(ue::UObject* piece, Piece& rec);
    void VertexPaint(ue::UObject* fighter);
    bool RestoreVertexPaint(ue::UObject* fighter, VertexPaintRecord& rec);
    struct Watched { ue::UObject* fighter; int32_t index; ue::UClass* cls; int32_t worn; };
    // helmet_hair: a fighter's hair (GroomComponent) this mod stopped while a helmet hides it.
    struct Hair { int32_t index = -1; ue::UClass* cls = nullptr; };
    void HelmetHair(ue::UObject* fighter);
    void HairOn(ue::UObject* hair);
    bool HairVisible(ue::UObject* hair) const;
    std::unordered_map<ue::UObject*, Hair> hair_;
    ue::FProperty* visibleProp_ = nullptr;   // SceneComponent bVisible
    bool hairOk_ = false;

    const core::Settings& s_;
    bool active_ = true;
    bool prepared_ = false, unusable_ = false;
    ue::UClass* willie_ = nullptr;
    int32_t willieIndex_ = -1;          // its object array slot: a level change that unloads the class prepares again
    ue::UObject* statics_ = nullptr;    // GameplayStatics CDO
    int32_t wornOffset_ = -1;           // Willie_BP_C "Worn Armor" (TArray)
    int32_t parentOffset_ = -1;         // SceneComponent AttachParent (read directly instead of calling GetAttachParent)
    std::vector<ue::FProperty*> busyProps_;   // the game's three "in process" bools (those this build has)
    bool busyPropsComplete_ = false;          // a missing guard is unknown, never idle
    int32_t paintCompOffset_ = -1;      // Willie_BP_C BPC_RuntimeVertexPaintAndDetectionComponent
    ue::UClass* paintClass_ = nullptr;  // that component's class, for the prepared call below
    ue::PreparedCall paintTasks_;       // GetCurrentTasksMeshComponents (ReturnValue: TArray<UPrimitiveComponent*>)
    bool paintOk_ = false;
    std::vector<Watched> watched_;      // last pass's fighters and their Worn Armor length, for Frame
    int64_t busySkips_ = 0, paintSkips_ = 0, fastLetGo_ = 0;
    // Pieces seen on the last pass. Rebuilt every pass from the fighters' own Worn Armor arrays, so a destroyed piece
    // is dropped without ever being read.
    std::unordered_map<ue::UObject*, Piece> pieces_;
    std::unordered_map<ue::UObject*, bool> farFighters_;   // fighter -> its armour's shadows are off
    std::unordered_map<ue::UObject*, Body> bodies_;        // fighter -> what was changed on its own meshes
    std::string rtParam_;                 // SetVisibleInRayTracing's bool parameter ("" = not in this build)
    bool tickOptOk_ = false;              // VisibilityBasedAnimTickOption is the 1-byte field this mod expects
    bool followersOk_ = false;            // the skeleton field and AnimClass were found
    ue::PreparedCall components_;         // Actor.K2_GetComponentsByClass
    ue::UClass* skelClass_ = nullptr;
    bool uroOk_ = false;                  // bEnableUpdateRateOptimizations and K2_GetComponentsByClass were found
    bool followerLogged_ = false;
    ArmorCounts counts_;
    int failures_ = 0;
    int passes_ = 0;
    bool loggedBody_ = false;
    std::unordered_map<ue::UObject*, VertexPaintRecord> vertexPaint_; // only fighters whose switch this mod changed
    ue::UObject* gameMode_ = nullptr;
    int32_t gameModeIndex_ = -1;
    ue::UClass* gameModeClass_ = nullptr;
    uint64_t generation_ = 1;
    int64_t busyUnknown_ = 0, paintUnknown_ = 0, restoreRetries_ = 0, uroScans_ = 0, uroScanSkips_ = 0;
    ue::UObject* kismet_ = nullptr;
};

}  // namespace hsp
