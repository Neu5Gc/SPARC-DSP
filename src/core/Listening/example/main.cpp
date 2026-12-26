#include "Compare.h"
#include <algorithm>
#include <charconv>
#include <filesystem>
#include <iostream>
#include <string_view>

using namespace sparc::listening;

namespace
{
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
    // Say so now, not after a long render. The writer still refuses to replace a file.
    const std::filesystem::path target(argv[2]);
    wave::check(!std::filesystem::exists(target), "Output exists. Choose a new file name");
    wave::check(!target.has_parent_path() || std::filesystem::is_directory(target.parent_path()), "Output folder does not exist");
    if (mode == "compare")
    {
        wave::check(argc == 4, "Comparison uses fixed defaults");
        const double seconds = audition::compare(argv[1], argv[2]);
        std::cout << "Local comparison contains the first " << seconds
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
        constexpr std::string_view known[] { "--scene", "--xtc", "--headphones", "--room", "--centre", "--surround" };
        wave::check(std::find(std::begin(known), std::end(known), key) != std::end(known), "Unknown option");
        wave::check(++i < argc, "Missing option value");
        if (key == "--scene") load(f.sceneBrir, argv[i]);
        else if (key == "--xtc") load(f.xtc, argv[i]);
        else if (key == "--headphones") load(f.playbackBrir, argv[i]);
        else if (key == "--room") s.room = number(argv[i]);
        else
        {
            wave::check(s.image == Image::surround, "Centre and surround require upmix");
            (key == "--centre" ? s.centre : s.surround) = number(argv[i]);
        }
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
        f.playbackBrir = ::audition::preview(route.needsXtc ? 2 : route.sceneChannels, input.rate);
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
