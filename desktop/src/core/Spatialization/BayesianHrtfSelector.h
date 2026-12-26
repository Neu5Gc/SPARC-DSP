#pragma once

#include <array>
#include <cstddef>

namespace xtc::spatial
{
// One control-thread session. Storage is borrowed, with no allocation or locking.
// The host handles playback and the 60 s timer. Save result() at 6 and 8 answers
// so a timeout can use the last completed checkpoint.
class BayesianHrtfSelector
{
public:
    static constexpr int dimensions = 6;
    static constexpr int maxQuestions = 8;
    static constexpr int maxBlendProfiles = 8;
    static constexpr int taps = 512;
    using Features = std::array<double, dimensions>;
    using Pair = std::array<int, 2>;
    using Spectrum = std::array<double, taps / 2 + 1>;
    using Impulse = std::array<double, taps>;

    // Prepare once on the setup thread. Keep the N features, M pairs and two
    // disjoint M*N tables alive and immutable for all attached sessions.
    class Catalog
    {
    public:
        // likelihood[q*N+i] is P(prefer A | profile i). entropyStorage has
        // the same layout. Both tables must have tableSize elements. As in
        // training, probabilities are in [0.19, 0.81] and |features| <= 100.
        bool prepare(const Features* features, int profiles, const Pair* pairs, int questions,
                     const double* likelihood, double* entropyStorage, std::size_t tableSize) noexcept;

    private:
        friend class BayesianHrtfSelector;
        int n = 0, m = 0;
        const Features* z = nullptr;
        const Pair* ab = nullptr;
        const double* probability = nullptr;
        const double* entropy = nullptr;
    };

    struct Recommendation
    {
        int count = 0;
        std::array<int, maxBlendProfiles> ids {};
        std::array<double, maxBlendProfiles> weights {};
    };

    BayesianHrtfSelector() = default;
    BayesianHrtfSelector(const BayesianHrtfSelector&) = delete;
    BayesianHrtfSelector& operator=(const BayesianHrtfSelector&) = delete;

    // Each session owns exclusive use of N caller-provided doubles until
    // detached or destroyed. A failed prepare leaves the selector inactive.
    bool prepare(const Catalog&, double* posterior, std::size_t capacity) noexcept;
    void reset() noexcept;
    void setConfig(bool includeRisk) noexcept; // true = BALD + EER, restarts session
    int ask() noexcept; // stable pending pair index, -1 if inactive or exhausted
    Pair pendingPair() const noexcept { return pending < 0 ? Pair { -1, -1 } : data.ab[pending]; }
    bool answer(bool preferA) noexcept;
    // Consume a comparison without adding evidence to the posterior.
    bool skip() noexcept;
    int answered() const noexcept { return count-skipped; }
    int completed() const noexcept { return count; }
    Recommendation result(int k = maxBlendProfiles) const noexcept;

    // Setup thread, one direction and ear at a time. Supply one dB spectrum
    // per catalog profile, DC through Nyquist (48 kHz, +/-300 dB). No gain normalization
    // or ITD is applied. Optional BandDepth correction precedes cepstral synthesis.
    static bool blendMinimumPhase(const Recommendation&, const Spectrum* spectra,
                                  int profiles, Impulse& output, bool correctNotch = true) noexcept;

private:
    Catalog data;
    double* p = nullptr;
    std::array<int, maxQuestions> used {};
    int count = 0, skipped = 0, pending = -1;
    bool includeRisk = true;
};
}
