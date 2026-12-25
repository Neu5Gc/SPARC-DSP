#include "MeasurementLiveMonitorComponent.h"

#include "UiTheme.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace xtc::measurement_ui
{
namespace
{
constexpr float minimumDbfs = -90.0f;
constexpr float maximumDbfs = 0.0f;
}

MeasurementLiveMonitorComponent::MeasurementLiveMonitorComponent()
{
    setChannels ({ { "Input", ui::accentColour() } });
}

void MeasurementLiveMonitorComponent::setChannels (std::vector<MeasurementLiveChannel> newChannels)
{
    if (newChannels.empty())
        newChannels.push_back ({ "Input", ui::accentColour() });
    if (newChannels.size() > 2)
        newChannels.resize (2);

    channels = std::move (newChannels);
    levels.assign (channels.size(), {});
    rmsHistory.assign (channels.size(), {});
    historyPaths.resize (channels.size());
    for (auto& history : rmsHistory)
        history.reserve ((size_t) historyLength);
    rebuildLayout();
    rebuildPaintCache();
    repaint();
}

void MeasurementLiveMonitorComponent::updateLevels (const std::vector<MeasurementLiveLevel>& newLevels)
{
    for (size_t index = 0; index < levels.size(); ++index)
    {
        const auto input = index < newLevels.size() ? newLevels[index] : MeasurementLiveLevel {};
        levels[index].rmsDbfs = std::isfinite (input.rmsDbfs) ? juce::jlimit (minimumDbfs, maximumDbfs, input.rmsDbfs) : minimumDbfs;
        levels[index].peakDbfs = std::isfinite (input.peakDbfs) ? juce::jlimit (minimumDbfs, maximumDbfs, input.peakDbfs) : minimumDbfs;
        levels[index].clipped = levels[index].clipped || input.clipped;
        levels[index].rmsDbSpl = input.rmsDbSpl.has_value()
                                     && std::isfinite (*input.rmsDbSpl)
            ? std::optional<float> { *input.rmsDbSpl }
            : std::nullopt;
        auto& history = rmsHistory[index];
        if ((int) history.size() == historyLength)
            history.erase (history.begin());
        history.push_back (levels[index].rmsDbfs);
    }
    rebuildPaintCache();
    repaint();
}

void MeasurementLiveMonitorComponent::clear()
{
    for (auto& level : levels) level = {};
    for (auto& history : rmsHistory) history.clear();
    rebuildPaintCache();
    repaint();
}

void MeasurementLiveMonitorComponent::setHistoryLength (int points)
{
    historyLength = juce::jlimit (30, 1200, points);
    for (auto& history : rmsHistory)
    {
        if ((int) history.size() > historyLength)
            history.erase (history.begin(), history.end() - historyLength);
        history.reserve ((size_t) historyLength);
    }
    rebuildPaintCache();
    repaint();
}

void MeasurementLiveMonitorComponent::setNumericReadoutsVisible (bool shouldShow)
{
    if (numericReadoutsVisible == shouldShow)
        return;

    numericReadoutsVisible = shouldShow;
    rebuildLayout();
    rebuildPaintCache();
    repaint();
}

void MeasurementLiveMonitorComponent::resized()
{
    rebuildLayout();
    rebuildPaintCache();
}

void MeasurementLiveMonitorComponent::rebuildLayout()
{
    meterBounds.clear();
    numericReadoutBounds.clear();
    channelLabelBounds.clear();
    channelLabelLayouts.clear();
    auto area = getLocalBounds().reduced (10);
    area.removeFromTop (22);

    const juce::Font labelFont { juce::FontOptions (14.0f) };
    auto widestAxisLabel = 0.0f;
    for (const auto db : { -90, -72, -54, -36, -18, 0 })
        widestAxisLabel = juce::jmax (widestAxisLabel,
                                      juce::TextLayout::getStringWidth (labelFont, juce::String (db) + " dBFS"));
    axisLabelWidth = (int) std::ceil (widestAxisLabel) + 4;
    auto widestName = 0.0f;
    for (const auto& channel : channels)
        widestName = juce::jmax (widestName, juce::TextLayout::getStringWidth (labelFont, channel.name));
    const auto desiredColumnWidth = juce::jlimit (numericReadoutsVisible ? 96 : 58, 180,
                                                  (int) std::ceil (widestName) + 12);
    const auto meterWidth = juce::jmin ((int) channels.size() * desiredColumnWidth,
                                         juce::jmax (0, area.getWidth() / 2));
    const auto meterArea = area.removeFromLeft (meterWidth);
    historyBounds = area.withTrimmedLeft (axisLabelWidth + 6).reduced (8, 18);
    const auto columnWidth = (float) meterArea.getWidth() / (float) channels.size();
    auto labelHeight = 0.0f;
    for (const auto& channel : channels)
    {
        juce::AttributedString label;
        label.append (channel.name, labelFont, ui::textColour());
        label.setJustification (juce::Justification::centred);
        label.setWordWrap (juce::AttributedString::byChar);
        juce::TextLayout layout;
        layout.createLayout (label, juce::jmax (1.0f, columnWidth - 6.0f));
        labelHeight = juce::jmax (labelHeight, layout.getHeight());
        channelLabelLayouts.push_back (std::move (layout));
    }
    labelHeight = std::ceil (labelHeight);
    for (size_t index = 0; index < channels.size(); ++index)
    {
        const auto columnX = (float) meterArea.getX() + (float) index * columnWidth;
        channelLabelBounds.push_back ({ columnX + 3.0f, (float) meterArea.getY(),
                                        juce::jmax (1.0f, columnWidth - 6.0f), labelHeight });
        const auto readoutHeight = numericReadoutsVisible ? 42.0f : 0.0f;
        const auto meter = juce::Rectangle<float> {
            columnX + 12.0f,
            (float) meterArea.getY() + labelHeight + 4.0f,
            juce::jmax (1.0f, columnWidth - 24.0f),
            (float) juce::jmax (8, meterArea.getHeight() - (int) labelHeight - 18 - (int) readoutHeight)
        };
        meterBounds.push_back (meter);
        if (numericReadoutsVisible)
            numericReadoutBounds.push_back ({ columnX + 3.0f,
                                               meter.getBottom() + 3.0f,
                                               columnWidth - 6.0f,
                                               readoutHeight - 3.0f });
    }
}

void MeasurementLiveMonitorComponent::rebuildPaintCache()
{
    historyPaths.resize (rmsHistory.size());
    for (size_t channel = 0; channel < rmsHistory.size(); ++channel)
    {
        auto& path = historyPaths[channel];
        path.clear();
        const auto& history = rmsHistory[channel];
        auto started = false;
        for (size_t index = 0; index < history.size(); ++index)
        {
            const auto x = juce::jmap ((float) index, 0.0f, (float) std::max (size_t { 1 }, (size_t) historyLength - 1),
                                       (float) historyBounds.getRight(), (float) historyBounds.getX());
            const auto y = juce::jmap (history[history.size() - 1 - index], minimumDbfs, maximumDbfs,
                                       (float) historyBounds.getBottom(), (float) historyBounds.getY());
            if (! std::isfinite (x) || ! std::isfinite (y))
                continue;
            if (! started) { path.startNewSubPath (x, y); started = true; } else path.lineTo (x, y);
        }
    }
}

void MeasurementLiveMonitorComponent::paint (juce::Graphics& g)
{
    ui::paintCard (g, getLocalBounds(), 14.0f);
    g.setColour (ui::textColour());
    g.setFont (juce::FontOptions (16.0f, juce::Font::bold));
    xtc::ui::drawText (g, juce::String::fromUTF8 ("실시간 입력"), getLocalBounds().reduced (10).removeFromTop (16), juce::Justification::left, false);
    for (size_t index = 0; index < meterBounds.size() && index < levels.size(); ++index)
    {
        const auto meter = meterBounds[index];
        const bool observed = index < rmsHistory.size() && ! rmsHistory[index].empty();
        g.setColour (ui::textColour().withAlpha (0.12f));
        g.fillRoundedRectangle (meter, 4.0f);
        if (observed)
        {
            const auto fillHeight = juce::jmap (levels[index].rmsDbfs, minimumDbfs, maximumDbfs, 0.0f, meter.getHeight());
            g.setColour (levels[index].clipped ? juce::Colour (0xffa83c35) : channels[index].colour);
            g.fillRoundedRectangle (meter.withTop (meter.getBottom() - fillHeight), 4.0f);
            const auto peakY = juce::jmap (levels[index].peakDbfs, minimumDbfs, maximumDbfs, meter.getBottom(), meter.getY());
            g.setColour (juce::Colours::white);
            g.drawLine (meter.getX(), peakY, meter.getRight(), peakY, 1.5f);
        }
        if (index < channelLabelLayouts.size() && index < channelLabelBounds.size())
            channelLabelLayouts[index].draw (g, channelLabelBounds[index]);

        if (numericReadoutsVisible && index < numericReadoutBounds.size())
        {
            auto readout = numericReadoutBounds[index].getSmallestIntegerContainer();
            g.setFont (juce::FontOptions (14.0f));
            g.setColour (ui::textColour().withAlpha (0.84f));
            if (! observed)
            {
                xtc::ui::drawFittedText (g, "--", readout.removeFromTop (13), juce::Justification::centred, 1);
                xtc::ui::drawFittedText (g, juce::String::fromUTF8 ("입력 관측 대기"), readout, juce::Justification::centred, 1);
                continue;
            }
            if (levels[index].rmsDbSpl.has_value())
            {
                xtc::ui::drawFittedText (g, "SPL " + juce::String (*levels[index].rmsDbSpl, 1) + " dB",
                                  readout.removeFromTop (13),
                                  juce::Justification::centred,
                                  1);
                xtc::ui::drawFittedText (g, "RMS " + juce::String (levels[index].rmsDbfs, 1) + " dBFS",
                                  readout.removeFromTop (13),
                                  juce::Justification::centred,
                                  1);
            }
            else
            {
                xtc::ui::drawFittedText (g, "RMS " + juce::String (levels[index].rmsDbfs, 1) + " dBFS",
                                  readout.removeFromTop (13),
                                  juce::Justification::centred,
                                  1);
                xtc::ui::drawFittedText (g, "Peak " + juce::String (levels[index].peakDbfs, 1) + " dBFS",
                                  readout.removeFromTop (13),
                                  juce::Justification::centred,
                                  1);
            }
            g.setColour (levels[index].clipped ? juce::Colour (0xffa83c35)
                                               : ui::textColour().withAlpha (0.58f));
            g.setFont (juce::FontOptions (14.0f, juce::Font::bold));
            const auto thirdLine = levels[index].clipped
                ? juce::String::fromUTF8 ("입력 한계")
                : levels[index].rmsDbSpl.has_value()
                    ? "Peak " + juce::String (levels[index].peakDbfs, 1)
                          + " dBFS"
                    : juce::String::fromUTF8 ("클립 없음");
            xtc::ui::drawFittedText (g, thirdLine,
                              readout,
                              juce::Justification::centred,
                              1);
        }
    }
    g.setColour (ui::textColour().withAlpha (0.12f));
    for (const auto db : { -90, -72, -54, -36, -18, 0 })
    {
        const auto y = juce::jmap ((float) db, minimumDbfs, maximumDbfs, (float) historyBounds.getBottom(), (float) historyBounds.getY());
        g.drawHorizontalLine ((int) y, (float) historyBounds.getX(), (float) historyBounds.getRight());
        g.setColour (ui::textColour().withAlpha (0.68f));
        g.setFont (juce::FontOptions (14.0f));
        xtc::ui::drawText (g, juce::String (db) + " dBFS", historyBounds.getX() - axisLabelWidth - 4,
                    (int) y - 9, axisLabelWidth, 18, juce::Justification::centredRight, false);
        g.setColour (ui::textColour().withAlpha (0.12f));
    }
    {
        ui::ScopedPlotClip plotClip (g, historyBounds);
        for (size_t index = 0; index < historyPaths.size(); ++index)
        {
            g.setColour (channels[index].colour);
            g.strokePath (historyPaths[index], juce::PathStrokeType (1.5f));
        }
    }
}
} // namespace xtc::measurement_ui
