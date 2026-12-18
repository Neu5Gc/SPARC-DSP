#pragma once
#include "SphericalHrtfBank.h"

namespace xtc::spatial
{
/** Experimental MCA-inspired auditory-band magnitude correction. Not a replica
    of SUpDEq: 41 normalized analytic fourth-order gammatone power weights, local
    bilinear band-log interpolation, linear frequency interpolation, and an
    explicit measured-anchor confidence taper. No SH aliasing cutoff or gain
    limiter. All preparation/queries allocate and FFT: offline/control workers
    ONLY. No app/default/archive policy selects this experimental object. */
class AuditoryHrtfRefiner final
{
public:
    struct Build
    {
        std::shared_ptr<const AuditoryHrtfRefiner> refiner;
        juce::String error;
        explicit operator bool() const noexcept { return refiner != nullptr; }
    };
    struct Result
    {
        ContinuousHrtfField::Query query;
        double fraction = 0, baselineEdge = 0, candidateEdge = 0, acceptedEdge = 0;
        double anchorConfidence = 0, maxCorrectionDb = 0;
        bool limited = false;
        explicit operator bool() const noexcept { return bool(query); }
    };
    static Build create(std::shared_ptr<const SphericalHrtfBank>, const std::function<bool()>& cancel = {});
    Result query(double azimuth,double elevation) const;
    size_t additionalBytes() const noexcept;
    static constexpr double edgeLimit = 1.e-5;
    static constexpr int bands = 41;
private:
    using BandPair = std::array<std::array<float,bands>,2>;
    std::shared_ptr<const SphericalHrtfBank> bank;
    std::array<double,bands> centres{};
    std::vector<float> kernel;
    std::vector<BandPair> nodeLogPower;
};
}
