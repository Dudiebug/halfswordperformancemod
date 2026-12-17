// Tests for the shared corpse sleeping membership policy. Run with --benchmark
// to print the crossover measurements used for its index threshold.
#include "core/corpse_membership.h"
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

using hsp::core::CorpseIdentity;
using hsp::core::CorpseMembership;
using hsp::ue::UClass;
using hsp::ue::UObject;

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)

static UObject* Object(std::uintptr_t n) { return reinterpret_cast<UObject*>(n); }
static UClass* Class(std::uintptr_t n) { return reinterpret_cast<UClass*>(n); }

static CorpseIdentity Key(int32_t index) {
    return {Object(0x1000u + static_cast<std::uintptr_t>(index) * 0x10u), index, Class(0x8000u + (index % 3) * 0x10u)};
}

static CorpseIdentity Identity(const CorpseIdentity& value) { return value; }

static void TestSmallUsesLinearPath() {
    CorpseMembership m;
    std::vector<CorpseIdentity> keys;
    for (int32_t i = 0; i < 4; ++i) keys.push_back(Key(i));
    m.Rebuild(keys.begin(), keys.end(), Identity);
    CHECK(!m.UsesIndex());
    CHECK(m.IndexCapacity() == 0);
    CHECK(!m.Contains(keys[0]));       // the caller performs its flat scan here
    CHECK(m.IndexCapacity() == 0);     // no index allocation for a small fight
}

static void TestSortedIdentityAndTransitions() {
    CorpseMembership m;
    std::vector<CorpseIdentity> keys;
    for (int32_t i = 0; i < static_cast<int32_t>(CorpseMembership::kIndexThreshold); ++i) keys.push_back(Key(i));
    m.Rebuild(keys.begin(), keys.end(), Identity);
    CHECK(m.UsesIndex());
    CHECK(m.IndexCapacity() >= CorpseMembership::kIndexThreshold);
    CHECK(m.Contains(keys.front()) && m.Contains(keys.back()));

    const CorpseIdentity wrongSlot{keys.front().object, keys.front().index + 1, keys.front().cls};
    const CorpseIdentity wrongClass{keys.front().object, keys.front().index, Class(0xA000)};
    const CorpseIdentity wrongObject{Object(0xDEAD), keys.front().index, keys.front().cls};
    CHECK(!m.Contains(wrongSlot));
    CHECK(!m.Contains(wrongClass));
    CHECK(!m.Contains(wrongObject));

    const CorpseIdentity added = Key(99);
    m.Add(added);
    CHECK(m.Contains(added));
    m.Rebuild(keys.begin(), keys.end(), Identity);
    CHECK(!m.Contains(added));

    const std::size_t retained = m.IndexCapacity();
    m.Clear();
    CHECK(!m.UsesIndex() && m.IndexCapacity() == retained);
}

static std::uint64_t LinearPass(const std::vector<CorpseIdentity>& keys) {
    std::uint64_t found = 0;
    for (const CorpseIdentity& needle : keys) {
        for (const CorpseIdentity& key : keys) {
            if (key == needle) {
                ++found;
                break;
            }
        }
    }
    return found;
}

static std::uint64_t SortedPass(const CorpseMembership& index, const std::vector<CorpseIdentity>& queries) {
    std::uint64_t found = 0;
    for (const CorpseIdentity& needle : queries) found += index.Contains(needle);
    return found;
}

template <class Fn>
static double Micros(Fn&& fn, int passes, std::uint64_t& result) {
    const auto start = std::chrono::steady_clock::now();
    std::uint64_t total = 0;
    for (int i = 0; i < passes; ++i) total += fn();
    result += total;
    const auto elapsed = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start);
    return elapsed.count() / passes;
}

static void Benchmark() {
    std::printf("corpse membership benchmark (microseconds per pass, success-only queries)\n");
    std::printf("count  linear  sorted/reused  sorted/rebuilt\n");
    std::uint64_t sink = 0;
    for (const int count : {2, 4, 8, 12, 16, 24, 32, 64, 128}) {
        std::vector<CorpseIdentity> keys;
        for (int i = 0; i < count; ++i) keys.push_back(Key(i));
        CorpseMembership index;
        index.Rebuild(keys.begin(), keys.end(), Identity);
        const int passes = count < 16 ? 200000 : 100000;
        const double linear = Micros([&] { return LinearPass(keys); }, passes, sink);
        if (!index.UsesIndex()) {
            std::printf("%5d  %7.3f      linear path\n", count, linear);
            continue;
        }
        const double reused = Micros([&] { return SortedPass(index, keys); }, passes, sink);
        const double rebuilt = Micros([&] {
            index.Rebuild(keys.begin(), keys.end(), Identity);
            return SortedPass(index, keys);
        }, passes, sink);
        std::printf("%5d  %7.3f  %13.3f  %14.3f\n", count, linear, reused, rebuilt);
    }
    std::printf("benchmark checksum: %llu\n", static_cast<unsigned long long>(sink));
}

int main(int argc, char** argv) {
    TestSmallUsesLinearPath();
    TestSortedIdentityAndTransitions();
    if (argc > 1 && std::string(argv[1]) == "--benchmark") Benchmark();
    return g_fail;
}
