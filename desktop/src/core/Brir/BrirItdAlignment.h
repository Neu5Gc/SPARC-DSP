#pragma once

#include "Brir/BrirData.h"
#include "JuceIncludes.h"

#include <array>
#include <memory>
#include <vector>

namespace xtc
{
struct BrirItdInfo
{
    bool valid = false;
    bool leftDirectPeakWindowed = false;
    bool rightDirectPeakWindowed = false;
    int fllPeakSample = 0;
    int flrPeakSample = 0;
    int frlPeakSample = 0;
    int frrPeakSample = 0;
    bool leftCrossPeakWindowed = false;
    bool rightCrossPeakWindowed = false;
    double leftDirectPeakRelativeDb = 0.0;
    double rightDirectPeakRelativeDb = 0.0;
    double leftCrossPeakRelativeDb = 0.0;
    double rightCrossPeakRelativeDb = 0.0;
    double leftItdSamples = 0.0;
    double rightItdSamples = 0.0;
    double averageItdSamples = 0.0;
    double deltaSamples = 0.0;
    double leftItdUs = 0.0;
    double rightItdUs = 0.0;
    double averageItdUs = 0.0;
    double deltaUs = 0.0;
    bool averagingApplied = false;
    juce::String warning;
};

struct BrirItdAnalysisOptions
{
    int expectedDirectPeakSample = -1;
    int directPeakSearchRadiusSamples = 256;
    std::array<int, 2> speakerDirectSamples { -1, -1 };

    int expectedForSpeaker (size_t speaker) const noexcept
    {
        return speakerDirectSamples[speaker] >= 0 ? speakerDirectSamples[speaker] : expectedDirectPeakSample;
    }
};

BrirItdInfo analyseBrirItd (const std::array<std::vector<float>, 4>& channels, double sampleRate);
BrirItdInfo analyseBrirItd (const std::array<std::vector<float>, 4>& channels,
                            double sampleRate,
                            const BrirItdAnalysisOptions& options);
BrirItdInfo analyseBrirItd (const BrirData& brir);

std::shared_ptr<BrirData> createDesignBrirWithAveragedLeftRightItd (const BrirData& source,
                                                                    juce::String sourceName,
                                                                    BrirItdInfo* appliedInfo = nullptr,
                                                                    BrirItdAnalysisOptions options = {});
}
