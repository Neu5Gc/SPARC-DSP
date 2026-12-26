#pragma once
#include <array>
#include <functional>
#include <string>
#include <vector>
namespace acoustic {
struct BrirVoicingSettings {
    int mode=0; // 0 original, 1 tight, 2 original-room ambience, 3 donor-room ambience
    bool directMinimumPhase=true;
    double bassHz=100, directWindowMs=3, bassGainDb=0, ambienceGainDb=0, decayMs=600;
};
struct BrirVoicingInput {
    std::string id;
    std::array<std::vector<float>,2> ears;
    // Already aligned, absolute sample positions at 48 kHz. At least 32 samples of lead are required.
    std::array<double,2> directSamples{};
    bool excluded=false;
};
struct BrirVoicingQa {
    std::string report;
    double bassItdSamples=0,preEnergyBeforeDb=-300,preEnergyAfterDb=-300,lateEnergyChangeDb=0;
    double lateIaccBefore=0,lateIaccAfter=0,directMagnitudeErrorDb=0;
    bool phaseApplied=false;
};
struct BrirVoicingResult {
    std::vector<BrirVoicingInput> responses;
    std::vector<BrirVoicingQa> qa;
    double commonLevelDb=0;
    int addedDelaySamples=0;
    std::string report,error;
    bool cancelled=false;
    explicit operator bool()const{return error.empty()&&!cancelled&&!responses.empty();}
};
bool validBrirVoicingSettings(const BrirVoicingSettings&,std::string& error);
// Offline only. Supply one matched stereo pair per direction.
// Same causal LR4 crossover for both ears. No bulk FIR centring delay, but IIR
// group delay is frequency-dependent. Direct-only minimum-phase approximation
// is accepted as a stereo pair only when its truncated magnitude remains close.
// Later measured reflections are retained above bass crossover. Mode 2 retains
// the late bass of the same measured pair with a decay envelope.
BrirVoicingResult voiceBrirSet(const std::vector<BrirVoicingInput>&,const BrirVoicingSettings&,
    const std::function<bool()>& cancel={});
// Mode 3 only. Arrival coordinates are per-ear samples at 48 kHz.
// The same donor and level scale are used for the entire set.
BrirVoicingResult voiceBrirSetWithDonor(const std::vector<BrirVoicingInput>&,
    const BrirVoicingSettings&, const BrirVoicingInput& donor,
    const std::function<bool()>& cancel={});
}
