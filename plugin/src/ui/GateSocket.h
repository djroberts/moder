#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include "Theme.h"
#include "../Parameters.h"

#include <functional>
#include <vector>

namespace moder
{

juce::Colour modSourceColour (int source); // ModUI.cpp

/** An envelope's GATE socket: a drop target for modulation sources (as a knob is). With nothing routed the
    envelope follows the key ("KEY"); routed sources open and retrigger it instead, shown by name in their colour.
    Right-click calls onMenu (the editor offers remove / show in matrix). The editor finds sockets by type. */
class GateSocket final : public juce::Component, public juce::SettableTooltipClient
{
public:
    explicit GateSocket (juce::String id) : destId (std::move (id))
    {
        setTooltip ("Envelope gate: drag a MOD / ARP title (or any source) here and its steps open and retrigger "
                    "this envelope instead of the key. Key-up still releases it. Click to pick or remove a source.");
        setMouseCursor (juce::MouseCursor::PointingHandCursor);
    }

    const juce::String destId; // the mod destination (params::envGateId)
    std::function<void (GateSocket&)> onMenu;

    // The params::modSources indices routed here (on routes only), with their display names.
    void setSources (std::vector<int> s, juce::StringArray sourceNames)
    {
        if (s != sources || sourceNames != names)
        {
            sources = std::move (s);
            names = std::move (sourceNames);
            repaint();
        }
    }

    juce::Rectangle<float> getDialBounds() const { return getLocalBounds().toFloat(); }

    void paint (juce::Graphics& g) override
    {
        auto b = getLocalBounds().toFloat().reduced (0.5f);
        const bool routed = ! sources.empty();
        const auto colour = routed ? modSourceColour (sources.front()) : theme::textMuted;
        g.setColour (colour.withAlpha (routed ? 0.14f : (isMouseOver() ? 0.12f : 0.06f)));
        g.fillRoundedRectangle (b, b.getHeight() * 0.5f);
        g.setColour (colour.withAlpha (routed ? 0.8f : 0.45f));
        g.drawRoundedRectangle (b, b.getHeight() * 0.5f, 1.2f);

        auto row = b.reduced (8.0f, 0.0f);
        auto dot = row.removeFromLeft (8.0f).withSizeKeepingCentre (8.0f, 8.0f);
        if (routed)
            g.fillEllipse (dot);
        else
            g.drawEllipse (dot.reduced (0.5f), 1.2f); // an empty socket
        row.removeFromLeft (6.0f);

        g.setFont (theme::font (10.5f, true));
        g.setColour (theme::textMuted);
        const juce::String label = "GATE";
        const float lw = juce::GlyphArrangement::getStringWidth (g.getCurrentFont(), label) + 6.0f;
        g.drawText (label, row.removeFromLeft (lw), juce::Justification::centredLeft);

        g.setColour (routed ? colour : theme::textMuted);
        g.drawText (routed ? names.joinIntoString (" + ").toUpperCase() : juce::String ("KEY"), row, juce::Justification::centredLeft, true);
    }

    void mouseEnter (const juce::MouseEvent&) override { repaint(); }
    void mouseExit (const juce::MouseEvent&) override { repaint(); }
    void mouseDown (const juce::MouseEvent& e) override
    {
        juce::ignoreUnused (e);
        if (onMenu != nullptr)
            onMenu (*this);
    }

private:
    std::vector<int> sources;
    juce::StringArray names;
};

} // namespace moder
