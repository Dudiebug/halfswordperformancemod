// Startup and the game-thread tick.
//
// One change to the game's machine code: the engine's end-of-frame loop, a crash fix (patches.h, frame_end_fix: 89 bytes
// that call into this mod (v2), or 16 bytes of its exit test (v1)).
// Otherwise (blood.cpp changes two constants in Willie_BP's loaded bytecode) the mod swaps one pointer: UFunction::Func of BP_HalfSwordGameMode_C's ReceiveTick,
// which ProcessEvent calls through Invoke every frame. The swapped-in thunk calls the original (UObject::ProcessInternal,
// or whatever another mod put there first) and then runs this mod's work. HSMMod, HS Enhancer and UE4SS detour
// ProcessEvent and the script VM with inline hooks; a pointer swap stays out of their way in any load order.
#include "armor.h"
#include "bench.h"
#include "blood.h"
#include "config.h"
#include "constraints.h"
#include "corpses.h"
#include "core/perf_core.h"
#include "core/script_shape.h"
#include "log.h"
#include "menu.h"
#include "patches.h"
#include "physics.h"
#include "profiler.h"
#include "render.h"
#include "threads.h"
#include "weapons.h"
#include "ue/engine.h"
#include <windows.h>
#include <atomic>
#include <cstdio>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace hsp {
using namespace ue;

namespace {
constexpr const char* kGameModeClass = "BP_HalfSwordGameMode_C";
constexpr double kPassMs = 250;   // armour pass interval

using NativeFn = void (*)(UObject* context, void* stack, void* result);
std::atomic<NativeFn> g_orig{nullptr};
std::atomic<uint64_t> g_lastTickMs{0};
core::Settings g_settings;
std::unique_ptr<ArmorFixes> g_armor;
std::unique_ptr<WeaponFixes> g_weapons;
std::unique_ptr<CorpseFixes> g_corpses;
std::unique_ptr<BloodFixes> g_blood;
std::unique_ptr<PhysicsFixes> g_physics;
std::unique_ptr<RenderFixes> g_render;
std::unique_ptr<ConstraintFixes> g_joints;
FrameEndFix g_frameEnd;
ConstraintCounts g_jointsLogged;   // the counts at the last perf line
ArmorCounts g_armorLogged;
RenderCounts g_renderLogged;
FrameEndCounts g_frameEndLogged;
// Snapshotting all system threads can take milliseconds. Only the worker samples and logs CPU times.
ThreadTimes g_threads;
std::mutex g_threadsMu;
core::CpuRequest g_threadsAsk;
// The original Func is ProcessInternal running the game mode's ReceiveTick body, which in the 0.7 builds only stores
// DeltaSeconds: with skip_empty_gamemode_tick it is not run. Never set when another mod's Func is there, or when the
// body's bytecode does more than store its parameters (checked on each build: 0.6.1.5's may differ).
std::atomic<bool> g_skipEnabled{false};   // published by the game thread, independent of the worker's shape check
std::atomic<bool> g_fixesActive{true};
std::atomic<bool> g_origIsVm{false};   // the Func found on ReceiveTick was the script VM and its body only stores (so it may be skipped)
Menu g_menu;
Bench g_bench;

double NowMs() {
    static LARGE_INTEGER freq = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return f; }();
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return double(t.QuadPart) * 1000.0 / double(freq.QuadPart);
}

bool GameHasFocus() {
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    return pid == GetCurrentProcessId();
}

void Console(UObject* worldContext, const char* command) {
    static UObject* ksl = nullptr;
    if (!ksl) if (UObject* c = FindObject("KismetSystemLibrary", "Class")) ksl = DefaultObject(reinterpret_cast<UClass*>(c));
    if (!ksl) return;
    FStringArgHolder cmd(command);
    Call(ksl, "ExecuteConsoleCommand").set<UObject*>("WorldContextObject", worldContext).set("Command", cmd.arg)
        .set<UObject*>("SpecificPlayer", nullptr).invoke();
}

struct TickState {
    double lastFrame = 0, lastPass = 0, lastLog = 0;
    core::FrameStats frames;
    bool keyDown = false, ctrlKeyDown = false, overlay = false;
    bool toggleBench = false, passDue = true, lastProtected = false;
    uint64_t window = 0;
    UObject* gameMode = nullptr;   // identity only, never dereferenced
    double avgMs = 0;   // frame time, smoothed (the menu's stats line)
    int hitchLogs = 0;  // "hitch:" lines written (capped)
    double modMs = 0;   // this mod's own work on the last game-mode tick (inside the next frame gap)
};
TickState g_tick;
constexpr double kHitchMs = 300;
constexpr int kMaxHitchLogs = 200;

void TickThunk(UObject* context, void* stack, void* result);

// The fighters (Willie_BP_C actors) of this pass, listed once and shared by every fix (each used to ask the engine itself).
struct FighterList {
    UClass* willie = nullptr;
    int32_t index = -1;
    UObject* statics = nullptr;
    PreparedCall allActors;
    std::vector<UObject*> now;
    void Update(UObject* gameMode) {
        now.clear();
        if (willie && ObjectAt(index) != reinterpret_cast<UObject*>(willie)) willie = nullptr;   // the level's class went
        if (!willie) {
            willie = FindClass("Willie_BP_C");
            UObject* gs = FindObject("GameplayStatics", "Class");
            if (!willie || !gs) { willie = nullptr; return; }
            index = ObjectIndex(reinterpret_cast<UObject*>(willie));
            statics = DefaultObject(reinterpret_cast<UClass*>(gs));
            allActors = PreparedCall(reinterpret_cast<UClass*>(gs), "GetAllActorsOfClass", {"WorldContextObject", "ActorClass", "OutActors"});
        }
        if (!allActors.valid()) return;
        allActors.put<UObject*>(0, gameMode).put<UClass*>(1, willie);
        auto outputs = allActors.ScopedOutputs();
        if (!allActors.invoke(statics)) return;
        struct TArrayRaw { UObject** data; int32_t num, max; };
        const TArrayRaw found = allActors.take<TArrayRaw>(2);
        if (found.num < 0 || found.num > found.max || found.num > 4096 || (found.num && !found.data)) return;
        for (int32_t i = 0; i < found.num; ++i)
            if (UObject* w = found.data[i]; w && !IsGarbage(w)) now.push_back(w);
    }
};
FighterList g_fighters;

std::string ToggleProfile(UObject* gameMode) {
    const std::string line = prof::Toggle(gameMode, reinterpret_cast<void*>(&TickThunk));
    HSP_LOG("%s", line.c_str());
    return line;
}

void RequestCpu(double average) {
    std::lock_guard<std::mutex> lock(g_threadsMu);
    g_threadsAsk = {++g_tick.window, g_tick.lastFrame, average, GetCurrentThreadId(), g_armor->Active()};
}

void MarkCounters() {
    g_jointsLogged = g_joints->Counts();
    g_armorLogged = g_armor->Counts();
    g_renderLogged = g_render->Counts();
    g_frameEndLogged = g_frameEnd.Counts();
}

void ResetWindow() {
    g_tick.frames.Reset();
    g_tick.lastLog = g_tick.lastFrame;
    MarkCounters();
    if (g_settings.logSeconds > 0) RequestCpu(0);
    g_tick.passDue = true;
}

bool RefreshBenchPolicy() {
    const std::string_view mode = g_frameEnd.Mode();
    const bool active = g_armor->Active();
    const bool protectedFrame = active && g_settings.frameEndFix && (mode == "v2" || mode == "v1");
    g_bench.SetPolicy(active, protectedFrame, g_settings.parallelBlendPhysics);
    return protectedFrame;
}

void ToggleFixes(UObject* gameMode) {
    g_armor->SetActive(!g_armor->Active());
    g_fixesActive.store(g_armor->Active(), std::memory_order_relaxed);
    RefreshBenchPolicy();
    g_bench.Cancel(gameMode, &Console);
    g_weapons->SetActive(g_armor->Active());
    g_corpses->SetActive(g_armor->Active());
    g_blood->SetActive(g_armor->Active());
    g_physics->SetActive(g_armor->Active());
    g_render->SetActive(g_armor->Active());
    g_joints->SetActive(g_armor->Active());
    HSP_LOG("key: fixes %s (including game mode tick shortcut)", g_armor->Active() ? "ON" : "OFF");
    ResetWindow();
}

void ToggleOverlay(UObject* gameMode) {
    g_tick.overlay = !g_tick.overlay;
    Console(gameMode, "stat fps");
    Console(gameMode, "stat unit");
}

// The overlay key shows the counters. Ctrl + the menu key is the A/B switch, Ctrl + Shift + it the profiler, Ctrl + Alt
// + it the scheduling bench (the menu itself ignores a press with Ctrl held).
void Keys(UObject* gameMode) {
    const bool focus = GameHasFocus();
    const bool overlay = focus && g_settings.overlayKey && (GetAsyncKeyState(g_settings.overlayKey) & 0x8000);
    if (overlay && !g_tick.keyDown) ToggleOverlay(gameMode);
    g_tick.keyDown = overlay;
    const bool ctrl = focus && g_settings.menuKey && (GetAsyncKeyState(VK_CONTROL) & 0x8000) && (GetAsyncKeyState(g_settings.menuKey) & 0x8000);
    if (ctrl && !g_tick.ctrlKeyDown) {
        if (GetAsyncKeyState(VK_MENU) & 0x8000) g_tick.toggleBench = true;
        else if (GetAsyncKeyState(VK_SHIFT) & 0x8000) ToggleProfile(gameMode);
        else ToggleFixes(gameMode);
    }
    g_tick.ctrlKeyDown = ctrl;
}

void MenuTick(UObject* gameMode) {
    MenuInfo info;
    if (g_menu.IsOpen()) {
        info.overlay = g_tick.overlay;
        info.fixesActive = g_armor->Active();
        info.recording = prof::Recording();
        const ArmorCounts c = g_armor->Counts();
        const WeaponCounts wc = g_weapons->Counts();
        const CorpseCounts cc = g_corpses->Counts();
        char line[400];
        std::snprintf(line, sizeof line,
                      "%.1f ms a frame (%.0f fps)   fighters %d (%d dead, %d asleep)   armour pieces %d (%d follow the body)   weapons %d (%d asleep)"
                      "   crash fix %s",
                      g_tick.avgMs, g_tick.avgMs > 0 ? 1000.0 / g_tick.avgMs : 0.0, c.fighters, cc.dead, cc.tickOff, c.pieces, c.leader,
                      wc.weapons, wc.tickOff, g_frameEnd.Mode());
        info.stats = line;
    }
    switch (g_menu.Tick(gameMode, g_settings, info)) {
    case MenuAction::SettingsChanged:
        RefreshBenchPolicy();
        g_bench.Cancel(gameMode, &Console);
        g_skipEnabled.store(g_settings.skipEmptyGameModeTick, std::memory_order_relaxed);
        ResetWindow();
        break;
    case MenuAction::ToggleOverlay: ToggleOverlay(gameMode); break;
    case MenuAction::ToggleFixes:
        ToggleFixes(gameMode);
        g_menu.Status(g_armor->Active() ? "Fixes on." : "Fixes off. Restoring changed settings.");
        break;
    case MenuAction::ToggleProfile: g_menu.Status(ToggleProfile(gameMode)); break;
    case MenuAction::None: break;
    }
}

void OnGameTick(UObject* gameMode) {
    const double now = NowMs();
    const double gap = g_tick.lastFrame > 0 ? now - g_tick.lastFrame : 0;
    if (g_settings.logSeconds > 0 && g_tick.lastFrame > 0) g_tick.frames.Add(gap);
    // A long frame, with its time, so the log can be read against what else happened then (the perf line only has the
    // window's max). Level loads stop the game mode's tick and show up here too.
    if (gap >= kHitchMs && g_tick.hitchLogs < kMaxHitchLogs) {
        ++g_tick.hitchLogs;
        HSP_LOG("hitch: %.0f ms frame, this mod %.2f ms of it (fighters %d, dead %d, tick off %d; menu %s, window %s)", gap,
                g_tick.modMs, g_armor->Counts().fighters,
                g_corpses->Counts().dead, g_corpses->Counts().tickOff, g_menu.IsOpen() ? "open" : "closed",
                GameHasFocus() ? "focused" : "in the background");
    }
    if (gap > 0 && gap < 1000) g_tick.avgMs = g_tick.avgMs > 0 ? g_tick.avgMs * 0.95 + gap * 0.05 : gap;
    g_tick.lastFrame = now;
    if (gameMode != g_tick.gameMode) {
        g_bench.Cancel(gameMode, &Console);
        g_tick.gameMode = gameMode;
        ResetWindow();
    }
    if (const std::string msg = prof::Frame(gameMode, gap); !msg.empty()) HSP_LOG("%s", msg.c_str());
    Keys(gameMode);
    MenuTick(gameMode);
    g_frameEnd.Frame(g_settings.frameEndFix && g_armor->Active(), g_settings.frameEndDrain);
    const bool protectedFrame = RefreshBenchPolicy();
    if (protectedFrame != g_tick.lastProtected) {
        g_bench.Cancel(gameMode, &Console);
        g_tick.lastProtected = protectedFrame;
        g_tick.passDue = true;
    }
    {
        prof::Scope s("weapon and corpse wake check");
        g_weapons->Frame();
        g_corpses->Frame();
        g_armor->Frame();
    }
    if (g_tick.passDue || now - g_tick.lastPass >= kPassMs) {
        g_tick.passDue = false;
        g_tick.lastPass = now;
        prof::Scope s("armour and weapon pass");
        g_fighters.Update(gameMode);
        g_armor->Pass(gameMode, g_fighters.now);
        g_weapons->Pass(gameMode);
        g_corpses->Pass(g_fighters.now);
        g_blood->Pass();
        g_physics->Pass(gameMode, &Console, g_fighters.now, protectedFrame, g_bench.Running());
        g_render->Pass(gameMode, &Console, g_fighters.now);
        g_joints->Pass();
    }
    if (std::exchange(g_tick.toggleBench, false)) {
        HSP_LOG("%s", g_bench.Toggle(gameMode, &Console).c_str());
    } else if (g_bench.Running() && gap > 0) {
        g_bench.Frame(gameMode, &Console, now, gap, g_armor->Counts().fighters);
    }
    if (g_settings.logSeconds > 0 && now - g_tick.lastLog >= g_settings.logSeconds * 1000.0) {
        if (g_tick.frames.Count() > 0) {
            const ArmorCounts c = g_armor->Counts();
            const WeaponCounts wc = g_weapons->Counts();
            const CorpseCounts cc = g_corpses->Counts();
            const RenderCounts rc = g_render->Counts();
            const ConstraintCounts jc = g_joints->Counts();
            const FrameEndCounts fe = g_frameEnd.Counts();
            const double average = g_tick.frames.Average();
            const auto times = g_tick.frames.Percentiles();
            RequestCpu(average);
            HSP_LOG("perf: frames %zu avg %.1f ms p99 %.1f max %.1f median %.1f p95 %.1f | fighters %d (dead %d, tick off %d, anim off %d; bounds %d, skeleton follows %d, update every frame %d), "
                    "armour pieces %d (leader pose %d, shadow off %d, ray tracing off %d), weapons %d (tick off %d), cheaper blood (snapshot %d, footsteps %d), "
                    "physics (islands %d per worker, scheduling %s, marker spheres %d), skin cache %d MB, invisible meshes %d, wound decals fading %d, "
                    "joint calls %llu (skipped %llu), frame end %s (walks %llu, extra passes %llu, not objects %llu, capped %llu), "
                    "armour left alone %lld (changing) %lld (painted), let go same frame %lld, fixes %s, window %llu",
                    g_tick.frames.Count(), average, times.p99, g_tick.frames.Max(), times.median, times.p95, c.fighters, cc.dead, cc.tickOff,
                    cc.animOff, c.bodyBounds, c.headLeader, c.uroOff, c.pieces, c.leader, c.shadowOff, c.rtOff, wc.weapons, wc.tickOff,
                    int(g_blood->Counts().snapshot), int(g_blood->Counts().footsteps),
                    g_physics->Counts().islandMin, g_physics->Counts().scheduling ? "on" : "off", g_physics->Counts().spheres, rc.skinCacheMb, rc.invisible, rc.decals,
                    (unsigned long long)(jc.calls - g_jointsLogged.calls), (unsigned long long)(jc.skipped - g_jointsLogged.skipped),
                    g_frameEnd.Mode(), (unsigned long long)(fe.frames - g_frameEndLogged.frames),
                    (unsigned long long)(fe.extraPasses - g_frameEndLogged.extraPasses),
                    (unsigned long long)(fe.notObjects - g_frameEndLogged.notObjects), (unsigned long long)(fe.capped - g_frameEndLogged.capped),
                    (long long)(c.busySkips - g_armorLogged.busySkips), (long long)(c.paintSkips - g_armorLogged.paintSkips),
                    (long long)(c.fastLetGo - g_armorLogged.fastLetGo),
                    g_armor->Active() ? "on" : "OFF", (unsigned long long)g_tick.window);
            HSP_LOG("work: window %llu | armour scans %lld (skipped %lld), unknown busy %lld paint %lld, restore retries %lld | "
                    "decal enumerations %llu (passes skipped %llu), material reads %llu names %llu cache hits %llu swaps %llu",
                    (unsigned long long)g_tick.window, (long long)(c.uroScans - g_armorLogged.uroScans),
                    (long long)(c.uroScanSkips - g_armorLogged.uroScanSkips), (long long)(c.busyUnknown - g_armorLogged.busyUnknown),
                    (long long)(c.paintUnknown - g_armorLogged.paintUnknown), (long long)(c.restoreRetries - g_armorLogged.restoreRetries),
                    (unsigned long long)(rc.decalEnumerations - g_renderLogged.decalEnumerations),
                    (unsigned long long)(rc.decalBackoffSkips - g_renderLogged.decalBackoffSkips),
                    (unsigned long long)(rc.materialCalls - g_renderLogged.materialCalls),
                    (unsigned long long)(rc.materialNameCalls - g_renderLogged.materialNameCalls),
                    (unsigned long long)(rc.materialCacheHits - g_renderLogged.materialCacheHits),
                    (unsigned long long)(rc.materialSwaps - g_renderLogged.materialSwaps));
            MarkCounters();
        }
        g_tick.frames.Reset();
        g_tick.lastLog = now;
    }
    g_tick.modMs = NowMs() - now;
}

// Func of the game mode's ReceiveTick. Signature of every native thunk: (Context, FFrame& Stack, RESULT_DECL).
void TickThunk(UObject* context, void* stack, void* result) {
    if (!core::SkipTick(g_origIsVm.load(std::memory_order_relaxed), g_fixesActive.load(std::memory_order_relaxed),
                        g_skipEnabled.load(std::memory_order_relaxed)))
        if (NativeFn orig = g_orig.load(std::memory_order_acquire)) orig(context, stack, result);
    g_lastTickMs.store(GetTickCount64(), std::memory_order_relaxed);
    OnGameTick(context);
}

// The ReceiveTick this mod swapped, and its object array slot.
std::atomic<UFunction*> g_hookedFn{nullptr};
std::atomic<int32_t> g_hookedIndex{-1};

// Consult reflection once per installation, without following property pointers embedded in bytecode.
core::TickCopy TickLayout(UClass* cls, UFunction* fn) {
    UFunction* graph = FindFunctionNow(cls, "ExecuteUbergraph_BP_HalfSwordGameMode");
    if (!graph || OuterOf(reinterpret_cast<UObject*>(graph)) != reinterpret_cast<UObject*>(cls)) return {};
    const auto params = Params(fn);
    if (params.size() != 1 || PropertyName(params[0]) != "DeltaSeconds") return {};
    FProperty* slot = FindPropertyNow(graph, "K2Node_Event_DeltaSeconds");
    const auto scalar = [](const FProperty* p) {
        return p && PropertyType(p) == "FloatProperty" && PropertySize(p) == 4 && PropertyArrayDim(p) == 1;
    };
    constexpr uint64_t outOrReturn = 0x100 | 0x400, param = 0x80;
    if (!scalar(slot) || !scalar(params[0]) || (PropertyFlags(slot) & (param | outOrReturn)) ||
        (PropertyFlags(params[0]) & outOrReturn)) return {};
    int32_t n = 0;
    const auto* b = ScriptBytes(graph, &n);
    return {reinterpret_cast<uintptr_t>(slot), reinterpret_cast<uintptr_t>(params[0]), b, n};
}

// Worker thread, only while no tick has arrived for 2 s (startup, a level change that loaded the class again).
void TryInstall() {
    // Still in place (a loading screen or a long stall, not a new class): nothing to do, and no walk over every object
    // while the game thread may be loading or collecting garbage. This narrows that race; the walk below still runs
    // from this thread when the class really was loaded again.
    if (UFunction* fn = g_hookedFn.load(std::memory_order_acquire)) {
        const int32_t idx = g_hookedIndex.load(std::memory_order_relaxed);
        if (ObjectAt(idx) == reinterpret_cast<UObject*>(fn) && FunctionNative(fn) == reinterpret_cast<void*>(&TickThunk)) return;
    }
    UClass* cls = FindClass(kGameModeClass);
    if (!cls) return;
    UFunction* fn = FindFunctionNow(cls, "ReceiveTick");
    // The class's own override, not AActor::ReceiveTick (shared by every actor).
    if (!fn || OuterOf(reinterpret_cast<UObject*>(fn)) != reinterpret_cast<UObject*>(cls)) return;
    void* cur = FunctionNative(fn);
    if (cur == reinterpret_cast<void*>(&TickThunk) || !cur) return;
    NativeFn prev = g_orig.load();
    if (prev && reinterpret_cast<void*>(prev) != cur)
        HSP_LOG("tick: ReceiveTick's Func changed (%p, was %p): another mod swapped it; chaining to the new one", cur, reinterpret_cast<void*>(prev));
    const bool vm = IsScriptFunction(fn);
    int32_t scriptSize = 0;
    const uint8_t* script = vm ? ScriptBytes(fn, &scriptSize) : nullptr;
    const bool empty = vm && !EventGraphFunction(fn) && core::BodyOnlyStoresParams(script, scriptSize, TickLayout(cls, fn));
    if (vm && !empty)
        HSP_LOG("tick: %s.ReceiveTick could not be verified as empty (%d bytes), running its Blueprint",
                kGameModeClass, int(scriptSize));
    g_origIsVm.store(empty, std::memory_order_relaxed);
    g_orig.store(reinterpret_cast<NativeFn>(cur), std::memory_order_release);
    SetFunctionNative(fn, reinterpret_cast<void*>(&TickThunk));
    g_hookedIndex.store(ObjectIndex(reinterpret_cast<UObject*>(fn)), std::memory_order_relaxed);
    g_hookedFn.store(fn, std::memory_order_release);
    HSP_LOG("tick: on %s.ReceiveTick (Func was %s)%s", kGameModeClass, vm ? "the script VM" : "another mod's",
            core::SkipTick(empty, g_fixesActive.load(), g_skipEnabled.load()) ? ", skipping its empty Blueprint body" : "");
    // If this is set, ProcessEvent may call the ubergraph directly and the swap above never runs: no perf lines follow.
    UFunction* graph = EventGraphFunction(fn);
    HSP_LOG("tick: ReceiveTick EventGraphFunction %s (offset %d)", graph ? ObjectName(reinterpret_cast<UObject*>(graph)).c_str() : "none",
            EventGraphCallOffset(fn));
}
}  // namespace

DWORD WINAPI ModMain(void*) {
    LogInit();
    HSP_LOG("Half Sword Performance Mod %s", HSP_VERSION);
    g_settings = LoadSettings();
    g_skipEnabled.store(g_settings.skipEmptyGameModeTick, std::memory_order_relaxed);
    if (!g_settings.enabled) { HSP_LOG("disabled in HSPerf.ini"); return 0; }
    if (!Init(g_settings.forceUnknownBuild)) { HSP_LOG("engine: not a supported game build; the mod stays off"); return 0; }
    // Wait for the function, not just the class: a native class exists a moment before its functions are linked to it
    // (seen under Proton, where the mod's thread gets here sooner). FindFunctionNow, not FindFunction: the cached lookup
    // remembers "not there", so a first look before the functions were linked made every later one fail too.
    for (int i = 0;; ++i) {
        UObject* math = FindObject("KismetMathLibrary", "Class");
        if (math && FindFunctionNow(reinterpret_cast<UClass*>(math), "Add_IntInt")) {
            FlushReflectionCache();   // nothing looked up while the classes were half linked is kept
            if (i) HSP_LOG("engine: Kismet functions ready after %.1f s", i * 0.5);
            break;
        }
        if (i > 600) { HSP_LOG("engine: Kismet functions never loaded (class %s); the mod stays off", math ? "found" : "missing"); return 0; }
        Sleep(500);
    }
    if (!SelfTest()) { HSP_LOG("engine: self test failed; the mod stays off"); return 0; }
    g_armor = std::make_unique<ArmorFixes>(g_settings);
    g_weapons = std::make_unique<WeaponFixes>(g_settings);
    g_corpses = std::make_unique<CorpseFixes>(g_settings);
    g_blood = std::make_unique<BloodFixes>(g_settings);
    g_physics = std::make_unique<PhysicsFixes>(g_settings);
    g_render = std::make_unique<RenderFixes>(g_settings);
    g_joints = std::make_unique<ConstraintFixes>(g_settings);
    g_frameEnd.Find();   // the .text scan here, not on the game thread's first tick
    for (int i = 0;; ++i) {
        if (i % 4 == 0 && GetTickCount64() - g_lastTickMs.load(std::memory_order_relaxed) > 2000) TryInstall();
        core::CpuRequest request;
        {
            std::lock_guard<std::mutex> lock(g_threadsMu);
            request = std::exchange(g_threadsAsk, core::CpuRequest{});
        }
        if (request.id) {
            const std::string line = g_threads.Line(request, NowMs());
            if (!line.empty()) HSP_LOG("%s", line.c_str());
        }
        Sleep(250);
    }
}

}  // namespace hsp
