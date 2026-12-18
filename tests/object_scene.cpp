#include "Objects/ObjectScene.h"
#include <cstdlib>
#include <iostream>
#include <limits>

using namespace sparc::objects;

static void check(bool ok, const char* what)
{
    if (!ok) { std::cerr << what << '\n'; std::exit(1); }
}
int main()
{
    for (int x = 0; x <= 10; ++x)
        for (int y = 0; y <= 10; ++y)
            for (int z = 0; z <= 10; ++z)
            {
                auto g = gains({x / 10.f, y / 10.f, z / 10.f});
                float power = 0;
                for (auto v : g) power += v * v;
                check(std::abs(power - 1) < 1e-5f && g[LFE] == 0, "power or LFE");
            }
    check(gains({0,.5f,0})[SL] > .999f && gains({1,.5f,0})[SR] > .999f, "sides");
    check(gains({.5f,0,0})[C] == 1 && gains({.5f,1,0})[BL] > .707f, "front/back");
    check(gains({1,1,1})[TBR] == 1 && gains({0,0,1})[TFL] == 1, "height");
    auto prior = gains({0,.5f,0});
    for (int i = 1; i <= 480; ++i)
    {
        const auto now = gains({i / 480.f,.5f,0});
        for (unsigned c = 0; c < now.size(); ++c)
            check(std::abs(now[c] - prior[c]) < .04f, "discontinuous centre crossing");
        prior = now;
    }
    Motion m;
    Positions p{}, q{};
    p[19] = {0,0,0};
    check(!m.begin(1u<<20,p,1) && !m.begin(1,p,0), "bounds");
    check(m.begin(1u<<19,p,1) && m.next(q) && q[19] == p[19], "first position");
    p[19] = {1,1,1};
    check(m.begin(1u<<19,p,480) && !m.begin(0,p,1), "interval overlap");
    for (unsigned i = 1; i <= 480; ++i)
        check(m.next(q) && std::abs(q[19].right - i / 480.f) < 1e-6f
              && q[19].back == q[19].right && q[19].height == q[19].right, "motion");
    check(!m.next(q) && m.begin(0,p,1) && m.next(q) && q[19] == Point{}, "inactive");
    p[19] = {0,0,1};
    check(m.begin(1u<<19,p,2) && m.next(q) && q[19] == p[19], "slot reuse");
    m.reset();
    check(!m.next(q) && !m.activeMask(), "reset");
    Renderer r;
    Samples s{};
    Bed b{};
    b[LFE] = .125f;
    p.fill({.5f,0,0});
    s.fill(.0625f);
    check(r.begin(0xfffff,p,1) && r.mix(s,b) && b[C] == 1.25f && b[LFE] == .125f, "20 objects");
    const auto old = b;
    p[0].right = std::numeric_limits<float>::quiet_NaN();
    check(!r.begin(1,p,1) && r.begin(1u<<19,p,1), "active finite check");
    s[19] = p[0].right;
    check(!r.mix(s,b) && b == old, "bad sample consumed");
    s[19] = -.25f;
    check(r.mix(s,b) && b[C] == 1 && !r.mix(s,b), "retry and exhaustion");
    r.reset();
    check(!r.mix(s,b), "stale input");
    p[0] = p[19];
    s[0] = b[C] = std::numeric_limits<float>::max();
    check(r.begin(1,p,1) && !r.mix(s,b), "overflow");
    b[C] = 0;
    check(r.mix(s,b) && b[C] == s[0], "overflow advanced or damaged the block");
}
