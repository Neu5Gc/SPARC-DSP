#pragma once
#include <algorithm>
#include <cmath>
#include <optional>
#include <span>
#include <vector>

namespace xtc::measurements
{
struct DirectArrival
{
    int onset, peak;
    double baseline, threshold;
};

// Offline 48 kHz estimate. The first 64 samples should contain mostly quiet data.
// Use a verified manual peak if the recording has no reliable baseline.
inline std::optional<DirectArrival> directArrival(std::span<const float> signal)
{
    if (signal.size() < 64 || signal.size() > 524288) return {};
    for (float s : signal) if (!std::isfinite(s)) return {};
    std::vector<double> baseline(signal.begin(), signal.begin() + 64);
    auto median = [](auto& data) {
        auto mid = data.begin() + data.size()/2;
        std::nth_element(data.begin(), mid, data.end());
        return *mid;
    };
    const double dc = median(baseline);
    for (auto& x : baseline) x = std::abs(x - dc);
    const double noise = 1.4826 * median(baseline);
    double largest = 0;
    for (float s : signal) largest = std::max(largest, std::abs(s - dc));
    const double threshold = std::max({8 * noise, .02 * largest, 1e-12});
    if (largest < threshold) return {};
    const int size = static_cast<int>(signal.size());
    const auto level = [&](int i) { return std::abs(signal[i] - dc); };
    int onset = 0;
    while (onset < size && level(onset) < threshold) ++onset;
    if (onset == size) return {};
    int peak = onset;
    const int end = std::min(size, onset + (size <= 288 ? 12 : 48));
    for (int i = onset + 1; i < end; ++i)
        if (level(i) > level(peak)) peak = i;
    return DirectArrival {onset, peak, dc, threshold};
}

struct ArrivalPair
{
    DirectArrival left, right;
    bool refined = false;
    int rightMinusLeftSamples() const noexcept { return right.peak - left.peak; }
};

// No automatic time shifts. For a short HRIR, test only the weaker ear
// against the fixed stronger ear within the first 2 ms of each arrival.
inline std::optional<ArrivalPair> directArrivalPair(std::span<const float> left,
                                                    std::span<const float> right)
{
    auto a = directArrival(left), b = directArrival(right);
    if (!a || !b) return {};
    auto x = left, y = right;
    if (std::abs(x[a->peak] - a->baseline) > std::abs(y[b->peak] - b->baseline))
    {
        std::swap(x, y);
        std::swap(a, b);
    }
    const bool swapped = x.data() != left.data();
    const auto level = [&](int i) { return std::abs(x[i] - a->baseline); };
    const int first = a->peak;
    constexpr int maxLag = 67;
    if (x.size() <= 288 && y.size() <= 288)
    {
        const int xEnd = std::min(int(x.size()), a->onset + 96);
        const int yEnd = std::min(int(y.size()), b->onset + 96);
        auto score = [&](int i) {
            const int count = std::min({36, xEnd - i, yEnd - b->peak});
            if (count < 12) return 0.;
            double xx = 0, yy = 0, xy = 0;
            for (int k = 0; k < count; ++k)
            {
                const double u = x[i+k] - a->baseline, v = y[b->peak+k] - b->baseline;
                xx += u*u;
                yy += v*v;
                xy += u*v;
            }
            return xy / std::sqrt(xx*yy);
        };
        const double reference = std::abs(y[b->peak] - b->baseline);
        double best = std::abs(first - b->peak) <= maxLag ? score(first) : 0;
        int candidate = first;
        double second = 0;
        // An isolated early spike can correlate perfectly with another impulse.
        // Do not replace a plausible pair on ambiguous evidence.
        for (int i = first + 12; i + 12 <= xEnd; ++i)
        {
            if (std::abs(i - b->peak) > maxLag || level(i) <= level(i-1) || level(i) < level(i+1)
                || level(i) < 2*level(first) || level(i)*level(first) >= reference*reference)
                continue;
            const auto s = score(i);
            if (s > best) { second = best; best = s; candidate = i; }
            else second = std::max(second, s);
        }
        if (best >= .85 && best - second > .1) a->peak = candidate;
    }
    if (std::abs(a->peak - b->peak) > maxLag) return {};
    const bool refined = a->peak != first;
    return swapped ? ArrivalPair {*b,*a,refined} : ArrivalPair {*a,*b,refined};
}
}
