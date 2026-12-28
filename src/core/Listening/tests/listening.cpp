#include "Listening/Listening.h"
#include "Listening/PreparedSwitch.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <limits>
#include <numbers>
#include <stdexcept>

using namespace sparc::listening;

namespace
{
void expect(bool value, const char* message)
{
    if (!value) throw std::runtime_error(message);
}

template<class Fn> void reject(Fn fn)
{
    try { fn(); }
    catch (const std::invalid_argument&) { return; }
    throw std::runtime_error("Accepted invalid request");
}

double rms(const Signal& x)
{
    double sum = 0;
    for (auto sample : x) sum += double(sample)*sample;
    return std::sqrt(sum / x.size());
}

void near(double real, double expected)
{
    expect(std::abs(real - expected) < 1e-5, "Unexpected gain, sample or channel");
}

Audio directPair(const Audio& in, const Audio& h)
{
    Audio out(2, Signal(in[0].size() + h[0].size() - 1));
    for (std::size_t c = 0; c < in.size(); ++c)
        for (int ear = 0; ear < 2; ++ear)
            for (std::size_t i = 0; i < in[c].size(); ++i)
                for (std::size_t j = 0; j < h[2*c+ear].size(); ++j)
                    out[ear][i+j] += in[c][i]*h[2*c+ear][j];
    return out;
}

void compare(const Audio& a, const Audio& b)
{
    expect(a.size() == b.size(), "Wrong output layout");
    for (std::size_t k = 0; k < a.size(); ++k)
    {
        expect(a[k].size() == b[k].size(), "Wrong convolution tail");
        for (std::size_t i = 0; i < a[k].size(); ++i) near(a[k][i], b[k][i]);
    }
}

void switching()
{
    // Read back all four gains independently, plus a shared sample clock.
    std::array<Audio, 4> paths;
    for (std::size_t r = 0; r < paths.size(); ++r)
    {
        paths[r] = Audio(5, Signal(16));
        std::fill(paths[r][r].begin(), paths[r][r].end(), 1.f);
        for (int i = 0; i < 16; ++i) paths[r][4][i] = float(i) / 16;
    }
    Audio out(5, Signal(6, -1.f));
    PreparedSwitch mixer;
    expect(!mixer.process(paths,out,0,1), "Unprepared switch accepted audio");
    expect(!mixer.prepare(0,5,6,4) && !mixer.prepare(5,5,6,4)
           && !mixer.prepare(4,0,6,4) && !mixer.prepare(4,17,6,4)
           && !mixer.prepare(4,5,0,4) && !mixer.prepare(4,5,6,0)
           && !mixer.prepare(4,5,6,4,4), "Invalid switch configuration");
    expect(mixer.prepare(4,5,6,4,2), "Prepare failed");
    expect(mixer.process(paths,out,2,1,1) && out[2][0] == 1 && out[4][0] == .0625f,
           "Initial route or offset changed");
    expect(mixer.process(paths,out,3,2,2) && out[2][0] == .75f && out[3][0] == .25f
           && out[2][1] == .5f && out[3][1] == .5f && out[3][2] == -1.f, "First fade");

    const auto before = out;
    expect(!mixer.prepare(4,5,6,0) && !mixer.process(paths,out,4,1)
           && !mixer.process(paths,out,0,0) && !mixer.process(paths,out,0,7)
           && !mixer.process(paths,out,0,2,15)
           && !mixer.process(paths,out,0,1,std::numeric_limits<std::size_t>::max())
           && !mixer.process(paths,paths[0],0,1)
           && !mixer.process(std::span(paths).first(3),out,0,1), "Bad block accepted");
    auto bad = paths;
    bad[0][4][5] = NAN;
    expect(!mixer.process(bad,out,1,2,4), "Inactive nonfinite route accepted");
    bad[0][4].resize(5);
    expect(!mixer.process(bad,out,1,2,4), "Short channel accepted");
    bad[0].pop_back();
    expect(!mixer.process(bad,out,1,2,4), "Wrong layout accepted");
    Audio shortOut(5,Signal(1));
    expect(!mixer.process(paths,shortOut,1,2) && out == before, "Rejection wrote output");

    expect(mixer.process(paths,out,1,1,4) && out[1][0] == .25f && out[2][0] == .375f
           && out[3][0] == .375f, "Retarget lost the previous blend");
    expect(mixer.process(paths,out,0,1,5) && out[0][0] == .25f && out[1][0] == .1875f
           && out[2][0] == .28125f && out[3][0] == .28125f, "Fourth route snapped");
    expect(mixer.process(paths,out,0,5,6) && out[0][0] == .5f, "Fade restarted at block edge");
    for (int i = 0; i < 5; ++i)
    {
        expect(out[4][i] == paths[0][4][6+i], "Time or common gain changed");
        if (i >= 2)
            for (int c = 0; c < 4; ++c)
                expect(out[c][i] == paths[0][c][6+i], "Endpoint or steady state changed");
    }
    expect(mixer.process(paths,out,1,1), "New fade failed");
    mixer.reset();
    expect(mixer.process(paths,out,2,1) && out[2][0] == 1.f, "Reset lost the initial route");
    expect(mixer.prepare(4,5,6,1) && mixer.process(paths,out,3,1) && out[3][0] == 1.f,
           "Single-frame endpoint");
    out.assign(5, Signal(6, -1.f));
    expect(mixer.process(paths,out,1,5,11), "Single-frame fade with steady tail");
    for (std::size_t c = 0; c < out.size(); ++c)
        expect(std::equal(out[c].begin(), out[c].begin()+5, paths[1][c].begin()+11)
               && out[c].back() == -1.f, "Steady copy exceeded block or lost offset");
}
}

int main() try
{
    switching();
    constexpr unsigned rate = 48000;
    const auto tone = [](double hz)
    {
        Signal x(24011);
        for (std::size_t i = 0; i < x.size(); ++i)
            x[i] = float(.2 * std::sin(2. * std::numbers::pi * hz * i / 48000.));
        return x;
    };
    const auto x = tone(1500), y = tone(3000);
    const Audio stereo{x, y};
    Settings s;
    expect(render(stereo, rate, s) == stereo, "Dry stereo changed");
    s.image = Image::surround;
    const auto mono = render({x,x}, rate, s);
    near(rms(mono[2])/rms(x), std::numbers::sqrt2 * .75);
    near(rms(mono[0])/rms(x), .25);
    near(rms(mono[3]) + rms(mono[4]), 0);
    const auto hard = render({x, Signal(x.size())}, rate, s);
    expect(rms(hard[3]) > 3 * rms(hard[0]), "Hard left stayed at front");
    near(rms(hard[1]) + rms(hard[2]) + rms(hard[4]), 0);
    const auto mirror = render({Signal(x.size()),x},rate,s);
    compare(mirror,{hard[1],hard[0],hard[2],hard[4],hard[3]});
    Audio transients(2,Signal(2049));
    transients[0][0] = transients[1][0] = 1;
    transients[0][1024] = .01f;
    transients[1][2048] = 1e-17f;
    const auto separated = render(transients,rate,s);
    expect(std::abs(separated[2][1024]) < 1e-7 && std::abs(separated[1][1024]) < 1e-7
           && separated[3][1024] > .009f, "Earlier mono image captured a subsequent left onset");
    expect(std::abs(separated[2][2048]) < 1e-21 && separated[4][2048] > 9e-18,
           "Very quiet right-only signal moved to the centre");
    auto opposite = x;
    for (auto& v : opposite) v = -v;
    const auto diff = render({x, opposite}, rate, s);
    near(rms(diff[2]), 0);
    expect(rms(diff[3]) > rms(diff[0]), "Side image not moved");
    const auto bass = tone(45);
    expect(rms(render({bass,Signal(bass.size())}, rate, s)[3]) < .05*rms(bass), "Bass leaked to side");
    auto mixed = stereo;
    for (auto& channel : mixed)
        for (std::size_t i = 0; i < x.size(); ++i)
            channel[i] += .1f * float(std::sin(2 * std::numbers::pi * 750 * i / rate));
    double worst = 0;
    for (unsigned hz : {32000u,44100u,48000u,96000u})
        for (std::size_t size : {1u,37u,256u,1025u,24011u})
        {
            auto clip = mixed;
            for (auto& channel : clip) channel.resize(size);
            clip[0][0] += .3f;
            clip[1].back() -= .25f;
            auto five = render(clip, hz, s);
            expect(five.size() == 5 && five[0].size() == size, "Wrong output extent");
            for (int k = 0; k < 2; ++k)
                for (std::size_t i = 0; i < size; ++i)
                    worst = std::max(worst, std::abs(five[k][i] +
                        (double(five[2][i]) + five[3+k][i]) / std::numbers::sqrt2 - clip[k][i]));
        }
    expect(worst < 2e-7, "Fold-down failed");
    std::cout << "48k mono C/input=" << rms(mono[2])/rms(x)
              << " hard-left FL/input=" << rms(hard[0])/rms(x)
              << " SL/input=" << rms(hard[3])/rms(x) << " max_fold_error=" << worst << '\n';
    s.centre = s.surround = 0;
    const auto flat = render(stereo,rate,s);
    expect(flat[0] == x && flat[1] == y && rms(flat[2])+rms(flat[3])+rms(flat[4]) == 0,
           "Zero steering changed stereo");

    s = {};
    s.room = 1;
    const auto room = render({{1},{0}},rate,s);
    expect(room.size() == 2 && room[0].size() == 1777 && room[0][0] == 1 && room[0][528] == .22f
           && room[0].back() == .09f && rms(room[1]) == 0, "Room changed the dry route");
    s.room = 0;
    const Audio clicks{{1,0,0},{0,1,0}};
    Filters f;
    f.xtc = {{.8f},{-.2f},{-.2f},{.8f}};
    const std::array<Audio,2> paths{render(stereo,rate,{}),
        render(stereo,rate,{Image::original,Transport::stereoXtc},f)};
    PreparedSwitch mixer;
    Audio block(2,Signal(256));
    constexpr std::size_t fade = 1680; // 35 ms at 48 kHz
    expect(mixer.prepare(2,2,256,fade), "Stereo switch prepare failed");
    for (std::size_t offset = 0; offset < 2048; offset += 256)
    {
        expect(mixer.process(paths,block,1,256,offset), "Stereo switch failed");
        for (int c = 0; c < 2; ++c)
            for (std::size_t i = 0; i < 256; ++i)
            {
                const auto n = offset+i;
                if (n+1 >= fade) expect(block[c][i] == paths[1][c][n], "Inexact fade end");
                else near(block[c][i], std::lerp(double(paths[0][c][n]),double(paths[1][c][n]),
                                                double(n+1)/fade));
            }
    }
    f.playbackBrir = {{1,.1f},{0,.25f},{.5f,0},{.75f,0}};
    f.xtc = {{1,0},{-.2f,0},{-.3f,0},{1,.1f}};
    s.output = Output::headphones;
    compare(render(clicks,rate,s,f),directPair(clicks,f.playbackBrir));
    s.transport = Transport::stereoXtc;
    compare(render(clicks,rate,s,f),directPair(directPair(clicks,f.xtc),f.playbackBrir));
    s.output = Output::speakers;
    compare(render(clicks,rate,s,f),directPair(clicks,f.xtc));
    reject([&]{ plan(s,5); });
    s.image = Image::surround;
    reject([&]{ plan(s,2); });
    s.transport = Transport::binauralXtc;
    s.output = Output::headphones;
    const auto route = plan(s,2);
    expect(route.sceneChannels == 5 && route.outputChannels == 2
           && route.needsSceneBrir && route.needsXtc && route.needsPlaybackBrir, "Wrong dependencies");
    reject([&]{ render(stereo, rate,s,f); });
    f.sceneBrir = {{.8f,0},{.1f,0},{.2f,0},{.7f,0},{.5f,0},{.4f,0},{0,.6f},{0,.1f},{0,.2f},{0,.9f}};
    const auto five = render(mixed,rate,Settings{Image::surround});
    const auto expected = directPair(directPair(directPair(five,f.sceneBrir),f.xtc),f.playbackBrir);
    compare(render(mixed,rate,s,f),expected);
    s.image = Image::original;
    compare(render(five,rate,s,f),expected);
    s.transport = Transport::channels;
    f.playbackBrir = f.sceneBrir;
    compare(render(five,rate,s,f),directPair(five,f.sceneBrir));
    s = {};
    expect(render(five,rate,s) == five, "Original multichannel layout lost");
    s.image = Image::surround;
    reject([&]{ plan(s,5); });
    reject([&]{ render({},rate,s); });
    reject([&]{ render({{1},{1,2}},rate,s); });
    reject([&]{ render({{1},{NAN}},rate,s); });
    reject([&]{ render(clicks,0,s); });
    s.room = std::numeric_limits<float>::infinity();
    reject([&]{ plan(s,2); });
    s = {};
    s.output = Output::headphones;
    reject([&]{ render(clicks,rate,s,f); });
    f.playbackBrir = {{1},{0},{0},{NAN}};
    reject([&]{ render(clicks,rate,s,f); });
    f.playbackBrir = Audio(4, Signal(8192));
    f.playbackBrir[1].back() = 1;
    const auto delayed = render(stereo,rate,s,f);
    near(rms(delayed[0]),0);
    for (std::size_t i = 0; i < delayed[1].size(); ++i)
        near(delayed[1][i], i < 8191 ? 0 : x[i-8191]);
}
catch (const std::exception& e)
{
    std::cerr << e.what() << '\n';
    return 1;
}
