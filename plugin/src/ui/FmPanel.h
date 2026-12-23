#pragma once

#include "../PluginProcessor.h"
#include "../Parameters.h"
#include "Knob.h"
#include "TabBar.h"

#include <juce_gui_basics/juce_gui_basics.h>

namespace moder
{

/** Binds a slider or a toggle to one operator setting of an FM slot (the processor's FM store, not a host
    parameter): range, default and value text come from the field's template; the control follows the store
    (presets) and writes it back. */
class FmBinding final : private juce::Timer
{
public:
    FmBinding (ModerProcessor&, int slotKey, int op, int field, juce::Slider&);
    FmBinding (ModerProcessor&, int slotKey, int op, int field, juce::Button&);
    ~FmBinding() override { stopTimer(); }

private:
    void timerCallback() override;

    ModerProcessor& processor;
    const int slot, op, field;
    juce::Slider* slider = nullptr;
    juce::Button* button = nullptr;
    bool updating = false;
};

/** The FM routing as a matrix (FM8 style): a row per operator (the modulator), a column per operator it
    modulates, then OUT (how much of it is heard). The diagonal is the operator's self-feedback. Drag a cell
    up / down to set it, double-click to toggle it between off and full; click a row's number to edit that operator. */
class FmMatrixView final : public juce::Component, public juce::SettableTooltipClient
{
public:
    FmMatrixView (ModerProcessor&, int slotKey, juce::Colour accent);

    void paint (juce::Graphics&) override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;
    void mouseDoubleClick (const juce::MouseEvent&) override;
    void mouseMove (const juce::MouseEvent&) override;
    void mouseExit (const juce::MouseEvent&) override;
    void refresh();   // repaints when the routing, the levels or the selection changed

    int selected = 0;
    std::function<void (int)> onSelect;

private:
    struct Hit { int row = -1, col = -1; bool rowLabel = false; };   // col params::kFmOut = OUT
    Hit hitTest (juce::Point<float>) const;
    juce::Rectangle<float> cellBounds (int row, int col) const;
    juce::Rectangle<float> grid() const;
    void updateTip (const Hit&);

    ModerProcessor& processor;
    const int slot;
    const juce::Colour accent;
    std::array<float, params::kNumFmOps * (params::kNumFmOps + 2)> shown {};
    Hit hover, drag;
    float dragStart = 0.0f;
};

/** The selected operator's settings: tabs 1..6 (a dot on operators that are heard or modulate), then
    Ratio / Fine / Fixed + Hz / Detune / Level / Velocity / Key Scale and its envelope A H D S R. */
class FmOperatorPanel final : public juce::Component
{
public:
    FmOperatorPanel (ModerProcessor&, int slotKey, juce::Colour accent);

    void paint (juce::Graphics&) override;
    void resized() override;
    void refresh();   // badges, Fixed state (editor timer)

    void setOperator (int op);
    int getOperator() const { return op; }
    std::function<void (int)> onOperatorChanged;

private:
    void rebuild();

    ModerProcessor& processor;
    const int slot;
    const juce::Colour accent;
    int op = -1;
    TabBar tabs;
    juce::ToggleButton fixed { "FIXED" };
    std::shared_ptr<void> fixedBinding;
    std::vector<std::unique_ptr<Knob>> knobs;   // by kFields order
    juce::Rectangle<int> envArea, titleArea;
    int shownFixed = -1;
};

} // namespace moder
