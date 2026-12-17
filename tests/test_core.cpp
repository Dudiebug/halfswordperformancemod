// Unit tests for src/core/perf_core.h. Run: tests/run_tests.sh
#include "core/perf_core.h"
#include "core/frame_end_patch.h"
#include "core/frame_end_drain.h"
#include "core/script_shape.h"
#include <vector>
#include "util/hsm_sigscan.h"
#include <cmath>
#include <cstdio>
#include <cstring>

using namespace hsp::core;
static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)

static void TestDefaults() {
    const Settings s = ParseSettings("");
    CHECK(s.enabled && s.armorLeaderPose && s.armorBounds && s.shadowTrim && s.vertexPaint);
    CHECK(s.idleWeapons && s.skipEmptyGameModeTick && s.cheaperBlood);
    CHECK(s.corpseSleep && s.bodyBounds && s.headLeaderPose && !s.armorRayTracing);
    CHECK(s.physicsIslands && s.islandMinPerWorker == 8 && s.threadScheduling);
    CHECK(s.skinCache && s.invisibleMeshes && s.corpseAnim && s.unchangedJoints && s.decalFade && s.frameEndFix);
    CHECK(s.overlayKey == 0x79 && s.logSeconds == 10 && s.shadowTrimMeters == 15.0);
}

// A 0.2.0 file (no settings_version) says armor_bounds=0, shadow_trim=0 and skip_empty_gamemode_tick=0 because those
// were the defaults then: the new defaults win. A file written since keeps what it says.
static void TestSettingsVersion() {
    const Settings old = ParseSettings("[perf]\narmor_bounds=0\nshadow_trim=0\nskip_empty_gamemode_tick=0\nidle_weapons=0\n");
    CHECK(old.armorBounds && old.shadowTrim && old.skipEmptyGameModeTick && !old.idleWeapons);
    const Settings now = ParseSettings("[perf]\nsettings_version=2\narmor_bounds=0\nshadow_trim=0\nskip_empty_gamemode_tick=0\n");
    CHECK(!now.armorBounds && !now.shadowTrim && !now.skipEmptyGameModeTick);
    CHECK(SettingsIni(Settings{}).find("settings_version=5\n") != std::string::npos);
    // 16 was the default before 3: an older file with it takes the new 8; another value, or a version 3 file, keeps it.
    CHECK(ParseSettings("settings_version=2\nisland_min_per_worker=16\n").islandMinPerWorker == 8);
    CHECK(ParseSettings("settings_version=2\nisland_min_per_worker=24\n").islandMinPerWorker == 24);
    CHECK(ParseSettings("settings_version=3\nisland_min_per_worker=16\n").islandMinPerWorker == 16);
}

static void TestParse() {
    const Settings s = ParseSettings(
        "; comment\n[other]\nenabled=0\n[Perf]\r\nsettings_version=2\nshadow_trim = off ; trailing\nshadow_trim_meters=25\n"
        "vertex_paint=false\noverlay_key=F9\nlog_seconds=30\narmor_bounds=1\nforce_unknown_build=2\nbogus=1\nidle_weapons=0\nskip_empty_gamemode_tick=0\n"
        "corpse_sleep=0\nbody_bounds=0\nhead_leader_pose=no\narmor_ray_tracing=on\ncheaper_blood=off\n"
        "physics_islands=0\nisland_min_per_worker=12\nmarker_spheres=off\nthread_scheduling=0\n"
        "skin_cache=0\ninvisible_meshes=off\ncorpse_anim=no\nunchanged_joints=false\ndecal_fade=0\nframe_end_fix=off\n");
    CHECK(!s.physicsIslands && s.islandMinPerWorker == 12 && !s.threadScheduling);   // a 0.5.0 file's marker_spheres line is ignored
    CHECK(!s.skinCache && !s.invisibleMeshes && !s.corpseAnim && !s.unchangedJoints && !s.decalFade && !s.frameEndFix);
    CHECK(!s.cheaperBlood);
    CHECK(!s.corpseSleep && !s.bodyBounds && !s.headLeaderPose && s.armorRayTracing);
    CHECK(!s.idleWeapons && !s.skipEmptyGameModeTick);
    CHECK(s.enabled);               // [other] is not read
    CHECK(!s.shadowTrim && s.shadowTrimMeters == 25.0);
    CHECK(!s.vertexPaint && s.overlayKey == 0x78 && s.logSeconds == 30 && s.armorBounds && s.forceUnknownBuild == 2);
}

static void TestBadValues() {
    CHECK(ParseSettings("island_min_per_worker=0").islandMinPerWorker == 8);
    const Settings s = ParseSettings("shadow_trim_meters=0\nlog_seconds=-1\noverlay_key=banana\nenabled=maybe\nforce_unknown_build=9\n");
    CHECK(s.shadowTrimMeters == 15.0 && s.logSeconds == 10 && s.overlayKey == 0x79 && s.enabled && s.forceUnknownBuild == 0);
    CHECK(ParseSettings("overlay_key=none").overlayKey == 0);
    CHECK(ParseSettings("overlay_key=0x7A").overlayKey == 0x7A);
    CHECK(ParseSettings("overlay_key=F25").overlayKey == 0x79);
    CHECK(Settings{}.corpseStillSpeed == 5 && ParseSettings("corpse_still_speed=0").corpseStillSpeed == 0);
    CHECK(ParseSettings("corpse_still_speed=-1").corpseStillSpeed == 5 && ParseSettings("corpse_still_speed=500").corpseStillSpeed == 5);
    // A 0.7.x file (version 4) had no line unless the test switch was set: it gets the new default.
    CHECK(ParseSettings("[perf]\nsettings_version=4\ncorpse_sleep=1\n").corpseStillSpeed == 5);
    CHECK(ParseSettings(SettingsIni(ParseSettings("corpse_still_speed=0"))).corpseStillSpeed == 0);   // 0 survives a rewrite
    // 0.7.3's keys: defaults, parsing, and the ini round trip.
    {
        const Settings d;
        CHECK(d.frameEndDrain && !d.parallelBlendPhysics && d.shadowCache && !d.helmetHair && d.lumenHwrt && d.lumenProbeDownsample == 0);
        CHECK(d.indoorClouds && !d.fixedPhysicsStep && d.markerSpheres);
        CHECK(!ParseSettings(SettingsIni(ParseSettings("marker_spheres=0"))).markerSpheres);
        const Settings p = ParseSettings("frame_end_drain=0\nparallel_blend_physics=1\nshadow_cache=0\nhelmet_hair=1\nlumen_hwrt=0\n"
                                         "lumen_probe_downsample=32\nindoor_clouds=0\nfixed_physics_step=1\n");
        CHECK(!p.frameEndDrain && p.parallelBlendPhysics && !p.shadowCache && p.helmetHair && !p.lumenHwrt && p.lumenProbeDownsample == 32);
        CHECK(!p.indoorClouds && p.fixedPhysicsStep);
        const Settings r = ParseSettings(SettingsIni(p));
        CHECK(!r.frameEndDrain && r.parallelBlendPhysics && !r.shadowCache && r.helmetHair && !r.lumenHwrt && r.lumenProbeDownsample == 32);
        CHECK(!r.indoorClouds && r.fixedPhysicsStep);
        CHECK(ParseSettings("lumen_probe_downsample=99").lumenProbeDownsample == 0);
    }
}

static void TestBoundsNeedLeaderPose() {
    const Settings s = ParseSettings("armor_leader_pose=0\narmor_bounds=1\n");
    CHECK(!s.armorLeaderPose && !s.armorBounds);
}

static bool Same(const Settings& a, const Settings& b) {
    return a.enabled == b.enabled && a.armorLeaderPose == b.armorLeaderPose && a.armorBounds == b.armorBounds && a.shadowTrim == b.shadowTrim &&
           a.shadowTrimMeters == b.shadowTrimMeters && a.vertexPaint == b.vertexPaint && a.idleWeapons == b.idleWeapons &&
           a.skipEmptyGameModeTick == b.skipEmptyGameModeTick && a.overlayKey == b.overlayKey && a.menuKey == b.menuKey &&
           a.logSeconds == b.logSeconds && a.forceUnknownBuild == b.forceUnknownBuild && a.corpseSleep == b.corpseSleep &&
           a.bodyBounds == b.bodyBounds && a.headLeaderPose == b.headLeaderPose && a.armorRayTracing == b.armorRayTracing && a.cheaperBlood == b.cheaperBlood &&
           a.physicsIslands == b.physicsIslands && a.islandMinPerWorker == b.islandMinPerWorker && a.threadScheduling == b.threadScheduling &&
           a.skinCache == b.skinCache && a.invisibleMeshes == b.invisibleMeshes && a.corpseAnim == b.corpseAnim &&
           a.unchangedJoints == b.unchangedJoints && a.decalFade == b.decalFade && a.frameEndFix == b.frameEndFix && a.corpseStillSpeed == b.corpseStillSpeed;
}

static void TestIniRoundTrip() {
    CHECK(Same(ParseSettings(SettingsIni(Settings{})), Settings{}));
    Settings s;
    s.enabled = false; s.armorBounds = false; s.shadowTrim = false; s.shadowTrimMeters = 22.5; s.vertexPaint = false;
    s.idleWeapons = false; s.skipEmptyGameModeTick = false; s.overlayKey = 0x7A; s.menuKey = 0; s.logSeconds = 0; s.forceUnknownBuild = 1;
    s.corpseSleep = false; s.bodyBounds = false; s.headLeaderPose = false; s.armorRayTracing = true; s.cheaperBlood = false;
    s.physicsIslands = false; s.islandMinPerWorker = 32; s.threadScheduling = false;
    s.skinCache = false; s.invisibleMeshes = false; s.corpseAnim = false; s.unchangedJoints = false; s.decalFade = false; s.frameEndFix = false;
    s.corpseStillSpeed = 2.5;
    CHECK(Same(ParseSettings(SettingsIni(s)), s));
    s.menuKey = 0xC0;   // not an F key
    CHECK(ParseSettings(SettingsIni(s)).menuKey == 0xC0);
    CHECK(ParseSettings("").menuKey == 0x78 && ParseSettings("menu_key=F7").menuKey == 0x76);
    CHECK(KeyName(0x78) == "F9" && KeyName(0x87) == "F24" && KeyName(0) == "none" && KeyName(0x41) == "0x41");
}

static void TestTrimSteps() {
    CHECK(NextTrimMeters(15, 1) == 20 && NextTrimMeters(15, -1) == 10);
    CHECK(NextTrimMeters(100, 1) == 5 && NextTrimMeters(5, -1) == 100);   // wraps
    CHECK(NextTrimMeters(17, 1) == 15);                                   // a hand-set value snaps to a step first
}

static void TestFrameStats() {
    FrameStats f;
    CHECK(f.Average() == 0 && f.P99() == 0 && f.Max() == 0);
    for (int i = 0; i < 99; ++i) f.Add(10);
    f.Add(100);
    f.Add(-5);      // ignored
    f.Add(20000);   // ignored (a pause, not a frame)
    CHECK(f.Count() == 100);
    CHECK(std::fabs(f.Average() - 10.9) < 1e-9);
    // With a single hitch in 100 samples, nearest-rank p99 is the last normal frame.
    CHECK(f.P99() == 10 && f.Max() == 100);
    f.Reset();
    CHECK(f.Count() == 0);
    for (int i = 100; i >= 1; --i) f.Add(i);
    CHECK(f.P99() == 99);
    f.Reset();
    for (int i = 1; i <= 7; ++i) f.Add(i);
    CHECK(f.P99() == 7);
    for (int n = 1; n <= 400; ++n) {
        f.Reset();
        for (int i = n; i > 0; --i) f.Add(i);
        const auto p = f.Percentiles();
        CHECK(p.median == (n + 1) / 2.0 && p.p95 == std::ceil(n * .95) && p.p99 == std::ceil(n * .99));
        CHECK(f.Max() == n && f.Average() == (n + 1) / 2.0);
    }
}

static void TestShadowHysteresis() {
    CHECK(ShadowWanted(true, 16.5, 15));    // on stays on until 17 m
    CHECK(!ShadowWanted(true, 17.5, 15));
    CHECK(!ShadowWanted(false, 15.5, 15));  // off stays off until under 15 m
    CHECK(ShadowWanted(false, 14.5, 15));
}

// The loop's 98 bytes as the exe of builds 26641406-26820056 has them (exe+0x37388DA).
static const uint8_t kLoop[] = {
    0x4c, 0x8b, 0x74, 0x24, 0x58, 0x49, 0xc1, 0xee, 0x20, 0x48, 0x63, 0x4d, 0x9c, 0x48, 0x8b, 0x45, 0x80, 0x41, 0x3b, 0xce,
    0x75, 0x0b, 0x4c, 0x39, 0x7d, 0x90, 0x75, 0x05, 0x48, 0x3b, 0xc7, 0x74, 0x41, 0x48, 0x8b, 0x00, 0x48, 0x03, 0xc9, 0x48,
    0x8b, 0x1c, 0xc8, 0x48, 0x85, 0xdb, 0x74, 0x1f, 0x8b, 0x43, 0x08, 0xc1, 0xe8, 0x1e, 0xf6, 0xd0, 0xa8, 0x01, 0x74, 0x0c,
    0x48, 0x8b, 0x03, 0x48, 0x8b, 0xcb, 0xff, 0x90, 0x10, 0x03, 0x00, 0x00, 0x80, 0xa3, 0x8c, 0x00, 0x00, 0x00, 0xfb, 0x8b,
    0x45, 0x8c, 0x48, 0x8d, 0x4d, 0x88, 0xf7, 0xd0, 0x21, 0x45, 0x98, 0xe8, 0x56, 0xaa, 0xa1, 0xfd, 0xeb, 0xa7};

static void TestFrameEndPatch() {
    namespace fe = hsp::core::frame_end;
    namespace sig = hsp::util::sig;
    const sig::Pattern p = sig::Parse(fe::kPattern);
    CHECK(p.size() == sizeof kLoop);
    for (size_t i = 0; i < fe::kSize; ++i) CHECK(!p.mask[fe::kOffset + i]);   // found whether fixed or not
    CHECK(std::memcmp(kLoop + fe::kOffset, fe::kGame, fe::kSize) == 0);
    // jl and jmp land where the game's jne and je did: the loop body (+0x21) and the loop exit (+0x62, after the jmp back).
    CHECK(fe::kFixed[3] == 0x7C && fe::kOffset + 5 + int8_t(fe::kFixed[4]) == 0x21);
    CHECK(fe::kFixed[5] == 0xEB && fe::kOffset + 7 + int8_t(fe::kFixed[6]) == sizeof kLoop);
    CHECK(fe::kOffset + 5 + int8_t(fe::kGame[4]) == 0x21 && fe::kOffset + 16 + int8_t(fe::kGame[15]) == sizeof kLoop);
    uint8_t block[300] = {};
    for (size_t i = 0; i < sizeof block; ++i) block[i] = uint8_t(i * 37);
    std::memcpy(block + 100, kLoop, sizeof kLoop);
    sig::Hits h = sig::Find(block, sizeof block, p);
    CHECK(h.count == 1 && h.first == 100);
    uint8_t* at = block + 100 + fe::kOffset;
    CHECK(fe::Look(at) == fe::State::Game && fe::ToWrite(fe::State::Game, true) == fe::kFixed);
    CHECK(fe::ToWrite(fe::State::Game, false) == nullptr);
    std::memcpy(at, fe::kFixed, fe::kSize);
    h = sig::Find(block, sizeof block, p);
    CHECK(h.count == 1 && h.first == 100 && fe::Look(at) == fe::State::Fixed);
    CHECK(fe::ToWrite(fe::State::Fixed, false) == fe::kGame && fe::ToWrite(fe::State::Fixed, true) == nullptr);
    at[0] = 0xE9;   // another mod's jump
    CHECK(fe::Look(at) == fe::State::Other && !fe::ToWrite(fe::State::Other, true) && !fe::ToWrite(fe::State::Other, false));
}

// v2's bytes: the call reaches Drain with the set in rcx, the jmp lands on the game's code after the loop.
static void TestFrameEndV2Bytes() {
    namespace fe = hsp::core::frame_end;
    namespace sig = hsp::util::sig;
    const uint8_t* walk = kLoop + fe::kV2Offset;
    CHECK(fe::kV2Offset + fe::kV2Size == sizeof kLoop);   // the 89 bytes end where the loop's code ends
    CHECK(fe::GameWalkMatches(walk));
    const uint64_t drain = 0x00007FF812345678ull;
    uint8_t v2[fe::kV2Size];
    fe::MakeV2(drain, v2);
    CHECK(v2[0] == 0x48 && v2[1] == 0x89 && v2[2] == 0xF9 && v2[3] == 0x48 && v2[4] == 0xB8);
    uint64_t imm = 0;
    std::memcpy(&imm, v2 + 5, 8);
    CHECK(imm == drain && v2[13] == 0xFF && v2[14] == 0xD0 && v2[15] == 0xEB);
    CHECK(17 + int8_t(v2[16]) == int(fe::kV2Size));   // jmp exe+0x373893C
    CHECK(fe::kV2Size - 17 == 0x48);
    for (size_t i = 17; i < fe::kV2Size; ++i) CHECK(v2[i] == 0x90);
    CHECK(fe::kV2Offset + fe::kV2V1At == fe::kOffset);
    // States.
    uint8_t w[fe::kV2Size];
    std::memcpy(w, walk, sizeof w);
    CHECK(fe::LookWalk(w, drain) == fe::Walk::Game);
    std::memcpy(w + fe::kV2V1At, fe::kFixed, fe::kSize);
    CHECK(fe::LookWalk(w, drain) == fe::Walk::V1);
    std::memcpy(w, v2, sizeof w);
    CHECK(fe::LookWalk(w, drain) == fe::Walk::V2);
    CHECK(fe::LookWalk(w, drain + 16) == fe::Walk::Other);   // another Drain
    std::memcpy(w, walk, sizeof w);
    w[40] ^= 1;
    CHECK(fe::LookWalk(w, drain) == fe::Walk::Other);
    // The v2 pattern finds the loop in the game's bytes and in v2's (the 89 bytes are wildcards).
    static const uint8_t kAfter[] = {0x8B, 0x47, 0x08, 0x4C, 0x8B, 0xBC, 0x24, 0xC8, 0x01, 0x00, 0x00, 0x3B, 0x47, 0x34, 0x74, 0x2C, 0x48,
        0x8B, 0xCF, 0xE8, 0x8C, 0xB2, 0xA1, 0xFD, 0x8B, 0x47, 0x0C, 0x44, 0x89, 0x67, 0x08, 0x85, 0xC0, 0x79, 0x0A, 0x33, 0xD2, 0x48,
        0x8B, 0xCF, 0xE8, 0x57, 0xF4, 0x9F, 0xFD, 0xC7, 0x47, 0x30, 0xFF, 0xFF, 0xFF, 0xFF, 0x44, 0x89, 0x67, 0x34, 0x44, 0x89, 0x67, 0x28};
    const sig::Pattern p = sig::Parse(fe::kPatternV2);
    CHECK(p.size() == sizeof kLoop + sizeof kAfter);
    uint8_t block[400] = {};
    for (size_t i = 0; i < sizeof block; ++i) block[i] = uint8_t(i * 37);
    std::memcpy(block + 50, kLoop, sizeof kLoop);
    std::memcpy(block + 50 + sizeof kLoop, kAfter, sizeof kAfter);
    sig::Hits h = sig::Find(block, sizeof block, p);
    CHECK(h.count == 1 && h.first == 50);
    std::memcpy(block + 50 + fe::kV2Offset, v2, sizeof v2);
    h = sig::Find(block, sizeof block, p);
    CHECK(h.count == 1 && h.first == 50);
}

// A made-up ComponentsThatNeedPreEndOfFrameSync, laid out as core/frame_end_drain.h reads it.
struct FakeSet {
    alignas(16) uint8_t header[0x40] = {};
    std::vector<uint8_t> data = std::vector<uint8_t>(16 * 512, 0);
    std::vector<uint32_t> heapBits = std::vector<uint32_t>(16, 0);
    bool heap = false;
    FakeSet() { Put(0x00, data.data()); }
    template <class T> void Put(size_t off, T v) { std::memcpy(header + off, &v, sizeof v); }
    int32_t bits() const { int32_t n; std::memcpy(&n, header + 0x28, 4); return n; }
    uint32_t* words() { return heap ? heapBits.data() : reinterpret_cast<uint32_t*>(header + 0x10); }
    void Set(int32_t i, void* c) {
        if (i >= 128 && !heap) {   // TBitArray leaves its inline words for the heap
            std::memcpy(heapBits.data(), header + 0x10, 16);
            heap = true;
            Put(0x20, heapBits.data());
        }
        words()[i >> 5] |= 1u << (i & 31);
        std::memcpy(data.data() + size_t(i) * 16, &c, 8);
        if (i >= bits()) Put(0x28, i + 1);
    }
    void Remove(int32_t i) {
        words()[i >> 5] &= ~(1u << (i & 31));
        const uint64_t freeLink = ~0ull;   // a free slot holds free-list indices, not a pointer
        std::memcpy(data.data() + size_t(i) * 16, &freeLink, 8);
    }
};

struct FakeComp { alignas(16) uint8_t bytes[0x100] = {}; int synced = 0; };

static void Mark(FakeComp& c, bool on = true) { c.bytes[0x8C] = on ? uint8_t(c.bytes[0x8C] | 4) : uint8_t(c.bytes[0x8C] & ~4); }
static bool Marked(const FakeComp& c) { return c.bytes[0x8C] & 4; }

static void TestFrameEndDrain() {
    namespace fe = hsp::core::frame_end;
    std::vector<std::pair<int32_t, uint8_t*>> batch;
    FakeComp comps[300];
    auto ofs = [&](uint8_t* p) -> FakeComp* {
        for (auto& c : comps) if (c.bytes == p) return &c;
        return nullptr;
    };
    auto isObject = [&](const uint8_t* p) { return ofs(const_cast<uint8_t*>(p)) != nullptr; };

    // Plain frame: every member synced once, in slot order, marks cleared; a garbage one is not synced but unmarked.
    {
        FakeSet s;
        for (int i = 0; i < 5; ++i) { Mark(comps[i]); s.Set(i, comps[i].bytes); }
        const uint32_t garbage = 0x40000000;
        std::memcpy(comps[3].bytes + 8, &garbage, 4);
        std::vector<int> order;
        auto sync = [&](uint8_t* p) { FakeComp* c = ofs(p); ++c->synced; order.push_back(int(c - comps)); };
        const fe::DrainStats st = fe::Drain(s.header, batch, isObject, sync);
        CHECK(st.passes == 1 && st.synced == 4 && !st.capped && !st.badSet && st.notObjects == 0);
        CHECK((order == std::vector<int>{0, 1, 2, 4}));
        for (int i = 0; i < 5; ++i) CHECK(!Marked(comps[i]));
        CHECK(comps[3].synced == 0);
        std::memset(comps[3].bytes + 8, 0, 4);
    }
    for (auto& c : comps) { c.synced = 0; Mark(c, false); }

    // A callback removes a later member, adds one into a free slot below the walk, and grows the bits onto the heap.
    {
        FakeSet s;
        for (int i = 0; i < 6; ++i) { Mark(comps[i]); s.Set(i, comps[i].bytes); }
        s.Remove(1);   // slot 1 free before the walk
        Mark(comps[1], false);
        auto sync = [&](uint8_t* p) {
            FakeComp* c = ofs(p);
            ++c->synced;
            if (c == &comps[2]) {
                s.Remove(4); Mark(comps[4], false);                    // a dismembered part unregistered
                Mark(comps[10]); s.Set(1, comps[10].bytes);            // a new one in the free slot behind the walk
                for (int i = 0; i < 140; ++i) { Mark(comps[20 + i]); s.Set(6 + i, comps[20 + i].bytes); }   // past 128 bits
            }
        };
        const fe::DrainStats st = fe::Drain(s.header, batch, isObject, sync);
        CHECK(st.passes == 2 && !st.capped && !st.badSet);
        CHECK(comps[0].synced == 1 && comps[2].synced == 1 && comps[3].synced == 1 && comps[5].synced == 1);
        CHECK(comps[4].synced == 0);   // removed before its turn
        CHECK(comps[10].synced == 1);  // added behind the walk: the game's iterator would have missed it
        int all = 0;
        for (int i = 0; i < 140; ++i) all += comps[20 + i].synced == 1 && !Marked(comps[20 + i]);
        CHECK(all == 140);
        CHECK(st.synced == 4 + 1 + 140);
        for (auto& c : comps) CHECK(!Marked(c));
    }
    for (auto& c : comps) { c.synced = 0; Mark(c, false); }

    // A callback re-marks an already synced component (it joins the set again): synced again in the next pass.
    {
        FakeSet s;
        Mark(comps[0]); s.Set(0, comps[0].bytes);
        Mark(comps[1]); s.Set(1, comps[1].bytes);
        bool once = false;
        auto sync = [&](uint8_t* p) {
            FakeComp* c = ofs(p);
            ++c->synced;
            if (c == &comps[1] && !once) { once = true; Mark(comps[0]); s.Set(2, comps[0].bytes); }
        };
        const fe::DrainStats st = fe::Drain(s.header, batch, isObject, sync);
        CHECK(st.passes == 2 && comps[0].synced == 2 && comps[1].synced == 1 && !Marked(comps[0]));
    }
    for (auto& c : comps) { c.synced = 0; Mark(c, false); }

    // Something that is not an object: left alone and counted (the game would have read its flags and crashed).
    {
        FakeSet s;
        Mark(comps[0]); s.Set(0, comps[0].bytes);
        static uint8_t junk[0x100];
        s.Set(1, junk);
        int n = 0;
        auto sync = [&](uint8_t*) { ++n; };
        const fe::DrainStats st = fe::Drain(s.header, batch, isObject, sync);
        CHECK(st.notObjects == 1 && n == 1 && !Marked(comps[0]));
    }
    for (auto& c : comps) { c.synced = 0; Mark(c, false); }

    // A callback that always adds another: stops after kMaxPasses with no mark left behind.
    {
        FakeSet s;
        Mark(comps[0]); s.Set(0, comps[0].bytes);
        int next = 1;
        auto sync = [&](uint8_t*) { if (next < 290) { Mark(comps[next]); s.Set(next, comps[next].bytes); ++next; } };
        const fe::DrainStats st = fe::Drain(s.header, batch, isObject, sync);
        CHECK(st.capped && st.passes == fe::kMaxPasses && st.synced == fe::kMaxPasses - 1);
        for (auto& c : comps) CHECK(!Marked(c));
    }

    // A header that makes no sense: nothing touched.
    {
        FakeSet s;
        s.Put(0x28, int32_t(-5));
        int n = 0;
        auto sync = [&](uint8_t*) { ++n; };
        const fe::DrainStats st = fe::Drain(s.header, batch, isObject, sync);
        CHECK(st.badSet && n == 0);
        FakeSet e;   // empty: nothing to do
        CHECK(fe::Drain(e.header, batch, isObject, sync).passes == 0);
    }
}

// BP_HalfSwordGameMode_C::ReceiveTick in the 0.7 builds: DeltaSeconds into the persistent frame, then return.
static void TestBodyOnlyStoresParams() {
    using hsp::core::BodyOnlyStoresParams;
    const uint8_t store[] = {0x64, 1, 2, 3, 4, 5, 6, 7, 8, 0x00, 9, 9, 9, 9, 9, 9, 9, 9, 0x04, 0x0B, 0x53};
    CHECK(!BodyOnlyStoresParams(store, sizeof store)); // no proof of either property
    const uint8_t graph[] = {0x04, 0x0B, 0x53};
    const TickCopy known{0x0807060504030201ull, 0x0909090909090909ull, graph, sizeof graph};
    CHECK(BodyOnlyStoresParams(store, sizeof store, known));
    for (int n = 0; n < int(sizeof store); ++n) CHECK(!BodyOnlyStoresParams(store, n, known));
    CHECK(!BodyOnlyStoresParams(store, sizeof store, {known.slot, known.delta, nullptr, 0}));
    CHECK(!BodyOnlyStoresParams(store, sizeof store, {known.slot, known.delta, store, sizeof store}));
    uint8_t other[sizeof store];
    for (size_t i = 0; i < sizeof store; ++i) {
        std::memcpy(other, store, sizeof store);
        other[i] ^= 1;
        CHECK(!BodyOnlyStoresParams(other, sizeof other, known));
    }
    for (uint8_t op : {0x01, 0x02, 0x48, 0x1B}) {
        std::memcpy(other, store, sizeof store);
        other[9] = op;
        CHECK(!BodyOnlyStoresParams(other, sizeof other));
        CHECK(!BodyOnlyStoresParams(other, sizeof other, known));
    }
    const uint8_t traced[] = {0x5E, 0x64, 1, 2, 3, 4, 5, 6, 7, 8, 0x00, 9, 9, 9, 9, 9, 9, 9, 9, 0x5A, 0x04, 0x0B, 0x53};
    CHECK(!BodyOnlyStoresParams(traced, sizeof traced));
    CHECK(BodyOnlyStoresParams(traced, sizeof traced, known));
    CHECK(SkipTick(true, true, true));
    CHECK(!SkipTick(true, false, true) && !SkipTick(true, true, false) && !SkipTick(false, true, true));
    const uint8_t empty[] = {0x04, 0x0B, 0x53};
    CHECK(BodyOnlyStoresParams(empty, sizeof empty));
    // The store, then an ubergraph call (EX_LocalFinalFunction): the body does work.
    const uint8_t calls[] = {0x64, 1, 2, 3, 4, 5, 6, 7, 8, 0x00, 9, 9, 9, 9, 9, 9, 9, 9, 0x46, 1, 2, 3, 4, 5, 6, 7, 8,
                             0x1D, 5, 0, 0, 0, 0x16, 0x04, 0x0B, 0x53};
    CHECK(!BodyOnlyStoresParams(calls, sizeof calls));
    CHECK(!BodyOnlyStoresParams(calls, sizeof calls, known));
    const uint8_t let[] = {0x0F, 1, 2, 3, 4, 5, 6, 7, 8, 0x01, 1, 2, 3, 4, 5, 6, 7, 8, 0x00, 9, 9, 9, 9, 9, 9, 9, 9, 0x04, 0x0B, 0x53};
    CHECK(!BodyOnlyStoresParams(let, sizeof let));   // EX_Let into the actor
    const uint8_t cut[] = {0x64, 1, 2, 3, 0x53};
    CHECK(!BodyOnlyStoresParams(cut, sizeof cut));
    const uint8_t noReturn[] = {0x64, 1, 2, 3, 4, 5, 6, 7, 8, 0x00, 9, 9, 9, 9, 9, 9, 9, 9, 0x53};
    CHECK(!BodyOnlyStoresParams(noReturn, sizeof noReturn));
    const uint8_t afterReturn[] = {0x04, 0x0B, 0x5E, 0x53};
    CHECK(!BodyOnlyStoresParams(afterReturn, sizeof afterReturn));
    CHECK(!BodyOnlyStoresParams(nullptr, 0));
}

int main() {
    TestDefaults();
    TestSettingsVersion();
    TestParse();
    TestBadValues();
    TestBoundsNeedLeaderPose();
    TestIniRoundTrip();
    TestTrimSteps();
    TestFrameStats();
    TestShadowHysteresis();
    TestFrameEndPatch();
    TestFrameEndV2Bytes();
    TestFrameEndDrain();
    TestBodyOnlyStoresParams();
    std::printf(g_fail ? "%d FAILED\n" : "all passed\n", g_fail);
    return g_fail ? 1 : 0;
}
