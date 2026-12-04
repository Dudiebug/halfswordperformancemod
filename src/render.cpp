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

std::string MaterialName(UObject* m) { return m ? ObjectName(m) : "none"; }

// Invisible_Mat itself, or an instance of it (a dynamic instance the game made from it), up to 4 parents deep.
bool IsInvisible(UObject* m) {
    for (int i = 0; m && i < 5; ++i) {
        if (ObjectName(m) == kInvisible) return true;
        UObject* const* parent = Field<UObject*>(m, "Parent");
        m = parent ? *parent : nullptr;
    }
    return false;
}
}  // namespace

bool RenderFixes::Prepare() {
    if (prepared_ && willie_ && ObjectAt(willieIndex_) != reinterpret_cast<UObject*>(willie_)) {
        prepared_ = unusable_ = false;
        meshes_.clear();
        fightersSeen_.clear();
        decals_.clear();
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
    components_.put<UClass*>(0, cls);
    if (!components_.invoke(actor)) return {};
    const TArrayRaw a = components_.take<TArrayRaw>(1);
    if (!a.data || a.num <= 0 || a.num > 4096) return {};
    return std::vector<UObject*>(a.data, a.data + a.num);
}

bool RenderFixes::Same(UObject* o, int32_t index, UClass* cls) const {
    return ObjectAt(index) == o && ClassOf(o) == cls && !IsGarbage(o);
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
    if (!levelName_.invoke(cdo)) return false;
    const FStringArg name = levelName_.take<FStringArg>(2);
    const std::string level = ReadFString(&name);
    return level == "Map_Arena_Cellar" || level == "Map_Arena_LordsHall" || level == "Map_Hub_Tavern_Frank";
}

void RenderFixes::Cvars(UObject* gameMode, Console console) {
    Apply(shadowCache_, active_ && s_.shadowCache, 1, gameMode, console);
    Apply(hwrt_, active_ && !s_.lumenHwrt, 0, gameMode, console);
    Apply(probe_, active_ && s_.lumenProbeDownsample > 0, s_.lumenProbeDownsample, gameMode, console);
    Apply(clouds_, active_ && !s_.indoorClouds && IndoorMap(gameMode), 0, gameMode, console);
}

bool RenderFixes::AllInvisible(UObject* comp, std::string* names) {
    Call n(comp, "GetNumMaterials");
    const int32_t count = n.valid() && n.invoke() ? n.get<int32_t>("ReturnValue") : 0;
    if (count <= 0 || count > 64) return false;
    bool all = true;
    for (int32_t i = 0; i < count; ++i) {
        Call m(comp, "GetMaterial");
        UObject* mat = m.valid() && m.set<int32_t>("ElementIndex", i).invoke() ? m.get<UObject*>("ReturnValue") : nullptr;
        if (names) *names += (i ? "," : "") + MaterialName(mat);
        if (!IsInvisible(mat)) { all = false; if (!names) break; }
    }
    return all;
}

void RenderFixes::Restore(UObject* comp, const Mesh& m) {
    if (m.shadow) Call(comp, "SetCastShadow").set<bool>("NewCastShadow", true).invoke();
    if (m.rt && !rtParam_.empty()) Call(comp, "SetVisibleInRayTracing").set<bool>(rtParam_, true).invoke();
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

void RenderFixes::Invisible(const std::vector<UObject*>& fighters) {
    const bool want = active_ && s_.invisibleMeshes && meshesOk_;
    // The ones changed before: put back when off, or when the mesh draws something again.
    for (auto it = meshes_.begin(); it != meshes_.end();) {
        UObject* c = it->first;
        if (!Same(c, it->second.index, it->second.cls)) { it = meshes_.erase(it); continue; }
        if (!want || !AllInvisible(c, nullptr)) { Restore(c, it->second); it = meshes_.erase(it); continue; }
        ++it;
    }
    if (!want) { fightersSeen_.clear(); counts_.invisible = 0; return; }
    // A fighter is looked at once, kSettlePasses after it first shows up, when the game has set up its meshes.
    std::unordered_map<UObject*, int> seen;
    for (UObject* f : fighters) {
        auto it = fightersSeen_.find(f);
        int& passes = seen[f];
        passes = it == fightersSeen_.end() ? 1 : it->second + (it->second <= kSettlePasses);
        if (passes != kSettlePasses) continue;
        const std::vector<UObject*> meshes = Components(f, meshClass_);
        if (loggedClasses_.size() < kLoggedClasses &&
            std::find(loggedClasses_.begin(), loggedClasses_.end(), ClassOf(f)) == loggedClasses_.end())
            LogFighter(f, meshes);
        const auto* worn = static_cast<TArrayRaw*>(FieldPtr(f, "Worn Armor"));
        const std::vector<UObject*> armour = worn && worn->data && worn->num > 0 && worn->num <= 256
                                                 ? std::vector<UObject*>(worn->data, worn->data + worn->num) : std::vector<UObject*>{};
        for (UObject* c : meshes) {
            if (!Alive(c) || meshes_.count(c)) continue;
            if (std::find(armour.begin(), armour.end(), c) != armour.end()) continue;   // armour is the armour fixes' own
            const bool drawn = (Flag(c, "bVisible") && !Flag(c, "bHiddenInGame")) || Flag(c, "bCastHiddenShadow");
            if (!drawn || !AllInvisible(c, nullptr)) continue;
            Mesh m{ObjectIndex(c), ClassOf(c)};
            if (Flag(c, "CastShadow") && Call(c, "SetCastShadow").set<bool>("NewCastShadow", false).invoke()) m.shadow = true;
            if (!rtParam_.empty() && Flag(c, "bVisibleInRayTracing") && Call(c, "SetVisibleInRayTracing").set<bool>(rtParam_, false).invoke())
                m.rt = true;
            if (!m.shadow && !m.rt) continue;
            if (meshes_.empty()) HSP_LOG("render: %s %s draws nothing: shadow %s, ray tracing %s", ObjectName(f).c_str(), ObjectName(c).c_str(),
                                         m.shadow ? "off" : "was off", m.rt ? "off" : "was off");
            meshes_[c] = m;
        }
    }
    fightersSeen_.swap(seen);
    counts_.invisible = int(meshes_.size());
}

void RenderFixes::Decals(const std::vector<UObject*>& fighters) {
    const bool want = active_ && s_.decalFade && decalsOk_;
    if (!want) {
        for (auto& [d, rec] : decals_)
            if (Same(d, rec.index, rec.cls)) Call(d, "SetFadeScreenSize").set<float>("NewFadeScreenSize", 0.0f).invoke();
        decals_.clear();
        counts_.decals = 0;
        return;
    }
    std::unordered_map<UObject*, Decal> now;
    for (UObject* f : fighters) {
        for (UObject* d : Components(f, decalClass_)) {
            if (!Alive(d)) continue;
            if (decals_.count(d)) { now[d] = decals_[d]; continue; }
            const float* fade = Field<float>(d, "FadeScreenSize");
            if (!fade || *fade != 0.0f) continue;   // only the game's never-fading wound decals
            if (Call(d, "SetFadeScreenSize").set<float>("NewFadeScreenSize", kDecalFade).invoke()) now[d] = Decal{ObjectIndex(d), ClassOf(d)};
        }
    }
    decals_.swap(now);
    counts_.decals = int(decals_.size());
}

void RenderFixes::Pass(UObject* gameMode, Console console, const std::vector<UObject*>& fighters) {
    SkinCache(gameMode, console);
    Cvars(gameMode, console);
    if (!Prepare()) return;
    Invisible(fighters);
    Decals(fighters);
}

}  // namespace hsp
