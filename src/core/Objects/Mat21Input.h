// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include "ObjectScene.h"
#include <initializer_list>
#include <span>

namespace sparc::objects
{
// Experimental receiver for one observed, unencrypted PCM profile.
// The host supplies contiguous, aligned 20 ms periods in little-endian
// word order. Reset on discontinuity. See docs/development/mat21.ko.md.
class Mat21Input
{
public:
    enum class Access { unknown, clear, protectedContent };
    enum class Status { ok, denied, badPeriod, badChecksum, unsupported };
    static constexpr unsigned bytes = 61440, frames = 960, delay = 64;
    using Output = std::array<Bed, frames>;
    using Tail = std::array<Bed, 2 * delay>;

    Mat21Input() noexcept
    {
        // Four phases of a Blackman-windowed sinc. Phase zero reproduces
        // the recorded sample exactly. Normalize each phase for unity DC.
        taps[0][delay / 4] = 1;
        for (unsigned phase = 1; phase < 4; ++phase)
        {
            double sum = 0;
            for (unsigned j = 0; j < 2 * delay / 4; ++j)
            {
                const double x = (4.0 * j + phase - delay) * std::numbers::pi / 4;
                const double w = x * 4 / delay;
                const double h = std::sin(x) / x * (.42 + .5*std::cos(w) + .08*std::cos(2*w));
                taps[phase][j] = float(h);
                sum += h;
            }
            for (float& h : taps[phase]) h = float(h / sum);
        }
    }

    void reset() noexcept
    {
        renderer.reset();
        pending = {};
        bass = {};
        cursor = 0;
    }

    // Keep the original lanes for hosts with their own object renderer.
    // Both blocks are checked before the first invocation. The consumer
    // receives 480 samples per target, with 12 kHz LFE on indices 0,4,...
    // Sample references are valid only for the duration of the call.
    template<class Consumer>
    [[nodiscard]] static Status inspectPeriod(std::span<const std::uint8_t> in,
                                               Access access, Consumer&& consume)
    {
        if (access != Access::clear) return Status::denied;
        if (in.size() != bytes) return Status::badPeriod;
        const Carrier data{in};
        std::array<Block, 2> blocks{};
        const auto status = data.parse(blocks);
        if (status != Status::ok) return status;
        for (const auto& block : blocks)
        {
            for (unsigned i = 0; i < frames/2; ++i)
            {
                Bed bed{};
                Samples objects{};
                for (unsigned k = 0; k < bed.size(); ++k)
                    if (k != LFE) bed[k] = data.pcm(block.start[k] + 2*i);
                if (i % 4 == 0) bed[LFE] = data.pcm(block.start[LFE] + 2*(i/4));
                for (unsigned k = 0; k < slots; ++k)
                    if (block.active & (1u << k))
                        objects[k] = data.pcm(block.start[12+k] + 2*i);
                consume(i, block.active, block.positions, bed, objects);
            }
        }
        return Status::ok;
    }

    // No input/output aliasing. A rejected period clears both signal and history.
    [[nodiscard]] Status render(std::span<const std::uint8_t> in, Access access,
                                Output& out) noexcept
    {
        const auto fail = [&](Status status) {
            reset();
            out = {};
            return status;
        };
        if (access != Access::clear) return fail(Status::denied);
        if (in.size() != bytes) return fail(Status::badPeriod);
        const Carrier data{in};
        std::array<Block, 2> blocks{};
        const auto status = data.parse(blocks);
        if (status != Status::ok) return fail(status);

        unsigned index = 0;
        for (const auto& block : blocks)
        {
            if (!renderer.begin(block.active, block.positions, frames/2))
                return fail(Status::unsupported);
            for (unsigned i = 0; i < frames/2; ++i)
            {
                Bed bed{};
                for (unsigned k = 0; k < bed.size(); ++k)
                    if (k != LFE) bed[k] = data.pcm(block.start[k] + 2*i);
                Samples sources{};
                for (unsigned k = 0; k < slots; ++k)
                    if (block.active & (1u << k))
                        sources[k] = data.pcm(block.start[12+k] + 2*i);
                if (!renderer.mix(sources, bed)) return fail(Status::unsupported);
                if (i % 4 == 0) bed[LFE] = data.pcm(block.start[LFE] + 2*(i/4));
                out[index++] = align(bed);
            }
        }
        return Status::ok;
    }

    // End of a continuous stream only. A gap must discard the tail via reset().
    void finish(Tail& out) noexcept
    {
        for (auto& sample : out) sample = align({});
        reset();
    }

private:
    struct Block
    {
        std::array<unsigned, 12 + slots> start{};
        Positions positions{};
        std::uint32_t active = 0;
    };

    struct Carrier
    {
        std::span<const std::uint8_t> data;
        unsigned byte(unsigned i) const noexcept { return data[i ^ 1u]; }
        unsigned word(unsigned i) const noexcept { return (byte(i) << 8) | byte(i+1); }
        float pcm(unsigned i) const noexcept
        {
            const int raw = int(word(i));
            return float(raw >= 32768 ? raw - 65536 : raw) / 32768;
        }

        unsigned crc(unsigned begin, unsigned end, unsigned state = 0) const noexcept
        {
            static constexpr auto table = [] {
                std::array<std::uint16_t, 256> values{};
                for (unsigned n = 0; n < values.size(); ++n)
                {
                    unsigned value = n << 8;
                    for (unsigned j = 0; j < 8; ++j)
                        value = (value << 1) ^ (value & 0x8000 ? 0x8005u : 0u);
                    values[n] = std::uint16_t(value);
                }
                return values;
            }();
            for (unsigned i = begin; i < end; ++i)
                state = ((state << 8) & 0xffffu) ^ table[(state >> 8) ^ byte(i)];
            return state;
        }

        bool matches(unsigned index, std::initializer_list<unsigned> expected) const noexcept
        {
            for (unsigned value : expected)
                if (byte(index++) != value) return false;
            return true;
        }

        bool controls(unsigned p, unsigned limit, Block& block) const noexcept
        {
            bool found = false;
            while (p < limit)
            {
                if (byte(p) == 6)
                {
                    if (found || limit-p < 126 ||
                        !matches(p, {6,0x40,0x7b,10,0xc1,0,0x3a,15,0x80,0x28,0x97,0xf3,
                                     8,0xae,0xc0,1,0xd6,0x1f,0x37,0xcd,0xf3,0x7c,0xdf,
                                     0x37,0xcd,0xf3,0x7c,0xdf,0x37,0xcd,0xf3,0x7c,0xdf}))
                        return false;
                    unsigned bit = (p+33)*8;
                    const auto next = [&]() {
                        const unsigned value = (word(bit/8) >> (10-bit%8)) & 63;
                        bit += 6;
                        return value;
                    };
                    for (unsigned k = 0; k < slots; ++k)
                    {
                        const unsigned x = next(), y = next(), z = next();
                        const unsigned a = next(), b = next(), c = next();
                        // A silent, centered final slot also occurs with two zeros.
                        const bool idleEnd = k == slots-1 && !(block.active & (1u << k)) &&
                            x == 31 && y == 31 && z == 32 && b == 0 && c == 0;
                        if (x > 62 || y > 62 || z < 32 || z > 62 || a != 4 ||
                            (!idleEnd && (b != 3 || c != 31))) return false;
                        block.positions[k] = {float(x)/62, float(y)/62, float(z-32)/30};
                    }
                    found = true;
                    p += 126;
                    continue;
                }
                // Only the short controls observed alongside the PCM planes.
                // The complete plane area follows limit, so six bytes are readable.
                if (matches(p,{4,1,0x40}) || matches(p,{4,1,0x80}) || matches(p,{17,1,0})) p += 3;
                else if (matches(p,{17,2,0x41,0}) || matches(p,{17,2,0x47,0x80})) p += 4;
                else if (matches(p,{7,3,0x28,0x97,0xf3})) p += 5;
                else if (matches(p,{17,4,0x81,4,0x78,0}) || matches(p,{17,4,0x82,4,0x78,0}) ||
                         matches(p,{17,4,0x82,4,0x68,0})) p += 6;
                else return false;
            }
            return found && p == limit;
        }

        bool planes(unsigned p, Block& block) const noexcept
        {
            for (unsigned lane = 0; lane < block.start.size(); ++lane)
            {
                if (byte(p) != (lane ? 0xc3u : 0x85u) || word(p+1) != 0x8341 ||
                    word(p+3) != (lane == LFE ? 0x40f2u : 0x43c2u) ||
                    word(p+5) != (lane == LFE ? 0x0b2fu : 0x082fu)) return false;
                p += 7;
                block.start[lane] = p;
                const unsigned end = p + (lane == LFE ? 240 : 960);
                if (lane >= 12)
                    for (unsigned j = p; j < end; ++j)
                        if (byte(j)) { block.active |= 1u << (lane-12); break; }
                p = end;
            }
            return true;
        }

        Status parse(std::array<Block, 2>& blocks) const noexcept
        {
            if (!matches(0,{0xf8,0x72,0x4e,0x1f,0,0x16})) return Status::badPeriod;
            const unsigned end = 8 + word(6);
            if (end < 36 || end > bytes || end % 2) return Status::badPeriod;
            for (unsigned i = end; i < bytes; ++i)
                if (byte(i)) return Status::badPeriod;
            if (crc(32,34,crc(10,30)) != word(30)) return Status::badChecksum;
            if (!matches(8,{7,0x9e,0,9,0x84,1,1,2,0x85,0x80,17,4}) ||
                (byte(20) != 0x81 && byte(20) != 0x82) ||
                !matches(21,{4,0x78,0,7,3,0x28,0x97,0xf3,0x85}))
                return Status::unsupported;
            unsigned begin = 32;
            for (unsigned i = 0; i < blocks.size(); ++i)
            {
                if (begin + 4 > end) return Status::badPeriod;
                const unsigned stop = begin + 4 + 2*word(begin);
                constexpr unsigned planeBytes = 32*7 + 31*960 + 240;
                const unsigned suffix = i ? 7 : 3;
                if (stop > end || stop < begin + 3 + 126 + planeBytes + suffix + 2)
                    return Status::badPeriod;
                if (crc(begin + (i ? 0 : 2), stop)) return Status::badChecksum;
                unsigned tail = stop - 2;
                if (!byte(tail-1)) --tail;
                tail -= suffix;
                const unsigned first = tail - planeBytes;
                if (byte(begin+2) != 0x81 + i ||
                    !(i ? matches(tail,{0xc3,0xc5,0xc2,0xc5,0xc0,0xc5,0xc4})
                        : matches(tail,{0xc3,0xc5,0xc1})) ||
                    !planes(first, blocks[i]) ||
                    !controls(begin+3, first, blocks[i])) return Status::unsupported;
                begin = stop;
            }
            return begin == end ? Status::ok : Status::badPeriod;
        }
    };

    Bed align(Bed input) noexcept
    {
        const unsigned phase = cursor % 4;
        const unsigned slot = cursor/4;
        if (!phase) bass[slot] = input[LFE];
        Bed result = pending[cursor % delay];
        pending[cursor % delay] = input;
        result[LFE] = 0;
        for (unsigned j = 0; j < taps[phase].size(); ++j)
            result[LFE] += taps[phase][j] * bass[(slot + 32 - j) % 32];
        cursor = (cursor + 1) % (2*delay);
        return result;
    }

    Renderer renderer;
    std::array<std::array<float, 32>, 4> taps{};
    std::array<float, 32> bass{};
    std::array<Bed, delay> pending{};
    unsigned cursor = 0;
};
} // namespace sparc::objects
