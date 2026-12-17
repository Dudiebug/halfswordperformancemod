// Run the production scan policies for 60 seconds of 250 ms passes. Count work, independent of wall-clock speed.
#include "core/armor_policy.h"
#include "core/render_scan.h"
#include <cassert>
#include <cstdio>

int main() {
    constexpr int passes = 60 * 4;
    for (int fighters : {2, 8, 16}) {
        int lastUro = -4, lastDecal = -1, armor = 0, decals = 0;
        hsp::core::render_scan::EmptyScanBackoff backoff;
        for (int pass = 0; pass < passes; ++pass) {
            if (hsp::core::UroScanDue(true, pass == 0, pass > 0, pass, 0, lastUro)) {
                lastUro = pass;
                armor += fighters;
            }
            if (backoff.Due(pass == 0)) {
                lastDecal = pass;
                decals += fighters;
                backoff.Result(0);
            }
            assert(pass - lastUro < 4 && pass - lastDecal < 8);
        }
        assert(armor == fighters * 60);
        assert(decals >= fighters * 30 && decals <= fighters * 40);
        std::printf("%d stable fighters, baseline per scan type %d, skeletal %d, empty decals %d\n",
                    fighters, passes * fighters, armor, decals);
    }
}
