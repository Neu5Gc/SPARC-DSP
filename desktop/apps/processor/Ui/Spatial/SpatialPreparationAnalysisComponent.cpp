#include "SpatialPreparationAnalysisComponent.h"
#include "SpatialMessageText.h"
#include "UiTheme.h"
#include "ResponsePlotFrame.h"
#include "Ui/Analysis/PlotNavigation.h"
#include "Ui/Analysis/AnalysisPlotPresentation.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <set>

namespace xtc
{
namespace
{
constexpr int outerMargin = 14, innerMargin = 16, cardGap = 14;
constexpr int rowHeight = 34, controlGap = 8;
constexpr int twoColumnMinimumWidth = 1400;
constexpr int headerHeight = 160;
const std::array<juce::Colour, 8> channelColours {
    juce::Colour (0xff1b6396), juce::Colour (0xffa84626), juce::Colour (0xff247846), juce::Colour (0xff7c3d98),
    juce::Colour (0xff927011), juce::Colour (0xff296f73), juce::Colour (0xff93475f), juce::Colour (0xff535dad)
};

void styleLabel (juce::Label& label, float size = ui::secondaryFontSize, bool bold = false)
{
    label.setColour (juce::Label::textColourId, ui::textColour());
    label.setFont (juce::FontOptions (size, bold ? juce::Font::bold : juce::Font::plain));
    label.setBorderSize (juce::BorderSize<int> (0));
}

juce::String legendDisplayName (const juce::String& name)
{
    const auto separator = name.lastIndexOf (" | ");
    if (separator < 0) return name;
    const auto stage = name.substring (separator + 3);
    juce::String label;
    if (stage == "original") label = juce::String::fromUTF8("원본");
    else if (stage == "corrected") label = juce::String::fromUTF8("MIMO 처리 후");
    else if (stage == "bass") label = juce::String::fromUTF8("전처리 원본");
    else if (stage == "field") label = juce::String::fromUTF8("공통 음장");
    else if (stage == "recommended") label = juce::String::fromUTF8("권장값");
    else if (stage == "specified") label = juce::String::fromUTF8("지정값");
    else return name;
    return name.substring (0, separator + 3) + label;
}

int buttonWidth (const juce::Button& button)
{
    return juce::jlimit (76, 300, 30 + (int) std::ceil (juce::Font (juce::FontOptions (ui::bodyFontSize))
        .getStringWidthFloat (button.getButtonText())));
}

int wrappedRows (const std::vector<int>& widths, int available)
{
    if (widths.empty()) return 1;
    available = std::max (100, available);
    int rows = 1, used = 0;
    for (auto width : widths)
    {
        width = std::min (available, width);
        if (used > 0 && used + controlGap + width > available) { ++rows; used = 0; }
        if (used > 0) used += controlGap;
        used += width;
    }
    return rows;
}

int channelControlsHeight (const std::vector<std::unique_ptr<juce::ToggleButton>>& buttons, int width)
{
    std::vector<int> widths;
    for (const auto& button : buttons) widths.push_back (buttonWidth (*button));
    return wrappedRows (widths, width) * (rowHeight + controlGap) - controlGap;
}

int selectionCardHeight (const std::vector<std::unique_ptr<juce::ToggleButton>>& channels,
                         int width, int stageHeight)
{
    const auto earRows = width >= 900 ? 0 : 12 + 26 + rowHeight;
    return 30 + channelControlsHeight (channels, width) + 12 + 26 + stageHeight
        + earRows + 8 + 58 + innerMargin * 2;
}

void layoutWrappedButtons (const std::vector<juce::Button*>& buttons, juce::Rectangle<int> area)
{
    int x = area.getX(), y = area.getY();
    for (auto* button : buttons)
    {
        const auto width = std::min (area.getWidth(), buttonWidth (*button));
        if (x > area.getX() && x + width > area.getRight()) { x = area.getX(); y += rowHeight + controlGap; }
        button->setBounds (x, y, width, rowHeight);
        x += width + controlGap;
    }
}
}

class SpatialPreparationAnalysisComponent::PlotCard final : public juce::Component
{
    struct CachedLegend { juce::Colour colour; juce::Path path;
        float thickness = 1.8f; bool filled = false; };
    class LegendContent final : public juce::Component
    {
    public:
        std::vector<CachedLegend> swatches;
        void paint (juce::Graphics& g) override
        {
            for (const auto& legend : swatches)
            {
                g.setColour (legend.colour);
                if (legend.filled) g.fillPath (legend.path);
                else g.strokePath (legend.path, juce::PathStrokeType (legend.thickness));
            }
        }
    };
    class LegendViewport final : public juce::Viewport
    {
    public:
        void mouseWheelMove (const juce::MouseEvent& event, const juce::MouseWheelDetails& wheel) override
        {
            const auto before = getViewPosition();
            // Call the scrolling primitive, not Viewport::mouseWheelMove: the
            // latter already forwards unhandled events. Forward exactly once
            // when clamping at an edge left the actual position unchanged.
            useMouseWheelMoveIfNeeded (event, wheel);
            if (getViewPosition() == before) Component::mouseWheelMove (event, wheel);
        }
    };
    class LegendButton final : public juce::ToggleButton
    {
    public:
        explicit LegendButton (const juce::String& text) : ToggleButton (text) {}
        std::function<void (juce::Component&)> reveal;
        void focusGained (FocusChangeType cause) override
        {
            ToggleButton::focusGained (cause);
            if (reveal) reveal (*this);
        }
    };
public:
    enum class Line { solid, dashed };
    struct Series
    {
        juce::String name;
        juce::Colour colour;
        const std::vector<double>* frequency = nullptr;
        const std::vector<float>* magnitude = nullptr;
        Line line = Line::solid;
        float thickness = 1.8f;
    };

    PlotCard (const juce::String& heading, const juce::String& help, bool delta)
        : titleText (heading), helpText (help), difference (delta)
    {
        addAndMakeVisible (navigation);
        legendViewport.setComponentID ("spatial.analysis.legend.viewport");
        legendContent.setComponentID ("spatial.analysis.legend.content");
        legendSummary.setComponentID ("spatial.analysis.legend.summary");
        styleLabel (legendSummary);
        legendViewport.setScrollBarsShown (true, false);
        legendViewport.setViewedComponent (&legendContent, false);
        addAndMakeVisible (legendViewport);
        addAndMakeVisible (legendSummary);
        navigation.onChange = [this] { rebuildCache(); repaint(); };
    }

    ~PlotCard() override
    {
        for (auto& button : legendButtons) { button->reveal = {}; button->onClick = {}; }
        legendButtons.clear();
        legendViewport.setViewedComponent (nullptr, false);
    }

    void setSeries (std::vector<Series> next, const juce::String& empty,
                    std::shared_ptr<const spatial::SpatialPreparationAnalysis> owner)
    {
        // Keep the exact snapshot alive while its curve pointers are displayed.
        snapshot = std::move (owner);
        series = std::move (next);
        for (auto& button : legendButtons) { button->reveal = {}; button->onClick = {}; }
        legendButtons.clear();
        for (const auto& item : series)
        {
            const auto inserted = visibility.emplace (item.name, true);
            auto button = std::make_unique<LegendButton> (legendDisplayName (item.name));
            button->setComponentID ("spatial.analysis.curve." + item.name);
            button->setToggleState (inserted.first->second, juce::dontSendNotification);
            button->getProperties().set ("sparc.plotLegend", true);
            button->setColour (juce::ToggleButton::textColourId, ui::textColour());
            button->setColour (juce::ToggleButton::tickColourId, item.colour);
            button->setTooltip (juce::String::fromUTF8("이 응답만 표시하거나 숨깁니다. 자동 Y축은 현재 주파수 범위에서 선택한 응답에 맞춥니다."));
            button->onClick = [this, name = item.name, control = button.get()]
            {
                visibility[name] = control->getToggleState();
                rebuildCache();
                repaint();
            };
            button->reveal = [this] (juce::Component& control) { revealLegend (control); };
            legendContent.addAndMakeVisible (*button);
            legendButtons.push_back (std::move (button));
        }
        emptyMessage = empty;
        rebuildCache();
        repaint();
    }

    void setHelp (const juce::String& help)
    {
        if (helpText == help) return;
        helpText = help;
        repaint();
    }

    int getPreferredHeight (int width) const
    {
        const auto rows = legendRows (legendContentWidth (width - innerMargin * 2));
        return std::clamp(width/3,480,720) + std::min (4, rows) * 28 + (rows > 0 ? 24 : 0) + axisUnitHeight;
    }

    void resized() override
    { if (cachedLayout != getLocalBounds()) { cachedLayout = getLocalBounds(); rebuildCache(); } }
    void mouseWheelMove (const juce::MouseEvent& event, const juce::MouseWheelDetails& wheel) override
    { if (! navigation.wheel (event, wheel, plotBounds.toNearestInt())) Component::mouseWheelMove (event, wheel); }
    void mouseDown (const juce::MouseEvent& event) override { navigation.beginDrag (event, plotBounds.toNearestInt()); }
    void mouseDrag (const juce::MouseEvent& event) override { navigation.drag (event, plotBounds.toNearestInt()); }
    void mouseDoubleClick (const juce::MouseEvent& event) override
    { if (plotBounds.toNearestInt().expanded (56, 28).contains (event.getPosition())) navigation.reset(); }

    void paint (juce::Graphics& g) override
    {
        ui::paintCard (g, getLocalBounds());
        g.setFont (juce::FontOptions (22.0f, juce::Font::bold));
        ui::drawText (g, titleText, titleBounds, juce::Justification::centredLeft, true);
        g.setFont (juce::FontOptions (ui::secondaryFontSize));
        ui::drawFittedText (g, helpText, helpBounds, juce::Justification::topLeft, 2, 1.0f);

        if (plotBounds.isEmpty()) return;
        frame.drawGrid (g);
        {
            juce::Graphics::ScopedSaveState clipping (g);
            g.reduceClipRegion (plotBounds.toNearestInt());
            for (const auto& curve : pathCache)
            {
                g.setColour (curve.colour);
                if (curve.filled) g.fillPath (curve.path);
                else g.strokePath (curve.path, juce::PathStrokeType (curve.thickness));
            }
        }
        frame.drawLabels (g);
        g.setColour (ui::textColour());
        g.setFont (juce::FontOptions (ui::captionFontSize));
        ui::drawText (g, difference ? "Delta dB" : "dB",
                      axisUnitBounds, juce::Justification::centredLeft, false);
        g.setFont (juce::FontOptions (ui::secondaryFontSize));
        ui::drawText (g, juce::String::fromUTF8("주파수 (Hz)"), axisBounds, juce::Justification::centred, false);
        if (pathCache.empty())
            ui::drawFittedText (g, series.empty() ? emptyMessage : juce::String::fromUTF8("표시할 응답이 없습니다. 위에서 응답을 선택하거나 주파수 보기를 초기화하세요."), plotBounds.toNearestInt().reduced (24),
                               juce::Justification::centred, 5, 1.0f);
    }

private:
    struct CachedCurve { juce::Colour colour; juce::Path path; float thickness = 1.8f; bool filled = false; };

    static juce::Path styledPath (const juce::Path& source, Line line, float thickness)
    {
        if (line == Line::solid) return source;
        juce::Path destination;
        const float dash[] { 7.0f, 4.0f };
        juce::PathStrokeType (thickness).createDashedStroke (destination, source, dash, 2);
        return destination;
    }

    int legendWidth (const Series& item, int width) const
    {
        return std::min (width, 76 + (int) std::ceil (juce::Font (juce::FontOptions (ui::bodyFontSize))
            .getStringWidthFloat (legendDisplayName (item.name))));
    }

    int legendRows (int width) const
    {
        std::vector<int> widths;
        for (const auto& item : series) widths.push_back (legendWidth (item, width));
        return series.empty() ? 0 : wrappedRows (widths, width);
    }

    int legendContentWidth (int width) const
    { return std::max (100, width - legendViewport.getScrollBarThickness()); }

    void revealLegend (juce::Component& control)
    {
        // Each button receives focusGained, including Tab moves between two
        // legend children. A parent child-focus callback would miss those.
        for (auto* parent = control.getParentComponent(); parent != nullptr; parent = parent->getParentComponent())
            if (auto* viewport = dynamic_cast<juce::Viewport*> (parent))
                if (auto* content = viewport->getViewedComponent(); content != nullptr && content->isParentOf (&control))
                {
                    const auto target = content->getLocalArea (&control, control.getLocalBounds());
                    const auto visible = viewport->getViewArea();
                    int y = visible.getY();
                    if (target.getY() < visible.getY()) y = target.getY();
                    else if (target.getBottom() > visible.getBottom()) y = target.getBottom() - visible.getHeight();
                    viewport->setViewPosition (viewport->getViewPositionX(), y);
                }
    }

    void rebuildCache()
    {
        pathCache.clear(); legendContent.swatches.clear();
        auto area = getLocalBounds().reduced (innerMargin);
        titleBounds = area.removeFromTop (30);
        navigation.setBounds (area.removeFromTop (34));
        helpBounds = area.removeFromTop (44);
        area.removeFromTop (6);
        const int contentWidth = legendContentWidth (area.getWidth());
        const int rows = legendRows (contentWidth);
        legendSummary.setVisible (rows > 0);
        legendViewport.setVisible (rows > 0);
        legendSummary.setBounds (area.removeFromTop (rows > 0 ? 24 : 0));
        const auto shown = std::count_if (series.begin(), series.end(), [this] (const auto& item) { return visibility.at (item.name); });
        legendSummary.setText (juce::String::fromUTF8("응답 표시 ") + juce::String ((int) shown) + " / "
            + juce::String ((int) series.size()), juce::dontSendNotification);
        legendViewport.setBounds (area.removeFromTop (std::min (4, rows) * 28));
        legendContent.setSize (contentWidth, rows * 28);
        int legendX = 0, legendY = 0;
        size_t legendIndex = 0;
        for (const auto& item : series)
        {
            const auto width = legendWidth (item, contentWidth);
            if (legendX > 0 && legendX + width > contentWidth)
            { legendX = 0; legendY += 28; }
            juce::Path swatch;
            swatch.startNewSubPath ((float) (legendX + width - 32), (float) legendY + 13.0f);
            swatch.lineTo ((float) (legendX + width - 4), (float) legendY + 13.0f);
            const auto shown = visibility.at (item.name);
            legendContent.swatches.push_back ({ item.colour.withAlpha (shown ? 1.0f : 0.25f), styledPath (swatch, item.line, item.thickness),
                item.thickness, item.line != Line::solid });
            legendButtons[legendIndex++]->setBounds (legendX, legendY, std::max (0, width - 36), 26);
            legendX += width + controlGap;
        }
        legendContent.repaint();
        area.removeFromTop (8);
        axisUnitBounds = area.removeFromTop (axisUnitHeight);
        axisBounds = area.removeFromBottom (24);
        area.removeFromBottom (24);
        area.removeFromLeft (58);
        area.removeFromRight (14);
        plotBounds = area.toFloat();
        if (plotBounds.getWidth() <= 0 || plotBounds.getHeight() <= 0) return;

        // Fit only checked curves in the current X view. Do not force ordinary
        // transfer magnitudes to include 0 dB; keep zero for difference plots.
        {
            double minimum = std::numeric_limits<double>::infinity();
            double maximum = -std::numeric_limits<double>::infinity();
            const auto xRange = navigation.xRange();
            const auto includeValue = [&] (double value)
            { minimum = std::min (minimum, value); maximum = std::max (maximum, value); };
            for (const auto& item : series)
                if (visibility.at (item.name) && item.frequency != nullptr && item.magnitude != nullptr)
                    for (size_t i = 0; i < std::min (item.frequency->size(), item.magnitude->size()); ++i)
                    {
                        if (std::isfinite ((*item.magnitude)[i]) && std::isfinite ((*item.frequency)[i])
                            && (*item.frequency)[i] >= xRange.getStart() * (1.0 - 1.0e-9)
                            && (*item.frequency)[i] <= xRange.getEnd() * (1.0 + 1.0e-9))
                            includeValue ((*item.magnitude)[i]);
                        // A narrow view can lie between sampled bins. Fit the
                        // same log-frequency line segments that are drawn.
                        if (i == 0) continue;
                        const auto f0 = (*item.frequency)[i - 1], f1 = (*item.frequency)[i];
                        const auto y0 = (*item.magnitude)[i - 1], y1 = (*item.magnitude)[i];
                        if (! std::isfinite (f0) || ! std::isfinite (f1) || f0 <= 0.0 || f1 <= f0
                            || ! std::isfinite (y0) || ! std::isfinite (y1)) continue;
                        for (auto edge : { xRange.getStart(), xRange.getEnd() })
                            if (f0 < edge && f1 > edge)
                            {
                                const auto fraction = std::log (edge / f0) / std::log (f1 / f0);
                                includeValue (y0 + fraction * (y1 - y0));
                            }
                    }
            if (! std::isfinite (minimum) || ! std::isfinite (maximum))
            { minimum = difference ? -3.0 : -60.0; maximum = difference ? 3.0 : -48.0; }
            if (difference)
            {
                maximum = std::max (3.0, std::max (std::abs (minimum), std::abs (maximum)) * 1.1);
                minimum = -maximum;
            }
            else
            {
                const auto centre = minimum + (maximum - minimum) * 0.5;
                const auto halfSpan = std::max (3.0, (maximum - minimum) * 0.6);
                minimum = centre - halfSpan;
                maximum = centre + halfSpan;
            }
            navigation.setDefaults ({ 20.0, 20000.0 }, { minimum, maximum });
        }
        frame.set (plotBounds, navigation.xRange(), navigation.yRange(), ui::ResponsePlotFrame::XScale::frequency);
        const auto xFor = [this] (double frequency)
        { return frame.x (frequency); };
        const auto yFor = [this] (double value) { return frame.y (value); };

        for (const auto& item : series)
        {
            if (! visibility.at (item.name) || item.frequency == nullptr || item.magnitude == nullptr) continue;
            juce::Path curve;
            bool hasPoint = false;
            for (size_t i = 0; i < std::min (item.frequency->size(), item.magnitude->size()); ++i)
            {
                const auto frequency = (*item.frequency)[i];
                const auto magnitude = (*item.magnitude)[i];
                if (! std::isfinite (frequency) || ! std::isfinite (magnitude) || frequency < 20.0 || frequency > 20000.0)
                { hasPoint = false; continue; }
                // Clip the real path at the plot bounds; clamping each sample
                // would draw a false horizontal response along the axis edge.
                const auto x = xFor (frequency), y = yFor (magnitude);
                if (hasPoint) curve.lineTo (x, y); else curve.startNewSubPath (x, y);
                hasPoint = true;
            }
            if (! curve.isEmpty()) pathCache.push_back ({ item.colour, styledPath (curve, item.line, item.thickness), item.thickness,
                                                        item.line != Line::solid });
        }
    }

    analysis_ui::PlotNavigation navigation { true, 0.1 };
    juce::String titleText, helpText, emptyMessage;
    bool difference = false;
    std::shared_ptr<const spatial::SpatialPreparationAnalysis> snapshot;
    std::vector<Series> series;
    std::map<juce::String, bool> visibility;
    LegendContent legendContent;
    LegendViewport legendViewport;
    juce::Label legendSummary;
    std::vector<std::unique_ptr<LegendButton>> legendButtons;
    std::vector<CachedCurve> pathCache;
    ui::ResponsePlotFrame frame;
    juce::Rectangle<int> cachedLayout;
    static constexpr int axisUnitHeight = 20;
    juce::Rectangle<int> titleBounds, helpBounds, axisBounds, axisUnitBounds;
    juce::Rectangle<float> plotBounds;
};

SpatialPreparationAnalysisComponent::SpatialPreparationAnalysisComponent()
{
    setComponentID ("spatial.preparationAnalysis");
    original.setButtonText (juce::String::fromUTF8("원본"));
    corrected.setButtonText (juce::String::fromUTF8("MIMO 처리 후"));
    bass.setButtonText (juce::String::fromUTF8("전처리 원본"));
    field.setButtonText (juce::String::fromUTF8("공통 음장"));
    leftEar.setButtonText (juce::String::fromUTF8("왼쪽 귀"));
    rightEar.setButtonText (juce::String::fromUTF8("오른쪽 귀"));

    title.setText (juce::String::fromUTF8("BRIR 준비 · 지연 비교"), juce::dontSendNotification);
    description.setText (juce::String::fromUTF8("BRIR 입력 · 처리 단계 · 지연 비교"), juce::dontSendNotification);
    title.setTooltip(juce::String::fromUTF8("왼쪽 ‘공간 구성’에서 BRIR을 준비하면 이 보고서에 응답과 지연 분석을 표시합니다."));
    channelHeading.setText (juce::String::fromUTF8("채널"), juce::dontSendNotification);
    stageHeading.setText (juce::String::fromUTF8("준비 단계"), juce::dontSendNotification);
    earHeading.setText (juce::String::fromUTF8("BRIR 귀 채널"), juce::dontSendNotification);
    selectionHelp.setText (juce::String::fromUTF8("범례를 눌러 응답을 표시하거나 숨기세요. 색은 단계, 실선은 왼쪽 귀, 점선은 오른쪽 귀입니다. 자동 Y축은 현재 범위의 선택 곡선에 맞춥니다."), juce::dontSendNotification);
    for (auto* label : { &title, &description, &status, &channelHeading, &stageHeading, &earHeading, &selectionHelp })
    { addAndMakeVisible (*label); styleLabel (*label); }
    styleLabel (title, 24.0f, true);
    for (auto* label : { &channelHeading, &stageHeading, &earHeading }) styleLabel (*label, ui::bodyFontSize, true);
    status.setComponentID ("spatial.preparationAnalysis.status");
    for (auto* button : { &original, &bass, &corrected, &field, &leftEar, &rightEar })
    {
        addAndMakeVisible (*button);
        button->setToggleState (true, juce::dontSendNotification);
        button->setColour (juce::ToggleButton::textColourId, ui::textColour());
        button->onClick = [this] { selectionChanged(); };
    }
    original.setComponentID ("spatial.preparationAnalysis.stage.original");
    corrected.setComponentID ("spatial.preparationAnalysis.stage.corrected");
    bass.setComponentID ("spatial.preparationAnalysis.stage.bass");
    field.setComponentID ("spatial.preparationAnalysis.stage.field");
    leftEar.setComponentID ("spatial.preparationAnalysis.ear.left");
    rightEar.setComponentID ("spatial.preparationAnalysis.ear.right");
    original.setTooltip (juce::String::fromUTF8("가져온 원본 응답입니다. 곡선별 레벨 정규화를 하지 않습니다."));
    corrected.setTooltip (juce::String::fromUTF8("전처리 원본에 선택한 소스 MIMO를 적용한 실제 응답입니다. MIMO를 끄면 전처리 원본과 같습니다."));
    bass.setTooltip (juce::String::fromUTF8("공통 앞부분 제거, 직접음 정렬, 저음 대체와 소스 감쇠를 적용한 원본입니다. 소스 MIMO 적용 전입니다."));

    field.setTooltip (juce::String::fromUTF8("MIMO 처리 후 응답을 사용한 HRIR·직접음·방 응답의 공통 음장입니다."));

    omniPlot = std::make_unique<PlotCard> (juce::String::fromUTF8("ORIR | 원본 · 전처리 원본 · MIMO 처리 후"),
        juce::String::fromUTF8("선택한 채널의 무지향 기준 응답입니다. 원본과 보정 후는 같은 실제 레벨 척도를 사용합니다."), false);
    brirPlot = std::make_unique<PlotCard> (juce::String::fromUTF8("BRIR / 음장 | 원본 → 전처리 원본 → MIMO 처리 후 → 공통 음장"),
        juce::String::fromUTF8("Ear L / Ear R은 양쪽 귀 응답입니다. 같은 척도로 겹쳐 보며, 크기만으로 시간이나 위상을 알 수는 없습니다."), false);
    latencyPlot = std::make_unique<PlotCard> (juce::String::fromUTF8("XTC 지연 | 권장값과 지정값"),
        juce::String::fromUTF8("XTC 전달 크기: Ear L/R 입력 → FL/FR 스피커 출력. 색은 지연 선택값, 점선은 오른쪽 귀입니다."), false);
    differencePlot = std::make_unique<PlotCard> (juce::String::fromUTF8("XTC 지연 | 응답 크기 차이"),
        juce::String::fromUTF8("같은 귀 입력 / 스피커 출력 경로의 지정값−권장값(dB)입니다. 0은 크기가 같다는 뜻이며 위상이나 지연이 같다는 뜻은 아닙니다."), true);
    omniPlot->setComponentID ("spatial.preparationAnalysis.orir");
    brirPlot->setComponentID ("spatial.preparationAnalysis.brir");
    latencyPlot->setComponentID ("spatial.preparationAnalysis.delayMagnitude");
    differencePlot->setComponentID ("spatial.preparationAnalysis.delayDifference");
    for (auto* plot : { omniPlot.get(), brirPlot.get(), latencyPlot.get(), differencePlot.get() }) addAndMakeVisible (*plot);
    report.setComponentID ("spatial.preparationAnalysis.report");
    report.setMultiLine (true);
    report.setReadOnly (true);
    report.setScrollbarsShown (true);
    report.setFont (juce::FontOptions (ui::secondaryFontSize));
    ui::applyEditableTextColours (report, ui::cardColour());
    addAndMakeVisible (report);
    openSourceButton.setButtonText(juce::String::fromUTF8("BRIR 준비 열기…"));
    openSourceButton.setComponentID("spatial.preparationAnalysis.openSource");ui::stylePrimaryButton(openSourceButton);
    addChildComponent(openSourceButton);
    openSourceButton.onClick=[this]{if(!ui::usesCanonicalNavigation(*this)&&onOpenSourceRequested)onOpenSourceRequested();};
    setStatus (juce::String::fromUTF8("준비 분석이 없습니다."));
    rebuildPlots();
}

SpatialPreparationAnalysisComponent::~SpatialPreparationAnalysisComponent() = default;

void SpatialPreparationAnalysisComponent::setData (std::shared_ptr<const spatial::SpatialPreparationAnalysis> next)
{
    if (data == next) return;
    data = std::move (next);
    description.setText(hasResponseData()?juce::String::fromUTF8("채널과 준비 단계를 선택해 비교하세요. 저장된 분석 자료를 사용하며 재생을 바꾸지 않습니다.")
        :juce::String::fromUTF8("BRIR을 가져와 준비한 뒤 응답과 지연을 분석할 수 있습니다."),juce::dontSendNotification);
    rebuildChannelControls();
    if (data != nullptr)
    {
        const auto error = spatial::spatialErrorText (data->error, "현재 입력과 지연 설정을 분석하지 못했습니다.");
        const auto details = spatial::spatialReportText (data->report);
        report.setText (error.isEmpty() ? details : error + "\n\n" + details, false);
        if (error.isNotEmpty()) setStatus (juce::String::fromUTF8("분석 불가: ") + error);
        else if (data->hasLatencyComparison)
            setStatus (juce::String::fromUTF8("권장 모델링 지연 ") + juce::String (data->recommendedModellingMs, 2)
                + juce::String::fromUTF8(" ms | 지정값 ") + juce::String (data->selectedModellingMs, 2)
                + juce::String::fromUTF8(" ms.\n전체 필터 기준 지연 ") + juce::String(data->recommendedTotalReferenceMs,2)
                + " / " + juce::String(data->selectedTotalReferenceMs,2) + juce::String::fromUTF8(" ms · BRIR 앞부분 포함 입력 기준 ")
                + juce::String(data->sourcePreparationDelayMs,2) + juce::String::fromUTF8(" ms는 따로 더하지 않습니다."));
        else setStatus (data->hasField
            ? juce::String::fromUTF8("입력과 공통 음장 응답을 분석했습니다. 출력 게인, 헤드폰 EQ와 물리 XTC는 포함하지 않습니다.")
            : juce::String::fromUTF8("입력 응답을 분석했습니다. 비교 자료가 있으면 XTC 지연 비교를 표시합니다."));
    }
    else
    {
        report.clear();
        setStatus (juce::String::fromUTF8("준비 분석이 없습니다. 렌더러에서 현재 입력과 지연 설정을 분석하세요."));
    }
    rebuildPlots();
    resized();
    if (onContentHeightChanged) onContentHeightChanged();
}

void SpatialPreparationAnalysisComponent::setStatus (const juce::String& text)
{
    status.setText (text, juce::dontSendNotification);
    status.setTooltip (text);
    if(!hasResponseData()){resized();if(onContentHeightChanged)onContentHeightChanged();}
}

void SpatialPreparationAnalysisComponent::rebuildChannelControls()
{
    std::set<juce::String> selected, previous;
    for (const auto& button : channelButtons)
    {
        previous.insert (button->getButtonText());
        if (button->getToggleState()) selected.insert (button->getButtonText());
    }
    channelButtons.clear();
    if (data == nullptr) return;
    bool hasFront = false;
    for (const auto& channel : data->channels) hasFront = hasFront || channel.id == "FL" || channel.id == "FR";
    for (const auto& channel : data->channels)
    {
        auto button = std::make_unique<juce::ToggleButton> (channel.id);
        button->setComponentID ("spatial.preparationAnalysis.channel." + channel.id);
        button->setTooltip (juce::String::fromUTF8("응답 겹쳐 보기: ") + channel.id + juce::String::fromUTF8(". 여러 채널을 함께 선택할 수 있습니다."));
        button->setColour (juce::ToggleButton::textColourId, ui::textColour());
        const auto isNew = previous.find (channel.id) == previous.end();
        button->setToggleState (selected.count (channel.id) > 0 || (isNew && (channel.id == "FL" || channel.id == "FR"
            || (! hasFront && channelButtons.empty() && previous.empty()))), juce::dontSendNotification);
        button->onClick = [this] { selectionChanged(); };
        addAndMakeVisible (*button);
        channelButtons.push_back (std::move (button));
    }
}

void SpatialPreparationAnalysisComponent::selectionChanged()
{
    rebuildPlots();
    resized();
    if (onContentHeightChanged) onContentHeightChanged();
}

void SpatialPreparationAnalysisComponent::rebuildPlots()
{
    using Series = PlotCard::Series;
    using Line = PlotCard::Line;
    std::vector<Series> omni, brir, latency, difference;
    field.setEnabled(data&&data->hasField);
    latencyPlot->setHelp (juce::String::fromUTF8("XTC 전달 크기: Ear L/R 입력 → FL/FR 스피커 출력. 색은 지연 선택값, 점선은 오른쪽 귀입니다."));
    if (data != nullptr)
    {
        for (size_t i = 0; i < data->channels.size() && i < channelButtons.size(); ++i)
        {
            if (! channelButtons[i]->getToggleState()) continue;
            const auto& channel = data->channels[i];
            const auto colour = channelColours[i % channelColours.size()];
            const auto originalColour = colour.interpolatedWith (juce::Colour (0xff727986), 0.55f);
            const auto finalColour = colour.withRotatedHue (0.12f);
            const auto add = [&] (std::vector<Series>& curves, const juce::String& name, const std::vector<float>& magnitude,
                                 Line line, juce::Colour curveColour, float thickness = 1.8f)
            {
                if (! magnitude.empty() && ! channel.frequencyHz.empty())
                    curves.push_back ({ name, curveColour, &channel.frequencyHz, &magnitude, line, thickness });
            };
            if (original.getToggleState()) add (omni, channel.id + " | original", channel.originalOmniDb, Line::solid, originalColour);
            if (bass.getToggleState()) add (omni, channel.id + " | bass", channel.effectiveOmniDb, Line::solid, colour.withRotatedHue (0.12f));
            if (corrected.getToggleState()) add (omni, channel.id + " | corrected", channel.correctedOmniDb, Line::solid, colour);
            for (int ear = 0; ear < 2; ++ear)
            {
                if (! (ear == 0 ? leftEar : rightEar).getToggleState()) continue;
                const auto name = channel.id + (ear == 0 ? " | Ear L | " : " | Ear R | ");
                const auto line = ear == 0 ? Line::solid : Line::dashed;
                if (original.getToggleState()) add (brir, name + "original", channel.originalBrirDb[(size_t) ear], line, originalColour);
                if (bass.getToggleState()) add (brir, name + "bass", channel.bassBrirDb[(size_t) ear], line, finalColour);
                if (corrected.getToggleState()) add (brir, name + "corrected", channel.correctedBrirDb[(size_t) ear], line, colour);
                if (field.getToggleState()&&data->hasField) add (brir, name + "field", channel.fieldBrirDb[(size_t)ear], line, colour.withRotatedHue (0.28f));
            }
        }
        if (data->hasLatencyComparison)
        {
            for (const auto& path : data->latencyPaths)
            {
                if (path.inputEar != 0 && path.inputEar != 1) continue;
                if (! (path.inputEar == 0 ? leftEar : rightEar).getToggleState()) continue;
                const auto colour = channelColours[path.speakerId == "FR" ? 1u : 0u];
                const auto name = juce::String (path.inputEar == 0 ? "Ear L -> " : "Ear R -> ") + path.speakerId;
                const auto line = path.inputEar == 0 ? Line::solid : Line::dashed;
                if (! path.recommendedMagnitudeDb.empty())
                    latency.push_back ({ name + " | recommended", colour.interpolatedWith (juce::Colour (0xff727986), 0.55f), &path.frequencyHz, &path.recommendedMagnitudeDb, line, 1.8f });
                if (! path.selectedMagnitudeDb.empty())
                    latency.push_back ({ name + " | specified", colour, &path.frequencyHz, &path.selectedMagnitudeDb, line, 1.8f });
                if (! path.differenceDb.empty())
                    difference.push_back ({ name, colour, &path.frequencyHz, &path.differenceDb, line, 1.8f });
            }
            latencyPlot->setHelp (juce::String::fromUTF8("권장값 ") + juce::String (data->recommendedModellingMs, 2) + juce::String::fromUTF8(" ms / 지정값 ")
                + juce::String (data->selectedModellingMs, 2) + juce::String::fromUTF8(" ms. Ear L/R 입력 → FL/FR 출력. 왼쪽 귀는 실선, 오른쪽 귀는 점선이며 색은 지연 선택값입니다."));
        }
    }
    const auto empty = data == nullptr ? juce::String::fromUTF8("렌더러에서 응답을 가져오고 음장을 적용하면 진단을 표시합니다.")
        : juce::String::fromUTF8("채널과 해당 준비 단계를 선택하세요. 응답을 보려면 입력 파일도 지정해야 합니다.");
    omniPlot->setSeries (std::move (omni), empty, data);
    brirPlot->setSeries (std::move (brir), empty, data);
    const auto delayEmpty = data&&data->hasField?juce::String::fromUTF8("물리 XTC 설계는 공통 음장과 별개입니다. 스피커 XTC · 보정에서 필터를 확인하세요."):data == nullptr || ! data->hasLatencyComparison
        ? juce::String::fromUTF8("FL/FR 입력 BRIR을 사용한 헤드폰 XTC 공간 시뮬레이션을 분석하면 모델링 지연을 비교할 수 있습니다.")
        : juce::String::fromUTF8("귀 입력을 하나 이상 선택하면 XTC 지연 비교를 표시합니다.");
    latencyPlot->setSeries (std::move (latency), delayEmpty, data);
    differencePlot->setSeries (std::move (difference), delayEmpty, data);
}

bool SpatialPreparationAnalysisComponent::hasResponseData() const noexcept
{return data&&(!data->channels.empty()||data->hasLatencyComparison);}

int SpatialPreparationAnalysisComponent::emptyHeaderHeight(int width) const
{
    const int textWidth=std::max(1,std::min(840,width-outerMargin*2)-innerMargin*2);
    const auto height=[&](const juce::Label& label)
    {return std::max(24,(int)std::ceil(ui::calculateTextHeight(label.getText(),(float)textWidth,label.getFont(),ui::textColour()))+8);};
    return innerMargin*2+34+6+height(description)+6+height(status)+(ui::usesCanonicalNavigation(*this)?0:56);
}

int SpatialPreparationAnalysisComponent::getPreferredContentHeight (int width) const
{
    if(!hasResponseData())return outerMargin*2+emptyHeaderHeight(width);
    const auto contentWidth = std::max (300, width - outerMargin * 2);
    const auto controlsWidth = contentWidth - innerMargin * 2;
    const auto stageWidth = controlsWidth >= 900 ? controlsWidth - 260 : controlsWidth;
    const auto stageRows = wrappedRows ({ buttonWidth (original), buttonWidth (bass), buttonWidth (corrected), buttonWidth (field) }, stageWidth);
    const auto selectionHeight = selectionCardHeight (channelButtons, controlsWidth, stageRows * (rowHeight + controlGap) - controlGap);
    const auto columns = width >= twoColumnMinimumWidth ? 2 : 1;
    const auto cardWidth = (contentWidth - (columns - 1) * cardGap) / columns;
    const std::array<PlotCard*, 4> plots { omniPlot.get(), brirPlot.get(), latencyPlot.get(), differencePlot.get() };
    const size_t plotCount = data && data->hasLatencyComparison ? 4 : 2;
    int plotsHeight = 0;
    for (size_t i = 0; i < plotCount; i += columns)
    {
        auto row = plots[i]->getPreferredHeight (cardWidth);
        if (columns == 2) row = std::max (row, plots[i + 1]->getPreferredHeight (cardWidth));
        plotsHeight += row + cardGap;
    }
    return outerMargin * 2 + headerHeight + selectionHeight + 198 + cardGap * 2 + plotsHeight;
}

void SpatialPreparationAnalysisComponent::resized()
{
    auto area = getLocalBounds().reduced (outerMargin);
    const bool haveData=hasResponseData();
    for(auto* control:std::initializer_list<juce::Component*>{&channelHeading,&stageHeading,&earHeading,&selectionHelp,
        &original,&bass,&corrected,&field,&leftEar,&rightEar,&report,omniPlot.get(),brirPlot.get()})control->setVisible(haveData);
    for(auto& control:channelButtons)control->setVisible(haveData);
    openSourceButton.setVisible(!haveData&&!ui::usesCanonicalNavigation(*this));
    if(!haveData)
    {
        latencyPlot->setVisible(false);differencePlot->setVisible(false);selectionCard={};reportCard={};
        area.setWidth(std::min(840,area.getWidth()));headerCard=area.removeFromTop(emptyHeaderHeight(getWidth()));
        auto header=headerCard.reduced(innerMargin);title.setBounds(header.removeFromTop(34));header.removeFromTop(6);
        const auto height=[&](const juce::Label& label){return std::max(24,(int)std::ceil(ui::calculateTextHeight(label.getText(),(float)std::max(1,header.getWidth()),label.getFont(),ui::textColour()))+8);};
        description.setBounds(header.removeFromTop(height(description)));header.removeFromTop(6);
        status.setBounds(header.removeFromTop(height(status)));header.removeFromTop(12);
        openSourceButton.setBounds(openSourceButton.isVisible()?header.removeFromTop(44).removeFromLeft(std::min(240,header.getWidth())):juce::Rectangle<int>{});
        return;
    }
    headerCard = area.removeFromTop (headerHeight);
    auto header = headerCard.reduced (innerMargin);
    title.setBounds (header.removeFromTop (34));
    header.removeFromTop (6);
    description.setBounds (header.removeFromTop (34));
    header.removeFromTop (6);
    status.setBounds (header);
    area.removeFromTop (cardGap);

    const auto controlsWidth = area.getWidth() - innerMargin * 2;
    const auto channelHeight = channelControlsHeight (channelButtons, controlsWidth);
    const auto stageWidth = controlsWidth >= 900 ? controlsWidth - 260 : controlsWidth;
    const auto stageHeight = wrappedRows ({ buttonWidth (original), buttonWidth (bass), buttonWidth (corrected), buttonWidth (field) }, stageWidth)
        * (rowHeight + controlGap) - controlGap;
    const auto selectionHeight = selectionCardHeight (channelButtons, controlsWidth, stageHeight);
    selectionCard = area.removeFromTop (selectionHeight);
    auto controls = selectionCard.reduced (innerMargin);
    channelHeading.setBounds (controls.removeFromTop (30));
    std::vector<juce::Button*> channels;
    for (const auto& button : channelButtons) channels.push_back (button.get());
    layoutWrappedButtons (channels, controls.removeFromTop (channelHeight));
    controls.removeFromTop (12);
    if (controlsWidth >= 900)
    {
        auto headings = controls.removeFromTop (26);
        stageHeading.setBounds (headings.removeFromLeft (stageWidth));
        earHeading.setBounds (headings.removeFromRight (248));
        auto options = controls.removeFromTop (stageHeight);
        layoutWrappedButtons ({ &original, &bass, &corrected, &field }, options.removeFromLeft (stageWidth));
        layoutWrappedButtons ({ &leftEar, &rightEar }, options.removeFromRight (248));
    }
    else
    {
        stageHeading.setBounds (controls.removeFromTop (26));
        layoutWrappedButtons ({ &original, &bass, &corrected, &field }, controls.removeFromTop (stageHeight));
        controls.removeFromTop (12);
        earHeading.setBounds (controls.removeFromTop (26));
        layoutWrappedButtons ({ &leftEar, &rightEar }, controls.removeFromTop (rowHeight));
    }
    controls.removeFromTop (8);
    selectionHelp.setBounds (controls.removeFromTop (58));
    area.removeFromTop (cardGap);
    const auto columns = getWidth() >= twoColumnMinimumWidth ? 2 : 1;
    const auto cardWidth = (area.getWidth() - (columns - 1) * cardGap) / columns;
    const std::array<PlotCard*, 4> plots { omniPlot.get(), brirPlot.get(), latencyPlot.get(), differencePlot.get() };
    const bool hasComparison = data && data->hasLatencyComparison;
    latencyPlot->setVisible (hasComparison);
    differencePlot->setVisible (hasComparison);
    const size_t plotCount = hasComparison ? 4 : 2;
    for (size_t i = 0; i < plotCount; i += columns)
    {
        auto height = plots[i]->getPreferredHeight (cardWidth);
        if (columns == 2) height = std::max (height, plots[i + 1]->getPreferredHeight (cardWidth));
        auto row = area.removeFromTop (height);
        plots[i]->setBounds (row.removeFromLeft (cardWidth));
        if (columns == 2)
        {
            row.removeFromLeft (cardGap);
            plots[i + 1]->setBounds (row);
        }
        area.removeFromTop (cardGap);
    }
    reportCard = area.removeFromTop (198);
    report.setBounds (reportCard.reduced (innerMargin));
}

void SpatialPreparationAnalysisComponent::paint (juce::Graphics& g)
{
    g.fillAll (ui::bodyColour());
    for (auto card : { headerCard, selectionCard, reportCard }) ui::paintCard (g, card);
}
}
