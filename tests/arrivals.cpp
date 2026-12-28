#include "Measurements/DirectArrival.h"
#include <iostream>
#include <limits>

int main()
{
    using namespace xtc::measurements;
    int errors = 0;
    auto check = [&](bool ok, const char* why) {
        if (!ok) { ++errors; std::cerr << why << '\n'; }
    };
    std::vector<float> x(8192, .001f);
    check(!directArrival(x), "DC");
    for (int d : {0, 10, 64, 128, 4800})
    {
        auto ear = x;
        ear[d] += .075f;
        ear[d+587] += 1;
        const auto a = directArrival(ear);
        check(a && a->peak == d, "late reflection");
    }
    x[4786] = -.11f;
    x[4800] = .7f;
    x[5387] = 1;
    auto y = std::vector<float>(8192);
    y[4867] = .8f;
    const auto edge = directArrivalPair(x,y);
    check(edge && edge->rightMinusLeftSamples() == 67 && !edge->refined, "room ITD");
    y[4867] = 0; y[4868] = .8f;
    check(!directArrivalPair(x,y), "reject 68 samples");
    x.back() = std::numeric_limits<float>::quiet_NaN();
    check(!directArrival(x), "nonfinite");

    std::vector<float> shared(400);
    shared[280] = .01f;
    shared[300] = 1;
    const auto prefix = std::span<const float>(shared).first(290);
    const auto fullLeft = directArrivalPair(shared, prefix);
    const auto fullRight = directArrivalPair(prefix, shared);
    check(fullLeft && fullLeft->left.peak == 300 && fullLeft->right.peak == 280
          && fullRight && fullRight->left.peak == 280 && fullRight->right.peak == 300,
          "ear order with overlapping inputs");

    for (int lag = -8; lag <= 8; ++lag)
    {
        std::vector<float> a(240), b(240);
        a[50] = -.08f;
        for (int k = 0; k < 15; ++k)
        {
            a[85+k] = 1.f / (1+k);
            b[85+lag+k] = .75f / (1+k);
        }
        auto pair = directArrivalPair(a,b);
        auto reversed = directArrivalPair(b,a);
        check(pair && pair->refined && pair->rightMinusLeftSamples() == lag
              && reversed && reversed->rightMinusLeftSamples() == -lag, "early ripple");
    }
    std::vector<float> a(128), b(128);
    a[28] = -.08f; a[123] = 1; b[120] = 1;
    check(!directArrivalPair(a,b), "truncated candidate");
    a.resize(512); b.resize(512);
    check(!directArrivalPair(a,b), "no late search for room response");
    return errors ? 1 : 0;
}
