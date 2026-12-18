#include "PreparedBusStage.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <new>
#include <utility>

namespace xtc::spatial
{
struct PreparedBusStage::State
{
    Design design;
    MimoConvolver first, second;
    std::unique_ptr<MimoPluginHost> plugin;
    juce::AudioBuffer<float> inputCopy, firstOutput, pluginOutput;
    Diagnostics info;
    bool fault = false;
};

PreparedBusStage::PreparedBusStage() = default;
PreparedBusStage::~PreparedBusStage() = default;
PreparedBusStage::PreparedBusStage (PreparedBusStage&&) noexcept = default;
PreparedBusStage& PreparedBusStage::operator= (PreparedBusStage&&) noexcept = default;

bool PreparedBusStage::prepare (Design design, int blockSize,
                                std::unique_ptr<MimoPluginHost> preparedPlugin,
                                std::string& error)
{
    error.clear();
    const auto reject = [&error] (const char* reason) { error = reason; return false; };
    if (design.inputChannels < 1 || design.inputChannels > MimoConvolver::maxChannels
        || design.outputChannels < 1 || design.outputChannels > MimoConvolver::maxChannels
        || blockSize < 1 || blockSize > MimoConvolver::maxBlockSize)
        return reject ("Bus stage requires 1-32 channels and a 1-8192-sample block capacity.");
    if (design.mode != Mode::bypass && design.mode != Mode::routingOnly && design.mode != Mode::plugin)
        return reject ("Bus stage mode is invalid.");

    if (design.mode == Mode::plugin)
    {
        if (design.pluginInputChannels < 1 || design.pluginInputChannels > MimoConvolver::maxChannels
            || design.pluginOutputChannels < 1 || design.pluginOutputChannels > MimoConvolver::maxChannels)
            return reject ("Bus stage plugin port counts must be between 1 and 32.");
        if (! preparedPlugin || ! preparedPlugin->instance()
            || preparedPlugin->inputCount() != design.pluginInputChannels
            || preparedPlugin->outputCount() != design.pluginOutputChannels
            || preparedPlugin->hasFault())
            return reject ("Bus stage requires a healthy, prepared plugin with matching ports.");
    }
    else if (preparedPlugin)
        return reject ("Bypass/routing-only mode cannot install an active plugin host.");

    try
    {
        auto candidate = std::make_unique<State>();
        candidate->design = std::move (design);
        candidate->info.mode = candidate->design.mode;
        candidate->info.inputChannels = candidate->design.inputChannels;
        candidate->info.outputChannels = candidate->design.outputChannels;
        candidate->info.maximumBlockSize = blockSize;
        candidate->info.pluginInputChannels = candidate->design.pluginInputChannels;
        candidate->info.pluginOutputChannels = candidate->design.pluginOutputChannels;
        candidate->inputCopy.setSize (candidate->design.inputChannels, blockSize, false, true, true);
        candidate->info.allocatedBufferBytes = (std::size_t) candidate->design.inputChannels
            * (std::size_t) blockSize * sizeof (float);

        if (candidate->design.mode == Mode::routingOnly)
        {
            if (! candidate->first.prepare (candidate->design.inputChannels,
                                            candidate->design.outputChannels, blockSize,
                                            candidate->design.routes, error))
                return false;
            candidate->info.firstMatrix = candidate->first.resources();
        }
        else if (candidate->design.mode == Mode::plugin)
        {
            if (! candidate->first.prepare (candidate->design.inputChannels,
                                            candidate->design.pluginInputChannels, blockSize,
                                            candidate->design.beforePlugin, error)
                || ! candidate->second.prepare (candidate->design.pluginOutputChannels,
                                                 candidate->design.outputChannels, blockSize,
                                                 candidate->design.afterPlugin, error))
                return false;
            candidate->firstOutput.setSize (candidate->design.pluginInputChannels, blockSize, false, true, true);
            candidate->pluginOutput.setSize (candidate->design.pluginOutputChannels, blockSize, false, true, true);
            candidate->info.allocatedBufferBytes +=
                (std::size_t) (candidate->design.pluginInputChannels + candidate->design.pluginOutputChannels)
                    * (std::size_t) blockSize * sizeof (float);
            candidate->plugin = std::move (preparedPlugin);
            candidate->info.pluginLatencySamples = candidate->plugin->latencySamples();
            candidate->info.secondMatrix = candidate->second.resources();
        }
        candidate->info.firstMatrix = candidate->first.resources();
        candidate->info.allocatedBufferBytes += candidate->info.firstMatrix.allocatedBytes
                                               + candidate->info.secondMatrix.allocatedBytes;
        if (candidate->info.allocatedBufferBytes > maxStageBufferBytes)
        {
            candidate->info.allocatedBufferBytes -= candidate->info.firstMatrix.allocatedBytes
                                                  + candidate->info.secondMatrix.allocatedBytes;
            candidate->first.disableMulticore();
            candidate->second.disableMulticore();
            candidate->info.firstMatrix = candidate->first.resources();
            candidate->info.secondMatrix = candidate->second.resources();
            candidate->info.allocatedBufferBytes += candidate->info.firstMatrix.allocatedBytes
                                                  + candidate->info.secondMatrix.allocatedBytes;
        }
        if (candidate->info.allocatedBufferBytes > maxStageBufferBytes)
            return reject ("Bus stage exceeds its 128 MiB prepared-buffer budget.");
        candidate->info.latencySamples = candidate->first.latencySamples()
            + candidate->info.pluginLatencySamples + candidate->second.latencySamples();
        // The convolver owns transformed coefficients. Do not retain a second
        // copy of up to 1024 long per-cell FIRs in the realtime state.
        std::vector<Path>().swap (candidate->design.routes);
        std::vector<Path>().swap (candidate->design.beforePlugin);
        std::vector<Path>().swap (candidate->design.afterPlugin);
        state.swap (candidate);
        invalidCallFault = false;
        return true;
    }
    catch (const std::bad_alloc&)
    {
        return reject ("Bus stage could not allocate its prepared buffers.");
    }
}

void PreparedBusStage::disableMulticore() noexcept
{
    if (! state) return;
    state->info.allocatedBufferBytes -= state->info.firstMatrix.allocatedBytes + state->info.secondMatrix.allocatedBytes;
    state->first.disableMulticore();
    state->second.disableMulticore();
    state->info.firstMatrix = state->first.resources();
    state->info.secondMatrix = state->second.resources();
    state->info.allocatedBufferBytes += state->info.firstMatrix.allocatedBytes + state->info.secondMatrix.allocatedBytes;
}

void PreparedBusStage::reset() noexcept
{
    invalidCallFault = false;
    if (! state)
        return;
    state->first.reset();
    state->second.reset();
    state->inputCopy.clear();
    state->firstOutput.clear();
    state->pluginOutput.clear();
    state->fault = false;
    if (state->plugin)
        try { state->plugin->reset(); }
        catch (...) { state->fault = true; }
}

bool PreparedBusStage::process (const float* const* inputs, int inputChannels,
                                float* const* outputs, int outputChannels, int samples) noexcept
{
    if (! state || inputChannels != state->design.inputChannels
        || outputChannels != state->design.outputChannels
        || samples < 0 || samples > state->info.maximumBlockSize
        || (samples > 0 && outputs == nullptr))
    {
        invalidCallFault = true;
        return false;
    }
    if (samples == 0)
        return true;
    // Validate all destination spans before touching audio or stream history.
    for (int channel = 0; channel < outputChannels; ++channel)
    {
        if (outputs[channel] == nullptr)
        {
            invalidCallFault = true;
            return false;
        }
        const auto begin = reinterpret_cast<std::uintptr_t> (outputs[channel]);
        const auto length = (std::size_t) samples * sizeof (float);
        if (begin > std::numeric_limits<std::uintptr_t>::max() - length)
        {
            invalidCallFault = true;
            return false;
        }
        const auto end = begin + length;
        for (int other = 0; other < channel; ++other)
        {
            const auto otherBegin = reinterpret_cast<std::uintptr_t> (outputs[other]);
            const auto otherEnd = otherBegin + length;
            if (begin < otherEnd && otherBegin < end)
            {
                invalidCallFault = true;
                return false;
            }
        }
    }
    if (invalidCallFault || state->fault)
    {
        for (int channel = 0; channel < outputChannels; ++channel)
            std::fill_n (outputs[channel], samples, 0.0f);
        return false;
    }
    for (int channel = 0; channel < inputChannels; ++channel)
    {
        auto* copy = state->inputCopy.getWritePointer (channel);
        const auto* source = inputs != nullptr ? inputs[channel] : nullptr;
        if (source != nullptr)
            for (int n = 0; n < samples; ++n)
            {
                if (! std::isfinite (source[n]))
                {
                    state->fault = true;
                    for (int out = 0; out < outputChannels; ++out)
                        std::fill_n (outputs[out], samples, 0.0f);
                    return false;
                }
                copy[n] = source[n];
            }
        else
            std::fill_n (copy, samples, 0.0f);
    }

    bool ok = true;
    const auto mode = state->design.mode;
    if (mode == Mode::bypass)
    {
        for (int channel = 0; channel < outputChannels; ++channel)
            if (channel < inputChannels)
                std::copy_n (state->inputCopy.getReadPointer (channel), samples, outputs[channel]);
            else
                std::fill_n (outputs[channel], samples, 0.0f);
    }
    else if (mode == Mode::routingOnly)
        ok = state->first.process (state->inputCopy.getArrayOfReadPointers(), inputChannels,
                                   outputs, outputChannels, samples);
    else
    {
        ok = state->first.process (state->inputCopy.getArrayOfReadPointers(), inputChannels,
                                   state->firstOutput.getArrayOfWritePointers(),
                                   state->design.pluginInputChannels, samples);
        if (ok)
            ok = state->plugin->process (state->firstOutput, state->pluginOutput, samples);
        if (ok)
            ok = state->second.process (state->pluginOutput.getArrayOfReadPointers(),
                                        state->design.pluginOutputChannels, outputs,
                                        outputChannels, samples);
    }
    if (! ok)
    {
        state->fault = true;
        for (int channel = 0; channel < outputChannels; ++channel)
            std::fill_n (outputs[channel], samples, 0.0f);
    }
    return ok;
}

bool PreparedBusStage::isPrepared() const noexcept { return state != nullptr; }
bool PreparedBusStage::hasFault() const noexcept { return invalidCallFault || (state && state->fault); }
int PreparedBusStage::inputCount() const noexcept { return state ? state->design.inputChannels : 0; }
int PreparedBusStage::outputCount() const noexcept { return state ? state->design.outputChannels : 0; }
int PreparedBusStage::maximumBlockSize() const noexcept { return state ? state->info.maximumBlockSize : 0; }
int PreparedBusStage::latencySamples() const noexcept { return state ? state->info.latencySamples : 0; }
MimoPluginHost* PreparedBusStage::pluginHost() const noexcept { return state ? state->plugin.get() : nullptr; }
PreparedBusStage::Diagnostics PreparedBusStage::diagnostics() const noexcept
{
    auto result = state ? state->info : Diagnostics {};
    result.fault = hasFault();
    return result;
}
} // namespace xtc::spatial
