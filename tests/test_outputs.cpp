#include "core/owned_outputs.h"
#include <cassert>
#include <cstdio>

struct Owner {
    bool valid = true, ran = false;
    int outstanding = 0;
    void Release() {
        if (valid && ran) {
            assert(outstanding == 1);
            --outstanding;
            ran = false;
        }
    }
};

static void Invoke(const std::shared_ptr<Owner>& state, bool success) {
    hsp::core::OwnedOutputs outputs(state);
    if (!success) return;
    ++state->outstanding;
    state->ran = true;
}

int main() {
    auto state = std::make_shared<Owner>();
    for (int i = 0; i < 1000; ++i) {
        Invoke(state, i % 3 != 0);
        assert(!state->outstanding);
        state->valid = false;
        state = std::make_shared<Owner>();
    }
    {
        hsp::core::OwnedOutputs scope(state);
        state->ran = true;
        ++state->outstanding;
        auto moved = std::move(state);
        moved->Release();  // replacing a live call ends its old output lifetime once
        assert(!moved->outstanding);
        moved->valid = false;
    }
    std::puts("test_outputs: all passed");
}
