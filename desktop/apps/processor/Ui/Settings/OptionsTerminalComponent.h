#pragma once

#include "JuceIncludes.h"

namespace xtc
{
class OptionsTerminalComponent final : public juce::Component
{
public:
    OptionsTerminalComponent();

    void resized() override;
    void setCommandHandler (std::function<juce::String (const juce::String&)> handler);
    void appendExternalLine (const juce::String& line);

private:
    void runCommand();
    void appendLine (const juce::String&);

    juce::Label infoLabel;
    juce::TextEditor outputEditor;
    juce::TextEditor inputEditor;
    juce::TextButton runButton { "Run" };
    std::function<juce::String (const juce::String&)> commandHandler;
    juce::StringArray outputLines;
};
}
