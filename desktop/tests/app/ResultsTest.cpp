// SPDX-License-Identifier: AGPL-3.0-only
#include "AppTest.h"
#include "Common/ImpulseWindowSettingsComponent.h"
#include "Common/MeasurementResultPlotComponent.h"
#include "Common/MeasurementResultPlotModel.h"
#include "Measurements/MeasurementSetExporter.h"
#include "Measurements/MicrophoneCalibrationProfile.h"
#include "Measurements/RoomCorrectionWorkspace.h"
#include "Persistence/AppStateStore.h"
#include "Ui/Settings/MicrophoneCalibrationPreferencesComponent.h"

#include <algorithm>
#include <array>
#include <limits>
#include <cmath>
#include <ctime>
#include <memory>

namespace xtc::measurement_ui
{
struct MeasurementResultPlotTestAccess
{
    using Plot = MeasurementResultPlotComponent;
    static juce::Range<double> x (const Plot& plot) { return plot.xRange; }
    static juce::Rectangle<int> area (const Plot& plot) { return plot.plotArea; }
    static int legendColumns (const Plot& plot) { return plot.getLegendColumns(); }

    // Time of the highest point of the curve exactly as it is painted.
    static double drawnPeakMs (const Plot& plot, int series)
    {
        juce::Path::Iterator point (plot.cachedPaths[(size_t) series]);
        auto top = std::numeric_limits<float>::max(), x = -1.0f;
        while (point.next())
            if (point.elementType != juce::Path::Iterator::closePath && point.y1 < top)
            { top = point.y1; x = point.x1; }
        return plot.xFromPosition (x);
    }
};
}

namespace xtc
{
struct MicrophoneCalibrationPreferencesTestAccess
{
    static void install (MicrophoneCalibrationPreferencesComponent& card, measurements::MicrophoneCalibrationLoadResult result)
    { card.installLoad (card.loadGeneration, std::move (result)); }
};
}

using namespace sparc::test;

namespace
{
using namespace xtc;
using namespace xtc::measurements;
using namespace xtc::measurement_ui;
using Access = MeasurementResultPlotTestAccess;
juce::String ko (const char* text) { return juce::String::fromUTF8 (text); }

// ---- calibration files

MicrophoneCalibrationLoadResult load (const juce::String& name, const juce::String& text)
{
    ScopedFolder folder;
    const auto file = folder.path.getChildFile (name);
    check (file.replaceWithText (text, false, false, "\r\n"), "Write calibration file");
    return loadMicrophoneCalibrationFile (file);
}

MicrophoneCalibrationProfile accept (const juce::String& name, const juce::String& text)
{
    const auto result = load (name, text);
    check ((bool) result, "Accept " + name.toStdString() + ": " + result.error.toStdString());
    return *result.profile;
}

juce::String refuse (const juce::String& name, const juce::String& text)
{
    const auto result = load (name, text);
    check (! result, "Refuse " + name.toStdString() + (result ? ": first level " + (result.profile->points.empty()
        ? std::string ("none") : std::to_string (result.profile->points.front().levelDb)) : std::string()));
    return result.error;
}

void checkCurve (const juce::String& name, const juce::String& text)
{
    const auto profile = accept (name, text);
    check (profile.points.size() == 4, name.toStdString() + ": four points");
    const double hz[] { 20, 100, 1000, 20000 }, db[] { 1.25, 0.8, 0, -2.5 };
    for (int i = 0; i < 4; ++i)
        checkNear (profile.frequencyCorrectionDbAt (hz[i]), db[i], 1e-9, name.toStdString() + " correction");
}

void decimalComma()
{
    const juce::String umik = "\"Sens Factor =-1,378dB, SERNO: 7001234\"\n";
    checkCurve ("tab-comma.txt", "20\t-1,250\n100\t-0,800\n1000\t0,000\n20000\t2,500\n");
    checkCurve ("tab-comma-umik.txt", umik + "20\t-1,250\n100\t-0,800\n1000\t0,000\n20000\t2,500\n");
    checkCurve ("tab-comma-both.txt", "20,000\t-1,250\n100,000\t-0,800\n1000,000\t0,000\n20000,000\t2,500\n");
    checkCurve ("semicolon-comma.csv", "Frequenz;Pegel\n20;-1,250\n100;-0,8\n1000;0,000\n20000;2,500\n");
    checkCurve ("semicolon-point.csv", "Frequency;Level\n20;-1.250\n100;-0.8\n1000;0\n20000;2.5\n");
    checkCurve ("semicolon-phase.csv", "20;-1,250;12,5\n100;-0,8;3\n1000;0,000;0\n20000;2,500;-40,25\n");
    checkCurve ("space-comma.txt", "20 -1,250\n100 -0,800\n1000 0,000\n20000 2,500\n");
    checkCurve ("quoted-comma.csv", "\"Hz\",\"dB\"\n\"20\",\"-1,250\"\n\"100\",\"-0,8\"\n\"1000\",\"0,0\"\n\"20000\",\"2,5\"\n");
    checkNear (*accept ("sens.txt", umik + "20\t-1,25\n1000\t0\n").sensitivityDbfsAt94DbSpl, -1.378, 1e-9, "Sens Factor");
}

void establishedFormats()
{
    const juce::String rows = "20.000\t-1.250\n100.0\t-0.800\n1000.0\t0.000\n20000.0\t2.500\n";
    checkCurve ("umik1-old.txt", "\"Sens Factor =-1.378dB, SERNO: 7001234\"\n" + rows);
    checkCurve ("umik1.txt", "\"Sens Factor =-1.378dB, AGain =18dB, SERNO: 7001234\"\n" + rows);
    checkCurve ("dayton.txt", "*1000Hz\t-39.6\n" + rows);
    checkCurve ("rew.cal", "* Measured by REW\nSensitivity -31.7 dBFS\n* Freq(Hz), SPL(dB), Phase(degrees)\n"
                          "20.0, -1.250, 12.5\n100.0, -0.8, 3\n1000.0, 0.000, 0.0\n20000.0, 2.500, -40.0\n");
    checkCurve ("tight.csv", "Hz,dB\n20,-1.250\n100,-0.8\n1000,0\n20000,2.5\n");
    checkCurve ("comma-tab.txt", "20.0,\t-1.25\n100.0,\t-0.8\n1000.0,\t0\n20000.0,\t2.5\n");
    checkCurve ("exponent.txt", "2.0e+01 -1.25\n1.0E2 -0.8\n1e3 0\n2e4 +2.5\n");

    const auto umik = accept ("umik1.txt", "\"Sens Factor =-1.378dB, AGain =18dB, SERNO: 7001234\"\n" + rows);
    checkNear (*umik.sensitivityDbfsAt94DbSpl, -1.378, 1e-9, "UMIK sensitivity");
    checkNear (*umik.analogGainDb, 18, 1e-9, "UMIK analog gain");
    checkText (umik.serialNumber, "7001234", "UMIK serial");
    check (! umik.conventionAmbiguous, "UMIK convention is known");
    const auto rew = accept ("rew.cal", "Sensitivity -31.7 dBFS\n20.0, -1.250, 12.5\n1000.0, 0.000, 0.0\n");
    checkNear (*rew.sensitivityDbfsAt94DbSpl, -31.7, 1e-9, "REW sensitivity");
    checkNear (*rew.points.front().phaseDegrees, 12.5, 1e-9, "REW phase");
    check (rew.phaseComplete, "REW phase is complete");
    check (accept ("dayton.txt", "*1000Hz\t-39.6\n" + rows).conventionAmbiguous, "A bare curve still asks for its convention");
}

// Every file here has two readings, or a damaged row. None may load with a guess.
void ambiguousNumbers()
{
    const auto line = [] (const juce::String& error, int number)
    { check (error.contains (juce::String (number) + ko ("행")), "Name line " + std::to_string (number) + ": " + error.toStdString()); };
    line (refuse ("comma-only.csv", "Hz,dB\n20,-1,250\n1000,0,000\n20000,2,500\n"), 2);
    line (refuse ("comma-space.csv", "20, -1,250\n1000, 0,000\n"), 1);
    line (refuse ("mixed-marks.txt", "20.0\t-1.250\n100.0\t-0,800\n1000.0\t0.000\n"), 2);
    line (refuse ("mixed-later.txt", "20\t-1,250\n100\t-0,800\n1000.5\t0\n"), 3);
    line (refuse ("thousands.txt", "500\t1\n1,000\t2\n2,000\t3\n"), 2);
    refuse ("thousands-only.txt", "1,000\t1\n2,000\t2\n10,000\t3\n");
    line (refuse ("thousands-point.txt", "500.0\t1.5\n1,000.0\t2.5\n"), 2);
    line (refuse ("empty-cell.csv", "20;;5\n1000;0;0\n"), 1);
    line (refuse ("typo.txt", "20 -1.25\n1O00 0.0\n20000 2.5\n"), 2);
    line (refuse ("nan.txt", "20 -1.25\n1000 nan\n20000 2.5\n"), 2);
    line (refuse ("order.txt", "20 -1.25\n1000 0\n900 0\n"), 3);
    line (refuse ("level.txt", "20 -1.25\n1000 900\n"), 2);
}

void unusedText()
{
    const juce::String rows = "20 -1.250\n100 -0.8\n1000 0.000\n20000 2.500\n";
    for (const auto* head : { "* Calibrated against reference microphone 4190", "Sensitivity: 50 mV/Pa",
                              "* Sensitivity not measured", "Sens Factor = unknown", "Sensitivity at 1 kHz: -37.5 dBV/Pa (13.3 mV/Pa)",
                              "\"Sens Factor =-900dB, AGain =1800dB\"", "2026-05-12 calibrated by lab", "12/05/2026 10:33",
                              "Sensitivity -20 dBFS\nSensitivity -30 dBFS" })
        checkCurve ("header.txt", juce::String (head) + "\n" + rows);
    for (const auto* head : { "Sensitivity: 50 mV/Pa", "* Sensitivity not measured", "2026-05-12 calibrated by lab" })
        check (load ("header.txt", juce::String (head) + "\n" + rows).warnings.size() > 0, "Mention the ignored text");
    check (! accept ("lab.txt", "Sensitivity at 1 kHz: -37.5 dBV/Pa\n" + rows).sensitivityDbfsAt94DbSpl, "Do not store dBV/Pa as dBFS");
    checkNear (*accept ("name.txt", "UMIK-1 Sensitivity: -18.2 dBFS\n" + rows).sensitivityDbfsAt94DbSpl, -18.2, 1e-9, "Marked dBFS value");
    checkCurve ("extra.txt", "20 -1.250 0.0 0.99\n100 -0.8 0 1\n1000 0.000 0.0 0.99\n20000 2.500 0.0 0.99\n");
    checkCurve ("inline.txt", "20 -1.250 ; low end\n100 -0.8 # note\n1000 0.000\n20000 2.500\n");
    checkCurve ("mic.frd", "* FRD\n0 -9 0\n20 -1.250 0\n100 -0.8 0\n1000 0.000 0\n20000 2.500 0\n");
    check (load ("clean.txt", "\"Sens Factor =-1.378dB, SERNO: 7001234\"\n" + rows).warnings.isEmpty(), "A clean file has no warning");
}

// Other ways the same four points reach the app: encodings, partly quoted cells, spreadsheet signs.
void otherSources()
{
    const juce::String rows = "20\t-1.250\n100\t-0.8\n1000\t0\n20000\t2.5\n";
    ScopedFolder folder;
    const auto utf16 = folder.path.getChildFile ("utf16.txt");
    check (utf16.replaceWithText (ko ("\"측정 마이크\"\n") + rows, true, true, "\r\n"), "Write UTF-16");
    check (loadMicrophoneCalibrationFile (utf16).profile->points.size() == 4, "UTF-16 with byte order mark");
    const auto latin = folder.path.getChildFile ("latin1.txt");
    const std::string bytes = std::string ("* 0\xb0 on axis\r") + rows.replace ("\n", "\r").toStdString();
    check (latin.replaceWithData (bytes.data(), bytes.size()), "Write Latin-1");
    check (loadMicrophoneCalibrationFile (latin).profile->points.size() == 4, "Latin-1 with old Mac line ends");
    checkCurve ("partly-quoted.csv", "Hz,dB,deg\n20,\"-1,25\",5\n100,\"-0,8\",3\n1000,0,0\n20000,\"2,5\",-4\n");
    checkCurve ("typographic.txt", ko ("20\t\xe2\x88\x92" "1,25\n100\t\xe2\x88\x92" "0,8\n1000\t0\n20000\t2,5\n"));
    checkCurve ("signed-triples.csv", "20,-1.25,-5\n100,-0.8,-3\n1000,0,0\n20000,2.5,3\n");
    checkCurve ("aligned.txt", "   20.0    -1.250\n  100.0    -0.800\n 1000.0     0.000\n20000.0     2.500\n");
    checkCurve ("double-tab.txt", "20\t\t-1.25\n100\t\t-0.8\n1000\t\t0\n20000\t\t2.5\n");
    checkCurve ("headed.txt", "1000 Hz reference\n1000Hz\t-39.6\nFrequency\tLevel\n" + rows);
    refuse ("blank-thousands.txt", "1 000\t2\n10 000\t3\n");
    refuse ("missing-level.txt", "20\t-1.25\t5\n100\t\t3\n1000\t0\t0\n");
    refuse ("missing-level.csv", "20, -1.25, 5\n100, , 3\n1000, 0, 0\n");
    refuse ("glued.txt", "20 -1.25\n1000.0-1.250\n20000 2.5\n");
    refuse ("half-row.txt", "20 -1.25\n1000\n20000 2.5\n");
    refuse ("integers.csv", "20,1,5\n1000,0,0\n");
    refuse ("hex.txt", "20 -1.25\n0x400 0\n20000 2.5\n");
    refuse ("long.txt", juce::String::repeatedString ("1 ", 100000));
}

void refusedLine()
{
    const auto error = refuse ("broken.txt", "\n\n* comment\n20 -1.25\n1000 x0.0\n20000 2.5\n");
    check (error.contains (ko ("5행")) && error.contains ("1000 x0.0"), "Line number and content: " + error.toStdString());
    const auto none = refuse ("sensitivity-only.txt", "Sensitivity -31.7 dBFS\n");
    check (none.contains (ko ("2개")), "Say that two points are needed: " + none.toStdString());
    refuse ("one-point.txt", "\"Sens Factor =-1.378dB\"\n20 -1.25\n");
}

void calibrationEdges()
{
    const auto profile = accept ("edge.cal", "20 -3.0\n1000 0.0\n10000 4.0\n");
    checkNear (profile.frequencyCorrectionDbAt (10), 3, 1e-9, "Below the file range");
    checkNear (profile.frequencyCorrectionDbAt (20), 3, 1e-9, "First point");
    checkNear (profile.frequencyCorrectionDbAt (141.4213562), 1.5, 1e-6, "Between points");
    checkNear (profile.frequencyCorrectionDbAt (10000), -4, 1e-9, "Last point");
    checkNear (profile.frequencyCorrectionDbAt (10000.1), -4, 1e-9, "Just above the file range");
    checkNear (profile.frequencyCorrectionDbAt (16000), -4, 1e-9, "Above the file range");
    checkNear (profile.frequencyCorrectionDbAt (0), 0, 0, "DC");
    checkNear (profile.frequencyCorrectionDbAt (std::nan ("")), 0, 0, "NaN");
    MicrophoneCalibrationProfile broken;
    broken.points = { { 100, 5, {} }, { 100, std::numeric_limits<double>::infinity(), {} } };
    checkNear (broken.frequencyCorrectionDbAt (200), 0, 0, "Unusable level");
    checkNear (MicrophoneCalibrationProfile().frequencyCorrectionDbAt (100), 0, 0, "No curve");
}

// Processor time, not wall time, and only as a ratio, so a busy machine cannot fail it.
void lookupCost()
{
    const auto cost = [] (int points)
    {
        MicrophoneCalibrationProfile profile;
        for (int i = 0; i < points; ++i)
            profile.points.push_back ({ 10.0 * std::pow (2000.0, i / (double) (points - 1)), std::sin (i * 0.1), {} });
        auto best = std::numeric_limits<double>::max();
        for (int repeat = 0; repeat < 3; ++repeat)
        {
            volatile double sum = 0;
            const auto start = std::clock();
            for (int bin = 1; bin < 65536; ++bin) sum = sum + profile.frequencyCorrectionDbAt (bin * 48000.0 / 131072.0);
            best = std::min (best, (double) (std::clock() - start) / CLOCKS_PER_SEC);
        }
        return std::max (best, 1e-4);
    };
    const auto ratio = cost (8000) / cost (100);
    check (ratio < 12, "80 times more points must not cost much more per lookup: ratio " + std::to_string (ratio));
}

struct Card
{
    ScopedFolder folder;
    juce::ApplicationProperties properties;
    std::unique_ptr<AppStateStore> store;
    std::shared_ptr<RoomCorrectionWorkspace> workspace = std::make_shared<RoomCorrectionWorkspace>();
    std::unique_ptr<MicrophoneCalibrationPreferencesComponent> view;
    juce::ComboBox* convention = nullptr;
    juce::ToggleButton* use = nullptr;

    Card()
    {
        juce::PropertiesFile::Options options;
        options.applicationName = "results-test";
        options.folderName = folder.path.getFullPathName();
        properties.setStorageParameters (options);
        store = std::make_unique<AppStateStore> (properties, folder.path);
        view = std::make_unique<MicrophoneCalibrationPreferencesComponent> (*store, workspace);
        view->setSize (600, view->getPreferredHeight (600));
        for (auto* child : view->getChildren())
        {
            if (auto* box = dynamic_cast<juce::ComboBox*> (child)) convention = box;
            if (auto* toggle = dynamic_cast<juce::ToggleButton*> (child)) use = toggle;
        }
    }
    void install (const juce::String& name, const juce::String& text)
    { MicrophoneCalibrationPreferencesTestAccess::install (*view, load (name, text)); }
    juce::String text() const
    {
        juce::String result;
        for (auto* child : view->getChildren()) if (auto* label = dynamic_cast<juce::Label*> (child)) result << label->getText() << "|";
        return result;
    }
    double at20() const { return workspace->microphoneCalibration().effectiveFrequencyCorrectionDbAt (20); }
};

const char* const goodFile = "\"Sens Factor =-1.378dB, SERNO: 7001234\"\n20 -1.250\n1000 0.0\n20000 2.5\n";

void keepCalibration()
{
    Card card;
    card.install ("good.txt", goodFile);
    checkNear (card.at20(), 1.25, 1e-9, "Loaded calibration");
    for (const auto* bad : { "\"Sens Factor =-1.378dB, SERNO: 7001234\"\nFrequency Level\n", "20 -1.25\n1000 x0\n" })
    {
        card.install ("bad.txt", bad);
        checkNear (card.at20(), 1.25, 1e-9, "Working calibration stays active");
        check (card.use->getToggleState(), "Correction stays on");
        check (card.text().contains (ko ("불러오지 못했습니다")), "Error is shown: " + card.text().toStdString());
        check (card.text().contains (ko ("기존 보정")), "Say that the old one stays: " + card.text().toStdString());
    }
    card.install ("other.txt", "\"Sens Factor =-1.378dB\"\n20;-3.5\n1000;0.0\n");
    checkNear (card.at20(), 3.5, 1e-9, "A readable file still replaces it");
}

void conventionChoice()
{
    Card card;
    check (! card.convention->isVisible(), "No curve, no choice");
    card.install ("good.txt", goodFile);
    check (card.convention->isVisible() && card.convention->isEnabled(), "Choice stays visible for a known convention");
    checkNear (card.convention->getSelectedId(), 1, 0, "Subtract is selected");
    check (card.text().contains ("+1.3 dB") || card.text().contains ("+1.2 dB"), "Show the correction at 20 Hz: " + card.text().toStdString());
    card.convention->setSelectedId (2, juce::sendNotificationSync);
    checkNear (card.at20(), -1.25, 1e-9, "Added instead of subtracted");
    check (card.convention->isVisible(), "Still visible after the answer");
    card.convention->setSelectedId (3, juce::sendNotificationSync);
    checkNear (card.convention->getSelectedId(), 2, 0, "The prompt entry is not a choice");

    // A correction the user switched off stays off when only the convention changes.
    card.use->setToggleState (false, juce::sendNotificationSync);
    card.convention->setSelectedId (1, juce::sendNotificationSync);
    check (! card.workspace->microphoneCalibration().applyFrequencyResponse, "Changing the convention does not switch FR on");

    card.install ("bare.txt", "20 -1.250\n1000 0.0\n");
    checkNear (card.convention->getSelectedId(), 3, 0, "A bare curve asks");
    check (! card.workspace->microphoneCalibration().applyFrequencyResponse, "Off until answered");
    card.convention->setSelectedId (1, juce::sendNotificationSync);
    checkNear (card.at20(), 1.25, 1e-9, "Answer switches the correction on");
}

// ---- plots, window, export

juce::MouseEvent mouse (juce::Component& c, juce::Point<float> at, juce::ModifierKeys keys)
{
    const auto now = juce::Time::getCurrentTime();
    return { juce::Desktop::getInstance().getMainMouseSource(), at, keys, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, &c, &c, now, at, now, 1, false };
}

MeasurementPath path (int speaker, MeasurementReceiverRole ear, std::vector<float> impulse, int peak, const char* label)
{
    MeasurementPath result;
    result.key = { { MeasurementTargetDomain::processorInput, speaker }, ear };
    result.stableLabel = label;
    result.sampleRate = 48000;
    result.playbackOutputChannel = speaker;
    result.physicalMicChannel = ear == MeasurementReceiverRole::leftEar ? 0 : 1;
    result.impulseSamples = std::move (impulse);
    result.validatedDirectPeakSample = peak;
    return result;
}

std::vector<float> pulse (int at, float level)
{
    std::vector<float> result (8192);
    result[(size_t) at] = level;
    result[(size_t) at + 1] = 0.5f * level;
    return result;
}

// No quiet part before the peak, so no start can be found in it.
std::vector<float> withoutStart()
{
    auto result = pulse (256, 1.0f);
    std::fill (result.begin(), result.begin() + 256, 0.5f);
    return result;
}

void brirOrigin()
{
    using Ear = MeasurementReceiverRole;
    for (const auto farPeak : { 256, 269 }) // the page stores the near ear's peak for both ears
        for (const auto noStart : { false, true })
        {
            const auto nearEar = noStart ? withoutStart() : pulse (256, 1.0f);
            std::vector<MeasurementPlotSeries> series;
            for (const auto& item : { path (0, Ear::leftEar, nearEar, 256, "L-L"), path (0, Ear::rightEar, pulse (269, 0.6f), farPeak, "L-R"),
                                      path (1, Ear::rightEar, nearEar, 256, "R-R"), path (1, Ear::leftEar, pulse (269, 0.6f), farPeak, "R-L") })
                series.push_back (buildMeasurementPathPlotSeries (item, { item.stableLabel, juce::Colours::red, false, false }).series);
            MeasurementResultPlotComponent plot;
            plot.setSize (4000, 600);
            plot.setMode (MeasurementResultPlotComponent::Mode::impulse);
            plot.setPlotInput (std::move (series), 48000);
            const auto what = "far peak " + std::to_string (farPeak) + (noStart ? ", no start" : "");
            const auto sample = 1000.0 / 48000.0;
            const auto distance = [&] (int a, int b) { return Access::drawnPeakMs (plot, b) - Access::drawnPeakMs (plot, a); };
            checkNear (distance (0, 1), 13 * sample, 1.5 * sample, "L-R after L-L, " + what);
            checkNear (distance (0, 2), 0, 1.5 * sample, "R-R with L-L, " + what);
            checkNear (distance (0, 3), 13 * sample, 1.5 * sample, "R-L after L-L, " + what);
            if (! noStart) checkNear (Access::drawnPeakMs (plot, 0), 0, 1.5 * sample, "Near ear stays at zero, " + what);
            const auto before = Access::drawnPeakMs (plot, 1);
            plot.setSeriesVisible (0, false);
            checkNear (Access::drawnPeakMs (plot, 1), before, 1.5 * sample, "Hiding a curve does not move the others, " + what);
        }
}

// The far ear may carry the near ear's peak. A start found from it lies in the
// far ear's own pre-ringing and must not become the common zero.
void brirForeignPeak()
{
    using Ear = MeasurementReceiverRole;
    auto farEar = pulse (269, 0.6f);
    std::fill (farEar.begin() + 242, farEar.begin() + 262, 0.01f);
    std::vector<MeasurementPlotSeries> series;
    for (const auto& item : { path (0, Ear::leftEar, pulse (256, 1.0f), 256, "L-L"), path (0, Ear::rightEar, farEar, 256, "L-R") })
        series.push_back (buildMeasurementPathPlotSeries (item, { item.stableLabel, juce::Colours::red, false, false }).series);
    check (series[1].rewStyleIrStartSample.has_value(), "The far ear has a start in its pre-ringing");
    MeasurementResultPlotComponent plot;
    plot.setSize (4000, 600);
    plot.setMode (MeasurementResultPlotComponent::Mode::impulse);
    plot.setPlotInput (std::move (series), 48000);
    checkNear (Access::drawnPeakMs (plot, 0), 0, 0.03, "Near ear");
    checkNear (Access::drawnPeakMs (plot, 1), 13 / 48.0, 0.03, "Far ear");
}

void legendClick()
{
    for (int width = 400; width <= 1200; width += 50)
    {
        MeasurementResultPlotComponent plot;
        plot.setSize (width, 500);
        std::vector<MeasurementPlotSeries> series;
        for (int i = 0; i < 12; ++i) series.push_back ({ "Out " + juce::String (i + 1), juce::Colours::red, pulse (256, 1.0f) });
        plot.setPlotInput (std::move (series), 48000);
        const auto columns = Access::legendColumns (plot);
        const auto click = [&] (int x, int row)
        { plot.mouseDown (mouse (plot, { (float) x, (float) (10 + 22 + row * 18 + 9) }, juce::ModifierKeys::leftButtonModifier)); };
        for (int row = 0; row * columns < 12; ++row)
            for (int x = 10 + columns * 120; x < width; ++x)
            {
                click (x, row);
                for (int i = 0; i < 12; ++i)
                    check (plot.isSeriesVisible (i), "Width " + std::to_string (width) + ", x " + std::to_string (x) + " hid curve " + std::to_string (i + 1));
            }
        for (int entry = 0; entry < 12; ++entry)
        {
            click (10 + entry % columns * 120 + 60, entry / columns);
            for (int i = 0; i < 12; ++i) check (plot.isSeriesVisible (i) == (i != entry), "Entry click changes only its curve");
            click (10 + entry % columns * 120 + 60, entry / columns);
        }
    }
}

void shiftWheel()
{
    const auto pan = [] (float deltaX, float deltaY, bool shift)
    {
        MeasurementResultPlotComponent plot;
        plot.setSize (800, 500);
        plot.setMode (MeasurementResultPlotComponent::Mode::impulse);
        MeasurementPlotSeries item { "A", juce::Colours::red, std::vector<float> (48000, 0.1f) };
        item.impulse[24000] = 1.0f;
        item.directPeakSample = 24000;
        plot.setPlotInput ({ item }, 48000);
        const auto start = Access::x (plot).getStart();
        juce::MouseWheelDetails wheel {};
        wheel.deltaX = deltaX;
        wheel.deltaY = deltaY;
        plot.mouseWheelMove (mouse (plot, Access::area (plot).getCentre().toFloat(),
                                    shift ? juce::ModifierKeys::shiftModifier : juce::ModifierKeys::noModifiers), wheel);
        return Access::x (plot).getStart() - start;
    };
    const auto windows = pan (0, 0.5f, true);
    checkNear (windows, -3.3, 0.01, "Vertical wheel with Shift");
    checkNear (pan (0.5f, 0, true), windows, 1e-9, "Horizontal wheel with Shift");
    checkNear (pan (-0.5f, 0, true), -windows, 1e-9, "Other direction");
    checkNear (pan (0, 0.5f, false), 0, 1e-9, "Without Shift the time axis stays");
}

void windowNotice()
{
    const ImpulseWindowSettings settings (ImpulseWindowType::tukey025, ImpulseReferenceMode::irStart, -1, 5, 20);
    auto lost = path (0, MeasurementReceiverRole::rightEar, withoutStart(), 256, "L-R");
    auto good = path (0, MeasurementReceiverRole::leftEar, pulse (256, 1.0f), 256, "L-L");
    lost.impulseWindow = good.impulseWindow = settings;
    const auto build = [] (const MeasurementPath& p) { return buildMeasurementPathPlotSeries (p, { p.stableLabel, juce::Colours::red, false, false }); };
    const auto lostBuilt = build (lost), goodBuilt = build (good);
    check (lostBuilt.windowWarning.contains ("L-R"), "The warning names the curve: " + lostBuilt.windowWarning.toStdString());
    check (goodBuilt.windowWarning.isEmpty() && goodBuilt.series.window && goodBuilt.series.window->isEnabled(), "The good curve is windowed");

    MeasurementResultPlotComponent plot;
    plot.setSize (800, 500);
    plot.setPlotInput ({ goodBuilt.series }, 48000);
    checkText (plot.windowNotice(), {}, "No notice for an applied window");
    plot.setPlotInput ({ goodBuilt.series, lostBuilt.series }, 48000);
    check (plot.windowNotice().contains ("L-R") && ! plot.windowNotice().contains ("L-L"),
           "The plot names the unwindowed curve: " + plot.windowNotice().toStdString());
    plot.setSeriesVisible (1, false);
    checkText (plot.windowNotice(), {}, "Hidden curves are not mentioned");
    lost.impulseWindow = {};
    plot.setPlotInput ({ build (lost).series }, 48000);
    checkText (plot.windowNotice(), {}, "No notice when the window is off");

    // Both a manual reference outside the response and a missing peak are named too.
    good.impulseWindow = { ImpulseWindowType::tukey025, ImpulseReferenceMode::manual, 9000, 5, 20 };
    check (build (good).windowWarning.contains ("L-L"), "Manual reference outside the response");
}

void exportedWindow()
{
    MeasurementResultSet set;
    const ImpulseWindowSettings settings (ImpulseWindowType::tukey025, ImpulseReferenceMode::irStart, -1, 5, 20);
    auto good = path (0, MeasurementReceiverRole::leftEar, pulse (256, 1.0f), 256, "L-L");
    auto lost = path (0, MeasurementReceiverRole::rightEar, withoutStart(), 256, "L-R");
    good.impulseWindow = lost.impulseWindow = settings;
    good.sweepRangeHz = std::array { 5.0, 21600.0 };
    juce::String error;
    check (set.replaceTarget (good.key.target, { good, lost }, error), error.toStdString());
    ScopedFolder folder;
    check (MeasurementSetExporter::exportSelected (set, folder.path.getChildFile ("set.wav"), error, {}), error.toStdString());
    const auto json = juce::JSON::parse (folder.path.getChildFile ("set.json"));
    const auto channel = [&] (int i) { return json["channels"][i]; };
    checkNear ((int) channel (0)["impulseWindowResolvedReferenceSample"], 256, 0, "Applied window keeps its reference");
    check (channel (0)["impulseWindowResolutionWarning"].isVoid(), "Applied window has no warning");
    checkText (channel (1)["impulseWindowType"].toString(), "tukey025", "The request is still recorded");
    for (const auto* name : { "impulseWindowResolvedReferenceSample", "impulseWindowLeftBoundarySample",
                              "impulseWindowRightBoundarySample", "impulseWindowMinimumValidFrequencyHz" })
        check (channel (1)[name].isVoid(), juce::String (name).toStdString() + " must be absent for a rejected start");
    check (channel (1)["impulseWindowResolutionWarning"].toString().isNotEmpty(), "Rejected start has a warning");
    checkNear ((double) channel (0)["sweepStartHz"], 5, 0, "Sweep start");
    checkNear ((double) channel (0)["sweepEndHz"], 21600, 0, "Sweep end");
    check (channel (1)["sweepStartHz"].isVoid() && channel (1)["sweepEndHz"].isVoid(), "An unknown range is left out");
}

void windowDialog()
{
    const auto text = [] (int start, int peak, ImpulseReferenceMode mode)
    {
        ImpulseWindowSettingsComponent dialog ({ ImpulseWindowType::tukey025, mode, -1, 5, 20 }, 48000, 8192, start, peak, {});
        juce::String all;
        for (auto* child : dialog.getChildren()) if (auto* label = dynamic_cast<juce::Label*> (child)) all << label->getText() << "\n";
        for (auto* child : dialog.getChildren())
            check (dialog.getLocalBounds().contains (child->getBounds()), "Controls stay inside the dialog");
        return all;
    };
    const auto found = text (256, 256, ImpulseReferenceMode::irStart);
    check (found.contains (ko ("룸 보정")), "Say that room correction uses the window: " + found.toStdString());
    check (! found.contains (ko ("찾지 못")), "A found start needs no notice");
    check (text (-1, 256, ImpulseReferenceMode::irStart).contains (ko ("찾지 못")), "Say that no start was found");
    check (! text (-1, 256, ImpulseReferenceMode::directPeak).contains (ko ("찾지 못")), "The peak reference is still usable");
    check (text (-1, -1, ImpulseReferenceMode::directPeak).contains (ko ("찾지 못")), "Say that no peak was found");
}

Suite suite ("results", {
    { "brir-origin", brirOrigin }, { "brir-foreign-peak", brirForeignPeak }, { "window-notice", windowNotice }, { "exported-window", exportedWindow },
    { "window-dialog", windowDialog }, { "legend-click", legendClick }, { "shift-wheel", shiftWheel },
    { "decimal-comma", decimalComma }, { "ambiguous-numbers", ambiguousNumbers }, { "established-formats", establishedFormats },
    { "unused-text", unusedText }, { "other-sources", otherSources }, { "refused-line", refusedLine }, { "calibration-edges", calibrationEdges },
    { "lookup-cost", lookupCost }, { "keep-calibration", keepCalibration }, { "convention-choice", conventionChoice }
});
}
