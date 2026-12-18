// SPDX-License-Identifier: Apache-2.0
#include "Objects/Mat21Input.h"
#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <vector>

using namespace sparc::objects;
using Bytes = std::vector<std::uint8_t>;
using Access = Mat21Input::Access;
using Status = Mat21Input::Status;

static void check(bool ok, const char* message)
{
    if (!ok) { std::cerr << message << '\n'; std::exit(1); }
}

static void put(Bytes& b, std::size_t i, unsigned v)
{
    b[i] = std::uint8_t(v >> 8);
    b[i+1] = std::uint8_t(v);
}

static unsigned checksum(const Bytes& b, std::size_t start, std::size_t end)
{
    unsigned reg = 0;
    for (auto i = start; i < end; ++i)
        for (unsigned mask = 128; mask; mask >>= 1)
        {
            bool change = bool(reg & 32768) != bool(b[i] & mask);
            reg = (reg * 2) & 65535;
            if (change) reg ^= 0x8005;
        }
    return reg;
}

enum class Scene { empty, bed, moving, badPosition, badPlane, badControl, idleWithSound, all };
static Bytes make(Scene scene)
{
    Bytes b{0xf8,0x72,0x4e,0x1f,0,22,0,0,7,158,0,9,132,1,1,2,133,128,17,4,129,4,
            120,0,7,3,40,151,243,133,0,0};
    for (unsigned half = 0; half < 2; ++half)
    {
        const auto start = b.size();
        b.insert(b.end(), {0,0,std::uint8_t(129+half),17,4,129,4,120,0});
        if (half && scene == Scene::badControl) b.back() = 1;
        b.insert(b.end(), {6,64,123,10,193,0,58,15,128,40,151,243,8,174,192,1,214,
                           31,55,205,243,124,223,55,205,243,124,223,55,205,243,124,223});
        auto bit = 8*b.size();
        b.resize(b.size()+93);
        for (unsigned slot = 0; slot < 20; ++slot)
        {
            std::array<unsigned,6> codes{31,31,32,4,3,31};
            if (slot == 19 && scene != Scene::all) codes = {31,31,32,4,0,0};
            if (scene == Scene::moving && !slot) codes = {half ? 62u : 0u,0,62,4,3,31};
            if (scene == Scene::moving && slot == 19) codes = {0,62,62,4,3,31};
            if (scene == Scene::badPosition && half && slot == 7) codes[0] = 63;
            for (auto v : codes)
                for (unsigned mask = 32; mask; mask >>= 1, ++bit)
                    if (v & mask) b[bit/8] |= std::uint8_t(128 >> (bit%8));
        }
        for (unsigned k = 0; k < 32; ++k)
        {
            b.push_back(k ? 195 : 133);
            if (k == 3) b.insert(b.end(), {131,65,64,242,11,47});
            else b.insert(b.end(), {131,65,67,194,8,47});
            if (scene == Scene::badPlane && half && k == 31) b.back() ^= 1;
            const auto pos = b.size();
            const unsigned n = k == 3 ? 120 : 480;
            b.resize(pos+2*n);
            if (!half && k == 0 && scene != Scene::empty) put(b,pos+2,512);
            if (scene == Scene::bed && k < 12)
            {
                put(b,pos,1024*(k+1));
                if (half) put(b,pos+2*n-2,32768);
            }
            if (scene == Scene::moving && (k == 12 || k == 31))
                for (unsigned i = 0; i < n; ++i) put(b,pos+2*i,k == 12 ? 16384 : 57344);
            if (scene == Scene::idleWithSound && k == 31 && half) put(b,pos+958,1);
            if (scene == Scene::all && k >= 12) put(b,pos,1024);
        }
        if (half) b.insert(b.end(), {195,197,194,197,192,197,196});
        else b.insert(b.end(), {195,197,193});
        if (b.size()%2) b.push_back(0);
        put(b,start,unsigned((b.size()-start-2)/2));
        const unsigned crc = checksum(b,start+(half ? 0 : 2),b.size());
        b.resize(b.size()+2);
        put(b,b.size()-2,crc);
    }
    put(b,6,unsigned(b.size()-8));
    Bytes header(b.begin()+10,b.begin()+30);
    header.insert(header.end(),b.begin()+32,b.begin()+34);
    put(b,30,checksum(header,0,header.size()));
    b.resize(Mat21Input::bytes);
    for (unsigned i = 0; i < b.size(); i += 2) std::swap(b[i],b[i+1]);
    return b;
}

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
    for (unsigned i : {30u,1000u,57000u})
    {
        Bytes damaged = moving;
        damaged[i] ^= 1;
        reject(damaged,Status::badChecksum);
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
