#pragma once
#include "Listening/Listening.h"
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>

namespace wave
{
using namespace sparc::listening;
using U = std::uint32_t;
static_assert(sizeof(float) == 4 && std::endian::native == std::endian::little);
struct File { Audio channels; unsigned rate; U mask; };

inline void check(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

inline U word(std::istream& in, int bytes)
{
    U v = 0;
    check(bool(in.read(reinterpret_cast<char*>(&v), bytes)), "Truncated WAV");
    return v;
}

inline File read(const std::filesystem::path& path, bool filter = false, bool comparison = false)
{
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    const auto length = in.tellg();
    check(length >= 12 && in.seekg(0), "Cannot open WAV or file too short");
    check(word(in,4) == 0x46464952, "Expected little-endian RIFF");
    const std::int64_t end = std::int64_t(word(in,4)) + 8;
    check(end >= 12 && end <= length && word(in,4) == 0x45564157, "Invalid WAVE header");
    U code = 0, count = 0, rate = 0, bits = 0, stride = 0, mask = 0, bytes = 0;
    std::int64_t start = 0;
    for (std::int64_t pos = 12; pos < end;)
    {
        check(pos + 8 <= end && in.seekg(pos), "Truncated WAV chunk");
        const auto id = word(in,4);
        const auto size = word(in,4);
        pos += 8;
        // Some writers leave out the pad byte after an odd last chunk.
        check(pos + size <= end, "WAV chunk exceeds container");
        if (id == 0x20746d66)
        {
            check(!code && size >= 16, "Invalid fmt chunk");
            code = word(in,2);
            count = word(in,2);
            rate = word(in,4);
            const U byteRate = word(in,4);
            stride = word(in,2);
            bits = word(in,2);
            check(byteRate == std::uint64_t(stride) * rate, "Invalid WAV byte rate");
            if (code == 0xfffe)
            {
                check(size == 40 && word(in,2) == 22 && word(in,2) == bits, "Unsupported extensible WAV");
                mask = word(in,4);
                check(!mask || U(std::popcount(mask)) == count, "WAV mask/channel mismatch");
                code = word(in,4);
                check(word(in,4) == 0x00100000 && word(in,4) == 0xaa000080
                      && word(in,4) == 0x719b3800, "Unknown WAV subtype");
            }
            check((code == 1 && (bits == 16 || bits == 24 || bits == 32))
                  || (code == 3 && bits == 32), "Expected PCM16/24/32 or float32");
        }
        if (id == 0x61746164)
        {
            check(!start, "Multiple data chunks");
            start = pos;
            bytes = size;
        }
        pos += size + (size & 1);
    }
    if (code && (rate < 32000 || rate > 96000))
        throw std::runtime_error("Unsupported sample rate " + std::to_string(rate) + " Hz. Use 32000 to 96000 Hz");
    check(code && count && count <= (filter ? 32u : 16u)
          && stride == bits/8 * count && bytes && bytes % stride == 0, "Invalid WAV geometry");
    // Validate the entire RIFF structure, then decode just the preview.
    // Ordinary exports and FIRs retain their original size limits.
    if (comparison) check(!filter && count == 2 && (!mask || mask == 3),
                          "Comparison requires FL FR stereo");
    const auto frames = comparison ? std::min(bytes / stride, 30u * rate) : bytes / stride;
    check(filter ? frames <= 65536 : std::uint64_t(frames)*count <= 64000000,
          "Input too large. Use a shorter excerpt or FIR.");
    File result{Audio(count, Signal(frames)), rate, mask};
    in.seekg(start);
    std::vector<unsigned char> block(4096 * stride);
    for (U base = 0; base < frames;)
    {
        const U n = std::min(4096u, frames - base);
        check(bool(in.read(reinterpret_cast<char*>(block.data()), n*stride)), "Truncated samples");
        const auto* ptr = block.data();
        for (U i = 0; i < n; ++i)
            for (auto& ch : result.channels)
            {
                U value = 0;
                for (U shift = 0; shift < bits; shift += 8) value |= U(*ptr++) << shift;
                ch[base+i] = code == 3 ? std::bit_cast<float>(value)
                    : float(std::bit_cast<std::int32_t>(value << (32 - bits)) / 2147483648.);
            }
        base += n;
    }
    return result;
}

inline std::unique_ptr<std::FILE, int (*)(std::FILE*)> create(const std::filesystem::path& path)
{
#ifdef _WIN32
    auto* handle = _wfopen(path.c_str(), L"wbx");
#else
    auto* handle = std::fopen(path.c_str(), "wbx");
#endif
    check(handle != nullptr, "Cannot create output (existing files are protected)");
    return {handle, std::fclose};
}

// Only remove a partial file after successful exclusive creation.
class OutputFile
{
    std::filesystem::path path;
    std::unique_ptr<std::FILE, int (*)(std::FILE*)> handle;
    bool complete = false;
public:
    explicit OutputFile(const std::filesystem::path& file) : path(file), handle(create(path)) {}
    std::FILE* get() const { return handle.get(); }
    void finish()
    {
        check(!std::fclose(handle.release()), "Output close failed");
        complete = true;
    }
    ~OutputFile()
    {
        if (complete) return;
        handle.reset();
        std::error_code ignored;
        std::filesystem::remove(path, ignored);
    }
};

// Float32 WAVEFORMATEXTENSIBLE preserves over-range samples for inspection.
inline void write(const std::filesystem::path& path, const Audio& samples, unsigned rate, U mask)
{
    check(!samples.empty() && samples.size() <= 16 && !samples.front().empty()
          && samples.front().size() <= UINT32_MAX && rate >= 32000 && rate <= 96000
          && (!mask || std::size_t(std::popcount(mask)) == samples.size()), "Invalid WAV output format");
    for (const auto& row : samples)
        check(row.size() == samples.front().size()
              && std::all_of(row.begin(), row.end(), [](float v){return std::isfinite(v);}),
              "Invalid WAV output data");
    const U count = U(samples.size()), frames = U(samples.front().size());
    check(std::uint64_t(frames)*count*4 + 72 <= UINT32_MAX, "Output exceeds RIFF capacity");
    OutputFile out(path);
    const auto put = [&](U v, int n = 4)
    {
        check(std::fwrite(&v, n, 1, out.get()) == 1, "WAV write failed");
    };
    const U bytes = frames * count * 4;
    put(0x46464952); put(72 + bytes); put(0x45564157);
    put(0x20746d66); put(40); put(0xfffe,2); put(count,2);
    put(rate); put(rate * count * 4); put(count * 4,2); put(32,2);
    put(22,2); put(32,2); put(mask); put(3); put(0x00100000); put(0xaa000080); put(0x719b3800);
    put(0x74636166); put(4); put(frames);
    put(0x61746164); put(bytes);
    std::vector<float> block(4096 * count);
    for (U base = 0; base < frames;)
    {
        const U n = std::min(4096u, frames - base);
        for (U i = 0; i < n; ++i)
            for (U j = 0; j < count; ++j) block[i*count + j] = samples[j][base+i];
        check(std::fwrite(block.data(), count * sizeof(float), n, out.get()) == n, "WAV write failed");
        base += n;
    }
    out.finish();
}
}
