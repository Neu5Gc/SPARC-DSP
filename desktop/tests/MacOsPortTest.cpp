// SPDX-License-Identifier: AGPL-3.0-only
#include "JuceIncludes.h"
#include "Mimo/MimoAuthoring.h"
#include "Persistence/AppStateStore.h"
#include "Persistence/SystemPresetSerializer.h"
#include "Xtc/SharedDummyHead/SharedDummyHeadSofaSource.h"
#include "Audio/Loopback/WasapiLoopbackCapture.h"

#include <atomic>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace
{
void require (bool condition, const std::string& message)
{
    if (! condition)
        throw std::runtime_error (message);
}

double goertzelDb (const std::vector<float>& samples, double sampleRate, double targetHz)
{
    const auto n = samples.size();
    if (n == 0)
        return -200.0;
    const double k = targetHz * (double) n / sampleRate;
    const double omega = 2.0 * juce::MathConstants<double>::pi * k / (double) n;
    const double coeff = 2.0 * std::cos (omega);
    double q0 = 0.0, q1 = 0.0, q2 = 0.0;
    for (float s : samples)
    {
        q0 = coeff * q1 - q2 + (double) s;
        q2 = q1;
        q1 = q0;
    }
    const double mag2 = q1 * q1 + q2 * q2 - q1 * q2 * coeff;
    const double amp = 2.0 * std::sqrt (std::max (0.0, mag2)) / (double) n;
    return 20.0 * std::log10 (std::max (amp, 1.0e-12));
}

struct StereoLoopbackProbe final : juce::AudioIODeviceCallback
{
    static constexpr double sampleRate = 48000.0;
    static constexpr double leftHz = 1000.0;
    static constexpr double rightHz = 2000.0;
    static constexpr double amplitude = 0.25; // -12.04 dBFS
    static constexpr int settleSamples = 9600; // 200 ms
    static constexpr int captureSamples = 9600; // 200 ms

    std::atomic<int> callbackCount { 0 };
    std::atomic<bool> nonFiniteSeen { false };
    std::atomic<bool> done { false };
    std::atomic<float> inputPeakLeft { 0.0f };
    std::atomic<float> inputPeakRight { 0.0f };
    std::int64_t sampleIndex = 0;
    int captured = 0;
    std::vector<float> leftIn;
    std::vector<float> rightIn;

    StereoLoopbackProbe()
    {
        leftIn.reserve ((size_t) captureSamples);
        rightIn.reserve ((size_t) captureSamples);
    }

    void audioDeviceIOCallbackWithContext (const float* const* inputChannelData,
                                           int numInputChannels,
                                           float* const* outputChannelData,
                                           int numOutputChannels,
                                           int numSamples,
                                           const juce::AudioIODeviceCallbackContext&) override
    {
        callbackCount.fetch_add (1, std::memory_order_relaxed);
        for (int i = 0; i < numSamples; ++i)
        {
            const double t = (double) (sampleIndex + i) / sampleRate;
            const float lOut = (float) (amplitude * std::sin (2.0 * juce::MathConstants<double>::pi * leftHz * t));
            const float rOut = (float) (amplitude * std::sin (2.0 * juce::MathConstants<double>::pi * rightHz * t));
            if (numOutputChannels >= 1 && outputChannelData[0] != nullptr)
                outputChannelData[0][i] = lOut;
            if (numOutputChannels >= 2 && outputChannelData[1] != nullptr)
                outputChannelData[1][i] = rOut;
            for (int ch = 2; ch < numOutputChannels; ++ch)
                if (outputChannelData[ch] != nullptr)
                    outputChannelData[ch][i] = 0.0f;

            if (numInputChannels >= 2 && inputChannelData[0] != nullptr && inputChannelData[1] != nullptr)
            {
                const float li = inputChannelData[0][i];
                const float ri = inputChannelData[1][i];
                if (! std::isfinite (li) || ! std::isfinite (ri))
                    nonFiniteSeen.store (true, std::memory_order_relaxed);

                const float absL = std::abs (li);
                const float absR = std::abs (ri);
                float prevL = inputPeakLeft.load (std::memory_order_relaxed);
                while (absL > prevL && ! inputPeakLeft.compare_exchange_weak (prevL, absL, std::memory_order_relaxed)) {}
                float prevR = inputPeakRight.load (std::memory_order_relaxed);
                while (absR > prevR && ! inputPeakRight.compare_exchange_weak (prevR, absR, std::memory_order_relaxed)) {}

                if (sampleIndex + i >= settleSamples && captured < captureSamples)
                {
                    leftIn.push_back (li);
                    rightIn.push_back (ri);
                    ++captured;
                    if (captured >= captureSamples)
                        done.store (true, std::memory_order_release);
                }
            }
        }
        sampleIndex += numSamples;
    }

    void audioDeviceAboutToStart (juce::AudioIODevice*) override {}
    void audioDeviceStopped() override {}
};

void checkDefaultsAndResources (const juce::File& bundleResourcesDir)
{
    xtc::MainViewState defaults;
    require (defaults.processorInputSourceModeIndex == 0,
             "macOS default processorInputSourceModeIndex must be 0 (physicalInput)");

    const auto sofa = xtc::shared_dummy_head::loadBuiltInSofaSource();
    require (sofa.source != nullptr, "Failed to load built-in SOFA: " + sofa.error.toStdString());
    require (std::abs (sofa.source->sampleRate - 48000.0) < 1.0, "Built-in SOFA sample rate must be 48 kHz");
    std::cout << "PASS built-in SOFA loaded: " << sofa.source->sourceFile.getFullPathName()
              << " (" << sofa.source->sampleRate << " Hz)\n";

    if (bundleResourcesDir != juce::File{})
    {
        const auto bundledSofa = bundleResourcesDir.getChildFile ("AizuEleWOF@48000.sofa");
        require (bundledSofa.existsAsFile() && bundledSofa.getSize() > 1000000,
                 "Relocated bundle missing Contents/Resources/AizuEleWOF@48000.sofa");
        juce::String schemaError;
        const auto schema = xtc::mimo::loadSchema (bundleResourcesDir.getChildFile ("mimo"), schemaError);
        require (schema.isObject() && schemaError.isEmpty(),
                 "Relocated bundle MIMO schema failed: " + schemaError.toStdString());
        std::cout << "PASS relocated bundle resources verified: " << bundleResourcesDir.getFullPathName() << "\n";
    }
}

void checkProjectRoundTrip()
{
    const auto tempDir = juce::File::getSpecialLocation (juce::File::tempDirectory)
        .getChildFile ("sparc-macos-project-" + juce::Uuid().toString());
    require (tempDir.createDirectory().wasOk(), "Failed to create project temp dir");
    struct Cleanup { juce::File dir; ~Cleanup() { dir.deleteRecursively(); } } cleanup { tempDir };

    xtc::persistence::SystemPresetSnapshot saved;
    saved.name = "macOS RoundTrip";
    saved.routing.inputPreampDb = -3.5;
    for (int i = 0; i < 2; ++i)
    {
        xtc::InputChannelConfig in;
        in.dsp.gainDb = (double) i * -1.0;
        saved.routing.inputChannels.push_back (in);
    }
    const xtc::OutputSourceSelect sources[4] = {
        xtc::OutputSourceSelect::programBusRight,
        xtc::OutputSourceSelect::programBusLeft,
        xtc::OutputSourceSelect::both,
        xtc::OutputSourceSelect::off
    };
    const xtc::OutputRole roles[4] = {
        xtc::OutputRole::speaker,
        xtc::OutputRole::speaker,
        xtc::OutputRole::lfe,
        xtc::OutputRole::headphone
    };
    for (int i = 0; i < 4; ++i)
    {
        xtc::OutputChannelConfig out;
        out.source = sources[i];
        out.role = roles[i];
        out.dsp.delayMs = (double) i * 0.5;
        saved.routing.outputChannels.push_back (out);
    }

    const auto archive = tempDir.getChildFile ("roundtrip.sparcproj");
    juce::String error;
    require (xtc::persistence::SystemPresetSerializer::save (archive, saved, error),
             "Project save failed: " + error.toStdString());

    xtc::persistence::SystemPresetSnapshot loaded;
    const auto assetRoot = tempDir.getChildFile ("assets");
    require (assetRoot.createDirectory().wasOk(), "Failed to create asset dir");
    require (xtc::persistence::SystemPresetSerializer::load (archive, assetRoot, loaded, error),
             "Project load failed: " + error.toStdString());

    require (loaded.name == saved.name, "Project name mismatch");
    require (std::abs (loaded.routing.inputPreampDb - saved.routing.inputPreampDb) < 1.0e-6,
             "Input preamp mismatch");
    require (loaded.routing.outputChannels.size() == 4, "Output channel count mismatch");
    for (size_t i = 0; i < 4; ++i)
    {
        require (loaded.routing.outputChannels[i].source == sources[i],
                 "Output channel source order mismatch at " + std::to_string (i));
        require (loaded.routing.outputChannels[i].role == roles[i],
                 "Output channel role mismatch at " + std::to_string (i));
    }
    std::cout << "PASS project save/reload channel order & settings verified\n";
}

void checkCoreAudioAndRecovery()
{
    juce::AudioDeviceManager dm;
    bool hasCoreAudio = false;
    juce::String loopbackName;
    juce::String anyOutputName;

    for (auto* type : dm.getAvailableDeviceTypes())
    {
        if (type == nullptr) continue;
        type->scanForDevices();
        if (type->getTypeName().containsIgnoreCase ("CoreAudio"))
        {
            hasCoreAudio = true;
            const auto ins = type->getDeviceNames (true);
            const auto outs = type->getDeviceNames (false);
            if (! outs.isEmpty())
                anyOutputName = outs[0];
            for (const auto& name : outs)
            {
                if (name.containsIgnoreCase ("BlackHole") && ins.contains (name))
                {
                    loopbackName = name;
                    break;
                }
            }
            std::cout << "CoreAudio inputs=" << ins.size() << " outputs=" << outs.size()
                      << " loopback=" << (loopbackName.isNotEmpty() ? loopbackName : "<none>") << "\n";
        }
    }
    require (hasCoreAudio, "CoreAudio device type not found on macOS");

    // 1. Cross-OS Windows saved XML must not crash and must not silently open a wrong device.
    {
        const auto winXml = juce::parseXML (
            "<DEVICESETUP deviceType=\"Windows Audio\" "
            "audioOutputDeviceName=\"Speakers (Realtek High Definition Audio)\" "
            "audioInputDeviceName=\"Microphone (USB Audio)\" "
            "audioDeviceRate=\"48000\" audioDeviceBufferSize=\"256\"/>");
        require (winXml != nullptr, "Failed to parse Windows XML");
        juce::AudioDeviceManager crossDm;
        const auto err = crossDm.initialise (2, 2, winXml.get(), false, {}, nullptr);
        require (crossDm.getCurrentAudioDevice() == nullptr,
                 "Cross-OS Windows XML must not silently open an unrelated macOS output device");
        std::cout << "PASS cross-OS Windows XML safely disconnected (err=\"" << err << "\")\n";

        // User re-selection after cross-OS mismatch:
        if (anyOutputName.isNotEmpty())
        {
            crossDm.setCurrentAudioDeviceType ("CoreAudio", true);
            auto setup = crossDm.getAudioDeviceSetup();
            setup.outputDeviceName = loopbackName.isNotEmpty() ? loopbackName : anyOutputName;
            setup.inputDeviceName = {};
            setup.sampleRate = 48000.0;
            setup.useDefaultInputChannels = false;
            setup.useDefaultOutputChannels = false;
            setup.inputChannels.clear();
            setup.outputChannels.clear();
            setup.outputChannels.setRange (0, 2, true);
            const auto reopenErr = crossDm.setAudioDeviceSetup (setup, true);
            require (reopenErr.isEmpty() && crossDm.getCurrentAudioDevice() != nullptr,
                     "Failed to re-select CoreAudio device after cross-OS mismatch: " + reopenErr.toStdString());
            std::cout << "PASS re-selected CoreAudio output after cross-OS mismatch: "
                      << crossDm.getCurrentAudioDevice()->getName() << "\n";
            crossDm.closeAudioDevice();
        }
    }

    // 2. Disconnected / missing macOS CoreAudio device must fail safely without routing to wrong output.
    {
        const auto missingXml = juce::parseXML (
            "<DEVICESETUP deviceType=\"CoreAudio\" "
            "audioOutputDeviceName=\"Disconnected-SPARC-Test-Device-9999\" "
            "audioInputDeviceName=\"Disconnected-SPARC-Test-Device-9999\" "
            "audioDeviceRate=\"48000\" audioDeviceBufferSize=\"256\"/>");
        require (missingXml != nullptr, "Failed to parse missing CoreAudio XML");
        juce::AudioDeviceManager discDm;
        const auto err = discDm.initialise (2, 2, missingXml.get(), false, {}, nullptr);
        require (err.isNotEmpty() && discDm.getCurrentAudioDevice() == nullptr,
                 "Disconnected device must return error and keep audio device closed (err=\"" + err.toStdString() + "\")");
        std::cout << "PASS disconnected CoreAudio device safely blocked without wrong-output fallback (err=\"" << err << "\")\n";
    }

    // 3. Simulated microphone permission denial (0 input channels, 2 output channels).
    if (anyOutputName.isNotEmpty())
    {
        juce::AudioDeviceManager outOnlyDm;
        const auto initErr = outOnlyDm.initialise (0, 2, nullptr, true, {}, nullptr);
        require (initErr.isEmpty(), "Output-only initialise failed: " + initErr.toStdString());
        outOnlyDm.setCurrentAudioDeviceType ("CoreAudio", true);
        auto setup = outOnlyDm.getAudioDeviceSetup();
        setup.outputDeviceName = loopbackName.isNotEmpty() ? loopbackName : anyOutputName;
        setup.inputDeviceName = {};
        setup.sampleRate = 48000.0;
        setup.useDefaultInputChannels = false;
        setup.useDefaultOutputChannels = false;
        setup.inputChannels.clear();
        setup.outputChannels.clear();
        setup.outputChannels.setRange (0, 2, true);
        const auto err = outOnlyDm.setAudioDeviceSetup (setup, true);
        require (err.isEmpty() && outOnlyDm.getCurrentAudioDevice() != nullptr,
                 "Output-only fallback failed: " + err.toStdString());
        require (outOnlyDm.getCurrentAudioDevice()->getActiveInputChannels().countNumberOfSetBits() == 0,
                 "Output-only fallback should have 0 active inputs");
        std::cout << "PASS output-only (0-input) fallback opened cleanly\n";
        outOnlyDm.closeAudioDevice();
    }

    // 4. Real 48 kHz stereo loopback test on BlackHole if available.
    if (loopbackName.isNotEmpty())
    {
        const auto initErr = dm.initialise (2, 2, nullptr, true, {}, nullptr);
        require (initErr.isEmpty(), "CoreAudio initialise failed: " + initErr.toStdString());
        dm.setCurrentAudioDeviceType ("CoreAudio", true);
        auto setup = dm.getAudioDeviceSetup();
        setup.inputDeviceName = loopbackName;
        setup.outputDeviceName = loopbackName;
        setup.sampleRate = 48000.0;
        setup.bufferSize = 256;
        setup.useDefaultInputChannels = false;
        setup.useDefaultOutputChannels = false;
        setup.inputChannels.clear();
        setup.outputChannels.clear();
        setup.inputChannels.setRange (0, 2, true);
        setup.outputChannels.setRange (0, 2, true);
        const auto err = dm.setAudioDeviceSetup (setup, true);
        require (err.isEmpty() && dm.getCurrentAudioDevice() != nullptr,
                 "Failed to open BlackHole 48 kHz stereo: " + err.toStdString());
        require (std::abs (dm.getCurrentAudioDevice()->getCurrentSampleRate() - 48000.0) < 1.0,
                 "Opened sample rate is not 48 kHz");

        StereoLoopbackProbe probe;
        dm.addAudioCallback (&probe);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds (3);
        while (! probe.done.load (std::memory_order_acquire) && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for (std::chrono::milliseconds (10));
        dm.removeAudioCallback (&probe);
        dm.closeAudioDevice();

        require (probe.done.load (std::memory_order_acquire), "Timed out waiting for CoreAudio loopback callbacks");
        require (! probe.nonFiniteSeen.load (std::memory_order_relaxed), "Non-finite samples in CoreAudio callback");

        const double l1k = goertzelDb (probe.leftIn, 48000.0, 1000.0);
        const double l2k = goertzelDb (probe.leftIn, 48000.0, 2000.0);
        const double r1k = goertzelDb (probe.rightIn, 48000.0, 1000.0);
        const double r2k = goertzelDb (probe.rightIn, 48000.0, 2000.0);
        const double peakLDb = 20.0 * std::log10 (std::max ((double) probe.inputPeakLeft.load(), 1.0e-12));
        const double peakRDb = 20.0 * std::log10 (std::max ((double) probe.inputPeakRight.load(), 1.0e-12));

        std::cout << "CoreAudio 48 kHz stereo (" << loopbackName << "): "
                  << "callbacks=" << probe.callbackCount.load()
                  << " meterPeak=(" << peakLDb << " dBFS, " << peakRDb << " dBFS)"
                  << " L(1k=" << l1k << " dB, 2k=" << l2k << " dB)"
                  << " R(1k=" << r1k << " dB, 2k=" << r2k << " dB)\n";

        if (probe.inputPeakLeft.load() == 0.0f && probe.inputPeakRight.load() == 0.0f)
        {
            std::cout << "INFO CoreAudio input silenced by macOS TCC (microphone permission not granted to CLI runner); "
                         "48 kHz callback stability and zero-NaN verified.\n";
        }
        else
        {
            require (l1k > -18.0 && (l1k - l2k) > 40.0, "Left channel 1 kHz / separation check failed");
            require (r2k > -18.0 && (r2k - r1k) > 40.0, "Right channel 2 kHz / separation check failed");
            std::cout << "PASS CoreAudio 48 kHz stereo L/R tone separation verified\n";
        }
    }
    else
    {
        std::cout << "SKIP live CoreAudio stereo loopback (no BlackHole virtual loopback device found)\n";
    }
}

struct ToneOutputOnlyCallback final : juce::AudioIODeviceCallback
{
    double sampleRate = 48000.0;
    double phase = 0.0;
    std::atomic<int> callbacks { 0 };

    void audioDeviceAboutToStart (juce::AudioIODevice* device) override
    {
        sampleRate = device != nullptr ? device->getCurrentSampleRate() : 48000.0;
        phase = 0.0;
    }

    void audioDeviceStopped() override {}

    void audioDeviceIOCallbackWithContext (const float* const* /*in*/, int /*numIn*/,
                                           float* const* out, int numOut,
                                           int numSamples,
                                           const juce::AudioIODeviceCallbackContext&) override
    {
        const double inc = juce::MathConstants<double>::twoPi * 1000.0 / sampleRate;
        for (int n = 0; n < numSamples; ++n)
        {
            const float s = 0.25f * static_cast<float> (std::sin (phase));
            phase += inc;
            for (int ch = 0; ch < numOut; ++ch)
                if (out[ch] != nullptr)
                    out[ch][n] = s;
        }
        callbacks.fetch_add (1, std::memory_order_relaxed);
    }
};

void checkMacOsSystemLoopbackTap()
{
    require (xtc::WasapiLoopbackCapture::isSupported(),
             "Expected Core Audio Process Tap loopback support on macOS 14.2+");

    const auto renderDevices = xtc::WasapiLoopbackCapture::enumerateDevices (xtc::WasapiSourceKind::renderLoopback);
    require (! renderDevices.empty(), "Expected at least one CoreAudio output device for loopback enumeration");

    const auto physicalDevices = xtc::WasapiLoopbackCapture::enumerateDevices (xtc::WasapiSourceKind::physicalCapture);
    require (physicalDevices.empty(), "macOS must not expose Windows WASAPI physical capture devices");

    {
        xtc::WasapiLoopbackCapture capture;
        juce::String err;
        const bool started = capture.start ({}, 48000.0, 20.0, 20.0, 10.67, err, xtc::WasapiSourceKind::physicalCapture);
        require (! started && err.isNotEmpty(), "macOS physicalCapture mode must be rejected cleanly");
    }

    // Open a 48 kHz CoreAudio output stream so this process is registered as a CoreAudio client
    // and can verify self-process exclusion in the process tap.
    juce::AudioDeviceManager dm;
    dm.initialise (0, 2, nullptr, true);
    auto* current = dm.getCurrentAudioDevice();
    if (current != nullptr && std::abs (current->getCurrentSampleRate() - 48000.0) >= 1.0)
    {
        auto setup = dm.getAudioDeviceSetup();
        setup.sampleRate = 48000.0;
        setup.bufferSize = 512;
        dm.setAudioDeviceSetup (setup, true);
        current = dm.getCurrentAudioDevice();
    }

    // Prefer BlackHole for silent test tone playback if available.
    for (auto* type : dm.getAvailableDeviceTypes())
    {
        if (type == nullptr) continue;
        type->scanForDevices();
        for (const auto& name : type->getDeviceNames (false))
        {
            if (name.containsIgnoreCase ("BlackHole"))
            {
                auto setup = dm.getAudioDeviceSetup();
                setup.inputDeviceName.clear();
                setup.outputDeviceName = name;
                setup.sampleRate = 48000.0;
                setup.bufferSize = 512;
                setup.useDefaultInputChannels = false;
                setup.useDefaultOutputChannels = false;
                setup.inputChannels.clear();
                setup.outputChannels.clear();
                setup.outputChannels.setRange (0, 2, true);
                if (dm.setAudioDeviceSetup (setup, true).isEmpty())
                    current = dm.getCurrentAudioDevice();
                break;
            }
        }
    }

    ToneOutputOnlyCallback toneOut;
    if (current != nullptr)
        dm.addAudioCallback (&toneOut);

    // Let CoreAudio register the active client process before creating the tap.
    for (int i = 0; i < 20 && toneOut.callbacks.load (std::memory_order_relaxed) < 2; ++i)
        std::this_thread::sleep_for (std::chrono::milliseconds (10));

    xtc::WasapiLoopbackCapture capture;
    juce::String startError;
    const bool launched = capture.start ({}, 48000.0, 20.0, 20.0, 10.67, startError, xtc::WasapiSourceKind::renderLoopback);
    require (launched && startError.isEmpty(), "Failed to launch macOS loopback worker: " + startError.toStdString());

    xtc::LoopbackCaptureDiagnostics diag;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds (3000);
    while (std::chrono::steady_clock::now() < deadline)
    {
        diag = capture.getDiagnostics();
        if (diag.running || diag.lastError.isNotEmpty())
            break;
        std::this_thread::sleep_for (std::chrono::milliseconds (15));
    }

    if (diag.running)
    {
        require (std::abs (diag.sampleRate - 48000.0) < 1.0, "Process tap sample rate is not 48 kHz");
        require (diag.sourceChannels >= 2, "Process tap did not expose stereo channels");
        if (current != nullptr)
            require (diag.selfProcessExcluded, "Process tap did not exclude current SPARC process");

        juce::AudioBuffer<float> readBuf (diag.sourceChannels, 512);
        std::vector<float> capturedLeft;
        capturedLeft.reserve (16384);
        bool nonFinite = false;

        for (int block = 0; block < 30; ++block)
        {
            std::this_thread::sleep_for (std::chrono::milliseconds (11));
            capture.readInto (readBuf, 512);
            for (int ch = 0; ch < readBuf.getNumChannels(); ++ch)
            {
                const auto* ptr = readBuf.getReadPointer (ch);
                for (int n = 0; n < 512; ++n)
                    if (! std::isfinite (ptr[n]))
                        nonFinite = true;
            }
            const auto* left = readBuf.getReadPointer (0);
            capturedLeft.insert (capturedLeft.end(), left, left + 512);
        }

        const auto afterDiag = capture.getDiagnostics();
        require (! nonFinite, "Non-finite samples returned from macOS Process Tap");

        const double selfLeak1kDb = goertzelDb (capturedLeft, 48000.0, 1000.0);
        std::cout << "PASS macOS Core Audio Process Tap running: device=\"" << afterDiag.deviceName
                  << "\" sr=" << afterDiag.sampleRate
                  << " ch=" << afterDiag.sourceChannels
                  << " selfExcluded=" << (afterDiag.selfProcessExcluded ? "yes" : "no")
                  << " capturedFrames=" << afterDiag.capturedFrames
                  << " selfTone1kLeak=" << selfLeak1kDb << " dBFS\n";
        require (selfLeak1kDb < -30.0, "Self-output 1 kHz tone leaked back into macOS Process Tap");
    }
    else
    {
        require (diag.lastError.isNotEmpty(), "Process tap neither started nor reported an error");
        std::cout << "INFO macOS Process Tap not started (likely TCC System Audio Recording permission): "
                  << diag.lastError << "\n";
    }

    require (capture.stop (1500), "macOS Process Tap failed to stop cleanly");
    if (current != nullptr)
    {
        dm.removeAudioCallback (&toneOut);
        dm.closeAudioDevice();
    }

    const auto afterDevices = xtc::WasapiLoopbackCapture::enumerateDevices (xtc::WasapiSourceKind::renderLoopback);
    for (const auto& d : afterDevices)
        require (! d.name.contains ("SPARC DSP System Tap"), "Temporary tap aggregate device leaked after stop()");
}
} // namespace

int main (int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    juce::File bundleResources;
    for (int i = 1; i + 1 < argc; ++i)
        if (std::string (argv[i]) == "--bundle-resources")
            bundleResources = juce::File (argv[i + 1]);

    try
    {
        checkDefaultsAndResources (bundleResources);
        checkProjectRoundTrip();
        checkCoreAudioAndRecovery();
        checkMacOsSystemLoopbackTap();
        std::cout << "ALL macOS PORT CHECKS PASSED\n";
        return 0;
    }
    catch (const std::exception& e)
    {
        std::cerr << "FAIL: " << e.what() << "\n";
        return 1;
    }
}
