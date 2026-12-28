// SPDX-License-Identifier: AGPL-3.0-only
#include "MatFixture.h"

int main()
{
    Mat21Input input;
    Mat21Input::Output out{};
    Mat21Input::Tail tail{};
    constexpr auto d = Mat21Input::delay;
    const auto silence = make(Scene::empty), fixed = make(Scene::bed), moving = make(Scene::moving);
    const auto play = [&](const Bytes& b) {
        check(input.render(b,Access::clear,out) == Status::ok,"valid period refused");
    };
    play(fixed);
    for (unsigned i = 0; i < 12; ++i)
        check(out[d][i] == float(i+1)/32 && out[d+480][i] == out[d][i],"lane or group delay");
    check(out[d-1][LFE] > 0 && out[d-1][LFE] == out[d+1][LFE],"LFE phase symmetry");
    play(silence);
    check(out[d-1][TBR] == -1 && out[d-4][LFE] == -1,"period boundary");
    play(fixed);
    input.finish(tail);
    check(tail[d-1][FL] == -1 && tail[d-4][LFE] == -1,"tail alignment");
    input.finish(tail);
    check(tail == Mat21Input::Tail{},"duplicate tail");

    play(moving);
    check(out[d][TFL] == .5f && out[d][TBL] == -.25f,"first and final slot");
    const auto& mid = out[d+480+239];
    check(std::abs(mid[TFL] - .35355339f) < 1e-6f && mid[TFL] == mid[TFR],"motion ramp");
    input.finish(tail);
    check(tail[d-1][TFR] == .5f && tail[d-1][TFL] == 0,"motion endpoint");
    play(make(Scene::all));
    check(out[d][C] == .625f && out[d][LFE] == 0,"twenty centered objects");

    const auto reject = [&](const Bytes& b, Status expected, Access access = Access::clear) {
        play(fixed);
        check(input.render(b,access,out) == expected,"wrong rejection");
        check(out == Mat21Input::Output{},"partial output");
        play(silence);
        check(out == Mat21Input::Output{},"stale audio after rejection");
    };
    reject(moving,Status::denied,Access::unknown);
    reject(moving,Status::denied,Access::protectedContent);
    for (Scene s : {Scene::badPosition,Scene::badPlane,Scene::badControl,Scene::idleWithSound})
        reject(make(s),Status::unsupported);
    unsigned calls = 0;
    const auto count = [&](auto&&...) { ++calls; };
    check(Mat21Input::inspectPeriod(moving,Access::clear,count) == Status::ok
          && calls == Mat21Input::frames, "valid period inspection");
    for (unsigned i : {30u,1000u,57000u})
    {
        Bytes damaged = moving;
        damaged[i] ^= 1;
        reject(damaged,Status::badChecksum);
        calls = 0;
        check(Mat21Input::inspectPeriod(damaged,Access::clear,count) == Status::badChecksum
              && calls == 0, "damaged period reached consumer");
    }
    Bytes bad = moving;
    bad.back() = 1;
    reject(bad,Status::badPeriod);
    bad.pop_back();
    reject(bad,Status::badPeriod);
    bad = fixed;
    bad[6] = bad[7] = 255;
    reject(bad,Status::badPeriod);
    bad = fixed;
    const unsigned second = 36 + 2 * (bad[32] + 256u * bad[33]);
    bad[second] = bad[second+1] = 255;
    reject(bad,Status::badPeriod);
}
