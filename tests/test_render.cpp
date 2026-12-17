// Focused tests for the render scan policies. Run with: tests/run_tests.sh.
#include "core/render_scan.h"
#include <cstdint>
#include <cstdio>
#include <vector>

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)

using hsp::core::render_scan::EmptyScanBackoff;
using Identity = hsp::core::render_scan::Identity<uintptr_t, uintptr_t>;

static void TestEmptyBackoff() {
    EmptyScanBackoff policy;
    int scans = 0, skips = 0, last = 0;
    for (int pass = 0; pass < 64; ++pass) {
        if (policy.Due()) {
            last = pass;
            ++scans;
            policy.Result(0);
        } else {
            CHECK(pass - last < 8);
            ++skips;
        }
    }
    CHECK(scans < 64);
    CHECK(skips > 0);
    CHECK(policy.skipPasses() <= EmptyScanBackoff::kMaxSkipPasses);

    // A new fighter or travel event bypasses the empty-level delay.
    CHECK(policy.Due(true));
    CHECK(policy.skipPasses() == 0);
    policy.Result(1);
    CHECK(policy.Due());
    CHECK(policy.emptyScans() == 0);
}

static void TestMaterialIdentity() {
    const Identity invisible{0x10, 7, 0x20};
    const Identity same{0x10, 7, 0x20};
    const Identity swapped{0x11, 7, 0x20};
    const Identity reusedSlot{0x10, 8, 0x20};
    const Identity changedClass{0x10, 7, 0x21};
    CHECK(hsp::core::render_scan::SameIdentity(invisible, same));
    CHECK(!hsp::core::render_scan::SameIdentity(invisible, swapped));
    CHECK(!hsp::core::render_scan::SameIdentity(invisible, reusedSlot));
    CHECK(!hsp::core::render_scan::SameIdentity(invisible, changedClass));
}

int main() {
    TestEmptyBackoff();
    TestMaterialIdentity();
    using hsp::core::render_scan::ReuseClassification;
    CHECK(ReuseClassification(true, 9, 40));
    CHECK(!ReuseClassification(true, 9, 41));
    CHECK(!ReuseClassification(false, 9, 10));

    if (g_fail) {
        std::printf("test_render: %d failure(s)\n", g_fail);
        return 1;
    }
    std::printf("test_render: all passed\n");
    return 0;
}
