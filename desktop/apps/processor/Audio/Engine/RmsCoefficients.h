#pragma once
#include "Spatialization/RmsFirBank.h"
#include <vector>
#include <memory>
namespace xtc {struct LowbandMimoArtifact;struct MonoCorrectionProfile;}
namespace xtc::spatial
{
struct RmsOutputFir { std::vector<float> taps; double sampleRate=48000; };
struct MimoRmsReference
{
    std::shared_ptr<const xtc::LowbandMimoArtifact> artifact;
    std::vector<int> inputs,outputs;
};
}
