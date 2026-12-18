#include "DebugComponent.h"

#include "UiTheme.h"

namespace xtc
{
namespace
{
constexpr int pageMargin = 24;
const auto bodyColour = ui::bodyColour();
const auto textColour = ui::textColour();
}

DebugComponent::DebugComponent (AudioEngine& engine)
    : audioEngine (engine)
{
    addAndMakeVisible (infoLabel);
    addAndMakeVisible (refreshButton);
    addAndMakeVisible (consoleEditor);

    infoLabel.setText ("Read-only audio diagnostics. These controls do not change the signal path.", juce::dontSendNotification);
    infoLabel.setColour (juce::Label::textColourId, textColour.withAlpha (0.84f));
    infoLabel.setFont (juce::FontOptions (16.0f));

    ui::styleSecondaryButton (refreshButton);
    refreshButton.onClick = [this] { refreshConsole(); };

    consoleEditor.setMultiLine (true, true);
    consoleEditor.setReadOnly (true);
    consoleEditor.setCaretVisible (false);
    consoleEditor.setScrollbarsShown (true);
    consoleEditor.setPopupMenuEnabled (true);
    ui::styleTextEditor (consoleEditor);
    consoleEditor.setColour (juce::TextEditor::backgroundColourId, ui::controlBackgroundColour());
    consoleEditor.setColour (juce::TextEditor::outlineColourId, ui::borderColour());
    consoleEditor.setColour (juce::TextEditor::focusedOutlineColourId, ui::focusColour());
    consoleEditor.setColour (juce::TextEditor::highlightColourId, ui::selectionColour());
    consoleEditor.setColour (juce::TextEditor::highlightedTextColourId, ui::textColour());
    consoleEditor.setColour (juce::CaretComponent::caretColourId, juce::Colours::transparentBlack);
    ui::restyleEditorContent (consoleEditor, juce::FontOptions ("Consolas", 16.0f, juce::Font::plain));

    audioEngine.addChangeListener (this);
    ui::applyThemeRecursively (*this);
    presentationReady=true;
    updateActivity();
}

DebugComponent::~DebugComponent()
{
    stopTimer();
    audioEngine.removeChangeListener (this);
}

int DebugComponent::getPreferredContentHeight (int) const
{
    return 360;
}

void DebugComponent::paint (juce::Graphics& g)
{
    g.fillAll (bodyColour);

    auto card = getLocalBounds().reduced (pageMargin);
    ui::paintCard (g, card);

    g.setColour (textColour);
    g.setFont (juce::FontOptions (30.0f, juce::Font::bold));
    xtc::ui::drawText (g, "Debug", 28, 18, getWidth() - 56, 46, juce::Justification::left, false);
    g.setColour (textColour.withAlpha (0.72f));
    g.setFont (juce::FontOptions (22.0f));
    xtc::ui::drawText (g, "Hidden diagnostics and maintenance tools.", 30, 54, getWidth() - 60, 26, juce::Justification::left, false);
}

void DebugComponent::resized()
{
    auto area = getLocalBounds().reduced (pageMargin).withTrimmedTop (88).reduced (18);
    infoLabel.setBounds (area.removeFromTop (24));
    area.removeFromTop (12);
    auto buttonRow = area.removeFromTop (30);
    buttonRow.removeFromLeft (8);
    refreshButton.setBounds (buttonRow.removeFromLeft (180));
    area.removeFromTop (10);
    consoleEditor.setBounds (area);
}

void DebugComponent::changeListenerCallback (juce::ChangeBroadcaster* source)
{
    if (source == &audioEngine && isShowing())
    {
        refreshConsole();
    }
}

void DebugComponent::timerCallback()
{
    if (!isShowing()) { stopTimer(); return; }
    refreshConsole();
}

void DebugComponent::updateActivity()
{
    if (!presentationReady) return;
    if (!isShowing()) { stopTimer(); return; }
    if (!isTimerRunning()) { refreshConsole(); startTimer(250); }
}

void DebugComponent::refreshConsole()
{
    juce::String text;
    text << "[Debug Console]";
    const auto diagnostics = audioEngine.getRealtimeAudioDiagnostics();
    text << "\n\n[Realtime Audio]"
         << "\nInput non-finite samples: " << juce::String (diagnostics.nonFiniteInputSamples)
         << "\nOutput protected samples: " << juce::String (diagnostics.protectedOutputSamples)
         << "\nOutput non-finite samples: " << juce::String (diagnostics.nonFiniteOutputSamples)
         << "\nAudio callback: " << juce::String (diagnostics.callbackDurationMs, 2)
         << " ms / " << juce::String (diagnostics.callbackBudgetMs, 2) << " ms budget"
         << "\nAudio callback status: " << (diagnostics.callbackLate ? "late" : "on time");


    if (consoleEditor.getText()!=text)
        ui::setStyledEditorText (consoleEditor, text, juce::FontOptions ("Consolas", 16.0f, juce::Font::plain));
}
} // namespace xtc
