#pragma once

#include "../DxLibrary.h"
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
    Hit cellAt (juce::Point<float>) const;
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

/** A DX7 operator envelope (DX7 mode): the four levels and rates as a curve with four handles. Drag a handle
    up / down for its level, left / right for its rate (right = slower); double-click resets it. */
class DxEnvelopeEditor final : public juce::Component, public juce::SettableTooltipClient
{
public:
    DxEnvelopeEditor (ModerProcessor&, int slotKey, int op, juce::Colour accent);

    void paint (juce::Graphics&) override;
    void mouseMove (const juce::MouseEvent&) override;
    void mouseExit (const juce::MouseEvent&) override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;
    void mouseDoubleClick (const juce::MouseEvent&) override;
    void refresh();   // repaints when the store changed

private:
    juce::Rectangle<float> curveArea() const;
    std::array<juce::Point<float>, 5> handles() const;
    int handleAt (juce::Point<float>) const;   // 1..4, -1 = none
    std::array<std::uint8_t, 4> rates() const, levels() const;

    ModerProcessor& processor;
    const int slot, op;
    const juce::Colour accent;
    std::array<int, 8> shownValues {};
    int hover = -1, dragging = -1;
    int dragRate = 0, dragLevel = 0;
};

/** The DX7 voice of an FM slot: a pill with the voice name (or "Load DX7 voice"); click opens the browser,
    the menu (right-click) also leaves DX7 mode. */
class DxVoicePill final : public juce::Component, public juce::SettableTooltipClient
{
public:
    DxVoicePill (ModerProcessor&, int slotKey, juce::Colour accent);
    void paint (juce::Graphics&) override;
    void mouseEnter (const juce::MouseEvent&) override { repaint(); }
    void mouseExit (const juce::MouseEvent&) override { repaint(); }
    void mouseUp (const juce::MouseEvent&) override;
    void refresh();

private:
    ModerProcessor& processor;
    const int slot;
    const juce::Colour accent;
    juce::String shownName;
    bool shownDx = false;
};

/** The selected operator's settings: tabs 1..6 (a dot on operators that are heard or modulate), then
    Ratio / Fine / Fixed + Hz / Detune / Level / Velocity / Key Scale and its envelope A H D S R.
    In DX7 mode: Ratio / Fine / Hz / Detune / Output / Velocity / Amp Mod / Rate Scale and the DX7 envelope. */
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
    std::vector<std::unique_ptr<Knob>> knobs;   // by kFields order (kDxFields in DX7 mode)
    std::unique_ptr<DxEnvelopeEditor> dxEnv;
    juce::Rectangle<int> envArea, titleArea;
    int shownFixed = -1;
    bool dxMode = false;
};

} // namespace moder
