#pragma once

#include "JuceIncludes.h"

#include <cmath>
#include <limits>
#include <utility>

namespace xtc::ui
{
// Ephemeral host capability, inherited after components are attached. It is
// deliberately neither an application preference nor persisted document state.
inline bool usesCanonicalNavigation (const juce::Component& component)
{
    for (auto* owner = &component; owner != nullptr; owner = owner->getParentComponent())
        if ((bool) owner->getProperties().getWithDefault ("sparc.canonicalNavigation", false)) return true;
    return false;
}
// The application has one active theme. Only the message thread paints or switches it.
inline bool studioDark = false;
inline juce::Colour studioColour(juce::uint32 paper, juce::uint32 charcoal)
{ return juce::Colour(studioDark ? charcoal : paper); }
inline juce::Colour bodyColour() { return studioColour(0xfff5f6f8,0xff14171d); }
inline juce::Colour cardColour() { return studioColour(0xffffffff,0xff1b1f27); }
inline juce::Colour subtleColour() { return studioColour(0xffeceff3,0xff111419); }
inline juce::Colour accentColour() { return studioColour(0xff0b1e38,0xff3b82a6); }
inline juce::Colour hoverColour() { return studioColour(0xff163257,0xff346f91); }
inline juce::Colour signalColour() { return studioColour(0xff0e7490,0xff72c3dc); }
inline juce::Colour textColour() { return studioColour(0xff0f172a,0xffeef3fa); }
inline juce::Colour controlBackgroundColour() { return cardColour(); }
inline juce::Colour selectionColour() { return studioColour(0xffe8eef6,0xff1e2c3a); }
inline juce::Colour primaryControlColour() { return accentColour(); }
inline juce::Colour disabledControlColour() { return subtleColour(); }
inline juce::Colour sliderControlColour() { return accentColour(); }
inline juce::Colour okColour() { return studioColour(0xff15803d,0xff70d4ac); }
inline juce::Colour metaColour() { return studioColour(0xff475569,0xff99a8ba); }
inline juce::Colour strongBorderColour() { return studioColour(0xffc4cdd9,0xff3a495b); }
inline juce::Colour readableControlFill (juce::Colour fill)
{
    if (fill.isTransparent()) return fill;
    if (studioDark) return fill.getPerceivedBrightness() > .65f ? cardColour() : fill;
    return fill.getPerceivedBrightness() < 0.70f
        ? fill.interpolatedWith (juce::Colours::white.withAlpha (fill.getFloatAlpha()), 0.80f) : fill;
}
inline juce::Colour mutedTextColour() { return studioColour(0xff475569,0xffb5c2d3); }
inline juce::Colour borderColour() { return studioColour(0xffdce1e8,0xff2a303c); }
inline juce::Colour dangerColour() { return studioColour(0xffb42335,0xffff929d); }
inline juce::Colour warningColour() { return studioColour(0xffb45309,0xffffc47c); }
inline juce::Colour focusColour() { return accentColour(); }
inline constexpr int controlHeight = 38, controlGap = 8, sectionGap = 16;
inline constexpr int primaryTabHeight = 44, secondaryTabHeight = 40;
// Logical JUCE pixel heights, before Windows display scaling. Keep secondary
// copy readable; only compact plot annotations use the smaller caption size.
inline constexpr float controlRadius = 7.0f, bodyFontSize = 15.5f;
inline constexpr float secondaryFontSize = 14.5f, captionFontSize = 13.5f;
enum class ButtonRole { secondary, primary, danger };
inline ButtonRole buttonRole (const juce::Button& button)
{ return (ButtonRole) (int) button.getProperties().getWithDefault ("sparc.buttonRole", (int) ButtonRole::secondary); }
inline juce::Colour buttonForeground (juce::Colour fill)
{ return fill.getPerceivedBrightness() < 0.55f ? juce::Colours::white : textColour(); }
// Use these helpers for app-owned text in custom plots, meters and matrix cells.
// The scoped state preserves the caller's curve/swatch colour after drawing text.
template <typename... Args> inline void drawText (juce::Graphics& g, Args&&... args)
{ juce::Graphics::ScopedSaveState save (g); g.setColour (textColour()); g.drawText (std::forward<Args>(args)...); }
template <typename... Args> inline void drawFittedText (juce::Graphics& g, Args&&... args)
{ juce::Graphics::ScopedSaveState save (g); g.setColour (textColour()); g.drawFittedText (std::forward<Args>(args)...); }
template <typename... Args> inline void drawSingleLineText (juce::Graphics& g, Args&&... args)
{ juce::Graphics::ScopedSaveState save (g); g.setColour (textColour()); g.drawSingleLineText (std::forward<Args>(args)...); }
template <typename... Args> inline void drawMultiLineText (juce::Graphics& g, Args&&... args)
{ juce::Graphics::ScopedSaveState save (g); g.setColour (textColour()); g.drawMultiLineText (std::forward<Args>(args)...); }

inline juce::Colour darkTickColour() { return textColour(); }

inline void paintCard (juce::Graphics& g,
                       juce::Rectangle<int> area,
                       float cornerRadius = 10.f,
                       float outlineWidth = 1.f,
                       float outlineAlpha = 1.f)
{
    if (area.isEmpty())
        return;

    // Draw the stroke fully inside the component bounds. Strokes centred on a
    // child component edge get clipped differently per edge and look uneven.
    const auto bounds = area.toFloat().reduced (outlineWidth * 0.5f);
    g.setColour (cardColour());
    cornerRadius = 10.f;
    g.fillRoundedRectangle (bounds, cornerRadius);
    g.setColour (borderColour().withAlpha (outlineAlpha));
    g.drawRoundedRectangle (bounds, cornerRadius, outlineWidth);
}

inline void paintRoundedPanel (juce::Graphics& g,
                               juce::Rectangle<float> area,
                               juce::Colour fill,
                               juce::Colour outline,
                               float cornerRadius,
                               float outlineWidth = 1.0f)
{
    if (area.isEmpty())
        return;

    const auto bounds = area.reduced (outlineWidth * 0.5f);
    cornerRadius = juce::jlimit (0.0f, controlRadius, cornerRadius);
    g.setColour (fill);
    g.fillRoundedRectangle (bounds, cornerRadius);
    if (! outline.isTransparent())
    {
        g.setColour (outline);
        g.drawRoundedRectangle (bounds, cornerRadius, outlineWidth);
    }
}

inline void paintRoundedPanel (juce::Graphics& g,
                               juce::Rectangle<int> area,
                               juce::Colour fill,
                               juce::Colour outline,
                               float cornerRadius,
                               float outlineWidth = 1.0f)
{
    paintRoundedPanel (g, area.toFloat(), fill, outline, cornerRadius, outlineWidth);
}

inline void applyEditableTextColours (juce::Component& component,
                                      juce::Colour background = controlBackgroundColour(),
                                      juce::Colour foreground = textColour())
{
    foreground = textColour();
    background = readableControlFill (background);
    const auto accent = focusColour();
    component.setColour (juce::Label::textWhenEditingColourId, foreground);
    component.setColour (juce::Label::backgroundWhenEditingColourId, background);
    component.setColour (juce::Label::outlineWhenEditingColourId, accent);
    component.setColour (juce::TextEditor::backgroundColourId, background);
    component.setColour (juce::TextEditor::textColourId, foreground);
    component.setColour (juce::TextEditor::outlineColourId, borderColour());
    component.setColour (juce::TextEditor::focusedOutlineColourId, accent);
    component.setColour (juce::TextEditor::highlightColourId, selectionColour());
    component.setColour (juce::TextEditor::highlightedTextColourId, foreground);
    component.setColour (juce::CaretComponent::caretColourId, foreground);
}

inline void applyEditableTextColours (juce::LookAndFeel& lookAndFeel,
                                      juce::Colour background = controlBackgroundColour(),
                                      juce::Colour foreground = textColour())
{
    foreground = textColour();
    background = readableControlFill (background);
    const auto accent = focusColour();
    lookAndFeel.setColour (juce::Label::textWhenEditingColourId, foreground);
    lookAndFeel.setColour (juce::Label::backgroundWhenEditingColourId, background);
    lookAndFeel.setColour (juce::Label::outlineWhenEditingColourId, accent);
    lookAndFeel.setColour (juce::TextEditor::backgroundColourId, background);
    lookAndFeel.setColour (juce::TextEditor::textColourId, foreground);
    lookAndFeel.setColour (juce::TextEditor::outlineColourId, borderColour());
    lookAndFeel.setColour (juce::TextEditor::focusedOutlineColourId, accent);
    lookAndFeel.setColour (juce::TextEditor::highlightColourId, selectionColour());
    lookAndFeel.setColour (juce::TextEditor::highlightedTextColourId, foreground);
    lookAndFeel.setColour (juce::CaretComponent::caretColourId, foreground);
}

inline void styleButton (juce::TextButton& button, ButtonRole role)
{
    button.getProperties().set ("sparc.buttonRole", (int) role);
    const auto fill = role == ButtonRole::primary ? primaryControlColour()
        : role == ButtonRole::danger ? juce::Colour (0xfffff0ed) : controlBackgroundColour();
    button.setColour (juce::TextButton::buttonColourId, fill);
    button.setColour (juce::TextButton::buttonOnColourId, selectionColour());
    button.setColour (juce::TextButton::textColourOffId, buttonForeground (fill));
    button.setColour (juce::TextButton::textColourOnId, textColour());
}
inline void stylePrimaryButton (juce::TextButton& button) { styleButton (button, ButtonRole::primary); }
inline void styleSecondaryButton (juce::TextButton& button) { styleButton (button, ButtonRole::secondary); }
inline void styleDangerButton (juce::TextButton& button) { styleButton (button, ButtonRole::danger); }
// Kept for source compatibility; new call sites declare their action role.
inline void styleAccentButton (juce::TextButton& button) { stylePrimaryButton (button); }

class WheelEditIntent final : public juce::DynamicObject, private juce::MouseListener
{
public:
    explicit WheelEditIntent(juce::Component& component):owner(&component){component.addMouseListener(this,true);enable(false);}
    ~WheelEditIntent() override{if(owner)owner->removeMouseListener(this);}
    static void attach(juce::Component& component)
    {
        const juce::Identifier key("sparc.wheelEditIntent");
        if(!component.getProperties().contains(key))component.getProperties().set(key,juce::var(new WheelEditIntent(component)));
    }
private:
    friend struct WheelEditIntentTestAccess;
    void enable(bool value)
    {
        if(auto* slider=dynamic_cast<juce::Slider*>(owner.getComponent()))slider->setScrollWheelEnabled(value);
        if(auto* combo=dynamic_cast<juce::ComboBox*>(owner.getComponent()))combo->setScrollWheelEnabled(value);
    }
    void mouseDown(const juce::MouseEvent& event) override{if(event.mods.isLeftButtonDown())enable(true);}
    void mouseExit(const juce::MouseEvent&) override{enable(false);}
    juce::Component::SafePointer<juce::Component> owner;
};

inline void styleComboBox (juce::ComboBox& combo)
{
    WheelEditIntent::attach(combo);
    combo.setColour (juce::ComboBox::backgroundColourId, controlBackgroundColour());
    combo.setColour (juce::ComboBox::textColourId, textColour());
    combo.setColour (juce::ComboBox::outlineColourId, borderColour());
    combo.setColour (juce::ComboBox::arrowColourId, textColour());
    combo.setColour (juce::ComboBox::buttonColourId, controlBackgroundColour());
    applyEditableTextColours (combo);
}

// JUCE tab activation calls toFront(true). Let the page receive that focus
// without selecting or activating its first numeric step button. Descendant
// controls retain normal keyboard traversal; mouse focus remains intentional.
inline void usePassivePageFocus (juce::Component& page)
{
    page.setWantsKeyboardFocus(true);
    page.setMouseClickGrabsKeyboardFocus(false);
}

inline void styleSliderTextBox (juce::Slider& slider)
{
    // Page navigation must never edit a value merely because it is hovered.
    // Drag/click or type into the value box for an intentional adjustment.
    WheelEditIntent::attach(slider);
    // Controls use neutral ink; plot series retain their own semantic colours.
    slider.setColour (juce::Slider::thumbColourId, sliderControlColour());
    slider.setColour (juce::Slider::trackColourId, sliderControlColour());
    slider.setColour (juce::Slider::textBoxTextColourId, textColour());
    slider.setColour (juce::Slider::textBoxBackgroundColourId, controlBackgroundColour());
    slider.setColour (juce::Slider::textBoxOutlineColourId, borderColour());
    applyEditableTextColours (slider);
}

inline void styleTextEditor (juce::TextEditor& editor)
{
    applyEditableTextColours (editor);
    editor.setColour (juce::TextEditor::shadowColourId, juce::Colours::transparentBlack);
    if (editor.getFont().getHeight() < secondaryFontSize)
    {
        const auto font = editor.getFont().withHeight (secondaryFontSize);
        editor.setFont (font);
        editor.applyFontToAllText (font, true);
    }
}

inline void styleSingleLineTextEditor (juce::TextEditor& editor)
{
    styleTextEditor (editor);
    const juce::Font font { juce::FontOptions (bodyFontSize) };
    editor.setMultiLine (false, false);
    editor.setScrollbarsShown (false);
    editor.setIndents (7, 2);
    editor.setFont (font);
    editor.applyFontToAllText (font, true);
}

class ScopedPlotClip
{
public:
    ScopedPlotClip (juce::Graphics& graphics, juce::Rectangle<int> plotArea)
        : savedState (graphics)
    {
        graphics.reduceClipRegion (plotArea);
    }

private:
    juce::Graphics::ScopedSaveState savedState;
};

inline void styleSingleLineNumericEditor (juce::TextEditor& editor)
{
    editor.getProperties().set ("sparc.numericEditor", true);
    styleSingleLineTextEditor (editor);
}

inline juce::String formatNumericEditorValue (double value, int maximumDecimals = 3)
{
    if (! std::isfinite (value))
        return {};

    const auto decimals = juce::jlimit (0, 9, maximumDecimals);
    const auto scale = std::pow (10.0, decimals);
    const auto scaled = value * scale;
    const auto rounded = std::round (std::nextafter (
        scaled,
        scaled < 0.0 ? -std::numeric_limits<double>::infinity()
                     : std::numeric_limits<double>::infinity())) / scale;
    const auto zeroThreshold = 0.5 / scale;
    const auto displayValue = std::abs (rounded) < zeroThreshold ? 0.0 : rounded;
    auto text = juce::String (displayValue, decimals);
    if (decimals > 0)
        text = text.trimCharactersAtEnd ("0").trimCharactersAtEnd (".");
    return text;
}

inline void stylePopupLookAndFeel (juce::LookAndFeel& lookAndFeel)
{
    lookAndFeel.setColour (juce::PopupMenu::backgroundColourId, controlBackgroundColour());
    lookAndFeel.setColour (juce::PopupMenu::textColourId, textColour());
    lookAndFeel.setColour (juce::PopupMenu::headerTextColourId, textColour());
    lookAndFeel.setColour (juce::PopupMenu::highlightedBackgroundColourId, selectionColour());
    lookAndFeel.setColour (juce::PopupMenu::highlightedTextColourId, textColour());
    lookAndFeel.setColour (juce::ListBox::backgroundColourId, controlBackgroundColour());
    lookAndFeel.setColour (juce::ListBox::textColourId, textColour());
    lookAndFeel.setColour (juce::Label::textColourId, textColour());
    lookAndFeel.setColour (juce::ToggleButton::textColourId, textColour());
    lookAndFeel.setColour (juce::ToggleButton::tickColourId, darkTickColour());
    applyEditableTextColours (lookAndFeel);
}

inline void applyThemeRecursively (juce::Component& component)
{
    if (auto* label = dynamic_cast<juce::Label*> (&component))
    {
        label->setColour (juce::Label::textColourId, textColour());
        label->setColour (juce::Label::backgroundColourId, juce::Colours::transparentBlack);
        applyEditableTextColours (*label);
    }
    else if (auto* slider = dynamic_cast<juce::Slider*> (&component))
    {
        styleSliderTextBox (*slider);
    }
    else if (auto* combo = dynamic_cast<juce::ComboBox*> (&component))
    {
        styleComboBox (*combo);
    }
    else if (auto* toggle = dynamic_cast<juce::ToggleButton*> (&component))
    {
        toggle->setColour (juce::ToggleButton::textColourId, textColour());
        // Explicit tick colours identify plot series; the LookAndFeel paints
        // these as a swatch while keeping the label and check mark black.
    }
    else if (auto* textButton = dynamic_cast<juce::TextButton*> (&component))
    {
        const auto fill = textButton->findColour (juce::TextButton::buttonColourId);
        textButton->setColour (juce::TextButton::textColourOffId,
            buttonForeground (fill));
        textButton->setColour (juce::TextButton::textColourOnId, textColour());
    }
    else if (auto* editor = dynamic_cast<juce::TextEditor*> (&component))
    {
        styleTextEditor (*editor);
    }

    for (auto* child : component.getChildren())
        applyThemeRecursively (*child);
}

inline void restyleEditorContent (juce::TextEditor& editor, juce::Font font)
{
    editor.setFont (font);
    editor.applyFontToAllText (font, true);
    editor.applyColourToAllText (textColour(), true);
}

inline void setStyledEditorText (juce::TextEditor& editor, const juce::String& text, juce::Font font)
{
    editor.setText (text, juce::dontSendNotification);
    restyleEditorContent (editor, font);
}

inline float calculateTextHeight (const juce::String& text, float width, const juce::Font& font, juce::Colour colour = mutedTextColour())
{
    if (text.isEmpty() || width <= 0.0f)
        return 0.0f;

    juce::AttributedString attributed;
    attributed.setWordWrap (juce::AttributedString::WordWrap::byWord);
    attributed.append (text, font, colour);

    juce::TextLayout layout;
    layout.createLayout (attributed, width);
    return std::ceil (layout.getHeight());
}

inline int calculateEditorHeight (const juce::String& text,
                                  int width,
                                  juce::Font font,
                                  int minHeight,
                                  int verticalPadding,
                                  int maxHeight)
{
    const auto textHeight = calculateTextHeight (text, (float) juce::jmax (1, width - 10), font, textColour());
    return juce::jlimit (minHeight, maxHeight, (int) std::ceil (textHeight) + verticalPadding);
}
} // namespace xtc::ui
