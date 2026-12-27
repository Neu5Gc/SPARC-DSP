#include "Spatialization/HeadphoneHpTfProcessor.h"
#include "RealtimeTestSupport.h"
int main()
{

    using Hp = xtc::spatial::HeadphoneHpTfProcessor;
    Hp p;
    Hp::Profile a{};
    for (auto &section : a.sos)
        section[0][0] = section[0][1] = 1.;
    a.taps[0][0] = a.taps[0][1] = 1.;
    auto b = a;
    b.taps[0][0] = .5;
    b.taps[0][1] = .75;
    double samples[800];
    std::fill_n(samples, 800, 1.);
    watching = true;
    p.prepare(a);
    CHECK(p.setConfig(b));
    p.process(samples, samples, 383);
    CHECK(!p.setConfig(a));
    p.process(samples + 766, samples + 766, 17);
    for (int i = 0; i < 400; ++i)
    {
        double t = std::min(i / 383., 1.), mix = t * t * (3 - 2 * t);
        CHECK(std::abs(samples[2 * i] - (1 - .5 * mix)) < 1e-12);
        CHECK(std::abs(samples[2 * i + 1] - (1 - .25 * mix)) < 1e-12);
    }
    CHECK(p.setConfig(a));
    p.reset();
    a.sos[0][3][0] = -.5;
    a.taps[79][0] = .25;
    p.prepare(a);
    double impulse[320]{1.};
    p.process(impulse, impulse, 160);
    CHECK(impulse[2] == .5 && impulse[158] == .25 && impulse[160] == .125 && impulse[159] == 0.);
    watching = false;
    CHECK(allocations.load() == 0);
    std::puts("PASS new=0");
}
