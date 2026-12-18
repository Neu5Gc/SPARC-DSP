#include "AnalysisComponent.h"
#include "AnalysisRefreshPolicy.h"
#include "AnalysisPlotPresentation.h"
#include "PlotNavigation.h"

#include "Brir/BrirConditioning.h"
#include "UiTheme.h"
#include "UxLabKorean.h"
#include "Xtc/Evaluation/AnalysisDisplayPolicy.h"
#include "Xtc/XtcModeIds.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <limits>
#include <map>

namespace xtc
{
namespace
{
// Display aliases only: plot titles and series names remain stable model identifiers.
juce::String analysisDisplayText (const juce::String& value)
{
    if (value == "Original response") return juce::String::fromUTF8("원본 응답");
    if (value == "Estimate response") return juce::String::fromUTF8("예상 응답");
    if (value == "Ipsilateral Response Error") return juce::String::fromUTF8("동측 귀 응답 오차");
    if (value == "Cross/Direct Ratio") return juce::String::fromUTF8("누화 / 직접음 비율");
    if (value == "Maximum Coloration") return juce::String::fromUTF8("최대 음색 변화");
    if (value == "Filter Gain") return juce::String::fromUTF8("필터 게인");
    if (value == "Generator Regularization") return juce::String::fromUTF8("생성기 정규화");
    if (value == "Static Solver Regularization") return juce::String::fromUTF8("고정 솔버 정규화");
    if (value == "Raw Filter H") return juce::String::fromUTF8("필터 원본 H");
    if (value == "Speaker Row Diagnostics") return juce::String::fromUTF8("스피커별 출력 진단");
    if (value == "Installed FIR impulse") return juce::String::fromUTF8("적용된 FIR 임펄스");
    if (value == "Installed FIR RMS envelope") return juce::String::fromUTF8("적용된 FIR RMS 포락선");
    if (value == "In-phase S_i,L") return juce::String::fromUTF8("동상 S_i,L");
    if (value == "Out-of-phase S_o,L") return juce::String::fromUTF8("역상 S_o,L");
    if (value == "In-phase S_i,R") return juce::String::fromUTF8("동상 S_i,R");
    if (value == "Out-of-phase S_o,R") return juce::String::fromUTF8("역상 S_o,R");
    if (value == "Envelope S_hat,L") return juce::String::fromUTF8("포락선 S_hat,L");
    if (value == "Envelope S_hat,R") return juce::String::fromUTF8("포락선 S_hat,R");
    if (value == "Original_L") return juce::String::fromUTF8("원본 L");
    if (value == "Original_R") return juce::String::fromUTF8("원본 R");
    if (value == "Estimate_L") return juce::String::fromUTF8("예상 L");
    if (value == "Estimate_R") return juce::String::fromUTF8("예상 R");
    if (value == "Shape error L") return juce::String::fromUTF8("형태 오차 L");
    if (value == "Shape error R") return juce::String::fromUTF8("형태 오차 R");
    if (value == "Penalty") return juce::String::fromUTF8("설계 벌점");
    if (value == "Gamma ceiling") return juce::String::fromUTF8("Gamma 상한");
    if (value == "Original shape") return juce::String::fromUTF8("원본 형태");
    if (value == "Gamma + 3.01 dB row bound") return juce::String::fromUTF8("Gamma + 3.01 dB 행 상한");
    if (value == "Static BRIR-derived original response magnitude. Suffixes use source-to-destination order.") return juce::String::fromUTF8("고정 BRIR에서 계산한 원본 응답 크기입니다. 아래첨자는 입력원 → 목적지 순서입니다.");
    if (value == "Estimated response R = C * H0 using the applied finite FIR. Suffixes use input-to-ear order.") return juce::String::fromUTF8("적용된 유한 FIR의 예상 응답 R = C * H0입니다. 아래첨자는 입력 → 귀 순서입니다.");
    if (value == "cross/direct dB. Lower means the crosstalk path is smaller. The Static FIR chain is shown without an M/S pre-correction overlay.") return juce::String::fromUTF8("누화 / 직접음(dB). 낮을수록 누화 경로가 작습니다. M/S 사전 보정 겹침 없이 고정 FIR 경로를 표시합니다.");
    if (value == "Actual finite-length Static FIR sent to the convolver. Suffixes use input-to-speaker order.") return juce::String::fromUTF8("컨볼버에 전달한 실제 유한 길이 고정 FIR입니다. 아래첨자는 입력 → 스피커 순서입니다.");
    if (value == "Installed FIR speaker-row gain for unnormalized in-phase [L+R] and out-of-phase [L-R] inputs. This is not the Gamma norm; the derived bound is Gamma + 3.01 dB.") return juce::String::fromUTF8("정규화하지 않은 동상 [L+R] / 역상 [L−R] 입력의 스피커별 FIR 게인입니다. Gamma 노름과 다르며 유도 상한은 Gamma + 3.01 dB입니다.");
    if (value == "Actual installed FIR speaker gain for unnormalized in-phase [L+R] and out-of-phase [L-R] inputs. No Gamma or flat-envelope guarantee applies.") return juce::String::fromUTF8("정규화하지 않은 동상 [L+R] / 역상 [L−R] 입력의 실제 FIR 스피커 게인입니다. Gamma나 평탄한 포락선을 보장하지 않습니다.");
    if (value == "Actual filter coefficients including stored output trim; original sample origin and design delay. Not the room's ear response.") return juce::String::fromUTF8("저장된 출력 트림을 포함한 실제 필터 계수입니다. 원래 표본 시작점과 설계 지연을 사용하며 공간의 귀 응답은 아닙니다.");
    if (value == "RMS over displayed time bins; same raw gain and time origin as the impulse. Not an acoustic decay measurement.") return juce::String::fromUTF8("표시 시간 구간의 RMS입니다. 임펄스와 같은 원본 게인과 시간 시작점을 사용하며 음향 감쇠 측정은 아닙니다.");
    if (value == "Actual installed FIR including stored output trim. BRIR unavailable: no ear response or crosstalk estimate.") return juce::String::fromUTF8("저장된 출력 트림을 포함한 실제 FIR입니다. BRIR이 없어 귀 응답과 누화를 추정할 수 없습니다.");
    if (value == "Installed coefficients only; no BRIR or inferred acoustic response.") return juce::String::fromUTF8("적용된 계수만 표시합니다. BRIR이나 추정 음향 응답은 없습니다.");
    if (value == "Actual FIR output for unnormalized L+R and L-R inputs; BRIR not required.") return juce::String::fromUTF8("정규화하지 않은 L+R / L−R 입력의 실제 FIR 출력입니다. BRIR은 필요하지 않습니다.");
    if (value == "Retained design penalty metadata (10 log10), not acoustic level. The plant is unavailable.") return juce::String::fromUTF8("저장된 설계 벌점 정보(10 log10)이며 음향 레벨이 아닙니다. 음향 전달계는 없습니다.");
    return value;
}


constexpr int pageMargin = analysis_ui::pageMargin;
constexpr int sectionGap = analysis_ui::sectionGap;
constexpr int cardMargin = 18;
constexpr int plotCardHeight = analysis_ui::plotCardHeight;
constexpr int waveformCardHeight = 320;
constexpr int diagnosticsToggleHeight = 28;
constexpr int minimumSummaryHeight = 120;
constexpr double minimumPlotFrequencyHz = 20.0;
constexpr double maximumPlotFrequencyHz = 20000.0;
constexpr double autoScaleFocusMinFrequencyHz = 100.0;
constexpr double autoScaleFocusMaxFrequencyHz = 10000.0;
constexpr int plotLeftGutter = 56;
constexpr int plotBottomGutter = 40;
constexpr int plotTopInset = 21;
constexpr int plotRightInset = 10;
constexpr int legendRowHeight = 24;
constexpr int legendColumnWidth = 190;
constexpr int maximumSummaryTextHeight = 132;
constexpr double ceilingGuideThickness = 1.6f;
const auto bodyColour = ui::bodyColour();
const auto cardColour = ui::cardColour();
const auto textColour = ui::textColour();

bool shouldUseSingleColumn (int width)
{
    return analysis_ui::plotColumnCount (width) == 1;
}

bool isNormalAnalysisPlotTitle (const juce::String& title)
{
    return title == "Original response"
        || title == "Estimate response"
        || title == "Ipsilateral Response Error"
        || title == "Cross/Direct Ratio"
        || title == "Maximum Coloration"
        || title == "Filter Gain"
        || title == "Generator Regularization";
}

std::vector<double> smoothSeries (const std::vector<double>& frequenciesHz,
                                  const std::vector<double>& valuesDb,
                                  AnalysisSmoothingMode smoothingMode)
{
    return applyFractionalOctaveSmoothingToTargetAxis (frequenciesHz,
                                                       valuesDb,
                                                       frequenciesHz,
                                                       smoothingMode,
                                                       minimumPlotFrequencyHz);
}

AnalysisSeries makeSeries (juce::String name,
                           juce::Colour colour,
                           const std::vector<double>& frequenciesHz,
                           std::vector<double> valuesDb,
                           AnalysisSmoothingMode smoothingMode)
{
    AnalysisSeries series;
    series.name = std::move (name);
    series.colour = colour;
    series.frequenciesHz = frequenciesHz;
    series.rawValuesDb = valuesDb;
    series.valuesDb = smoothSeries (frequenciesHz, valuesDb, smoothingMode);
    return series;
}

BrirConditioningOptions makeConditioningOptions (BrirConditioningMode mode,
                                                 double fdwCycles,
                                                 double timeWindowMs)
{
    BrirConditioningOptions options;
    options.mode = mode;
    options.fdwCycles = fdwCycles;
    options.timeWindowMs = timeWindowMs;
    return options;
}

BrirConditioningMode visibleAnalysisConditioningModeFromComboId (int comboId) noexcept
{
    const auto mode = conditioningModeFromComboId (comboId);
    return mode == BrirConditioningMode::fdw ? BrirConditioningMode::timeWindow : mode;
}

BrirConditioningMode visibleAnalysisConditioningMode (BrirConditioningMode mode) noexcept
{
    return mode == BrirConditioningMode::fdw ? BrirConditioningMode::timeWindow : mode;
}

const std::vector<double>& rawValuesForSeries (const AnalysisSeries& series)
{
    return series.rawValuesDb.empty() ? series.valuesDb : series.rawValuesDb;
}

AnalysisSeries* findSeriesByName (AnalysisPlotData& plot, const juce::String& name)
{
    const auto series = std::find_if (plot.series.begin(),
                                      plot.series.end(),
                                      [&name] (const AnalysisSeries& item)
                                      {
                                          return item.name == name;
                                      });
    return series == plot.series.end() ? nullptr : &*series;
}

void alignSpeakerRowEnvelopeForDisplay (AnalysisPlotData& plot)
{
    if (plot.title != "Speaker Row Diagnostics")
        return;

    const auto alignSide = [&plot] (const char* firstName,
                                    const char* secondName,
                                    const char* envelopeName)
    {
        auto* first = findSeriesByName (plot, firstName);
        auto* second = findSeriesByName (plot, secondName);
        auto* envelope = findSeriesByName (plot, envelopeName);
        if (first == nullptr || second == nullptr || envelope == nullptr)
            return;

        if (first->frequenciesHz != second->frequenciesHz
            || first->frequenciesHz != envelope->frequenciesHz)
        {
            return;
        }

        analysis_display::alignSmoothedBranchesToEnvelope (first->valuesDb,
                                                            second->valuesDb,
                                                            envelope->valuesDb);
    };

    alignSide ("In-phase S_i,L",
               "Out-of-phase S_o,L",
               "Envelope S_hat,L");
    alignSide ("In-phase S_i,R",
               "Out-of-phase S_o,R",
               "Envelope S_hat,R");
}

bool plotSupportsFractionalOctaveSmoothing (const juce::String& plotTitle)
{
    // Solver parameters are per-bin diagnostics, not acoustic magnitudes.
    return plotTitle != "Static Solver Regularization";
}

juce::Range<double> computeSuggestedRangeFromSeries (const std::vector<AnalysisSeries>& seriesCollection,
                                                     juce::Range<double> fallback,
                                                     const std::function<bool(const AnalysisSeries&)>& includeSeries = {})
{
    auto minDb = std::numeric_limits<double>::infinity();
    auto maxDb = -std::numeric_limits<double>::infinity();
    auto found = false;

    for (const auto& series : seriesCollection)
    {
        if (includeSeries && ! includeSeries (series))
            continue;

        for (size_t index = 0; index < series.valuesDb.size() && index < series.frequenciesHz.size(); ++index)
        {
            if (series.frequenciesHz[index] < autoScaleFocusMinFrequencyHz
                || series.frequenciesHz[index] > autoScaleFocusMaxFrequencyHz)
                continue;

            minDb = std::min (minDb, series.valuesDb[index]);
            maxDb = std::max (maxDb, series.valuesDb[index]);
            found = true;
        }
    }

    if (! found)
    {
        for (const auto& series : seriesCollection)
        {
            if (includeSeries && ! includeSeries (series))
                continue;

            for (size_t index = 0; index < series.valuesDb.size() && index < series.frequenciesHz.size(); ++index)
            {
                if (series.frequenciesHz[index] < minimumPlotFrequencyHz
                    || series.frequenciesHz[index] > maximumPlotFrequencyHz)
                    continue;

                minDb = std::min (minDb, series.valuesDb[index]);
                maxDb = std::max (maxDb, series.valuesDb[index]);
                found = true;
            }
        }
    }

    if (! found)
        return fallback;

    const auto span = std::max (6.0, maxDb - minDb);
    const auto padding = span / 6.0;
    return { minDb - padding, maxDb + padding };
}

juce::Range<double> includeGuideLinesInRange (juce::Range<double> range,
                                              const std::vector<AnalysisGuideLine>& guideLines)
{
    auto minimumDb = range.getStart();
    auto maximumDb = range.getEnd();

    for (const auto& guide : guideLines)
    {
        if (! std::isfinite (guide.valueDb))
            continue;

        minimumDb = std::min (minimumDb, guide.valueDb - 1.0);
        maximumDb = std::max (maximumDb, guide.valueDb + 1.0);
    }

    return { minimumDb, maximumDb };
}

} // namespace

AnalysisResult buildDisplayAnalysisResultFromRaw (const AnalysisResult& rawResult,
                                                  AnalysisSmoothingMode smoothingMode,
                                                  const std::function<bool()>& shouldStop = {});

class AnalysisComponent::PlotCardComponent final : public juce::Component
{
public:
    PlotCardComponent()
    {
        addAndMakeVisible (navigation);
        navigation.onChange = [this] { invalidatePlotCache (false); ensurePlotCache(); repaint(); };
        addAndMakeVisible (fitVisibleButton);
        ui::styleSecondaryButton (fitVisibleButton);
        fitVisibleButton.setTooltip ("Fit checked curves and guide lines across 20 Hz - 20 kHz. Double-click the plot for the same action.");
        fitVisibleButton.onClick = [this]
        {
            fitVisibleRange = true;
            invalidatePlotCache();
            navigation.reset();
        };
    }

    const juce::String& getPlotTitle() const noexcept
    {
        return data.title;
    }

    void setPlotData (AnalysisPlotData newData)
    {
        std::map<juce::String, bool> previousVisibility;
        for (size_t index = 0; index < seriesVisibility.size() && index < data.series.size(); ++index)
            previousVisibility[data.series[index].name] = seriesVisibility[index];

        auto sameSeriesLayout = data.series.size() == newData.series.size();
        if (sameSeriesLayout)
        {
            for (size_t index = 0; index < data.series.size(); ++index)
            {
                if (data.series[index].name != newData.series[index].name)
                {
                    sameSeriesLayout = false;
                    break;
                }
            }
        }

        data = std::move (newData);
        fitVisibleButton.setEnabled (! data.series.empty());

        if (! sameSeriesLayout)
        {
            for (auto& button : seriesButtons)
                removeChildComponent (button.get());

            seriesVisibility.clear();
            seriesButtons.clear();

            for (const auto& series : data.series)
            {
                const auto isVisible = previousVisibility.count (series.name) > 0 ? previousVisibility[series.name] : series.defaultVisible;
                seriesVisibility.push_back (isVisible);

                auto button = std::make_unique<juce::ToggleButton> (analysisDisplayText (series.name));
                button->setToggleState (isVisible, juce::dontSendNotification);
                button->setColour (juce::ToggleButton::textColourId, ui::textColour());
                button->getProperties().set ("sparc.plotLegend", true);
                button->setColour (juce::ToggleButton::tickColourId, series.colour);
                button->setColour (juce::ToggleButton::tickDisabledColourId, series.colour.withAlpha (0.25f));
                button->onClick = [this, name = series.name]
                {
                    for (size_t index = 0; index < data.series.size() && index < seriesButtons.size(); ++index)
                    {
                        if (data.series[index].name == name)
                        {
                            seriesVisibility[index] = seriesButtons[index]->getToggleState();
                            invalidatePlotCache();
                            ensurePlotCache();
                            repaint();
                            break;
                        }
                    }
                };
                addAndMakeVisible (*button);
                seriesButtons.push_back (std::move (button));
            }
        }
        else
        {
            seriesVisibility.resize (data.series.size(), true);

            for (size_t index = 0; index < data.series.size() && index < seriesButtons.size(); ++index)
            {
                const auto isVisible = previousVisibility.count (data.series[index].name) > 0
                    ? previousVisibility[data.series[index].name]
                    : data.series[index].defaultVisible;
                seriesVisibility[index] = isVisible;

                auto& button = seriesButtons[index];
                button->setButtonText (analysisDisplayText (data.series[index].name));
                button->setToggleState (isVisible, juce::dontSendNotification);
                button->setColour (juce::ToggleButton::textColourId, ui::textColour());
                button->setColour (juce::ToggleButton::tickColourId, data.series[index].colour);
                button->setColour (juce::ToggleButton::tickDisabledColourId, data.series[index].colour.withAlpha (0.25f));
            }
        }

        invalidatePlotCache();
        resized();
        repaint();
    }

    void setOutputSelection (OutputSelection nextSelection)
    {
        if (outputSelection == nextSelection)
            return;

        outputSelection = nextSelection;
        invalidatePlotCache();
        resized();
        repaint();
    }

    void setCheckedForOutputSelection (OutputSelection selection, bool shouldBeChecked)
    {
        for (size_t index = 0; index < data.series.size() && index < seriesButtons.size() && index < seriesVisibility.size(); ++index)
        {
            if (! matchesSelection (data.series[index].outputSide, selection))
                continue;

            seriesVisibility[index] = shouldBeChecked;
            seriesButtons[index]->setToggleState (shouldBeChecked, juce::dontSendNotification);
        }

        invalidatePlotCache();
        resized();
        repaint();
    }

    void resized() override
    {
        if (! getLocalBounds().isEmpty()) ensurePlotCache();
        auto area = getLocalBounds().reduced (cardMargin, cardMargin);
        auto titleArea = area.removeFromTop (22);
        fitVisibleButton.setBounds (titleArea.removeFromRight (104));
        navigation.setBounds (area.removeFromTop (34));
        if (data.subtitle.isNotEmpty())
        {
            area.removeFromTop (40);
            area.removeFromTop (4);
        }

        if (seriesButtons.empty())
            return;

        auto legendArea = area.removeFromTop (getLegendHeight (area.getWidth()));
        int x = legendArea.getX();
        int y = legendArea.getY();
        const int right = legendArea.getRight();

        for (size_t index = 0; index < seriesButtons.size(); ++index)
        {
            auto& button = seriesButtons[index];
            const auto visible = matchesSelection (data.series[index].outputSide, outputSelection);
            button->setVisible (visible);
            if (! visible)
                continue;

            if (x + legendColumnWidth > right && x > legendArea.getX())
            {
                x = legendArea.getX();
                y += legendRowHeight;
            }

            button->setBounds (x, y, juce::jmin (legendColumnWidth, right - x), legendRowHeight);
            x += legendColumnWidth;
        }
    }

    void paint (juce::Graphics& graphics) override
    {
        ui::paintRoundedPanel (graphics, getLocalBounds(),
                               ui::cardColour(),
                               ui::textColour().withAlpha (0.22f), 18.0f, 1.2f);

        auto area = getLocalBounds().reduced (cardMargin, cardMargin);
        graphics.setColour (ui::textColour());
        graphics.setFont (juce::FontOptions (20.0f, juce::Font::bold));
        auto titleArea = area.removeFromTop (22);
        titleArea.removeFromRight (116);
        area.removeFromTop (34);
        xtc::ui::drawFittedText (graphics, ui::korean::text(analysisDisplayText (data.title)), titleArea, juce::Justification::left, 1);

        if (data.subtitle.isNotEmpty())
        {
            graphics.setColour (ui::textColour());
            graphics.setFont (juce::FontOptions (16.0f));
            xtc::ui::drawFittedText (graphics, analysisDisplayText (data.subtitle), area.removeFromTop (40), juce::Justification::topLeft, 3);
            area.removeFromTop (4);
        }

        if (data.series.empty())
        {
            graphics.setColour (ui::textColour());
            graphics.setFont (juce::FontOptions (18.0f));
            xtc::ui::drawFittedText (graphics, data.emptyMessage.isNotEmpty() ? data.emptyMessage : juce::String::fromUTF8("분석 자료가 없습니다."),
                                     area,
                                     juce::Justification::centred,
                                     4);
            return;
        }

        if (! seriesButtons.empty())
            area.removeFromTop (getLegendHeight (area.getWidth()));

        if (! anySeriesVisible())
        {
            graphics.setColour (ui::textColour());
            graphics.setFont (juce::FontOptions (18.0f));
            xtc::ui::drawFittedText (graphics, juce::String::fromUTF8("선택한 곡선이 없습니다."),
                                     area,
                                     juce::Justification::centred,
                                     2);
            return;
        }

        const auto plotBackground = area.reduced (2, 0);
        graphics.setColour (juce::Colour (0x12ffffff));
        graphics.fillRoundedRectangle (plotBackground.toFloat(), 12.0f);

        const auto plotArea = juce::Rectangle<int> (plotBackground.getX() + plotLeftGutter,
                                                    plotBackground.getY() + plotTopInset,
                                                    juce::jmax (40, plotBackground.getWidth() - plotLeftGutter - plotRightInset),
                                                    juce::jmax (40, plotBackground.getHeight() - plotBottomGutter - plotTopInset));

        drawAxesAndGrid (graphics, plotArea);
        drawSeries (graphics, plotArea);
        frame.drawLabels (graphics);
    }

    void mouseWheelMove (const juce::MouseEvent& event, const juce::MouseWheelDetails& wheel) override
    {
        ensurePlotCache();
        if (! navigation.wheel (event, wheel, getPlotArea())) Component::mouseWheelMove (event, wheel);
    }
    void mouseDown (const juce::MouseEvent& event) override
    { ensurePlotCache(); navigation.beginDrag (event, getPlotArea()); }
    void mouseDrag (const juce::MouseEvent& event) override { navigation.drag (event, getPlotArea()); }
    void mouseDoubleClick (const juce::MouseEvent& event) override
    {
        if (getPlotArea().expanded (56, 28).contains (event.getPosition()))
        { fitVisibleRange = true; defaultRangeDirty = true; navigation.reset(); }
    }

private:
    juce::Rectangle<int> getPlotArea() const
    {
        auto area = getLocalBounds().reduced (cardMargin, cardMargin);
        area.removeFromTop (56);
        if (data.subtitle.isNotEmpty())
        {
            area.removeFromTop (40);
            area.removeFromTop (4);
        }

        if (! seriesButtons.empty())
            area.removeFromTop (getLegendHeight (area.getWidth()));

        const auto plotBackground = area.reduced (2, 0);
        return juce::Rectangle<int> (plotBackground.getX() + plotLeftGutter,
                                     plotBackground.getY() + plotTopInset,
                                     juce::jmax (40, plotBackground.getWidth() - plotLeftGutter - plotRightInset),
                                     juce::jmax (40, plotBackground.getHeight() - plotBottomGutter - plotTopInset));
    }

    static bool matchesSelection (AnalysisOutputSide side, OutputSelection selection)
    {
        return analysis_ui::matchesOutput (side, selection);
    }

    bool anySeriesVisible() const
    {
        for (size_t index = 0; index < seriesVisibility.size() && index < data.series.size(); ++index)
            if (seriesVisibility[index]
                && matchesSelection (data.series[index].outputSide, outputSelection))
                return true;
        return false;
    }

    int getLegendHeight (int availableWidth) const
    {
        auto visibleCount = 0;
        for (const auto& series : data.series)
            if (matchesSelection (series.outputSide, outputSelection))
                ++visibleCount;

        if (visibleCount == 0)
            return 0;
        const auto columns = juce::jmax (1, availableWidth / legendColumnWidth);
        const auto rows = (int) std::ceil ((double) visibleCount / (double) columns);
        return rows * legendRowHeight + 4;
    }

    juce::Range<double> computeValueRangeUncached() const
    {
        return analysis_ui::visibleValueRange (data, seriesVisibility, outputSelection, fitVisibleRange);
    }

    void drawAxesAndGrid (juce::Graphics& graphics, juce::Rectangle<int> plotArea) const
    {
        const auto range = cachedValueRange;
        const auto minimumValueDb = range.getStart();
        const auto maximumValueDb = range.getEnd();

        frame.drawGrid (graphics);

        for (const auto& guide : data.guideLines)
        {
            if (guide.valueDb < minimumValueDb || guide.valueDb > maximumValueDb)
                continue;
            const auto y = frame.y (guide.valueDb);
            graphics.setColour (guide.colour);
            graphics.drawLine ((float) plotArea.getX(), y, (float) plotArea.getRight(), y, guide.thickness);
            graphics.setFont (juce::FontOptions (14.0f));
            xtc::ui::drawText (graphics, analysisDisplayText (guide.label),
                               juce::Rectangle<int> (plotArea.getRight() - 120, (int) y - 8, 116, 14),
                               juce::Justification::centredRight,
                               false);
        }

        graphics.setColour (ui::textColour());
        graphics.setFont (juce::FontOptions (ui::captionFontSize));
        xtc::ui::drawText (graphics, "dB", plotArea.getX(), plotArea.getY() - 18, 50, 18, juce::Justification::left);
        xtc::ui::drawText (graphics, "Hz", plotArea.getCentreX() - 30, plotArea.getBottom() + 19, 60, 16, juce::Justification::centred);
    }

    void drawSeries (juce::Graphics& graphics, juce::Rectangle<int> plotArea) const
    {
        const juce::Graphics::ScopedSaveState clipState (graphics);
        graphics.reduceClipRegion (plotArea);

        for (size_t seriesIndex = 0; seriesIndex < data.series.size(); ++seriesIndex)
        {
            if (seriesIndex >= seriesVisibility.size() || ! seriesVisibility[seriesIndex])
                continue;
            if (! matchesSelection (data.series[seriesIndex].outputSide, outputSelection))
                continue;
            if (seriesIndex >= cachedSeriesPaths.size())
                continue;
            graphics.setColour (data.series[seriesIndex].colour);
            graphics.strokePath (cachedSeriesPaths[seriesIndex], juce::PathStrokeType (2.0f));
        }
    }

    void invalidatePlotCache (bool dataChanged = true) noexcept
    {
        plotCacheValid = false;
        defaultRangeDirty = defaultRangeDirty || dataChanged;
    }

    void ensurePlotCache() const
    {
        const auto plotArea = getPlotArea();
        if (plotCacheValid && plotArea == cachedPlotArea)
            return;

        cachedPlotArea = plotArea;
        if (defaultRangeDirty)
        {
            navigation.setDefaults ({ minimumPlotFrequencyHz, maximumPlotFrequencyHz }, computeValueRangeUncached());
            defaultRangeDirty = false;
        }
        cachedValueRange = navigation.yRange();
        frame.set (plotArea.toFloat(), navigation.xRange(), cachedValueRange, ui::ResponsePlotFrame::XScale::frequency);
        cachedSeriesPaths.clear();
        cachedSeriesPaths.resize (data.series.size());

        for (size_t seriesIndex = 0; seriesIndex < data.series.size(); ++seriesIndex)
        {
            if (seriesIndex >= seriesVisibility.size() || ! seriesVisibility[seriesIndex])
                continue;
            if (! matchesSelection (data.series[seriesIndex].outputSide, outputSelection))
                continue;

            const auto& series = data.series[seriesIndex];
            auto& path = cachedSeriesPaths[seriesIndex];
            auto hasPoint = false;
            for (size_t index = 0; index < series.valuesDb.size() && index < series.frequenciesHz.size(); ++index)
            {
                const auto frequencyHz = series.frequenciesHz[index];
                const auto valueDb = series.valuesDb[index];
                if (! std::isfinite (frequencyHz) || ! std::isfinite (valueDb)
                    || frequencyHz < minimumPlotFrequencyHz
                    || frequencyHz > maximumPlotFrequencyHz)
                    continue;

                const auto x = frame.x (frequencyHz);
                const auto y = frame.y (valueDb);
                if (! std::isfinite (x) || ! std::isfinite (y))
                    continue;

                if (! hasPoint)
                {
                    path.startNewSubPath (x, y);
                    hasPoint = true;
                }
                else
                {
                    path.lineTo (x, y);
                }
            }
        }

        plotCacheValid = true;
    }

    AnalysisPlotData data;
    std::vector<bool> seriesVisibility;
    std::vector<std::unique_ptr<juce::ToggleButton>> seriesButtons;
    OutputSelection outputSelection = OutputSelection::both;
    bool fitVisibleRange = false;
    juce::TextButton fitVisibleButton { juce::String::fromUTF8("보이는 곡선 맞추기") };
    mutable analysis_ui::PlotNavigation navigation;
    mutable bool plotCacheValid = false, defaultRangeDirty = true;
    mutable juce::Rectangle<int> cachedPlotArea;
    mutable juce::Range<double> cachedValueRange { -42.0, 0.0 };
    mutable ui::ResponsePlotFrame frame;
    mutable std::vector<juce::Path> cachedSeriesPaths;
};

class AnalysisComponent::WaveformCardComponent final : public juce::Component
{
public:
    WaveformCardComponent()
    {
        addAndMakeVisible (navigation);
        navigation.onChange = [this] { refreshWaveform(); };
    }
    const juce::String& getPlotTitle() const noexcept
    {
        return data.title;
    }

    void setOutputSelection (AnalysisOutputSide side)
    { if (selectedSide != side) { selectedSide = side; refreshWaveform(); } }

    void setPlotData (WaveformPlotData newData)
    {
        std::map<juce::String, bool> previousVisibility;
        for (size_t index = 0; index < seriesVisibility.size() && index < data.series.size(); ++index)
            previousVisibility[data.series[index].name] = seriesVisibility[index];

        const auto sameSeriesLayout = [&]
        {
            if (data.series.size() != newData.series.size())
                return false;

            for (size_t index = 0; index < data.series.size(); ++index)
                if (data.series[index].name != newData.series[index].name)
                    return false;

            return true;
        }();

        data = std::move (newData);
        cacheDirty = true;

        if (! sameSeriesLayout)
        {
            for (auto& button : seriesButtons)
                removeChildComponent (button.get());

            seriesButtons.clear();
            seriesVisibility.clear();

            for (const auto& series : data.series)
            {
                const auto isVisible = previousVisibility.count (series.name) > 0 ? previousVisibility[series.name] : series.defaultVisible;
                seriesVisibility.push_back (isVisible);

                auto button = std::make_unique<juce::ToggleButton> (analysisDisplayText (series.name));
                button->setToggleState (isVisible, juce::dontSendNotification);
                button->setColour (juce::ToggleButton::textColourId, ui::textColour());
                button->getProperties().set ("sparc.plotLegend", true);
                button->setColour (juce::ToggleButton::tickColourId, series.colour);
                button->setColour (juce::ToggleButton::tickDisabledColourId, series.colour.withAlpha (0.25f));
                button->onClick = [this, name = series.name]
                {
                    for (size_t index = 0; index < data.series.size() && index < seriesButtons.size(); ++index)
                    {
                        if (data.series[index].name == name)
                        {
                            seriesVisibility[index] = seriesButtons[index]->getToggleState();
                            refreshWaveform();
                            break;
                        }
                    }
                };
                addAndMakeVisible (*button);
                seriesButtons.push_back (std::move (button));
            }
        }
        else
        {
            seriesVisibility.resize (data.series.size(), true);

            for (size_t index = 0; index < data.series.size() && index < seriesButtons.size(); ++index)
            {
                const auto isVisible = previousVisibility.count (data.series[index].name) > 0
                    ? previousVisibility[data.series[index].name]
                    : data.series[index].defaultVisible;
                seriesVisibility[index] = isVisible;
                seriesButtons[index]->setButtonText (analysisDisplayText (data.series[index].name));
                seriesButtons[index]->setToggleState (isVisible, juce::dontSendNotification);
                seriesButtons[index]->setColour (juce::ToggleButton::textColourId, ui::textColour());
                seriesButtons[index]->setColour (juce::ToggleButton::tickColourId, data.series[index].colour);
                seriesButtons[index]->setColour (juce::ToggleButton::tickDisabledColourId, data.series[index].colour.withAlpha (0.25f));
            }
        }

        resized();
        repaint();
    }

    void resized() override
    {
        if (! getLocalBounds().isEmpty()) ensureWaveformCache (getPlotArea());
        auto area = getLocalBounds().reduced (cardMargin, cardMargin);
        area.removeFromTop (22);
        navigation.setBounds (area.removeFromTop (34));
        if (data.subtitle.isNotEmpty())
        {
            area.removeFromTop (40);
            area.removeFromTop (4);
        }

        if (seriesButtons.empty())
            return;

        auto legendArea = area.removeFromTop (getLegendHeight (area.getWidth()));
        auto x = legendArea.getX();
        auto y = legendArea.getY();
        const auto right = legendArea.getRight();

        for (auto& button : seriesButtons)
        {
            if (x + legendColumnWidth > right && x > legendArea.getX())
            {
                x = legendArea.getX();
                y += legendRowHeight;
            }

            button->setBounds (x, y, juce::jmin (legendColumnWidth, right - x), legendRowHeight);
            x += legendColumnWidth;
        }
    }

    void paint (juce::Graphics& graphics) override
    {
        ui::paintRoundedPanel (graphics, getLocalBounds(),
                               ui::cardColour(),
                               ui::textColour().withAlpha (0.22f), 18.0f, 1.2f);

        auto area = getLocalBounds().reduced (cardMargin, cardMargin);
        graphics.setColour (ui::textColour());
        graphics.setFont (juce::FontOptions (20.0f, juce::Font::bold));
        xtc::ui::drawFittedText (graphics, ui::korean::text(analysisDisplayText (data.title)), area.removeFromTop (22), juce::Justification::left, 1);
        area.removeFromTop (34);

        if (data.subtitle.isNotEmpty())
        {
            graphics.setColour (ui::textColour());
            graphics.setFont (juce::FontOptions (16.0f));
            xtc::ui::drawFittedText (graphics, analysisDisplayText (data.subtitle), area.removeFromTop (40), juce::Justification::topLeft, 3);
            area.removeFromTop (4);
        }

        if (data.series.empty())
        {
            graphics.setColour (ui::textColour());
            graphics.setFont (juce::FontOptions (18.0f));
            xtc::ui::drawFittedText (graphics, data.emptyMessage.isNotEmpty() ? data.emptyMessage : juce::String::fromUTF8("파형 자료가 없습니다."),
                                     area,
                                     juce::Justification::centred,
                                     4);
            return;
        }

        if (! seriesButtons.empty())
            area.removeFromTop (getLegendHeight (area.getWidth()));

        if (! anySeriesVisible())
        {
            graphics.setColour (ui::textColour());
            graphics.setFont (juce::FontOptions (18.0f));
            xtc::ui::drawFittedText (graphics, juce::String::fromUTF8("선택한 곡선이 없습니다."),
                                     area,
                                     juce::Justification::centred,
                                     2);
            return;
        }

        const auto plotBackground = area.reduced (2, 0);
        graphics.setColour (juce::Colour (0x12ffffff));
        graphics.fillRoundedRectangle (plotBackground.toFloat(), 12.0f);

        const auto plotArea = juce::Rectangle<int> (plotBackground.getX() + plotLeftGutter,
                                                    plotBackground.getY() + plotTopInset,
                                                    juce::jmax (40, plotBackground.getWidth() - plotLeftGutter - plotRightInset),
                                                    juce::jmax (40, plotBackground.getHeight() - plotBottomGutter - plotTopInset));

        frame.drawGrid (graphics);
        graphics.setColour (ui::textColour());
        graphics.setFont (juce::FontOptions (ui::captionFontSize));
        xtc::ui::drawText (graphics, "Amp", plotArea.getX(), plotArea.getY() - 18, 50, 18, juce::Justification::left);
        xtc::ui::drawText (graphics, hasTimeScale() ? juce::String ("ms") : juce::String::fromUTF8 ("샘플"),
                           plotArea.getCentreX() - 30, plotArea.getBottom() + 19, 60, 16, juce::Justification::centred);
        drawSeries (graphics, plotArea);
        frame.drawLabels (graphics);
    }

    void mouseWheelMove (const juce::MouseEvent& event, const juce::MouseWheelDetails& wheel) override
    {
        const auto plot = getPlotArea(); ensureWaveformCache (plot);
        if (! navigation.wheel (event, wheel, plot)) Component::mouseWheelMove (event, wheel);
    }
    void mouseDown (const juce::MouseEvent& event) override
    { const auto plot = getPlotArea(); ensureWaveformCache (plot); navigation.beginDrag (event, plot); }
    void mouseDrag (const juce::MouseEvent& event) override { navigation.drag (event, getPlotArea()); }
    void mouseDoubleClick (const juce::MouseEvent& event) override
    { if (getPlotArea().expanded (56, 28).contains (event.getPosition())) navigation.reset(); }

private:
    juce::Rectangle<int> getPlotArea() const
    {
        auto area = getLocalBounds().reduced (cardMargin);
        area.removeFromTop (56);
        if (data.subtitle.isNotEmpty()) area.removeFromTop (44);
        if (! seriesButtons.empty()) area.removeFromTop (getLegendHeight (area.getWidth()));
        const auto background = area.reduced (2, 0);
        return { background.getX() + plotLeftGutter, background.getY() + plotTopInset,
                 juce::jmax (40, background.getWidth() - plotLeftGutter - plotRightInset),
                 juce::jmax (40, background.getHeight() - plotBottomGutter - plotTopInset) };
    }
    int getLegendHeight (int availableWidth) const
    {
        if (data.series.empty())
            return 0;
        const auto columns = juce::jmax (1, availableWidth / legendColumnWidth);
        const auto rows = (int) std::ceil ((double) data.series.size() / (double) columns);
        return rows * legendRowHeight + 4;
    }

    bool anySeriesVisible() const
    {
        for (size_t index = 0; index < seriesVisibility.size(); ++index)
            if (seriesVisibility[index] && analysis_ui::matchesOutput (data.series[index].outputSide, selectedSide))
                return true;
        return false;
    }

    float xForIndex (int index, int pointCount, juce::Rectangle<int> plotArea) const
    {
        const auto sample = (double) index * juce::jmax (1, data.sampleCount - 1) / juce::jmax (1, pointCount - 1);
        return (float) (plotArea.getX() + navigation.xFraction (sample) * plotArea.getWidth());
    }

    double computePeakValue() const
    {
        auto peak = 1.0e-6;

        for (size_t index = 0; index < data.series.size() && index < seriesVisibility.size(); ++index)
        {
            if (! seriesVisibility[index] || ! analysis_ui::matchesOutput (data.series[index].outputSide, selectedSide))
                continue;

            const auto& preview = data.series[index].preview;
            if (data.rmsMode)
            {
                for (const auto value : preview.rmsValues)
                    peak = std::max (peak, (double) value);
            }
            else
            {
                peak = std::max (peak, (double) preview.peakAbs);
            }
        }

        return peak;
    }

    void refreshWaveform()
    {
        cacheDirty = true;
        if (! getLocalBounds().isEmpty()) ensureWaveformCache (getPlotArea());
        repaint();
    }

    void ensureWaveformCache (juce::Rectangle<int> plotArea) const
    {
        if (! cacheDirty && cachedPlotArea == plotArea) return;
        cachedPlotArea = plotArea; cacheDirty = false; cachedPeak = computePeakValue() * 1.1;
        navigation.setDefaults ({ 0.0, (double) juce::jmax (1, data.sampleCount - 1) },
                                { data.rmsMode ? 0.0 : -cachedPeak, cachedPeak });
        const double timePerSample = hasTimeScale() ? 1000.0 / data.sampleRate : 1.0;
        const auto samples = navigation.xRange();
        frame.set (plotArea.toFloat(), { samples.getStart() * timePerSample, samples.getEnd() * timePerSample },
                   navigation.yRange(), ui::ResponsePlotFrame::XScale::linear);
        cachedWaveformPaths.clear(); cachedWaveformPaths.resize (data.series.size());
        for (size_t j = 0; j < data.series.size(); ++j)
        {
            if (j >= seriesVisibility.size() || ! seriesVisibility[j]
                || ! analysis_ui::matchesOutput (data.series[j].outputSide, selectedSide)) continue;
            const auto& preview = data.series[j].preview;
            const auto count = data.rmsMode ? (int) preview.rmsValues.size()
                : (int) std::min (preview.minimumValues.size(), preview.maximumValues.size());
            auto& path = cachedWaveformPaths[j];
            for (int i = 0; i < count; ++i)
            {
                const auto x = xForIndex (i, count, plotArea);
                if (data.rmsMode)
                {
                    const auto y = frame.y (preview.rmsValues[(size_t)i]);
                    if (i == 0) path.startNewSubPath (x, y); else path.lineTo (x, y);
                }
                else
                {
                    path.startNewSubPath (x, frame.y (preview.maximumValues[(size_t)i]));
                    path.lineTo (x, frame.y (preview.minimumValues[(size_t)i]));
                }
            }
        }
    }

    void drawSeries (juce::Graphics& graphics, juce::Rectangle<int> plotArea) const
    {
        const juce::Graphics::ScopedSaveState clipState (graphics);
        graphics.reduceClipRegion (plotArea);
        for (size_t i = 0; i < cachedWaveformPaths.size(); ++i)
        {
            graphics.setColour (data.series[i].colour);
            graphics.strokePath (cachedWaveformPaths[i], juce::PathStrokeType (data.rmsMode ? 1.8f : 1.0f));
        }
    }

    bool hasTimeScale() const noexcept { return std::isfinite (data.sampleRate) && data.sampleRate > 0.0; }
    mutable ui::ResponsePlotFrame frame;
    mutable analysis_ui::PlotNavigation navigation { false, 1.0e-9 };
    AnalysisOutputSide selectedSide = AnalysisOutputSide::both;
    mutable bool cacheDirty = true;
    mutable juce::Rectangle<int> cachedPlotArea;
    mutable double cachedPeak = 1.0e-6;
    mutable std::vector<juce::Path> cachedWaveformPaths;
    WaveformPlotData data;
    std::vector<bool> seriesVisibility;
    std::vector<std::unique_ptr<juce::ToggleButton>> seriesButtons;
};

std::shared_ptr<const AnalysisComponent::TimePlots> AnalysisComponent::buildFilterTimePlots (const DesignedFilterSet* filters)
{
    if (filters == nullptr || ! filters->isValid()) return {};
    auto plots = std::make_shared<TimePlots>();
    auto& impulse = (*plots)[0];
    impulse.title = "Installed FIR impulse";
    impulse.subtitle = "Actual filter coefficients including stored output trim; original sample origin and design delay. Not the room's ear response.";
    impulse.sampleCount = (int) filters->impulseResponses[0].size();
    impulse.sampleRate = filters->sampleRate;
    const std::array<juce::Colour, 4> colours { analysis_display::leftPrimaryColour(), analysis_display::leftSecondaryColour(),
                                             analysis_display::rightSecondaryColour(), analysis_display::rightPrimaryColour() };
    for (size_t i = 0; i < 4; ++i)
    {
        auto samples = filters->impulseResponses[i];
        for (auto& sample : samples) sample = (float) ((double) sample * filters->outputTrimLinear);
        WaveformPlotSeries series;
        series.name = toDisplayString ((FilterPath) i); series.colour = colours[i];
        series.outputSide = i < 2 ? AnalysisOutputSide::left : AnalysisOutputSide::right;
        series.preview = buildWaveformPreviewSeries (samples, std::min (768, (int) samples.size()));
        impulse.series.push_back (std::move (series));
    }
    (*plots)[1] = impulse;
    (*plots)[1].title = "Installed FIR RMS envelope";
    (*plots)[1].subtitle = "RMS over displayed time bins; same raw gain and time origin as the impulse. Not an acoustic decay measurement.";
    (*plots)[1].rmsMode = true;
    return plots;
}

AnalysisResult AnalysisComponent::buildFilterOnlyAnalysis (const DesignedFilterSet& filters)
{
    AnalysisResult result;
    if (!filters.isValid() || filters.filterLength > (1 << 20))
    { result.status = "Installed FIR is invalid or exceeds analysis capacity."; return result; }
    const auto fftSize = juce::nextPowerOfTwo (std::max (8192, filters.filterLength));
    const auto binCount = (size_t) (fftSize / 2 + 1);
    juce::dsp::FFT fft ((int) std::log2 ((double) fftSize));
    std::array<std::vector<std::complex<float>>, 4> spectra;
    std::vector<std::complex<float>> samples ((size_t) fftSize);
    for (size_t p = 0; p < 4; ++p)
    {
        std::fill (samples.begin(), samples.end(), std::complex<float> {});
        for (size_t i = 0; i < filters.impulseResponses[p].size(); ++i)
            samples[i] = { filters.impulseResponses[p][i], 0.0f };
        spectra[p].resize ((size_t) fftSize);
        fft.perform (samples.data(), spectra[p].data(), false);
    }
    const auto decibels = [] (double value) { return 20.0 * std::log10 (std::max (1.0e-9, value)); };
    std::vector<double> frequencies (binCount), normDb (binCount);
    std::array<std::vector<double>, 4> paths, rows;
    for (auto& v : paths) v.resize (binCount);
    for (auto& v : rows) v.resize (binCount);
    auto maximumDb = -180.0;
    for (size_t k = 0; k < binCount; ++k)
    {
        frequencies[k] = filters.sampleRate * (double) k / fftSize;
        std::array<std::complex<double>, 4> h;
        for (size_t p = 0; p < 4; ++p)
        {
            h[p] = (std::complex<double>) spectra[p][k] * filters.outputTrimLinear;
            if (!std::isfinite(h[p].real()) || !std::isfinite(h[p].imag()))
            { result.status = "Installed FIR spectrum is non-finite."; return result; }
            paths[p][k] = decibels (std::abs(h[p]));
        }
        const auto scale = std::max ({ std::abs(h[0]), std::abs(h[1]), std::abs(h[2]), std::abs(h[3]) });
        auto norm = 0.0;
        if (scale > 0.0)
        {
            const auto a = std::norm(h[0]/scale) + std::norm(h[2]/scale);
            const auto d = std::norm(h[1]/scale) + std::norm(h[3]/scale);
            const auto b = std::conj(h[0]/scale) * (h[1]/scale) + std::conj(h[2]/scale) * (h[3]/scale);
            norm = scale * std::sqrt (std::max (0.0, 0.5 * (a + d + std::hypot(a - d, 2.0 * std::abs(b)))));
        }
        normDb[k] = decibels(norm);
        if (frequencies[k] >= 20.0 && frequencies[k] <= 20000.0) maximumDb = std::max(maximumDb, normDb[k]);
        rows[0][k] = decibels(std::abs(h[0] + h[1])); rows[1][k] = decibels(std::abs(h[0] - h[1]));
        rows[2][k] = decibels(std::abs(h[2] + h[3])); rows[3][k] = decibels(std::abs(h[2] - h[3]));
    }
    const auto series = [] (juce::String name, juce::Colour colour, const std::vector<double>& axis,
                           std::vector<double> values, AnalysisOutputSide side = AnalysisOutputSide::both)
    {
        AnalysisSeries value;
        value.name = std::move(name); value.colour = colour; value.frequenciesHz = axis;
        value.rawValuesDb = values; value.valuesDb = std::move(values); value.outputSide = side;
        return value;
    };
    const auto fdrp = generation::isFdrp(filters.effectiveGenerator);
    AnalysisPlotData gain;
    gain.title = fdrp ? "Maximum Coloration" : "Filter Gain";
    gain.subtitle = "Actual installed FIR including stored output trim. BRIR unavailable: no ear response or crosstalk estimate.";
    gain.suggestedRangeDb = { -80.0, 20.0 };
    gain.series.push_back(series("Installed FIR ||H_FIR||2", juce::Colour(0xff1d3557), frequencies, std::move(normDb)));
    if (fdrp && filters.publicStaticSpeakerEnvelopeCeilingLinear > 0.0)
    {
        gain.guideLines.push_back({ "Gamma ceiling", juce::Colour(0xffb23a48), decibels(filters.publicStaticSpeakerEnvelopeCeilingLinear), 1.6f });
        gain.subtitle += " Gamma is retained design metadata; this display is a sampled gain check.";
    }
    if (fdrp && !filters.frequenciesHz.empty()
        && filters.publicStaticAnalyticalSpectralNormPerBin.size() == filters.frequenciesHz.size())
    {
        auto values = filters.publicStaticAnalyticalSpectralNormPerBin;
        for (auto& value : values) value = decibels(value);
        gain.series.push_back(series("Solver ||H_beta||2", juce::Colour(0xffe76f51), filters.frequenciesHz, std::move(values)));
    }
    result.plots.push_back(std::move(gain));
    AnalysisPlotData raw;
    raw.title = "Raw Filter H"; raw.subtitle = "Installed coefficients only; no BRIR or inferred acoustic response.";
    raw.suggestedRangeDb = { -80.0, 20.0 };
    raw.series.push_back(series("H_LL", analysis_display::leftPrimaryColour(), frequencies, std::move(paths[0]), AnalysisOutputSide::left));
    raw.series.push_back(series("H_RL", analysis_display::rightSecondaryColour(), frequencies, std::move(paths[1]), AnalysisOutputSide::left));
    raw.series.push_back(series("H_LR", analysis_display::leftSecondaryColour(), frequencies, std::move(paths[2]), AnalysisOutputSide::right));
    raw.series.push_back(series("H_RR", analysis_display::rightPrimaryColour(), frequencies, std::move(paths[3]), AnalysisOutputSide::right));
    result.plots.push_back(std::move(raw));
    AnalysisPlotData speaker;
    speaker.title = "Speaker Row Diagnostics"; speaker.subtitle = "Actual FIR output for unnormalized L+R and L-R inputs; BRIR not required.";
    speaker.suggestedRangeDb = { -80.0, 20.0 };
    speaker.series.push_back(series("In-phase S_i,L", analysis_display::leftPrimaryColour(), frequencies, std::move(rows[0]), AnalysisOutputSide::left));
    speaker.series.push_back(series("Out-of-phase S_o,L", analysis_display::leftSecondaryColour(), frequencies, std::move(rows[1]), AnalysisOutputSide::left));
    speaker.series.push_back(series("In-phase S_i,R", analysis_display::rightPrimaryColour(), frequencies, std::move(rows[2]), AnalysisOutputSide::right));
    speaker.series.push_back(series("Out-of-phase S_o,R", analysis_display::rightSecondaryColour(), frequencies, std::move(rows[3]), AnalysisOutputSide::right));
    result.plots.push_back(std::move(speaker));
    const auto& penalty = !fdrp ? filters.generatorRegularizationPerBin : filters.publicStaticRawSolveAbsoluteRegularisationPerBin;
    if (!penalty.empty() && penalty.size() == filters.frequenciesHz.size())
    {
        auto values = penalty;
        for (auto& value : values) value = 10.0 * std::log10(std::max(1.0e-24, std::isfinite(value) ? value : 0.0));
        AnalysisPlotData regularization;
        regularization.title = fdrp ? "Static Solver Regularization" : "Generator Regularization";
        regularization.subtitle = "Retained design penalty metadata (10 log10), not acoustic level. The plant is unavailable.";
        regularization.suggestedRangeDb = { -120.0, 20.0 };
        regularization.series.push_back(series("Penalty", analysis_display::leftPrimaryColour(), filters.frequenciesHz, std::move(values)));
        result.plots.push_back(std::move(regularization));
    }
    result.status = juce::String("Generator: ") + generation::name(filters.effectiveGenerator)
        + " (requested " + generation::name(filters.generatorSettings.kind) + ")"
        + "\nFilter-only analysis. BRIR unavailable: ear response and crosstalk estimates are unavailable."
        + "\nInstalled FIR maximum gain: " + juce::String(maximumDb, 2) + " dB (raw sampled 20 Hz-20 kHz).";
    if (filters.summary.isNotEmpty()) result.status << "\n" << filters.summary;
    if (filters.generatorDiagnosticsJson.isNotEmpty()) result.status << "\nGenerator diagnostics: " << filters.generatorDiagnosticsJson;
    return result;
}

class AnalysisComponent::AnalysisJob final : public juce::ThreadPoolJob
{
public:
    AnalysisJob (juce::Component::SafePointer<AnalysisComponent> ownerToNotify,
                 std::shared_ptr<JobShutdownState> shutdownState,
                 uint64_t generationToNotify,
                 std::shared_ptr<BrirData> measurementToAnalyse,
                 std::shared_ptr<adaptive::Design> baseDesignToAnalyse,
                 std::shared_ptr<adaptive::Design> reusableAnalysisDesignToUse,
                 std::shared_ptr<DesignedFilterSet> staticFiltersToAnalyse,
                 AnalysisStaticMode staticModeToUse,
                 AnalysisCanonicalMode canonicalModeToUse,
                 BrirConditioningMode conditioningModeToUse,
                 double fdwCyclesToUse,
                 double timeWindowMsToUse,
                 bool shouldBuildSeparateAnalysisDesign)
        : juce::ThreadPoolJob ("xtc-analysis-build"),
          owner (std::move (ownerToNotify)),
          shutdown (std::move (shutdownState)),
          generation (generationToNotify),
          measurement (std::move (measurementToAnalyse)),
          baseDesign (std::move (baseDesignToAnalyse)),
          reusableAnalysisDesign (std::move (reusableAnalysisDesignToUse)),
          staticFilters (std::move (staticFiltersToAnalyse)),
          staticMode (staticModeToUse),
          canonicalMode (canonicalModeToUse),
          conditioningMode (conditioningModeToUse),
          fdwCycles (fdwCyclesToUse),
          timeWindowMs (timeWindowMsToUse),
          buildSeparateAnalysisDesign (shouldBuildSeparateAnalysisDesign)
    {
    }

    JobStatus runJob() override
    {
        if (stopping ("analysis-start")) return jobHasFinished;
        AnalysisResult rawResult;
        std::shared_ptr<adaptive::Design> generatedAnalysisDesign;
        auto usedSeparateAnalysisDesign = false;

        if (measurement != nullptr && baseDesign != nullptr && baseDesign->isValid())
        {
            const adaptive::Design* designForAnalysis = baseDesign.get();
            if (buildSeparateAnalysisDesign)
            {
                generatedAnalysisDesign = reusableAnalysisDesign;
                if (generatedAnalysisDesign == nullptr || ! generatedAnalysisDesign->isValid())
                {
                    auto analysisSettings = baseDesign->settings;
                    analysisSettings.designConditioningMode = conditioningMode;
                    analysisSettings.designFdwEnabled = conditioningMode == BrirConditioningMode::fdw;
                    analysisSettings.designFdwCycles = fdwCycles;
                    analysisSettings.designTimeWindowMs = timeWindowMs;

                    auto candidate = adaptive::createDesign (*measurement,
                                                             analysisSettings,
                                                             baseDesign->staticDesignSource);
                    if (stopping ("analysis-design-complete")) return jobHasFinished;
                    if (candidate->isValid())
                        generatedAnalysisDesign = std::move (candidate);
                    else
                        generatedAnalysisDesign.reset();
                }

                if (generatedAnalysisDesign != nullptr && generatedAnalysisDesign->isValid())
                {
                    designForAnalysis = generatedAnalysisDesign.get();
                    usedSeparateAnalysisDesign = true;
                }
            }

            const auto* filtersForAnalysis = staticFilters != nullptr
                && staticFilters->isValid()
                && staticFilters->fftSize > 0
                    ? staticFilters.get()
                    : nullptr;

            rawResult = XtcAnalysis::analyse (*measurement,
                                              *designForAnalysis,
                                              filtersForAnalysis,
                                              staticMode,
                                              canonicalMode,
                                              AnalysisSmoothingMode::off);
            if (stopping ("analysis-primary-complete")) return jobHasFinished;
            if (rawResult.plots.empty())
            {
                rawResult = XtcAnalysis::analyse (*measurement,
                                                  *baseDesign,
                                                  filtersForAnalysis,
                                                  staticMode,
                                                  canonicalMode,
                                                  AnalysisSmoothingMode::off);
                if (stopping ("analysis-fallback-complete")) return jobHasFinished;
            }

            if (usedSeparateAnalysisDesign && filtersForAnalysis != nullptr)
                rawResult.status << "\nAnalysis BRIR conditioning differs from the generated design; installed Static filters are evaluated against the selected Analysis BRIR.";
        }

        if ((measurement == nullptr || baseDesign == nullptr || !baseDesign->isValid())
            && staticFilters != nullptr && staticFilters->isValid())
            rawResult = AnalysisComponent::buildFilterOnlyAnalysis (*staticFilters);
        if (stopping ("analysis-raw-complete")) return jobHasFinished;
        const auto timePlots = AnalysisComponent::buildFilterTimePlots (staticFilters.get());
        if (stopping ("analysis-before-post")) return jobHasFinished;
        juce::MessageManager::callAsync ([owner = owner,
                                          shutdown = shutdown,
                                          generation = generation,
                                          timePlots,
                                          generatedAnalysisDesign = std::move (generatedAnalysisDesign),
                                          rawResult = std::move (rawResult),
                                          usedSeparateAnalysisDesign]() mutable
        {
            if (shutdown->requested.load (std::memory_order_acquire)) return;
            if (owner != nullptr)
                owner->handleAnalysisBuildResult (generation,
                                                  std::move (generatedAnalysisDesign),
                                                  std::move (rawResult),
                                                  usedSeparateAnalysisDesign, timePlots);
        });
        return jobHasFinished;
    }

private:
    bool stopping (const char* stage) const
    {
        if (shutdown->checkpoint) shutdown->checkpoint (stage);
        return shouldExit() || shutdown->requested.load (std::memory_order_acquire);
    }
    juce::Component::SafePointer<AnalysisComponent> owner;
    std::shared_ptr<JobShutdownState> shutdown;
    uint64_t generation = 0;
    std::shared_ptr<BrirData> measurement;
    std::shared_ptr<adaptive::Design> baseDesign;
    std::shared_ptr<adaptive::Design> reusableAnalysisDesign;
    std::shared_ptr<DesignedFilterSet> staticFilters;
    AnalysisStaticMode staticMode = AnalysisStaticMode::publicStatic;
    AnalysisCanonicalMode canonicalMode = AnalysisCanonicalMode::inPhase;
    BrirConditioningMode conditioningMode = BrirConditioningMode::original;
    double fdwCycles = 0.0;
    double timeWindowMs = 0.0;
    bool buildSeparateAnalysisDesign = false;
};

class AnalysisComponent::DisplayJob final : public juce::ThreadPoolJob
{
public:
    DisplayJob (juce::Component::SafePointer<AnalysisComponent> ownerToNotify,
                std::shared_ptr<JobShutdownState> shutdownState,
                uint64_t generationToNotify,
                std::shared_ptr<const AnalysisResult> rawResultToDisplay,
                AnalysisSmoothingMode smoothingModeToUse,
                std::shared_ptr<const AnalysisResult> referenceToDisplay,
                juce::String referenceProvenanceToDisplay,
                std::shared_ptr<const TimePlots> timePlotsToDisplay,
                std::shared_ptr<const TimePlots> referenceTimePlotsToDisplay)
        : juce::ThreadPoolJob ("xtc-analysis-display-build"),
          owner (std::move (ownerToNotify)),
          shutdown (std::move (shutdownState)),
          generation (generationToNotify),
          rawResult (std::move (rawResultToDisplay)),
          smoothingMode (smoothingModeToUse),
          reference (std::move (referenceToDisplay)),
          referenceProvenance (std::move (referenceProvenanceToDisplay)),
          timePlots (std::move (timePlotsToDisplay)),
          referenceTimePlots (std::move (referenceTimePlotsToDisplay))
    {
    }

    JobStatus runJob() override
    {
        if (stopping ("display-start")) return jobHasFinished;
        const auto shouldStop = [this] { return stopping ("display-series"); };
        auto displayResult = rawResult != nullptr
            ? buildDisplayAnalysisResultFromRaw (*rawResult,
                                                 smoothingMode, shouldStop)
            : AnalysisResult {};
        if (stopping ("display-current-complete")) return jobHasFinished;
        if (reference != nullptr && reference->isReady())
        {
            auto referenceDisplay = buildDisplayAnalysisResultFromRaw (*reference, smoothingMode, shouldStop);
            if (stopping ("display-reference-complete")) return jobHasFinished;
            const auto equivalentTitle = [] (const juce::String& title)
            { return title == "Maximum Coloration" ? juce::String ("Filter Gain") : title; };
            for (auto& plot : displayResult.plots)
            {
                if (stopping ("display-reference-plot")) return jobHasFinished;
                const auto referencePlot = std::find_if (referenceDisplay.plots.begin(), referenceDisplay.plots.end(),
                    [&] (const AnalysisPlotData& candidate) { return equivalentTitle (candidate.title) == equivalentTitle (plot.title); });
                if (referencePlot == referenceDisplay.plots.end()) continue;
                for (auto series : referencePlot->series)
                {
                    if (stopping ("display-reference-series")) return jobHasFinished;
                    // FDRP-only inverse/solver branches are not comparable to a different family.
                    if (plot.title != referencePlot->title && series.name != "Installed FIR ||H_FIR||2") continue;
                    series.name = "Ref: " + series.name;
                    series.colour = series.colour.withAlpha (0.45f);
                    plot.series.push_back (std::move (series));
                }
                plot.subtitle += " Reference curves use stored input and raw gain; no level alignment.";
                plot.suggestedRangeDb = computeSuggestedRangeFromSeries (plot.series, plot.suggestedRangeDb,
                    [] (const AnalysisSeries& series) { return series.defaultVisible; });
                plot.suggestedRangeDb = includeGuideLinesInRange (plot.suggestedRangeDb, plot.guideLines);
                plot.lockSuggestedRangeDb = false;
            }
            displayResult.status << "\nComparison reference: " << referenceProvenance
                                 << "\nReference analysis provenance\n" << reference->status;
        }
        std::shared_ptr<const TimePlots> displayedTimePlots = timePlots;
        if (timePlots != nullptr && referenceTimePlots != nullptr)
        {
            auto merged = std::make_shared<TimePlots> (*timePlots);
            for (size_t i = 0; i < merged->size(); ++i)
            {
                if (stopping ("display-time-plot")) return jobHasFinished;
                auto& plot = (*merged)[i]; const auto& referencePlot = (*referenceTimePlots)[i];
                if (plot.sampleCount != referencePlot.sampleCount || plot.sampleRate != referencePlot.sampleRate)
                { plot.subtitle += " Reference has a different time axis; waveform overlay omitted."; continue; }
                for (auto series : referencePlot.series)
                { series.name = "Ref: " + series.name; series.colour = series.colour.withAlpha (0.4f); plot.series.push_back (std::move (series)); }
                plot.subtitle += " Reference uses stored delay and raw gain.";
            }
            displayedTimePlots = std::move (merged);
        }
        if (stopping ("display-before-post")) return jobHasFinished;
        juce::MessageManager::callAsync ([owner = owner,
                                          shutdown = shutdown,
                                          generation = generation,
                                          displayedTimePlots,
                                          displayResult = std::move (displayResult)]() mutable
        {
            if (shutdown->requested.load (std::memory_order_acquire)) return;
            if (owner != nullptr)
                owner->handleDisplayBuildResult (generation, std::move (displayResult), displayedTimePlots);
        });
        return jobHasFinished;
    }

private:
    bool stopping (const char* stage) const
    {
        if (shutdown->checkpoint) shutdown->checkpoint (stage);
        return shouldExit() || shutdown->requested.load (std::memory_order_acquire);
    }
    juce::Component::SafePointer<AnalysisComponent> owner;
    std::shared_ptr<JobShutdownState> shutdown;
    uint64_t generation = 0;
    std::shared_ptr<const AnalysisResult> rawResult;
    AnalysisSmoothingMode smoothingMode = AnalysisSmoothingMode::off;
    std::shared_ptr<const AnalysisResult> reference;
    juce::String referenceProvenance;
    std::shared_ptr<const TimePlots> timePlots, referenceTimePlots;
};

AnalysisComponent::AnalysisComponent (AppStateStore& stateStore, AudioEngine& engineToUse)
    : appStateStore (stateStore),
      audioEngine (engineToUse)
{
    setComponentID("analysis.page");summaryEditor.setComponentID("analysis.summary");
    summaryEditor.setTooltip(juce::String::fromUTF8("왼쪽 스피커 XTC 항목에서 BRIR을 선택하고 필터를 생성하면 이 보고서에 응답과 누화 분석을 표시합니다."));
    openSourceButton.setComponentID("analysis.openSource");openSourceButton.setButtonText(juce::String::fromUTF8("스피커 XTC 열기…"));
    // Screen selection belongs to the left navigation; this report stays local.
    addChildComponent(openSourceButton);
    ui::stylePrimaryButton(openSourceButton);
    openSourceButton.onClick=[this]{if(!ui::usesCanonicalNavigation(*this)&&onOpenSourceRequested)onOpenSourceRequested();};
    effectiveImpulseCard = std::make_unique<WaveformCardComponent>();
    effectiveRmsCard = std::make_unique<WaveformCardComponent>();
    addChildComponent (*effectiveImpulseCard); addChildComponent (*effectiveRmsCard);
    addAndMakeVisible (summaryEditor);
    addAndMakeVisible (detailedDiagnosticsEditor);
    summaryEditor.setMultiLine (true, true);
    summaryEditor.setReadOnly (true);
    summaryEditor.setCaretVisible (false);
    summaryEditor.setScrollbarsShown (false);
    detailedDiagnosticsEditor.setMultiLine (true, true);
    detailedDiagnosticsEditor.setReadOnly (true);
    detailedDiagnosticsEditor.setCaretVisible (false);
    detailedDiagnosticsEditor.setScrollbarsShown (false);

    addAndMakeVisible (canonicalLabel);
    addAndMakeVisible (canonicalSelector);
    addAndMakeVisible (outputLabel);
    addAndMakeVisible (outputSelector);
    addAndMakeVisible (smoothingLabel);
    addAndMakeVisible (smoothingSelector);
    addAndMakeVisible (analysisBrirLabel);
    addAndMakeVisible (analysisBrirSelector);
    addAndMakeVisible (analysisFdwCyclesLabel);
    addAndMakeVisible (analysisFdwCyclesSlider);
    addAndMakeVisible (analysisTimeWindowLabel);
    addAndMakeVisible (analysisTimeWindowSlider);
    addAndMakeVisible (checkVisibleButton);
    addAndMakeVisible (uncheckVisibleButton);
    addAndMakeVisible (refreshButton);
    addAndMakeVisible (diagnosticsToggleButton);
    addAndMakeVisible (keepReferenceButton);
    addAndMakeVisible (clearReferenceButton);
    ui::styleSecondaryButton (keepReferenceButton);
    ui::styleDangerButton (clearReferenceButton);
    keepReferenceButton.setTooltip ("Keep the completed analysis, its input and raw gain for comparison. Reference is kept only for this session.");
    clearReferenceButton.setTooltip ("Remove the retained comparison without changing the active filter.");
    keepReferenceButton.onClick = [this] { captureCurrentComparisonReference(); };
    clearReferenceButton.onClick = [this] { clearComparisonReference(); };
    keepReferenceButton.setEnabled (false);
    clearReferenceButton.setEnabled (false);
    // Frequency and bounded time previews both describe the applied Static FIR.
    checkVisibleButton.setVisible (false);
    uncheckVisibleButton.setVisible (false);
    refreshButton.setVisible (false);

    canonicalLabel.setText (juce::String::fromUTF8("분석 기준 모드"), juce::dontSendNotification);
    outputLabel.setText (juce::String::fromUTF8("출력"), juce::dontSendNotification);
    outputSelector.setTooltip (juce::String::fromUTF8("응답과 누화는 귀 L/R, FIR과 정규화는 스피커 L/R 기준입니다. 스테레오 전체 게인 곡선은 어느 쪽을 선택해도 표시합니다."));
    smoothingLabel.setText (juce::String::fromUTF8("평활화"), juce::dontSendNotification);
    analysisBrirLabel.setText (juce::String::fromUTF8("분석할 BRIR"), juce::dontSendNotification);
    analysisFdwCyclesLabel.setText (juce::String::fromUTF8("기존 주기 수"), juce::dontSendNotification);
    analysisTimeWindowLabel.setText (juce::String::fromUTF8("분석 시간 창"), juce::dontSendNotification);
    for (auto* label : { &canonicalLabel, &outputLabel, &smoothingLabel, &analysisBrirLabel, &analysisFdwCyclesLabel, &analysisTimeWindowLabel })
    {
        label->setColour (juce::Label::textColourId, textColour);
        label->setFont (juce::FontOptions (18.0f));
    }

    canonicalSelector.addItem (juce::String::fromUTF8("동상"), 1);
    canonicalSelector.addItem (juce::String::fromUTF8("역상"), 2);
    canonicalSelector.onChange = [this]
    {
        canonicalMode = canonicalSelector.getSelectedId() == 2 ? AnalysisCanonicalMode::outOfPhase
                                                               : AnalysisCanonicalMode::inPhase;
        saveStateToStore();
        requestRebuild();
    };

    outputSelector.addItem (juce::String::fromUTF8("좌·우 모두"), 1);
    outputSelector.addItem ("L", 2);
    outputSelector.addItem ("R", 3);
    outputSelector.onChange = [this]
    {
        switch (outputSelector.getSelectedId())
        {
            case 2: outputSelection = OutputSelection::left; break;
            case 3: outputSelection = OutputSelection::right; break;
            case 1:
            default: outputSelection = OutputSelection::both; break;
        }
        applyOutputSelectionToPlots();
    };

    smoothingSelector.addItem (juce::String::fromUTF8("끔"), smoothingComboId (FractionalOctaveSmoothingMode::off));
    smoothingSelector.addItem (juce::String::fromUTF8("1/48 옥타브"), smoothingComboId (FractionalOctaveSmoothingMode::octave48));
    smoothingSelector.addItem (juce::String::fromUTF8("1/24 옥타브"), smoothingComboId (FractionalOctaveSmoothingMode::octave24));
    smoothingSelector.addItem (juce::String::fromUTF8("1/12 옥타브"), smoothingComboId (FractionalOctaveSmoothingMode::octave12));
    smoothingSelector.addItem (juce::String::fromUTF8("1/6 옥타브"), smoothingComboId (FractionalOctaveSmoothingMode::octave6));
    smoothingSelector.addItem (juce::String::fromUTF8("1/3 옥타브"), smoothingComboId (FractionalOctaveSmoothingMode::octave3));
    smoothingSelector.onChange = [this]
    {
        smoothingMode = smoothingModeFromComboId (smoothingSelector.getSelectedId());
        saveStateToStore();

        if (rawAnalysisResult != nullptr
            && rawAnalysisResult->isReady())
        {
            if (! isShowing())
            {
                latestDisplayGeneration.fetch_add (1);
                rebuildPendingWhileHidden = true;
                return;
            }
            if (analysisJobInFlight)
            {
                latestDisplayGeneration.fetch_add (1);
                analysisRebuildPending = true;
                return;
            }
            rebuildDisplayPlotsFromRawCache();
            return;
        }

        requestRebuild();
    };

    analysisBrirSelector.addItem (juce::String::fromUTF8("원본"), 1);
    analysisBrirSelector.addItem (juce::String::fromUTF8("시간 창"), 3);
    analysisBrirSelector.onChange = [this]
    {
        analysisMeasurementConditioningMode = visibleAnalysisConditioningModeFromComboId (analysisBrirSelector.getSelectedId());
        refreshAnalysisConditioningControls();
        resized();
        saveStateToStore();
        requestRebuild();
    };

    ui::styleSliderTextBox (analysisFdwCyclesSlider);
    analysisFdwCyclesSlider.setRange (1.0, 12.0, 0.1);
    analysisFdwCyclesSlider.setTextValueSuffix (juce::String::fromUTF8(" 주기"));
    analysisFdwCyclesSlider.setDoubleClickReturnValue (true, 6.0);
    analysisFdwCyclesSlider.onValueChange = [this]
    {
        analysisMeasurementFdwCycles = analysisFdwCyclesSlider.getValue();
        saveStateToStore();
        requestRebuild();
    };

    ui::styleSliderTextBox (analysisTimeWindowSlider);
    analysisTimeWindowSlider.setRange (1.0, 250.0, 0.5);
    analysisTimeWindowSlider.setTextValueSuffix (" ms");
    analysisTimeWindowSlider.setDoubleClickReturnValue (true, 10.0);
    analysisTimeWindowSlider.onValueChange = [this]
    {
        analysisMeasurementTimeWindowMs = analysisTimeWindowSlider.getValue();
        saveStateToStore();
        requestRebuild();
    };

    ui::styleSecondaryButton (diagnosticsToggleButton);
    diagnosticsToggleButton.onClick = [this]
    {
        diagnosticsExpanded = ! diagnosticsExpanded;
        refreshDetailsToggleText();
        refreshDetailedDiagnosticsText();
        refreshParentLayout();
        resized();
    };
    refreshDetailsToggleText();

    ui::styleSecondaryButton (checkVisibleButton);
    ui::styleSecondaryButton (uncheckVisibleButton);
    ui::styleSecondaryButton (refreshButton);
    checkVisibleButton.onClick = [this]
    {
        for (auto& card : plotCards)
            card->setCheckedForOutputSelection (outputSelection, true);
    };
    uncheckVisibleButton.onClick = [this]
    {
        for (auto& card : plotCards)
            card->setCheckedForOutputSelection (outputSelection, false);
    };
    refreshButton.onClick = [this]
    {
        forceRefresh();
    };

    restoreStateFromStore();
    refreshEmptyState();
    ui::applyThemeRecursively (*this);
}

AnalysisComponent::~AnalysisComponent()
{
    shutdownAnalysisJobs();
}

void AnalysisComponent::shutdownAnalysisJobs (int graceMilliseconds)
{
    jobShutdown->requested.store (true, std::memory_order_release);
    latestAnalysisGeneration.fetch_add (1);
    latestDisplayGeneration.fetch_add (1);
    cancelPendingUpdate();
    if (! analysisPool.removeAllJobs (true, graceMilliseconds))
    {
        if (jobShutdown->checkpoint) jobShutdown->checkpoint ("shutdown-join-required");
        // Core design/FFT/smoothing calls are indivisible. They may delay close,
        // but the pool must not reach its finite-timeout forced-stop teardown.
        // Jobs use snapshots only and never wait for the message thread.
        analysisPool.removeAllJobs (true, -1);
    }
}

int AnalysisComponent::getPreferredContentHeight (int width) const
{
    const auto contentWidth = juce::jmax (1, width - (pageMargin * 2));
    const auto plotRows = analysis_ui::plotRowCount (width, (int) plotCards.size());
    const auto timeHeight = displayTimePlots != nullptr ? 2 * (waveformCardHeight + sectionGap) : 0;
    return pageMargin * 2 + getSummaryCardHeight (contentWidth) + sectionGap + (plotRows * (plotCardHeight + sectionGap)) + timeHeight;
}

void AnalysisComponent::paint (juce::Graphics& graphics)
{
    graphics.fillAll (bodyColour);
    ui::paintCard (graphics, summaryCard);
}

void AnalysisComponent::resized()
{
    auto area = getLocalBounds().reduced (pageMargin);
    if(!hasAnalysisSource())
    {
        area.setWidth(std::min(840,area.getWidth()));summaryCard=area.removeFromTop(getSummaryCardHeight(area.getWidth()));
        auto content=summaryCard.reduced(18);
        const int textHeight=ui::calculateEditorHeight(summaryEditor.getText(),std::max(1,content.getWidth()),juce::FontOptions(16.f),80,16,160);
        summaryEditor.setBounds(content.removeFromTop(textHeight));content.removeFromTop(12);
        openSourceButton.setVisible(!ui::usesCanonicalNavigation(*this));
        openSourceButton.setBounds(openSourceButton.isVisible()?content.removeFromTop(44).removeFromLeft(std::min(240,content.getWidth())):juce::Rectangle<int>{});
        return;
    }
    summaryCard = area.removeFromTop (getSummaryCardHeight (area.getWidth()));

    auto summaryArea = summaryCard.reduced (18);
    const auto controlLayout = analysis_ui::layoutControlGroups (summaryArea.getWidth(), getControlGroupWidths());
    const auto controlsArea = summaryArea.removeFromTop (controlLayout.height);
    const auto layoutPair = [&] (size_t index, juce::Label& label, juce::Component& editor, int labelWidth)
    {
        auto group = controlLayout.groups[index].translated (controlsArea.getX(), controlsArea.getY());
        label.setBounds (group.removeFromLeft (labelWidth));
        editor.setBounds (group);
    };
    layoutPair (0, canonicalLabel, canonicalSelector, 120);
    layoutPair (1, outputLabel, outputSelector, 56);
    checkVisibleButton.setBounds (controlLayout.groups[2].translated (controlsArea.getX(), controlsArea.getY()));
    uncheckVisibleButton.setBounds (controlLayout.groups[3].translated (controlsArea.getX(), controlsArea.getY()));
    refreshButton.setBounds (controlLayout.groups[4].translated (controlsArea.getX(), controlsArea.getY()));
    layoutPair (5, smoothingLabel, smoothingSelector, 90);
    layoutPair (6, analysisBrirLabel, analysisBrirSelector, 68);
    analysisFdwCyclesLabel.setBounds ({});
    analysisFdwCyclesSlider.setBounds ({});
    analysisTimeWindowLabel.setBounds ({});
    analysisTimeWindowSlider.setBounds ({});
    if (analysisFdwCyclesSlider.isVisible())
        layoutPair (7, analysisFdwCyclesLabel, analysisFdwCyclesSlider, 102);
    else if (analysisTimeWindowSlider.isVisible())
        layoutPair (7, analysisTimeWindowLabel, analysisTimeWindowSlider, 112);
    summaryArea.removeFromTop (8);
    auto referenceButtons = summaryArea.removeFromTop (28);
    keepReferenceButton.setBounds (referenceButtons.removeFromLeft (juce::jmin (170, referenceButtons.getWidth() / 2)));
    referenceButtons.removeFromLeft (8);
    clearReferenceButton.setBounds (referenceButtons.removeFromLeft (160));
    summaryArea.removeFromTop (12);

    const auto summaryHeight = ui::calculateEditorHeight (summaryEditor.getText(),
                                                          juce::jmax (300, summaryArea.getWidth()),
                                                          juce::FontOptions (16.0f),
                                                          60,
                                                          16,
                                                          maximumSummaryTextHeight);
    summaryEditor.setBounds (summaryArea.removeFromTop (summaryHeight));
    summaryArea.removeFromTop (10);
    diagnosticsToggleButton.setBounds (summaryArea.removeFromTop (diagnosticsToggleHeight).removeFromLeft (230));
    if (diagnosticsExpanded)
    {
        summaryArea.removeFromTop (8);
        const auto detailHeight = ui::calculateEditorHeight (detailedDiagnosticsEditor.getText(),
                                                             juce::jmax (300, summaryArea.getWidth()),
                                                             juce::FontOptions (16.0f),
                                                             150,
                                                             18,
                                                             280);
        detailedDiagnosticsEditor.setVisible (true);
        detailedDiagnosticsEditor.setBounds (summaryArea.removeFromTop (detailHeight));
    }
    else
    {
        detailedDiagnosticsEditor.setVisible (false);
        detailedDiagnosticsEditor.setBounds ({});
    }

    area.removeFromTop (sectionGap);
    const auto singleColumn = shouldUseSingleColumn (getWidth());
    const auto plotWidth = singleColumn ? area.getWidth() : (area.getWidth() - sectionGap) / 2;

    for (size_t index = 0; index < plotCards.size(); ++index)
    {
        if (singleColumn)
        {
            plotCards[index]->setBounds (area.removeFromTop (plotCardHeight));
            area.removeFromTop (sectionGap);
        }
        else
        {
            const auto rowIndex = (int) index / 2;
            const auto y = area.getY() + rowIndex * (plotCardHeight + sectionGap);
            const auto isUnpairedLastCard = plotCards.size() % 2 != 0
                && index + 1 == plotCards.size();
            if (isUnpairedLastCard)
            {
                plotCards[index]->setBounds (area.getX(), y, area.getWidth(), plotCardHeight);
            }
            else
            {
                const auto columnIndex = (int) index % 2;
                const auto x = area.getX() + columnIndex * (plotWidth + sectionGap);
                plotCards[index]->setBounds (x, y, plotWidth, plotCardHeight);
            }
        }
    }
    if (displayTimePlots != nullptr)
    {
        const auto rows = analysis_ui::plotRowCount (getWidth(), (int) plotCards.size());
        auto y = summaryCard.getBottom() + sectionGap + rows * (plotCardHeight + sectionGap);
        effectiveImpulseCard->setBounds (pageMargin, y, getWidth() - 2 * pageMargin, waveformCardHeight);
        y += waveformCardHeight + sectionGap;
        effectiveRmsCard->setBounds (pageMargin, y, getWidth() - 2 * pageMargin, waveformCardHeight);
    }
}

void AnalysisComponent::visibilityChanged()
{
    refreshIfPending();
}

void AnalysisComponent::setAnalysisData (std::shared_ptr<BrirData> nextMeasurement,
                                         std::shared_ptr<adaptive::Design> nextDesign,
                                         std::shared_ptr<DesignedFilterSet> nextStaticFilters)
{
    const analysis_ui::AnalysisSnapshotIdentity current {
        measurement.get(), design.get(), staticFilters.get()
    };
    if (current.matches ({ nextMeasurement.get(), nextDesign.get(), nextStaticFilters.get() }))
        return;

    const auto measurementChanged = measurement.get() != nextMeasurement.get();
    const auto designChanged = design.get() != nextDesign.get();
    measurement = std::move (nextMeasurement);
    design = std::move (nextDesign);
    staticFilters = std::move (nextStaticFilters);
    if (measurementChanged || designChanged)
    {
        analysisDesign.reset();
        analysisDesignMeasurementSource = nullptr;
        analysisDesignBaseSource = nullptr;
        analysisDesignConditioningMode = BrirConditioningMode::original;
        analysisDesignFdwCycles = 0.0;
        analysisDesignTimeWindowMs = 0.0;
    }
    keepReferenceButton.setEnabled (false);
    refreshAnalysisConditioningControls();
    refreshEmptyState();
    ++processStateVersion;
    requestRebuild();
}

void AnalysisComponent::setDeveloperModeEnabled (bool shouldEnable)
{
    if (developerModeEnabled == shouldEnable)
        return;

    developerModeEnabled = shouldEnable;
    if (! developerModeEnabled)
    {
        for (auto card = plotCards.begin(); card != plotCards.end();)
        {
            if (isNormalAnalysisPlotTitle ((*card)->getPlotTitle()))
            {
                ++card;
                continue;
            }

            removeChildComponent (card->get());
            card = plotCards.erase (card);
        }
    }
    refreshAnalysisConditioningControls();
    refreshDeveloperPreviewCards();
    refreshParentLayout();
    resized();
    repaint();

    if (rawAnalysisResult != nullptr
        && rawAnalysisResult->isReady())
    {
        if (! isShowing())
        {
            latestDisplayGeneration.fetch_add (1);
            rebuildPendingWhileHidden = true;
            return;
        }
        if (analysisJobInFlight)
        {
            latestDisplayGeneration.fetch_add (1);
            analysisRebuildPending = true;
        }
        else
        {
            rebuildDisplayPlotsFromRawCache();
        }
    }
}


bool AnalysisComponent::canReuseAnalysisDesign() const
{
    const auto sameConditioningMode = analysisDesignConditioningMode == analysisMeasurementConditioningMode;
    const auto sameFdwCycles = analysisMeasurementConditioningMode != BrirConditioningMode::fdw
        || std::abs (analysisDesignFdwCycles - analysisMeasurementFdwCycles) <= 1.0e-9;
    const auto sameTimeWindow = analysisMeasurementConditioningMode != BrirConditioningMode::timeWindow
        || std::abs (analysisDesignTimeWindowMs - analysisMeasurementTimeWindowMs) <= 1.0e-9;

    return analysisDesign != nullptr
        && analysisDesign->isValid()
        && analysisDesignMeasurementSource == measurement.get()
        && analysisDesignBaseSource == design.get()
        && sameConditioningMode
        && sameFdwCycles
        && sameTimeWindow;
}

void AnalysisComponent::forceRefresh()
{
    analysisDesign.reset();
    analysisDesignMeasurementSource = nullptr;
    analysisDesignBaseSource = nullptr;
    analysisDesignConditioningMode = BrirConditioningMode::original;
    analysisDesignFdwCycles = 0.0;
    analysisDesignTimeWindowMs = 0.0;
    rawAnalysisResult.reset();
    rawTimePlots.reset();
    keepReferenceButton.setEnabled (false);
    clearDisplayCaches();
    rebuildPendingWhileHidden = false;
    ++processStateVersion;
    requestRebuild();
}

void AnalysisComponent::refreshIfPending()
{
    if (isShowing()
        && (rebuildPendingWhileHidden || lastBuiltProcessStateVersion != processStateVersion))
        triggerAsyncUpdate();
}

void AnalysisComponent::handleAsyncUpdate()
{
    const auto currentDisplayGeneration = latestDisplayGeneration.load();
    const auto action = analysis_ui::chooseAnalysisActivationAction ({
        isShowing(),
        rebuildPendingWhileHidden,
        lastBuiltProcessStateVersion != processStateVersion,
        analysisJobInFlight,
        ! plotCards.empty() && installedDisplayGeneration == currentDisplayGeneration,
        analysisResult.isReady() && completedDisplayGeneration == currentDisplayGeneration,
        rawAnalysisResult != nullptr && rawAnalysisResult->isReady()
            && rawAnalysisGeneration == latestAnalysisGeneration.load()
    });
    if (action == analysis_ui::AnalysisActivationAction::none)
        return;

    rebuildPendingWhileHidden = false;
    switch (action)
    {
        case analysis_ui::AnalysisActivationAction::awaitCurrentJob:
            // A hidden input change already invalidated the old result. An
            // activation only asks its completion handler for the latest work;
            // it must not invalidate a still-current job a second time.
            analysisRebuildPending = true;
            break;
        case analysis_ui::AnalysisActivationAction::keepInstalledDisplay:
            refreshParentLayout();
            resized();
            repaint();
            break;
        case analysis_ui::AnalysisActivationAction::installCompletedDisplay:
            installDisplayResultToUi();
            break;
        case analysis_ui::AnalysisActivationAction::rebuildDisplay:
            rebuildDisplayPlotsFromRawCache();
            break;
        case analysis_ui::AnalysisActivationAction::rebuildAnalysis:
            requestRebuild();
            break;
        case analysis_ui::AnalysisActivationAction::none:
            break;
    }
}

void AnalysisComponent::requestRebuild()
{
    if (! isShowing())
    {
        rebuildPendingWhileHidden = true;
        // Hidden-state changes must invalidate any previously cached result,
        // including the case where no worker is currently running.
        latestAnalysisGeneration.fetch_add (1);
        latestDisplayGeneration.fetch_add (1);
        return;
    }

    rebuildPendingWhileHidden = false;
    if (analysisJobInFlight)
    {
        // Analysis inputs are immutable snapshots, so do not interrupt a
        // running computation. Its result is discarded and the latest state
        // is coalesced into one follow-up job.
        latestAnalysisGeneration.fetch_add (1);
        latestDisplayGeneration.fetch_add (1);
        analysisRebuildPending = true;
        return;
    }

    rebuildPlots();
}

void AnalysisComponent::clearPlotCards()
{
    for (auto& card : plotCards)
        removeChildComponent (card.get());

    plotCards.clear();
    installedDisplayGeneration = 0;
}

void AnalysisComponent::clearDisplayCaches()
{
}

std::vector<double> applyDisplaySmoothing (const juce::String& plotTitle,
                                           const AnalysisSeries& rawSeries,
                                           AnalysisSmoothingMode smoothingMode)
{
    const auto& rawValues = rawValuesForSeries (rawSeries);
    if (plotTitle == "Maximum Coloration" || plotTitle == "Filter Gain" || plotTitle == "Generator Regularization"
        || ! plotSupportsFractionalOctaveSmoothing (plotTitle)
        || smoothingMode == AnalysisSmoothingMode::off
        || rawSeries.frequenciesHz.empty()
        || rawValues.size() != rawSeries.frequenciesHz.size())
    {
        return rawValues;
    }

    return smoothSeries (rawSeries.frequenciesHz, rawValues, smoothingMode);
}

AnalysisPlotData buildDisplayPlotFromRaw (const AnalysisPlotData& rawPlot,
                                          AnalysisSmoothingMode smoothingMode,
                                          const std::function<bool()>& shouldStop)
{
    auto plot = rawPlot;

    for (auto& series : plot.series)
    {
        if (shouldStop && shouldStop()) return {};
        series.valuesDb = applyDisplaySmoothing (plot.title, series, smoothingMode);
    }

    alignSpeakerRowEnvelopeForDisplay (plot);

    if (plot.title == "Original response")
    {
        plot.suggestedRangeDb = computeSuggestedRangeFromSeries (plot.series, plot.suggestedRangeDb);
        plot.lockSuggestedRangeDb = true;
    }
    else if (plot.title == "Maximum Coloration" || plot.title == "Filter Gain" || plot.title == "Generator Regularization"
             || plot.title == "Speaker Row Diagnostics")
    {
        plot.suggestedRangeDb = computeSuggestedRangeFromSeries (plot.series,
                                                                 plot.suggestedRangeDb,
                                                                 [] (const AnalysisSeries& series)
                                                                 {
                                                                     return series.defaultVisible;
                                                                 });
        plot.suggestedRangeDb = includeGuideLinesInRange (plot.suggestedRangeDb,
                                                          plot.guideLines);
        // Optional inverse/branch curves must participate in auto-fit once checked.
        plot.lockSuggestedRangeDb = false;
    }
    return plot;
}

AnalysisResult buildDisplayAnalysisResultFromRaw (const AnalysisResult& rawResult,
                                                  AnalysisSmoothingMode smoothingMode,
                                                  const std::function<bool()>& shouldStop)
{
    AnalysisResult displayResult;
    displayResult.status = rawResult.status;
    displayResult.plots.reserve (rawResult.plots.size());

    for (const auto& rawPlot : rawResult.plots)
    {
        if (shouldStop && shouldStop()) return {};
        displayResult.plots.push_back (buildDisplayPlotFromRaw (rawPlot, smoothingMode, shouldStop));
    }

    juce::Range<double> originalResponseRange;
    auto haveOriginalResponseRange = false;

    for (const auto& plot : displayResult.plots)
    {
        if (plot.title == "Original response")
        {
            originalResponseRange = plot.suggestedRangeDb;
            haveOriginalResponseRange = true;
            break;
        }
    }

    if (haveOriginalResponseRange)
    {
        for (auto& plot : displayResult.plots)
        {
            if (plot.title == "Estimate response")
            {
                plot.suggestedRangeDb = originalResponseRange;
                plot.lockSuggestedRangeDb = true;
                break;
            }
        }
    }

    return displayResult;
}

void AnalysisComponent::syncPlotCards (std::vector<AnalysisPlotData> orderedPlots)
{
    std::map<juce::String, std::unique_ptr<PlotCardComponent>> existingCards;
    for (auto& card : plotCards)
        existingCards.emplace (card->getPlotTitle(), std::move (card));
    plotCards.clear();


    for (auto& plot : orderedPlots)
    {
        std::unique_ptr<PlotCardComponent> card;
        if (auto it = existingCards.find (plot.title); it != existingCards.end())
        {
            card = std::move (it->second);
            existingCards.erase (it);
        }
        else
        {
            card = std::make_unique<PlotCardComponent>();
            addAndMakeVisible (*card);
        }

        card->setVisible(true);
        card->setPlotData (std::move (plot));
        card->setOutputSelection (outputSelection);


        plotCards.push_back (std::move (card));
    }

    for (auto& [title, unusedCard] : existingCards)
        removeChildComponent (unusedCard.get());
}

void AnalysisComponent::populatePlotCardsFromAnalysisResult()
{
    std::vector<AnalysisPlotData> orderedPlots;
    orderedPlots.reserve (analysisResult.plots.size());

    AnalysisResult displayResult;
    displayResult.plots = std::move (analysisResult.plots);

    auto takePlotByTitle = [&displayResult] (const juce::String& title) -> AnalysisPlotData
    {
        for (auto it = displayResult.plots.begin(); it != displayResult.plots.end(); ++it)
        {
            if (it->title == title)
            {
                auto plot = std::move (*it);
                displayResult.plots.erase (it);
                return plot;
            }
        }
        return {};
    };

    auto appendPlot = [&orderedPlots] (AnalysisPlotData plot)
    {
        orderedPlots.push_back (std::move (plot));
    };

    for (const auto& title : { juce::String ("Original response"),
                               juce::String ("Estimate response"),
                               juce::String ("Ipsilateral Response Error"),
                               juce::String ("Cross/Direct Ratio"),
                               juce::String ("Maximum Coloration"),
                               juce::String ("Filter Gain"),
                               juce::String ("Generator Regularization") })
    {
        auto plot = takePlotByTitle (title);
        if (plot.title.isNotEmpty())
            appendPlot (std::move (plot));
    }

    for (const auto& title : { juce::String ("Static Solver Regularization"),
                               juce::String ("Speaker Row Diagnostics"),
                               juce::String ("Raw Filter H") })
    {
        auto plot = takePlotByTitle (title);
        if (developerModeEnabled && plot.title.isNotEmpty())
            appendPlot (std::move (plot));
    }

    if (developerModeEnabled)
        for (auto& remainingPlot : displayResult.plots)
            appendPlot (std::move (remainingPlot));

    syncPlotCards (std::move (orderedPlots));
    refreshDeveloperPreviewCards();
}

void AnalysisComponent::rebuildDisplayPlotsFromRawCache()
{
    if (rawAnalysisResult == nullptr || ! rawAnalysisResult->isReady()
        || rawAnalysisGeneration != latestAnalysisGeneration.load())
    {
        if (! analysisJobInFlight)
            requestRebuild();
        return;
    }

    startDisplayBuildFromRawCache();
}

void AnalysisComponent::startDisplayBuildFromRawCache()
{
    if (rawAnalysisResult == nullptr || ! rawAnalysisResult->isReady()
        || rawAnalysisGeneration != latestAnalysisGeneration.load())
        return;

    const auto displayGeneration = latestDisplayGeneration.fetch_add (1) + 1;
    analysisJobInFlight = true;
    analysisRebuildPending = false;
    analysisPool.addJob (new DisplayJob (juce::Component::SafePointer<AnalysisComponent> (this),
                                         jobShutdown,
                                         displayGeneration,
                                         rawAnalysisResult,
                                         smoothingMode,
                                         comparisonReference,
                                         comparisonProvenance,
                                         rawTimePlots,
                                         comparisonTimePlots),
                         true);
}

void AnalysisComponent::handleDisplayBuildResult (uint64_t generation, AnalysisResult nextAnalysisResult,
                                                   std::shared_ptr<const TimePlots> timePlots)
{
    if (generation != latestDisplayGeneration.load())
    {
        analysisJobInFlight = false;
        if (isShowing() && analysisRebuildPending)
        {
            analysisRebuildPending = false;
            if (rawAnalysisResult != nullptr
                && rawAnalysisResult->isReady()
                && rawAnalysisGeneration == latestAnalysisGeneration.load())
            {
                startDisplayBuildFromRawCache();
            }
            else
            {
                rebuildPlots();
            }
        }
        else if (! isShowing())
        {
            rebuildPendingWhileHidden = true;
        }
        return;
    }

    analysisJobInFlight = false;
    analysisRebuildPending = false;
    analysisResult = std::move (nextAnalysisResult);
    displayTimePlots = std::move (timePlots);
    completedDisplayGeneration = generation;
    if (! isShowing())
    {
        rebuildPendingWhileHidden = true;
        return;
    }

    installDisplayResultToUi();
}

void AnalysisComponent::installDisplayResultToUi()
{
    keepReferenceButton.setEnabled (rawAnalysisResult != nullptr && rawAnalysisResult->isReady()
                                   && rawAnalysisGeneration == latestAnalysisGeneration.load());
    clearReferenceButton.setEnabled (comparisonReference != nullptr);
    refreshSummaryText();
    refreshDetailedDiagnosticsText();
    populatePlotCardsFromAnalysisResult();
    if (displayTimePlots != nullptr)
    { effectiveImpulseCard->setPlotData ((*displayTimePlots)[0]); effectiveRmsCard->setPlotData ((*displayTimePlots)[1]); }
    installedDisplayGeneration = completedDisplayGeneration;
    refreshDeveloperPreviewCards();
    applyOutputSelectionToPlots();
    refreshParentLayout();
    resized();
    repaint();
}

bool AnalysisComponent::needsSeparateAnalysisDesign() const
{
    if (design == nullptr)
        return false;

    if (analysisMeasurementConditioningMode != design->settings.designConditioningMode)
        return true;

    if (analysisMeasurementConditioningMode == BrirConditioningMode::fdw
        && std::abs (analysisMeasurementFdwCycles - design->settings.designFdwCycles) > 1.0e-9)
        return true;

    if (analysisMeasurementConditioningMode == BrirConditioningMode::timeWindow
        && std::abs (analysisMeasurementTimeWindowMs - design->settings.designTimeWindowMs) > 1.0e-9)
        return true;

    return false;
}

void AnalysisComponent::rebuildPlots()
{
    lastBuiltProcessStateVersion = processStateVersion;

    const auto havePlant = measurement != nullptr && design != nullptr && design->isValid();
    const auto haveFilters = staticFilters != nullptr && staticFilters->isValid();
    if (!havePlant && !haveFilters)
    {
        analysisResult = {};
        rawAnalysisResult.reset(); rawTimePlots.reset(); displayTimePlots.reset();
        keepReferenceButton.setEnabled (false);
        analysisDesign.reset();
        clearDisplayCaches();
        clearPlotCards();
        ui::setStyledEditorText (summaryEditor,
                                 juce::String::fromUTF8("분석할 XTC 결과가 없습니다."),
                                 juce::FontOptions (16.0f));
        refreshEmptyState();
        refreshDetailedDiagnosticsText();
        refreshDeveloperPreviewCards();
        refreshParentLayout();
        repaint();
        return;
    }

    startAnalysisBuild();
}

void AnalysisComponent::startAnalysisBuild()
{
    const auto havePlant = measurement != nullptr && design != nullptr && design->isValid();
    if (!havePlant && (staticFilters == nullptr || !staticFilters->isValid())) return;

    const auto requiresSeparateAnalysisDesign = havePlant && needsSeparateAnalysisDesign();
    const auto canReuseSeparateAnalysisDesign = requiresSeparateAnalysisDesign && canReuseAnalysisDesign();
    const auto reusableAnalysisDesign = canReuseSeparateAnalysisDesign
        ? analysisDesign
        : std::shared_ptr<adaptive::Design> {};
    if (! canReuseSeparateAnalysisDesign)
    {
        analysisDesign.reset();
        analysisDesignMeasurementSource = nullptr;
        analysisDesignBaseSource = nullptr;
        analysisDesignConditioningMode = BrirConditioningMode::original;
        analysisDesignFdwCycles = 0.0;
        analysisDesignTimeWindowMs = 0.0;
    }

    constexpr auto staticMode = AnalysisStaticMode::publicStatic;
    latestDisplayGeneration.fetch_add (1);
    const auto generation = latestAnalysisGeneration.fetch_add (1) + 1;
    analysisJobInFlight = true;
    analysisRebuildPending = false;

    analysisPool.addJob (new AnalysisJob (juce::Component::SafePointer<AnalysisComponent> (this),
                                          jobShutdown,
                                          generation,
                                          measurement,
                                          design,
                                          reusableAnalysisDesign,
                                          staticFilters,
                                          staticMode,
                                          canonicalMode,
                                          analysisMeasurementConditioningMode,
                                          analysisMeasurementFdwCycles,
                                          analysisMeasurementTimeWindowMs,
                                          requiresSeparateAnalysisDesign),
                         true);
}

void AnalysisComponent::handleAnalysisBuildResult (uint64_t generation,
                                                    std::shared_ptr<adaptive::Design> generatedAnalysisDesign,
                                                    AnalysisResult nextRawAnalysisResult,
                                                    bool usedSeparateAnalysisDesign,
                                                    std::shared_ptr<const TimePlots> timePlots)
{
    if (generation != latestAnalysisGeneration.load())
    {
        analysisJobInFlight = false;
        if (isShowing() && analysisRebuildPending)
        {
            analysisRebuildPending = false;
            rebuildPlots();
        }
        else if (! isShowing())
        {
            rebuildPendingWhileHidden = true;
        }
        return;
    }

    analysisJobInFlight = false;
    analysisRebuildPending = false;
    if (usedSeparateAnalysisDesign && generatedAnalysisDesign != nullptr && generatedAnalysisDesign->isValid())
    {
        analysisDesign = std::move (generatedAnalysisDesign);
        analysisDesignMeasurementSource = measurement.get();
        analysisDesignBaseSource = design.get();
        analysisDesignConditioningMode = analysisMeasurementConditioningMode;
        analysisDesignFdwCycles = analysisMeasurementFdwCycles;
        analysisDesignTimeWindowMs = analysisMeasurementTimeWindowMs;
    }

    juce::StringArray titles;
    for (const auto& plot : nextRawAnalysisResult.plots)
        titles.add (plot.title);

    nextRawAnalysisResult.status << "\nAnalysis debug: mode=Static"
                             << " | design(valid)=" << (design != nullptr && design->isValid() ? "yes" : "no")
                             << " | analysisDesign(valid)=" << (analysisDesign != nullptr && analysisDesign->isValid() ? "yes" : "no")
                             << " | staticFilters(valid)=" << (staticFilters != nullptr && staticFilters->isValid() ? "yes" : "no")
                             << " | staticVariant="
                             << (staticFilters != nullptr
                                     ? (staticFilters->staticVariant == StaticFilterVariant::publicStatic ? "public" : "none")
                                     : "null")
                             << " | plotCount=" << juce::String ((int) nextRawAnalysisResult.plots.size())
                             << "\nPlot titles: " << (titles.isEmpty() ? juce::String ("none") : titles.joinIntoString (", "));

    rawAnalysisResult = std::make_shared<const AnalysisResult> (
        std::move (nextRawAnalysisResult));
    rawAnalysisGeneration = generation;
    rawTimePlots = std::move (timePlots);
    clearDisplayCaches();

    if (! isShowing())
    {
        rebuildPendingWhileHidden = true;
        return;
    }

    startDisplayBuildFromRawCache();
}

bool AnalysisComponent::captureCurrentComparisonReference()
{
    if (rawAnalysisResult == nullptr || ! rawAnalysisResult->isReady()
        || rawAnalysisGeneration != latestAnalysisGeneration.load() || analysisJobInFlight)
        return false;
    comparisonReference = rawAnalysisResult;
    comparisonTimePlots = rawTimePlots;
    comparisonMeasurement = measurement;
    comparisonProvenance = (staticFilters != nullptr ? juce::String (generation::name (staticFilters->effectiveGenerator)) : juce::String ("Unknown generator"))
        + " / " + juce::Time::getCurrentTime().toString (true, true)
        + " / " + (measurement != nullptr ? measurement->describe() : juce::String ("exact FIR; BRIR unavailable"))
        + " / plot window " + (analysisMeasurementConditioningMode == BrirConditioningMode::timeWindow
            ? juce::String (analysisMeasurementTimeWindowMs, 1) + " ms" : juce::String ("original"));
    clearReferenceButton.setEnabled (true);
    requestComparisonDisplay();
    return true;
}

void AnalysisComponent::clearComparisonReference()
{
    if (comparisonReference == nullptr) return;
    comparisonReference.reset(); comparisonTimePlots.reset(); comparisonMeasurement.reset(); comparisonProvenance.clear();
    clearReferenceButton.setEnabled (false);
    requestComparisonDisplay();
}

void AnalysisComponent::requestComparisonDisplay()
{
    if (! isShowing())
    {
        latestDisplayGeneration.fetch_add (1);
        rebuildPendingWhileHidden = true;
    }
    else if (analysisJobInFlight)
    {
        latestDisplayGeneration.fetch_add (1);
        analysisRebuildPending = true;
    }
    else rebuildDisplayPlotsFromRawCache();
}

void AnalysisComponent::refreshSummaryText()
{
    if (staticFilters == nullptr || !staticFilters->isValid()) return;
    const auto havePlant = measurement != nullptr && design != nullptr && design->isValid();

    const auto fdrp = staticFilters == nullptr || generation::isFdrp (staticFilters->effectiveGenerator);
    juce::String summary;
    if (fdrp)
        summary = juce::String (juce::String::fromUTF8("최대 음색 변화\n")) + analysis_ui::formatMaximumColorationSummary (
            analysis_ui::summariseMaximumColoration (analysisResult));
    else
    {
        summary = juce::String (generation::name (staticFilters->effectiveGenerator))
            + juce::String::fromUTF8(" · 적용된 FIR 평가. Gamma 상한이나 평탄한 필터 포락선 제약은 없습니다.");
        for (const auto& line : juce::StringArray::fromLines (rawAnalysisResult != nullptr ? rawAnalysisResult->status : analysisResult.status))
            if (line.startsWith ("Installed FIR maximum gain:")) { summary << "\n" << line; break; }
    }
    if (!havePlant) summary << juce::String::fromUTF8("\nBRIR이 없어 귀 응답과 누화를 추정할 수 없습니다.");
    if (comparisonReference != nullptr)
        summary << juce::String::fromUTF8("\n비교 기준: ") << comparisonProvenance
                << (comparisonMeasurement == nullptr && measurement == nullptr ? juce::String::fromUTF8(" [필터만 비교 · 음향 입력 없음]")
                    : comparisonMeasurement.get() == measurement.get() ? juce::String::fromUTF8(" [같은 입력]") : juce::String::fromUTF8(" [다른 입력 · 입력 변화가 비교에 포함됨]"));
    ui::setStyledEditorText (summaryEditor, summary, juce::FontOptions (16.0f));
}

void AnalysisComponent::refreshDetailedDiagnosticsText()
{
    juce::String details;
    details << juce::String::fromUTF8("측정: ") << (measurement != nullptr ? juce::String::fromUTF8("불러옴") : juce::String::fromUTF8("불러오지 않음")) << "\n";
    details << juce::String::fromUTF8("설계: ") << (design != nullptr && design->isValid() ? juce::String::fromUTF8("준비됨") : juce::String::fromUTF8("준비 안 됨")) << "\n";
    details << juce::String::fromUTF8("XTC 우회: ") << (audioEngine.isXtcBypassed() ? juce::String::fromUTF8("켬") : juce::String::fromUTF8("끔")) << "\n";
    details << juce::String::fromUTF8("고정 필터: ")
            << (staticFilters != nullptr && staticFilters->isValid() ? juce::String::fromUTF8("준비됨") : juce::String::fromUTF8("사용 안 함"))
            << "\n";
    if (analysisResult.status.isNotEmpty())
        details << juce::String::fromUTF8("\n상세 분석 요약\n") << analysisResult.status;

    ui::setStyledEditorText (detailedDiagnosticsEditor,
                             details,
                             juce::FontOptions (16.0f));
}
void AnalysisComponent::refreshDetailsToggleText()
{
    diagnosticsToggleButton.setButtonText (diagnosticsExpanded ? juce::String::fromUTF8("상세 진단 접기")
                                                               : juce::String::fromUTF8("상세 진단 펼치기"));
}

void AnalysisComponent::refreshAnalysisConditioningControls()
{
    const auto showConditioning = developerModeEnabled && measurement != nullptr && design != nullptr && design->isValid();
    constexpr auto showFdw = false;
    const auto showTimeWindow = showConditioning && analysisMeasurementConditioningMode == BrirConditioningMode::timeWindow;

    analysisBrirLabel.setVisible (showConditioning);
    analysisBrirSelector.setVisible (showConditioning);
    analysisFdwCyclesLabel.setVisible (showFdw);
    analysisFdwCyclesSlider.setVisible (showFdw);
    analysisFdwCyclesSlider.setEnabled (showFdw);
    analysisTimeWindowLabel.setVisible (showTimeWindow);
    analysisTimeWindowSlider.setVisible (showTimeWindow);
    analysisTimeWindowSlider.setEnabled (showTimeWindow);
}

void AnalysisComponent::refreshDeveloperPreviewCards()
{
    if (effectiveImpulseCard != nullptr)
        effectiveImpulseCard->setVisible (displayTimePlots != nullptr);
    if (effectiveRmsCard != nullptr)
        effectiveRmsCard->setVisible (displayTimePlots != nullptr);
}

void AnalysisComponent::refreshParentLayout()
{
    if (auto* viewport = findParentComponentOfClass<juce::Viewport>())
        if (auto* page = viewport->getParentComponent())
            page->resized();
}

bool AnalysisComponent::shouldShowCanonicalControls() const
{
    return false;
}

void AnalysisComponent::applyOutputSelectionToPlots()
{
    for (auto& card : plotCards)
        card->setOutputSelection (outputSelection);
    if (effectiveImpulseCard != nullptr) effectiveImpulseCard->setOutputSelection (outputSelection);
    if (effectiveRmsCard != nullptr) effectiveRmsCard->setOutputSelection (outputSelection);

    resized();
    repaint();
}

std::array<int, 8> AnalysisComponent::getControlGroupWidths() const
{
    return {
        canonicalSelector.isVisible() ? 280 : 0,
        outputSelector.isVisible() ? 160 : 0,
        checkVisibleButton.isVisible() ? 84 : 0,
        uncheckVisibleButton.isVisible() ? 92 : 0,
        refreshButton.isVisible() ? 88 : 0,
        smoothingSelector.isVisible() ? 270 : 0,
        analysisBrirSelector.isVisible() ? 184 : 0,
        analysisFdwCyclesSlider.isVisible() ? 272 : (analysisTimeWindowSlider.isVisible() ? 282 : 0)
    };
}

bool AnalysisComponent::hasAnalysisSource() const noexcept
{
    return (measurement&&design&&design->isValid())||(staticFilters&&staticFilters->isValid());
}

void AnalysisComponent::refreshEmptyState()
{
    const bool haveSource=hasAnalysisSource();
    openSourceButton.setVisible(!haveSource&&!ui::usesCanonicalNavigation(*this));
    for(auto* control:std::initializer_list<juce::Component*>{&outputLabel,&outputSelector,&smoothingLabel,&smoothingSelector,
        &keepReferenceButton,&clearReferenceButton,&diagnosticsToggleButton})control->setVisible(haveSource);
    canonicalLabel.setVisible(haveSource&&shouldShowCanonicalControls());canonicalSelector.setVisible(haveSource&&shouldShowCanonicalControls());
    refreshAnalysisConditioningControls();
    if(!haveSource)
    {
        detailedDiagnosticsEditor.setVisible(false);
        for(auto& card:plotCards)card->setVisible(false);
        if(effectiveImpulseCard)effectiveImpulseCard->setVisible(false);if(effectiveRmsCard)effectiveRmsCard->setVisible(false);
        ui::setStyledEditorText(summaryEditor,juce::String::fromUTF8("분석할 XTC 결과가 없습니다."),juce::FontOptions(16.f));
    }
}

int AnalysisComponent::getSummaryCardHeight (int width) const
{
    if(!hasAnalysisSource())return 36+ui::calculateEditorHeight(summaryEditor.getText(),std::max(1,std::min(840,width)-36),juce::FontOptions(16.f),80,16,160)+(ui::usesCanonicalNavigation(*this)?0:56);
    const auto contentWidth = juce::jmax (300, width - 36);
    const auto summaryHeight = juce::jmin (maximumSummaryTextHeight,
                                           ui::calculateEditorHeight (summaryEditor.getText(),
                                                                      contentWidth,
                                                                      juce::FontOptions (16.0f),
                                                                      60,
                                                                      16,
                                                                      maximumSummaryTextHeight));
    const auto controlsHeight = analysis_ui::layoutControlGroups (juce::jmax (1, width - 36), getControlGroupWidths()).height;
    auto total = 18 + controlsHeight + 36 + 12 + summaryHeight + 10 + diagnosticsToggleHeight + 18;
    if (diagnosticsExpanded)
    {
        total += 8 + ui::calculateEditorHeight (detailedDiagnosticsEditor.getText(),
                                                contentWidth,
                                                juce::FontOptions (16.0f),
                                                150,
                                                18,
                                                280);
    }
    return juce::jmax (minimumSummaryHeight, total);
}

void AnalysisComponent::restoreStateFromStore()
{
    const auto state = appStateStore.loadAnalysisViewState();
    canonicalMode = state.sideIndex == 1 ? AnalysisCanonicalMode::outOfPhase : AnalysisCanonicalMode::inPhase;
    smoothingMode = smoothingModeFromComboId (state.smoothingModeIndex);
    analysisMeasurementConditioningMode = visibleAnalysisConditioningModeFromComboId (state.measurementGatingModeIndex + 1);
    analysisMeasurementFdwCycles = state.measurementFdwCycles;
    analysisMeasurementTimeWindowMs = state.measurementTimeWindowMs;
    canonicalSelector.setSelectedId (canonicalMode == AnalysisCanonicalMode::outOfPhase ? 2 : 1, juce::dontSendNotification);
    outputSelector.setSelectedId (1, juce::dontSendNotification);
    smoothingSelector.setSelectedId (smoothingComboId (smoothingMode), juce::dontSendNotification);
    analysisBrirSelector.setSelectedId (conditioningModeComboId (analysisMeasurementConditioningMode), juce::dontSendNotification);
    analysisFdwCyclesSlider.setValue (analysisMeasurementFdwCycles, juce::dontSendNotification);
    analysisTimeWindowSlider.setValue (analysisMeasurementTimeWindowMs, juce::dontSendNotification);
    canonicalLabel.setVisible (shouldShowCanonicalControls());
    canonicalSelector.setVisible (shouldShowCanonicalControls());
    refreshAnalysisConditioningControls();
}

void AnalysisComponent::saveStateToStore() const
{
    AnalysisViewState state;
    state.sideIndex = canonicalMode == AnalysisCanonicalMode::outOfPhase ? 1 : 0;
    state.smoothingModeIndex = smoothingComboId (smoothingMode);
    state.measurementGatingModeIndex = conditioningModeComboId (visibleAnalysisConditioningMode (analysisMeasurementConditioningMode)) - 1;
    state.measurementFdwCycles = analysisMeasurementFdwCycles;
    state.measurementTimeWindowMs = analysisMeasurementTimeWindowMs;
    appStateStore.deferAnalysisViewState (state);
}

} // namespace xtc
