#include "core/scheduling.h"
#include <cassert>
#include <cstdio>

int main() {
    int bodies = 37, constraints = 61, reads = 0, writes = 0;
    hsp::ConsoleOverride a, b;
    bool refuse = false, readable = true;
    auto apply = [&](bool active, int target) {
        auto one = [&](hsp::ConsoleOverride& state, int& current) {
            state.Apply(active, target,
                [&](int& value) { ++reads; value = current; return readable; },
                [&](int value) { ++writes; if (!refuse) current = value; });
        };
        one(a, bodies);
        one(b, constraints);
    };
    apply(false, 8);
    assert(!writes);
    apply(true, 8);
    assert(bodies == 8 && constraints == 8);
    const int before = reads;
    for (int i = 0; i < 240; ++i) apply(true, 8);
    assert(reads == before && writes == 2);
    apply(true, 16);
    assert(bodies == 16 && constraints == 16);
    readable = false;
    apply(false, 16);
    assert(writes == 4);
    readable = true;
    refuse = true;
    apply(false, 16);
    assert(bodies == 16 && constraints == 16);
    refuse = false;
    apply(false, 16);
    assert(bodies == 37 && constraints == 61);
    apply(true, 8);
    bodies = 91;
    apply(false, 8);
    assert(bodies == 91 && constraints == 61);
    // Cancelling an unsafe benchmark can put a value back before the next normal physics pass.
    apply(true, 8);
    constraints = 61;
    apply(false, 8);
    apply(true, 8);
    assert(constraints == 8);
    // If only the readback was lost, a later off switch must still undo a successful write.
    hsp::ConsoleOverride lost;
    int value = 37;
    auto read = [&](int& out) { out = value; return readable; };
    auto write = [&](int v) { value = v; readable = false; };
    lost.Apply(true, 8, read, write);
    readable = true;
    lost.Apply(false, 8, read, write);
    assert(value == 37);
    std::puts("independent console overrides passed");
}
