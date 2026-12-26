#pragma once
#include "JuceIncludes.h"
#include <atomic>
#include <cmath>
#include <cstdint>
#include <memory>

namespace xtc
{
// Opens a setup the way a start without a choice does: the manager holds no
// explicit setup, so the settings stay empty. setAudioDeviceSetup (..., false)
// alone would keep an earlier explicit one.
inline juce::String openWithoutChoice (juce::AudioDeviceManager& manager, const juce::String& type,
                                       juce::AudioDeviceManager::AudioDeviceSetup setup)
{
    juce::XmlElement nothing ("DEVICESETUP");
    nothing.setAttribute ("deviceType", type);
    manager.initialise (0, 0, &nothing, false);
    manager.initialiseWithDefaultDevices (0, 0);
    // The line above also set the default channel counts to zero.
    setup.useDefaultInputChannels = setup.useDefaultOutputChannels = false;
    return manager.setAudioDeviceSetup (setup, false);
}

// Service only on the message/control thread. Audio/lifecycle callbacks only
// publish counters/flags; no manager queries, allocation, reopening or waiting.
class AudioDeviceRecovery
{
public:
    explicit AudioDeviceRecovery (juce::AudioDeviceManager& m, double fixedOutputRate = 0.0)
        : manager (m), requiredOutputRate (fixedOutputRate) {}

    void start (const juce::XmlElement* requested = nullptr)
    {
        monitoring = true;
        stableSinceMs = -1.0;
        observedChoice.clear();
        wanted = {};
        refreshChosenSetup();
        // JUCE's post-open XML describes the ports the driver accepted. Keep
        // that fingerprint, but validate against the original explicit masks.
        if (requested != nullptr)
        {
            const auto original = readSetup (*requested);
            if (! original.useDefaultInputChannels && original.inputDeviceName.isNotEmpty())
            {
                wanted.inputChannels = original.inputChannels;
                wanted.useDefaultInputChannels = false;
            }
            if (! original.useDefaultOutputChannels && original.outputDeviceName.isNotEmpty())
            {
                wanted.outputChannels = original.outputChannels;
                wanted.useDefaultOutputChannels = false;
            }
        }
        const auto ready = matchesChosenSetup();
        if (ready) freezeResolvedSetup();
        allowed.store (ready, std::memory_order_release);
        lastActivityMs = juce::Time::getMillisecondCounterHiRes();
        status = juce::String::fromUTF8(allowed.load() ? "연결됨" : "선택한 장치 대기 중");
    }
    // After start(): wait for a missing device that is not a choice. A chosen one
    // is known from the manager.
    void waitFor (const juce::XmlElement& setup)
    {
        wanted = readSetup (setup);
        wantedType = setup.getStringAttribute ("deviceType");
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

    // Timing synchronisation must not turn a fallback or a clamped port
    // selection into a new explicit choice while recovery is pending.
    bool matchesRequestedPorts (const juce::AudioDeviceManager::AudioDeviceSetup& actual) const
    {
        auto* device = manager.getCurrentAudioDevice();
        return device != nullptr && matchesIdentity (actual)
            && device->getActiveInputChannels() == actual.inputChannels
            && device->getActiveOutputChannels() == actual.outputChannels
            && (wanted.useDefaultInputChannels || actual.inputChannels == wanted.inputChannels)
            && (wanted.useDefaultOutputChannels || actual.outputChannels == wanted.outputChannels);
    }

    // A user can select new ports and change the buffer before the next
    // recovery tick. Resolve that choice first, never a temporary fallback.
    bool prepareTimingChange (const juce::AudioDeviceManager::AudioDeviceSetup& before)
    {
        refreshChosenSetup();
        if (! matchesRequestedPorts (before)) return false;
        freezeResolvedSetup();
        return true;
    }

    // Timing-only opens leave JUCE's explicit choice untouched. Adopt the
    // negotiated timing only if the driver kept every previously active port.
    bool acceptReopenedTiming (const juce::AudioDeviceManager::AudioDeviceSetup& before)
    {
        const auto actual = manager.getAudioDeviceSetup();
        if (! matchesRequestedPorts (actual) || actual.inputChannels != before.inputChannels
            || actual.outputChannels != before.outputChannels)
            return false;
        freezeResolvedSetup();
        return true;
    }

    // Control-thread persistence keeps the requested setup even if a rejected
    // driver open changed the manager XML. A fresh explicit user choice wins.
    // Null while the user has not chosen a device, so that the next start
    // follows the system default again.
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
    // For a document that must name the device, chosen or default. While that
    // device is missing the text stays the one written when it was open. The
    // attribute order is JUCE's, so choosing the running device changes nothing.
    std::unique_ptr<juce::XmlElement> createSnapshotXml() const
    {
        if (auto xml = createStateXml()) return xml;
        auto* device = manager.getCurrentAudioDevice();
        if (monitoring && hasConnectionIntent() && ! matchesRequestedPorts (manager.getAudioDeviceSetup()))
            device = nullptr; // A clamped default must not replace the project snapshot.
        if (device == nullptr && (! monitoring || (wanted.inputDeviceName.isEmpty() && wanted.outputDeviceName.isEmpty())))
            return {};
        const auto setup = device != nullptr ? manager.getAudioDeviceSetup() : wanted;
        auto xml = std::make_unique<juce::XmlElement> ("DEVICESETUP");
        xml->setAttribute ("deviceType", device != nullptr ? manager.getCurrentAudioDeviceType() : wantedType);
        xml->setAttribute ("audioOutputDeviceName", setup.outputDeviceName);
        xml->setAttribute ("audioInputDeviceName", setup.inputDeviceName);
        xml->setAttribute ("audioDeviceRate", setup.sampleRate);
        xml->setAttribute ("audioDeviceBufferSize", setup.bufferSize);
        xml->setAttribute ("audioDeviceInChans", (device != nullptr ? device->getActiveInputChannels() : wanted.inputChannels).toString (2));
        xml->setAttribute ("audioDeviceOutChans", (device != nullptr ? device->getActiveOutputChannels() : wanted.outputChannels).toString (2));
        return xml;
    }
    static juce::AudioDeviceManager::AudioDeviceSetup readSetup (const juce::XmlElement& xml)
    {
        juce::AudioDeviceManager::AudioDeviceSetup setup;
        const auto both = xml.getStringAttribute ("audioDeviceName");
        setup.inputDeviceName = both.isNotEmpty() ? both : xml.getStringAttribute ("audioInputDeviceName");
        setup.outputDeviceName = both.isNotEmpty() ? both : xml.getStringAttribute ("audioOutputDeviceName");
        setup.sampleRate = xml.getDoubleAttribute ("audioDeviceRate", 48000.0);
        setup.bufferSize = xml.getIntAttribute ("audioDeviceBufferSize", 0);
        setup.useDefaultInputChannels = ! xml.hasAttribute ("audioDeviceInChans");
        setup.useDefaultOutputChannels = ! xml.hasAttribute ("audioDeviceOutChans");
        setup.inputChannels.parseString (xml.getStringAttribute ("audioDeviceInChans", "11"), 2);
        setup.outputChannels.parseString (xml.getStringAttribute ("audioDeviceOutChans", "11"), 2);
        return setup;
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
            status = juce::String::fromUTF8("오디오 장치를 선택하세요.");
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
            status = juce::String::fromUTF8("연결됨 · ") + displayName();
            return becameReady || choiceChanged;
        }
        allowed.store (false, std::memory_order_release);
        stableSinceMs = -1.0;
        // JUCE may temporarily open a default device after device-list changes.
        // Do not accept or retain that unrelated device as the user's selection.
        if (manager.getCurrentAudioDevice() != nullptr && ! matchesIdentity (manager.getAudioDeviceSetup()))
            manager.closeAudioDevice();
        if (! monitoring) return false;
        if (! mayReopen)
        {
            status = juce::String::fromUTF8("측정이 끝나면 다시 연결합니다.");
            return false;
        }
        if (force) nextAttemptMs = nowMs;
        if (nextAttemptMs == 0 && ! force)
        {
            nextAttemptMs = nowMs + retryDelayMs();
            status = juce::String::fromUTF8("연결이 끊겨 다시 연결하고 있습니다.");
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
            status = juce::String::fromUTF8("드라이버 대기 중 · ") + wantedType;
            return false;
        }
        type->scanForDevices();
        if (! monitoring) return false;
        if ((! wanted.inputDeviceName.isEmpty() && ! type->getDeviceNames (true).contains (wanted.inputDeviceName))
            || (! wanted.outputDeviceName.isEmpty() && ! type->getDeviceNames (false).contains (wanted.outputDeviceName)))
        {
            status = juce::String::fromUTF8("장치 대기 중 · ") + missingNames (*type);
            return false;
        }
        // Recreate even if the driver claims it is still open/playing: a stalled
        // stream may otherwise make setAudioDeviceSetup return without reopening.
        manager.closeAudioDevice();
        if (! monitoring) return false;
        juce::String error;
        if (auto xml = manager.createStateXml())
        {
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
            error = manager.initialise (juce::jmax (wanted.inputChannels.countNumberOfSetBits(), wanted.useDefaultInputChannels ? 2 : 0),
                                        juce::jmax (wanted.outputChannels.countNumberOfSetBits(), wanted.useDefaultOutputChannels ? 2 : 0),
                                        xml.get(), false);
        }
        else
        {
            // initialise() with XML would turn a default device into a choice.
            // While its type had no device, JUCE may have moved to another type.
            error = openWithoutChoice (manager, wantedType, wanted);
        }
        if (! monitoring) return false;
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
            status = juce::String::fromUTF8("다시 연결됨 · ") + displayName();
            return true;
        }
        manager.closeAudioDevice();
        status = juce::String::fromUTF8("다시 연결 중 · ") + displayName() + juce::String::fromUTF8(" · ")
               + (error.isNotEmpty() ? error : juce::String::fromUTF8("채널, 샘플레이트, 버퍼 설정을 확인하세요."));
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
            // With no explicit XML, a driver restart is not a new selection.
            // Allow timing changes and adding an input to an output-only
            // default, but never replace an established port with a fallback.
            if (observedChoice.isNotEmpty()) return false;
            const auto actual = manager.getAudioDeviceSetup();
            if (hasConnectionIntent()
                && (manager.getCurrentAudioDevice() == nullptr || manager.getCurrentAudioDeviceType() != wantedType
                    || (wanted.inputDeviceName.isNotEmpty() && (actual.inputDeviceName != wanted.inputDeviceName
                        || actual.inputChannels != wanted.inputChannels))
                    || (wanted.outputDeviceName.isNotEmpty() && (actual.outputDeviceName != wanted.outputDeviceName
                        || actual.outputChannels != wanted.outputChannels))))
                return false;
            wanted = actual;
            wanted.useDefaultInputChannels = wanted.useDefaultOutputChannels = false;
            wantedType = manager.getCurrentAudioDeviceType();
            return false;
        }
        const auto key = fingerprint (*xml);
        if (key == observedChoice) return false;
        observedChoice = key;
        wantedType = xml->getStringAttribute ("deviceType", manager.getCurrentAudioDeviceType());
        wanted = readSetup (*xml);
        // The processor corrects the live rate without writing a device choice.
        // Validate/reopen an explicit selection at that same required rate.
        if (requiredOutputRate > 0.0 && hasConnectionIntent())
            wanted.sampleRate = requiredOutputRate;
        nextAttemptMs = 0; attempts = 0; stableSinceMs = -1.0;
        fault.store (false, std::memory_order_release);
        return true;
    }
    bool matchesIdentity (const juce::AudioDeviceManager::AudioDeviceSetup& actual) const
    {
        return manager.getCurrentAudioDeviceType() == wantedType
            && actual.inputDeviceName == wanted.inputDeviceName && actual.outputDeviceName == wanted.outputDeviceName;
    }
    bool matchesChosenSetup() const
    {
        auto* device = manager.getCurrentAudioDevice();
        if (device == nullptr || ! device->isOpen() || ! device->isPlaying()) return false;
        const auto actual = manager.getAudioDeviceSetup();
        if (! matchesRequestedPorts (actual)) return false;
        auto* type = manager.getCurrentDeviceTypeObject();
        if (type == nullptr
            || (! wanted.inputDeviceName.isEmpty() && ! type->getDeviceNames (true).contains (wanted.inputDeviceName))
            || (! wanted.outputDeviceName.isEmpty() && ! type->getDeviceNames (false).contains (wanted.outputDeviceName))) return false;
        return (wanted.sampleRate <= 0.0 || std::abs (actual.sampleRate - wanted.sampleRate) < 1.0)
            && (wanted.bufferSize <= 0 || actual.bufferSize == wanted.bufferSize);
    }
    void freezeResolvedSetup()
    {
        wanted = manager.getAudioDeviceSetup();
        wanted.useDefaultInputChannels = wanted.useDefaultOutputChannels = false;
    }
    juce::String missingNames (juce::AudioIODeviceType& type) const
    {
        juce::StringArray names;
        for (const bool input : { false, true })
        {
            const auto& name = input ? wanted.inputDeviceName : wanted.outputDeviceName;
            if (name.isNotEmpty() && ! type.getDeviceNames (input).contains (name)) names.addIfNotAlreadyThere (name);
        }
        return names.joinIntoString (", ");
    }
    juce::String displayName() const
    { return wanted.outputDeviceName.isNotEmpty() ? wanted.outputDeviceName : wanted.inputDeviceName; }
    juce::AudioDeviceManager& manager;
    const double requiredOutputRate;
    juce::AudioDeviceManager::AudioDeviceSetup wanted;
    juce::String wantedType, observedChoice, status;
    std::atomic<bool> monitoring { false }, allowed { true }, fault { false };
    std::atomic<std::uint64_t> callbacks { 0 };
    std::uint64_t observedCallbacks = 0;
    double nextAttemptMs = 0.0, lastActivityMs = 0.0, stableSinceMs = -1.0;
    int attempts = 0;
};

// Where to return when a device change is refused. "No choice" and "waiting for
// a missing device" are states to return to as well.
class AudioDeviceReturnPoint
{
public:
    explicit AudioDeviceReturnPoint (juce::AudioDeviceManager& m)
        : manager (m), chosen (m.createStateXml()), setup (m.getAudioDeviceSetup()), type (m.getCurrentAudioDeviceType())
    {
        open = m.getCurrentAudioDevice() != nullptr;
        if (open) setup.useDefaultInputChannels = setup.useDefaultOutputChannels = false;
        if (chosen == nullptr) return;
        // JUCE may show its own replacement for a chosen device that is missing.
        const auto choice = AudioDeviceRecovery::readSetup (*chosen);
        open = open && choice.outputDeviceName == setup.outputDeviceName && choice.inputDeviceName == setup.inputDeviceName;
    }
    juce::String restore()
    {
        if (chosen == nullptr) return openWithoutChoice (manager, type, setup);
        if (! open)
        {
            const auto choice = AudioDeviceRecovery::readSetup (*chosen);
            manager.initialise (choice.inputChannels.countNumberOfSetBits(), choice.outputChannels.countNumberOfSetBits(), chosen.get(), false);
            return {};
        }
        manager.setCurrentAudioDeviceType (type, true);
        return manager.setAudioDeviceSetup (setup, true);
    }

private:
    juce::AudioDeviceManager& manager;
    std::unique_ptr<juce::XmlElement> chosen;
    juce::AudioDeviceManager::AudioDeviceSetup setup;
    juce::String type;
    bool open = false;
};

// The Windows start without a saved device: the system default on the last
// "Windows Audio" type that opens. Nobody chose it, so it must not be saved.
inline juce::String openDefaultWindowsDevice (juce::AudioDeviceManager& manager)
{
    const auto error = manager.initialise (0, 256, nullptr, true, {}, nullptr);
    if (error.isNotEmpty()) return error;
    juce::String opened;
    const auto remember = [&] { if (manager.getCurrentAudioDevice() != nullptr) opened = manager.getCurrentAudioDeviceType(); };
    remember();
    for (auto* type : manager.getAvailableDeviceTypes())
    {
        if (type == nullptr) continue;
        type->scanForDevices();
        if (! type->getTypeName().containsIgnoreCase ("Windows Audio")) continue;
        manager.setCurrentAudioDeviceType (type->getTypeName(), false);
        remember();
    }
    // Recovery has no target after a start that ends with nothing open.
    if (manager.getCurrentAudioDevice() == nullptr && opened.isNotEmpty())
        manager.setCurrentAudioDeviceType (opened, false);
    return {};
}
}
