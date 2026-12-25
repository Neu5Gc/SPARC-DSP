#pragma once
#include "UiTheme.h"

namespace xtc::ui
{
// One application-owned style is inherited by pages, nested tabs and dialogs.
// This class paints controls only: it never changes values, layout or actions.
class SparcLookAndFeel final : public juce::LookAndFeel_V4
{
public:
    SparcLookAndFeel()
    {
        // One font for Latin and Korean. A missing name makes JUCE mix two fonts of different size.
       #if JUCE_MAC
        setDefaultSansSerifTypefaceName ("Apple SD Gothic Neo");
       #else
        setDefaultSansSerifTypefaceName ("Malgun Gothic");
       #endif
        stylePopupLookAndFeel (*this);
        setColour (juce::TextButton::buttonColourId, controlBackgroundColour());
        setColour (juce::TextButton::buttonOnColourId, selectionColour());
        setColour (juce::TextButton::textColourOffId, textColour());
        setColour (juce::TextButton::textColourOnId, textColour());
        setColour (juce::ComboBox::backgroundColourId, controlBackgroundColour());
        setColour (juce::ComboBox::textColourId, textColour());
        setColour (juce::ComboBox::outlineColourId, borderColour());
        setColour (juce::ComboBox::arrowColourId, textColour());
        setColour (juce::Slider::textBoxTextColourId, textColour());
        setColour (juce::Slider::textBoxBackgroundColourId, controlBackgroundColour());
        setColour (juce::Slider::textBoxOutlineColourId, borderColour());
        setColour (juce::Slider::thumbColourId, sliderControlColour());
        setColour (juce::Slider::trackColourId, sliderControlColour());
        setColour (juce::Slider::backgroundColourId, borderColour());
        setColour (juce::TextEditor::shadowColourId, juce::Colours::transparentBlack);
        setColour (juce::ScrollBar::thumbColourId, mutedTextColour());
        setColour (juce::TabbedComponent::backgroundColourId, bodyColour());
        setColour (juce::TabbedButtonBar::tabTextColourId, textColour());
        setColour (juce::TabbedButtonBar::frontTextColourId, textColour());
        setColour (juce::TooltipWindow::backgroundColourId, controlBackgroundColour());
        setColour (juce::TooltipWindow::textColourId, textColour());
        setColour (juce::TooltipWindow::outlineColourId, borderColour());
        setColour (juce::AlertWindow::backgroundColourId, bodyColour());
        setColour (juce::AlertWindow::textColourId, textColour());
        setColour (juce::AlertWindow::outlineColourId, borderColour());
    }

    juce::Font getTextButtonFont (juce::TextButton&, int height) override
    { return juce::FontOptions (juce::jlimit (captionFontSize, bodyFontSize, height * 0.65f)); }
    juce::Font getComboBoxFont (juce::ComboBox&) override
    { return juce::FontOptions (bodyFontSize); }
    juce::Font getLabelFont (juce::Label& label) override
    { return label.getFont().withHeight (juce::jmax (secondaryFontSize, label.getFont().getHeight())); }
    juce::Font getPopupMenuFont() override
    { return juce::FontOptions (bodyFontSize); }
    juce::Font getAlertWindowTitleFont() override
    { return juce::FontOptions (24.0f, juce::Font::bold); }
    juce::Font getAlertWindowMessageFont() override
    { return juce::FontOptions (bodyFontSize); }
    juce::Font getAlertWindowFont() override
    { return juce::FontOptions (bodyFontSize); }
    void drawAlertBox (juce::Graphics& g, juce::AlertWindow& alert,
                       const juce::Rectangle<int>&, juce::TextLayout& textLayout) override
    {
        paintRoundedPanel (g, alert.getLocalBounds().toFloat().reduced (1),
                           bodyColour(), borderColour(), controlRadius);
        const bool hasIcon = alert.getAlertType() != juce::MessageBoxIconType::NoIcon;
        if (hasIcon)
        {
            // Keep the standard 80px layout allowance, but use a contained icon
            // instead of V4's oversized, cropped decorative watermark.
            const juce::Rectangle<float> icon (28, 30, 36, 36);
            paintRoundedPanel (g, icon, selectionColour(), borderColour(), controlRadius);
            const auto symbol = alert.getAlertType() == juce::MessageBoxIconType::WarningIcon ? "!"
                : alert.getAlertType() == juce::MessageBoxIconType::InfoIcon ? "i" : "?";
            g.setColour (textColour());
            g.setFont (juce::FontOptions (24.0f, juce::Font::bold));
            g.drawText (symbol, icon, juce::Justification::centred, false);
        }
        // AlertWindow already measures and wraps the title and body together.
        // Draw that layout once, keeping its y origin compatible with its fields.
        textLayout.draw (g, alert.getLocalBounds().toFloat().reduced (20, 0)
            .withTrimmedLeft (hasIcon ? 80.0f : 0.0f).withTrimmedTop (30.0f));
    }
    juce::Label* createSliderTextBox (juce::Slider& slider) override
    {
        auto* label = juce::LookAndFeel_V4::createSliderTextBox (slider);
        label->setFont (juce::FontOptions (bodyFontSize));
        label->getProperties().set ("sparc.sliderValue", true);
        return label;
    }
    juce::Rectangle<int> getTooltipBounds (const juce::String& text, juce::Point<int> position,
                                          juce::Rectangle<int> parent) override
    {
        const auto layout = tooltipLayout (text, (float) juce::jlimit (1, 500, parent.getWidth() - 16));
        const int width = (int) std::ceil (layout.getWidth()) + 16;
        const int height = (int) std::ceil (layout.getHeight()) + 12;
        return juce::Rectangle<int> (position.x > parent.getCentreX() ? position.x - width - 12 : position.x + 24,
                                     position.y > parent.getCentreY() ? position.y - height - 6 : position.y + 6,
                                     width, height).constrainedWithin (parent);
    }
    void drawTooltip (juce::Graphics& g, const juce::String& text, int width, int height) override
    {
        // TooltipWindow captures must include every corner pixel. An opaque
        // rectangular surface also keeps disabled-row help easy to separate.
        g.fillAll(controlBackgroundColour().withAlpha(1.0f));
        g.setColour(borderColour());g.drawRect(juce::Rectangle<int>(width,height),1);
        tooltipLayout (text, (float) juce::jmax (1, width - 16))
            .draw (g, juce::Rectangle<float> (8.0f, 6.0f, (float) width - 16, (float) height - 12));
    }
    void drawButtonBackground (juce::Graphics& g, juce::Button& button,
                               const juce::Colour&, bool over, bool down) override
    {
        auto bounds = button.getLocalBounds().toFloat().reduced (1.5f);
        auto fill = buttonFill (button);
        if (button.isEnabled() && down) fill = fill.darker (0.04f);
        else if (button.isEnabled() && over) fill = buttonRole (button) == ButtonRole::primary ? fill.darker (0.06f) : fill.interpolatedWith (selectionColour(), 0.35f);
        const auto outline = !button.isEnabled() ? borderColour()
            : buttonRole (button) == ButtonRole::danger ? dangerColour()
            : button.getToggleState() || buttonRole (button) == ButtonRole::primary ? textColour() : borderColour();
        paintRoundedPanel (g, bounds, fill, outline, controlRadius);
        focus (g, button);
        // The ring has the colour of a dark fill, so set it off with a light one inside.
        if (button.isEnabled() && button.hasKeyboardFocus (true) && fill.getPerceivedBrightness() < 0.55f)
        {
            g.setColour (cardColour());
            g.drawRoundedRectangle (button.getLocalBounds().toFloat().reduced (3.5f), controlRadius, 2.0f);
        }
    }
    void drawButtonText (juce::Graphics& g, juce::TextButton& button, bool, bool) override
    {
        const auto fill = buttonFill (button);
        g.setColour (button.isEnabled() ? buttonForeground (fill) : mutedTextColour());
        auto font = getTextButtonFont (button, button.getHeight());
        if (buttonRole (button) == ButtonRole::primary || button.getToggleState()) font = font.boldened();
        g.setFont (font);
        g.drawFittedText (button.getButtonText(), button.getLocalBounds().reduced (button.getWidth() < 40 ? 2 : 8, 1),
                         juce::Justification::centred, 1, 0.95f);
    }
    void drawToggleButton (juce::Graphics& g, juce::ToggleButton& button, bool over, bool down) override
    {
        const auto size = juce::jmin (20.0f, button.getHeight() - 4.0f);
        const auto y = (button.getHeight() - size) * 0.5f;
        const auto box = juce::Rectangle<float> (3.0f, y, size, size);
        const auto selected = button.getToggleState();
        const auto ink = button.isEnabled() ? selectionColour() : disabledControlColour();
        g.setColour (selected ? ink : controlBackgroundColour());
        if (button.getRadioGroupId() != 0) g.fillEllipse (box); else g.fillRoundedRectangle (box, controlRadius);
        g.setColour (button.isEnabled() && selected ? textColour() : borderColour());
        if (button.getRadioGroupId() != 0) g.drawEllipse (box, 1.3f); else g.drawRoundedRectangle (box, controlRadius, 1.3f);
        if ((bool) button.getProperties().getWithDefault ("sparc.plotLegend", false))
        {
            g.setColour (button.findColour (juce::ToggleButton::tickColourId));
            g.fillRect (box.withHeight (3).withY (box.getBottom() - 3));
        }
        if (selected)
        {
            g.setColour (button.isEnabled() ? textColour() : mutedTextColour());
            if (button.getRadioGroupId() != 0) g.fillEllipse (box.reduced (5.0f));
            else
            {
                juce::Path tick; tick.startNewSubPath (box.getX() + 4, box.getY() + size * .52f);
                tick.lineTo (box.getX() + size * .43f, box.getBottom() - 4);
                tick.lineTo (box.getRight() - 3, box.getY() + 4);
                g.strokePath (tick, juce::PathStrokeType (2.0f));
            }
        }
        g.setColour (button.isEnabled() ? textColour() : mutedTextColour());
        g.setFont (juce::FontOptions (bodyFontSize));
        g.drawFittedText (button.getButtonText(), button.getLocalBounds().withTrimmedLeft (30).reduced (0, 1),
                         juce::Justification::centredLeft, 2, 0.95f);
        if ((over || down) && button.isEnabled()) { g.setColour (borderColour()); g.drawRoundedRectangle (box.expanded (1), controlRadius, 1); }
        focus (g, button);
    }
    void drawComboBox (juce::Graphics& g, int width, int height, bool,
                       int, int, int, int, juce::ComboBox& box) override
    {
        paintRoundedPanel (g, box.getLocalBounds().toFloat().reduced (1),
            box.isEnabled() ? controlBackgroundColour() : disabledControlColour(),
            borderColour(), controlRadius);
        juce::Path arrow; const float x = width - 18.0f, y = height * .5f;
        arrow.startNewSubPath (x - 4, y - 2); arrow.lineTo (x, y + 2); arrow.lineTo (x + 4, y - 2);
        g.setColour (box.isEnabled() ? textColour() : mutedTextColour());g.strokePath (arrow, juce::PathStrokeType (1.7f));
        focus (g, box);
    }
    void drawComboBoxTextWhenNothingSelected (juce::Graphics& g, juce::ComboBox& box, juce::Label& label) override
    {
        const auto font = getLabelFont (label);
        const auto area = getLabelBorderSize (label).subtractedFrom (label.getLocalBounds());
        g.setColour (textColour()); g.setFont (font);
        g.drawFittedText (box.getTextWhenNothingSelected(), area, label.getJustificationType(),
            juce::jmax (1, (int) (area.getHeight() / font.getHeight())), juce::jmax (0.95f, label.getMinimumHorizontalScale()));
    }
    void fillTextEditorBackground (juce::Graphics& g, int, int, juce::TextEditor& editor) override
    {
        // Includes file paths and disabled ancestor groups, not just numbers.
        g.fillAll (!editor.isEnabled() ? disabledControlColour()
            : readableControlFill (editor.findColour (juce::TextEditor::backgroundColourId)));
    }
    void drawTextEditorOutline (juce::Graphics& g, int, int, juce::TextEditor& editor) override
    {
        if (editor.isEnabled() && editor.hasKeyboardFocus (true)) focus (g, editor);
        else { g.setColour (borderColour()); g.drawRect (editor.getLocalBounds().reduced (1), 1); }
    }
    void drawTabButton (juce::TabBarButton& tab, juce::Graphics& g, bool over, bool) override
    {
        const bool selected = tab.isFrontTab();
        const auto bounds = tab.getLocalBounds().toFloat().reduced (1);
        auto fill = selected ? selectionColour() : (over ? cardColour() : bodyColour());
        if (!tab.isEnabled()) fill = bodyColour();
        paintRoundedPanel (g, bounds, fill, selected ? textColour() : borderColour(), controlRadius);
        g.setColour (tab.isEnabled() ? textColour() : mutedTextColour());
        g.setFont (juce::FontOptions (bodyFontSize, selected ? juce::Font::bold : juce::Font::plain));
        g.drawFittedText (tab.getButtonText(), tab.getLocalBounds().reduced (10, 3), juce::Justification::centred, 1, 0.95f);
        if (selected) { g.setColour (textColour());g.fillRect (tab.getLocalBounds().reduced (10, 0).removeFromBottom (3).translated (0, -3)); }
        focus (g, tab);
    }
    void drawLabel (juce::Graphics& g, juce::Label& label) override
    {
        auto fill = readableControlFill (label.findColour (juce::Label::backgroundColourId));
        if ((bool) label.getProperties().getWithDefault ("sparc.sliderValue", false))
            if (const auto* slider = dynamic_cast<juce::Slider*> (label.getParentComponent()))
            {
                // isEnabled includes the parent/card state. Resolve at paint time
                // so disabling/re-enabling never rewrites the configured colours.
                if (!slider->isEnabled()) fill = disabledControlColour();
                else if (slider->getSliderStyle() != juce::Slider::LinearBar
                      && slider->getSliderStyle() != juce::Slider::LinearBarVertical)
                    fill = readableControlFill (slider->findColour (juce::Slider::textBoxBackgroundColourId));
            }
        g.fillAll (fill);
        // JUCE's AlertWindow includes an intentionally transparent Label for
        // screen readers. Invisible text stays invisible; visible labels retain
        // their semantic foreground (including warning and secondary copy).
        if (!label.isBeingEdited() && !label.findColour (juce::Label::textColourId).isTransparent())
        {
            const auto font = getLabelFont (label);
            g.setFont (font); g.setColour (label.findColour (juce::Label::textColourId));
            const auto area = getLabelBorderSize (label).subtractedFrom (label.getLocalBounds());
            g.drawFittedText (label.getText(), area, label.getJustificationType(),
                juce::jmax (1, (int) (area.getHeight() / font.getHeight())), juce::jmax (0.95f, label.getMinimumHorizontalScale()));
        }
        g.setColour (label.findColour (juce::Label::outlineColourId));
        g.drawRect (label.getLocalBounds());
    }
    void drawPopupMenuItem (juce::Graphics& g, const juce::Rectangle<int>& area,
        bool separator, bool active, bool highlighted, bool ticked, bool subMenu,
        const juce::String& text, const juce::String& shortcut,
        const juce::Drawable* icon, const juce::Colour*) override
    {
        // Do not fade or invert disabled/selected menu text. Disabled items retain
        // their real menu state; this argument controls the base painter only.
        if (!active && !separator) { g.setColour (bodyColour()); g.fillRect (area.reduced (1)); }
        const auto ink = active ? textColour() : mutedTextColour();
        juce::LookAndFeel_V4::drawPopupMenuItem (g, area, separator, true,
            highlighted && active, ticked, subMenu, text, shortcut, icon, &ink);
        if (!active && !separator)
        { g.setColour (borderColour()); g.fillRect (area.getX()+2, area.getY()+4, 2, juce::jmax (0, area.getHeight()-8)); }
    }
    int getTabButtonBestWidth (juce::TabBarButton& tab, int) override
    { return juce::jmax (72, (int) std::ceil (juce::GlyphArrangement::getStringWidth (juce::Font (juce::FontOptions (bodyFontSize, juce::Font::bold)), tab.getButtonText())) + 28); }
private:
    static juce::Colour buttonFill (const juce::Button& button)
    {
        if (!button.isEnabled()) return disabledControlColour();
        const auto fill = button.findColour (button.getToggleState()
            ? juce::TextButton::buttonOnColourId : juce::TextButton::buttonColourId);
        return buttonRole (button) == ButtonRole::primary ? fill : readableControlFill (fill);
    }
    static juce::TextLayout tooltipLayout (const juce::String& text, float width)
    {
        juce::AttributedString content;
        content.setWordWrap (juce::AttributedString::WordWrap::byWord);
        content.append (text, juce::FontOptions (secondaryFontSize), textColour());
        juce::TextLayout layout;
        layout.createLayout (content, width);
        return layout;
    }
    static void focus (juce::Graphics& g, juce::Component& component)
    {
        if (component.isEnabled() && component.hasKeyboardFocus (true))
        {
            g.setColour (focusColour());
            g.drawRoundedRectangle (component.getLocalBounds().toFloat().reduced (1), controlRadius, 2.0f);
        }
    }
};
}
