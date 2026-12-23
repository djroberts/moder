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
class SeqSteps final : public juce::Component, private juce::Timer {
public:
    SeqSteps(ModerProcessor&, int seqIndex, juce::Colour accent); // seqIndex 0..
    ~SeqSteps() override { stopTimer(); }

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
    std::array<float, kSeqMaxSteps> shown{};
    int shownLength = 16, playStep = -1, pattern = 0;
    int hoverStep = -1; // step whose value readout is shown (under the mouse / being drawn)
    juce::Point<float> lastDrag;
};

/** The pattern dropdown (pick the pattern that plays and is edited; copy / paste / reset it from the same
    list, changed patterns are marked with *) and the MIDI CC that picks the pattern. */
class SeqPatternBar final : public juce::Component, private juce::Timer {
public:
    SeqPatternBar(ModerProcessor&, int seqIndex, juce::Colour accent); // seqIndex 0..
    ~SeqPatternBar() override { stopTimer(); }

    void paint(juce::Graphics&) override;
    void resized() override;

private:
    void timerCallback() override;
    void patternChosen();
    void refresh(); // sync the list with the processor (selection may change by CC)

    ModerProcessor& processor;
    int index;
    juce::Colour accent;
    juce::ComboBox pattern;
    Selector cc;
    juce::Rectangle<int> label, ccLabel;
    int selected = 0;
    std::array<bool, params::kSeqPatterns> edited{};
};

/** One sequencer page: the step grid with its controls on the right. */
class SeqPanel final : public juce::Component {
public:
    SeqPanel(ModerProcessor&, int seqIndex, juce::Colour accent); // seqIndex 0..

    void resized() override;
    void paint(juce::Graphics&) override;

private:
    void updateLook();

    SeqSteps steps;
    juce::ToggleButton sync;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> syncAttachment;
    Selector trigger;
    Knob rate, division, length, swing, glide, amount;
    juce::Rectangle<int> triggerLabel;
};

} // namespace moder
