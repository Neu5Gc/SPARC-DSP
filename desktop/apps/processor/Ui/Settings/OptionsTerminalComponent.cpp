#include "OptionsTerminalComponent.h"

#include "UiTheme.h"

namespace xtc
{
namespace
{
const auto textColour = ui::textColour();
}

OptionsTerminalComponent::OptionsTerminalComponent()
{
    addAndMakeVisible (infoLabel);
    addAndMakeVisible (outputEditor);
    addAndMakeVisible (inputEditor);
    addAndMakeVisible (runButton);

    ui::applyThemeRecursively (*this);

    infoLabel.setText ("Local terminal for maintenance and hidden access commands. Nothing is advertised here on purpose.", juce::dontSendNotification);
    infoLabel.setColour (juce::Label::textColourId, textColour.withAlpha (0.84f));
    infoLabel.setFont (juce::FontOptions (16.0f));

    outputEditor.setMultiLine (true, true);
    outputEditor.setReadOnly (true);
    outputEditor.setCaretVisible (false);
    outputEditor.setScrollbarsShown (true);
    outputEditor.setPopupMenuEnabled (true);
    ui::styleTextEditor (outputEditor);
    outputEditor.setColour (juce::CaretComponent::caretColourId, juce::Colours::transparentBlack);
    ui::restyleEditorContent (outputEditor, juce::FontOptions ("Consolas", 16.0f, juce::Font::plain));

    inputEditor.setMultiLine (false, false);
    inputEditor.setReturnKeyStartsNewLine (false);
    inputEditor.setScrollbarsShown (false);
    inputEditor.setPopupMenuEnabled (true);
    ui::styleTextEditor (inputEditor);
    inputEditor.onReturnKey = [this] { runCommand(); };

    ui::stylePrimaryButton (runButton);
    runButton.onClick = [this] { runCommand(); };

    appendLine ("Terminal ready.");
}

void OptionsTerminalComponent::resized()
{
    auto area = getLocalBounds();
    infoLabel.setBounds (area.removeFromTop (24));
    area.removeFromTop (8);
    outputEditor.setBounds (area.removeFromTop (140));
    area.removeFromTop (8);

    auto inputRow = area.removeFromTop (30);
    inputEditor.setBounds (inputRow.removeFromLeft (juce::jmax (220, inputRow.getWidth() - 108)));
    inputRow.removeFromLeft (8);
    runButton.setBounds (inputRow.removeFromLeft (100));
}

void OptionsTerminalComponent::setCommandHandler (std::function<juce::String (const juce::String&)> handler)
{
    commandHandler = std::move (handler);
}

void OptionsTerminalComponent::appendExternalLine (const juce::String& line)
{
    appendLine (line);
}

void OptionsTerminalComponent::runCommand()
{
    const auto command = inputEditor.getText().trim();
    inputEditor.clear();

    if (command.isEmpty())
        return;

    appendLine ("> " + command);

    if (command == "clear")
    {
        outputLines.clear();
        appendLine ("Terminal cleared.");
        return;
    }

    if (commandHandler == nullptr)
    {
        appendLine ("No terminal handler is attached.");
        return;
    }

    const auto response = commandHandler (command);
    appendLine (response.isNotEmpty() ? response : "Done.");
}

void OptionsTerminalComponent::appendLine (const juce::String& line)
{
    outputLines.addLines (line);
    while (outputLines.size() > 400)
        outputLines.remove (0);
    ui::setStyledEditorText (outputEditor,
                             outputLines.joinIntoString ("\n"),
                             juce::FontOptions ("Consolas", 16.0f, juce::Font::plain));
    outputEditor.moveCaretToEnd();
}
} // namespace xtc
