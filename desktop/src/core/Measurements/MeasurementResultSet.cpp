#include "MeasurementResultSet.h"

#include <algorithm>
#include <cmath>
#include <iterator>

namespace xtc::measurements
{
juce::String measurementPathStableId (MeasurementPathKey key)
{
    const auto domain = key.target.domain == MeasurementTargetDomain::processorInput
        ? "processor-input" : "hardware-output";
    const auto receiver = key.receiver == MeasurementReceiverRole::leftEar
        ? "left-ear"
        : key.receiver == MeasurementReceiverRole::rightEar
            ? "right-ear" : "omnidirectional";
    return juce::String (domain) + ":" + juce::String (key.target.logicalIndex)
         + ":" + receiver;
}

namespace
{
bool isValidTarget (MeasurementTargetKey target) noexcept
{
    return target.logicalIndex >= 0;
}

int receiverOrder (const MeasurementPath& path) noexcept
{
    if (path.key.target.domain == MeasurementTargetDomain::hardwareOutput)
        return path.key.receiver == MeasurementReceiverRole::omnidirectionalMicrophone ? 0
             : path.key.receiver == MeasurementReceiverRole::leftEar ? 1 : 2;

    // Processor inputs 0 and 1 conventionally represent left and right playback.
    // This makes the common binaural set LL, LR, RR, RL.
    if (path.key.target.logicalIndex == 1)
        return path.key.receiver == MeasurementReceiverRole::rightEar ? 0
             : path.key.receiver == MeasurementReceiverRole::leftEar ? 1 : 2;
    return path.key.receiver == MeasurementReceiverRole::leftEar ? 0
         : path.key.receiver == MeasurementReceiverRole::rightEar ? 1 : 2;
}

bool displayLess (const MeasurementPath& left, const MeasurementPath& right) noexcept
{
    if (left.key.target.domain != right.key.target.domain)
        return left.key.target.domain == MeasurementTargetDomain::processorInput;
    if (left.key.target.logicalIndex != right.key.target.logicalIndex)
        return left.key.target.logicalIndex < right.key.target.logicalIndex;
    return receiverOrder (left) < receiverOrder (right);
}

bool exportLess (const MeasurementPath& left, const MeasurementPath& right) noexcept
{
    if (left.key.target.domain != right.key.target.domain)
        return left.key.target.domain == MeasurementTargetDomain::processorInput;
    if (left.key.target.logicalIndex != right.key.target.logicalIndex)
        return left.key.target.logicalIndex < right.key.target.logicalIndex;

    // The plot uses LL, LR, RR, RL for visual pairing. Export remains the
    // established FLL, FLR, FRL, FRR transfer order expected by BRIR readers.
    return left.key.receiver == MeasurementReceiverRole::leftEar
        && right.key.receiver != MeasurementReceiverRole::leftEar;
}
}

bool MeasurementResultSet::replaceTarget (MeasurementTargetKey target,
                                           std::vector<MeasurementPath> replacement,
                                           juce::String& error)
{
    if (! isValidTarget (target))
    {
        error = "Measurement target has an invalid logical index.";
        return false;
    }

    for (size_t index = 0; index < replacement.size(); ++index)
    {
        const auto& path = replacement[index];
        const auto requiresRoutingOutput = target.domain == MeasurementTargetDomain::hardwareOutput;
        if (path.key.target != target || path.stableLabel.isEmpty()
            || ! std::isfinite (path.sampleRate) || path.sampleRate <= 0.0
            || path.playbackOutputChannel < 0
            || (requiresRoutingOutput && path.routingOutputIndex < 0)
            || path.physicalMicChannel < 0)
        {
            error = "Measurement target replacement contains invalid path metadata.";
            return false;
        }
        if (path.validatedDirectPeakSample < -1
            || path.validatedDirectPeakSample >= (int) path.impulseSamples.size())
        {
            error = "Measurement target replacement contains an invalid direct-arrival anchor.";
            return false;
        }
        if (path.acousticTiming.status == AcousticTimingStatus::referenceAligned
            && (path.outputRole != OutputRole::lfe || !isUsableAcousticTiming (path.acousticTiming)
                || path.validatedDirectPeakSample != -1 || path.impulseWindow.type != ImpulseWindowType::off
                || std::abs (path.acousticTiming.referenceOriginSample) > path.sampleRate * 10.0))
        {
            error = "Reference-aligned LFE requires a finite common origin and the full impulse, without a direct-arrival anchor.";
            return false;
        }
        for (size_t prior = 0; prior < index; ++prior)
            if (replacement[prior].key == path.key)
            {
                error = "Measurement target replacement contains duplicate receiver paths.";
                return false;
            }
    }

    for (auto& incoming : replacement)
        if (const auto* existing = findPath (incoming.key))
        {
            incoming.visible = existing->visible;
            incoming.selectedForExport = existing->selectedForExport;
        }

    auto updated = paths;
    updated.erase (std::remove_if (updated.begin(), updated.end(), [target] (const auto& path)
    {
        return path.key.target == target;
    }), updated.end());
    updated.insert (updated.end(), std::make_move_iterator (replacement.begin()), std::make_move_iterator (replacement.end()));
    paths = std::move (updated);
    displayOrderDirty = true;
    error.clear();
    return true;
}

void MeasurementResultSet::clearTarget (MeasurementTargetKey target)
{
    paths.erase (std::remove_if (paths.begin(), paths.end(), [target] (const auto& path)
    {
        return path.key.target == target;
    }), paths.end());
    displayOrderDirty = true;
}

void MeasurementResultSet::clear() noexcept
{
    paths.clear();
    displayOrderDirty = false;
}

const std::vector<MeasurementPath>& MeasurementResultSet::pathsInDisplayOrder() const
{
    const_cast<MeasurementResultSet*> (this)->rebuildDisplayOrder();
    return paths;
}

std::vector<MeasurementPath> MeasurementResultSet::selectedPathsInDisplayOrder() const
{
    std::vector<MeasurementPath> result;
    for (const auto& path : pathsInDisplayOrder())
        if (path.selectedForExport)
            result.push_back (path);
    return result;
}

std::vector<MeasurementPath> MeasurementResultSet::selectedPathsInExportOrder() const
{
    auto result = selectedPathsInDisplayOrder();
    std::sort (result.begin(), result.end(), exportLess);
    return result;
}

bool MeasurementResultSet::hasSelectedPaths() const noexcept
{
    return std::any_of (paths.begin(), paths.end(), [] (const auto& path) { return path.selectedForExport; });
}

MeasurementPath* MeasurementResultSet::findPath (MeasurementPathKey key) noexcept
{
    const auto found = std::find_if (paths.begin(), paths.end(), [key] (const auto& path) { return path.key == key; });
    return found == paths.end() ? nullptr : &*found;
}

const MeasurementPath* MeasurementResultSet::findPath (MeasurementPathKey key) const noexcept
{
    const auto found = std::find_if (paths.begin(), paths.end(), [key] (const auto& path) { return path.key == key; });
    return found == paths.end() ? nullptr : &*found;
}

void MeasurementResultSet::rebuildDisplayOrder()
{
    if (! displayOrderDirty)
        return;
    std::sort (paths.begin(), paths.end(), displayLess);
    displayOrderDirty = false;
}
} // namespace xtc::measurements
