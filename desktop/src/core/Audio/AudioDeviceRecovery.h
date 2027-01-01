#pragma once
#include "JuceIncludes.h"
#include <atomic>
#include <cmath>
#include <cstdint>

namespace xtc
{
// Service only on the message/control thread. Audio/lifecycle callbacks only
// publish counters/flags; no manager queries, allocation, reopening or waiting.
class AudioDeviceRecovery
{
public:
    explicit AudioDeviceRecovery (juce::AudioDeviceManager& m) : manager (m) {}

    void start()
    {
        monitoring = true;
        stableSinceMs = -1.0;
        observedChoice.clear();
        refreshChosenSetup();
        // Publish the same resolved channels, rate and buffer that service()
        // will persist, before the Project takes its first device snapshot.
        // Keep the requested setup intact if the driver has not accepted it.
        const bool ready = matchesChosenSetup();
        if (ready) freezeResolvedSetup();
        allowed.store (ready, std::memory_order_release);
        lastActivityMs = juce::Time::getMillisecondCounterHiRes();
        status = allowed.load() ? "Connected" : "Waiting for selected device";
    }
    void stop() noexcept { monitoring = false; allowed.store (false, std::memory_order_release); }
    bool isMonitoring() const noexcept { return monitoring; }
    bool isAudioAllowed() const noexcept { return ! monitoring || allowed.load (std::memory_order_acquire); }
    void deviceStopped() noexcept { allowed.store (false, std::memory_order_release); }
    void deviceStarting() noexcept { if (monitoring) allowed.store (false, std::memory_order_release); }
    void deviceError() noexcept { fault.store (true, std::memory_order_release); deviceStopped(); }
    void audioCallback() noexcept { callbacks.fetch_add (1, std::memory_order_relaxed); }
    const juce::String& getStatus() const noexcept { return status; }
    int getAttemptCount() const noexcept { return attempts; }
    bool hasConnectionIntent() const noexcept
    {
        return (! wanted.inputDeviceName.isEmpty() && (wanted.useDefaultInputChannels || ! wanted.inputChannels.isZero()))
            || (! wanted.outputDeviceName.isEmpty() && (wanted.useDefaultOutputChannels || ! wanted.outputChannels.isZero()));
    }

    // Control-thread persistence keeps the requested setup even if a rejected
    // driver open changed the manager XML. A fresh explicit user choice wins.
    std::unique_ptr<juce::XmlElement> createStateXml() const
    {
        auto xml = manager.createStateXml();
        if (! monitoring || xml == nullptr || fingerprint (*xml) != observedChoice) return xml;
        xml->removeAttribute ("audioDeviceName");
        xml->setAttribute ("deviceType", wantedType);
        xml->setAttribute ("audioInputDeviceName", wanted.inputDeviceName);
        xml->setAttribute ("audioOutputDeviceName", wanted.outputDeviceName);
        xml->setAttribute ("audioDeviceRate", wanted.sampleRate);
        xml->setAttribute ("audioDeviceBufferSize", wanted.bufferSize);
        if (wanted.useDefaultInputChannels) xml->removeAttribute ("audioDeviceInChans");
        else xml->setAttribute ("audioDeviceInChans", wanted.inputChannels.toString (2));
        if (wanted.useDefaultOutputChannels) xml->removeAttribute ("audioDeviceOutChans");
        else xml->setAttribute ("audioDeviceOutChans", wanted.outputChannels.toString (2));
        return xml;
    }
    int getRequestedOutputChannelCount() const noexcept
    {
        if (wanted.outputDeviceName.isEmpty()) return 0;
        return wanted.useDefaultOutputChannels ? 2 : wanted.outputChannels.countNumberOfSetBits();
    }

    // Returns true when a connection is newly validated or reapplied. The owner
    // then refreshes routing on this same control path. Manual retry is immediate.
    bool service (double nowMs, bool mayReopen, bool force = false)
    {
        if (! monitoring) return false;
        const auto choiceChanged = refreshChosenSetup();
        const auto activity = callbacks.load (std::memory_order_relaxed);
        const auto callbackAdvanced = activity != observedCallbacks;
        const auto activityGap = nowMs < lastActivityMs || nowMs - lastActivityMs > callbackTimeoutMs;
        if (callbackAdvanced || choiceChanged)
        {
            observedCallbacks = activity;
            lastActivityMs = nowMs;
        }
        if (! hasConnectionIntent())
        {
            allowed.store (false, std::memory_order_release);
            nextAttemptMs = 0; attempts = 0; stableSinceMs = -1.0;
            status = "No audio device selected";
            return choiceChanged;
        }
        auto healthy = matchesChosenSetup() && ! fault.load (std::memory_order_acquire);
        if (healthy && lastActivityMs > 0 && nowMs - lastActivityMs > callbackTimeoutMs)
            healthy = false;
        if (healthy && ! force)
        {
            const auto becameReady = ! allowed.exchange (true, std::memory_order_acq_rel);
            freezeResolvedSetup();
            // Reopening is not proof of stability. Retain backoff through brief
            // reconnect/drop cycles, and require observed callback progress over
            // a full stable window. Lifecycle interruptions gate allowed=false;
            // an unobserved gap cannot count as continuous healthy operation.
            if (becameReady || choiceChanged || activityGap) stableSinceMs = -1.0;
            if (callbackAdvanced)
            {
                if (stableSinceMs < 0.0) stableSinceMs = nowMs;
                else if (nowMs - stableSinceMs >= stableWindowMs) attempts = 0;
            }
            nextAttemptMs = 0;
            status = "Connected: " + displayName();
            return becameReady || choiceChanged;
        }
        allowed.store (false, std::memory_order_release);
        stableSinceMs = -1.0;
        // JUCE may temporarily open a default device after device-list changes.
        // Do not accept or retain that unrelated device as the user's selection.
        if (manager.getCurrentAudioDevice() != nullptr && ! matchesIdentity())
            manager.closeAudioDevice();
        if (! mayReopen)
        {
            status = "Recovery waiting for measurement to finish";
            return false;
        }
        if (force) nextAttemptMs = nowMs;
        if (nextAttemptMs == 0 && ! force)
        {
            nextAttemptMs = nowMs + retryDelayMs();
            status = "Connection lost; retrying selected device";
            return false;
        }
        if (nowMs < nextAttemptMs) return false;
        ++attempts;
        nextAttemptMs = nowMs + retryDelayMs();
        juce::AudioIODeviceType* type = nullptr;
        for (auto* candidate : manager.getAvailableDeviceTypes())
            if (candidate->getTypeName() == wantedType) { type = candidate; break; }
        if (type == nullptr)
        {
            status = "Waiting for driver: " + wantedType;
            return false;
        }
        type->scanForDevices();
        if ((! wanted.inputDeviceName.isEmpty() && ! type->getDeviceNames (true).contains (wanted.inputDeviceName))
            || (! wanted.outputDeviceName.isEmpty() && ! type->getDeviceNames (false).contains (wanted.outputDeviceName)))
        {
            status = "Waiting for device: " + displayName();
            return false;
        }
        // Recreate even if the driver claims it is still open/playing: a stalled
        // stream may otherwise make setAudioDeviceSetup return without reopening.
        manager.closeAudioDevice();
        auto xml = manager.createStateXml();
        if (xml == nullptr) xml = std::make_unique<juce::XmlElement> ("DEVICESETUP");
        xml->removeAttribute ("audioDeviceName");
        xml->setAttribute ("deviceType", wantedType);
        xml->setAttribute ("audioInputDeviceName", wanted.inputDeviceName);
        xml->setAttribute ("audioOutputDeviceName", wanted.outputDeviceName);
        xml->setAttribute ("audioDeviceRate", wanted.sampleRate);
        xml->setAttribute ("audioDeviceBufferSize", wanted.bufferSize);
        if (wanted.useDefaultInputChannels) xml->removeAttribute ("audioDeviceInChans");
        else xml->setAttribute ("audioDeviceInChans", wanted.inputChannels.toString (2));
        if (wanted.useDefaultOutputChannels) xml->removeAttribute ("audioDeviceOutChans");
        else xml->setAttribute ("audioDeviceOutChans", wanted.outputChannels.toString (2));
        const auto error = manager.initialise (juce::jmax (wanted.inputChannels.countNumberOfSetBits(), wanted.useDefaultInputChannels ? 2 : 0),
                                               juce::jmax (wanted.outputChannels.countNumberOfSetBits(), wanted.useDefaultOutputChannels ? 2 : 0),
                                               xml.get(), false);
        // Manager writes XML even when a driver silently clamps an unsupported
        // setup. Do not interpret our own attempt as a new user choice.
        if (const auto current = manager.createStateXml()) observedChoice = fingerprint (*current);
        // Only a successful exact configuration may replace our recovery target.
        if (error.isEmpty() && matchesChosenSetup())
        {
            fault.store (false, std::memory_order_release);
            allowed.store (true, std::memory_order_release);
            freezeResolvedSetup();
            if (const auto current = manager.createStateXml()) observedChoice = fingerprint (*current);
            nextAttemptMs = 0; lastActivityMs = nowMs;
            // Start the stability window only with callbacks observed after this
            // successful open, not activity belonging to the previous stream.
            observedCallbacks = callbacks.load (std::memory_order_relaxed);
            status = "Reconnected: " + displayName();
            return true;
        }
        manager.closeAudioDevice();
        status = "Retrying " + displayName() + ": "
               + (error.isNotEmpty() ? error : "requested channels/rate/buffer unavailable");
        return false;
    }

private:
    static constexpr double callbackTimeoutMs = 2500.0;
    static constexpr double stableWindowMs = 10000.0;
    double retryDelayMs() const noexcept
    { return juce::jmin (10000.0, 1000.0 * std::pow (2.0, juce::jmin (attempts, 4))); }
    static juce::String fingerprint (const juce::XmlElement& x)
    {
        juce::String key;
        for (const auto* name : { "deviceType", "audioDeviceName", "audioInputDeviceName", "audioOutputDeviceName", "audioDeviceRate",
                                 "audioDeviceBufferSize", "audioDeviceInChans", "audioDeviceOutChans" })
            key << name << "=" << x.getStringAttribute (name, "<default>") << "\n";
        return key;
    }
    bool refreshChosenSetup()
    {
        const auto xml = manager.createStateXml();
        if (xml == nullptr)
        {
            if (observedChoice.isNotEmpty()) return false;
            wanted = manager.getAudioDeviceSetup();
            wantedType = manager.getCurrentAudioDeviceType();
            return false;
        }
        const auto key = fingerprint (*xml);
        if (key == observedChoice) return false;
        observedChoice = key;
        wantedType = xml->getStringAttribute ("deviceType", manager.getCurrentAudioDeviceType());
        const auto legacyName = xml->getStringAttribute ("audioDeviceName");
        wanted.inputDeviceName = legacyName.isNotEmpty() ? legacyName : xml->getStringAttribute ("audioInputDeviceName");
        wanted.outputDeviceName = legacyName.isNotEmpty() ? legacyName : xml->getStringAttribute ("audioOutputDeviceName");
        wanted.sampleRate = xml->getDoubleAttribute ("audioDeviceRate", 48000.0);
        wanted.bufferSize = xml->getIntAttribute ("audioDeviceBufferSize", 0);
        wanted.useDefaultInputChannels = ! xml->hasAttribute ("audioDeviceInChans");
        wanted.useDefaultOutputChannels = ! xml->hasAttribute ("audioDeviceOutChans");
        wanted.inputChannels.parseString (xml->getStringAttribute ("audioDeviceInChans", "11"), 2);
        wanted.outputChannels.parseString (xml->getStringAttribute ("audioDeviceOutChans", "11"), 2);
        nextAttemptMs = 0; attempts = 0; stableSinceMs = -1.0;
        fault.store (false, std::memory_order_release);
        return true;
    }
    bool matchesIdentity() const
    {
        const auto actual = manager.getAudioDeviceSetup();
        return manager.getCurrentAudioDeviceType() == wantedType
            && actual.inputDeviceName == wanted.inputDeviceName && actual.outputDeviceName == wanted.outputDeviceName;
    }
    bool matchesChosenSetup() const
    {
        auto* device = manager.getCurrentAudioDevice();
        if (device == nullptr || ! device->isOpen() || ! device->isPlaying() || ! matchesIdentity()) return false;
        auto* type = manager.getCurrentDeviceTypeObject();
        if (type == nullptr
            || (! wanted.inputDeviceName.isEmpty() && ! type->getDeviceNames (true).contains (wanted.inputDeviceName))
            || (! wanted.outputDeviceName.isEmpty() && ! type->getDeviceNames (false).contains (wanted.outputDeviceName))) return false;
        const auto actual = manager.getAudioDeviceSetup();
        return (wanted.useDefaultInputChannels || actual.inputChannels == wanted.inputChannels)
            && (wanted.useDefaultOutputChannels || actual.outputChannels == wanted.outputChannels)
            && (wanted.sampleRate <= 0.0 || std::abs (actual.sampleRate - wanted.sampleRate) < 1.0)
            && (wanted.bufferSize <= 0 || actual.bufferSize == wanted.bufferSize);
    }
    void freezeResolvedSetup()
    {
        wanted = manager.getAudioDeviceSetup();
        wanted.useDefaultInputChannels = wanted.useDefaultOutputChannels = false;
    }
    juce::String displayName() const
    { return wanted.outputDeviceName.isNotEmpty() ? wanted.outputDeviceName : wanted.inputDeviceName; }
    juce::AudioDeviceManager& manager;
    juce::AudioDeviceManager::AudioDeviceSetup wanted;
    juce::String wantedType, observedChoice, status;
    std::atomic<bool> monitoring { false }, allowed { true }, fault { false };
    std::atomic<std::uint64_t> callbacks { 0 };
    std::uint64_t observedCallbacks = 0;
    double nextAttemptMs = 0.0, lastActivityMs = 0.0, stableSinceMs = -1.0;
    int attempts = 0;
};
}
