#include "Measurements/EtcEnvelope.h"
#include <algorithm>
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

int main() try
{
    const auto stereo = samples("assets/ResponseDefaults/Anechoic/default_anechoic.wav", 44, 8192 * 2);
    const auto left = samples("assets/ResponseDefaults/Bass/default_bass.wav", 56, 63814);
    const auto raw = samples("assets/ResponseDefaults/Bass/iosr_fc_left_untrimmed.wav", 56, 65536);
    if (!std::equal(left.begin(), left.end(), raw.begin() + 1722))
        throw std::runtime_error("IoSR crop differs from source");
    std::vector<std::vector<float>> ears(2, std::vector<float>(8192));
    for (size_t i = 0; i < stereo.size(); ++i) ears[i % 2][i / 2] = stereo[i];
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
