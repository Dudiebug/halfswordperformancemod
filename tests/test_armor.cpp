#include "core/armor_policy.h"
#include <cstdio>

using hsp::core::ArmorCanTouch;
using hsp::core::ArmorPaintOverrideWanted;
using hsp::core::ArmorQuery;
using hsp::core::UroScanDue;
using hsp::core::ValidArmorArray;

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

// A detached last piece must survive a busy paint queue, then release exactly once when the queue becomes idle.
static void TestLastPiecePaintLifecycle() {
    bool owned = true;
    int releases = 0;
    const auto pass = [&](ArmorQuery paint, bool painted) {
        if (owned && ArmorCanTouch(ArmorQuery::Idle, paint, painted)) {
            owned = false;
            ++releases;
        }
    };
    pass(ArmorQuery::Busy, true);
    CHECK(owned && releases == 0);
    pass(ArmorQuery::Idle, false);
    CHECK(!owned && releases == 1);
    pass(ArmorQuery::Idle, false);
    CHECK(!owned && releases == 1);
}

static void TestUnknownAndBusyAreConservative() {
    CHECK(!ArmorCanTouch(ArmorQuery::Unknown, ArmorQuery::Idle, false));
    CHECK(!ArmorCanTouch(ArmorQuery::Idle, ArmorQuery::Unknown, false));
    CHECK(!ArmorCanTouch(ArmorQuery::Busy, ArmorQuery::Idle, false));
    CHECK(!ArmorCanTouch(ArmorQuery::Idle, ArmorQuery::Busy, true));
    CHECK(ArmorCanTouch(ArmorQuery::Idle, ArmorQuery::Busy, false));
}

static void TestVertexPaintOverrideScope() {
    CHECK(ArmorPaintOverrideWanted(true, false));
    CHECK(!ArmorPaintOverrideWanted(true, true));
    CHECK(!ArmorPaintOverrideWanted(false, false));
}

static void TestUroCadenceAndInvalidation() {
    CHECK(UroScanDue(true, true, true, 8, 99, 8));       // body/equipment/level changed
    CHECK(UroScanDue(true, false, false, 1, 0, -4));     // first observation
    CHECK(!UroScanDue(true, false, true, 3, 0, 0));      // 750 ms is still stable
    CHECK(UroScanDue(true, false, true, 4, 0, 0));       // one second fallback
    CHECK(!UroScanDue(true, false, false, 2, 6, 0));     // failed query waits for retry
    CHECK(UroScanDue(true, false, false, 6, 6, 0));
    CHECK(!UroScanDue(false, true, false, 8, 0, 0));     // no restoration-triggered scan
}

static void TestArrayHeaderValidation() {
    CHECK(ValidArmorArray(0, 0, false, 256));
    CHECK(ValidArmorArray(2, 4, true, 256));
    CHECK(!ValidArmorArray(2, 1, true, 256));
    CHECK(!ValidArmorArray(1, -1, true, 256));
    CHECK(!ValidArmorArray(1, 1, false, 256));
    CHECK(!ValidArmorArray(257, 257, true, 256));
    CHECK(!ValidArmorArray(4097, 4097, true, 4096));
}

static void TestRestoreAfterDrop() {
    hsp::core::ArmorOverrides rec;
    int detach = 0, shadow = 0, rt = 0, bounds = 0;
    auto drop = [&] {
        return rec.Restore([&] { ++detach; return true; }, [&](float s) { ++bounds; return s == 12.f; },
                           [&] { return ++shadow > 1; }, [&] { ++rt; return true; });
    };
    rec.rtOff = true; // shadow was already off and this piece never followed a leader
    CHECK(drop() && !shadow && !detach && !bounds && rt == 1);
    rec.leader = rec.shadowOff = rec.rtOff = true;
    rec.scale = 12.f;
    CHECK(!drop() && rec.shadowOff && !rec.rtOff && !rec.leader && !rec.scale);
    CHECK(drop() && !rec.Owned() && shadow == 2 && detach == 1 && bounds == 1 && rt == 2);
    CHECK(drop() && shadow == 2);
}

int main() {
    TestRestoreAfterDrop();
    TestLastPiecePaintLifecycle();
    TestUnknownAndBusyAreConservative();
    TestVertexPaintOverrideScope();
    TestUroCadenceAndInvalidation();
    TestArrayHeaderValidation();
    if (failures) return 1;
    std::puts("armor policy tests passed");
    return 0;
}
