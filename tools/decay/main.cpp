#include "Measurements/EtcEnvelope.h"
#include "Measurements/Clarity.h"
#include <algorithm>
#include <string_view>
#include <bit>
#include <cmath>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

// Only for the three fixed, hash-checked 48 kHz float fixtures in this project.
static std::vector<float> samples(const char* path, int header, int count)
{
    static_assert(sizeof(float) == 4 && std::endian::native == std::endian::little);
    std::ifstream in(path, std::ios::binary);
    std::vector<float> data(count);
    if (!in.seekg(header) || !in.read(reinterpret_cast<char*>(data.data()), count * 4)
        || in.peek() != EOF)
        throw std::runtime_error(std::string("Unexpected fixture: ") + path);
    return data;
}

static void report(const char* name, const std::vector<std::vector<float>>& ir, int direct)
{
    const auto target = acoustic::measureEtcTarget(ir, 48000, direct);
    if (!target || target.target.empty()) throw std::runtime_error(target.report + target.error);
    for (const auto& p : target.target)
    {
        if (!std::isfinite(p.frequencyHz) || !std::isfinite(p.timeMs) || !std::isfinite(p.levelDb))
            throw std::runtime_error("Nonfinite measurement");
        std::cout << name << ',' << p.frequencyHz << ',' << p.timeMs << ',' << p.levelDb << '\n';
    }
}

static void clarity(const char* name, const std::vector<std::vector<float>>& ir, int direct)
{
    acoustic::EtcSettings settings;
    settings.enabled = true;
    const auto processed = acoustic::matchEtcEnvelope(ir, 48000, direct, settings);
    if (!processed) throw std::runtime_error(processed.error);
    for (size_t i = 0; i < ir.size(); ++i)
    {
        const auto& before = ir[i];
        const auto& after = processed.channels.at(i);
        if (before.size() != after.size() || !std::equal(before.begin(),
            before.begin() + processed.protectedSamples, after.begin()))
            throw std::runtime_error("Protected samples changed");
        std::cout << name << ',' << (i == 0 ? "L" : "R");
        for (auto length : {2400, 3840})
            for (auto* channel : {&before, &after})
            {
                std::cout << ',';
                if (auto value = xtc::measurements::clarityDb(*channel, direct, length))
                    std::cout << *value;
            }
        std::cout << ',' << processed.protectedSamples << ',' << processed.applied << '\n';
    }
}

int main(int argc, char** argv) try
{
    if (argc > 2 || (argc == 2 && std::string_view(argv[1]) != "--clarity"))
        throw std::runtime_error("Usage: sparc_decay [--clarity]");
    const auto stereo = samples("assets/ResponseDefaults/Anechoic/default_anechoic.wav", 44, 8192 * 2);
    const auto left = samples("assets/ResponseDefaults/Bass/default_bass.wav", 56, 63814);
    const auto raw = samples("assets/ResponseDefaults/Bass/iosr_fc_left_untrimmed.wav", 56, 65536);
    if (!std::equal(left.begin(), left.end(), raw.begin() + 1722))
        throw std::runtime_error("IoSR crop differs from source");
    std::vector<std::vector<float>> ears(2, std::vector<float>(8192));
    for (size_t i = 0; i < stereo.size(); ++i) ears[i % 2][i / 2] = stereo[i];
    if (argc == 2)
    {
        using xtc::measurements::clarityDb;
        if (clarityDb(left, 96, 2400) != clarityDb(raw, 1818, 2400))
            throw std::runtime_error("Unexpected crop alignment");
        std::cout << "dataset,ear,c50_before_db,c50_after_db,c80_before_db,c80_after_db,protected_samples,applied\n";
        clarity("DTU", ears, 35);
        clarity("IoSR", {left}, 96);
        return std::cout.flush() ? 0 : 1;
    }
    std::cout << "dataset,frequency_hz,time_ms,level_db\n";
    report("DTU", ears, 35);
    report("IoSR", {left}, 96);
    return std::cout.flush() ? 0 : 1;
}
catch (const std::exception& e)
{
    std::cerr << e.what() << '\n';
    return 1;
}
