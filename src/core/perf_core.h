// Game-free logic (unit-tested in tests/test_core.cpp): settings, frame statistics, shadow distance decisions.
#pragma once
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace hsp::core {

// HSPerf.ini files written before this version keep their own value for every key except the ones whose default
// changed with it (armor_bounds, shadow_trim and skip_empty_gamemode_tick in 2; island_min_per_worker, when it was the old
// default 16, in 3): those take the new default. 4 changed no default: it adds frame_end_fix, and an older file is written
// again so the new line shows in it. 5 adds frame_end_drain, parallel_blend_physics, shadow_cache, helmet_hair,
// lumen_hwrt, lumen_probe_downsample, indoor_clouds and fixed_physics_step, and makes corpse_still_speed 5 by default
// (an older file had no line for it, which meant off).
constexpr int kSettingsVersion = 5;

struct Settings {
    bool enabled = true;
    bool armorLeaderPose = true;     // armour pieces follow the body's bones instead of copying them with an anim blueprint
    bool armorBounds = true;         // leader-pose armour drops the game's 10x bounds
    bool shadowTrim = true;          // armour on fighters farther than shadowTrimMeters casts no shadow
    double shadowTrimMeters = 15.0;
    bool vertexPaint = true;         // false: the game's own "Force Disable Vertex Paint" on every fighter (no blood/dents)
    bool cheaperBlood = true;        // the passport's paint snapshot copied 4 times a second, footsteps' floor lookup early-out
    bool idleWeapons = true;         // weapons asleep on the floor with nothing pending stop ticking until they wake
    bool skipEmptyGameModeTick = true;    // skip the game mode's empty Blueprint tick body (saves about a microsecond)
    bool corpseSleep = true;         // dead fighters lying still stop ticking until something moves them
    bool bodyBounds = true;          // the body drops the game's 1000x bounds
    bool headLeaderPose = true;      // the skeleton mesh follows the body's bones (the name is from when the head did too)
    bool armorRayTracing = false;    // false: armour is left out of hardware ray tracing (Lumen reflections, GI)
    bool physicsIslands = true;      // physics islands shared out among more worker threads (same result)
    int islandMinPerWorker = 8;      // bodies / constraints per worker before another one joins (the game: 50)
    bool threadScheduling = true;    // animation and physics work on worker threads, task priorities (same result)
    bool skinCache = true;           // the GPU skin cache sized to the card's video memory (the game caps it at 128 MB)
    bool invisibleMeshes = true;     // meshes that draw nothing (Invisible_Mat) cast no shadow and leave ray tracing
    bool corpseAnim = true;          // a still corpse's animation driver (DriverSkeleton) stops ticking with it
    bool unchangedJoints = true;     // a joint limit or drive set to the values it already has is not set again
    bool decalFade = true;           // wound decals fade out when about a pixel across (the game: never)
    bool frameEndFix = true;         // the engine's end-of-frame loop no longer runs past its set (crash exe+0x11533B1)
    bool frameEndDrain = true;       // INI only: frame_end_fix replaces the whole walk (v2); 0 = only its exit test (v1)
    // INI only, 0 = the game's own value: thread_scheduling no longer forces a.ParallelBlendPhysics on (1 = it does,
    // as 0.6.0-0.7.2 did). Set only while frame_end_fix is in place.
    bool parallelBlendPhysics = false;
    bool shadowCache = true;         // point-light shadows cache what does not move (r.Shadow.CacheWholeSceneShadows, the engine's default)
    bool helmetHair = false;         // test: hair hidden under a helmet stops simulating and ticking (NPCs only)
    bool lumenHwrt = true;           // false: Lumen traces in software instead of with hardware ray tracing (looks different)
    int lumenProbeDownsample = 0;    // 0 = the game's; else r.Lumen.ScreenProbeGather.DownsampleFactor (looks different)
    bool indoorClouds = true;        // false: no volumetric clouds on the cellar, lord's hall and tavern maps
    bool markerSpheres = true;       // the damage marker spheres take their bounds from the body (no own bounds update)
    bool fixedPhysicsStep = false;   // test: physics in fixed 5 ms steps (async), from the next level load (feels different)
    int overlayKey = 0x79;           // virtual key (VK_F10): stat fps / stat unit on and off
    int menuKey = 0x78;              // virtual key (VK_F9): the settings menu
    int logSeconds = 10;             // a perf line every N seconds (0 = never)
    int forceUnknownBuild = 0;
    // INI only, 0 = off: with corpse_sleep, a corpse whose simulated bodies all move slower than this (cm/s) counts as
    // still even while the engine still calls them awake; its bodies are then put to sleep and its tick stops, and it
    // ticks again when one moves at twice that or the engine wakes it.
    double corpseStillSpeed = 5;
};

inline std::string Trim(const std::string& s) {
    size_t b = 0, e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    return s.substr(b, e - b);
}

inline std::string Lower(std::string s) {
    for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// "F1".."F12", "0x7A", or a decimal virtual-key code; 0 = none. Anything else: fallback.
inline int ParseKey(const std::string& v, int fallback) {
    const std::string s = Lower(Trim(v));
    if (s.empty() || s == "none" || s == "0") return 0;
    if (s.size() >= 2 && s[0] == 'f' && std::all_of(s.begin() + 1, s.end(), ::isdigit)) {
        const int n = std::atoi(s.c_str() + 1);
        return n >= 1 && n <= 24 ? 0x70 + n - 1 : fallback;
    }
    char* end = nullptr;
    const long k = std::strtol(s.c_str(), &end, 0);
    return end && *end == 0 && k > 0 && k < 256 ? int(k) : fallback;
}

inline bool ParseBool(const std::string& v, bool fallback) {
    const std::string s = Lower(Trim(v));
    if (s == "1" || s == "true" || s == "on" || s == "yes") return true;
    if (s == "0" || s == "false" || s == "off" || s == "no") return false;
    return fallback;
}

// INI text ([perf] section; keys outside any section are read too). Unknown keys and bad values keep the default.
inline Settings ParseSettings(const std::string& text) {
    Settings s;
    const Settings defaults;
    int version = 1;
    std::string section;
    size_t at = 0;
    while (at <= text.size()) {
        size_t nl = text.find('\n', at);
        if (nl == std::string::npos) nl = text.size();
        std::string line = Trim(text.substr(at, nl - at));
        at = nl + 1;
        if (line.empty() || line[0] == ';' || line[0] == '#') continue;
        if (line.front() == '[' && line.back() == ']') { section = Lower(Trim(line.substr(1, line.size() - 2))); continue; }
        if (!section.empty() && section != "perf") continue;
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string k = Lower(Trim(line.substr(0, eq)));
        std::string v = Trim(line.substr(eq + 1));
        if (const size_t c = v.find_first_of(";#"); c != std::string::npos) v = Trim(v.substr(0, c));
        if (k == "settings_version") version = std::atoi(v.c_str());
        else if (k == "enabled") s.enabled = ParseBool(v, s.enabled);
        else if (k == "armor_leader_pose") s.armorLeaderPose = ParseBool(v, s.armorLeaderPose);
        else if (k == "armor_bounds") s.armorBounds = ParseBool(v, s.armorBounds);
        else if (k == "shadow_trim") s.shadowTrim = ParseBool(v, s.shadowTrim);
        else if (k == "shadow_trim_meters") { const double m = std::atof(v.c_str()); if (m >= 1 && m <= 500) s.shadowTrimMeters = m; }
        else if (k == "vertex_paint") s.vertexPaint = ParseBool(v, s.vertexPaint);
        else if (k == "cheaper_blood") s.cheaperBlood = ParseBool(v, s.cheaperBlood);
        else if (k == "idle_weapons") s.idleWeapons = ParseBool(v, s.idleWeapons);
        else if (k == "skip_empty_gamemode_tick") s.skipEmptyGameModeTick = ParseBool(v, s.skipEmptyGameModeTick);
        else if (k == "corpse_sleep") s.corpseSleep = ParseBool(v, s.corpseSleep);
        else if (k == "body_bounds") s.bodyBounds = ParseBool(v, s.bodyBounds);
        else if (k == "head_leader_pose") s.headLeaderPose = ParseBool(v, s.headLeaderPose);
        else if (k == "armor_ray_tracing") s.armorRayTracing = ParseBool(v, s.armorRayTracing);
        else if (k == "physics_islands") s.physicsIslands = ParseBool(v, s.physicsIslands);
        else if (k == "island_min_per_worker") { const int n = std::atoi(v.c_str()); if (n >= 1 && n <= 1000) s.islandMinPerWorker = n; }
        else if (k == "thread_scheduling") s.threadScheduling = ParseBool(v, s.threadScheduling);
        else if (k == "skin_cache") s.skinCache = ParseBool(v, s.skinCache);
        else if (k == "invisible_meshes") s.invisibleMeshes = ParseBool(v, s.invisibleMeshes);
        else if (k == "corpse_anim") s.corpseAnim = ParseBool(v, s.corpseAnim);
        else if (k == "unchanged_joints") s.unchangedJoints = ParseBool(v, s.unchangedJoints);
        else if (k == "decal_fade") s.decalFade = ParseBool(v, s.decalFade);
        else if (k == "frame_end_fix") s.frameEndFix = ParseBool(v, s.frameEndFix);
        else if (k == "frame_end_drain") s.frameEndDrain = ParseBool(v, s.frameEndDrain);
        else if (k == "parallel_blend_physics") s.parallelBlendPhysics = ParseBool(v, s.parallelBlendPhysics);
        else if (k == "shadow_cache") s.shadowCache = ParseBool(v, s.shadowCache);
        else if (k == "helmet_hair") s.helmetHair = ParseBool(v, s.helmetHair);
        else if (k == "lumen_hwrt") s.lumenHwrt = ParseBool(v, s.lumenHwrt);
        else if (k == "lumen_probe_downsample") { const int n = std::atoi(v.c_str()); if (n >= 0 && n <= 64) s.lumenProbeDownsample = n; }
        else if (k == "indoor_clouds") s.indoorClouds = ParseBool(v, s.indoorClouds);
        else if (k == "marker_spheres") s.markerSpheres = ParseBool(v, s.markerSpheres);
        else if (k == "fixed_physics_step") s.fixedPhysicsStep = ParseBool(v, s.fixedPhysicsStep);
        else if (k == "overlay_key") s.overlayKey = ParseKey(v, s.overlayKey);
        else if (k == "menu_key") s.menuKey = ParseKey(v, s.menuKey);
        else if (k == "log_seconds") { const int n = std::atoi(v.c_str()); if (n >= 0 && n <= 3600) s.logSeconds = n; }
        else if (k == "corpse_still_speed") { const double c = std::atof(v.c_str()); if (c >= 0 && c <= 100) s.corpseStillSpeed = c; }
        else if (k == "force_unknown_build") { const int n = std::atoi(v.c_str()); if (n >= 0 && n <= 2) s.forceUnknownBuild = n; }
    }
    if (version < 2) {
        s.armorBounds = defaults.armorBounds;
        s.shadowTrim = defaults.shadowTrim;
        s.skipEmptyGameModeTick = defaults.skipEmptyGameModeTick;
    }
    if (version < 3 && s.islandMinPerWorker == 16) s.islandMinPerWorker = defaults.islandMinPerWorker;
    // Bounds from the body only exist for a piece that follows the body's pose.
    if (!s.armorLeaderPose) s.armorBounds = false;
    return s;
}

// A virtual key as ParseKey reads it back: "F1".."F24", "none", or "0x7A".
inline std::string KeyName(int vk) {
    char buf[8];
    if (vk == 0) return "none";
    if (vk >= 0x70 && vk <= 0x87) std::snprintf(buf, sizeof buf, "F%d", vk - 0x70 + 1);
    else std::snprintf(buf, sizeof buf, "0x%02X", vk & 0xFF);
    return buf;
}

// HSPerf.ini with these values (the file the mod writes the first time, and again when the menu changes a setting).
inline std::string SettingsIni(const Settings& s) {
    auto b = [](bool v) { return v ? "1" : "0"; };
    char meters[16];
    std::snprintf(meters, sizeof meters, "%g", s.shadowTrimMeters);
    std::string t;
    t += "; Half Sword Performance Mod settings. The F9 menu changes them in game and writes this file again (comments\n";
    t += "; you add are not kept). enabled, the keys and log_seconds take effect on the next start.\n";
    t += "[perf]\n";
    t += "; Which defaults this file was written with (leave it as it is).\n";
    t += "settings_version=" + std::to_string(kSettingsVersion) + "\n";
    t += "; 0 turns the whole mod off.\n";
    t += std::string("enabled=") + b(s.enabled) + "\n";
    t += "; Armour follows the body's bones directly instead of running an animation per piece.\n";
    t += std::string("armor_leader_pose=") + b(s.armorLeaderPose) + "\n";
    t += "; Armour drops the 10x bounds the game gives it, so armour (and its shadow) off screen can be skipped.\n";
    t += std::string("armor_bounds=") + b(s.armorBounds) + "\n";
    t += "; Armour on fighters farther than shadow_trim_meters casts no shadow.\n";
    t += std::string("shadow_trim=") + b(s.shadowTrim) + "\n";
    t += std::string("shadow_trim_meters=") + meters + "\n";
    t += "; 0 turns off blood and dents painted on bodies and armour (the game's own switch).\n";
    t += std::string("vertex_paint=") + b(s.vertexPaint) + "\n";
    t += "; Blood costs less with no change to it: the snapshot kept for saves is copied 4 times a second instead of\n";
    t += "; every frame, and footsteps take the first floor vertex within 5 cm instead of searching the whole floor.\n";
    t += std::string("cheaper_blood=") + b(s.cheaperBlood) + "\n";
    t += "; Weapons lying still on the floor stop ticking until something moves or picks them up.\n";
    t += std::string("idle_weapons=") + b(s.idleWeapons) + "\n";
    t += "; Skips the game mode's empty per-frame Blueprint (saves about a microsecond a frame).\n";
    t += std::string("skip_empty_gamemode_tick=") + b(s.skipEmptyGameModeTick) + "\n";
    t += "; Dead fighters lying still stop ticking until something moves them.\n";
    t += std::string("corpse_sleep=") + b(s.corpseSleep) + "\n";
    t += "; The body drops the 1000x bounds the game gives it (its animation then runs even off screen).\n";
    t += std::string("body_bounds=") + b(s.bodyBounds) + "\n";
    t += "; The skeleton mesh follows the body's bones instead of copying them (the head is left as the game ships).\n";
    t += std::string("head_leader_pose=") + b(s.headLeaderPose) + "\n";
    t += "; 0 leaves armour out of ray traced reflections and lighting (saves GPU time; armour then shows in no reflection);\n";
    t += "; 1 keeps it in, as the game ships.\n";
    t += std::string("armor_ray_tracing=") + b(s.armorRayTracing) + "\n";
    t += "; Physics shares the fighters' separate groups of bodies out among more CPU threads (the result is the same).\n";
    t += std::string("physics_islands=") + b(s.physicsIslands) + "\n";
    t += "; How many bodies or joints one thread takes before another one joins in (the game uses 50).\n";
    t += "island_min_per_worker=" + std::to_string(s.islandMinPerWorker) + "\n";
    t += "; Animation and physics blending run on worker threads, physics island groups twice per worker, skinned meshes\n";
    t += "; tick first and task priorities follow the work waiting on them (only where and when, never what, is computed).\n";
    t += std::string("thread_scheduling=") + b(s.threadScheduling) + "\n";
    t += "; The GPU skin cache gets 512 MB on a card with 8 GB or more (256 MB with 6 GB): the game caps it at 128 MB, and\n";
    t += "; every skinned mesh past that is skinned again in each pass that draws it. Looks the same.\n";
    t += std::string("skin_cache=") + b(s.skinCache) + "\n";
    t += "; Fighter meshes whose material draws nothing (Invisible_Mat) cast no shadow and leave ray tracing. Looks the same.\n";
    t += std::string("invisible_meshes=") + b(s.invisibleMeshes) + "\n";
    t += "; With corpse_sleep, a still corpse's animation driver (the animated skeleton the body follows) stops too.\n";
    t += std::string("corpse_anim=") + b(s.corpseAnim) + "\n";
    t += "; A joint limit or drive the game sets every frame to the values it already has is not set again (same result).\n";
    t += std::string("unchanged_joints=") + b(s.unchangedJoints) + "\n";
    t += "; Wound decals fade out when they are about a pixel across (the game draws them at any distance).\n";
    t += std::string("decal_fade=") + b(s.decalFade) + "\n";
    t += "; Fixes a game crash (often on a hard hit): the engine's end-of-frame loop ran past the end of its list when a\n";
    t += "; part joined the list mid-way. Nothing else changes.\n";
    t += std::string("frame_end_fix=") + b(s.frameEndFix) + "\n";
    t += "; 1: the fix runs the loop from a copy of its list, so a part added or removed mid-way is handled too (v2);\n";
    t += "; 0: it only stops the loop at the list's real end (v1, as in 0.7.2).\n";
    t += std::string("frame_end_drain=") + b(s.frameEndDrain) + "\n";
    t += "; With thread_scheduling: 1 also runs physics blending on worker threads (as 0.6.0-0.7.2 did); 0 leaves it as the\n";
    t += "; game has it.\n";
    t += std::string("parallel_blend_physics=") + b(s.parallelBlendPhysics) + "\n";
    t += "; Point-light shadows keep what does not move between frames (the engine's default; only set if something turned it off).\n";
    t += std::string("shadow_cache=") + b(s.shadowCache) + "\n";
    t += "; Test: hair hidden under a helmet (fighters other than you) stops simulating until the helmet comes off.\n";
    t += std::string("helmet_hair=") + b(s.helmetHair) + "\n";
    t += "; 0: Lumen lighting and reflections trace in software instead of with the GPU's ray tracing (faster on many\n";
    t += "; cards; looks a little different). 1 = as the game ships.\n";
    t += std::string("lumen_hwrt=") + b(s.lumenHwrt) + "\n";
    t += "; Lumen's screen probe spacing in pixels (0 = the game's; 32 = half as many probes: faster, softer lighting).\n";
    t += "lumen_probe_downsample=" + std::to_string(s.lumenProbeDownsample) + "\n";
    t += "; 0: no volumetric clouds on the cellar, lord's hall and tavern maps (indoors; clouds seen through an opening go).\n";
    t += std::string("indoor_clouds=") + b(s.indoorClouds) + "\n";
    t += "; The ~226 damage marker spheres on each fighter use the body's bounds instead of working out their own (same result).\n";
    t += std::string("marker_spheres=") + b(s.markerSpheres) + "\n";
    t += "; Test: physics runs in fixed 5 ms steps on its own thread from the next level load (fewer steps above 40 fps;\n";
    t += "; fights may feel different).\n";
    t += std::string("fixed_physics_step=") + b(s.fixedPhysicsStep) + "\n";
    t += "; Opens the settings menu. Ctrl + this key turns the mod's fixes off and on, to compare; Ctrl + Shift + this key\n";
    t += "; starts a profile, and again stops it; Ctrl + Alt + this key runs the scheduling bench.\n";
    t += "menu_key=" + KeyName(s.menuKey) + "\n";
    t += "; Shows the frame time counters.\n";
    t += "overlay_key=" + KeyName(s.overlayKey) + "\n";
    t += "; A performance line in HSPerf.log every N seconds (0 = never).\n";
    t += "log_seconds=" + std::to_string(s.logSeconds) + "\n";
    {
        char speed[32];
        snprintf(speed, sizeof speed, "%g", s.corpseStillSpeed);
        t += "; With corpse_sleep: corpses whose bodies all move slower than this (cm/s) count as still and are put to sleep\n";
        t += "; (0 = only when the engine says they are asleep).\n";
        t += std::string("corpse_still_speed=") + speed + "\n";
    }
    if (s.forceUnknownBuild) t += "force_unknown_build=" + std::to_string(s.forceUnknownBuild) + "\n";
    return t;
}

// The menu's shadow distance steps, in metres: the next one up (dir > 0) or down, wrapping around.
inline double NextTrimMeters(double now, int dir) {
    constexpr double kSteps[] = {5, 10, 15, 20, 30, 50, 100};
    constexpr int n = int(sizeof kSteps / sizeof kSteps[0]);
    int at = 0;   // the step nearest to `now`
    for (int i = 1; i < n; ++i) if (std::abs(kSteps[i] - now) < std::abs(kSteps[at] - now)) at = i;
    if (kSteps[at] != now) return kSteps[at];   // a value set by hand: snap to a step first
    return kSteps[((at + (dir > 0 ? 1 : -1)) % n + n) % n];
}

// Frame times between two game-mode ticks.
class FrameStats {
public:
    void Add(double ms) { if (ms > 0 && ms < 10000) ms_.push_back(ms); }
    size_t Count() const { return ms_.size(); }
    double Average() const {
        if (ms_.empty()) return 0;
        double sum = 0;
        for (double m : ms_) sum += m;
        return sum / double(ms_.size());
    }
    struct Distribution { double median, p95, p99; };
    // Frame order is irrelevant after a window closes. Partition the existing storage without copying it.
    Distribution Percentiles() {
        const size_t n = ms_.size();
        if (!n) return {};
        const auto mid = ms_.begin() + std::ptrdiff_t(n / 2);
        const auto high = ms_.end() - 1 - std::ptrdiff_t(n / 20);    // ceil(0.95 * n) - 1
        const auto tail = ms_.end() - 1 - std::ptrdiff_t(n / 100);  // ceil(0.99 * n) - 1
        std::nth_element(ms_.begin(), mid, ms_.end());
        const double median = n % 2 ? *mid : (*mid + *std::max_element(ms_.begin(), mid)) / 2;
        if (high > mid) std::nth_element(mid + 1, high, ms_.end());
        if (tail > high) std::nth_element(high + 1, tail, ms_.end());
        return {median, *high, *tail};
    }
    double P99() { return Percentiles().p99; }
    double Max() const { return ms_.empty() ? 0 : *std::max_element(ms_.begin(), ms_.end()); }
    void Reset() { ms_.clear(); }
private:
    std::vector<double> ms_;
};

// Whether a fighter's armour should cast shadows, with 2 m of hysteresis so a fighter at the edge does not flicker.
inline bool ShadowWanted(bool castsNow, double distanceMeters, double trimMeters) {
    constexpr double kHysteresis = 2.0;
    return castsNow ? distanceMeters <= trimMeters + kHysteresis : distanceMeters < trimMeters;
}

}  // namespace hsp::core
