#pragma once

#include <array>
#include <functional>
#include <optional>

#include <juce_gui_basics/juce_gui_basics.h>

#include "Knob.h"
#include "Widgets.h"
#include "../Parameters.h"
#include "../PluginProcessor.h"

namespace moder {

// A small picture of a step shape (with its curve) filling r, as on the palette and the step chips.
void drawModSeqShapeIcon(juce::Graphics&, juce::Rectangle<float> r, ModSeqShape, float curve, juce::Colour, bool filled);

/** The step grid of the selected pattern. Every step is drawn as its shape across its width, and every edge
    is live, no modes: drag in a step to draw levels (sweep across steps), its right edge to set its width,
    its curve dot to bend it (as the envelope curves). Under each bar a chip shows its shape: click it for the
    shape menu, or drag a shape from the palette across the steps. Double-click resets what is under the
    mouse (level, width, curve or shape). Steps past the length are dimmed; the playhead marks the step the
    newest voice (or the free clock) is at; the step being touched shows its value. */
class ModSeqSteps final : public juce::Component, private juce::Timer {
public:
    ModSeqSteps(ModerProcessor&, int modSeqIndex, juce::Colour accent); // modSeqIndex 0..
    ~ModSeqSteps() override { stopTimer(); }

    void paint(juce::Graphics&) override;
    void mouseDown(const juce::MouseEvent&) override;
    void mouseDrag(const juce::MouseEvent&) override;
    void mouseDoubleClick(const juce::MouseEvent&) override;
    void mouseMove(const juce::MouseEvent&) override;
    void mouseExit(const juce::MouseEvent&) override;
    void mouseUp(const juce::MouseEvent&) override;

    // A shape dragged from the palette: paints the step under the screen point (nullopt = the drag ended).
    void paintShapeAt(std::optional<juce::Point<int>> screenPos, ModSeqShape);

private:
    enum class Hit { None, Level, Width, Curve, Chip };
    struct Target {
        Hit hit = Hit::None;
        int step = -1;
    };

    void timerCallback() override;
    juce::Rectangle<float> stepArea() const;  // the bars
    juce::Rectangle<float> chipRow() const;   // the shape chips under them
    juce::Rectangle<float> cellOf(int step) const;
    juce::Point<float> curveHandle(int step) const;
    bool hasCurve(int step) const;
    int stepAt(float x) const;
    float valueAt(float y) const;
    Target targetAt(juce::Point<float>) const;
    void setHover(Target);
    void update(const std::function<void(ModSeqPattern&)>& change);
    void showShapeMenu(int step);

    ModerProcessor& processor;
    int index;
    juce::Colour accent;
    ModSeqPattern shown{};
    int shownLength = 16, playStep = -1, pattern = 0;
    Target hover, drag;
    float dragStartY = 0.0f, dragCurveStart = 0.0f;
    std::optional<int> paintedStep; // the step a palette drag is over
    juce::Point<float> lastDrag;
};

/** The shapes to pick from, drawn: drag one across the steps to paint it. */
class ModSeqShapePalette final : public juce::Component, public juce::SettableTooltipClient {
public:
    ModSeqShapePalette(ModSeqSteps&, juce::Colour accent);
    void paint(juce::Graphics&) override;
    void mouseDown(const juce::MouseEvent&) override;
    void mouseDrag(const juce::MouseEvent&) override;
    void mouseUp(const juce::MouseEvent&) override;
    void mouseMove(const juce::MouseEvent&) override;
    void mouseExit(const juce::MouseEvent&) override;

private:
    juce::Rectangle<float> tile(int k) const;
    int tileAt(juce::Point<float>) const;
    ModSeqSteps& steps;
    juce::Colour accent;
    int hot = -1, dragging = -1;
};

/** The pattern dropdown (pick the pattern that plays and is edited; copy / paste / reset it from the same
    list, changed patterns are marked with *) and the MIDI CC that picks the pattern. Shared by the step
    modulators and the arp sequencers: the patterns are reached through `Patterns`. */
class PatternBar final : public juce::Component, private juce::Timer {
public:
    struct Patterns {
        int count = 16;
        std::function<int()> selected;          // the playing (and edited) pattern
        std::function<void(int)> select;
        std::function<bool(int)> edited;        // differs from the default
        std::function<void(int)> copy, paste, reset; // pattern index
        std::function<bool()> canPaste;         // something was copied
    };
    PatternBar(ModerProcessor&, const juce::String& ccParamId, juce::Colour accent, Patterns);
    ~PatternBar() override { stopTimer(); }

    void paint(juce::Graphics&) override;
    void resized() override;

private:
    void timerCallback() override;
    void patternChosen();
    void refresh(); // sync the list with the processor (selection may change by CC)

    Patterns patterns;
    juce::ComboBox pattern;
    juce::TextButton copyButton{"COPY"}, pasteButton{"PASTE"};
    Selector cc;
    juce::Rectangle<int> label, ccLabel;
    int selected = 0;
    std::vector<bool> edited;
};

// The pattern bars of a mod sequencer / arp sequencer (index 0..).
std::unique_ptr<PatternBar> makeModSeqPatternBar(ModerProcessor&, int modSeqIndex, juce::Colour accent);
std::unique_ptr<PatternBar> makeArpSeqPatternBar(ModerProcessor&, int arpSeqIndex, juce::Colour accent);

/** One mod sequencer page: the step grid with its controls on the right. */
class ModSeqPanel final : public juce::Component {
public:
    ModSeqPanel(ModerProcessor&, int modSeqIndex, juce::Colour accent); // modSeqIndex 0..

    void resized() override;
    void paint(juce::Graphics&) override;

private:
    void updateLook();

    ModSeqSteps steps;
    ModSeqShapePalette palette;
    juce::ToggleButton sync;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> syncAttachment;
    Selector trigger;
    Knob rate, division, length, swing, glide, amount, gate;
    juce::Rectangle<int> triggerLabel;
};

} // namespace moder
