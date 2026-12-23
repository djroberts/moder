#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "Theme.h"
#include <functional>

namespace moder
{

/** Segmented pill tab strip. Selecting a tab calls onChange; the owner shows/hides its panels. */
class TabBar final : public juce::Component, public juce::SettableTooltipClient
{
public:
    TabBar (juce::StringArray tabLabels, std::vector<juce::Colour> tabAccents)
        : labels (std::move (tabLabels)), accents (std::move (tabAccents))
    {
        setMouseCursor (juce::MouseCursor::PointingHandCursor);
    }

    int getSelected() const noexcept { return selected; }

    void setSelected (int index)
    {
        index = juce::jlimit (0, labels.size() - 1, index);
        if (index == selected)
            return;
        selected = index;
        repaint();
        if (onChange)
            onChange (selected);
    }

    std::function<void (int)> onChange;

    /** Small dot on a tab (e.g. "this section is active" while another tab is shown). */
    void setBadge (int index, bool show, juce::Colour colour)
    {
        badges.resize ((size_t) labels.size());
        auto& badge = badges[(size_t) juce::jlimit (0, labels.size() - 1, index)];
        const auto newColour = show ? colour : juce::Colours::transparentBlack;
        if (badge == newColour)
            return;
        badge = newColour;
        repaint();
    }

    void paint (juce::Graphics& g) override
    {
        auto b = getLocalBounds().toFloat();
        g.setColour (theme::track);
        g.fillRoundedRectangle (b, b.getHeight() * 0.5f);

        for (int i = 0; i < labels.size(); ++i)
        {
            auto seg = segment (i);
            const bool on = i == selected;
            const auto accent = accents[(size_t) juce::jmin (i, (int) accents.size() - 1)];

            if (on)
            {
                juce::Path pill;
                pill.addRoundedRectangle (seg, seg.getHeight() * 0.5f);
                juce::DropShadow (accent.withAlpha (0.35f), 6, { 0, 2 }).drawForPath (g, pill);
                g.setColour (accent);
                g.fillPath (pill);
            }

            g.setColour (on ? juce::Colours::white : theme::textMuted);
            g.setFont (theme::font (12.0f, true));
            g.drawText (labels[i], seg, juce::Justification::centred);

            if (! on && (size_t) i < badges.size() && ! badges[(size_t) i].isTransparent())
            {
                const float textW = juce::GlyphArrangement::getStringWidth (theme::font (12.0f, true), labels[i]);
                g.setColour (badges[(size_t) i]);
                g.fillEllipse (juce::Rectangle<float> (6.0f, 6.0f).withCentre ({ seg.getCentreX() + textW * 0.5f + 7.0f, seg.getCentreY() }));
            }
        }
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        for (int i = 0; i < labels.size(); ++i)
            if (segment (i).contains (e.position))
            {
                setSelected (i);
                return;
            }
    }

private:
    juce::Rectangle<float> segment (int index) const
    {
        auto b = getLocalBounds().toFloat().reduced (2.0f);
        const float w = b.getWidth() / (float) labels.size();
        return b.withX (b.getX() + w * (float) index).withWidth (w).reduced (1.5f, 0.0f);
    }

    juce::StringArray labels;
    std::vector<juce::Colour> accents;
    int selected = 0;
    std::vector<juce::Colour> badges;   // per tab; transparent = no dot
};

} // namespace moder
