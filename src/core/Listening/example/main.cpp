#include "Compare.h"
#include <charconv>
#include <iostream>
#include <string_view>

using namespace sparc::listening;

namespace
{
// Deliberately simple audition model. An explicit preview never replaces
// measured responses or generates a cancellation filter.
Audio preview(std::size_t count, unsigned rate)
{
    wave::check(count == 2 || count == 5, "Preview requires stereo or FL FR C SL SR");
    Audio h(2 * count, Signal(rate / 1000 + 1));
    for (std::size_t ch = 0; ch < count; ++ch)
    {
        auto& left = h[2 * ch];
        auto& right = h[2 * ch + 1];
        if (ch == 2)
        {
            left[0] = right[0] = .70710678f;
            continue;
        }
        const bool onLeft = ch == 0 || ch == 3;
        const bool side = ch >= 3;
        (onLeft ? left : right)[0] = 1;
        auto& far = onLeft ? right : left;
        const std::size_t delay = std::lround(rate * (side ? .00062 : .00030));
        const double pole = std::exp(-6.283185307179586 * (side ? 1800. : 3400.) / rate);
        for (std::size_t i = delay; i < far.size(); ++i)
            far[i] = float((side ? .4 : .68) * (1. - pole) * std::pow(pole, double(i - delay)));
    }
    return h;
}

float number(std::string_view arg)
{
    float value = 0;
    const auto end = arg.data() + arg.size();
    const auto result = std::from_chars(arg.data(), end, value);
    wave::check(result.ec == std::errc{} && result.ptr == end, "Invalid mix setting");
    return value;
}
}

int main(int argc, char** argv) try
{
    if (argc < 4)
    {
        std::cerr << "sparc_listen stereo.wav comparison.html compare\n"
                     "sparc_listen input.wav output.wav original|upmix|stereo-xtc|binaural-xtc|upmix-xtc\n"
                     "  [--room 0..1] [--centre 0..1] [--surround 0..1]\n"
                     "  [--scene directions.wav] [--xtc bank.wav] [--headphones playback.wav | --preview]\n";
        return 2;
    }
    const std::string_view mode = argv[3];
    if (mode == "compare")
    {
        wave::check(argc == 4, "Comparison uses fixed defaults");
        auto clip = wave::read(argv[1]);
        wave::check(clip.channels.size() == 2 && (!clip.mask || clip.mask == 3),
                    "Comparison requires FL FR stereo");
        const auto length = std::min<std::size_t>(clip.rate * 30, clip.channels.front().size());
        for (auto& ch : clip.channels) ch.resize(length);
        std::array<Audio,4> tracks;
        for (int k = 0; k < 4; ++k)
        {
            Settings option;
            option.output = Output::headphones;
            option.image = k < 2 ? Image::original : Image::surround;
            option.room = k % 2 ? .65f : 0.f;
            Filters ir;
            ir.playbackBrir = preview(k < 2 ? 2 : 5, clip.rate);
            tracks[k] = render(clip.channels, clip.rate, option, ir);
        }
        audition::write(argv[2], std::move(tracks), clip.rate);
        std::cout << "Local comparison contains the first " << double(length) / clip.rate
                  << " seconds of audio. Do not share private clips.\n";
        return 0;
    }
    Settings s;
    if (mode == "upmix" || mode == "upmix-xtc") s.image = Image::surround;
    else wave::check(mode == "original" || mode == "stereo-xtc" || mode == "binaural-xtc", "Unknown mode");
    if (mode == "stereo-xtc") s.transport = Transport::stereoXtc;
    if (mode == "binaural-xtc" || mode == "upmix-xtc") s.transport = Transport::binauralXtc;
    const auto input = wave::read(argv[1]);
    Filters f;
    bool audition = false;
    const auto load = [&](Audio& dest, const char* name)
    {
        wave::check(dest.empty(), "Duplicate filter argument");
        auto ir = wave::read(name, true);
        wave::check(ir.rate == input.rate, "Sample rates differ");
        dest = std::move(ir.channels);
    };
    for (int i = 4; i < argc; ++i)
    {
        const std::string_view key = argv[i];
        if (key == "--preview") { audition = true; continue; }
        wave::check(++i < argc, "Missing option value");
        if (key == "--scene") load(f.sceneBrir, argv[i]);
        else if (key == "--xtc") load(f.xtc, argv[i]);
        else if (key == "--headphones") load(f.playbackBrir, argv[i]);
        else if (key == "--room") s.room = number(argv[i]);
        else if (key == "--centre" || key == "--surround")
        {
            wave::check(s.image == Image::surround, "Centre and surround require upmix");
            (key == "--centre" ? s.centre : s.surround) = number(argv[i]);
        }
        else throw std::invalid_argument("Unknown option");
    }
    wave::check(!audition || f.playbackBrir.empty(), "Choose preview or measured playback BRIR");
    if (audition || !f.playbackBrir.empty()) s.output = Output::headphones;
    const auto route = plan(s, input.channels.size());
    wave::check(route.needsSceneBrir == !f.sceneBrir.empty(), "Scene BRIR required only for binaural XTC");
    wave::check(route.needsXtc == !f.xtc.empty(), "Supply a four-path FIR bank only for XTC modes");
    if (route.sourceChannels == 2 && input.mask && (s.image != Image::original || route.needsXtc || route.needsPlaybackBrir))
        wave::check(input.mask == 3, "Expected FL FR input mask");
    if (audition)
    {
        if (route.sourceChannels == 5 && !route.needsXtc)
            wave::check(input.mask == 0x607, "Five-channel preview expects a FL FR C SL SR mask");
        f.playbackBrir = preview(route.needsXtc ? 2 : route.sceneChannels, input.rate);
    }
    const auto result = render(input.channels, input.rate, s, f);
    float peak = 0;
    for (const auto& row : result)
        for (float v : row) peak = std::max(peak, std::abs(v));
    const auto mask = route.needsXtc || route.needsPlaybackBrir ? 3u
        : s.image == Image::surround ? 0x607u : input.mask;
    wave::write(argv[2], result, input.rate, mask);
    std::cout << "input=" << route.sourceChannels << " scene=" << route.sceneChannels
              << " output=" << route.outputChannels << " rate=" << input.rate
              << " frames=" << result.front().size() << " peak=" << peak << '\n';
    if (peak > 1) std::cerr << "Peak exceeds full scale. Reduce playback gain before listening.\n";
}
catch (const std::exception& e)
{
    std::cerr << e.what() << '\n';
    return 1;
}
