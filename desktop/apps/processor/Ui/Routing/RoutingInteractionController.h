#pragma once

#include "JuceIncludes.h"

#include "Routing/RoutingModel.h"

#include <memory>
#include <vector>

namespace xtc
{
class RoutingComponent;

class RoutingInteractionController final
{
public:
    explicit RoutingInteractionController (RoutingComponent& ownerToUse);

    void chooseConvolutionFile (ChannelLayer layer, int channelIndex);
    void chooseHardwareOutputMultichannelConvolution (std::vector<int> outputIndices, std::function<bool()> current = {}, std::function<void()> installed = {});
    void openPeqEditor (ChannelLayer layer, int channelIndex);

private:
    RoutingComponent& owner;
    std::unique_ptr<juce::FileChooser> pendingFileChooser;
};
} // namespace xtc
