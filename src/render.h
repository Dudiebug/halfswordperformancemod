// GPU work that looks the same for less, run with the armour pass (every 250 ms).
//
// Skin cache (skin_cache): the game's DefaultEngine.ini caps the GPU skin cache at 128 MB for the whole scene. Every
// skinned mesh past the cap (each armour piece is one) falls back to being skinned again in every pass that draws it:
// depth, base pass, each shadow cascade, velocity. The mod raises the cap to 512 MB on a card with 8 GB or more of video
// memory (256 MB on 6 GB or more); the meshes and how they look are the same. Never lowered; put back when turned off.
//
// Invisible meshes (invisible_meshes): Willie_BP gives some of its meshes the game's Invisible_Mat, a material that draws
// nothing. Such a mesh is still drawn into every shadow map and still built into the ray tracing scene each frame it
// moves. Where every material slot of a visible fighter mesh is Invisible_Mat, the mod turns its shadow and its ray
// tracing off (it shows in neither). It stays visible, so the engine's animation update rate for it is the same. A
// mesh that gets a real material again is put back on the next pass.
//
// Wound decals (decal_fade): Willie_BP spawns each wound decal with SetFadeScreenSize(0), so it is drawn at any
// distance, for its 120 s. The mod gives those decals a fade size of 0.001 of the screen: a decal fades out only when it
// is about a pixel across.
#pragma once
#include "core/perf_core.h"
#include "ue/engine.h"
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace hsp {

struct RenderCounts { int skinCacheMb = 0; int invisible = 0; int decals = 0; };

class RenderFixes {
public:
    explicit RenderFixes(const core::Settings& s) : s_(s) {}   // s is read on every pass: the menu changes it live
    using Console = void (*)(ue::UObject* worldContext, const char* command);
    void Pass(ue::UObject* gameMode, Console console);
    void SetActive(bool on) { active_ = on; }   // false: everything put back on the next pass (the A/B key)
    RenderCounts Counts() const { return counts_; }

private:
    // A mesh this mod changed: its shadow and ray tracing as they were.
    struct Mesh { int32_t index = -1; ue::UClass* cls = nullptr; bool shadow = false, rt = false; };
    struct Decal { int32_t index = -1; ue::UClass* cls = nullptr; };
    bool Prepare();
    void SkinCache(ue::UObject* gameMode, Console console);
    void Invisible(const std::vector<ue::UObject*>& fighters);
    void Decals(const std::vector<ue::UObject*>& fighters);
    std::vector<ue::UObject*> Components(ue::UObject* actor, ue::UClass* cls);
    bool AllInvisible(ue::UObject* comp, std::string* names);
    void Restore(ue::UObject* comp, const Mesh& m);
    void LogFighter(ue::UObject* fighter, const std::vector<ue::UObject*>& meshes);
    bool Same(ue::UObject* o, int32_t index, ue::UClass* cls) const;

    const core::Settings& s_;
    bool active_ = true;
    bool prepared_ = false, unusable_ = false;
    ue::UClass* willie_ = nullptr;
    int32_t willieIndex_ = -1;
    ue::UObject* statics_ = nullptr;
    ue::PreparedCall allActors_, components_;
    ue::UClass* meshClass_ = nullptr;
    ue::UClass* decalClass_ = nullptr;
    std::string rtParam_;          // SetVisibleInRayTracing's bool parameter ("" = not in this build)
    bool meshesOk_ = false, decalsOk_ = false;
    // Skin cache: the game's limit as first read (-1 = not read yet), the card's video memory, what the mod set.
    int skinOriginal_ = -1, skinTarget_ = 0, skinMode_ = -1, skinLogs_ = 0;
    std::unordered_map<ue::UObject*, Mesh> meshes_;           // meshes this mod changed
    std::unordered_map<ue::UObject*, int> fightersSeen_;      // fighter -> passes it has been seen on
    std::unordered_map<ue::UObject*, Decal> decals_;          // decals this mod gave a fade size (rebuilt every pass)
    bool fighterLogged_ = false;
    RenderCounts counts_;
};

}  // namespace hsp
