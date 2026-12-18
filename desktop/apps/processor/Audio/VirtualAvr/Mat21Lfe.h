#pragma once

#include <array>
#include <cmath>
#include <cstddef>
#include <numbers>

namespace xtc::avr::mat2 {

// One normalized 12 kHz LFE sample in, four consecutive 48 kHz samples out.
// Keep the history across blocks. Delay the matching full-rate lanes by the
// same number of output samples and reset all histories on an epoch change.
class LfeInterpolator {
public:
    static constexpr unsigned delay = 64;

    void reset() noexcept { history.fill(0.f); }

    std::array<float, 4> push(float sample) noexcept {
        for (std::size_t i = history.size() - 1; i > 0; --i)
            history[i] = history[i - 1];
        history[0] = sample;

        // The integer phase is an exact delayed copy. The third fractional
        // phase is the first one in reverse by symmetry of the prototype.
        double first = 0, second = 0, third = 0;
        for (std::size_t i = 0; i < history.size(); ++i) {
            const double value = history[i];
            first += value * quarter[i];
            second += value * half[i];
            third += value * quarter[history.size() - 1 - i];
        }
        return {history[delay / 4], static_cast<float>(first),
                static_cast<float>(second), static_cast<float>(third)};
    }

private:
    // A 129-tap sinc with zeros every fourth sample, including both ends.
    // Only the fractional phases need coefficients. Construct once per
    // stream, with unity DC gain per phase and no bass-management gain.
    static constexpr std::size_t taps = 2 * delay / 4;
    using Phase = std::array<double, taps>;
    static Phase makePhase(unsigned phase) noexcept {
        Phase weights{};
        double sum = 0;
        for (std::size_t i = 0; i < taps; ++i) {
            const double t = 4.0 * static_cast<double>(i) + phase - delay;
            const double x = std::numbers::pi * t / 4.0;
            const double w = std::numbers::pi * t / delay;
            // Four-term Blackman-Harris window, centred at t = 0.
            const double window = 0.35875 + 0.48829 * std::cos(w)
                                + 0.14128 * std::cos(2 * w) + 0.01168 * std::cos(3 * w);
            weights[i] = window * std::sin(x) / x;
            sum += weights[i];
        }
        for (auto& weight : weights)
            weight /= sum;
        return weights;
    }

    Phase quarter = makePhase(1), half = makePhase(2);
    std::array<float, taps> history{};
};

} // namespace xtc::avr::mat2
