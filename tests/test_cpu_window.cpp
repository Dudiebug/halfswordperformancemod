#include "core/cpu_window.h"
#include <cstdio>
#ifdef _WIN32
#include "../src/threads.cpp"
#endif

int main() {
    using namespace hsp::core;
    int failed = 0;
    CpuWindow clock;
    auto sample = [&](CpuRequest r, double actual, double expected) {
        const double elapsed = clock.Advance(r, actual);
        if (elapsed != expected || clock.last.id != r.id || clock.last.active != r.active || clock.last.frameMs != r.frameMs) {
            std::printf("window %llu: %.0f ms, expected %.0f ms\n", (unsigned long long)r.id, elapsed, expected);
            ++failed;
        }
    };
    sample({1, 100, 0, 5, true}, 160, 0);
    sample({2, 1100, 40, 5, true}, 1180, 1020);
    sample({3, 1200, 0, 5, false}, 1240, 0); // settings changed
    sample({4, 2200, 5, 5, false}, 2290, 1050);
    sample({6, 4200, 35, 5, false}, 4250, 0); // worker missed request 5
    sample({7, 5200, 7, 5, true}, 5210, 0);
    sample({8, 6200, 7, 7, true}, 6210, 0); // new game thread
    sample({9, 7200, 22, 7, true}, 7300, 1090);
    sample({10, 8200, 25, 7, true}, 7299, 0); // bad sample time
#ifdef _WIN32
    // Exercise the actual thread sampler, including a reset between two windows with different costs.
    hsp::ThreadTimes worker;
    const uint32_t tid = GetCurrentThreadId();
    if (!worker.Line({1, 100, 0, tid, true}, 120).empty()) ++failed;
    const auto slow = worker.Line({2, 1100, 40, tid, true}, 1150);
    if (slow.find("window 2 fixes on") == std::string::npos || slow.find("avg 40.0 ms") == std::string::npos) ++failed;
    if (!worker.Line({3, 1200, 0, tid, false}, 1240).empty()) ++failed;
    const auto fast = worker.Line({4, 2200, 5, tid, false}, 2290);
    if (fast.find("window 4 fixes OFF") == std::string::npos || fast.find("avg 5.0 ms") == std::string::npos) ++failed;
    if (!worker.Line({6, 4200, 35, tid, false}, 4250).empty()) ++failed;
#endif
    if (!failed) std::puts("cpu windows: ok");
    return failed ? 1 : 0;
}
