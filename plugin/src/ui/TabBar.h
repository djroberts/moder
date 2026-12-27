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

    /** Mute / solo per tab (optional). Set onMonitor to enable: right-click a tab for the menu,
        Alt-click toggles mute, Alt+Shift-click toggles solo. action: 0 = toggle mute, 1 = toggle solo,
        2 = clear all. Tabs from monitorCount on (e.g. LANES) have none. */
    std::function<void (int tab, int action)> onMonitor;
    int monitorCount = 0;
    void setMonitorState (int index, bool muted, bool soloed, bool silenced)
    {
        monitor.resize ((size_t) labels.size());
        auto& m = monitor[(size_t) juce::jlimit (0, labels.size() - 1, index)];
        const MonitorState n { muted, soloed, silenced };
        if (m.muted == n.muted && m.soloed == n.soloed && m.silenced == n.silenced)
            return;
        m = n;
        repaint();
    }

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

            const MonitorState ms = (size_t) i < monitor.size() ? monitor[(size_t) i] : MonitorState{};
            g.setColour ((on ? juce::Colours::white : theme::textMuted).withMultipliedAlpha (ms.silenced ? 0.45f : 1.0f));
            g.setFont (theme::font (12.0f, true));
            const bool toggles = onMonitor && i < monitorCount;
            if (! toggles)
                g.drawText (labels[i], seg, juce::Justification::centred);
            else
            {
                // label + M / S centred together as one group
                const auto labelFont = theme::font (12.0f, true);
                const float labelW = juce::GlyphArrangement::getStringWidth (labelFont, labels[i]);
                const float groupW = labelW + kGap + 2.0f * kChip + kChipGap;
                const float x0 = seg.getCentreX() - groupW * 0.5f;
                g.drawText (labels[i], juce::Rectangle<float> (x0, seg.getY(), labelW + 1.0f, seg.getHeight()), juce::Justification::centredLeft);
                for (int t = 0; t < 2; ++t)
                {
                    const bool active = t == 0 ? ms.muted : ms.soloed;
                    const auto colour = t == 0 ? juce::Colour (0xff5d6475) : juce::Colour (0xfff0a500);
                    auto chip = toggleRect (i, t);
                    if (active)
                    {
                        g.setColour (on ? colour.brighter (0.1f) : colour);
                        g.fillRoundedRectangle (chip, kChip * 0.5f);
                        g.setColour (juce::Colours::white);
                    }
                    else
                    {
                        // off: a soft tinted dot, letter barely there
                        g.setColour (on ? juce::Colours::white.withAlpha (0.22f) : juce::Colours::black.withAlpha (0.05f));
                        g.fillRoundedRectangle (chip, kChip * 0.5f);
                        g.setColour (on ? juce::Colours::white.withAlpha (0.85f) : theme::textMuted.withAlpha (0.7f));
                    }
                    g.setFont (theme::font (8.5f, true));
                    g.drawText (t == 0 ? "M" : "S", chip.translated (0.0f, 0.5f), juce::Justification::centred);
                }
            }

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
                if (onMonitor && i < monitorCount)
                {
                    for (int t = 0; t < 2; ++t)
                        if (toggleRect (i, t).expanded (1.5f).contains (e.position))
                        {
                            onMonitor (i, t);
                            return;
                        }
                    if (e.mods.isPopupMenu())
                    {
                        const MonitorState ms = (size_t) i < monitor.size() ? monitor[(size_t) i] : MonitorState{};
                        juce::PopupMenu menu;
                        menu.addItem (1, "Mute", true, ms.muted);
                        menu.addItem (2, "Solo", true, ms.soloed);
                        menu.addSeparator();
                        menu.addItem (3, "Clear mute / solo");
                        juce::Component::SafePointer<TabBar> safe (this);
                        menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (this),
                                            [safe, i] (int r) { if (safe != nullptr && r > 0 && safe->onMonitor) safe->onMonitor (i, r - 1); });
                        return;
                    }
                    if (e.mods.isAltDown())
                    {
                        onMonitor (i, e.mods.isShiftDown() ? 1 : 0);
                        return;
                    }
                }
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

    static constexpr float kChip = 13.0f, kChipGap = 3.0f, kGap = 6.0f;   // inline M / S toggles
    juce::Rectangle<float> toggleRect (int index, int which) const
    {
        auto seg = segment (index);
        const float labelW = juce::GlyphArrangement::getStringWidth (theme::font (12.0f, true), labels[index]);
        const float groupW = labelW + kGap + 2.0f * kChip + kChipGap;
        const float x = seg.getCentreX() - groupW * 0.5f + labelW + kGap + (float) which * (kChip + kChipGap);
        return { x, seg.getCentreY() - kChip * 0.5f, kChip, kChip };
    }

    juce::StringArray labels;
    std::vector<juce::Colour> accents;
    int selected = 0;
    std::vector<juce::Colour> badges;   // per tab; transparent = no dot
    struct MonitorState { bool muted = false, soloed = false, silenced = false; };
    std::vector<MonitorState> monitor;
};

} // namespace moder
