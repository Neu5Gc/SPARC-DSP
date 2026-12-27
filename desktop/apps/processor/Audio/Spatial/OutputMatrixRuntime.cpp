#include "OutputMatrixRuntime.h"

namespace xtc::spatial
{
void OutputMatrixRuntime::restore(const Matrices& accepted, Matrices& retiredCurrent, Matrices& retiredPrevious)
{
    retiredCurrent=std::move(current);retiredPrevious=std::move(previous);
    current=accepted;previousLegacyValid=false;mix=1.0f;warmup=0;
    failure.store(Fault::none);
}
bool OutputMatrixRuntime::canInstall(const Matrices& candidate,juce::String& error) const
{
    if(transitionActive()){error="An output-matrix transition is still completing. Apply again shortly.";return false;}
    if(candidate&&(candidate==current||candidate==previous)){error="This output-matrix generation is already installed.";return false;}
    return true;
}
bool OutputMatrixRuntime::install(const Matrices& candidate, const SpatialOutputRouter& legacy,
                                 bool audioRunning, Matrices& retired, juce::String& error)
{
    if (transitionActive())
    {
        error = "An output-matrix transition is still completing. Apply again shortly.";
        return false;
    }
    if (candidate && (candidate == current || candidate == previous))
    {
        error = "This output-matrix generation is already installed.";
        return false;
    }
    // Do not overwrite the last owner of a retired object under the Engine lock.
    if (retired)
    {
        error = "Release the previous retired output matrix before another installation.";
        return false;
    }
    retired = std::move(previous);
    previous = std::move(current);
    // Keep the caller's owner alive on rejection and through lock release.
    current = candidate;
    previousLegacy = legacy;
    previousLegacyValid = legacy.isEnabled();
    mix = current && audioRunning && (previous || previousLegacyValid) ? 0.0f : 1.0f;
    warmup = current ? current->warmupSamples() : 0;
    failure.store(Fault::none);
    error.clear();
    return true;
}

OutputMatrixRuntime::Matrices OutputMatrixRuntime::accepted(bool pairedGraphPending) const
{
    return acceptedSlot(pairedGraphPending);
}

const OutputMatrixRuntime::Matrices& OutputMatrixRuntime::acceptedSlot(bool pairedGraphPending) const noexcept
{
    // The paired graph can still be pending after this matrix was restored.
    // Its previous slot is empty; the restored current matrix is authoritative.
    if (fault() == Fault::previousRestored)
        return current;
    const bool pending = mix < 1.0f || pairedGraphPending || fault() == Fault::candidateFailed;
    return pending ? previous : current;
}

OutputMatrixRuntime::Matrices OutputMatrixRuntime::rollback(SpatialOutputRouter& legacy, bool matrixFailure)
{
    // A matrix failure may be reclaimed before its paired graph fails. The
    // second notification belongs to the same transaction, not a new rollback.
    if (fault() == Fault::previousRestored && !previous)
        return {};
    const bool matrixAlsoFailed = fault() == Fault::candidateFailed;
    auto retired = std::move(current);
    current = std::move(previous);
    if (matrixFailure && previousLegacyValid)
        legacy = previousLegacy;
    if (!matrixFailure)
        previousLegacyValid = false;
    mix = 1.0f;
    warmup = 0;
    if (matrixFailure || matrixAlsoFailed)
        failure.store(Fault::previousRestored);
    return retired;
}

OutputMatrixRuntime::Matrices OutputMatrixRuntime::reclaim(bool pairedGraphPending)
{
    if (pairedGraphPending || mix < 1.0f)
        return {};
    previousLegacyValid = false;
    return std::move(previous);
}

OutputMatrixRuntime::Matrices OutputMatrixRuntime::resetForDevice()
{
    if (current)
        current->reset();
    auto retired = std::move(previous);
    previousLegacyValid = false;
    mix = 1.0f;
    warmup = 0;
    failure.store(Fault::none);
    return retired;
}

void OutputMatrixRuntime::resetInputHistory() noexcept
{
    if(current)current->reset();
    if(previous)previous->reset();
}

void OutputMatrixRuntime::render(const float* const* feeds, juce::AudioBuffer<float>& destination,
                                 int samples, float step, bool pairedGraphFailed) noexcept
{
    destination.clear();
    if (!current)
        return;
    if (samples < 0 || samples > destination.getNumSamples())
    {
        failure.store(Fault::candidateFailed);
        return;
    }
    if (pairedGraphFailed)
        mix = 0.0f;
    const bool nowOk = current->process(feeds, samples);
    const bool oldOk = previous && previous->process(feeds, samples);
    if (!nowOk)
    {
        mix = 0.0f;
        failure.store(Fault::candidateFailed, std::memory_order_release);
    }
    const int channels = juce::jmin(destination.getNumChannels(), current->output().getNumChannels());
    std::array<float, outputRoutingWidth> legacyFeeds{};
    for (int n = 0; n < samples; ++n)
    {
        if (nowOk && !pairedGraphFailed && warmup == 0)
            mix = juce::jmin(1.0f, mix + step);
        if (previousLegacyValid)
        {
            for (int c = 0; c < outputRoutingWidth; ++c)
                legacyFeeds[(size_t)c] = feeds && feeds[c] ? feeds[c][n] : 0.0f;
            previousLegacy.render(legacyFeeds, destination.getArrayOfWritePointers(), channels, n, step);
        }
        for (int c = 0; c < channels; ++c)
        {
            const float old = oldOk && c < previous->output().getNumChannels()
                ? previous->output().getSample(c, n)
                : previousLegacyValid ? destination.getSample(c, n) : 0.0f;
            const float now = nowOk ? current->output().getSample(c, n) : 0.0f;
            destination.setSample(c, n, oldOk || previousLegacyValid ? old * (1.0f - mix) + now * mix : now);
        }
        if (warmup > 0)
            --warmup;
    }
}
}
