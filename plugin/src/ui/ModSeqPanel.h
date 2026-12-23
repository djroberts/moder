#pragma once

#include <array>

#include <juce_gui_basics/juce_gui_basics.h>

#include "Knob.h"
#include "Widgets.h"
#include "../Parameters.h"
#include "../PluginProcessor.h"

namespace moder {

/** The step grid of the selected pattern: one bar per step (drag to draw, double-click a step to reset it),
    steps past the length dimmed, and a playhead on the step the newest voice (or the free clock) is at.
    The step under the mouse (or being drawn) shows its value as a percentage above its bar. */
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

private:
    void timerCallback() override;
    void setHover(int step);
    juce::Rectangle<float> stepArea() const;
    int stepAt(float x) const;
    float valueAt(float y) const;
    void setStep(int step, float value);

    ModerProcessor& processor;
    int index;
    juce::Colour accent;
    std::array<float, kModSeqMaxSteps> shown{};
    int shownLength = 16, playStep = -1, pattern = 0;
    int hoverStep = -1; // step whose value readout is shown (under the mouse / being drawn)
    juce::Point<float> lastDrag;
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
    juce::ToggleButton sync;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> syncAttachment;
    Selector trigger;
    Knob rate, division, length, swing, glide, amount, gate;
    juce::Rectangle<int> triggerLabel;
};

} // namespace moder
