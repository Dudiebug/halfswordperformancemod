#include "render.h"
#include "log.h"
#include "physics.h"
#include <windows.h>
#include <dxgi.h>
#include <cstdio>
#include <algorithm>
#include <cstring>

namespace hsp {
using namespace ue;

namespace {
struct TArrayRaw { UObject** data; int32_t num, max; };
static_assert(sizeof(TArrayRaw) == 16, "TArray header");
constexpr const char* kInvisible = "Invisible_Mat";
constexpr float kDecalFade = 0.001f;
constexpr const char* kSkinLimit = "r.SkinCache.SceneMemoryLimitInMB";
constexpr int kSettlePasses = 8;   // 2 s
constexpr size_t kLoggedClasses = 3;   // the one-time fighter log: the hub mannequin and the fight's fighter classes

bool Alive(UObject* o) { return o && !IsGarbage(o); }

bool Flag(UObject* o, const char* prop) {
    bool v = false;
    return GetBool(o, prop, v) && v;
}

// The largest dedicated video memory of the hardware adapters, in MB (0 = not known). dxgi.dll is loaded here, not
// linked, so the mod has no new import.
int VideoMemoryMb() {
    HMODULE dxgi = LoadLibraryW(L"dxgi.dll");
    if (!dxgi) return 0;
    using Create = HRESULT(WINAPI*)(REFIID, void**);
    auto create = reinterpret_cast<Create>(reinterpret_cast<void*>(GetProcAddress(dxgi, "CreateDXGIFactory1")));
    IDXGIFactory1* factory = nullptr;
    if (!create || FAILED(create(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory))) || !factory) { FreeLibrary(dxgi); return 0; }
    SIZE_T best = 0;
    IDXGIAdapter1* adapter = nullptr;
    for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND && i < 16; ++i) {
        DXGI_ADAPTER_DESC1 d{};
        if (SUCCEEDED(adapter->GetDesc1(&d)) && !(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) && d.DedicatedVideoMemory > best) best = d.DedicatedVideoMemory;
        adapter->Release();
    }
    factory->Release();
    FreeLibrary(dxgi);   // the game has its own reference: this only drops the one taken above
    return int(best / (1024 * 1024));
}

// The skin cache size for a card: 512 MB with 8 GB or more, 256 MB with 6 GB or more, else the game's own.
int SkinTarget(int vramMb, int original) {
    const int want = vramMb >= 7900 ? 512 : vramMb >= 5900 ? 256 : 0;
    return want > original ? want : original;
}

}  // namespace

bool RenderFixes::Prepare() {
    if (prepared_ && willie_ && ObjectAt(willieIndex_) != reinterpret_cast<UObject*>(willie_)) {
        prepared_ = unusable_ = false;
        for (auto& [mesh, record] : meshes_)
            if (Same(mesh, record.index, record.cls)) Restore(mesh, record);
        meshes_.clear();
        materialCache_.clear();
        fightersSeen_.clear();
        ResetDecals();
        decalWorld_ = {};
        decalForceScan_ = true;
        decalBackoff_.Reset();
        loggedClasses_.clear();
    }
    if (prepared_) return !unusable_;
    willie_ = FindClass("Willie_BP_C");
    UObject* gs = FindObject("GameplayStatics", "Class");
    UClass* actor = FindClass("Actor");
    if (!willie_ || !gs || !actor) return false;
    prepared_ = true;
    willieIndex_ = ObjectIndex(reinterpret_cast<UObject*>(willie_));
    statics_ = DefaultObject(reinterpret_cast<UClass*>(gs));
    components_ = PreparedCall(actor, "K2_GetComponentsByClass", {"ComponentClass", "ReturnValue"});
    meshClass_ = FindClass("MeshComponent");
    decalClass_ = FindClass("DecalComponent");
    UClass* prim = FindClass("PrimitiveComponent");
    rtParam_.clear();
    if (UFunction* rt = prim ? FindFunction(prim, "SetVisibleInRayTracing") : nullptr) {
        const std::vector<FProperty*> ps = Params(rt);
        if (ps.size() == 1 && FindProperty(prim, "bVisibleInRayTracing")) rtParam_ = PropertyName(ps[0]);
    }
    UFunction* shadow = prim ? FindFunction(prim, "SetCastShadow") : nullptr;
    meshesOk_ = meshClass_ && prim && shadow && FindProperty(shadow, "NewCastShadow") && FindFunction(prim, "GetMaterial") &&
                FindFunction(prim, "GetNumMaterials") && FindProperty(prim, "CastShadow") && FindProperty(prim, "bCastHiddenShadow") &&
                FindProperty(FindClass("SceneComponent"), "bVisible") && FindProperty(FindClass("SceneComponent"), "bHiddenInGame") &&
                FindProperty(FindClass("MaterialInstance"), "Parent");
    UFunction* fade = decalClass_ ? FindFunction(decalClass_, "SetFadeScreenSize") : nullptr;
    decalsOk_ = fade && FindProperty(fade, "NewFadeScreenSize") && FindProperty(decalClass_, "FadeScreenSize") &&
                PropertySize(FindProperty(decalClass_, "FadeScreenSize")) == 4;
    unusable_ = !components_.valid();
    HSP_LOG("render: components %s, invisible meshes %s (ray tracing %s), wound decals %s", unusable_ ? "MISSING" : "ok",
            meshesOk_ ? "ok" : "MISSING", rtParam_.empty() ? "MISSING" : "ok", decalsOk_ ? "ok" : "MISSING");
    return !unusable_;
}

std::vector<UObject*> RenderFixes::Components(UObject* actor, UClass* cls) {
    if (!actor || !cls) return {};
    components_.put<UClass*>(0, cls);
    {
        auto outputs = components_.ScopedOutputs();
        if (!components_.invoke(actor)) return {};
        const TArrayRaw a = components_.take<TArrayRaw>(1);
        if (!a.data || a.num <= 0 || a.num > a.max || a.num > 4096) return {};
        return std::vector<UObject*>(a.data, a.data + a.num);
    }
}

bool RenderFixes::Same(UObject* o, int32_t index, UClass* cls) const {
    return o && index >= 0 && ObjectAt(index) == o && ClassOf(o) == cls && !IsGarbage(o);
}

RenderFixes::Identity RenderFixes::Identify(UObject* object) const {
    Identity identity;
    if (!Alive(object)) return identity;
    identity.object = object;
    identity.index = ObjectIndex(object);
    identity.cls = ClassOf(object);
    return identity;
}

bool RenderFixes::Valid(const Identity& identity) const {
    return identity.object && identity.index >= 0 && ObjectAt(identity.index) == identity.object && !IsGarbage(identity.object) &&
           ClassOf(identity.object) == identity.cls;
}

bool RenderFixes::Same(const Identity& a, const Identity& b) const {
    return core::render_scan::SameIdentity(a, b) && Valid(a);
}

// Skin cache: read once, raised while on, put back when off. Read again every pass: if something set it back (a
// settings change in the game), it is raised again. A value someone else set is never put back.
void RenderFixes::SkinCache(UObject* gameMode, Console console) {
    if (skinOriginal_ < 0) {
        if (!s_.skinCache) return;
        int limit = 0, compiled = -1;
        if (!ReadConsoleInt(kSkinLimit, limit) || !ReadConsoleInt("r.SkinCache.Mode", skinMode_)) return;
        ReadConsoleInt("r.SkinCache.CompileShaders", compiled);
        skinOriginal_ = limit;
        const int vram = VideoMemoryMb();
        skinTarget_ = skinMode_ != 0 && compiled != 0 ? SkinTarget(vram, limit) : limit;
        HSP_LOG("render: skin cache mode %d (shaders %d), limit %d MB, video memory %d MB: %s", skinMode_, compiled, limit, vram,
                skinTarget_ > limit ? "raised" : "left as it is");
    }
    if (skinTarget_ <= skinOriginal_) return;
    const bool on = active_ && s_.skinCache;
    int now = 0;
    if (!ReadConsoleInt(kSkinLimit, now)) return;
    const int want = on ? skinTarget_ : skinOriginal_;
    if (on ? now != skinTarget_ : now == skinTarget_) {
        char cmd[80];
        std::snprintf(cmd, sizeof cmd, "%s %d", kSkinLimit, want);
        console(gameMode, cmd);
        int after = -1;
        ReadConsoleInt(kSkinLimit, after);
        if (skinLogs_ < 10) { ++skinLogs_; HSP_LOG("render: skin cache limit %d -> %d MB (reads back %d)", now, want, after); }
        now = after;
    }
    counts_.skinCacheMb = now == skinTarget_ ? now : 0;
}

void RenderFixes::Apply(CvarRule& r, bool want, int value, UObject* gameMode, Console console) {
    if (!r.read) {
        if (!want) return;   // never wanted yet: not even read
        r.read = true;
        r.readable = ReadConsoleInt(r.cvar, r.original);
        HSP_LOG("render: %s is %s", r.cvar, r.readable ? std::to_string(r.original).c_str() : "not readable (left alone)");
    }
    if (!r.readable) return;
    int now = 0;
    if (!ReadConsoleInt(r.cvar, now)) return;
    char cmd[96];
    if (want) {
        if (now == value) { if (r.set == kNone && now != r.original) r.set = value; return; }
        if (r.set != kNone && now != r.set) {   // something else changed it after this mod did: theirs from now on
            if (r.logs++ < 3) HSP_LOG("render: %s changed to %d by the game; set to %d again", r.cvar, now, value);
        }
        std::snprintf(cmd, sizeof cmd, "%s %d", r.cvar, value);
        console(gameMode, cmd);
        r.set = value;
        if (r.logs++ < 6) HSP_LOG("render: %s %d -> %d", r.cvar, now, value);
    } else if (r.set != kNone) {
        if (now == r.set) {
            std::snprintf(cmd, sizeof cmd, "%s %d", r.cvar, r.original);
            console(gameMode, cmd);
            if (r.logs++ < 6) HSP_LOG("render: %s back to the game's %d", r.cvar, r.original);
        }
        r.set = kNone;
    }
}

bool RenderFixes::IndoorMap(UObject* gameMode) {
    if (!levelNameTried_) {
        levelNameTried_ = true;
        if (UObject* gs = FindObject("GameplayStatics", "Class"))
            levelName_ = PreparedCall(reinterpret_cast<UClass*>(gs), "GetCurrentLevelName", {"WorldContextObject", "bRemovePrefixString", "ReturnValue"});
        if (!levelName_.valid()) HSP_LOG("render: GetCurrentLevelName MISSING; indoor_clouds does nothing");
    }
    UObject* gs = FindObject("GameplayStatics", "Class");
    UObject* cdo = gs ? DefaultObject(reinterpret_cast<UClass*>(gs)) : nullptr;
    if (!levelName_.valid() || !cdo) return false;
    levelName_.put<UObject*>(0, gameMode).put<bool>(1, true);
    {
        auto outputs = levelName_.ScopedOutputs();
        if (!levelName_.invoke(cdo)) return false;
        const FStringArg name = levelName_.take<FStringArg>(2);
        const std::string level = ReadFString(&name);
        return level == "Map_Arena_Cellar" || level == "Map_Arena_LordsHall" || level == "Map_Hub_Tavern_Frank";
    }
}

void RenderFixes::Cvars(UObject* gameMode, Console console) {
    Apply(shadowCache_, active_ && s_.shadowCache, 1, gameMode, console);
    Apply(hwrt_, active_ && !s_.lumenHwrt, 0, gameMode, console);
    Apply(probe_, active_ && s_.lumenProbeDownsample > 0, s_.lumenProbeDownsample, gameMode, console);
    Apply(clouds_, active_ && !s_.indoorClouds && IndoorMap(gameMode), 0, gameMode, console);
}

bool RenderFixes::ReadMaterialSlot(UObject* material, MaterialSlot& slot) {
    slot = {};
    slot.classified = renderPass_;
    if (!material) return true;
    UObject* current = material;
    for (int i = 0; current && i < 5; ++i) {
        const Identity identity = Identify(current);
        if (!identity.object || identity.index < 0 || !identity.cls) return false;
        slot.chain.push_back(identity);
        const std::string name = ObjectName(current);
        ++counts_.materialNameCalls;
        if (i == 0) slot.name = name;
        if (name == kInvisible) {
            slot.invisible = true;
            break;
        }
        UObject* const* parent = Field<UObject*>(current, "Parent");
        current = parent ? *parent : nullptr;
    }
    return true;
}

bool RenderFixes::MaterialSlotSame(UObject* material, const MaterialSlot& slot) const {
    if (!material) return slot.chain.empty();
    if (slot.chain.empty() || slot.chain.front().object != material) return false;
    UObject* current = material;
    for (size_t i = 0; i < slot.chain.size(); ++i) {
        const Identity& identity = slot.chain[i];
        if (!identity.object || identity.object != current || !Valid(identity)) return false;
        if (slot.invisible && i + 1 == slot.chain.size()) return true;
        UObject* const* parent = Field<UObject*>(current, "Parent");
        current = parent ? *parent : nullptr;
        if (i + 1 == slot.chain.size()) return current == nullptr;
    }
    return false;
}

bool RenderFixes::AllInvisible(UObject* comp, std::string* names) {
    const Identity component = Identify(comp);
    auto found = materialCache_.find(comp);
    if (found != materialCache_.end() && Same(found->second.component, component) && found->second.checkedPass == renderPass_ &&
        (!names || found->second.namesReady)) {
        if (names) {
            for (const MaterialSlot& slot : found->second.slots) {
                if (!names->empty()) *names += ',';
                *names += slot.name.empty() ? "none" : slot.name;
            }
        }
        ++counts_.materialCacheHits;
        return found->second.allInvisible;
    }
    Call n(comp, "GetNumMaterials");
    const int32_t count = n.valid() && n.invoke() ? n.get<int32_t>("ReturnValue") : 0;
    if (count <= 0 || count > 64) return false;

    const bool cacheValid = found != materialCache_.end() && Same(found->second.component, component) && found->second.count == count;
    MaterialCache& cache = cacheValid ? found->second : materialCache_[comp];
    if (!cacheValid) {
        cache = {};
        cache.component = component;
        cache.count = count;
    }

    bool all = true;
    bool changed = !cacheValid;
    for (int32_t i = 0; i < count; ++i) {
        Call m(comp, "GetMaterial");
        ++counts_.materialCalls;
        const bool callOk = m.valid() && m.set<int32_t>("ElementIndex", i).invoke();
        UObject* mat = callOk ? m.get<UObject*>("ReturnValue") : nullptr;
        if (names) {
            if (!names->empty()) *names += ',';
        }

        MaterialSlot slot;
        const bool oldSlot = cacheValid && size_t(i) < cache.slots.size();
        const bool sameSlot = oldSlot && MaterialSlotSame(mat, cache.slots[size_t(i)]);
        if (!oldSlot || !core::render_scan::ReuseClassification(sameSlot, cache.slots[size_t(i)].classified, renderPass_)) {
            changed = true;
            if (oldSlot && !sameSlot) {
                ++counts_.materialSwaps;
            }
            if (!callOk || !ReadMaterialSlot(mat, slot)) {
                if (names) *names += "none";
                materialCache_.erase(comp);
                return false;
            }
            if (size_t(i) < cache.slots.size()) cache.slots[size_t(i)] = std::move(slot);
            else cache.slots.push_back(std::move(slot));
        }
        const MaterialSlot& cachedSlot = cache.slots[size_t(i)];
        if (names) *names += cachedSlot.name.empty() ? "none" : cachedSlot.name;
        if (!cachedSlot.invisible) {
            all = false;
            if (!names) {
                break;
            }
        }
    }

    if (size_t(count) < cache.slots.size()) cache.slots.resize(size_t(count));
    cache.allInvisible = all;
    cache.namesReady = names != nullptr;
    cache.checkedPass = renderPass_;
    if (!changed) ++counts_.materialCacheHits;
    return all;
}


void RenderFixes::Restore(UObject* comp, const Mesh& m) {
    if (m.shadow) Call(comp, "SetCastShadow").set<bool>("NewCastShadow", true).invoke();
    if (m.rt && !rtParam_.empty()) Call(comp, "SetVisibleInRayTracing").set<bool>(rtParam_, true).invoke();
}

void RenderFixes::RestoreDecal(UObject* decal, const Decal& record) {
    if (!Same(decal, record.index, record.cls)) return;
    const float* fade = Field<float>(decal, "FadeScreenSize");
    // A game or another mod may have changed the value after we set it. Leave that value alone rather than undoing an
    // external choice when this fix is toggled or the level is unloaded.
    if (fade && *fade == kDecalFade)
        Call(decal, "SetFadeScreenSize").set<float>("NewFadeScreenSize", record.originalFade).invoke();
}

void RenderFixes::ResetDecals() {
    for (auto& [decal, record] : decals_) RestoreDecal(decal, record);
    decals_.clear();
    decalForceScan_ = true;
    decalBackoff_.Reset();
}

// Once per fighter class (up to kLoggedClasses): every mesh with what it draws, so the owner's log shows what the fix found.
void RenderFixes::LogFighter(UObject* fighter, const std::vector<UObject*>& meshes) {
    loggedClasses_.push_back(ClassOf(fighter));
    int shown = 0;
    for (UObject* c : meshes) {
        if (!Alive(c) || shown >= 48) continue;
        ++shown;
        std::string names;
        const bool all = AllInvisible(c, &names);
        HSP_LOG("render: %s %s (%s): visible %d, hidden in game %d, shadow %d (hidden shadow %d), ray tracing %d, materials %s%s",
                ObjectName(fighter).c_str(), ObjectName(c).c_str(), ObjectName(reinterpret_cast<UObject*>(ClassOf(c))).c_str(),
                Flag(c, "bVisible"), Flag(c, "bHiddenInGame"), Flag(c, "CastShadow"), Flag(c, "bCastHiddenShadow"),
                Flag(c, "bVisibleInRayTracing"), names.c_str(), all ? " (draws nothing)" : "");
    }
    HSP_LOG("render: %s has %zu meshes", ObjectName(fighter).c_str(), meshes.size());
}

void RenderFixes::Invisible() {
    const bool want = active_ && s_.invisibleMeshes && meshesOk_;
    // The ones changed before: put back when off, or when the mesh draws something again.
    for (auto it = meshes_.begin(); it != meshes_.end();) {
        UObject* c = it->first;
        const Mesh& record = it->second;
        const auto owner = fightersSeen_.find(record.owner.object);
        const bool ownerPresent = owner != fightersSeen_.end() && Same(owner->second.identity, record.owner);
        if (!Same(c, record.index, record.cls)) {
            materialCache_.erase(c);
            it = meshes_.erase(it);
            continue;
        }
        if (!want || !ownerPresent || !AllInvisible(c, nullptr)) {
            if (ownerPresent) owner->second.age = 0;
            Restore(c, record);
            materialCache_.erase(c);
            it = meshes_.erase(it);
            continue;
        }
        ++it;
    }
    if (!want) {
        for (auto& [_, watch] : fightersSeen_) watch.age = 0;
        materialCache_.clear();
        counts_.invisible = 0;
        return;
    }

    // Keep the original setup delay. A material swap schedules one more full scan after it settles.
    for (auto& [f, watch] : fightersSeen_) {
        const Identity& identity = watch.identity;
        if (watch.age >= kSettlePasses || ++watch.age < kSettlePasses) continue;
        if (!Valid(identity)) continue;
        const std::vector<UObject*> meshes = Components(f, meshClass_);
        if (loggedClasses_.size() < kLoggedClasses &&
            std::find(loggedClasses_.begin(), loggedClasses_.end(), ClassOf(f)) == loggedClasses_.end())
            LogFighter(f, meshes);
        const auto* worn = static_cast<TArrayRaw*>(FieldPtr(f, "Worn Armor"));
        const std::vector<UObject*> armour = worn && worn->data && worn->num > 0 && worn->num <= worn->max && worn->num <= 256
                                                 ? std::vector<UObject*>(worn->data, worn->data + worn->num) : std::vector<UObject*>{};
        for (UObject* c : meshes) {
            if (!Alive(c) || meshes_.count(c)) continue;
            if (std::find(armour.begin(), armour.end(), c) != armour.end()) continue;   // armour is the armour fixes' own
            const bool drawn = (Flag(c, "bVisible") && !Flag(c, "bHiddenInGame")) || Flag(c, "bCastHiddenShadow");
            if (!drawn || !AllInvisible(c, nullptr)) continue;
            Mesh m;
            m.index = ObjectIndex(c);
            m.cls = ClassOf(c);
            m.owner = identity;
            if (Flag(c, "CastShadow") && Call(c, "SetCastShadow").set<bool>("NewCastShadow", false).invoke()) m.shadow = true;
            if (!rtParam_.empty() && Flag(c, "bVisibleInRayTracing") && Call(c, "SetVisibleInRayTracing").set<bool>(rtParam_, false).invoke())
                m.rt = true;
            if (!m.shadow && !m.rt) continue;
            if (meshes_.empty()) HSP_LOG("render: %s %s draws nothing: shadow %s, ray tracing %s", ObjectName(f).c_str(), ObjectName(c).c_str(),
                                         m.shadow ? "off" : "was off", m.rt ? "off" : "was off");
            meshes_[c] = m;
        }
    }
    for (auto it = materialCache_.begin(); it != materialCache_.end();) {
        if (meshes_.find(it->first) == meshes_.end()) it = materialCache_.erase(it);
        else ++it;
    }
    counts_.invisible = int(meshes_.size());
}

void RenderFixes::Decals(const std::vector<UObject*>& fighters) {
    const bool want = active_ && s_.decalFade && decalsOk_;
    if (!want) {
        ResetDecals();
        counts_.decals = 0;
        return;
    }

    // A tracked decal is checked every pass. Only a proven empty scan can defer the next walk.
    if (!decalBackoff_.Due(decalForceScan_ || !decals_.empty())) {
        ++counts_.decalBackoffSkips;
        return;
    }
    decalForceScan_ = false;
    for (UObject* f : fighters) {
        if (!Alive(f)) continue;
        ++counts_.decalEnumerations;
        for (UObject* d : Components(f, decalClass_)) {
            if (!Alive(d)) continue;
            const float* fade = Field<float>(d, "FadeScreenSize");
            if (!fade) continue;
            auto old = decals_.find(d);
            if (old != decals_.end() && Same(d, old->second.index, old->second.cls) && *fade == kDecalFade) {
                old->second.seen = renderPass_;
                continue;
            }
            if (*fade != 0.0f) continue;
            if (Call(d, "SetFadeScreenSize").set<float>("NewFadeScreenSize", kDecalFade).invoke())
                decals_[d] = {ObjectIndex(d), ClassOf(d), renderPass_, 0.0f};
        }
    }
    for (auto it = decals_.begin(); it != decals_.end();) {
        if (it->second.seen == renderPass_) { ++it; continue; }
        RestoreDecal(it->first, it->second);
        it = decals_.erase(it);
    }
    decalBackoff_.Result(decals_.size());
    counts_.decals = int(decals_.size());
}

void RenderFixes::Pass(UObject* gameMode, Console console, const std::vector<UObject*>& fighters) {
    ++renderPass_;
    SkinCache(gameMode, console);
    Cvars(gameMode, console);
    if (!Prepare()) return;
    const Identity world = Identify(gameMode);
    if (world.object && !Same(decalWorld_, world)) {
        ResetDecals();
        fightersSeen_.clear();
        materialCache_.clear();
        decalWorld_ = world;
    }
    // Share one persistent roster between mesh and decal discovery, including when either is disabled.
    for (UObject* f : fighters) {
        const auto identity = Identify(f);
        if (!identity.object) continue;
        auto& watch = fightersSeen_[f];
        if (!Same(watch.identity, identity)) {
            watch = {identity};
            decalForceScan_ = true;
        }
        watch.seen = renderPass_;
    }
    std::erase_if(fightersSeen_, [&](const auto& entry) { return entry.second.seen != renderPass_; });
    Invisible();
    Decals(fighters);
}

}  // namespace hsp
