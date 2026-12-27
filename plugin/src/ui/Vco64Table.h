#pragma once

#include "../PluginProcessor.h"

#include "moder/Vco64.h"

#include <juce_gui_basics/juce_gui_basics.h>

namespace moder
{

/** A VCO64 slot's table (VCO64Arp's), as a step strip: 12 steps across, three lanes (Semi / Wave / PW). Drag a cell
    up / down (or scroll) to change it, double-click to clear it; click a step number to end the table there. The
    title row holds the ON switch, the play mode and the rate. Draws its own well; polls the processor's store. */
class Vco64Table final : public juce::Component, public juce::SettableTooltipClient, private juce::Timer
{
public:
    Vco64Table (ModerProcessor&, int slotKey, juce::Colour accent);

    void paint (juce::Graphics&) override;
    void resized() override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;
    void mouseDoubleClick (const juce::MouseEvent&) override;
    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails&) override;
    void mouseMove (const juce::MouseEvent&) override;
    void mouseExit (const juce::MouseEvent&) override;

private:
    enum class Hit { None, On, Mode, Rate, Step, Cell, Length };
    struct Target
    {
        Hit hit = Hit::None;
        int step = -1, lane = -1;
    };
    Target targetAt (juce::Point<int>) const;
    int fieldOf (const Target&) const;   // the store field a target edits (-1: none)
    float value (int field) const { return processor.vco64TableValue (slot, field); }
    void set (int field, float v);
    juce::String cellText (int lane, int v) const;
    void timerCallback() override;

    ModerProcessor& processor;
    const int slot;
    const juce::Colour accent;

    juce::Rectangle<int> title, onPill, modePill, lengthPill, ratePill, numbers, labels;
    std::array<juce::Rectangle<int>, 3> lanes{};
    float stepW = 0.0f;

    Target drag, hover;
    float dragStart = 0.0f;
    std::array<float, params::kNumVco64TableFields> shown{};
    std::array<bool, moder::kVco64TableRows> playing{};   // steps a voice is on (from the processor's playheads)
};

} // namespace moder
