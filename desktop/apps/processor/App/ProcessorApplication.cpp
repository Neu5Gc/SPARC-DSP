#include "ProcessorApplication.h"
#include "AdaptiveXtc/AsymmetricRoomXtcRenderer.h"
#include "AdaptiveXtc/MultiListener3PersonXtcRenderer.h"
#include "AdaptiveXtc/MasterFlagshipV2Renderer.h"
#include "AdaptiveXtc/MasterFlagshipXtcRenderer.h"
#include "Spatialization/FrontalExternalizationProcessor.h"
#include "Diagnostics/BlindBrirQualityVerifier.h"
#include "AdaptiveXtc/SpeakerHeadphoneBridge.h"
#include "AdaptiveXtc/MultiRateXtcRenderer.h"
#include "Diagnostics/BrirQualityVerifier.h"
#include "AdaptiveXtc/BeatBacchXtcRenderer.h"
#include "AdaptiveXtc/ReverberantXtcRenderer.h"
#include "RoomCorrection/AutoRoomCalibrator.h"
#include "Spatialization/BayesianHrtfSelector.h"
#include "Spatialization/DynamicVirtualRoomProcessor.h"
#include "Spatialization/NearfieldDistanceProcessor.h"
#include "Ui/Settings/BootModePanel.h"
#include "HeadTracking/PackagedTrackingRuntime.h"
#include "Persistence/UxLabProfile.h"
#include <iostream>
#include <cstdint>

#if JUCE_WINDOWS
 #ifndef NOMINMAX
  #define NOMINMAX
 #endif
 #include <windows.h>
#endif

#include "AppIdentity.h"
#include "Audio/VirtualAvr/AvrBootstrap.h"
#include "Ui/MainWindow/StudioTheme.h"
#include "MeasurementWindow.h"
#include "Persistence/AppPaths.h"
#include "Ui/MainWindow/ProcessorWindow.h"


namespace xtc
{
namespace
{
ProcessorApplication::LaunchMode parseLaunchMode (const juce::StringArray& arguments)
{
    return arguments.contains ("--capture", true)
        ? ProcessorApplication::LaunchMode::capture
        : ProcessorApplication::LaunchMode::processor;
}

juce::String instanceLockNameForMode (ProcessorApplication::LaunchMode mode)
{
    return ux_lab::instanceLockName(mode == ProcessorApplication::LaunchMode::capture);
}
}

namespace
{
// Exercise the actual executable's static library linkage in disconnected
// review mode. No device, personal filter bank or measurement is required.
juce::StringArray checkDspModules()
{
    juce::StringArray failures;
    constexpr double rate = 48000;
    constexpr int block = 128;
    if (! std::make_unique<spatial::NearfieldDistanceProcessor>()->prepare (rate, block, 2))
        failures.add ("NearfieldDistanceProcessor");
    if (! std::make_unique<spatial::DynamicVirtualRoomProcessor>()->prepare (rate, block, 2))
        failures.add ("DynamicVirtualRoomProcessor");
    if (! std::make_unique<adaptive::BeatBacchXtcRenderer>()->prepare (rate, block))
        failures.add ("BeatBacchXtcRenderer");
    if (! std::make_unique<adaptive::ReverberantXtcRenderer>()->prepare (rate, block))
        failures.add ("ReverberantXtcRenderer");
    if (! std::make_unique<room::AutoCalibrationProcessor>()->prepare (rate, 3))
        failures.add ("AutoRoomCalibrator");

    using Selector = spatial::BayesianHrtfSelector;
    const Selector::Features features[2] { {}, { 1.0 } };
    const Selector::Pair pair { 0, 1 };
    const double likelihood[] { 0.75, 0.25 };
    double entropy[2] {}, posterior[2] {};
    Selector::Catalog catalog;
    Selector selector;
    if (! catalog.prepare (features, 2, &pair, 1, likelihood, entropy, 2)
        || ! selector.prepare (catalog, posterior, 2) || selector.ask() != 0 || ! selector.answer (true))
        failures.add ("BayesianHrtfSelector");
    using Master = adaptive::MasterFlagshipXtcRenderer;
    static const Master::Bank bank {};
    Master master;
    spatial::FrontalExternalizationProcessor frontal;
    spatial::FrontalExternalizationProcessor::Hrir ir {};
    ir[0] = ir[280] = 1;
    float mono[block] {}, stereo[2 * block] {};
    if (! master.prepare (bank, false)
        || master.process (mono, mono, stereo, stereo + block, block, nullptr) != 1)
        failures.add ("MasterFlagshipXtcRenderer");
    adaptive::AsymmetricRoomXtcRenderer roomXtc;
    adaptive::MultiListener3PersonXtcRenderer sofa;
    adaptive::MasterFlagshipV2Renderer masterV2;
    float speakers[9][block] {};
    float* planes[9];
    for (int i = 0; i < 9; ++i)
        planes[i] = speakers[i];
    if (! roomXtc.prepare (bank) || ! roomXtc.process (mono, mono, planes[0], planes[1], block))
        failures.add ("AsymmetricRoomXtcRenderer");
    if (! sofa.prepare (bank, 9) || ! sofa.process (mono, mono, planes, block))
        failures.add ("MultiListener3PersonXtcRenderer");
    if (! masterV2.prepare (48000, bank, 192) || ! masterV2.process (mono, mono, planes[0], planes[1], 0, false))
        failures.add ("MasterFlagshipV2Renderer");
    if (! frontal.prepare (ir) || ! frontal.setConfig ({})
        || ! frontal.process (mono, mono, stereo, block))
        failures.add ("FrontalExternalizationProcessor");
    double probe[2 * block] {};
    probe[4] = probe[9] = 0.5;
    using Verifier = diagnostics::BrirQualityVerifier;
    if (Verifier::verify (probe, block, probe, block).issue != Verifier::Clean)
        failures.add ("BrirQualityVerifier");
    using Blind = diagnostics::BlindBrirQualityVerifier;
    if (Blind::verify (probe, block, 48000, 1).issue != Blind::Clean)
        failures.add ("BlindBrirQualityVerifier");
    using Bridge = adaptive::SpeakerHeadphoneBridge;
    const Bridge::Coefficients unity { 1,0,0, 1,0,0, 1,0,0, 1,0,0, 1,0,0, 1,0,0 };
    if (! std::make_unique<Bridge>()->prepare (48000, unity))
        failures.add ("SpeakerHeadphoneBridge");
    adaptive::MultiRateXtcRenderer multi;
    const float identity[4 * adaptive::MultiRateXtcRenderer::N] { 1, 0, 0, 1 };
    for (int fs : { 44100, 48000, 88200, 96000 })
        if (! multi.prepare (fs, identity, multi.taps (fs)))
            failures.add ("MultiRateXtcRenderer");
    return failures;
}

// Review files are never allowed into profiles, packaged apps, or peer output.
bool reviewPathHasNoLinkedAncestors (juce::File file)
{
    for (;;)
    {
       #if JUCE_WINDOWS
        const auto attributes = GetFileAttributesW (file.getFullPathName().toWideCharPointer());
        if (attributes == INVALID_FILE_ATTRIBUTES)
        {
            const auto error = GetLastError();
            if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND)
                return false;
        }
        else if ((attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
            return false;
       #else
        if (file.isSymbolicLink()) return false;
       #endif
        const auto parent = file.getParentDirectory();
        if (parent == file) return true;
        file = parent;
    }
}

juce::File reviewOutputRoot (bool capture)
{
    return ux_lab::dataRoot().getChildFile ("Screens")
        .getChildFile (ux_lab::variantId).getChildFile (capture ? "capture" : "processor");
}

bool reviewOutputAllowed (const juce::File& directory, bool capture)
{
    const auto root = reviewOutputRoot (capture);
    return (directory == root || directory.isAChildOf (root))
        && reviewPathHasNoLinkedAncestors (directory);
}

bool writeReviewJson (const juce::File& file, const juce::var& value,
                      const juce::File& directory, bool capture)
{
    if (! reviewOutputAllowed (directory, capture) || ! file.isAChildOf (directory)
        || ! reviewPathHasNoLinkedAncestors (file)) return false;
    juce::TemporaryFile staged (file);
    if (! reviewPathHasNoLinkedAncestors (staged.getFile())
        || ! staged.getFile().replaceWithText (juce::JSON::toString (value, true))) return false;
    return reviewOutputAllowed (directory, capture) && reviewPathHasNoLinkedAncestors (file)
        && staged.overwriteTargetFileWithTemporary();
}

juce::var reviewBoundsJson (juce::Rectangle<int> bounds)
{
    juce::var result (new juce::DynamicObject());
    auto* o = result.getDynamicObject();
    o->setProperty ("x", bounds.getX()); o->setProperty ("y", bounds.getY());
    o->setProperty ("width", bounds.getWidth()); o->setProperty ("height", bounds.getHeight());
    return result;
}

// Native review uses the existing disconnected profile. Only presentation is
// changed here; neither desktop/global scale nor the offscreen raster scale is set.
bool fitNativeReviewWindow (juce::DocumentWindow& window)
{
    const auto& displays = juce::Desktop::getInstance().getDisplays();
    const auto* display = displays.getDisplayForRect (window.getScreenBounds());
    auto* peer = window.getPeer();
    if (display == nullptr || peer == nullptr || display->userArea.isEmpty()) return false;
    const auto frame = peer->getFrameSizeIfPresent();
    if (! frame) return false; // A newly created peer may not yet know its frame.
    // Use JUCE's desktop-to-component conversion, including any existing global
    // scale, just as ComponentBoundsConstrainer does for a top-level window.
    // Leave a small logical margin for native-frame rounding at fractional DPI.
    const auto available = frame->subtractedFrom (window.getLocalArea (nullptr, display->userArea.reduced (8))
                                                 + window.getPosition());
    if (available.isEmpty()) return false;
    window.setBounds (available.withSizeKeepingCentre (juce::jmin (window.getWidth(), available.getWidth()),
                                                       juce::jmin (window.getHeight(), available.getHeight())));
    return true;
}

bool writeNativeReviewStartup (juce::DocumentWindow& window, const juce::File& directory, bool capture)
{
    auto receipt = ux_lab::profileDescription (capture);
    auto* o = receipt.getDynamicObject();
    o->setProperty ("format", "sparc.ux-lab.native-startup.v1");
    o->setProperty ("utc", juce::Time::getCurrentTime().toISO8601 (true));
    o->setProperty ("mode", "native-visible-review");
    o->setProperty ("outputDirectory", directory.getFullPathName());
    o->setProperty ("outputPurpose", "startup metadata only; no automatic screenshots or route changes");
    o->setProperty ("isolated", ux_lab::isReviewMode());
    o->setProperty ("settingsDoNotSave", true);
    o->setProperty ("settingsClearedBeforeWindowConstruction", true);
    o->setProperty ("hardwareAccessDisabled", ux_lab::isReviewMode());
    o->setProperty ("status", ux_lab::disconnectedReason());
    o->setProperty ("audioDeviceAcceptance", "not run");
    o->setProperty ("cameraAcceptance", "not run");
    o->setProperty ("bootPolicyAcceptance", "not queried");
    o->setProperty ("nativeDpiAcceptance", "not run; startup geometry is observation only");
    o->setProperty ("keyboardAcceptance", "not run");
    o->setProperty ("scalePolicy", "observed JUCE/OS values; no scale or DPI setting changed");
    o->setProperty ("visible", window.isVisible());
    o->setProperty ("showing", window.isShowing());
    o->setProperty ("nativeTitleBar", window.isUsingNativeTitleBar());
    o->setProperty ("fitPolicy", "centered within observed userArea, actual peer frame and 8 logical pixel margin; existing resize limits unchanged");
    o->setProperty ("logicalWindowBounds", reviewBoundsJson (window.getScreenBounds()));
    o->setProperty ("logicalLocalBounds", reviewBoundsJson (window.getLocalBounds()));
    if (auto* content = window.getContentComponent())
        o->setProperty ("logicalContentBounds", reviewBoundsJson (content->getScreenBounds()));
    if (auto* constrainer = window.getConstrainer())
    {
        o->setProperty ("minimumLogicalWidth", constrainer->getMinimumWidth());
        o->setProperty ("minimumLogicalHeight", constrainer->getMinimumHeight());
        o->setProperty ("windowMeetsConfiguredMinimum", window.getWidth() >= constrainer->getMinimumWidth()
            && window.getHeight() >= constrainer->getMinimumHeight());
    }
    const auto& desktop = juce::Desktop::getInstance();
    o->setProperty ("desktopGlobalScaleFactor", desktop.getGlobalScaleFactor());
    if (const auto* display = desktop.getDisplays().getDisplayForRect (window.getScreenBounds()))
    {
        juce::var displayInfo (new juce::DynamicObject());
        auto* d = displayInfo.getDynamicObject();
        d->setProperty ("scale", display->scale); d->setProperty ("dpi", display->dpi);
        d->setProperty ("scaleMeaning", "physical/logical pixel conversion");
        d->setProperty ("dpiMeaning", "physical pixels per inch; not a Windows scale percentage");
        d->setProperty ("isMain", display->isMain);
        d->setProperty ("totalArea", reviewBoundsJson (display->totalArea));
        d->setProperty ("userArea", reviewBoundsJson (display->userArea));
        d->setProperty ("areaCoordinates", "JUCE logical desktop coordinates");
        o->setProperty ("display", displayInfo);
    }
    else o->setProperty ("displayObservation", "unavailable");
    bool fitsUserArea = false;
    if (auto* peer = window.getPeer())
    {
        o->setProperty ("peerPlatformScaleFactor", peer->getPlatformScaleFactor());
        o->setProperty ("peerBounds", reviewBoundsJson (peer->getBounds()));
        o->setProperty ("peerBoundsCoordinates", "JUCE peer coordinates; native Win32 bounds recorded separately");
        if (const auto frame = peer->getFrameSizeIfPresent())
        {
            const auto outerBounds = window.localAreaToGlobal (frame->addedTo (window.getLocalBounds()));
            o->setProperty ("logicalWindowBoundsIncludingFrame", reviewBoundsJson (outerBounds));
            if (const auto* display = desktop.getDisplays().getDisplayForRect (outerBounds))
                fitsUserArea = display->userArea.contains (outerBounds);
        }
       #if JUCE_WINDOWS
        // Query the actual HWND; do not infer native dimensions from a chosen
        // percentage or call any DPI-awareness/configuration API.
        const auto hwnd = static_cast<HWND> (peer->getNativeHandle());
        RECT nativeBounds {}, clientBounds {};
        POINT clientOrigin {};
        if (hwnd != nullptr && GetWindowRect (hwnd, &nativeBounds))
            o->setProperty ("nativeWindowBounds", reviewBoundsJson ({ static_cast<int> (nativeBounds.left),
                static_cast<int> (nativeBounds.top), static_cast<int> (nativeBounds.right - nativeBounds.left),
                static_cast<int> (nativeBounds.bottom - nativeBounds.top) }));
        if (hwnd != nullptr && GetClientRect (hwnd, &clientBounds) && ClientToScreen (hwnd, &clientOrigin))
            o->setProperty ("nativeClientBounds", reviewBoundsJson ({ static_cast<int> (clientOrigin.x),
                static_cast<int> (clientOrigin.y), static_cast<int> (clientBounds.right - clientBounds.left),
                static_cast<int> (clientBounds.bottom - clientBounds.top) }));
        o->setProperty ("nativeBoundsCoordinates", "Win32 screen coordinates in the existing JUCE DPI-awareness context");
       #endif
    }
    else o->setProperty ("peerObservation", "unavailable");
    o->setProperty ("windowFrameFitsUserArea", fitsUserArea);
    return writeReviewJson (directory.getChildFile ("native-startup.json"), receipt, directory, capture);
}

// Geometry only: no TextEditor values, ComboBox selections or Project data are
// read to decide that the visible offscreen component layout has settled.
std::uint64_t reviewGeometry (juce::Component& component, int& remaining, int depth = 0)
{
    if (--remaining < 0) return 0;
    if (depth > 128) { remaining = -1; return 0; }
    auto hash = static_cast<std::uint64_t> (component.getNumChildComponents() + 1);
    const auto b = component.getBounds();
    for (const auto n : { b.getX(), b.getY(), b.getWidth(), b.getHeight() })
        hash = hash * 1099511628211ULL ^ static_cast<std::uint64_t> (n);
    for (int i = 0; i < component.getNumChildComponents(); ++i)
        if (auto* child = component.getChildComponent (i); child->isVisible())
            hash = hash * 1099511628211ULL ^ reviewGeometry (*child, remaining, depth + 1);
    return hash;
}

void collectReviewControls (juce::Component& component, juce::Component& root,
                            juce::Rectangle<int> clip, juce::Array<juce::var>& controls,
                            int& remaining, bool projectData = false, int depth = 0)
{
    if (--remaining < 0) return;
    if (depth > 128) { remaining = -1; return; }
    // Record editable control IDs/bounds without reading values or children.
    const bool textEditor = dynamic_cast<juce::TextEditor*> (&component) != nullptr;
    const bool comboBox = dynamic_cast<juce::ComboBox*> (&component) != nullptr;
    const auto id = component.getComponentID();
    projectData = projectData || id.startsWithIgnoreCase ("project");
    const auto bounds = root.getLocalArea (&component, component.getLocalBounds());
    const auto visible = clip.getIntersection (bounds);
    if (visible.isEmpty()) return;
    juce::String caption, kind;
    if (textEditor) kind = "textEditor";
    else if (comboBox) kind = "comboBox";
    else if (auto* button = dynamic_cast<juce::Button*> (&component))
    { caption = button->getButtonText(); kind = "button"; }
    else if (auto* label = dynamic_cast<juce::Label*> (&component))
    {
        // Project path/title/status labels can contain user data. Deliberately
        // keep their IDs and geometry only; do not even read their text.
        if (! projectData && ! label->isEditable()) caption = label->getText();
        kind = "label";
    }
    if (id.isNotEmpty() || caption.isNotEmpty())
    {
        juce::var item (new juce::DynamicObject());
        auto* o = item.getDynamicObject();
        o->setProperty ("id", id); o->setProperty ("kind", kind);
        o->setProperty ("caption", caption);
        o->setProperty ("x", bounds.getX()); o->setProperty ("y", bounds.getY());
        o->setProperty ("width", bounds.getWidth()); o->setProperty ("height", bounds.getHeight());
        o->setProperty ("visibleX", visible.getX()); o->setProperty ("visibleY", visible.getY());
        o->setProperty ("visibleWidth", visible.getWidth()); o->setProperty ("visibleHeight", visible.getHeight());
        o->setProperty ("partiallyClipped", visible != bounds);
        if (visible != bounds)
        {
            // Test whether scrolling alone can expose the entire control.
            auto rect = component.getLocalBounds();
            bool reachable = true;
            for (auto* child = &component; child != &root; child = child->getParentComponent())
            {
                auto* parent = child->getParentComponent();
                rect = parent->getLocalArea (child, rect);
                if (auto* view = dynamic_cast<juce::Viewport*> (parent->getParentComponent());
                    view && view->getViewedComponent() == child)
                {
                    if (view->isVerticalScrollBarShown() && rect.getHeight() <= parent->getHeight())
                        rect.setY (juce::jlimit (0, parent->getHeight() - rect.getHeight(), rect.getY()));
                    if (view->isHorizontalScrollBarShown() && rect.getWidth() <= parent->getWidth())
                        rect.setX (juce::jlimit (0, parent->getWidth() - rect.getWidth(), rect.getX()));
                }
                reachable = reachable && parent->getLocalBounds().contains (rect);
            }
            o->setProperty ("scrollReachable", reachable);
        }
        o->setProperty ("enabled", component.isEnabled());
        if (!projectData && id.startsWith("workbench."))
            if (const auto* button=dynamic_cast<const juce::Button*>(&component))
                o->setProperty("selected", button->getToggleState());
        controls.add (item);
    }
    if (textEditor || comboBox) return;
    for (int i = 0; i < component.getNumChildComponents(); ++i)
        if (auto* child = component.getChildComponent (i); child->isVisible())
            collectReviewControls (*child, root, visible, controls, remaining, projectData, depth + 1);
}
}

struct ProcessorApplication::ReviewCapture final : private juce::Timer
{
    struct Frame { juce::String route; int width, height; float scale; };
    explicit ReviewCapture (ProcessorApplication& application) : owner (application)
    {
        started = juce::Time::getMillisecondCounterHiRes();
        manifest = ux_lab::profileDescription (isCapture());
        auto* o = manifest.getDynamicObject();
        o->setProperty ("format", "sparc.ux-lab.capture.v2");
        o->setProperty ("rendering", "actual application component tree, offscreen");
        o->setProperty ("status", ux_lab::disconnectedReason());
        o->setProperty ("scaleMeaning", "offscreen raster scale simulation; Windows/hardware DPI unchanged");
        o->setProperty ("audioDeviceAcceptance", "not run");
        o->setProperty ("cameraAcceptance", "not run");
        o->setProperty ("bootPolicyAcceptance", "not queried");
        o->setProperty ("nativeDpiAcceptance", "not run");
        o->setProperty ("keyboardAcceptance", "not run");
        o->setProperty ("timeoutMs", 180000);
        o->setProperty ("captionAudit", "visible button/noneditable label captions and IDs; editable values and Project data labels excluded; painted text needs image review");
        juce::StringArray routes;
        if (auto* window = dynamic_cast<ProcessorWindow*> (owner.mainWindow.get()))
            routes = window->uxLabReviewRoutes();
        else if (dynamic_cast<MeasurementWindow*> (owner.mainWindow.get()) != nullptr)
            routes.add ("measurement-window"); // Receipt label, not a navigation API.
        if (routes.isEmpty() || routes.size() > 64) initialError = "missing or excessive review routes";
        int minimumWidth = 860, minimumHeight = 620;
        if (owner.mainWindow)
            if (auto* constrainer = owner.mainWindow->getConstrainer())
            {
                minimumWidth = juce::jmax (minimumWidth, constrainer->getMinimumWidth());
                minimumHeight = juce::jmax (minimumHeight, constrainer->getMinimumHeight());
            }
        o->setProperty ("minimumFramePolicy", "actual window constrainer minimum, at least 860x620; other required sizes use explicit logical component bounds");
        o->setProperty ("minimumLogicalWidth", minimumWidth);
        o->setProperty ("minimumLogicalHeight", minimumHeight);
        juce::StringArray unique;
        for (const auto& route : routes)
        {
            if (route.isEmpty() || unique.contains (route)) initialError = "empty or duplicate review route";
            unique.add (route);
            frames.push_back ({ route, minimumWidth, minimumHeight, 1.0f });
            frames.push_back ({ route, 1280, 900, 1.0f });
            frames.push_back ({ route, 1920, 1080, 1.0f });
            frames.push_back ({ route, 2560, 1440, 1.0f });
        }
        if (! routes.isEmpty())
            for (const auto scale : { 1.25f, 1.5f, 2.0f }) frames.push_back ({ routes[0], 1280, 900, scale });
        // Optional close inspection of a maximised 1440p desktop at 125%.
        // Logical work area excludes a taskbar allowance; raster scale is for capture only.
        if (juce::JUCEApplicationBase::getCommandLineParameterArray().contains("--review-maximised"))
        {
            frames.clear();
            for (const auto& route : routes)
                if (route == "playback" || route == "measurement" || route == "measurement-window")
                    frames.push_back ({ route, 2048, 1104, 1.25f });
            if (frames.empty()) initialError = "no maximised comparison routes";
        }
        if (juce::JUCEApplicationBase::getCommandLineParameterArray().contains ("--public-check"))
        {
            if (! isCapture())
            {
                const auto failures = checkDspModules();
                o->setProperty ("dspModuleFailures", failures);
                if (! failures.isEmpty())
                    initialError = "DSP module check failed: " + failures.joinIntoString (", ");
            }
            frames.clear();
            for (const auto& route : routes)
                frames.push_back ({ route, 1280, 900, 1.0f });
        }
        if(juce::JUCEApplicationBase::getCommandLineParameterArray().contains("--wave9-review"))
        {
            frames.clear();
            for(const auto width:{1280,1920})
                for(const auto& route:routes)frames.push_back({route,width,width==1280?900:1080,1.f});
        }
        if (juce::JUCEApplicationBase::getCommandLineParameterArray().contains ("--dpi-review"))
        {
            frames.clear();
            for (const auto& route : routes)
            {
                frames.push_back ({ route, 840, 400, 1.5f });
                frames.push_back ({ route, 853, 480, 1.5f });
                frames.push_back ({ route, 1280, 720, 1.5f });
                frames.push_back ({ route, minimumWidth, minimumHeight, 1.f });
                frames.push_back ({ route, 1920, 1080, 1.f });
            }
        }
        juce::Array<juce::var> routeNames;
        for (const auto& frame : frames) routeNames.addIfNotAlreadyThere (frame.route);
        o->setProperty ("requiredRoutes", routeNames);
        o->setProperty ("requiredFrameCount", static_cast<int> (frames.size()));
        if (! reviewOutputAllowed (owner.reviewOutputDirectory, isCapture())
            || owner.reviewOutputDirectory.createDirectory().failed()
            || ! reviewOutputAllowed (owner.reviewOutputDirectory, isCapture()))
            initialError = "unsafe or unavailable output directory";
        // The first tick occurs after initial coalesced UI work has returned.
        startTimer (40);
    }
    ~ReviewCapture() override { stopTimer(); }
    bool isCapture() const { return owner.launchMode == LaunchMode::capture; }
    void cancel() { finish ("cancelled by review quit request"); }

    void finish (const juce::String& error)
    {
        stopTimer();
        if (finished) return;
        finished = true;
        auto* o = manifest.getDynamicObject();
        o->setProperty ("frames", receipts);
        o->setProperty ("completedFrameCount", receipts.size());
        o->setProperty ("successfulFrameCount", successful);
        o->setProperty ("elapsedMs", juce::Time::getMillisecondCounterHiRes() - started);
        o->setProperty ("error", error.isNotEmpty() ? error
            : successful != static_cast<int> (frames.size()) ? juce::String ("one or more required frames failed") : juce::String());
        const bool succeeded = error.isEmpty() && successful == static_cast<int> (frames.size()) && ! frames.empty();
        o->setProperty ("captureSucceeded", succeeded);
        const bool saved = writeReviewJson (owner.reviewOutputDirectory.getChildFile ("review-profile.json"),
                                            manifest, owner.reviewOutputDirectory, isCapture());
        std::cout << juce::JSON::toString (manifest, true) << std::endl;
        owner.setApplicationReturnValue (succeeded && saved ? 0 : 3);
        owner.quit();
    }

    void completeFrame (const juce::String& error)
    {
        auto* o = receipt.getDynamicObject();
        o->setProperty ("error", error); o->setProperty ("success", error.isEmpty());
        o->setProperty ("elapsedMs", juce::Time::getMillisecondCounterHiRes() - frameStarted);
        receipts.add (receipt);
        if (! writeReviewJson (owner.reviewOutputDirectory.getChildFile (stem + ".json"),
                               receipt, owner.reviewOutputDirectory, isCapture()))
        { finish ("frame receipt write failed"); return; }
        if (error.isEmpty()) ++successful;
        ++index; phase = 0;
    }

    void timerCallback() override
    {
        if (finished) return;
        const auto now = juce::Time::getMillisecondCounterHiRes();
        if (now - started >= 180000.0) { finish ("cooperative capture deadline exceeded; incomplete frames failed"); return; }
        if (initialError.isNotEmpty()) { finish (initialError); return; }
        if (! owner.mainWindow || ! ux_lab::isReviewMode()) { finish ("review component or isolation guard unavailable"); return; }
        if (index >= frames.size()) { finish ({}); return; }
        const auto& frame = frames[index];
        auto& window = *owner.mainWindow;
        if (phase == 0)
        {
            frameStarted = now;
            stem = "frame-" + juce::String (static_cast<int> (index)).paddedLeft ('0', 4);
            receipt = juce::var (new juce::DynamicObject());
            auto* o = receipt.getDynamicObject();
            o->setProperty ("route", frame.route); o->setProperty ("frameIndex", static_cast<int> (index));
            o->setProperty ("logicalWidth", frame.width); o->setProperty ("logicalHeight", frame.height);
            o->setProperty ("rasterScale", frame.scale);
            o->setProperty ("file", owner.reviewOutputDirectory.getChildFile (stem + ".png").getFullPathName());
            if (auto* processor = dynamic_cast<ProcessorWindow*> (&window))
                if (! processor->showUxLabReviewRoute (frame.route))
                { completeFrame ("actual route API rejected required route"); return; }
            // setSize deliberately uses logical component size, not desktop DPI
            // or a native peer; review windows remain offscreen and disconnected.
            window.setSize (frame.width, frame.height);
            window.resized();
            phase = 1; stableTicks = 0; lastGeometry = 0; settleTicks = 0;
            return;
        }
        if (phase == 1)
        {
            if (frame.route == "workbench-route-context-check")
            {
                const auto result = window.getProperties()["uxLabWorkbenchRouteContext"];
                receipt.getDynamicObject()->setProperty ("workbenchRouteContext", result);
                auto* diagnostic = result.getDynamicObject();
                const auto status = diagnostic ? diagnostic->getProperty ("status").toString() : juce::String();
                if (status == "failed") { completeFrame ("actual workbench route context regression"); return; }
                if (status != "passed")
                {
                    if (now - frameStarted >= 2000.0) completeFrame ("workbench route diagnostic failed to finish within 2 seconds");
                    return;
                }
            }
            int remaining = 32768;
            const auto geometry = reviewGeometry (window, remaining);
            if (remaining < 0) { completeFrame ("visible component traversal exceeded bound"); return; }
            stableTicks = geometry == lastGeometry ? stableTicks + 1 : 0;
            lastGeometry = geometry; ++settleTicks;
            if (now - frameStarted >= 2000.0)
            { completeFrame ("visible layout failed to settle within 2 seconds"); return; }
            // Multiple separate message-loop turns allow nested/coalesced
            // AsyncUpdater layout to run; never dispatch nested messages or join.
            if (settleTicks >= 4 && stableTicks >= 2 && now - frameStarted >= 160.0) phase = 2;
            return;
        }
        if (window.getWidth() != frame.width || window.getHeight() != frame.height)
        { completeFrame ("actual logical size differs from required size"); return; }
        int remaining = 32768;
        juce::Array<juce::var> controls;
        collectReviewControls (window, window, window.getLocalBounds(), controls, remaining);
        auto* o = receipt.getDynamicObject();
        o->setProperty ("visibleControls", controls);
        o->setProperty ("controlAuditTruncated", remaining < 0);
        o->setProperty ("layoutSettleMs", now - frameStarted);
        const auto imageFile = owner.reviewOutputDirectory.getChildFile (stem + ".png");
        if (! reviewOutputAllowed (owner.reviewOutputDirectory, isCapture())
            || ! reviewPathHasNoLinkedAncestors (imageFile))
        { completeFrame ("unsafe image output path"); return; }
        // Exactly one image is live. It is released on return before next tick.
        const auto rendered = window.createComponentSnapshot (window.getLocalBounds(), true, frame.scale);
        o->setProperty ("pixelWidth", rendered.getWidth()); o->setProperty ("pixelHeight", rendered.getHeight());
        if (! rendered.isValid() || rendered.getWidth() != juce::roundToInt (frame.width * frame.scale)
            || rendered.getHeight() != juce::roundToInt (frame.height * frame.scale))
        { completeFrame ("actual component snapshot invalid or wrong pixel dimensions"); return; }
        juce::TemporaryFile staged (imageFile);
        if (! reviewPathHasNoLinkedAncestors (staged.getFile()))
        { completeFrame ("unsafe staged image output path"); return; }
        auto output = staged.getFile().createOutputStream();
        bool ok = output && juce::PNGImageFormat().writeImageToStream (rendered, *output);
        if (output) { output->flush(); ok = ok && output->getStatus().wasOk(); }
        output.reset();
        ok = ok && reviewOutputAllowed (owner.reviewOutputDirectory, isCapture())
            && reviewPathHasNoLinkedAncestors (imageFile) && staged.overwriteTargetFileWithTemporary();
        if (juce::Time::getMillisecondCounterHiRes() - started >= 180000.0)
        { completeFrame ("capture deadline exceeded during actual rendering"); finish ("capture deadline exceeded"); return; }
        completeFrame (ok ? juce::String() : "actual PNG render/write failed");
    }

    ProcessorApplication& owner;
    std::vector<Frame> frames;
    juce::Array<juce::var> receipts;
    juce::var manifest, receipt;
    juce::String initialError, stem;
    size_t index = 0;
    int phase = 0, stableTicks = 0, settleTicks = 0, successful = 0;
    std::uint64_t lastGeometry = 0;
    double started = 0.0, frameStarted = 0.0;
    bool finished = false;
};

struct ProcessorApplication::TrackerSetup final : juce::ThreadWithProgressWindow
{
    TrackerSetup() : ThreadWithProgressWindow (juce::String::fromUTF8 ("SPARC DSP · 웹캠 트래커 설치"),
        true, true, -1, juce::String::fromUTF8 ("취소")) {}
    ~TrackerSetup() override { stopThread (-1); }
    bool installed = false;
    void run() override
    {
        setStatusMessage (juce::String::fromUTF8 ("OpenSeeFace 확인 중"));
        installed = head_tracking::installer::install (head_tracking::trackingRuntimeRoot(),
            [this] { return threadShouldExit(); },
            [this] (int percent) {
                setProgress (percent / 100.0);
                setStatusMessage (juce::String::fromUTF8 (percent < 85 ? "OpenSeeFace 다운로드 " : "압축 해제 및 검증 ")
                                  + juce::String (percent) + "%");
            }).wasOk();
    }
    void threadComplete (bool cancelled) override
    {
        if (auto* app = juce::JUCEApplication::getInstance())
        {
            app->setApplicationReturnValue (!cancelled && installed ? 0 : 1);
            app->quit();
        }
    }
};

ProcessorApplication::ProcessorApplication() = default;
ProcessorApplication::~ProcessorApplication() = default;

const juce::String ProcessorApplication::getApplicationName()
{
    return app_identity::processorName;
}

const juce::String ProcessorApplication::getApplicationVersion()
{
    return SPARC_DSP_VERSION_STRING;
}

bool ProcessorApplication::moreThanOneInstanceAllowed()
{
    return true;
}

void ProcessorApplication::initialise (const juce::String& commandLine)
{
    auto arguments = juce::StringArray::fromTokens(commandLine, true);
    arguments.removeEmptyStrings();
    for(auto& argument:arguments) argument=argument.unquoted();
    launchMode = parseLaunchMode (arguments);
    const int nativeReviewArgument = arguments.indexOf ("--ux-lab-native-review");
    const int reviewArgument = arguments.indexOf("--ux-lab-review");
    if (nativeReviewArgument >= 0)
    {
        int nativeReviewArgumentCount = 0;
        for (const auto& argument : arguments)
            if (argument == "--ux-lab-native-review") ++nativeReviewArgumentCount;
        if (reviewArgument >= 0 || nativeReviewArgumentCount != 1
            || nativeReviewArgument + 1 >= arguments.size()
            || ! juce::File::isAbsolutePath (arguments[nativeReviewArgument + 1]))
        { setApplicationReturnValue (2); quit(); return; }
        const juce::File directory (arguments[nativeReviewArgument + 1]);
        const bool capture = launchMode == LaunchMode::capture;
        const auto startupFile = directory.getChildFile ("native-startup.json");
        // Validate before settings, a GUI/instance lock or helper dispatch.
        // A native review owns a subdirectory, never the shared output root.
        if (! reviewOutputAllowed (directory, capture) || ! directory.isAChildOf (reviewOutputRoot (capture))
            || directory.existsAsFile()
            || startupFile.isDirectory() || ! reviewPathHasNoLinkedAncestors (startupFile)
            || directory.createDirectory().failed() || ! directory.hasWriteAccess()
            || (startupFile.existsAsFile() && ! startupFile.hasWriteAccess())
            || ! reviewOutputAllowed (directory, capture))
        { setApplicationReturnValue (2); quit(); return; }
        nativeReviewMode = true;
        reviewOutputDirectory = directory;
        ux_lab::setReviewMode (true);
    }
    if(arguments.contains("--ux-lab-profile-check"))
    {
        // Deliberately before locks, settings, GUI, migration or helper dispatch.
        std::cout << juce::JSON::toString(ux_lab::profileDescription(launchMode==LaunchMode::capture),true) << std::endl;
        setApplicationReturnValue(0);quit();return;
    }
    if(reviewArgument >= 0)
    {
        if(reviewArgument+1 >= arguments.size() || !juce::File::isAbsolutePath(arguments[reviewArgument+1]))
        {setApplicationReturnValue(2);quit();return;}
        // Set before any UI/component constructor. Review starts with an empty,
        // non-saving settings file in its own data subdirectory.
        ux_lab::setReviewMode(true);
        reviewOutputDirectory=juce::File(arguments[reviewArgument+1]);
        if (! reviewOutputAllowed (reviewOutputDirectory, launchMode == LaunchMode::capture))
        { setApplicationReturnValue (2); quit(); return; }
    }
    if (commandLine.trim() == "--setup-webcam")
    {
        setApplicationReturnValue (1);
        trackerSetup = std::make_unique<TrackerSetup>();
        trackerSetup->launchThread();
        return;
    }
    if (commandLine.startsWith ("--boot-policy ") && !ux_lab::isReviewMode())
    {
        setApplicationReturnValue (bootPolicyHelperMain (commandLine));
        quit();
        return;
    }
    if (commandLine.startsWith ("--boot-policy") || commandLine.startsWith ("--avr-"))
    {
        setApplicationReturnValue (2);
        quit();
        return;
    }
    instanceLock = std::make_unique<juce::InterProcessLock> (instanceLockNameForMode (launchMode));
    if (! instanceLock->enter (0))
    {
        if(ux_lab::isReviewMode()) setApplicationReturnValue(4);
        quit();
        return;
    }

    lookAndFeel = std::make_unique<ui::StudioTheme>();
    juce::LookAndFeel::setDefaultLookAndFeel (lookAndFeel.get());

    if (reviewArgument >= 0 && launchMode == LaunchMode::processor)
    {
        const juce::TemporaryFile scratch (reviewOutputDirectory.getChildFile ("construction-unwind"));
        if (! reviewOutputAllowed (scratch.getFile(), false))
        { setApplicationReturnValue (2); quit(); return; }

        const auto result = ProcessorWindow::checkConstructionUnwind (scratch.getFile());
        if (result.failed())
        {
            std::cerr << result.getErrorMessage() << std::endl;
            setApplicationReturnValue (5);
            quit();
            return;
        }
        std::cout << "PASS processor construction unwind before and after tab ownership transfer" << std::endl;
    }

    const auto settingsName = launchMode == LaunchMode::capture
        ? app_identity::captureSettingsName
        : getApplicationName();

    juce::PropertiesFile::Options options;
    options.applicationName = settingsName;
    options.filenameSuffix = "settings";
    options.folderName = app_paths::settingsFolderName();
    options.osxLibrarySubFolder = "Application Support";
    options.commonToAllUsers = false;
    options.doNotSave = ux_lab::isReviewMode();

    applicationProperties.setStorageParameters (options);
    if(ux_lab::isReviewMode()) applicationProperties.getUserSettings()->clear();
    appStateStore = std::make_unique<AppStateStore> (applicationProperties);

    if (launchMode == LaunchMode::capture)
        mainWindow = std::make_unique<MeasurementWindow> (*appStateStore);
    else
        mainWindow = std::make_unique<ProcessorWindow> (*appStateStore);
    if (nativeReviewMode)
    {
        mainWindow->setUsingNativeTitleBar (true);
        mainWindow->setVisible (true);
        fitNativeReviewWindow (*mainWindow);
        const juce::Component::SafePointer<juce::DocumentWindow> safe (mainWindow.get());
        const auto directory = reviewOutputDirectory;
        const bool capture = launchMode == LaunchMode::capture;
        // A separate message-loop turn lets the real peer settle its native
        // frame/DPI. No application reference survives into this callback.
        juce::MessageManager::callAsync ([safe, directory, capture]
        {
            if (safe == nullptr || ! ux_lab::isReviewMode()) return;
            auto& window = *safe.getComponent();
            fitNativeReviewWindow (window);
            if (! writeNativeReviewStartup (window, directory, capture))
            {
                std::cerr << "Screen capture metadata write failed" << std::endl;
                if (auto* application = juce::JUCEApplication::getInstance())
                    application->setApplicationReturnValue (5);
            }
        });
    }
#if defined(SPARC_GUARD_REVIEW_APP)
    else if(ux_lab::isReviewMode() && arguments.contains("--project-dirty-review"))
        return; // The offscreen document fixture drives the message loop.
#endif
    else if(ux_lab::isReviewMode())
        captureReview();
}

void ProcessorApplication::captureReview()
{
    reviewCapture = std::make_unique<ReviewCapture> (*this);
}

void ProcessorApplication::shutdown()
{
    trackerSetup.reset();
    reviewCapture.reset();
    mainWindow.reset();
    appStateStore.reset();
    applicationProperties.closeFiles();
    instanceLock.reset();
    juce::LookAndFeel::setDefaultLookAndFeel (nullptr);
    lookAndFeel.reset();
}

void ProcessorApplication::systemRequestedQuit()
{
    if (reviewCapture) { reviewCapture->cancel(); return; }
    if(auto* processor=dynamic_cast<ProcessorWindow*>(mainWindow.get()))processor->requestClose();else quit();
}

void ProcessorApplication::anotherInstanceStarted (const juce::String&)
{
}
} // namespace xtc

