#pragma once

#include "DxBrowser.h"
#include "FmPanel.h"
#include "../Parameters.h"
#include "../PluginProcessor.h"

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <memory>
#include <vector>

namespace moder
{

/** The FM editor: one card over the whole editor (opened from the FM slot) for every FM engine.

     Header:     the voice (click: browse the FM library), ENGINE (Moder | 6-op Classic | 4-op Arcade | 4-op Console |
                 2/4-op PC) and, on the chips, their output character.
     Algorithm:  the routing as a diagram (click an operator to edit it). The chips step through their fixed
                 algorithms; Moder and the 6-op engine step through the 32 classic ones and keep the free matrix.
     Operators:  one column per operator the engine has (6, 4 or 2): ratio, level (drag it), a small envelope.
     Operator:   the selected operator's envelope (drag its handles; the engine's own stages) and its settings in
                 plain words; MORE shows the deeper ones. The engine's own register values show while dragging.
     Voice:      vibrato, tremolo, the voice LFO, transpose, the 6-op engine's pitch envelope.
     Keys:       left / right select the operator, [ / ] step the algorithm, esc closes.

    One timer for the whole card; every part repaints only when what it shows changed. */
class FmEditorPanel final : public OverlayContent,
                            private juce::Timer
{
public:
    FmEditorPanel (ModerProcessor&, int slotKey, int op = 0);
    ~FmEditorPanel() override;

    void paint (juce::Graphics&) override;
    void resized() override;
    bool keyPressed (const juce::KeyPress&) override;
    void opened() override;

    enum Engine { Moder = 0, Classic, Arcade, Console, Pc, kNumEngines };

    /** One setting as a slim bar: name left, value right, drag (or the wheel) to change it, double-click to reset;
        on / off settings toggle on click, lists open a menu. */
    class Bar;
    class EngineSwitch;
    class Algorithm;
    class Operators;
    class Envelope;

    struct Spec
    {
        juce::String name, tip;
        std::function<float()> get;
        std::function<void (float)> set;
        float lo = 0.0f, hi = 1.0f, step = 0.0f, def = 0.0f;
        std::function<juce::String (float)> text;   // plain words
        juce::String raw;                           // the engine's own name for it, shown while dragging ("TL 12")
        juce::StringArray choices;                  // a list (index values)
        bool toggle = false, invert = false;        // invert: the bar fills from the right (attenuations)
    };

    // (used by the parts)
    int engine() const;
    void setEngine (int);
    int numShownOps() const;            // operator columns: 6, 4 or 2
    int opOfColumn (int column) const;  // the engine operator (0..5) a column shows
    int columnOfOp (int op) const;      // -1: not shown
    juce::String opLabel (int op) const;
    int selectedOp() const { return selected; }
    void select (int op);
    int numAlgorithms() const;
    int currentAlgorithm() const;       // -1: a free routing that is none of them
    void applyAlgorithm (int);
    Spec levelSpec (int op);
    Spec opSpec (int op, int field, const juce::String& name, const juce::String& tip, const juce::String& raw = {});
    Spec voiceSpec (int field, const juce::String& name, const juce::String& tip, const juce::String& raw = {});
    juce::String ratioText (int op) const;
    bool heard (int op) const;
    bool modulates (int op) const;
    juce::Colour accentColour() const { return accent; }
    ModerProcessor& proc() { return processor; }
    int slotKey() const { return slot; }

private:
    void timerCallback() override;
    void rebuild();          // the engine or the selection changed: new settings bars, envelope
    void layoutBars (std::vector<std::unique_ptr<Bar>>&, juce::Rectangle<int>);
    std::vector<Spec> opSpecs (int op, bool more);
    std::vector<Spec> voiceSpecs();

    ModerProcessor& processor;
    const int slot;
    const juce::Colour accent;
    int selected = 0;
    int shownEngine = -1, shownOps = -1;
    bool showMore = false;
    mutable int lastAlgorithm = -1;

    std::unique_ptr<DxVoicePill> pill;
    std::unique_ptr<EngineSwitch> engineSwitch;
    std::unique_ptr<Bar> character;
    std::unique_ptr<Algorithm> algorithm;
    std::unique_ptr<Operators> operators;
    std::unique_ptr<Envelope> envelope;                  // Moder and the chips
    std::unique_ptr<DxEnvelopeEditor> dxEnvelope;        // the 6-op engine
    std::unique_ptr<DxEnvelopeEditor> pitchEnvelope;     // the 6-op engine's pitch envelope
    std::vector<std::unique_ptr<Bar>> opBars, voiceBars;
    juce::TextButton moreButton { "MORE" };
    IconButton closeButton { IconButton::Icon::Close, "Close (Esc)" };
    juce::Rectangle<int> headerArea, algorithmPanel, operatorsPanel, operatorPanel, voicePanel, envelopeArea, barsArea,
                         voiceBarsArea;
};

void showFmEditor (juce::Component& from, ModerProcessor&, int slotKey, int op = 0);

} // namespace moder
