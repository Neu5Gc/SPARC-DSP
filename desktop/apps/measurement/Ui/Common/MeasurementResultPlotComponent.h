#pragma once

#include "JuceIncludes.h"
#include "ResponsePlotFrame.h"
#include "Brir/BrirPreviewPlotUtils.h"
#include "Measurements/ImpulseWindow.h"
#include "Measurements/MicrophoneCalibrationProfile.h"
#include "Xtc/Evaluation/FractionalOctaveSmoothing.h"

#include <functional>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace xtc::measurement_ui
{
/** Capture-agnostic plot input. stableId must remain stable across refreshes to
    preserve the user's zoom and pan state. */
struct MeasurementPlotSeries
{
    // Kept first to preserve the existing aggregate initialization used by measurement pages.
    juce::String name;
    juce::Colour colour;
    std::vector<float> impulse;
    bool visible = true;

    juce::String stableId;
    bool selected = false;
    bool highlighted = false;
    std::optional<measurements::ImpulseWindowMetadata> window;
    std::optional<int> directPeakSample;
    std::optional<int> rewStyleIrStartSample;
    measurements::AcousticTimingMetadata acousticTiming;
    bool hardwareOutput = false;
    int hardwareOutputIndex = -1;
    /** Optional externally analysed spectrum (for example Target or predicted FIR).
        Supplying it bypasses FFT analysis; analysisRevision identifies replacements. */
    std::optional<MagnitudePreviewSeries> precomputedMagnitude;
    std::uint64_t analysisRevision = 0;
    /** Namespace for revisions supplied by a replaceable workspace/project.
        Equal per-path revisions from different projects must not share FFTs. */
    std::uint64_t analysisContextRevision = 0;
    /** Target/filter diagnostics are already in their intended display form and
        must not inherit measurement-response smoothing. */
    bool bypassMagnitudeSmoothing = false;
    /** Optional RC microphone calibration applied only to magnitude analysis.
        Raw impulse samples and impulse plots remain unchanged. */
    std::shared_ptr<const measurements::MicrophoneCalibrationState>
        microphoneCalibration;
    bool applyMicrophoneFrequencyResponse = false;
    bool followOutputGain = false;
    double outputGainDb = 0.0;
    /** Why the requested time window was not applied; empty when it was, or when none was requested. */
    juce::String windowWarning;
};

using MeasurementResultSeries = MeasurementPlotSeries;

struct MeasurementResultPlotPresentation
{
    juce::Range<double> requestedFrequencyRangeHz { 10.0, 20000.0 };
    /** Empty selects the requested range, clipped to Nyquist. */
    juce::Range<double> displayFrequencyRangeHz;
    double sharedGainLinear = 1.0;
    bool preserveViewForStableSeries = true;
    bool dimUnselectedSeries = false;
};

/** Optional generic edit handles for magnitude plots. A handle without a dB
    value is rendered as a draggable vertical frequency marker. */
struct MagnitudePlotEditHandle
{
    juce::String stableId;
    juce::String label;
    double frequencyHz = 0.0;
    std::optional<double> valueDb;
    juce::Colour colour;
    /** A level marker draggable anywhere along its horizontal line. */
    bool horizontalLine = false;
};

class MeasurementResultPlotComponent final : public juce::Component
{
public:
    enum class Mode { magnitude, impulse };
    static Mode modeFromComboId (int comboId) noexcept
    {
        return comboId == 2 ? Mode::magnitude : Mode::impulse;
    }
    using SeriesSelectionCallback = std::function<void (const juce::String& stableId)>;
    using SeriesVisibilityCallback = std::function<void (const juce::String& stableId, bool visible)>;
    using MagnitudeHandleDragCallback =
        std::function<void (const juce::String& stableId,
                            double frequencyHz,
                            std::optional<double> valueDb)>;

    MeasurementResultPlotComponent();
    ~MeasurementResultPlotComponent() override;

    /** Supply immutable-at-call-time samples from a control/UI path, never an audio callback. */
    void setPlotInput (std::vector<MeasurementPlotSeries> series, double newSampleRate,
                       MeasurementResultPlotPresentation presentation = {});
    /** Legacy spelling retained for current measurement pages. */
    void setSeries (std::vector<MeasurementResultSeries> series, double newSampleRate)
    {
        setPlotInput (std::move (series), newSampleRate, presentationOptions);
    }
    void setPresentationOptions (MeasurementResultPlotPresentation presentation);
    /** Display-only absolute output gains; retained IR and spectral analysis are unchanged. */
    void setOutputDisplayGains (const std::vector<double>& gainsDb);
    const MeasurementResultPlotPresentation& getPresentationOptions() const noexcept { return presentationOptions; }

    void setMode (Mode mode);
    Mode getMode() const noexcept { return mode; }
    void setMagnitudeSmoothing (FractionalOctaveSmoothingMode mode);
    /** Optional display-only selector, independent of filter design smoothing. */
    void setMagnitudeSmoothingSelectorVisible (bool visible);
    std::function<void (FractionalOctaveSmoothingMode)> onMagnitudeSmoothingChanged;
    /** Update only a small analytic target and its cached path; never reanalyse
        measured/predicted data or change axes. Targets must bypass smoothing. */
    bool updateMagnitudeTarget (const juce::String& stableId, MagnitudePreviewSeries values);
    /** Bounded visual feedback before the separate release/commit callback. */
    void setMagnitudeHandlePreviewCallback (MagnitudeHandleDragCallback callback)
    { magnitudeHandlePreviewCallback = std::move (callback); }
    FractionalOctaveSmoothingMode getMagnitudeSmoothing() const noexcept { return smoothing; }
    void setSeriesVisible (int index, bool shouldBeVisible);
    void setSeriesVisible (const juce::String& stableId, bool shouldBeVisible);
    bool isSeriesVisible (int index) const noexcept;
    void setSelectedSeriesId (juce::String stableId);
    void setHighlightedSeriesId (juce::String stableId);
    void setSelectedSeriesCallback (SeriesSelectionCallback callback) { selectedSeriesCallback = std::move (callback); }
    void setSeriesVisibilityCallback (SeriesVisibilityCallback callback) { seriesVisibilityCallback = std::move (callback); }
    void setMagnitudeEditHandles (
        std::vector<MagnitudePlotEditHandle> handles,
        MagnitudeHandleDragCallback callback = {});
    /** Opt-in point placement; unset on measurement/read-only plots. Shift-drag
        remains pan. The callback receives absolute graph coordinates. */
    void setMagnitudePointCreationCallback (std::function<void (double, double)> callback)
    {
        magnitudePointCreationCallback = std::move (callback);
        pendingMagnitudePointCreation = false;
    }
    /** Keep drag feedback local and commit once on release for costly editors. */
    void setMagnitudeHandleCommitOnRelease (bool enabled) noexcept { magnitudeHandleCommitOnRelease = enabled; }
    /** Optional auto-fit limits; manual axis navigation remains unrestricted. */
    void setMagnitudeAutomaticRangeLimits (juce::Range<double> range);
    void setMagnitudeCorrectionRange (juce::Range<double> range)
    {
        if (magnitudeCorrectionRange != range) { magnitudeCorrectionRange = range; repaint(); }
    }
    void resetView();
    /** Names the visible curves whose requested time window could not be applied; empty when none. */
    juce::String windowNotice() const;
    /** Call before supplying a newly captured measurement to request its automatic view. */
    void requestAutoViewForNextDataChange() noexcept { autoViewOnNextDataChange = true; }
    /** Selection-only changes preserve both axes, even when derived series IDs change.
        An explicit new-measurement auto-fit request takes precedence. */
    void requestPreserveViewForNextDataChange() noexcept;

    void paint (juce::Graphics&) override;
    void resized() override;
    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails&) override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;
    void mouseDoubleClick (const juce::MouseEvent&) override;

private:
    friend struct MeasurementResultPlotTestAccess;
    friend struct RcStageMeasurementPlotTestAccess;
    struct CachedSeries;
    void rebuildAnalysisData();
    void rebuildDisplayMagnitudeData();
    void rebuildSmoothedMagnitudeData();
    void rebuildPaintCache (int onlySeries = -1);
    void resetViewForCurrentData();
    juce::Rectangle<int> getPlotArea() const;
    juce::Rectangle<int> getYAxisArea() const;
    juce::Rectangle<int> getXAxisArea() const;
    int getLegendColumns() const noexcept;
    int getLegendRows() const noexcept;
    bool hasVisibleData() const noexcept;
    juce::Range<double> automaticYRange() const;
    juce::Range<double> frequencyBounds() const;
    juce::Range<double> impulseBounds() const;
    double xFromPosition (float x) const noexcept;
    float xPositionForFrequency (double frequencyHz) const noexcept;
    float yPositionForMagnitude (double valueDb) const noexcept;
    double magnitudeFromPosition (float y) const noexcept;
    int magnitudeHandleAt (juce::Point<int>) const noexcept;
    void panX (double normalizedDelta);
    void notifySelection (const juce::String& stableId);
    int preferredVisibleSeriesIndex() const noexcept;
    void rebuildImpulseTiming();
    int impulseOriginSample (const MeasurementPlotSeries&) const noexcept;
    double impulseTimeMs (const CachedSeries&, int sample) const noexcept;
    int impulseSampleAtMs (const CachedSeries&, double timeMs) const noexcept;
    void saveCurrentView();
    void restoreOrResetViewForCurrentMode();

    std::vector<CachedSeries> cachedSeries;
    double sampleRate = 0.0;
    Mode mode = Mode::magnitude;
    FractionalOctaveSmoothingMode smoothing = FractionalOctaveSmoothingMode::off;
    MeasurementResultPlotPresentation presentationOptions;
    juce::Range<double> xRange { 10.0, 20000.0 };
    juce::Range<double> yRange { -60.0, 12.0 };
    juce::Range<double> magnitudeCorrectionRange;
    juce::Range<double> magnitudeAutomaticRangeLimits;
    bool yRangeManual = false;
    struct ViewState { juce::Range<double> x; juce::Range<double> y; bool yManual = false; bool valid = false; };
    ViewState magnitudeView, impulseView;
    ViewState selectionView;
    std::vector<double> yAxisTicks;
    ui::ResponsePlotFrame plotFrame;
    bool autoViewOnNextDataChange = false;
    ImpulsePreviewTimingAlignment impulseTimingAlignment;
    juce::String impulseOriginWarning;
    int commonBrirOriginSample = -1;
    juce::Point<int> dragStart;
    juce::Range<double> dragStartXRange;
    juce::Rectangle<int> plotArea;
    std::vector<juce::Path> cachedPaths;
    std::uint64_t geometryBuildRevision = 0;
    std::vector<juce::Path> cachedWindowPaths;
    std::vector<MagnitudePlotEditHandle> magnitudeEditHandles;
    juce::String activeMagnitudeHandle;
    SeriesSelectionCallback selectedSeriesCallback;
    SeriesVisibilityCallback seriesVisibilityCallback;
    MagnitudeHandleDragCallback magnitudeHandleDragCallback, magnitudeHandlePreviewCallback;
    juce::ComboBox smoothingSelector;
    bool smoothingSelectorVisible = false;
    std::function<void (double, double)> magnitudePointCreationCallback;
    bool magnitudeHandleCommitOnRelease = false;
    bool magnitudeHandleDragged = false;
    bool pendingMagnitudePointCreation = false;
};
} // namespace xtc::measurement_ui
