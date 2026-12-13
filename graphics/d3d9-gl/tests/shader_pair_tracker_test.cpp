#include "../shader_pair_tracker.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cstdio>

using namespace d3d9_gl;

int main() {
    ShaderPairTracker<3> tracker;
    assert(tracker.observe(0, 7) == PairObservation::skip);
    assert(tracker.observe(7, 0) == PairObservation::skip);
    assert(tracker.size() == 0);
    assert(tracker.observe(1, 2) == PairObservation::first);
    assert(tracker.observe(1, 2) == PairObservation::skip);
    assert(tracker.observe(2, 1) == PairObservation::first);
    assert(tracker.observe(1, 2) == PairObservation::skip);
    assert(tracker.observe(UINT32_MAX, UINT32_MAX) == PairObservation::first);
    assert(tracker.observe(3, 4) == PairObservation::limit_reached);
    assert(tracker.observe(3, 4) == PairObservation::skip);
    assert(tracker.observe(4, 3) == PairObservation::skip);
    assert(tracker.observe(2, 1) == PairObservation::skip);
    assert(tracker.size() == 3);
    tracker.reset();
    assert(tracker.size() == 0);
    assert(tracker.observe(1, 2) == PairObservation::first);

    ShaderPairTracker<> full;
    for (uint32_t i = 1; i <= 1024; ++i)
        assert(full.observe(i, 1) == PairObservation::first);
    for (uint32_t i = 1024; i > 0; --i)
        assert(full.observe(i, 1) == PairObservation::skip);
    assert(full.observe(1025, 1) == PairObservation::limit_reached);
    assert(full.observe(1026, 1) == PairObservation::skip);
    assert(full.size() == 1024);
    std::puts("bounded shader pair observations PASS");
}
