#pragma once
#include "JuceIncludes.h"
#include <array>
#include <functional>
#include <vector>

namespace xtc::spatial
{
// Acoustic magnitudes, not equal-loudness adjustments or a coupler conversion.
// Metadata is a provenance declaration, not verification of the physical setup.
struct FrontalReferenceCurve
{
    std::vector<double> frequencyHz, db;
};
struct FrontalReferenceMeasurement
{
    juce::String measurementId, listenerId, referenceId, microphoneChainId, gainReferenceId;
    juce::String role, evidence, sourceDescription;
    std::array<FrontalReferenceCurve, 2> ears; // Explicit LEFT, RIGHT; never inferred.
};
struct FrontalHeadphoneReference
{
    FrontalReferenceMeasurement frontal, headphone;
};
struct FrontalReferenceBanks
{
    std::array<std::vector<double>, 3> measuredDb, targetDb; // Common, LEFT, RIGHT.
    double coverageLowHz = 0, coverageHighHz = 0;
};

juce::var serialiseFrontalMeasurement (const FrontalReferenceMeasurement&);
bool deserialiseFrontalMeasurement (const juce::var&, FrontalReferenceMeasurement&, juce::String& error);
bool readFrontalMeasurement (const juce::File&, FrontalReferenceMeasurement&, juce::String& error,
                            const std::function<bool()>& shouldCancel = {});
juce::var serialiseFrontalReference (const FrontalHeadphoneReference&);
bool deserialiseFrontalReference (const juce::var&, FrontalHeadphoneReference&, juce::String& error);
bool validateFrontalReference (const FrontalHeadphoneReference&, juce::String& error);
bool sampleFrontalReference (const FrontalHeadphoneReference&, const std::vector<double>& frequencyHz,
                            double lowHz, double highHz, FrontalReferenceBanks&, juce::String& error,
                            const std::function<bool()>& shouldCancel = {});
// Call after smoothing. One scalar per PAIR, never independent ear normalization.
// Preserves LEFT-RIGHT dB differences; removes absolute SPL / common broadband gain.
bool normaliseFrontalReferenceBanks (FrontalReferenceBanks&, const std::vector<double>& frequencyHz,
                                    double lowHz, double highHz, double& measuredReferenceDb,
                                    double& targetReferenceDb, juce::String& error);
}
