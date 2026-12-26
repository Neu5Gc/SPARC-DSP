// SPDX-License-Identifier: AGPL-3.0-only
#include "AppTest.h"
#include "Audio/Engine/AudioEngine.h"
#include "Persistence/AppStateStore.h"
#include "Measurements/RoomCorrectionWorkspace.h"
#include "PlatformText.h"
#include "Ui/MainWindow/MeasurementCloseGuard.h"
#include "Ui/MainWindow/ProcessorWindow.h"
#include "Ui/MainWindow/SignalWorkbench.h"
#include "Ui/Mimo/MimoDesigner.h"
#include "Ui/RoomCorrection/HeadphoneWornMeasurementComponent.h"
#include "Ui/Routing/PlaybackOutputController.h"
#include "Ui/Routing/RoutingComponent.h"
#include "Ui/Settings/AudioDevicePanelComponent.h"
#include "Ui/Settings/AudioDeviceResetPresentation.h"
#include "Ui/Settings/ReleaseCheck.h"
#include "Ui/Settings/ReleasePanel.h"
#include "Ui/Settings/AudioStatusComponent.h"
#include "Ui/Spatial/PlaybackPresentation.h"
#include "Ui/Spatial/PlaybackReadiness.h"
#include "Ui/Spatial/SpatialSession.h"
#include "LayoutSweepMeasurementComponent.h"
#include "MeasurementComponent.h"
#include "OmnidirectionalMeasurementComponent.h"

#include <atomic>
#include <functional>
#include <initializer_list>
#include <memory>
#include <utility>
#include <vector>

#if JUCE_MAC
 #include <CoreFoundation/CFRunLoop.h>
#elif JUCE_WINDOWS
 #ifndef NOMINMAX
  #define NOMINMAX
 #endif
 #ifndef WIN32_LEAN_AND_MEAN
  #define WIN32_LEAN_AND_MEAN
 #endif
 #include <windows.h>
#endif

using namespace sparc::test;
using namespace xtc;

namespace xtc
{
namespace ui
{
struct WorkbenchTestAccess
{
    static bool section (const SignalWorkbench& w, int index) { return w.sectionAvailable (index); }
    static juce::String reason (const SignalWorkbench& w, WorkbenchPage page) { return w.unavailableReason (page); }
};
}

struct DevicePanelRefreshTestAccess
{
    static void refresh (AudioDevicePanelComponent& p) { p.refreshOutputSelectors(); }
};

struct MimoDesignerTestAccess
{
    static juce::var& recipe (MimoDesigner& d) { return d.recipe; }
    static juce::String status (MimoDesigner& d) { return d.status.getText(); }
    static void capture (MimoDesigner& d) { d.capture(); }
    static juce::String review (MimoDesigner& d, const juce::var& result) { d.reviewResult (result); return d.report.getText(); }
};
}

namespace
{
juce::String ko (const char* text) { return juce::String::fromUTF8 (text); }

void pump (double milliseconds)
{
    const auto end = juce::Time::getMillisecondCounterHiRes() + milliseconds;
    do
    {
       #if JUCE_MAC
        CFRunLoopRunInMode (kCFRunLoopDefaultMode, 0.002, true);
       #elif JUCE_WINDOWS
        MSG message;
        while (PeekMessage (&message, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage (&message); DispatchMessage (&message); }
        juce::Thread::sleep (1);
       #else
        juce::Thread::sleep (1);
       #endif
    }
    while (juce::Time::getMillisecondCounterHiRes() < end);
}

// The limit only bounds a failure on a busy machine. It is not a timing check.
bool waitFor (const std::function<bool()>& done, double limitMs = 20000)
{
    const auto end = juce::Time::getMillisecondCounterHiRes() + limitMs;
    while (! done()) { if (juce::Time::getMillisecondCounterHiRes() > end) return false; pump (10); }
    return true;
}

// Audio endpoints without hardware. The type is registered before the engine
// starts, so JUCE never creates its own driver types or touches a real device.
struct Endpoint { juce::String name; int ins = 0, outs = 0; bool present = true; };

class FakeDevice final : public juce::AudioIODevice
{
public:
    FakeDevice (const juce::String& out, const juce::String& in, int outs, int ins)
        : juce::AudioIODevice (out.isNotEmpty() ? out : in, "Fake"), outCount (outs), inCount (ins) {}
    ~FakeDevice() override { close(); }
    juce::StringArray getOutputChannelNames() override { return names (outCount); }
    juce::StringArray getInputChannelNames() override { return names (inCount); }
    juce::Array<double> getAvailableSampleRates() override { return { 44100.0, 48000.0 }; }
    juce::Array<int> getAvailableBufferSizes() override { return { 128, 256, 512 }; }
    int getDefaultBufferSize() override { return 512; }
    juce::String open (const juce::BigInteger& in, const juce::BigInteger& out, double newRate, int newBuffer) override
    {
        close();
        activeIn = in; activeOut = out;
        // Every JUCE driver drops the bits above its own channel count.
        activeIn.setRange (inCount, 1024, false);
        activeOut.setRange (outCount, 1024, false);
        rate = newRate; buffer = newBuffer; opened = true;
        return {};
    }
    void close() override { stop(); opened = false; }
    bool isOpen() override { return opened; }
    void start (juce::AudioIODeviceCallback* c) override
    { if (opened && c != nullptr) { c->audioDeviceAboutToStart (this); callback = c; } }
    void stop() override { if (auto* c = std::exchange (callback, nullptr)) c->audioDeviceStopped(); }
    bool isPlaying() override { return callback != nullptr; }
    juce::String getLastError() override { return {}; }
    int getCurrentBufferSizeSamples() override { return buffer; }
    double getCurrentSampleRate() override { return rate; }
    int getCurrentBitDepth() override { return 24; }
    juce::BigInteger getActiveOutputChannels() const override { return activeOut; }
    juce::BigInteger getActiveInputChannels() const override { return activeIn; }
    int getOutputLatencyInSamples() override { return 0; }
    int getInputLatencyInSamples() override { return 0; }

private:
    static juce::StringArray names (int count)
    { juce::StringArray a; for (int i = 0; i < count; ++i) a.add ("Channel " + juce::String (i + 1)); return a; }
    int outCount, inCount;
    juce::BigInteger activeIn, activeOut;
    double rate = 48000;
    int buffer = 512;
    bool opened = false;
    juce::AudioIODeviceCallback* callback = nullptr;
};

class FakeType final : public juce::AudioIODeviceType
{
public:
    explicit FakeType (std::vector<Endpoint>& list) : juce::AudioIODeviceType ("Fake"), endpoints (list) {}
    void scanForDevices() override
    {
        ins.clear(); outs.clear();
        for (const auto& e : endpoints) if (e.present) { if (e.ins > 0) ins.add (e.name); if (e.outs > 0) outs.add (e.name); }
    }
    juce::StringArray getDeviceNames (bool input) const override { return input ? ins : outs; }
    int getDefaultDeviceIndex (bool) const override { return 0; }
    int getIndexOfDevice (juce::AudioIODevice* d, bool input) const override
    { return d != nullptr ? (input ? ins : outs).indexOf (d->getName()) : -1; }
    bool hasSeparateInputsAndOutputs() const override { return true; }
    juce::AudioIODevice* createDevice (const juce::String& out, const juce::String& in) override
    { return new FakeDevice (out, in, channels (out, false), channels (in, true)); }
    void changed() { scanForDevices(); callDeviceChangeListeners(); }

private:
    int channels (const juce::String& name, bool input) const
    { for (const auto& e : endpoints) if (e.name == name && e.present) return input ? e.ins : e.outs; return 0; }
    std::vector<Endpoint>& endpoints;
    juce::StringArray ins, outs;
};

template <typename Wanted>
Wanted& findId (juce::Component& root, const juce::String& id)
{
    std::function<juce::Component* (juce::Component&)> search = [&] (juce::Component& c) -> juce::Component*
    {
        if (c.getComponentID() == id) return &c;
        for (auto* child : c.getChildren()) if (auto* found = search (*child)) return found;
        return nullptr;
    };
    auto* found = dynamic_cast<Wanted*> (search (root));
    check (found != nullptr, "No control " + id.toStdString());
    return *found;
}

juce::String savedDevice (const char* output, const char* outChannels, const char* input, const char* inChannels)
{
    juce::XmlElement xml ("DEVICESETUP");
    xml.setAttribute ("deviceType", "Fake");
    xml.setAttribute ("audioOutputDeviceName", output);
    xml.setAttribute ("audioInputDeviceName", input);
    xml.setAttribute ("audioDeviceRate", 48000.0);
    xml.setAttribute ("audioDeviceBufferSize", 512);
    if (outChannels != nullptr) xml.setAttribute ("audioDeviceOutChans", outChannels);
    if (inChannels != nullptr) xml.setAttribute ("audioDeviceInChans", inChannels);
    return xml.toString();
}

struct Desk
{
    explicit Desk (const juce::String& saved, bool withPanel = true)
    {
        juce::PropertiesFile::Options options;
        options.applicationName = "shell-test"; options.filenameSuffix = "settings";
        options.folderName = folder.path.getFullPathName(); options.osxLibrarySubFolder = "Application Support";
        options.doNotSave = true;
        properties.setStorageParameters (options);
        store = std::make_unique<AppStateStore> (properties, folder.path);
        auto added = std::make_unique<FakeType> (endpoints);
        type = added.get();
        manager().addAudioDeviceType (std::move (added));
        juce::String error;
        engine.initialise (error, saved, {}, 0);
        check (manager().getAvailableDeviceTypes().size() == 1, "Only the fake driver may exist");
        if (withPanel) panel = std::make_unique<AudioDevicePanelComponent> (*store, engine);
    }
    juce::AudioDeviceManager& manager() { return engine.getDeviceManager(); }
    int outputs() { auto* d = manager().getCurrentAudioDevice(); return d ? d->getActiveOutputChannels().countNumberOfSetBits() : -1; }
    int inputs() { auto* d = manager().getCurrentAudioDevice(); return d ? d->getActiveInputChannels().countNumberOfSetBits() : -1; }
    // A visible page does this for every device change.
    void refresh() { pump (30); DevicePanelRefreshTestAccess::refresh (*panel); }
    juce::ComboBox& combo (const char* id) { return findId<juce::ComboBox> (*panel, id); }
    void pick (const char* id, const juce::String& name)
    {
        auto& box = combo (id);
        for (int i = 0; i < box.getNumItems(); ++i)
            if (box.getItemText (i) == name)
            {
                // What a click does: nothing is sent for the entry already shown.
                box.setSelectedItemIndex (i, juce::sendNotificationSync);
                return;
            }
        throw Failure ("No entry " + name.toStdString() + " in " + id);
    }
    void unplug (const juce::String& name)
    {
        for (auto& e : endpoints) if (e.name == name) e.present = false;
        type->changed();
        // Recovery closes the replacement that JUCE opens on its own.
        check (waitFor ([this] { return manager().getCurrentAudioDevice() == nullptr; }), "Recovery kept an unrelated device open");
        refresh();
    }
    ScopedFolder folder;
    std::vector<Endpoint> endpoints { { "Speakers", 0, 2 }, { "Interface", 4, 8 }, { "Webcam mic", 1, 0 } };
    juce::ApplicationProperties properties;
    std::unique_ptr<AppStateStore> store;
    AudioEngine engine;
    FakeType* type = nullptr;
    std::unique_ptr<AudioDevicePanelComponent> panel;
};

const auto none = [] { return ko ("<< 없음 >>"); };
constexpr auto outputBox = "audio-output-device";
constexpr auto inputBox = "audio-input-device";

void outputRepick()
{
    Desk desk (savedDevice ("Interface", "11111111", "Webcam mic", "1"));
    check (desk.outputs() == 8, "The saved interface opens all channels");
    desk.pick (outputBox, none());
    check (desk.outputs() == 0 && desk.inputs() == 1, "Only the input stays open");
    desk.pick (outputBox, "Interface");
    check (desk.outputs() == 8, "Picking an output again opens " + std::to_string (desk.outputs()) + " of 8 channels");
    desk.pick (outputBox, "Speakers");
    check (desk.outputs() == 2 && desk.inputs() == 1, "A two channel output opens both channels");
}

void outputAfterRestart()
{
    Desk desk (savedDevice ("", "0", "", "0"));
    check (desk.outputs() == -1, "Nothing opens for a saved empty choice");
    desk.pick (outputBox, "Interface");
    check (desk.outputs() == 8, "The first pick after a restart opens " + std::to_string (desk.outputs()) + " of 8 channels");
    // The user's own channel choice still wins and survives a second start.
    auto setup = desk.manager().getAudioDeviceSetup();
    setup.useDefaultOutputChannels = false; setup.outputChannels = 0; setup.outputChannels.setRange (2, 2, true);
    desk.manager().setAudioDeviceSetup (setup, true);
    Desk again (desk.engine.serialiseDeviceState());
    check (again.outputs() == 2 && again.manager().getAudioDeviceSetup().outputChannels[3], "Saved output channels changed");
}

void inputRepick()
{
    Desk desk (savedDevice ("Speakers", "11", "Interface", "1100"));
    check (desk.inputs() == 2, "The saved input channels open");
    desk.pick (inputBox, none());
    check (desk.inputs() == 0 && desk.outputs() == 2, "Only the output stays open");
    desk.pick (inputBox, "Interface");
    check (desk.inputs() == 2, "Picking an input again opens " + std::to_string (desk.inputs()) + " of 2 channels");
    desk.pick (inputBox, "Webcam mic");
    check (desk.inputs() == 1 && desk.outputs() == 2, "A mono microphone opens its channel");
}

void lostOutput()
{
    Desk desk (savedDevice ("Interface", "11111111", "", "0"));
    desk.unplug ("Interface");
    check (desk.combo (outputBox).getText() != "Speakers", "A device that is not in use must not look selected");
    check (desk.combo (outputBox).getText().contains ("Interface"), "The missing device stays named, shown \""
           + desk.combo (outputBox).getText().toStdString() + "\"");
    desk.pick (outputBox, "Speakers");
    check (desk.outputs() == 2, "The replacement output does not open");
    check (desk.manager().getAudioDeviceSetup().inputDeviceName.isEmpty(), "An input nobody chose was opened: "
           + desk.manager().getAudioDeviceSetup().inputDeviceName.toStdString());
    checkText (desk.combo (outputBox).getText(), "Speakers", "Selected output");
}

void lostSharedInterface()
{
    // The same box was used in both directions, so its input is gone as well.
    Desk desk (savedDevice ("Interface", "11111111", "Interface", "11"));
    desk.unplug ("Interface");
    desk.pick (outputBox, "Speakers");
    check (desk.outputs() == 2, "The missing input blocks the replacement output");
}

void inputOnlyDevice()
{
    // One box, used as the input only. Its name is also in the output list.
    Desk desk (savedDevice ("", "0", "Interface", "11"));
    check (desk.outputs() == 0 && desk.inputs() == 2, "Only the input opens");
    checkText (desk.combo (outputBox).getText(), none(), "Output nobody selected");
    desk.pick (outputBox, "Interface");
    check (desk.outputs() == 8 && desk.inputs() == 2, "The output of the same box cannot be selected");
}

void lostInputPick()
{
    // An input pick must not accept the output JUCE would have fallen back to.
    Desk desk (savedDevice ("Interface", "11111111", "Webcam mic", "1"));
    desk.unplug ("Interface");
    desk.pick (inputBox, none());
    check (desk.outputs() == -1, "Another output opened without being chosen");
    check (desk.combo (outputBox).getText().contains ("Interface"), "The chosen output was forgotten");
}

void lostOutputReturns()
{
    Desk desk (savedDevice ("Interface", "11111111", "", "0"));
    desk.unplug ("Interface");
    for (auto& e : desk.endpoints) e.present = true;
    desk.type->changed();
    check (waitFor ([&] { return desk.outputs() == 8; }), "The returning device is not used again");
    desk.refresh();
    checkText (desk.combo (outputBox).getText(), "Interface", "Selected output after the return");
}

void waitingNamesMissingDevice()
{
    Desk desk (savedDevice ("Interface", "11111111", "Webcam mic", "1"));
    desk.endpoints[2].present = false; // The interface stays, so JUCE keeps the device open at first.
    desk.type->changed();
    juce::String text;
    waitFor ([&] { text = desk.engine.getDeviceRecoveryStatus(); return text.contains (juce::String::fromUTF8 ("장치 대기 중")); }, 5000);
    check (text.contains ("Webcam mic") && ! text.contains ("Interface"), "Name the device that is missing: " + text.toStdString());
}

struct Bench
{
    explicit Bench (const char* input = "", const char* inputChannels = "0", const char* outputChannels = "11111111")
            : desk (savedDevice ("Interface", outputChannels, input, inputChannels), false), routing (*desk.store, desk.engine),
              session (*desk.store, desk.engine), outputs (*desk.store, desk.engine, routing, session, workspace),
              workbench (host, outputs) {}
    void layout (std::vector<juce::String> positions, int subs)
    {
        juce::String error;
        positions.resize (8, "None");
        check (waitFor ([this] { return ! outputs.editsLocked(); }), "Outputs stay locked");
        check (outputs.setLayout (positions, error, subs, 0), "Layout: " + error.toStdString());
        pump (30);
    }
    Desk desk;
    std::shared_ptr<measurements::RoomCorrectionWorkspace> workspace = std::make_shared<measurements::RoomCorrectionWorkspace>();
    RoutingComponent routing;
    SpatialSession session;
    PlaybackOutputController outputs;
    juce::Component host;
    ui::SignalWorkbench workbench;
};

void crossoverWithoutSub()
{
    using Access = ui::WorkbenchTestAccess;
    Bench bench;
    bench.layout ({ "FL", "FR" }, 0);
    check (Access::section (bench.workbench, 1), "Crossover stage is closed without a subwoofer");
    checkText (Access::reason (bench.workbench, ui::WorkbenchPage::crossover), {}, "Crossover reason");
    check (! Access::section (bench.workbench, 0), "Subwoofer integration needs a subwoofer");
    check (Access::section (bench.workbench, 2), "Physical MIMO needs speakers only");
    bench.layout ({ "FL", "FR", "SUB1" }, 1);
    check (Access::section (bench.workbench, 0) && Access::section (bench.workbench, 1), "2.1 keeps both stages");
    bench.layout ({ "FC" }, 0);
    check (! Access::section (bench.workbench, 1), "Crossover needs front left and right");
    check (Access::reason (bench.workbench, ui::WorkbenchPage::crossover).isNotEmpty(), "Closed stage has no reason");
}

juce::File mimoResources() { return juce::File::getCurrentWorkingDirectory().getChildFile ("tools/lowband_mimo_generator"); }

std::unique_ptr<MimoDesigner> designer (std::initializer_list<std::pair<const char*, juce::var>> settings = {}, bool source = false,
                                        MimoDesigner::CaptureFactory capture = {})
{
    auto recipe = mimo::emptyRecipe (source);
    for (const auto& s : settings) recipe["measurement"]["settings"].getDynamicObject()->setProperty (s.first, s.second);
    return std::make_unique<MimoDesigner> (recipe, std::move (capture), std::function<void (juce::var)> {}, MimoDesigner::Apply {}, mimoResources());
}
juce::Component& option (MimoDesigner& d, const juce::String& key)
{
    std::function<juce::Component* (juce::Component&)> search = [&] (juce::Component& c) -> juce::Component*
    {
        // Every field owns three controls with the same ID; only one is visible.
        if (c.getComponentID() == "mimo.option." + key && c.isVisible()) return &c;
        for (auto* child : c.getChildren()) if (auto* found = search (*child)) return found;
        // Pages of the closed steps are not in the tree.
        if (auto* tabs = dynamic_cast<juce::TabbedComponent*> (&c))
            for (int i = 0; i < tabs->getNumTabs(); ++i)
                if (auto* found = search (*tabs->getTabContentComponent (i))) return found;
        return nullptr;
    };
    auto* found = search (d);
    check (found != nullptr, "No option " + key.toStdString());
    return *found;
}

void mimoNumbers()
{
    auto d = designer ({ { "regularization", 0.1 }, { "support_high_hz", 120.0 } });
    checkText (dynamic_cast<juce::TextEditor&> (option (*d, "regularization")).getText(), "0.1", "Stored 0.1");
    checkText (dynamic_cast<juce::TextEditor&> (option (*d, "support_high_hz")).getText(), "120", "Whole number");
    // The text must still hold every stored digit, or opening the form would change the design.
    const double exact = 0.1 + 0.2;
    auto precise = designer ({ { "regularization", exact } });
    check (dynamic_cast<juce::TextEditor&> (option (*precise, "regularization")).getText().getDoubleValue() == exact, "Stored digits were lost");
}

void mimoDecay()
{
    const auto enabled = [] (MimoDesigner& d) { return option (d, "iir_max_decay_ms").isEnabled(); };
    check (! enabled (*designer ({ { "backend", "iir" }, { "iir_pole_strategy", "logarithmic" } })), "Decay limit has no effect here");
    check (! enabled (*designer ({ { "backend", "fir" }, { "iir_pole_strategy", "adaptive" } })), "FIR has no IIR decay");
    auto d = designer ({ { "backend", "iir" }, { "iir_pole_strategy", "adaptive" }, { "iir_max_decay_ms", 333.0 } });
    check (enabled (*d), "Adaptive IIR uses the decay limit");
    auto& strategy = dynamic_cast<juce::ComboBox&> (option (*d, "iir_pole_strategy"));
    strategy.setSelectedId (1, juce::sendNotificationSync);
    check (! enabled (*d), "Changing the pole placement keeps an unused limit open");
    checkNear ((double) MimoDesignerTestAccess::recipe (*d)["measurement"]["settings"]["iir_max_decay_ms"], 333, 0, "Stored decay");
    strategy.setSelectedId (2, juce::sendNotificationSync);
    check (enabled (*d), "The limit does not come back");
    check (option (*d, "iir_sections").isEnabled(), "Other IIR settings stay open");
}

juce::var reviewOf (const char* settings, const char* extra)
{
    return juce::JSON::parse (juce::String (R"({"eligible":true,"curves":[],"maximum_row_gain_db":1.5,"settings":{"correction_low_hz":15,"support_high_hz":120,)")
                              + settings + "}," + extra + "}");
}

void mimoLatency()
{
    auto d = designer();
    const auto show = [&] (const char* settings, const char* extra) { return MimoDesignerTestAccess::review (*d, reviewOf (settings, extra)); };
    const auto current = show (R"("new_runtime_latency_ms":5.333333333333333,"backend":"fir")",
                               R"("added_delay_ms":12.5,"reserved_delay_ms":15,"processing_latency_samples":256)");
    check (current.contains (ko ("추가 지연 (예상)  12.50 ms")) && current.contains (ko ("예약한 한도  15.00 ms"))
           && current.contains (ko ("처리 버퍼  256")), "Latency lines: " + current.toStdString());
    check (! current.contains (ko ("처리 버퍼 한도보다")), "A sufficient budget is not a problem");
    const auto shortBudget = show (R"("new_runtime_latency_ms":2.6666666666666665,"backend":"fir")",
                                   R"("added_delay_ms":12.5,"reserved_delay_ms":15,"processing_latency_samples":256)");
    check (shortBudget.contains (ko ("처리 버퍼 한도보다")), "A budget below the needed buffer is not explained");
    const auto old = show (R"("new_runtime_latency_ms":5.333333333333333)", R"("added_delay_ms":15)");
    check (old.contains (ko ("예약한 지연  15.00 ms")) && ! old.contains (ko ("(예상)")), "An old review stores a reservation only");
}

void mimoCaptureRefused()
{
    auto d = designer ({}, false, [] { return MimoDesigner::CaptureWork {}; });
    const auto before = MimoDesignerTestAccess::status (*d);
    MimoDesignerTestAccess::capture (*d);
    check (MimoDesignerTestAccess::status (*d) != before, "The button does nothing and says nothing");
}

juce::var releaseFeed()
{
    return juce::JSON::parse (R"json([
        {"tag_name":"v3","draft":false,"prerelease":false,"published_at":"2026-12-22T00:00:00Z","assets":[{"name":"SPARC-DSP-macOS-arm64.zip"}]},
        {"tag_name":"v4","draft":true,"prerelease":false,"published_at":"2026-12-23T00:00:00Z","assets":[{"name":"SPARC-DSP-macOS-arm64.zip"},{"name":"SPARC-DSP-Setup-x64.exe"}]},
        {"tag_name":"v2","draft":false,"prerelease":true,"published_at":"2026-12-20T00:00:00Z","assets":[{"name":"SPARC-DSP-Setup-x64.exe"}]},
        {"tag_name":"v1","draft":false,"prerelease":false,"published_at":"2026-12-19T00:00:00Z","assets":[{"name":"SPARC-DSP-Windows-x64.zip"},{"name":"SPARC-DSP-macOS-arm64.zip"}]}
    ])json");
}

void releaseSelection()
{
    using releases::Platform;
    const auto status = [] (const juce::var& v) { return v["status"].toString(); };
    const auto mac = releases::selectRelease (releaseFeed(), "v1", Platform::macos);
    checkText (mac["tag"].toString(), "v3", "Newest Mac release");
    check (status (mac).contains (ko ("업데이트 가능")), "Mac update offered");
    checkText (releases::selectRelease (releaseFeed(), "v1", Platform::windows)["tag"].toString(), "v2", "Newest Windows release");
    check (status (releases::selectRelease (releaseFeed(), "v3", Platform::macos)).contains (ko ("새 버전 없음")), "Current Mac release");
    // A Windows user who runs v2 is not told about the Mac-only v3.
    check (status (releases::selectRelease (releaseFeed(), "v2", Platform::windows)).contains (ko ("새 버전 없음")), "Current Windows release");
    const auto windowsOnly = juce::JSON::parse (R"json([{"tag_name":"v2","draft":false,"prerelease":true,"published_at":"2026-12-20T00:00:00Z","assets":[{"name":"SPARC-DSP-Setup-x64.exe"}]}])json");
    const auto missing = releases::selectRelease (windowsOnly, "", Platform::macos);
    check (missing["tag"].toString().isEmpty() && status (missing).contains (ko ("Mac용 파일이 없습니다")), "Missing Mac download: " + status (missing).toStdString());
    check (status (releases::selectRelease ({}, "", Platform::macos)).contains (ko ("확인 실패")), "A failed request is not a missing download");

    ScopedFolder folder;
    const auto bundle = folder.path.getChildFile ("SPARC DSP.app"), exe = bundle.getChildFile ("Contents/MacOS/SPARC DSP");
    check (bundle.getChildFile ("Contents/Resources").createDirectory().wasOk(), "bundle");
    checkText (releases::tagFileFor (exe, bundle).getFullPathName(), bundle.getChildFile ("Contents/Resources/RELEASE-TAG.txt").getFullPathName(), "Tag of an app bundle");
    const auto program = folder.path.getChildFile ("SPARC DSP.exe");
    checkText (releases::tagFileFor (program, program).getFullPathName(), folder.path.getChildFile ("RELEASE-TAG.txt").getFullPathName(), "Tag beside a program");
}

void releasePanel()
{
    // No request leaves the test; the answer is a stored feed.
    std::atomic<int> calls { 0 };
    juce::var feed = releaseFeed();
    ReleasePanel panel ([&] { ++calls; return releases::selectRelease (feed, "v1", releases::Platform::macos); });
    panel.setSize (420, ReleasePanel::height);
    check (findId<juce::Label> (panel, "release.version").getText().contains (SPARC_DSP_VERSION_STRING), "Version line");
    auto& button = findId<juce::TextButton> (panel, "release.check");
    auto& status = findId<juce::Label> (panel, "release.status");
    check (calls == 0 && findId<juce::TextButton> (panel, "release.open").isEnabled(), "Nothing is requested before a click");
    checkText (panel.page().toString (false), "https://github.com/Neu5Gc/SPARC-DSP/releases", "Release list");
    button.onClick();
    check (! button.isEnabled(), "A second check cannot start");
    check (waitFor ([&] { return button.isEnabled(); }), "The check does not finish");
    check (calls == 1 && status.getText().contains ("v3"), "Result: " + status.getText().toStdString());
    checkText (panel.page().toString (false), "https://github.com/Neu5Gc/SPARC-DSP/releases/tag/v3", "Found release");
    check (status.getHeight() >= 32, "Two lines of status fit");
}

void releasePanelClosed()
{
    // Leaving the page while a request runs must not touch the panel again.
    auto gate = std::make_shared<juce::WaitableEvent>(), done = std::make_shared<juce::WaitableEvent>();
    auto panel = std::make_unique<ReleasePanel> ([gate, done] { gate->wait (20000); done->signal(); return juce::var(); });
    findId<juce::TextButton> (*panel, "release.check").onClick();
    panel.reset();
    gate->signal();
    check (done->wait (20000), "The request did not finish");
    pump (30);
}

void closeGuard()
{
    juce::Component window;
    ui::MeasurementCloseGuard guard (window);
    int closed = 0, stopped = 0, asked = 0;
    bool measuring = false;
    std::function<void (bool)> answer;
    guard.isMeasuring = [&] { return measuring; };
    guard.stopMeasuring = [&] { ++stopped; measuring = false; };
    guard.ask = [&] (std::function<void (bool)> reply) { ++asked; answer = std::move (reply); };
    const auto request = [&] { guard.request ([&] { ++closed; }); };
    request();
    check (closed == 1 && asked == 0, "An idle window closes without a question");
    measuring = true;
    request(); request();
    check (closed == 1 && asked == 1, "A running measurement asks once");
    answer (false);
    check (closed == 1 && stopped == 0 && measuring, "Continuing keeps the measurement");
    request();
    answer (true);
    check (closed == 2 && stopped == 1 && asked == 2, "Stopping ends the measurement and closes");
    measuring = true;
    request();
    measuring = false;
    answer (true);
    check (closed == 3 && stopped == 1, "A measurement that finished meanwhile is not cancelled");

    // A stop that needs time, for example a worker that must notice the cancel.
    guard.stopMeasuring = [&] { ++stopped; };
    measuring = true;
    request(); answer (true);
    pump (150);
    check (closed == 3 && stopped == 2, "Closing did not wait for the end of the measurement");
    request();
    check (asked == 4, "A second close request asks again while the first one waits");
    measuring = false;
    check (waitFor ([&] { return closed == 4; }), "The window stays open after the measurement ended");
}

void closeDuringSave()
{
    juce::Component window;
    ui::MeasurementCloseGuard guard (window);
    bool measuring = false;
    int closed = 0, reported = 0, stopped = 0;
    guard.isMeasuring = [&] { return measuring; };
    guard.stopMeasuring = [&] { ++stopped; };
    guard.reportStillMeasuring = [&] { ++reported; };
    std::function<void()> saved;
    const auto request = [&]
    {
        ui::requestWindowClose (guard, [&] (std::function<void()> ready) { saved = std::move (ready); },
                                [&] { ++closed; });
    };
    request();
    check (saved && closed == 0, "The close is waiting for the archive write");
    measuring = true;
    std::exchange (saved, {})();
    check (closed == 0 && stopped == 0 && reported == 1, "A measurement started during save must keep the window open");
    measuring = false;
    request();
    check (saved && closed == 0, "A fresh close request must check the project again");
    saved();
    check (closed == 1 && reported == 1, "The idle window closes after saving");
}

void roomMeasurementPorts()
{
    Bench bench ("Interface", "11", "11");
    auto& engine = bench.desk.engine;
    auto& session = engine.getMeasurementSession();
    MeasurementComponent room (*bench.desk.store, session, MeasurementComponent::PageMode::omnidirectionalOnly, {}, bench.workspace);
    auto& omni = *room.getOmnidirectionalMeasurementComponent();
    ui::connectRoomMeasurementRouting (omni, engine, bench.routing);
    check (omni.outputRoutingReady(), "The original two ports must be usable");
    engine.setPlaybackOutputHeld (true);
    check (! omni.outputRoutingReady(), "A routing hold prevents room measurement");
    engine.setPlaybackOutputHeld (false);
    check (omni.outputRoutingReady(), "A released hold with unchanged ports allows measurement");

    // Leave the number of outputs unchanged and start immediately, before a controller timer can run.
    auto setup = bench.desk.manager().getAudioDeviceSetup();
    setup.useDefaultOutputChannels = false;
    setup.outputChannels = 0;
    setup.outputChannels.setRange (2, 2, true);
    check (bench.desk.manager().setAudioDeviceSetup (setup, true).isEmpty(), "Switch the active pair");
    check (bench.desk.outputs() == 2 && bench.outputs.connectionReviewNeeded(), "The new pair needs explicit review");
    check (! omni.outputRoutingReady(), "A change of physical ports must invalidate the measurement targets");
    findId<juce::Button> (omni, "measurement.capture.start").onClick();
    check (! session.isMeasurementWorkflowBusy(), "A room sweep must not start on the previous row indices");
    check (omni.getInputDiagnosticStatus().contains (ko ("출력 포트")), "Show the reason a sweep was refused");
}

// Starts a real measurement on a page that is not showing and closes the window.
void closeWhileMeasuring (Desk& desk, juce::Component& page, juce::Button& start, const std::string& what)
{
    auto& session = desk.engine.getMeasurementSession();
    check (start.isEnabled(), what + " cannot start: " + start.getTooltip().toStdString());
    check (! page.isShowing(), what + " is meant to be hidden");
    // Without audio callbacks a measurement gives up on its own, on a busy computer within this pump.
    for (int attempt = 0; attempt < 10 && ! session.isMeasurementWorkflowBusy(); ++attempt)
    {
        start.onClick();
        check (session.isMeasurementWorkflowBusy(), what + " did not start");
        pump (400);
    }
    check (session.isMeasurementWorkflowBusy(), what + " ended by itself, so the stop is not tested");
    juce::Component window;
    ui::MeasurementCloseGuard guard (window);
    int closed = 0, late = 0;
    guard.isMeasuring = [&] { return session.isMeasurementWorkflowBusy(); };
    guard.stopMeasuring = [&]
    {
        check (! session.cancelMeasurementCapture() && session.isMeasurementWorkflowBusy(), what + " has no owner");
        ui::pressStopControls (page);
        // Without audio callbacks a measurement gives up later on its own. That must not
        // pass for a stop. Only a sweep that is still being prepared ends a moment later.
        check (! session.isMeasurementWorkflowBusy() || findId<juce::Label> (page, "measurement.capture.state").getText().contains (ko ("취소 중")),
               what + " was not stopped");
    };
    guard.reportStillMeasuring = [&] { ++late; };
    guard.ask = [] (std::function<void (bool)> reply) { reply (true); };
    guard.request ([&] { check (! session.isMeasurementWorkflowBusy(), what + " still runs when the project is saved"); ++closed; });
    check (waitFor ([&] { return closed + late > 0; }) && closed == 1, what + " keeps the window open");
    // The controls are safe on an idle page and start nothing.
    ui::pressStopControls (page);
    pump (30);
    check (! session.isMeasurementWorkflowBusy() && start.isEnabled(), what + " is not idle afterwards");
}

void closeStopsOwner()
{
    using Page = MeasurementComponent;
    {
        Desk desk (savedDevice ("Interface", "11111111", "Interface", "1111"), false);
        auto& session = desk.engine.getMeasurementSession();
        constexpr auto sweep = "measurement.capture.start";
        Page ears (*desk.store, session, Page::PageMode::binauralOnly);
        closeWhileMeasuring (desk, ears, findId<juce::Button> (ears, "measurement.capture.levelCheck"), "Ear level check");
        closeWhileMeasuring (desk, ears, findId<juce::Button> (ears, sweep), "Ear sweep");
        Page room (*desk.store, session, Page::PageMode::omnidirectionalOnly);
        // This stop-control fixture uses a fixed, known interface without a playback controller.
        room.getOmnidirectionalMeasurementComponent()->outputRoutingReady = [] { return true; };
        closeWhileMeasuring (desk, room, findId<juce::Button> (*room.getOmnidirectionalMeasurementComponent(), sweep), "Room sweep");
        LayoutSweepMeasurementComponent speakers (session, [] { return spatial::makeLayout (spatial::LayoutKind::stereo); });
        closeWhileMeasuring (desk, speakers, findId<juce::Button> (speakers, sweep), "Speaker sweep");
        LayoutSweepMeasurementComponent phones (session, {}, true);
        closeWhileMeasuring (desk, phones, findId<juce::Button> (phones, sweep), "Headphone sweep");
    }
    Bench bench ("Interface", "11");
    bench.layout ({ "FL", "FR", "SUB1" }, 1);
    bench.outputs.configureHeadphoneChannels (6, 7);
    bench.outputs.select (PlaybackOutputType::headphones);
    const auto ready = [&] { return ! bench.outputs.editsLocked() && bench.outputs.selectedRoutingInstalled(); };
    check (waitFor (ready), "Headphones are not ready");
    bench.outputs.include (true, false);
    check (waitFor (ready), "Headphones with a subwoofer are not ready");
    HeadphoneWornMeasurementComponent worn (bench.outputs, bench.desk.engine, bench.workspace);
    findId<juce::TextEditor> (worn, "worn.headphoneIdentity").setText ("Model", juce::sendNotificationSync);
    for (auto* child : worn.getChildren())
        if (auto* confirm = dynamic_cast<juce::ToggleButton*> (child)) confirm->setToggleState (true, juce::sendNotificationSync);
    closeWhileMeasuring (bench.desk, worn, findId<juce::Button> (worn, "measurement.capture.start"), "Worn headphone measurement");
}

void closeTimeLimit()
{
    juce::Component window;
    ui::MeasurementCloseGuard guard (window);
    int closed = 0, late = 0;
    bool measuring = true;
    guard.waitLimitMs = 100;
    guard.isMeasuring = [&] { return measuring; };
    guard.reportStillMeasuring = [&] { ++late; };
    guard.ask = [] (std::function<void (bool)> reply) { reply (true); };
    guard.request ([&] { ++closed; });
    check (waitFor ([&] { return late == 1; }) && closed == 0, "A measurement that does not end is not reported");
    measuring = false;
    pump (150);
    check (closed == 0 && late == 1, "The window closed after it said that it stays open");
    guard.request ([&] { ++closed; });
    check (closed == 1, "Closing is refused after a report");
}

void deviceTexts()
{
    check (! audio_device::captureHearsOwnOutput (true, "Speakers", "Speakers"), "Own sound is left out");
   #if JUCE_MAC
    // The tap has its own name, so comparing names never warned here.
    check (audio_device::captureHearsOwnOutput (false, ko ("macOS 시스템 오디오 (SPARC 제외)"), "Speakers"), "The tap records this app");
    Desk desk (savedDevice ("Speakers", "11", "Interface", "11"));
    std::function<void (juce::Component&)> visit = [&] (juce::Component& c)
    {
        juce::StringArray texts;
        if (auto* tip = dynamic_cast<juce::SettableTooltipClient*> (&c)) texts.add (tip->getTooltip());
        if (auto* label = dynamic_cast<juce::Label*> (&c)) texts.add (label->getText());
        if (auto* box = dynamic_cast<juce::ComboBox*> (&c)) for (int i = 0; i < box->getNumItems(); ++i) texts.add (box->getItemText (i));
        for (const auto& text : texts)
            for (const auto* word : { "ASIO", "WASAPI", "Windows", "Virtual AVR" })
                check (! text.contains (word), "Windows wording on a Mac: " + text.toStdString());
        for (auto* child : c.getChildren()) visit (*child);
    };
    visit (*desk.panel);
    check (! audio_device_reset::confirmationMessage().contains ("Windows"), "Reset question");
   #else
    check (audio_device::captureHearsOwnOutput (false, "speakers", "Speakers"), "Same endpoint");
    check (! audio_device::captureHearsOwnOutput (false, "HDMI", "Speakers"), "Another endpoint");
    check (audio_device_reset::confirmationMessage().contains ("Windows"), "Reset question");
   #endif
}

void outputNeededFirst()
{
    const auto notice = [] (Desk& desk)
    {
        juce::String found;
        std::function<void (juce::Component&)> visit = [&] (juce::Component& c)
        {
            if (auto* label = dynamic_cast<juce::Label*> (&c))
                if (label->getText().startsWith (ko ("입력 장치 오류: "))) found = label->getText();
            for (auto* child : c.getChildren()) visit (*child);
        };
        visit (*desk.panel);
        return found;
    };
    for (const bool returns : { false, true })
    {
        Desk desk (savedDevice ("Interface", "11111111", "Webcam mic", "1"));
        checkText (notice (desk), {}, "Message before anything failed");
        desk.unplug ("Interface");
        desk.pick (inputBox, none());
        desk.refresh();
        check (notice (desk).contains ("Interface"), "The missing output is not named while it is needed");
        if (returns)
        {
            for (auto& e : desk.endpoints) e.present = true;
            desk.type->changed();
            check (waitFor ([&] { return desk.outputs() == 8; }), "The returning output is not used");
        }
        else desk.pick (outputBox, "Speakers");
        desk.refresh();
        checkText (notice (desk), {}, "The solved problem is still shown");
        desk.pick (inputBox, none());
        check (desk.inputs() == 0 && desk.outputs() == (returns ? 8 : 2), "The input cannot be changed afterwards");
    }
    // A driver error is not solved by an output that is present.
    Desk desk (savedDevice ("Speakers", "11", "", "0"));
    desk.endpoints[2].present = false;
    desk.type->scanForDevices();
    desk.pick (inputBox, "Webcam mic");
    desk.refresh();
    check (notice (desk).contains ("Webcam mic"), "The driver error disappeared: " + notice (desk).toStdString());
}

juce::String channelList (const std::vector<int>& ports)
{
    juce::String id = "Fake|Interface|outputs:";
    for (const int port : ports) id << port << ",";
    return id + ";";
}

// Two outputs of an eight-channel interface are in use; then one channel is switched off.
PlaybackOutputState usedOutputs (PlaybackOutputType type, int first, int second, bool oldProject)
{
    PlaybackOutputState state;
    std::vector<int> all;
    state.layout.outputChannels.resize (8);
    for (int i = 0; i < 8; ++i)
    {
        state.layout.outputChannels[(size_t) i].role = OutputRole::none;
        all.push_back (i);
        if (! oldProject) state.ports.push_back (juce::StringArray ("Fake|Interface|" + juce::String (i)));
    }
    state.selected = type;
    auto& bank = state.active();
    if (type == PlaybackOutputType::headphones) { bank.headphoneLeft = first; bank.headphoneRight = second; }
    else
        for (const int output : { first, second })
        {
            auto& channel = state.layout.outputChannels[(size_t) output];
            channel.role = OutputRole::speaker;
            channel.speakerPosition = output == first ? "FL" : "FR";
        }
    for (auto& b : state.banks)
    {
        b.routing.outputChannels = state.layout.outputChannels;
        b.configured = b.correctionReviewed = true;
        b.includedSubCount = b.includedTrCount = 0;
        b.topology = channelList (all);
    }
    return state;
}

void recoveryFollowsThePorts()
{
    using Action = PlaybackRecoveryAction;
    for (const auto type : { PlaybackOutputType::speakers, PlaybackOutputType::headphones })
        for (const bool oldProject : { false, true })
            for (int first = 0; first < 8; ++first)
                for (int second = 0; second < 8; ++second)
                    for (int off = -1; off < 8 && first != second; ++off)
                    {
                        const bool phones = type == PlaybackOutputType::headphones;
                        const auto state = usedOutputs (type, first, second, oldProject);
                        std::vector<int> on;
                        for (int i = 0; i < 8; ++i) if (i != off) on.push_back (i);
                        const auto topology = channelList (on);
                        const bool lost = off == first || off == second;
                        const auto what = std::string (phones ? "Headphones " : "Speakers ") + std::to_string (first + 1) + "/" + std::to_string (second + 1)
                            + ", channel " + std::to_string (off + 1) + " off" + (oldProject ? ", old project" : "");
                        for (const bool retry : { false, true })
                        {
                            const auto expected = lost ? (phones ? Action::headphoneConnections : Action::audioDevices)
                                : off < 0 && retry ? Action::renderer : Action::outputReview;
                            check (playbackOutputRecoveryAction (Action::outputReview, state, (int) on.size(), retry, topology) == expected,
                                   what + ": wrong button");
                        }
                        check (playbackOutputsConnected (state, (int) on.size(), topology) != lost, what + ": setup guide");
                        if (! phones) continue;
                        const PlaybackEars ears (orderOutputs (state, topology), state.active(), (int) on.size());
                        check (ears.assigned && ears.connected != lost, what + ": state of the ears");
                        if (! lost) check (on[(size_t) ears.left] == first && on[(size_t) ears.right] == second, what + ": another channel is named");
                    }
    // Nothing assigned, one output for both ears, no output at all, and another hold keep their own answers.
    auto state = usedOutputs (PlaybackOutputType::headphones, 3, 4, false);
    const auto topology = state.active().topology;
    const auto action = [&] (int available) { return playbackOutputRecoveryAction (Action::outputReview, state, available, false, topology); };
    check (action (8) == Action::outputReview && action (0) == Action::audioDevices, "Connected headphones");
    check (playbackOutputRecoveryAction (Action::project, state, 8, false, topology) == Action::project, "Another hold");
    state.active().headphoneRight = 3;
    check (action (8) == Action::headphoneConnections && ! PlaybackEars (orderOutputs (state, topology), state.active(), 8).assigned, "Both ears on one output");
    state.active().headphoneRight = -1;
    check (action (8) == Action::headphoneConnections && ! PlaybackEars (orderOutputs (state, topology), state.active(), 8).assigned, "One ear without an output");
    // Only as many subwoofers as were applied count.
    state = usedOutputs (PlaybackOutputType::speakers, 0, 1, false);
    for (const int sub : { 5, 6 })
        for (auto* outputs : { &state.layout, &state.banks[0].routing })
        { outputs->outputChannels[(size_t) sub].role = OutputRole::lfe; outputs->outputChannels[(size_t) sub].speakerPosition = "SUB" + juce::String (sub - 4); }
    state.active().includeSubs = true;
    for (const int count : { 1, 2 })
    {
        state.active().includedSubCount = count;
        check (playbackOutputRecoveryAction (Action::outputReview, state, 7, false, channelList ({ 0, 1, 2, 3, 4, 5, 7 }))
               == (count == 2 ? Action::audioDevices : Action::outputReview), "Subwoofers in use: " + std::to_string (count));
    }
    PlaybackProblemFacts facts;
    facts.headphonesUnmapped = true;
    check (playbackProblemText (facts).headline.contains (ko ("미배정")), "Headphones without outputs");
    facts.headphonesUnmapped = false;
    facts.headphonesLost = true;
    const auto lost = playbackProblemText (facts);
    check (lost.headline.isNotEmpty() && ! lost.headline.contains (ko ("미배정")) && lost.detail.contains (ko ("현재 장치에 없습니다")), "Lost headphone outputs");
}

// Engine states reach this page as English sentences.
void audioStatusIsKorean()
{
    AudioEngine engine;
    AudioStatusComponent page (engine);
    page.setSize (1000, 900);
    juce::StringArray english;
    std::function<void (juce::Component&)> visit = [&] (juce::Component& c)
    {
        if (auto* label = dynamic_cast<juce::Label*> (&c))
            for (const auto& line : juce::StringArray::fromLines (label->getText()))
            {
                bool korean = false;
                int letters = 0, longest = 0;
                for (auto p = line.getCharPointer(); ! p.isEmpty(); ++p)
                {
                    korean = korean || (*p >= 0xac00 && *p <= 0xd7a3);
                    letters = *p >= 'a' && *p <= 'z' ? letters + 1 : 0;
                    longest = std::max (longest, letters);
                }
                if (! korean && longest > 4) english.add (line);
            }
        for (auto* child : c.getChildren()) visit (*child);
    };
    visit (page);
    check (engine.getFixedRmsStatus().isNotEmpty(), "Nothing to translate");
    check (english.isEmpty(), "English on the audio status page: " + english.joinIntoString (" | ").toStdString());
}

Suite suite { "shell", {
    { "output_repick", outputRepick },
    { "output_after_restart", outputAfterRestart },
    { "input_repick", inputRepick },
    { "lost_output", lostOutput },
    { "lost_shared_interface", lostSharedInterface },
    { "input_only_device", inputOnlyDevice },
    { "lost_input_pick", lostInputPick },
    { "lost_output_returns", lostOutputReturns },
    { "waiting_names_missing_device", waitingNamesMissingDevice },
    { "crossover_without_sub", crossoverWithoutSub },
    { "mimo_numbers", mimoNumbers },
    { "mimo_decay", mimoDecay },
    { "mimo_latency", mimoLatency },
    { "mimo_capture_refused", mimoCaptureRefused },
    { "release_selection", releaseSelection },
    { "release_panel", releasePanel },
    { "release_panel_closed", releasePanelClosed },
    { "close_guard", closeGuard },
    { "close_during_save", closeDuringSave },
    { "room_measurement_ports", roomMeasurementPorts },
    { "close_stops_owner", closeStopsOwner },
    { "close_time_limit", closeTimeLimit },
    { "device_texts", deviceTexts },
    { "output_needed_first", outputNeededFirst },
    { "recovery_ports", recoveryFollowsThePorts },
    { "audio_status_texts", audioStatusIsKorean },
} };
}
