#include "ModerLookAndFeel.h"
#include "Theme.h"

namespace moder
{

ModerLookAndFeel::ModerLookAndFeel()
{
    refreshColours();
}

void ModerLookAndFeel::refreshColours()
{
    setColour (juce::ResizableWindow::backgroundColourId, theme::background);
    setColour (juce::Label::textColourId, theme::text);
    setColour (juce::ComboBox::textColourId, theme::textStrong);   // labels are recreated on look-and-feel changes
    setColour (juce::ComboBox::arrowColourId, theme::textMuted);
    setColour (juce::Slider::textBoxTextColourId, theme::text);
    setColour (juce::Slider::textBoxBackgroundColourId, juce::Colours::transparentBlack);
    setColour (juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
    setColour (juce::Slider::textBoxHighlightColourId, theme::pitch.withAlpha (0.25f));
    setColour (juce::Slider::rotarySliderOutlineColourId, theme::track);
    setColour (juce::TextEditor::textColourId, theme::textStrong);
    setColour (juce::TextEditor::backgroundColourId, theme::panel);
    setColour (juce::TextEditor::highlightColourId, theme::pitch.withAlpha (0.25f));
    setColour (juce::TextEditor::focusedOutlineColourId, theme::pitch);
    setColour (juce::CaretComponent::caretColourId, theme::textStrong);
    setColour (juce::PopupMenu::backgroundColourId, theme::panel);
    setColour (juce::PopupMenu::textColourId, theme::textStrong);
    setColour (juce::PopupMenu::highlightedBackgroundColourId, theme::grid);
    setColour (juce::PopupMenu::highlightedTextColourId, theme::textStrong);
    setColour (juce::BubbleComponent::backgroundColourId, theme::panel);
    setColour (juce::BubbleComponent::outlineColourId, theme::panelBorder);
    setColour (juce::TooltipWindow::backgroundColourId, theme::tooltipBg);
    setColour (juce::TooltipWindow::outlineColourId, theme::tooltipEdge);
    setColour (juce::TooltipWindow::textColourId, juce::Colours::white);
}

//==============================================================================
namespace
{
    constexpr float tooltipPadX = 10.0f, tooltipPadY = 6.0f, tooltipMaxWidth = 280.0f;
    constexpr int   tooltipShadow = 6;   // room around the bubble for its drop shadow

    juce::TextLayout layoutTooltip (const juce::String& text, juce::Colour colour)
    {
        juce::AttributedString s;
        s.setJustification (juce::Justification::centredLeft);
        s.append (text, theme::font (13.0f), colour);

        juce::TextLayout tl;
        tl.createLayoutWithBalancedLineLengths (s, tooltipMaxWidth);
        return tl;
    }
}

juce::Rectangle<int> ModerLookAndFeel::getTooltipBounds (const juce::String& tipText, juce::Point<int> screenPos,
                                                         juce::Rectangle<int> parentArea)
{
    const auto tl = layoutTooltip (tipText, juce::Colours::white);
    const int w = (int) std::ceil (tl.getWidth()  + tooltipPadX * 2.0f) + tooltipShadow * 2;
    const int h = (int) std::ceil (tl.getHeight() + tooltipPadY * 2.0f) + tooltipShadow * 2;

    return juce::Rectangle<int> (screenPos.x > parentArea.getCentreX() ? screenPos.x - (w + 4) : screenPos.x + 12,
                                 screenPos.y > parentArea.getCentreY() ? screenPos.y - (h + 2) : screenPos.y + 14,
                                 w, h)
             .constrainedWithin (parentArea);
}

void ModerLookAndFeel::drawTooltip (juce::Graphics& g, const juce::String& text, int width, int height)
{
    const auto bubble = juce::Rectangle<float> ((float) width, (float) height).reduced ((float) tooltipShadow);
    constexpr float radius = 7.0f;

    juce::Path p;
    p.addRoundedRectangle (bubble, radius);
    juce::DropShadow (theme::shadow.withAlpha (theme::isDark ? 0.5f : 0.25f), tooltipShadow, { 0, 2 }).drawForPath (g, p);

    g.setColour (findColour (juce::TooltipWindow::backgroundColourId));
    g.fillPath (p);
    g.setColour (findColour (juce::TooltipWindow::outlineColourId));
    g.strokePath (p, juce::PathStrokeType (1.0f));

    layoutTooltip (text, findColour (juce::TooltipWindow::textColourId))
        .draw (g, bubble.reduced (tooltipPadX, tooltipPadY));
}

void ModerLookAndFeel::drawCard (juce::Graphics& g, juce::Rectangle<float> bounds, float radius)
{
    juce::Path p;
    p.addRoundedRectangle (bounds, radius);

    juce::DropShadow (theme::shadow.withAlpha (theme::isDark ? 0.35f : 0.10f), 18, { 0, 5 }).drawForPath (g, p);

    g.setColour (theme::panel);
    g.fillPath (p);

    g.setColour (theme::panelBorder);
    g.strokePath (p, juce::PathStrokeType (1.0f));
}

void ModerLookAndFeel::drawRotarySlider (juce::Graphics& g, int x, int y, int width, int height, float sliderPos,
                                         float startAngle, float endAngle, juce::Slider& slider)
{
    const auto accent  = slider.findColour (juce::Slider::rotarySliderFillColourId);
    const bool enabled = slider.isEnabled();
    const auto bounds  = juce::Rectangle<int> (x, y, width, height).toFloat().reduced (3.0f);
    const auto centre  = bounds.getCentre();
    const float radius = juce::jmin (bounds.getWidth(), bounds.getHeight()) * 0.5f;
    const float lineW  = juce::jmax (3.0f, radius * 0.15f);
    const float arcR   = radius - lineW * 0.5f;
    const float angle  = startAngle + sliderPos * (endAngle - startAngle);

    // Track
    juce::Path track;
    track.addCentredArc (centre.x, centre.y, arcR, arcR, 0.0f, startAngle, endAngle, true);
    g.setColour (theme::track);
    g.strokePath (track, { lineW, juce::PathStrokeType::curved, juce::PathStrokeType::rounded });

    // Value arc - bipolar params fill from the centre
    const bool bipolar = slider.getMinimum() < 0.0 && slider.getMaximum() > 0.0;
    const float from = bipolar ? startAngle + (float) slider.valueToProportionOfLength (0.0) * (endAngle - startAngle)
                               : startAngle;

    if (std::abs (angle - from) > 0.001f)
    {
        juce::Path value;
        value.addCentredArc (centre.x, centre.y, arcR, arcR, 0.0f, juce::jmin (from, angle), juce::jmax (from, angle), true);
        g.setColour (enabled ? accent : accent.withSaturation (0.15f).withAlpha (0.5f));
        g.strokePath (value, { lineW, juce::PathStrokeType::curved, juce::PathStrokeType::rounded });
    }

    // Knob body
    const float bodyR = arcR - lineW * 1.25f;
    juce::Path body;
    body.addEllipse (juce::Rectangle<float> (bodyR * 2.0f, bodyR * 2.0f).withCentre (centre));

    juce::DropShadow (theme::shadow.withAlpha (theme::isDark ? 0.45f : 0.18f), 8, { 0, 2 }).drawForPath (g, body);

    g.setGradientFill (juce::ColourGradient (theme::knobTop, centre.x, centre.y - bodyR,
                                             theme::knobBottom, centre.x, centre.y + bodyR, false));
    g.fillPath (body);
    g.setColour (theme::panelBorder);
    g.strokePath (body, juce::PathStrokeType (1.0f));

    // Pointer
    const auto tip   = centre.getPointOnCircumference (bodyR * 0.78f, angle);
    const auto inner = centre.getPointOnCircumference (bodyR * 0.28f, angle);
    g.setColour (enabled ? theme::textStrong : theme::textMuted);
    g.drawLine ({ inner, tip }, juce::jmax (2.0f, bodyR * 0.12f));
    g.setColour (enabled ? accent : theme::textMuted);
    g.fillEllipse (juce::Rectangle<float> (4.0f, 4.0f).withCentre (tip));
}

void ModerLookAndFeel::drawToggleButton (juce::Graphics& g, juce::ToggleButton& button, bool highlighted, bool)
{
    auto bounds = button.getLocalBounds().toFloat();
    const auto accent = button.findColour (juce::ToggleButton::tickColourId);
    const bool on = button.getToggleState();

    const float h = juce::jmin (18.0f, bounds.getHeight());
    const float w = h * 1.85f;
    auto pill = bounds.removeFromRight (w).withSizeKeepingCentre (w, h);

    if (button.getButtonText().isNotEmpty())
    {
        g.setColour (theme::text);
        g.setFont (theme::font (12.0f, true));
        g.drawText (button.getButtonText(), bounds.reduced (2.0f, 0.0f), juce::Justification::centredRight);
    }

    g.setColour (on ? accent : (highlighted ? theme::panelBorder.darker (0.08f) : theme::track.darker (0.04f)));
    g.fillRoundedRectangle (pill, h * 0.5f);

    const float d = h - 4.0f;
    auto thumb = juce::Rectangle<float> (d, d).withCentre ({ on ? pill.getRight() - h * 0.5f : pill.getX() + h * 0.5f,
                                                             pill.getCentreY() });
    juce::Path tp;
    tp.addEllipse (thumb);
    juce::DropShadow (juce::Colours::black.withAlpha (0.2f), 3, { 0, 1 }).drawForPath (g, tp);
    g.setColour (juce::Colours::white);
    g.fillPath (tp);
}

void ModerLookAndFeel::drawComboBox (juce::Graphics& g, int width, int height, bool,
                                     int, int, int, int, juce::ComboBox& box)
{
    const auto accent = box.findColour (juce::ComboBox::focusedOutlineColourId);
    auto r = juce::Rectangle<float> (0.0f, 0.0f, (float) width, (float) height).reduced (1.0f);
    const float radius = r.getHeight() * 0.5f;

    g.setColour (box.isMouseOver (true) ? accent.withAlpha (0.08f) : theme::panel);
    g.fillRoundedRectangle (r, radius);
    g.setColour (box.isMouseOver (true) ? accent.withAlpha (0.7f) : theme::panelBorder.darker (0.05f));
    g.drawRoundedRectangle (r, radius, 1.2f);

    // Chevron
    const float cx = r.getRight() - 12.0f, cy = r.getCentreY();
    juce::Path chevron;
    chevron.startNewSubPath (cx - 3.5f, cy - 1.5f);
    chevron.lineTo (cx, cy + 2.0f);
    chevron.lineTo (cx + 3.5f, cy - 1.5f);
    g.setColour (accent);
    g.strokePath (chevron, { 1.6f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded });
}

juce::Font ModerLookAndFeel::getComboBoxFont (juce::ComboBox&)
{
    return theme::font (11.5f, true);
}

void ModerLookAndFeel::positionComboBoxText (juce::ComboBox& box, juce::Label& label)
{
    label.setBounds (8, 1, box.getWidth() - 26, box.getHeight() - 2);
    label.setFont (getComboBoxFont (box));
    label.setColour (juce::Label::textColourId, box.findColour (juce::ComboBox::textColourId));
}

juce::Font ModerLookAndFeel::getPopupMenuFont()
{
    return theme::font (13.0f);
}

juce::Label* ModerLookAndFeel::createSliderTextBox (juce::Slider& slider)
{
    auto* l = LookAndFeel_V4::createSliderTextBox (slider);
    l->setFont (theme::font (11.5f));
    l->setColour (juce::Label::textColourId, theme::text);
    l->setColour (juce::Label::backgroundColourId, juce::Colours::transparentBlack);
    l->setColour (juce::Label::outlineColourId, juce::Colours::transparentBlack);
    l->setColour (juce::Label::textWhenEditingColourId, theme::textStrong);
    l->setColour (juce::Label::backgroundWhenEditingColourId, theme::panel);
    l->setColour (juce::Label::outlineWhenEditingColourId, theme::pitch);
    return l;
}

juce::Font ModerLookAndFeel::getLabelFont (juce::Label& label)
{
    return label.getFont();
}

} // namespace moder
