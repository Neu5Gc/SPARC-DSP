#pragma once

#include "PreparedOutputMatrices.h"
#include "SpatialOutputRouter.h"
#include <atomic>

namespace xtc::spatial
{
/** Owns one C/D replacement transaction, independently of devices and UI.

    All methods except fault() are serialized by the owner's callback lock or
    a stopped-device lifecycle. render() alone runs in the audio callback and
    never allocates, resizes, locks or releases ownership. Control methods return
    retired objects so their final destruction occurs after the lock is released.
    A paired spatial graph tells accepted()/reclaim() whether its rollback is
    still pending; this class does not own that graph or Stereo XTC.
*/
class OutputMatrixRuntime final
{
public:
    using Matrices = std::shared_ptr<PreparedOutputMatrices>;
    enum class Fault { none = 0, candidateFailed = 1, previousRestored = 2 };

    bool install(const Matrices& candidate, const SpatialOutputRouter& legacy,
                 bool audioRunning, Matrices& retired, juce::String& error);
    bool canInstall(const Matrices& candidate,juce::String& error) const;
    // Restore a retained, previously accepted generation at a completed mute.
    // The owner validates device capacity and keeps both retirees off the lock.
    void restore(const Matrices&, Matrices& retiredCurrent, Matrices& retiredPrevious);
    Matrices rollback(SpatialOutputRouter& legacy, bool matrixFailure);
    Matrices reclaim(bool pairedGraphPending);
    Matrices resetForDevice();
    // Callback-only input boundary; retain both installed transition owners.
    void resetInputHistory() noexcept;

    // Validation/capacity and routing revision checks remain with the Engine.
    // A null candidate is allowed when switching to a legacy spatial graph.
    bool transitionActive() const noexcept { return (previous || previousLegacyValid) && mix < 1.0f; }
    bool hasMatrices() const noexcept { return current != nullptr; }
    int warmupSamplesRemaining() const noexcept {return warmup;}
    int finiteHistorySamples() const noexcept { return current ? current->warmupSamples() : 0; }
    int latencySamples() const noexcept {return current?current->latencySamples():0;}
    // Callback only. Use as an identity token, never retain or dereference.
    const PreparedOutputMatrices* acceptedIdentity(bool pending) const noexcept { return acceptedSlot(pending).get(); }
    Matrices accepted(bool pairedGraphPending) const;
    Fault fault() const noexcept { return failure.load(); }

    // Caller supplies prepared storage; unused output channels are cleared.
    void render(const float* const* feeds, juce::AudioBuffer<float>& destination,
                int samples, float fadeStep, bool pairedGraphFailed) noexcept;

private:
    const Matrices& acceptedSlot(bool pairedGraphPending) const noexcept;
    Matrices current, previous;
    SpatialOutputRouter previousLegacy;
    bool previousLegacyValid = false;
    float mix = 1.0f;
    int warmup = 0;
    std::atomic<Fault> failure { Fault::none };
};
}
