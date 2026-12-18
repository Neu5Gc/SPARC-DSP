#include "SpatialBrirReviewComponent.h"
#include "UiTheme.h"
#include "ResponsePlotFrame.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace xtc
{
namespace
{
void styleLabel (juce::Label& label)
{
    label.setColour (juce::Label::textColourId, ui::textColour());
    label.setFont (juce::FontOptions (16.0f));
}
juce::String number (double value, int decimals = 3)
{
    return std::isfinite (value) ? juce::String (value, decimals) : juce::String ("unavailable");
}
juce::String milliseconds (double samples, double rate)
{
    return rate > 0.0 ? number (1000.0 * samples / rate) + " ms" : "unavailable";
}
}

class SpatialBrirReviewComponent::Plot final : public juce::Component
{
public:
    void setSelection (const spatial::BrirReviewChannel* next, int nextView, int nextBand)
    {
        if (entry == next && view == nextView && band == nextBand) return;
        entry = next; view = nextView; band = nextBand;
        rebuild(); repaint();
    }
    void resized() override
    {
        if (cachedSize == getLocalBounds()) return;
        cachedSize = getLocalBounds(); rebuild();
    }
    void paint (juce::Graphics& g) override
    {
        ui::paintCard (g, getLocalBounds(), 10.0f);
        if (empty)
        {
            g.setColour (ui::textColour()); g.setFont (juce::FontOptions (18.0f));
            xtc::ui::drawFittedText (g, entry == nullptr ? "No BRIR preview in this result. Generate from source BRIRs to review and export."
                                              : (view == 3 ? "No recorded ETC trace for this channel. Enable ETC envelope and generate to compare this stage."
                                                           : "No finite plot data is available for this channel and view."),
                             getLocalBounds().reduced (30), juce::Justification::centred, 4);
            return;
        }
        frame.drawGrid (g);
        {
            const juce::Graphics::ScopedSaveState clip (g);
            g.reduceClipRegion (bounds.toNearestInt());
            for (const auto& curve : curves)
            {
                g.setColour (curve.colour);
                if (curve.filled) g.fillPath (curve.path);
                else g.strokePath (curve.path, juce::PathStrokeType (curve.width));
            }
        }
        frame.drawLabels (g);
        g.setFont (juce::FontOptions (14.0f));
        g.setColour (ui::textColour());
        xtc::ui::drawText (g, yCaption, 8, 4, getWidth() - 16, 18, juce::Justification::left);
        xtc::ui::drawText (g, xCaption, 60, getHeight() - 23, getWidth() - 74, 18, juce::Justification::centred);
        int legendX = 64;
        for (const auto& curve : curves)
        {
            g.setColour (curve.colour); g.fillRect (legendX, 27, 18, 3);
            g.setColour (ui::textColour()); xtc::ui::drawText (g, curve.name, legendX + 23, 18, 160, 20, juce::Justification::left);
            legendX += 176;
        }
    }
private:
    struct Curve { juce::Path path; juce::Colour colour; juce::String name; float width = 1.5f; bool filled = false; };
    const spatial::BrirReviewChannel* entry = nullptr; // Owned by the parent's immutable snapshot.
    int view = 1, band = 0;
    juce::Rectangle<int> cachedSize;
    juce::Rectangle<float> bounds;
    std::vector<Curve> curves;
    ui::ResponsePlotFrame frame;
    double xLow = 0, xHigh = 1, yLow = -1, yHigh = 1;
    bool logarithmic = false, empty = true;
    juce::String xCaption, yCaption;
    float xPixel (double value) const
    { return frame.x (value); }
    float yPixel (double value) const
    { return frame.y (value); }
    template <typename Values>
    void extent (const std::vector<double>& times, const Values& values)
    {
        for (size_t i = 0; i < std::min (times.size(), values.size()); ++i)
        {
            const auto x = times[i], y = (double) values[i];
            if (! std::isfinite (x) || ! std::isfinite (y) || (logarithmic && x <= 0)) continue;
            xLow = std::min (xLow, x); xHigh = std::max (xHigh, x);
            yLow = std::min (yLow, y); yHigh = std::max (yHigh, y); empty = false;
        }
    }
    template <typename Values>
    void addCurve (const std::vector<double>& times, const Values& values, const juce::String& name,
                   juce::Colour colour, bool before = false)
    {
        Curve curve; curve.name = name; curve.colour = colour; curve.width = before ? 1.2f : 1.9f;
        bool started = false;
        for (size_t i = 0; i < std::min (times.size(), values.size()); ++i)
        {
            const auto x = times[i], y = (double) values[i];
            if (! std::isfinite (x) || ! std::isfinite (y) || (logarithmic && x <= 0)) { started = false; continue; }
            const auto px = xPixel (x), py = yPixel (y);
            if (! started) curve.path.startNewSubPath (px, py); else curve.path.lineTo (px, py);
            started = true;
        }
        // Dashes are also cached; paint does not resample or rebuild paths.
        if (before)
        {
            juce::Path dashed; const float pattern[] { 5.0f, 4.0f };
            juce::PathStrokeType (1.0f).createDashedStroke (dashed, curve.path, pattern, 2);
            curve.path = std::move (dashed); curve.filled = true;
        }
        curves.push_back (std::move (curve));
    }
    void rebuild()
    {
        curves.clear(); empty = true;
        bounds = getLocalBounds().toFloat().withTrimmedLeft (60).withTrimmedRight (20).withTrimmedTop (48).withTrimmedBottom (46);
        if (entry == nullptr || bounds.getWidth() <= 1 || bounds.getHeight() <= 1) return;
        logarithmic = view == 2;
        xLow = yLow = std::numeric_limits<double>::infinity();
        xHigh = yHigh = -std::numeric_limits<double>::infinity();
        const acoustic::EtcTrace* trace = view == 3 && band >= 0 && band < (int) entry->etc.size() ? &entry->etc[(size_t) band] : nullptr;
        if (view == 1)
            for (size_t ear = 0; ear < 2; ++ear) { extent (entry->beforeTimeMs, entry->beforeImpulse[ear]); extent (entry->afterTimeMs, entry->afterImpulse[ear]); }
        else if (view == 2)
            for (size_t ear = 0; ear < 2; ++ear) { extent (entry->frequencyHz, entry->beforeMagnitudeDb[ear]); extent (entry->frequencyHz, entry->afterMagnitudeDb[ear]); }
        else if (trace != nullptr)
        {
            extent (trace->timeMs, trace->beforeDb); extent (trace->timeMs, trace->afterDb); extent (trace->timeMs, trace->targetDb);
        }
        if (empty) return;
        if (view == 1)
        {
            const auto peak = std::max (1.0e-12, std::max (std::abs (yLow), std::abs (yHigh)) * 1.06);
            yLow = -peak; yHigh = peak;
        }
        else { const auto margin = std::max (1.0, (yHigh-yLow)*.05); yLow -= margin; yHigh += margin; }
        if (xHigh <= xLow) xHigh = logarithmic ? xLow*2 : xLow+1;
        frame.set (bounds, { xLow, xHigh }, { yLow, yHigh },
                   logarithmic ? ui::ResponsePlotFrame::XScale::frequency : ui::ResponsePlotFrame::XScale::linear);
        const juce::Colour left (0xff245c99), right (0xffa64d20), target (0xff56753d);
        if (view == 1 || view == 2)
        {
            for (size_t ear = 0; ear < 2; ++ear)
            {
                const auto colour = ear == 0 ? left : right;
                const juce::String side = ear == 0 ? "L" : "R";
                addCurve (view == 1 ? entry->beforeTimeMs : entry->frequencyHz,
                          view == 1 ? entry->beforeImpulse[ear] : entry->beforeMagnitudeDb[ear], "Before " + side, colour.withAlpha (.55f), true);
                addCurve (view == 1 ? entry->afterTimeMs : entry->frequencyHz,
                          view == 1 ? entry->afterImpulse[ear] : entry->afterMagnitudeDb[ear], "After " + side, colour);
            }
        }
        else if (trace != nullptr)
        {
            addCurve (trace->timeMs, trace->beforeDb, "ETC stage input", left.withAlpha (.6f), true);
            addCurve (trace->timeMs, trace->afterDb, "ETC stage output", left);
            addCurve (trace->timeMs, trace->targetDb, "Target envelope", target, true);
        }
        xCaption = view == 1 ? "Time (ms) - source origin before; aligned origin after" : (view == 2 ? "Frequency (Hz)" : "Time from direct sound (ms), before alignment");
        yCaption = view == 1 ? "Amplitude - original scale, automatic Y range" : (view == 2 ? "Magnitude (dB), 1/12 octave power smoothing, no level alignment" : "Band ETC (dB relative to direct energy)");
    }
};

SpatialBrirReviewComponent::SpatialBrirReviewComponent (std::shared_ptr<const spatial::SpatialBrirExportData> data)
    : snapshot (std::move (data)), plot (std::make_unique<Plot>())
{
    setComponentID ("spatial.brirReview");
    for (auto* label : {&heading, &provenance, &channelLabel, &viewLabel, &bandLabel, &plotHelp}) { addAndMakeVisible (*label); styleLabel (*label); }
    heading.setText ("BRIR review", juce::dontSendNotification); heading.setFont (juce::FontOptions (24.0f, juce::Font::bold));
    provenance.setText ("Snapshot of the successful applied generation. Headphone / post EQ stays separate from these BRIRs.", juce::dontSendNotification);
    channelLabel.setText ("Channel", juce::dontSendNotification); viewLabel.setText ("View", juce::dontSendNotification); bandLabel.setText ("ETC band", juce::dontSendNotification);
    for (auto* box : {&channel, &view, &band}) { addAndMakeVisible (*box); ui::styleComboBox (*box); }
    channel.setComponentID ("spatial.brirReview.channel"); view.setComponentID ("spatial.brirReview.view"); band.setComponentID ("spatial.brirReview.band");
    channel.setTextWhenNothingSelected ("No reviewable BRIR");
    if (snapshot != nullptr) for (size_t i = 0; i < snapshot->channels.size(); ++i) channel.addItem (snapshot->channels[i].id, (int) i+1);
    view.addItem ("Impulse", 1); view.addItem ("Magnitude", 2); view.addItem ("ETC envelope", 3);
    view.setSelectedId (1, juce::dontSendNotification);
    if (channel.getNumItems() > 0) channel.setSelectedItemIndex (0, juce::dontSendNotification);
    addAndMakeVisible (*plot); addAndMakeVisible (details); addAndMakeVisible (exportButton);
    details.setComponentID ("spatial.brirReview.details"); details.setMultiLine (true); details.setReadOnly (true); details.setScrollbarsShown (true); details.setFont (juce::FontOptions (16.0f)); ui::styleTextEditor (details);
    exportButton.setComponentID ("spatial.brirReview.export"); ui::stylePrimaryButton (exportButton);
    exportButton.setEnabled (snapshot != nullptr && ! snapshot->prepared.responses.empty());
    exportButton.onClick = [this] { if (onExport) onExport(); };
    channel.onChange = [this] { channelChanged(); }; view.onChange = [this] { viewChanged(); }; band.onChange = [this] { viewChanged(); };
    plotHelp.setJustificationType (juce::Justification::topLeft);
    setSize (1000, 720); channelChanged();
}
SpatialBrirReviewComponent::~SpatialBrirReviewComponent() = default;
const spatial::BrirReviewChannel* SpatialBrirReviewComponent::selectedChannel() const
{
    const auto index = channel.getSelectedItemIndex();
    return snapshot != nullptr && index >= 0 && index < (int) snapshot->channels.size() ? &snapshot->channels[(size_t) index] : nullptr;
}
void SpatialBrirReviewComponent::channelChanged()
{
    const auto previousBand = band.getSelectedItemIndex(); band.clear (juce::dontSendNotification);
    if (const auto* selected = selectedChannel()) for (size_t i = 0; i < selected->etc.size(); ++i) band.addItem (number (selected->etc[i].frequencyHz, 0) + " Hz", (int) i+1);
    if (band.getNumItems() > 0) band.setSelectedItemIndex (juce::jlimit (0, band.getNumItems()-1, previousBand), juce::dontSendNotification);
    refreshDetails(); viewChanged();
}
void SpatialBrirReviewComponent::viewChanged()
{
    const bool isEtc = view.getSelectedId() == 3;
    band.setVisible (isEtc); bandLabel.setVisible (isEtc); band.setEnabled (band.getNumItems() > 0);
    plot->setSelection (selectedChannel(), view.getSelectedId(), band.getSelectedItemIndex());
    plotHelp.setText (isEtc ? "ETC shows only envelope processing before alignment; its input includes optional late-noise processing; recording-prefix removal follows this stage. Both ears receive the same time-frequency gain."
                           : "Before: effective original after optional system correction. After: processed, head-centre-aligned BRIR before headphone / post EQ. Dashed = before; solid = after. Time origins differ.", juce::dontSendNotification);
}
void SpatialBrirReviewComponent::refreshDetails()
{
    const auto* entry = selectedChannel();
    if (entry == nullptr)
    {
        details.setText ("No source BRIR analysis is retained for this result. Restored filter-only archives and Shared models may have no BRIR processing snapshot.\n\nGenerate and apply from measured BRIR sources to review the processing and export a BRIR set. Existing installed filters remain unchanged.", false);
        return;
    }
    const auto& t = entry->timing;
    const auto index = channel.getSelectedItemIndex();
    const auto rate = snapshot != nullptr && index >= 0 && index < (int) snapshot->prepared.responses.size() ? snapshot->prepared.responses[(size_t) index].sampleRate : 48000.0;
    juce::String text;
    text << entry->id << " | " << number (rate, 0) << " Hz\n";
    text << "Timing detection: " << (t.valid ? "valid" : "unavailable / untimed") << " | " << t.timingSource << "\n";
    if (t.valid)
    {
        text << "Effective-original direct peaks L / R: " << milliseconds (t.directPeakSamples[0], rate) << " / " << milliseconds (t.directPeakSamples[1], rate) << "\n";
        text << "Onset samples L / R: " << t.directOnsetSamples[0] << " / " << t.directOnsetSamples[1] << " | confidence " << number (100*t.confidence[0],1) << "% / " << number (100*t.confidence[1],1) << "%\n";
        text << "ITD before / target: " << milliseconds (t.measuredItdSamples, rate) << " / " << milliseconds (t.targetItdSamples, rate) << "\n";
        text << "Aligned direct positions L / R: " << milliseconds (t.directPeakSamples[0]+t.appliedEarShiftSamples[0], rate) << " / " << milliseconds (t.directPeakSamples[1]+t.appliedEarShiftSamples[1], rate) << " (alignment target, not redetected)\n";
        text << "Per-ear alignment shift L / R: " << milliseconds (t.appliedEarShiftSamples[0], rate) << " / " << milliseconds (t.appliedEarShiftSamples[1], rate) << "\n";
        text << "Measured pair mean / model ITD: " << milliseconds (t.pairedMeanItdSamples, rate) << " / " << milliseconds (t.modelPredictedItdSamples, rate)
             << " | model weight " << number (100*t.modelWeight,1) << "% | support pairs " << t.modelSupportPairs << "\n";
    }
    if (t.warning.isNotEmpty()) text << "Timing note: " << t.warning << "\n";
    text << "Removed prefix: " << entry->removedPrefixSamples << " samples (" << milliseconds (entry->removedPrefixSamples,rate) << ") | removed / total energy " << number (entry->removedPrefixEnergyDb,2) << " dB\n";
    text << "Linked-ear noise stage energy change: " << number (entry->noiseEnergyChangeDb,2) << " dB\n";
    text << "ETC bands recorded: " << (int) entry->etc.size() << "\n";
    if (entry->notes.isNotEmpty()) text << "\n" << entry->notes << "\n";
    if (snapshot != nullptr && snapshot->report.isNotEmpty()) text << "\nGeneration report\n" << snapshot->report;
    details.setText (text, false); details.setCaretPosition (0);
}
void SpatialBrirReviewComponent::paint (juce::Graphics& g) { g.fillAll (ui::bodyColour()); }
void SpatialBrirReviewComponent::resized()
{
    auto area = getLocalBounds().reduced (18);
    auto titleRow = area.removeFromTop (34); exportButton.setBounds (titleRow.removeFromRight (180)); heading.setBounds (titleRow);
    provenance.setBounds (area.removeFromTop (31)); area.removeFromTop (7);
    auto row = area.removeFromTop (30);
    channelLabel.setBounds (row.removeFromLeft (60)); channel.setBounds (row.removeFromLeft (180)); row.removeFromLeft (16);
    viewLabel.setBounds (row.removeFromLeft (40)); view.setBounds (row.removeFromLeft (175)); row.removeFromLeft (16);
    bandLabel.setBounds (row.removeFromLeft (70)); band.setBounds (row.removeFromLeft (140));
    area.removeFromTop (12);
    plot->setBounds (area.removeFromTop (std::max (180, (int) (area.getHeight()*.57f))));
    area.removeFromTop (6); plotHelp.setBounds (area.removeFromTop (44)); area.removeFromTop (6);
    details.setBounds (area);
}
} // namespace xtc
