#pragma once
namespace xtc::diagnostics
{
class BrirQualityVerifier final
{
  public:
    enum Issue
    {
        Invalid = -2,
        Unknown = -1,
        Clean,
        Swap,
        Inverted,
        Clip,
        Noise,
        Burst,
        Fit,
        Delay,
        DC
    };
    struct Result
    {
        Issue issue;
        int repairedFrames;
        const char *guidance;
    };
    // Interleaved stereo. Optional disjoint scratch holds 2*n doubles.
    // Use only repairedFrames from scratch. Without a reference, screening is limited.
    static Result verify(const double *x, int n, const double *reference = nullptr, int frames = 0,
                         double *scratch = nullptr) noexcept;
};
} // namespace xtc::diagnostics
