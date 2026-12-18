#pragma once

#include "Brir/BrirData.h"
#include "Math/ComplexMatrix2x2.h"

#include <memory>
#include <vector>

namespace xtc::design
{
class XtcDesignContext
{
public:
    static std::shared_ptr<XtcDesignContext> createFromBrir (const xtc::BrirData&);

    double getSampleRate() const noexcept;
    int getFftSize() const noexcept;
    double getNyquistHz() const noexcept;
    double getMeasurementNormalisationGain() const noexcept;

    xtc::ComplexMatrix2x2 sampleTransferMatrix (double frequencyHz) const;
    xtc::ComplexMatrix2x2 sampleTransferMatrixBand (double lowerFrequencyHz,
                                                    double upperFrequencyHz) const;
    double frequencyForBin (int bin) const noexcept;

private:
    double sampleRate = 0.0;
    int fftSize = 0;
    double measurementNormalisationGain = 1.0;
    std::vector<xtc::ComplexMatrix2x2> spectra;
};
} // namespace xtc::design
