#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "Theme.h"
#include <functional>
#include <array>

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

    /** Mute / solo per tab (optional). Set onMonitor to enable: M / S toggles inline on the selected and
        hovered tab (and wherever one is on), plus right-click menu, Alt-click (mute), Alt+Shift-click (solo).
        A silenced tab dims. action: 0 = toggle mute, 1 = toggle solo,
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

    /** Small ring after a tab's label, on every tab state (e.g. "this LFO is global"). */
    void setRing (int index, bool show)
    {
        rings.resize ((size_t) labels.size());
        auto& ring = rings[(size_t) juce::jlimit (0, labels.size() - 1, index)];
        if ((ring != 0) == show)
            return;
        ring = show ? 1 : 0;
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
            // label, then the M / S toggles shown for this tab, then the badge dot: centred as one group
            const unsigned chips = visibleChips (i);
            const float labelW = juce::GlyphArrangement::getStringWidth (theme::font (12.0f, true), labels[i]);
            const float x0 = seg.getCentreX() - groupWidth (i) * 0.5f;
            g.drawText (labels[i], juce::Rectangle<float> (x0, seg.getY(), labelW + 1.0f, seg.getHeight()), juce::Justification::centredLeft);
            float end = x0 + labelW;
            for (int t = 0; t < 2; ++t)
            {
                if ((chips >> t & 1) == 0)
                    continue;
                const bool active = t == 0 ? ms.muted : ms.soloed;
                const auto colour = t == 0 ? kMuteColour : kSoloColour;
                const auto chip = toggleRect (i, t);
                end = chip.getRight();
                const bool hot = hover == i && hoverChip == t;
                if (active)
                {
                    g.setColour (on ? colour.brighter (0.15f) : colour);
                    g.fillEllipse (chip);
                    g.setColour (juce::Colours::white);
                }
                else
                {
                    g.setColour (on ? juce::Colours::white.withAlpha (hot ? 0.4f : 0.24f)
                                    : juce::Colours::black.withAlpha (hot ? 0.12f : 0.06f));
                    g.fillEllipse (chip);
                    g.setColour (on ? juce::Colours::white : theme::textMuted);
                }
                drawCentredGlyph (g, t == 0 ? "M" : "S", chip);
            }

            if (hasRing (i))
            {
                const auto ring = juce::Rectangle<float> (kRing, kRing).withCentre ({ end + kGap * 0.5f + kRing * 0.5f, seg.getCentreY() });
                g.setColour (on ? juce::Colours::white : accent);
                g.drawEllipse (ring, 1.6f);
                end = ring.getRight();
            }

            if (! on && (size_t) i < badges.size() && ! badges[(size_t) i].isTransparent())
            {
                g.setColour (badges[(size_t) i]);
                g.fillEllipse (juce::Rectangle<float> (6.0f, 6.0f).withCentre ({ end + 8.0f, seg.getCentreY() }));
            }
        }
    }

    void mouseMove (const juce::MouseEvent& e) override { updateHover (e.position); }
    void mouseEnter (const juce::MouseEvent& e) override { updateHover (e.position); }
    void mouseExit (const juce::MouseEvent&) override { updateHover ({ -1.0f, -1.0f }); }

    static inline const juce::Colour kMuteColour { 0xff5d6475 }, kSoloColour { 0xfff0a500 };

    void mouseDown (const juce::MouseEvent& e) override
    {
        for (int i = 0; i < labels.size(); ++i)
            if (segment (i).contains (e.position))
            {
                if (onMonitor && i < monitorCount)
                {
                    for (int t = 0; t < 2; ++t)
                        if ((visibleChips (i) >> t & 1) != 0 && toggleRect (i, t).expanded (2.0f).contains (e.position))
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

    static constexpr float kChip = 15.0f, kChipGap = 4.0f, kGap = 7.0f;   // inline M / S toggles
    static constexpr float kRing = 7.0f;
    bool hasRing (int i) const { return (size_t) i < rings.size() && rings[(size_t) i] != 0; }

    /** Bit 0 = M, bit 1 = S. Both on the selected and the hovered tab; elsewhere only those switched on. */
    unsigned visibleChips (int i) const
    {
        if (! onMonitor || i >= monitorCount)
            return 0;
        if (i == selected || i == hover)
            return 3;
        const MonitorState ms = (size_t) i < monitor.size() ? monitor[(size_t) i] : MonitorState{};
        return (ms.muted ? 1u : 0u) | (ms.soloed ? 2u : 0u);
    }
    float groupWidth (int i) const
    {
        float w = juce::GlyphArrangement::getStringWidth (theme::font (12.0f, true), labels[i]);
        const unsigned c = visibleChips (i);
        const int n = (int) (c & 1) + (int) (c >> 1 & 1);
        if (n > 0)
            w += kGap + (float) n * kChip + (float) (n - 1) * kChipGap;
        if (hasRing (i))
            w += kGap * 0.5f + kRing;
        return w;
    }
    juce::Rectangle<float> toggleRect (int index, int which) const
    {
        const auto seg = segment (index);
        const float labelW = juce::GlyphArrangement::getStringWidth (theme::font (12.0f, true), labels[index]);
        const bool mShown = (visibleChips (index) & 1) != 0;
        const float x = seg.getCentreX() - groupWidth (index) * 0.5f + labelW + kGap
                      + (which == 1 && mShown ? kChip + kChipGap : 0.0f);
        return { x, seg.getCentreY() - kChip * 0.5f, kChip, kChip };
    }
    /** A capital letter centred on its ink (not the font's line box), so it sits mid-circle. */
    static void drawCentredGlyph (juce::Graphics& g, const juce::String& text, juce::Rectangle<float> r)
    {
        juce::GlyphArrangement ga;
        ga.addLineOfText (theme::font (9.0f, true), text, 0.0f, 0.0f);
        const auto ink = ga.getBoundingBox (0, -1, true);
        ga.moveRangeOfGlyphs (0, -1, r.getCentreX() - ink.getCentreX(), r.getCentreY() - ink.getCentreY());
        ga.draw (g);
    }
    void updateHover (juce::Point<float> p)
    {
        int h = -1, hc = -1;
        for (int i = 0; i < labels.size(); ++i)
            if (segment (i).contains (p))
                h = i;
        const int oldHover = hover;
        hover = h;   // the chips shown depend on hover: settle it before testing them
        if (h >= 0)
            for (int t = 0; t < 2; ++t)
                if ((visibleChips (h) >> t & 1) != 0 && toggleRect (h, t).expanded (2.0f).contains (p))
                    hc = t;
        if (h != oldHover || hc != hoverChip)
        {
            hoverChip = hc;
            repaint();
        }
    }
    int hover = -1, hoverChip = -1;

    juce::StringArray labels;
    std::vector<juce::Colour> accents;
    int selected = 0;
    std::vector<juce::Colour> badges;   // per tab; transparent = no dot
    std::vector<char> rings;            // per tab: 1 = ring
    struct MonitorState { bool muted = false, soloed = false, silenced = false; };
    std::vector<MonitorState> monitor;
};

} // namespace moder
