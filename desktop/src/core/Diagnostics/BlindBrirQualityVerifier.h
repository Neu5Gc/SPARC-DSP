#pragma once
namespace xtc::diagnostics
{
class BlindBrirQualityVerifier final
{
  public:
    enum Issue
    {
        Invalid = -2,
        Clean = 0,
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
    };
    // Interleaved stereo IR at 44.1 or 48 kHz. Side +1 left, -1 right,
    // 0 unknown (disables swap detection). Check padding only for ungated IRs.
    // Disjoint scratch holds 2*n doubles. Only swap and relative polarity
    // yield candidates. Left is the polarity anchor.
    static Result verify(const double *x, int n, int fs, int side = 0, double *scratch = nullptr,
                         bool checkPadding = false) noexcept;
};
} // namespace xtc::diagnostics
