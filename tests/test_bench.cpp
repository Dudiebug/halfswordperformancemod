#include "../src/bench.cpp"
#include <cassert>
#include <cstdarg>
#include <cstdio>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace hsp {
static std::string logText;
void Log(const char* fmt, ...) {
    char line[4096];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    logText += line;
}

static std::map<std::string, int> state;
static std::vector<std::string> commands;
static std::set<std::string> refused;
static bool failNextRead = false, loseReadback = false;

bool ReadConsoleInt(const std::string& cvar, int& out) {
    if (failNextRead) { failNextRead = false; return false; }
    const auto it = state.find(cvar);
    if (it == state.end()) return false;
    out = it->second;
    return true;
}

bool GameCvarValue(const std::string& cvar, int& out) {
    if (cvar == "a.ParallelAnimEvaluation" || cvar == "a.ParallelBlendPhysics") {
        out = 0;
        return true;
    }
    return false;
}

}  // namespace hsp

static void Console(hsp::ue::UObject*, const char* command) {
    std::istringstream input(command);
    std::string cvar;
    int value = 0;
    input >> cvar >> value;
    hsp::commands.push_back(command);
    if (!hsp::refused.count(cvar)) hsp::state[cvar] = value;
    if (hsp::loseReadback) { hsp::loseReadback = false; hsp::failNextRead = true; }
}

static void Seed() {
    hsp::logText.clear();
    hsp::state = {
        {"p.Chaos.Solver.IslandGroups.MinBodiesPerWorker", 50},
        {"p.Chaos.Solver.IslandGroups.MinConstraintsPerWorker", 50},
        {"p.Chaos.Solver.IslandGroups.WorkerMultiplier", 0},
        {"TaskGraph.UseDynamicPrioritization", 0},
        {"a.ParallelAnimUpdate", 0},
        {"a.ParallelAnimEvaluation", 0},
        {"a.ParallelAnimInterpolation", 0},
        {"a.ParallelBlendPhysics", 0},
        {"tick.HiPriSkinnedMeshes", 0},
    };
    hsp::commands.clear();
    hsp::refused.clear();
}

static bool Wrote(const std::string& cvar) {
    for (const std::string& command : hsp::commands)
        if (command.rfind(cvar + " ", 0) == 0) return true;
    return false;
}

static void TestPrerequisitesGate() {
    Seed();
    hsp::Bench bench;
    bench.SetPolicy(true, false, false);
    const std::string started = bench.Toggle(nullptr, &Console);
    assert(bench.Running());
    assert(started.find("animation evaluation on worker threads (policy does not permit it)") != std::string::npos);
    assert(started.find("physics blending on worker threads (policy does not permit it)") != std::string::npos);

    double now = 1;
    for (; bench.Running() && now < 150000; now += 100) bench.Frame(nullptr, &Console, now, 10, 2);
    assert(!bench.Running());
    assert(!Wrote("a.ParallelAnimEvaluation"));
    assert(!Wrote("a.ParallelBlendPhysics"));
    assert(hsp::state["a.ParallelAnimEvaluation"] == 0);
    assert(hsp::state["a.ParallelBlendPhysics"] == 0);
}

static void StartFirstWindow(hsp::Bench& bench) {
    bench.SetPolicy(true, true, true);
    const std::string started = bench.Toggle(nullptr, &Console);
    assert(bench.Running());
    assert(started.find("bench: started") == 0);
    bench.Frame(nullptr, &Console, 1, 10, 2);
}

static void EndWindow(hsp::Bench& bench, double at) {
    // The production cadence requires ten settled samples. Keep the window length and settle time unchanged.
    for (double now = at - 2400; now <= at; now += 100) bench.Frame(nullptr, &Console, now, 10, 2);
    // The following frame starts the next half and performs its readback checks.
    bench.Frame(nullptr, &Console, at + 1, 10, 2);
}

static void TestUnrelatedEditDiscardsPair() {
    Seed();
    hsp::Bench bench;
    StartFirstWindow(bench);
    hsp::state["a.ParallelAnimUpdate"] = 7;
    EndWindow(bench, 3001);
    assert(!bench.Running());
    assert(hsp::state["a.ParallelAnimUpdate"] == 7);
}

static void TestStopRestoresOnlyOwnedValues() {
    Seed();
    hsp::Bench bench;
    StartFirstWindow(bench);
    EndWindow(bench, 3001);
    // The first variant changes both island thresholds. A user edit to one of them must survive stop.
    assert(hsp::state["p.Chaos.Solver.IslandGroups.MinBodiesPerWorker"] == 8);
    assert(hsp::state["p.Chaos.Solver.IslandGroups.MinConstraintsPerWorker"] == 8);
    hsp::state["p.Chaos.Solver.IslandGroups.MinBodiesPerWorker"] = 7;
    bench.Toggle(nullptr, &Console);
    assert(!bench.Running());
    assert(hsp::state["p.Chaos.Solver.IslandGroups.MinBodiesPerWorker"] == 7);
    assert(hsp::state["p.Chaos.Solver.IslandGroups.MinConstraintsPerWorker"] == 50);
}

static void TestRefusedWriteDiscardsWindow() {
    Seed();
    hsp::Bench bench;
    StartFirstWindow(bench);
    hsp::refused.insert("p.Chaos.Solver.IslandGroups.MinBodiesPerWorker");
    EndWindow(bench, 3001);
    assert(!bench.Running());
    assert(hsp::state["p.Chaos.Solver.IslandGroups.MinBodiesPerWorker"] == 50);
    assert(hsp::state["p.Chaos.Solver.IslandGroups.MinConstraintsPerWorker"] == 50);
    StartFirstWindow(bench);
    hsp::refused.clear();
    hsp::loseReadback = true;
    EndWindow(bench, 3001);
    assert(!bench.Running());
    assert(hsp::state["p.Chaos.Solver.IslandGroups.MinBodiesPerWorker"] == 50);
}

static void TestPolicyLossDoesNotRestoreUnsafeValue() {
    Seed();
    hsp::state["a.ParallelAnimEvaluation"] = 1;
    hsp::state["a.ParallelBlendPhysics"] = 1;
    hsp::Bench bench;
    StartFirstWindow(bench);

    // Round zero has the variant half second. Advance through the first five complete pairs, then start evaluation.
    double start = 1;
    for (int window = 0; window < 11; ++window) {
        EndWindow(bench, start + 3000);
        start += 3001;
    }
    assert(hsp::state["a.ParallelAnimEvaluation"] == 0);
    bench.SetPolicy(true, false, false);
    bench.Cancel(nullptr, &Console);
    assert(!bench.Running());
    assert(hsp::state["a.ParallelAnimEvaluation"] == 0);

    Seed();
    hsp::state["a.ParallelAnimEvaluation"] = 1;
    hsp::state["a.ParallelBlendPhysics"] = 1;
    hsp::Bench blendBench;
    StartFirstWindow(blendBench);
    start = 1;
    // The blend candidate is the eighth variant, so its variant half starts after fifteen windows.
    for (int window = 0; window < 15; ++window) {
        EndWindow(blendBench, start + 3000);
        start += 3001;
    }
    assert(hsp::state["a.ParallelBlendPhysics"] == 0);
    blendBench.SetPolicy(true, true, false);
    blendBench.Cancel(nullptr, &Console);
    assert(!blendBench.Running());
    assert(hsp::state["a.ParallelBlendPhysics"] == 0);
}

static void TestEditedLastWindow() {
    Seed();
    hsp::state = {{"a.ParallelAnimEvaluation", 0}, {"a.ParallelBlendPhysics", 0}};
    hsp::Bench bench;
    bench.SetPolicy(true, true, false);
    bench.Toggle(nullptr, &Console);
    bench.Frame(nullptr, &Console, 1, 10, 2);
    for (int i = 1; i <= 3; ++i) EndWindow(bench, i * 3001);
    assert(bench.Running() && Wrote("a.ParallelAnimEvaluation") && !Wrote("a.ParallelBlendPhysics"));
    hsp::state["a.ParallelAnimEvaluation"] = 7;
    EndWindow(bench, 4 * 3001);
    assert(!bench.Running() && hsp::state["a.ParallelAnimEvaluation"] == 7);
    assert(hsp::logText.find("1 of 2 pairs") != std::string::npos);
}

static void TestUntouchedValuesSurviveStop() {
    Seed();
    hsp::state["a.ParallelBlendPhysics"] = 1;
    hsp::Bench bench;
    StartFirstWindow(bench);
    bench.SetPolicy(false, false, false);
    bench.Cancel(nullptr, &Console);
    assert(!Wrote("a.ParallelBlendPhysics"));
}

int main() {
    TestEditedLastWindow();
    TestUntouchedValuesSurviveStop();
    TestPrerequisitesGate();
    TestUnrelatedEditDiscardsPair();
    TestStopRestoresOnlyOwnedValues();
    TestRefusedWriteDiscardsWindow();
    TestPolicyLossDoesNotRestoreUnsafeValue();
    std::puts("bench policy, readback and ownership tests passed");
}
