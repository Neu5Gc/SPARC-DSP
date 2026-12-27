#include "MeasurementResultPlotComponent.h"

#include "Brir/BrirPreviewPlotUtils.h"
#include "UiTheme.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <utility>

namespace xtc::measurement_ui
{
namespace
{
constexpr int leftGutter = 48;
constexpr int rightInset = 10;
constexpr int topInset = 26;
constexpr int bottomGutter = 30;
constexpr int maximumCachedMagnitudeDisplayPoints = 4096;

int impulseOriginSample (const MeasurementPlotSeries& source) noexcept
{
    // Hardware timing is measured between direct peaks. Keep BRIR's existing
    // IR-start presentation, and never substitute an unvalidated peak.
    return source.hardwareOutput ? source.directPeakSample.value_or (-1)
                                 : source.rewStyleIrStartSample.value_or (-1);
}


std::vector<double> makeLinear125Ticks (double start, double end, double intervals = 6.0)
{
    std::vector<double> result;
    if (! std::isfinite (start) || ! std::isfinite (end) || end <= start)
        return result;
    const auto step = chooseLinear125Step ((end - start) / intervals);
    const auto first = std::ceil (start / step) * step;
    for (auto tick = first; tick <= end + step * 1.0e-6; tick += step)
        result.push_back (std::abs (tick) < step * 1.0e-6 ? 0.0 : tick);
    return result;
}

}

struct MeasurementResultPlotComponent::CachedSeries
{
    MeasurementPlotSeries source;
    MagnitudePreviewSeries magnitude;
    MagnitudePreviewSeries displayMagnitude;
    std::vector<double> smoothedMagnitude;
    bool magnitudeValid = false;
    bool displayMagnitudeValid = false;
    bool smoothedMagnitudeValid = false;
    juce::Range<double> displayMagnitudeBounds;
    FractionalOctaveSmoothingMode smoothedMagnitudeMode =
        FractionalOctaveSmoothingMode::off;
};

MeasurementResultPlotComponent::MeasurementResultPlotComponent()
{
    setWantsKeyboardFocus (true);
    addChildComponent (smoothingSelector);
    smoothingSelector.setComponentID ("magnitudeDisplaySmoothing");
    int id = 1;
    for (const auto* text : { "끄기", "1/48 옥타브", "1/24 옥타브", "1/12 옥타브", "1/6 옥타브", "1/3 옥타브" })
        smoothingSelector.addItem (juce::String::fromUTF8(text), id++);
    smoothingSelector.setSelectedId (smoothingComboId (smoothing), juce::dontSendNotification);
    smoothingSelector.setTooltip (juce::String::fromUTF8("그래프에만 적용됩니다. 측정값과 필터는 그대로 유지됩니다."));
    smoothingSelector.onChange = [this]
    {
        setMagnitudeSmoothing (smoothingModeFromComboId (smoothingSelector.getSelectedId()));
        if (onMagnitudeSmoothingChanged) onMagnitudeSmoothingChanged (smoothing);
    };
}

MeasurementResultPlotComponent::~MeasurementResultPlotComponent() = default;

void MeasurementResultPlotComponent::requestPreserveViewForNextDataChange() noexcept
{
    selectionView = { xRange, yRange, yRangeManual, ! cachedSeries.empty() };
}

void MeasurementResultPlotComponent::setPlotInput (std::vector<MeasurementPlotSeries> series,
                                                    double newSampleRate,
                                                    MeasurementResultPlotPresentation newPresentation)
{
    saveCurrentView();
    if (autoViewOnNextDataChange)
    {
        magnitudeView.valid = false;
        impulseView.valid = false;
    }
    std::vector<juce::String> oldIds;
    oldIds.reserve (cachedSeries.size());
    for (const auto& item : cachedSeries) oldIds.push_back (item.source.stableId);
    const auto oldMode = mode;
    const auto oldXRange = xRange;
    const auto oldYRange = yRange;
    const auto oldYRangeManual = yRangeManual;
    const auto oldSampleRate = sampleRate;
    const auto oldPresentation = presentationOptions;

    presentationOptions = std::move (newPresentation);
    auto oldCachedSeries = std::move (cachedSeries);
    cachedSeries.clear();
    cachedSeries.reserve (series.size());
    sampleRate = std::isfinite (newSampleRate) && newSampleRate > 0.0 ? newSampleRate : 0.0;
    std::vector<juce::String> newIds;
    newIds.reserve (series.size());
    for (auto& item : series)
    {
        if (item.name.isEmpty()) item.name = "Series " + juce::String ((int) cachedSeries.size() + 1);
        if (item.stableId.isEmpty()) item.stableId = item.name;
        if (item.colour.isTransparent()) item.colour = ui::accentColour();
        if (! std::isfinite (item.outputGainDb)) item.outputGainDb = 0.0;
        newIds.push_back (item.stableId);
        CachedSeries cached;
        cached.source = std::move (item);
        const auto old = std::find_if (oldCachedSeries.begin(), oldCachedSeries.end(), [&cached] (const auto& oldItem)
        {
            const auto sameMicrophoneCalibration =
                cached.source.microphoneCalibration
                    == oldItem.source.microphoneCalibration
                || (cached.source.microphoneCalibration != nullptr
                    && oldItem.source.microphoneCalibration != nullptr
                    && *cached.source.microphoneCalibration
                        == *oldItem.source.microphoneCalibration);
            const auto revisionIdentifiesImpulse =
                cached.source.analysisRevision != 0
                && oldItem.source.analysisRevision
                    == cached.source.analysisRevision
                && oldItem.source.analysisContextRevision
                    == cached.source.analysisContextRevision;
            const auto sameImpulse = revisionIdentifiesImpulse
                || oldItem.source.impulse == cached.source.impulse;
            const auto sameWindow = revisionIdentifiesImpulse
                || (oldItem.source.window.has_value()
                        == cached.source.window.has_value()
                    && (! oldItem.source.window
                        || (oldItem.source.window->type
                                == cached.source.window->type
                            && oldItem.source.window->leftBoundarySample
                                == cached.source.window->leftBoundarySample
                            && oldItem.source.window->referenceSample
                                == cached.source.window->referenceSample
                            && oldItem.source.window->rightBoundarySample
                                == cached.source.window->rightBoundarySample
                            && oldItem.source.window->minimumValidFrequencyHz
                                == cached.source.window->minimumValidFrequencyHz
                            && oldItem.source.window->weights
                                == cached.source.window->weights)));
            return oldItem.source.stableId == cached.source.stableId
                && sameImpulse
                && oldItem.source.bypassMagnitudeSmoothing
                    == cached.source.bypassMagnitudeSmoothing
                && oldItem.source.applyMicrophoneFrequencyResponse
                    == cached.source.applyMicrophoneFrequencyResponse
                && sameMicrophoneCalibration
                && oldItem.source.precomputedMagnitude.has_value() == cached.source.precomputedMagnitude.has_value()
                && (! oldItem.source.precomputedMagnitude
                    || (oldItem.source.precomputedMagnitude->frequenciesHz == cached.source.precomputedMagnitude->frequenciesHz
                        && oldItem.source.precomputedMagnitude->rawValuesDb == cached.source.precomputedMagnitude->rawValuesDb))
                && sameWindow;
        });
        if (old != oldCachedSeries.end() && oldSampleRate == sampleRate
            && oldPresentation.sharedGainLinear == presentationOptions.sharedGainLinear)
        {
            cached.magnitude = std::move (old->magnitude);
            cached.displayMagnitude = std::move (old->displayMagnitude);
            cached.smoothedMagnitude = std::move (old->smoothedMagnitude);
            cached.magnitudeValid = old->magnitudeValid;
            cached.displayMagnitudeValid = old->displayMagnitudeValid;
            cached.smoothedMagnitudeValid = old->smoothedMagnitudeValid;
            cached.displayMagnitudeBounds = old->displayMagnitudeBounds;
            cached.smoothedMagnitudeMode = old->smoothedMagnitudeMode;
        }
        cachedSeries.push_back (std::move (cached));
    }
    std::vector<ImpulsePreviewTimingSeries> timingSeries;
    timingSeries.reserve (cachedSeries.size());
    for (const auto& item : cachedSeries)
        timingSeries.push_back ({ item.source.visible, item.source.hardwareOutput,
                                  item.source.hardwareOutputIndex,
                                  (int) item.source.impulse.size(),
                                  impulseOriginSample (item.source),
                                  item.source.acousticTiming });
    impulseTimingAlignment = resolveImpulsePreviewTimingAlignment (timingSeries);
    impulseOriginWarning.clear();
    for (const auto& item : cachedSeries)
        if (item.source.visible && impulseOriginSample (item.source) < 0
            && ! (impulseTimingAlignment.commonReferenceAvailable && item.source.hardwareOutput
                  && measurements::isUsableAcousticTiming (item.source.acousticTiming)))
        {
            impulseOriginWarning = "Time origin unavailable; showing stored sample time.";
            break;
        }
    rebuildAnalysisData();
    const auto retainsExistingSeries = std::any_of (
        oldIds.begin(), oldIds.end(), [&newIds] (const auto& id)
        {
            return std::find (newIds.begin(), newIds.end(), id) != newIds.end();
        });
    const auto sameRequestedRange =
        oldPresentation.requestedFrequencyRangeHz.getStart()
            == presentationOptions.requestedFrequencyRangeHz.getStart()
        && oldPresentation.requestedFrequencyRangeHz.getEnd()
            == presentationOptions.requestedFrequencyRangeHz.getEnd()
        && oldPresentation.displayFrequencyRangeHz.getStart()
            == presentationOptions.displayFrequencyRangeHz.getStart()
        && oldPresentation.displayFrequencyRangeHz.getEnd()
            == presentationOptions.displayFrequencyRangeHz.getEnd();
    const auto preserveView = ! autoViewOnNextDataChange && presentationOptions.preserveViewForStableSeries && ! oldIds.empty()
        && retainsExistingSeries && oldMode == mode
        && oldSampleRate == sampleRate && sameRequestedRange;
    if (! autoViewOnNextDataChange && selectionView.valid && oldMode == mode && oldSampleRate == sampleRate)
    {
        xRange = selectionView.x;
        yRange = selectionView.y;
        yRangeManual = selectionView.yManual;
    }
    else if (preserveView)
    {
        xRange = oldXRange;
        yRangeManual = oldYRangeManual;
        yRange = oldYRange;
    }
    else
        resetViewForCurrentData();
    saveCurrentView();
    autoViewOnNextDataChange = false;
    selectionView.valid = false;
    rebuildPaintCache();
    repaint();
}

void MeasurementResultPlotComponent::setOutputDisplayGains (const std::vector<double>& gainsDb)
{
    auto changed = false;
    for (auto& item : cachedSeries)
    {
        if (! item.source.followOutputGain) continue;
        const auto output = item.source.hardwareOutputIndex;
        const auto gain = juce::isPositiveAndBelow (output, (int) gainsDb.size())
            && std::isfinite (gainsDb[(size_t) output]) ? gainsDb[(size_t) output] : 0.0;
        if (item.source.outputGainDb == gain) continue;
        item.source.outputGainDb = gain;
        changed = true;
    }
    if (! changed) return;
    // Gain is a display offset: no FFT, calibration or smoothing is repeated.
    rebuildPaintCache();
    repaint();
}

void MeasurementResultPlotComponent::setPresentationOptions (MeasurementResultPlotPresentation presentation)
{
    const auto oldGain = presentationOptions.sharedGainLinear;
    const auto oldBounds = frequencyBounds();
    presentationOptions = std::move (presentation);
    const auto gainChanged = oldGain != presentationOptions.sharedGainLinear;
    const auto newBounds = frequencyBounds();
    const auto boundsChanged = oldBounds.getStart() != newBounds.getStart()
        || oldBounds.getEnd() != newBounds.getEnd();
    if (gainChanged)
    {
        for (auto& item : cachedSeries)
        {
            item.magnitudeValid = false;
            item.displayMagnitudeValid = false;
            item.smoothedMagnitudeValid = false;
        }
        rebuildAnalysisData();
    }
    else if (boundsChanged) rebuildDisplayMagnitudeData();
    if (! presentationOptions.preserveViewForStableSeries && ! yRangeManual) yRange = automaticYRange();
    rebuildPaintCache();
    repaint();
}

void MeasurementResultPlotComponent::setMagnitudeEditHandles (
    std::vector<MagnitudePlotEditHandle> handles,
    MagnitudeHandleDragCallback callback)
{
    handles.erase (
        std::remove_if (
            handles.begin(), handles.end(),
            [] (const auto& handle)
            {
                return handle.stableId.isEmpty()
                    || ! std::isfinite (handle.frequencyHz)
                    || handle.frequencyHz <= 0.0
                    || (handle.valueDb.has_value()
                        && ! std::isfinite (*handle.valueDb));
            }),
        handles.end());
    for (size_t index = 0; index < handles.size(); ++index)
        handles.erase (
            std::remove_if (
                handles.begin() + (ptrdiff_t) index + 1,
                handles.end(),
                [&handles, index] (const auto& candidate)
                {
                    return candidate.stableId == handles[index].stableId;
                }),
            handles.end());
    magnitudeEditHandles = std::move (handles);
    magnitudeHandleDragCallback = std::move (callback);
    if (std::none_of (
            magnitudeEditHandles.begin(), magnitudeEditHandles.end(),
            [this] (const auto& handle)
            {
                return handle.stableId == activeMagnitudeHandle;
            }))
        activeMagnitudeHandle.clear();
    repaint();
}

void MeasurementResultPlotComponent::setMode (Mode newMode)
{
    if (mode == newMode) return;
    saveCurrentView();
    mode = newMode;
    smoothingSelector.setVisible (smoothingSelectorVisible && mode == Mode::magnitude);
    restoreOrResetViewForCurrentMode();
    rebuildPaintCache();
    repaint();
}

void MeasurementResultPlotComponent::setMagnitudeSmoothing (FractionalOctaveSmoothingMode newSmoothing)
{
    if (smoothing == newSmoothing) return;
    smoothing = newSmoothing;
    smoothingSelector.setSelectedId (smoothingComboId (smoothing), juce::dontSendNotification);
    rebuildSmoothedMagnitudeData();
    if (! yRangeManual) yRange = automaticYRange();
    rebuildPaintCache();
    repaint();
}

void MeasurementResultPlotComponent::setMagnitudeSmoothingSelectorVisible (bool visible)
{
    smoothingSelectorVisible = visible;
    smoothingSelector.setVisible (visible && mode == Mode::magnitude);
    resized(); repaint();
}

bool MeasurementResultPlotComponent::updateMagnitudeTarget (const juce::String& stableId,
                                                              MagnitudePreviewSeries values)
{
    const auto count = values.frequenciesHz.size();
    if (count < 2 || count > 1024 || values.rawValuesDb.size() != count) return false;
    for (size_t i = 0; i < count; ++i)
        if (! std::isfinite (values.frequenciesHz[i]) || values.frequenciesHz[i] <= 0
            || ! std::isfinite (values.rawValuesDb[i])
            || (i > 0 && values.frequenciesHz[i] <= values.frequenciesHz[i - 1])) return false;
    for (size_t i = 0; i < cachedSeries.size(); ++i)
    {
        auto& item = cachedSeries[i];
        if (item.source.stableId != stableId) continue;
        if (! item.source.precomputedMagnitude || ! item.source.bypassMagnitudeSmoothing) return false;
        item.source.precomputedMagnitude = values;
        item.magnitude = values;
        item.displayMagnitude = std::move (values);
        item.smoothedMagnitude = item.displayMagnitude.rawValuesDb;
        item.magnitudeValid = item.displayMagnitudeValid = item.smoothedMagnitudeValid = true;
        item.smoothedMagnitudeMode = smoothing;
        rebuildPaintCache ((int) i);
        repaint();
        return true;
    }
    return false;
}

void MeasurementResultPlotComponent::setSeriesVisible (int index, bool shouldBeVisible)
{
    if (! juce::isPositiveAndBelow (index, (int) cachedSeries.size())) return;
    setSeriesVisible (cachedSeries[(size_t) index].source.stableId, shouldBeVisible);
}

void MeasurementResultPlotComponent::setSeriesVisible (const juce::String& stableId, bool shouldBeVisible)
{
    for (auto& item : cachedSeries)
        if (item.source.stableId == stableId)
        {
            if (item.source.visible == shouldBeVisible) return;
            item.source.visible = shouldBeVisible;
            std::vector<ImpulsePreviewTimingSeries> timingSeries;
            for (const auto& candidate : cachedSeries)
                timingSeries.push_back ({ candidate.source.visible, candidate.source.hardwareOutput,
                                          candidate.source.hardwareOutputIndex,
                                          (int) candidate.source.impulse.size(),
                                          impulseOriginSample (candidate.source),
                                          candidate.source.acousticTiming });
            impulseTimingAlignment = resolveImpulsePreviewTimingAlignment (timingSeries);
            impulseOriginWarning.clear();
            for (const auto& candidate : cachedSeries)
                if (candidate.source.visible && impulseOriginSample (candidate.source) < 0
                    && ! (impulseTimingAlignment.commonReferenceAvailable && candidate.source.hardwareOutput
                          && measurements::isUsableAcousticTiming (candidate.source.acousticTiming)))
                {
                    impulseOriginWarning = "Time origin unavailable; showing stored sample time.";
                    break;
                }
            if (! presentationOptions.preserveViewForStableSeries && ! yRangeManual) yRange = automaticYRange();
            if (seriesVisibilityCallback) seriesVisibilityCallback (stableId, shouldBeVisible);
            rebuildPaintCache();
            repaint();
            return;
        }
}

bool MeasurementResultPlotComponent::isSeriesVisible (int index) const noexcept
{
    return juce::isPositiveAndBelow (index, (int) cachedSeries.size()) && cachedSeries[(size_t) index].source.visible;
}

void MeasurementResultPlotComponent::notifySelection (const juce::String& stableId)
{
    for (auto& item : cachedSeries) item.source.selected = item.source.stableId == stableId;
    if (selectedSeriesCallback) selectedSeriesCallback (stableId);
    // Selection changes stroke styling in paint(), not waveform coordinates.
    repaint();
}

void MeasurementResultPlotComponent::setSelectedSeriesId (juce::String stableId) { notifySelection (stableId); }

void MeasurementResultPlotComponent::setHighlightedSeriesId (juce::String stableId)
{
    for (auto& item : cachedSeries) item.source.highlighted = item.source.stableId == stableId;
    repaint();
}

void MeasurementResultPlotComponent::resetView()
{
    resetViewForCurrentData();
    saveCurrentView();
    rebuildPaintCache();
    repaint();
}

void MeasurementResultPlotComponent::resized()
{
    smoothingSelector.setBounds (std::max (10, getWidth() - 148), 4, 138, 40);
    rebuildPaintCache();
}

void MeasurementResultPlotComponent::rebuildAnalysisData()
{
    const auto gain = std::isfinite (presentationOptions.sharedGainLinear) ? presentationOptions.sharedGainLinear : 1.0;
    for (auto& item : cachedSeries)
    {
        if (item.magnitudeValid)
            continue;
        if (item.source.precomputedMagnitude)
        {
            item.magnitude = *item.source.precomputedMagnitude;
        }
        else if (item.source.window
            && item.source.window->isEnabled()
            && item.source.window->weights.size() == item.source.impulse.size())
        {
            auto windowedImpulse = item.source.impulse;
            for (size_t index = 0; index < windowedImpulse.size(); ++index)
                windowedImpulse[index] *= item.source.window->weights[index];
            item.magnitude = buildMagnitudePreviewSeries (
                windowedImpulse, sampleRate, gain);
        }
        else
        {
            item.magnitude = buildMagnitudePreviewSeries (
                item.source.impulse, sampleRate, gain);
        }
        if (item.source.microphoneCalibration != nullptr
            && item.source.applyMicrophoneFrequencyResponse)
        {
            const auto count = juce::jmin (
                item.magnitude.frequenciesHz.size(),
                item.magnitude.rawValuesDb.size());
            for (size_t index = 0; index < count; ++index)
            {
                item.magnitude.rawValuesDb[index] +=
                    item.source.microphoneCalibration
                        ->effectiveFrequencyCorrectionDbAt (
                            item.magnitude.frequenciesHz[index]);
            }
        }
        item.magnitudeValid = true;
        item.displayMagnitudeValid = false;
        item.smoothedMagnitudeValid = false;
    }
    rebuildDisplayMagnitudeData();
}

void MeasurementResultPlotComponent::rebuildDisplayMagnitudeData()
{
    const auto bounds = frequencyBounds();
    for (auto& item : cachedSeries)
    {
        if (item.displayMagnitudeValid
            && item.displayMagnitudeBounds.getStart() == bounds.getStart()
            && item.displayMagnitudeBounds.getEnd() == bounds.getEnd())
            continue;
        item.displayMagnitude = buildLogarithmicMagnitudeDisplaySeries (
            item.magnitude,
            item.magnitude.rawValuesDb,
            bounds.getStart(),
            bounds.getEnd(),
            maximumCachedMagnitudeDisplayPoints);
        item.displayMagnitudeBounds = bounds;
        item.displayMagnitudeValid = true;
        item.smoothedMagnitudeValid = false;
    }
    rebuildSmoothedMagnitudeData();
}

void MeasurementResultPlotComponent::rebuildSmoothedMagnitudeData()
{
    for (auto& item : cachedSeries)
    {
        if (item.smoothedMagnitudeValid
            && item.smoothedMagnitudeMode == smoothing)
            continue;
        if (item.source.bypassMagnitudeSmoothing)
            item.smoothedMagnitude = item.displayMagnitude.rawValuesDb;
        else
        {
            const auto minimumFrequency =
                item.source.window
                    && item.source.window->minimumValidFrequencyHz > 0.0
                ? item.source.window->minimumValidFrequencyHz
                : frequencyBounds().getStart();
            item.smoothedMagnitude = smoothMagnitudePreviewSeries (
                item.displayMagnitude, smoothing, minimumFrequency);
        }
        item.smoothedMagnitudeMode = smoothing;
        item.smoothedMagnitudeValid = true;
    }
}

juce::Rectangle<int> MeasurementResultPlotComponent::getPlotArea() const
{
    auto area = getLocalBounds().reduced (10);
    area.removeFromTop (20);
    area.removeFromTop (getLegendRows() * 18 + 4);
    return { area.getX() + leftGutter, area.getY() + topInset,
             juce::jmax (20, area.getWidth() - leftGutter - rightInset),
             juce::jmax (20, area.getHeight() - topInset - bottomGutter) };
}

int MeasurementResultPlotComponent::getLegendColumns() const noexcept { return juce::jmax (1, juce::jmax (1, getWidth() - 20) / 120); }
int MeasurementResultPlotComponent::getLegendRows() const noexcept { return cachedSeries.empty() ? 0 : ((int) cachedSeries.size() + getLegendColumns() - 1) / getLegendColumns(); }
juce::Rectangle<int> MeasurementResultPlotComponent::getYAxisArea() const { return { plotArea.getX() - leftGutter, plotArea.getY(), leftGutter, plotArea.getHeight() }; }
juce::Rectangle<int> MeasurementResultPlotComponent::getXAxisArea() const { return { plotArea.getX(), plotArea.getBottom(), plotArea.getWidth(), bottomGutter }; }

bool MeasurementResultPlotComponent::hasVisibleData() const noexcept
{
    for (const auto& item : cachedSeries)
        if (item.source.visible && (mode == Mode::magnitude ? ! item.smoothedMagnitude.empty()
                                                            : sampleRate > 0.0 && ! item.source.impulse.empty()))
            return true;
    return false;
}

juce::Range<double> MeasurementResultPlotComponent::frequencyBounds() const
{
    const auto requestedStart = std::isfinite (presentationOptions.requestedFrequencyRangeHz.getStart())
        ? std::max (1.0, presentationOptions.requestedFrequencyRangeHz.getStart()) : 10.0;
    const auto nyquist = std::max (requestedStart * 1.001, sampleRate * 0.5);
    const auto requestedEnd = presentationOptions.requestedFrequencyRangeHz.getEnd() > requestedStart
        ? presentationOptions.requestedFrequencyRangeHz.getEnd() : nyquist;
    return { requestedStart, std::max (requestedStart * 1.001, std::min (requestedEnd, nyquist)) };
}

juce::Range<double> MeasurementResultPlotComponent::impulseBounds() const
{
    auto low = std::numeric_limits<double>::infinity();
    auto high = -std::numeric_limits<double>::infinity();
    for (const auto& item : cachedSeries)
        if (item.source.visible && ! item.source.impulse.empty())
        {
            low = std::min (low, impulseTimeMs (item, 0));
            high = std::max (high, impulseTimeMs (item, (int) item.source.impulse.size()));
        }
    if (impulseTimingAlignment.commonReferenceAvailable)
    {
        low = std::min (low, 0.0);
        high = std::max (high, 0.0);
    }
    return std::isfinite (low) && high > low ? juce::Range<double> (low, high) : juce::Range<double> (0.0, 1.0);
}

void MeasurementResultPlotComponent::setMagnitudeAutomaticRangeLimits (juce::Range<double> range)
{
    if (magnitudeAutomaticRangeLimits == range) return;
    magnitudeAutomaticRangeLimits = range;
    if (mode == Mode::magnitude && ! yRangeManual)
    {
        yRange = automaticYRange();
        rebuildPaintCache();
        repaint();
    }
}

juce::Range<double> MeasurementResultPlotComponent::automaticYRange() const
{
    auto low = std::numeric_limits<double>::infinity();
    auto high = -std::numeric_limits<double>::infinity();
    for (const auto& item : cachedSeries)
    {
        if (! item.source.visible) continue;
        if (mode == Mode::magnitude)
        {
            for (size_t i = 0; i < item.smoothedMagnitude.size()
                               && i < item.displayMagnitude.frequenciesHz.size(); ++i)
                if (item.displayMagnitude.frequenciesHz[i] >= xRange.getStart()
                    && item.displayMagnitude.frequenciesHz[i] <= xRange.getEnd()
                    && std::isfinite (item.smoothedMagnitude[i]))
                { const auto value = item.smoothedMagnitude[i] + item.source.outputGainDb;
                  low = std::min (low, value); high = std::max (high, value); }
        }
        else
        {
            const auto outputGain = juce::Decibels::decibelsToGain (item.source.outputGainDb);
            const auto startSample = impulseSampleAtMs (item, xRange.getStart());
            const auto endSample = juce::jmax (startSample, impulseSampleAtMs (item, xRange.getEnd()));
            const auto usableEndSample = juce::jmin (
                (int) item.source.impulse.size(),
                juce::jmax (startSample + 1, endSample));
            for (auto sample = startSample; sample < usableEndSample; ++sample)
            {
                const auto value = item.source.impulse[(size_t) sample]
                    * outputGain;
                if (std::isfinite (value))
                {
                    low = std::min (low, (double) value);
                    high = std::max (high, (double) value);
                }
            }
        }
    }
    if (! std::isfinite (low) || ! std::isfinite (high)) return mode == Mode::magnitude ? juce::Range<double> (-60.0, 12.0) : juce::Range<double> (-1.0, 1.0);
    if (mode == Mode::impulse)
    {
        const auto peak = std::max (std::abs (low), std::abs (high));
        if (peak <= 1.0e-20) return { -1.0, 1.0 };
        return { -peak * 1.15, peak * 1.15 };
    }
    const auto span = std::max (6.0, high - low);
    const juce::Range<double> fitted { low - span / 6.0, high + span / 6.0 };
    if (! magnitudeAutomaticRangeLimits.isEmpty())
    {
        const auto limited = fitted.getIntersectionWith (magnitudeAutomaticRangeLimits);
        return limited.isEmpty() ? magnitudeAutomaticRangeLimits : limited;
    }
    return fitted;
}

void MeasurementResultPlotComponent::resetViewForCurrentData()
{
    yRangeManual = false;
    if (mode == Mode::magnitude)
    {
        const auto bounds = frequencyBounds();
        const auto requested = presentationOptions.displayFrequencyRangeHz;
        xRange = requested.getLength() > 0.0 ? juce::Range<double> (std::max (bounds.getStart(), requested.getStart()), std::min (bounds.getEnd(), requested.getEnd())) : bounds;
        if (xRange.getLength() <= 0.0) xRange = bounds;
    }
    else
    {
        const auto bounds = impulseBounds();
        std::optional<juce::Range<double>> focusRange;
        const auto transformedFocusFor = [this] (
                                             const CachedSeries& item)
            -> std::optional<juce::Range<double>>
        {
            if (! item.source.visible || item.source.impulse.empty())
                return std::nullopt;
            ImpulsePreviewFocusRequest request;
            request.responseSampleCount =
                (int) item.source.impulse.size();
            request.sampleRate = sampleRate;
            request.directPeakSample = item.source.directPeakSample;
            if (item.source.window && item.source.window->isEnabled())
            {
                request.explicitLeftBoundarySample =
                    item.source.window->leftBoundarySample;
                request.explicitRightBoundarySample =
                    item.source.window->rightBoundarySample;
            }
            const auto rawFocus =
                calculateImpulsePreviewFocusRange (request);
            const auto transformed = juce::Range<double> {
                impulseTimeMs (
                    item,
                    (int) std::floor (
                        rawFocus.getStart() * sampleRate / 1000.0)),
                impulseTimeMs (
                    item,
                    (int) std::ceil (
                        rawFocus.getEnd() * sampleRate / 1000.0))
            };
            return transformed.getLength() > 0.0
                ? std::optional<juce::Range<double>> (transformed)
                : std::nullopt;
        };
        const auto index = preferredVisibleSeriesIndex();
        if (index >= 0)
        {
            focusRange = transformedFocusFor (
                cachedSeries[(size_t) index]);
        }
        else
        {
            for (const auto& item : cachedSeries)
                if (const auto itemRange = transformedFocusFor (item))
                    focusRange = focusRange
                        ? std::optional<juce::Range<double>> (
                              focusRange->getUnionWith (*itemRange))
                        : itemRange;
        }

        xRange = focusRange.value_or (bounds);
        if (impulseTimingAlignment.commonReferenceAvailable)
        {
            xRange = {
                std::min (xRange.getStart(), 0.0),
                std::max (xRange.getEnd(), 0.0)
            };
            const auto padding =
                juce::jmax (0.25, xRange.getLength() * 0.04);
            if (xRange.getStart() >= 0.0)
                xRange = { -padding, xRange.getEnd() };
            else if (xRange.getEnd() <= 0.0)
                xRange = { xRange.getStart(), padding };
        }
        xRange = { std::max (bounds.getStart(), xRange.getStart()), std::min (bounds.getEnd(), xRange.getEnd()) };
        if (xRange.getLength() <= 0.0) xRange = { 0.0, 1.0 };
    }
    yRange = automaticYRange();
}

int MeasurementResultPlotComponent::preferredVisibleSeriesIndex() const noexcept
{
    const auto find = [this] (auto predicate)
    {
        for (size_t index = 0; index < cachedSeries.size(); ++index)
            if (cachedSeries[index].source.visible && predicate (cachedSeries[index].source))
                return (int) index;
        return -1;
    };
    if (const auto selected = find ([] (const auto& source) { return source.selected; }); selected >= 0) return selected;
    if (const auto highlighted = find ([] (const auto& source) { return source.highlighted; }); highlighted >= 0) return highlighted;
    return -1;
}

double MeasurementResultPlotComponent::impulseTimeMs (const CachedSeries& item, int sample) const noexcept
{
    const auto irStart = impulseOriginSample (item.source);
    const auto timing = item.source.hardwareOutput
        ? item.source.acousticTiming : measurements::AcousticTimingMetadata {};
    return mapImpulsePreviewSampleToMs (sample, irStart, sampleRate, impulseTimingAlignment, timing);
}

int MeasurementResultPlotComponent::impulseSampleAtMs (const CachedSeries& item, double timeMs) const noexcept
{
    const auto timing = item.source.hardwareOutput
        ? item.source.acousticTiming : measurements::AcousticTimingMetadata {};
    return mapImpulsePreviewMsToSample (
        timeMs,
        impulseOriginSample (item.source),
        (int) item.source.impulse.size(),
        sampleRate,
        impulseTimingAlignment,
        timing);
}

void MeasurementResultPlotComponent::saveCurrentView()
{
    auto& view = mode == Mode::magnitude ? magnitudeView : impulseView;
    view = { xRange, yRange, yRangeManual, true };
}

void MeasurementResultPlotComponent::restoreOrResetViewForCurrentMode()
{
    const auto& view = mode == Mode::magnitude ? magnitudeView : impulseView;
    if (view.valid)
    {
        xRange = view.x;
        yRange = view.y;
        yRangeManual = view.yManual;
    }
    else
        resetViewForCurrentData();
}

double MeasurementResultPlotComponent::xFromPosition (float x) const noexcept
{
    const auto normalized = juce::jlimit (0.0, 1.0, ((double) x - plotArea.getX()) / juce::jmax (1, plotArea.getWidth()));
    if (mode == Mode::magnitude) return std::pow (10.0, std::log10 (xRange.getStart()) + normalized * (std::log10 (xRange.getEnd()) - std::log10 (xRange.getStart())));
    return xRange.getStart() + normalized * xRange.getLength();
}

float MeasurementResultPlotComponent::xPositionForFrequency (
    double frequencyHz) const noexcept
{
    if (frequencyHz <= 0.0 || xRange.getStart() <= 0.0
        || xRange.getEnd() <= xRange.getStart())
        return std::numeric_limits<float>::quiet_NaN();
    const auto normalized =
        (std::log10 (frequencyHz) - std::log10 (xRange.getStart()))
        / (std::log10 (xRange.getEnd()) - std::log10 (xRange.getStart()));
    return juce::jmap ((float) normalized,
                       (float) plotArea.getX(),
                       (float) plotArea.getRight());
}

float MeasurementResultPlotComponent::yPositionForMagnitude (
    double valueDb) const noexcept
{
    if (yRange.getLength() <= 0.0)
        return std::numeric_limits<float>::quiet_NaN();
    return juce::jmap ((float) valueDb,
                       (float) yRange.getStart(),
                       (float) yRange.getEnd(),
                       (float) plotArea.getBottom(),
                       (float) plotArea.getY());
}

double MeasurementResultPlotComponent::magnitudeFromPosition (
    float y) const noexcept
{
    const auto normalized =
        juce::jlimit (0.0, 1.0,
                      ((double) plotArea.getBottom() - y)
                          / juce::jmax (1, plotArea.getHeight()));
    return yRange.getStart() + normalized * yRange.getLength();
}

int MeasurementResultPlotComponent::magnitudeHandleAt (
    juce::Point<int> position) const noexcept
{
    if (mode != Mode::magnitude || ! plotArea.contains (position))
        return -1;
    for (auto index = (int) magnitudeEditHandles.size() - 1;
         index >= 0; --index)
    {
        const auto& handle = magnitudeEditHandles[(size_t) index];
        const auto x = xPositionForFrequency (handle.frequencyHz);
        if (handle.horizontalLine && handle.valueDb)
        {
            if (std::abs (yPositionForMagnitude (*handle.valueDb) - position.y) <= 7.0f)
                return index;
            continue;
        }
        if (! std::isfinite (x) || std::abs (x - position.x) > 7.0f)
            continue;
        if (! handle.valueDb.has_value())
            return index;
        const auto y = yPositionForMagnitude (*handle.valueDb);
        if (std::isfinite (y) && std::abs (y - position.y) <= 7.0f)
            return index;
    }
    return -1;
}

void MeasurementResultPlotComponent::rebuildPaintCache (int onlySeries)
{
    ++geometryBuildRevision;
    plotArea = getPlotArea();
    yAxisTicks = makeLinear125Ticks (yRange.getStart(), yRange.getEnd(),
                                   juce::jlimit (2.0, 12.0, plotArea.getHeight() / 64.0));
    // Keep yAxisTicks as the existing quantitative/inverse-editor contract.
    // The shared frame uses the same accepted measurement 1-2-5 policy;
    // coordinate transforms below and gesture inverses remain unchanged.
    plotFrame.set (plotArea.toFloat(), xRange, yRange,
        mode == Mode::magnitude ? ui::ResponsePlotFrame::XScale::frequency : ui::ResponsePlotFrame::XScale::linear,
        ui::ResponsePlotFrame::TickPolicy::measurement125);
    if (onlySeries < 0)
    {
        cachedPaths.assign (cachedSeries.size(), {});
        cachedWindowPaths.assign (cachedSeries.size(), {});
    }
    else if (cachedPaths.size() != cachedSeries.size() || cachedWindowPaths.size() != cachedSeries.size())
    { rebuildPaintCache(); return; }
    if (plotArea.isEmpty() || ! hasVisibleData()) return;
    for (size_t itemIndex = 0; itemIndex < cachedSeries.size(); ++itemIndex)
    {
        if (onlySeries >= 0 && itemIndex != (size_t) onlySeries) continue;
        cachedPaths[itemIndex].clear(); cachedWindowPaths[itemIndex].clear();
        const auto& item = cachedSeries[itemIndex]; if (! item.source.visible) continue;
        auto& path = cachedPaths[itemIndex]; bool started = false;
        const auto outputGain = juce::Decibels::decibelsToGain (item.source.outputGainDb);
        const auto addPoint = [&] (double xValue, double yValue)
        {
            yValue = mode == Mode::magnitude ? yValue + item.source.outputGainDb : yValue * outputGain;
            if (! std::isfinite (xValue) || ! std::isfinite (yValue) || xValue < xRange.getStart() || xValue > xRange.getEnd()) return;
            const auto normalizedX = mode == Mode::magnitude ? (std::log10 (xValue) - std::log10 (xRange.getStart())) / (std::log10 (xRange.getEnd()) - std::log10 (xRange.getStart())) : (xValue - xRange.getStart()) / xRange.getLength();
            const auto px = juce::jmap ((float) normalizedX, (float) plotArea.getX(), (float) plotArea.getRight());
            const auto py = juce::jmap ((float) yValue, (float) yRange.getStart(), (float) yRange.getEnd(), (float) plotArea.getBottom(), (float) plotArea.getY());
            if (! std::isfinite (normalizedX) || ! std::isfinite (px) || ! std::isfinite (py)) return;
            if (! started) { path.startNewSubPath (px, py); started = true; } else path.lineTo (px, py);
        };
        if (mode == Mode::magnitude)
        {
            const auto display = buildLogarithmicMagnitudeDisplaySeries (
                item.displayMagnitude,
                item.smoothedMagnitude,
                xRange.getStart(),
                xRange.getEnd(),
                juce::jmax (64, plotArea.getWidth() * 2));
            for (size_t i = 0; i < display.rawValuesDb.size(); ++i)
                addPoint (display.frequenciesHz[i], display.rawValuesDb[i]);
        }
        else
        {
            const auto startSample = impulseSampleAtMs (item, xRange.getStart());
            const auto endSample = juce::jmax (startSample, impulseSampleAtMs (item, xRange.getEnd()));
            const auto usableEndSample = juce::jmin (
                (int) item.source.impulse.size(),
                juce::jmax (startSample + 1, endSample));
            const auto waveform = buildWaveformPreviewSeriesForRange (
                item.source.impulse,
                startSample,
                usableEndSample,
                juce::jmax (64, plotArea.getWidth()));
            for (size_t i = 0; i < waveform.minimumValues.size(); ++i)
            {
                const auto timeMs = impulseTimeMs (item, (int) std::floor ((double) startSample
                    + ((double) i + 0.5) * (double) (usableEndSample - startSample)
                        / (double) waveform.minimumValues.size()));
                addPoint (timeMs, waveform.minimumValues[i]);
                addPoint (timeMs, waveform.maximumValues[i]);
            }
        }

        if (mode == Mode::impulse
            && item.source.window
            && item.source.window->isEnabled()
            && sampleRate > 0.0)
        {
            auto& envelope = cachedWindowPaths[itemIndex];
            auto envelopeStarted = false;
            const auto firstSample = juce::jlimit (
                0,
                (int) item.source.window->weights.size(),
                impulseSampleAtMs (item, xRange.getStart()));
            const auto lastSample = juce::jlimit (
                firstSample,
                (int) item.source.window->weights.size(),
                impulseSampleAtMs (item, xRange.getEnd()));
            const auto sampleStep = juce::jmax (
                1,
                (lastSample - firstSample) / juce::jmax (1, plotArea.getWidth()));
            for (auto sample = firstSample; sample < lastSample; sample += sampleStep)
            {
                const auto ms = impulseTimeMs (item, sample);
                const auto x = (float) (plotArea.getX()
                    + (ms - xRange.getStart()) / xRange.getLength() * plotArea.getWidth());
                const auto y = juce::jmap (
                    item.source.window->weights[(size_t) sample],
                    (float) yRange.getStart(),
                    (float) yRange.getEnd(),
                    (float) plotArea.getBottom(),
                    (float) plotArea.getY());
                if (! std::isfinite (x) || ! std::isfinite (y))
                    continue;
                if (! envelopeStarted)
                {
                    envelope.startNewSubPath (x, y);
                    envelopeStarted = true;
                }
                else
                {
                    envelope.lineTo (x, y);
                }
            }
        }
    }
}

void MeasurementResultPlotComponent::paint (juce::Graphics& g)
{
    ui::paintCard (g, getLocalBounds(), 14.0f);
    auto header = getLocalBounds().reduced (10).removeFromTop (18);
    g.setColour (ui::textColour()); g.setFont (juce::FontOptions (16.0f, juce::Font::bold));
    const auto headerText = mode == Mode::magnitude
        ? juce::String::fromUTF8 ("측정 주파수 응답")
        : juce::String::fromUTF8 ("측정 임펄스 응답");
    xtc::ui::drawText (g, headerText, smoothingSelector.isVisible() ? header.withTrimmedRight (138) : header, juce::Justification::left, false);
    auto legend = header.translated (0, 22); const auto legendColumns = getLegendColumns();
    for (size_t legendIndex = 0; legendIndex < cachedSeries.size(); ++legendIndex)
    {
        const auto column = (int) legendIndex % legendColumns, row = (int) legendIndex / legendColumns;
        const auto bounds = juce::Rectangle<int> (legend.getX() + column * 120, legend.getY() + row * 18, 116, 18);
        const auto& item = cachedSeries[legendIndex].source;
        g.setColour (item.visible ? item.colour : ui::textColour().withAlpha (0.28f)); g.fillEllipse ((float) bounds.getX(), (float) bounds.getY() + 5.0f, 8.0f, 8.0f);
        g.setColour (ui::textColour()); g.setFont (juce::FontOptions (15.f, (item.selected || item.highlighted) ? juce::Font::bold : juce::Font::plain));
        xtc::ui::drawFittedText (g, item.name, bounds.withTrimmedLeft (12), juce::Justification::left, 1);
    }
    if (! hasVisibleData())
    {
        if (mode == Mode::magnitude)
        {
            ui::ResponsePlotFrame empty;
            empty.set (plotArea.toFloat(), { 20., 20000. }, { -24., 24. },
                       ui::ResponsePlotFrame::XScale::frequency, ui::ResponsePlotFrame::TickPolicy::measurement125);
            empty.drawGrid (g);
            empty.drawLabels (g);
        }
        auto message = plotArea.withSizeKeepingCentre (juce::jmin (216, plotArea.getWidth()), 34);
        g.setColour (ui::cardColour());
        g.fillRoundedRectangle (message.toFloat(), 6.f);
        g.setColour (ui::mutedTextColour());
        g.setFont (juce::FontOptions (ui::bodyFontSize));
        xtc::ui::drawFittedText (g, juce::String::fromUTF8 ("표시할 측정 데이터 없음"), message, juce::Justification::centred, 1);
        return;
    }
    plotFrame.drawGrid (g);
    {
    ui::ScopedPlotClip plotClip (g, plotArea);
        if(mode==Mode::magnitude && supportBoundary>0.)
        {
            const int x=juce::roundToInt(xPositionForFrequency(supportBoundary));
            if(x>plotArea.getX() && x<plotArea.getRight())
            {
                g.setColour(ui::signalColour().withAlpha(.08f));
                g.fillRect(plotArea.withRight(x));
                g.setColour(ui::signalColour());g.drawVerticalLine(x,float(plotArea.getY()),float(plotArea.getBottom()));
                g.setFont(15.f);
                g.drawText("Fsiso "+juce::String(supportBoundary,0)+" Hz",x+6,plotArea.getY()+2,118,22,juce::Justification::centredLeft);
            }
        }
        if (mode == Mode::magnitude && ! magnitudeCorrectionRange.isEmpty())
    {
        const auto left = juce::jlimit (plotArea.getX(), plotArea.getRight(),
            juce::roundToInt (xPositionForFrequency (magnitudeCorrectionRange.getStart())));
        const auto right = juce::jlimit (plotArea.getX(), plotArea.getRight(),
            juce::roundToInt (xPositionForFrequency (magnitudeCorrectionRange.getEnd())));
        g.setColour (juce::Colour (0xff59616c).withAlpha (0.13f));
        g.fillRect (plotArea.withRight (left));
        g.fillRect (plotArea.withLeft (right));
    }
    for (size_t i = 0; i < cachedPaths.size(); ++i)
    {
        const auto& item = cachedSeries[i].source; if (! item.visible) continue;
        const auto emphasised = item.selected || item.highlighted;
        const auto seriesColour =
            presentationOptions.dimUnselectedSeries && ! emphasised
                ? item.colour.withAlpha (0.32f)
                : item.colour;
        const auto stroke = juce::PathStrokeType (emphasised ? 3.45f : 1.6f);
        if (mode == Mode::magnitude && item.window && item.window->minimumValidFrequencyHz > xRange.getStart())
        {
            const auto valid = std::min (item.window->minimumValidFrequencyHz, xRange.getEnd());
            const auto x = (int) (plotArea.getX() + (std::log10 (valid) - std::log10 (xRange.getStart())) / (std::log10 (xRange.getEnd()) - std::log10 (xRange.getStart())) * plotArea.getWidth());
            g.saveState(); g.reduceClipRegion (plotArea.withRight (x)); g.setColour (seriesColour.withMultipliedAlpha (0.8f));
            juce::Path dashed; const float dashes[] { 4.0f, 3.0f }; stroke.createDashedStroke (dashed, cachedPaths[i], dashes, 2); g.fillPath (dashed); g.restoreState();
            g.saveState(); g.reduceClipRegion (plotArea.withX (x)); g.setColour (seriesColour); g.strokePath (cachedPaths[i], stroke); g.restoreState();
        }
        else { g.setColour (seriesColour); g.strokePath (cachedPaths[i], stroke); }
        if (mode == Mode::impulse && item.window && item.window->isEnabled() && sampleRate > 0.0)
        {
            const auto drawBoundary = [&] (int sample, juce::Colour colour)
            { const auto ms = impulseTimeMs (cachedSeries[i], sample); if (ms >= xRange.getStart() && ms <= xRange.getEnd()) { const auto x = (int) (plotArea.getX() + (ms - xRange.getStart()) / xRange.getLength() * plotArea.getWidth()); g.setColour (colour); g.drawVerticalLine (x, (float) plotArea.getY(), (float) plotArea.getBottom()); } };
            drawBoundary (item.window->leftBoundarySample, item.colour.withAlpha (0.35f)); drawBoundary (item.window->referenceSample, item.colour.withAlpha (0.65f)); drawBoundary (item.window->rightBoundarySample, item.colour.withAlpha (0.35f));
            g.setColour (item.colour.withAlpha (0.45f));
            g.strokePath (cachedWindowPaths[i], juce::PathStrokeType (1.0f));
        }
    }
    if (mode == Mode::magnitude)
        for (const auto& handle : magnitudeEditHandles)
        {
            const auto x = xPositionForFrequency (handle.frequencyHz);
            if (! handle.horizontalLine && (! std::isfinite (x)
                || x < plotArea.getX() || x > plotArea.getRight()))
                continue;
            g.setColour (handle.colour.withAlpha (0.8f));
            if (handle.valueDb.has_value())
            {
                const auto y = yPositionForMagnitude (*handle.valueDb);
                if (! std::isfinite (y)
                    || y < plotArea.getY() || y > plotArea.getBottom())
                    continue;
                if (handle.horizontalLine)
                {
                    g.drawHorizontalLine ((int) std::lround (y), (float) plotArea.getX(), (float) plotArea.getRight());
                    xtc::ui::drawText (g, handle.label, plotArea.withY ((int) y - 18).withHeight (16).reduced (8, 0), juce::Justification::right);
                    continue;
                }
                g.fillEllipse (x - 5.0f, y - 5.0f, 10.0f, 10.0f);
                g.setColour (ui::cardColour());
                g.drawEllipse (x - 5.0f, y - 5.0f, 10.0f, 10.0f, 1.0f);
            }
            else
            {
                const float dashes[] { 5.0f, 3.0f };
                juce::Path line;
                line.startNewSubPath (x, (float) plotArea.getY());
                line.lineTo (x, (float) plotArea.getBottom());
                juce::Path dashed;
                juce::PathStrokeType (1.4f).createDashedStroke (
                    dashed, line, dashes, 2);
                g.fillPath (dashed);
                if (handle.label.isNotEmpty())
                    xtc::ui::drawFittedText (g,
                        handle.label,
                        juce::Rectangle<int> (juce::jlimit(plotArea.getX(),std::max(plotArea.getX(),plotArea.getRight()-64),(int)x-32),
                                              plotArea.getY() + 2,
                                              64,
                                              22),
                        juce::Justification::centred,
                        1);
            }
        }
    }
    plotFrame.drawLabels (g);
    g.setFont (juce::FontOptions (15.f));
    xtc::ui::drawText (g, mode == Mode::magnitude ? "dB" : "linear",
        getYAxisArea().withY (plotArea.getY() - topInset).withHeight (16), juce::Justification::left);
    xtc::ui::drawText (g, mode == Mode::magnitude ? "Hz" : "ms",
        getXAxisArea().withTrimmedTop (20).withHeight (16), juce::Justification::right);
    const auto& timingWarning = impulseTimingAlignment.warning.isNotEmpty()
        ? impulseTimingAlignment.warning : impulseOriginWarning;
    if (mode == Mode::impulse && timingWarning.isNotEmpty())
    {
        g.setColour (ui::textColour().withAlpha (0.75f));
        xtc::ui::drawText (g, timingWarning, header.withTrimmedLeft (160), juce::Justification::right, false);
    }
}

void MeasurementResultPlotComponent::panX (double delta)
{
    const auto bounds = mode == Mode::magnitude ? frequencyBounds() : impulseBounds();
    if (mode == Mode::magnitude)
    {
        const auto start = std::log10 (bounds.getStart()), end = std::log10 (bounds.getEnd()); const auto length = juce::jlimit (1.0e-6, end - start, std::log10 (xRange.getEnd()) - std::log10 (xRange.getStart()));
        const auto low = juce::jlimit (start, end - length, std::log10 (xRange.getStart()) + delta * length); xRange = { std::pow (10.0, low), std::pow (10.0, low + length) };
    }
    else { const auto length = juce::jlimit (1.0e-9, bounds.getLength(), xRange.getLength()); const auto low = juce::jlimit (bounds.getStart(), bounds.getEnd() - length, xRange.getStart() + delta * length); xRange = { low, low + length }; }
}

void MeasurementResultPlotComponent::mouseWheelMove (const juce::MouseEvent& event, const juce::MouseWheelDetails& wheel)
{
    if (! hasVisibleData()) return;
    if (getYAxisArea().contains (event.getPosition())) { const auto anchor = juce::jmap ((double) event.getPosition().y, (double) plotArea.getBottom(), (double) plotArea.getY(), yRange.getStart(), yRange.getEnd()); const auto factor = juce::jlimit (0.35, 2.5, std::exp (-wheel.deltaY * 0.8)); yRange = { anchor - (anchor - yRange.getStart()) * factor, anchor + (yRange.getEnd() - anchor) * factor }; yRangeManual = true; }
    else if (getXAxisArea().contains (event.getPosition())) { const auto anchor = xFromPosition ((float) event.getPosition().x); const auto factor = juce::jlimit (0.35, 2.5, std::exp (-wheel.deltaY * 0.8)); if (mode == Mode::magnitude) xRange = { std::pow (10.0, std::log10 (anchor) - (std::log10 (anchor) - std::log10 (xRange.getStart())) * factor), std::pow (10.0, std::log10 (anchor) + (std::log10 (xRange.getEnd()) - std::log10 (anchor)) * factor) }; else xRange = { anchor - (anchor - xRange.getStart()) * factor, anchor + (xRange.getEnd() - anchor) * factor }; panX (0.0); }
    else if (plotArea.contains (event.getPosition())) { if (event.mods.isShiftDown()) panX (-wheel.deltaY * 0.12); else { const auto shift = -wheel.deltaY * yRange.getLength() * 0.14; yRange = { yRange.getStart() + shift, yRange.getEnd() + shift }; yRangeManual = true; } }
    if (mode == Mode::impulse && ! yRangeManual) yRange = automaticYRange();
    rebuildPaintCache(); repaint();
}

void MeasurementResultPlotComponent::mouseDown (const juce::MouseEvent& event)
{
    activeMagnitudeHandle.clear();
    magnitudeHandleDragged = false;
    pendingMagnitudePointCreation = false;
    if (! event.mods.isShiftDown())
        if (const auto handle = magnitudeHandleAt (event.getPosition());
            handle >= 0)
        {
            activeMagnitudeHandle =
                magnitudeEditHandles[(size_t) handle].stableId;
            return;
        }

    const auto legendY = getLocalBounds().reduced (10).getY() + 22;
    if (event.getPosition().y >= legendY && event.getPosition().y < legendY + getLegendRows() * 18)
    {
        const auto column = (event.getPosition().x - getLocalBounds().reduced (10).getX()) / 120, row = (event.getPosition().y - legendY) / 18, index = row * getLegendColumns() + column;
        if (juce::isPositiveAndBelow (index, (int) cachedSeries.size()))
            event.mods.isCommandDown() ? notifySelection (cachedSeries[(size_t) index].source.stableId) : setSeriesVisible (index, ! cachedSeries[(size_t) index].source.visible);
        return;
    }
    if (plotArea.contains (event.getPosition()) && event.mods.isShiftDown()) { dragStart = event.getPosition(); dragStartXRange = xRange; }
    else if (mode == Mode::magnitude && hasVisibleData()
             && plotArea.contains (event.getPosition())
             && event.mods.isLeftButtonDown() && ! event.mods.isAnyModifierKeyDown()
             && event.getNumberOfClicks() == 1 && magnitudePointCreationCallback)
        pendingMagnitudePointCreation = true;
}

void MeasurementResultPlotComponent::mouseDrag (const juce::MouseEvent& event)
{
    if (activeMagnitudeHandle.isNotEmpty())
    {
        const auto found = std::find_if (
            magnitudeEditHandles.begin(), magnitudeEditHandles.end(),
            [this] (const auto& handle)
            {
                return handle.stableId == activeMagnitudeHandle;
            });
        if (found == magnitudeEditHandles.end())
            return;
        const auto clamped = juce::Point<int> {
            juce::jlimit (plotArea.getX(), plotArea.getRight(),
                          event.getPosition().x),
            juce::jlimit (plotArea.getY(), plotArea.getBottom(),
                          event.getPosition().y)
        };
        if (! found->horizontalLine)
            found->frequencyHz = xFromPosition ((float) clamped.x);
        if (found->valueDb.has_value())
            found->valueDb = magnitudeFromPosition ((float) clamped.y);
        magnitudeHandleDragged = true;
        // A preview may replace the handles too; copy before either callback.
        const auto handle = *found;
        if (magnitudeHandlePreviewCallback)
            magnitudeHandlePreviewCallback (handle.stableId, handle.frequencyHz, handle.valueDb);
        if (magnitudeHandleDragCallback && ! magnitudeHandleCommitOnRelease)
        {
            magnitudeHandleDragCallback (
                handle.stableId, handle.frequencyHz, handle.valueDb);
        }
        repaint();
        return;
    }
    if (! event.mods.isShiftDown() || dragStartXRange.isEmpty() || ! plotArea.contains (event.getPosition())) return;
    xRange = dragStartXRange; panX (-(double) (event.getPosition().x - dragStart.x) / juce::jmax (1, plotArea.getWidth()));
    if (mode == Mode::impulse && ! yRangeManual) yRange = automaticYRange();
    rebuildPaintCache(); repaint();
}

void MeasurementResultPlotComponent::mouseUp (const juce::MouseEvent& event)
{
    const auto active = activeMagnitudeHandle;
    activeMagnitudeHandle.clear();
    if (magnitudeHandleCommitOnRelease && magnitudeHandleDragged
        && magnitudeHandleDragCallback && active.isNotEmpty())
    {
        const auto found = std::find_if (magnitudeEditHandles.begin(), magnitudeEditHandles.end(),
                                        [&active] (const auto& handle) { return handle.stableId == active; });
        if (found != magnitudeEditHandles.end())
        {
            const auto handle = *found;
            magnitudeHandleDragCallback (handle.stableId, handle.frequencyHz, handle.valueDb);
        }
    }
    magnitudeHandleDragged = false;
    const auto create = pendingMagnitudePointCreation;
    pendingMagnitudePointCreation = false;
    if (create && ! event.mouseWasDraggedSinceMouseDown()
        && plotArea.contains (event.getPosition()) && magnitudePointCreationCallback)
        magnitudePointCreationCallback (xFromPosition (event.position.x),
                                        magnitudeFromPosition (event.position.y));
}

void MeasurementResultPlotComponent::mouseDoubleClick (const juce::MouseEvent& event)
{
    if (magnitudePointCreationCallback && plotArea.contains (event.getPosition())) return;
    if (plotArea.contains (event.getPosition()) || getYAxisArea().contains (event.getPosition()) || getXAxisArea().contains (event.getPosition())) resetView();
}
} // namespace xtc::measurement_ui
