#pragma once

#include <array>

#include <juce_gui_basics/juce_gui_basics.h>

#include "Knob.h"
#include "Widgets.h"
#include "../Parameters.h"
#include "../PluginProcessor.h"

namespace moder {

/** The step grid of a arp sequencer's selected pattern: one bar per step growing up or down from the centre
    line (the held key), in semitones. Drag to draw, mouse wheel nudges a step by a semitone, right-click
    toggles a rest, double-click resets a step to the root. Each step shows its value as semitones or as the
    note it plays from a C3 root (the "notes" parameter); a playhead marks the step that sounds. */
class ArpSeqSteps final : public juce::Component, private juce::Timer {
public:
    ArpSeqSteps(ModerProcessor&, int arpSeqIndex, juce::Colour accent); // arpSeqIndex 0..
    ~ArpSeqSteps() override { stopTimer(); }

    void paint(juce::Graphics&) override;
    void mouseDown(const juce::MouseEvent&) override;
    void mouseDrag(const juce::MouseEvent&) override;
    void mouseDoubleClick(const juce::MouseEvent&) override;
    void mouseWheelMove(const juce::MouseEvent&, const juce::MouseWheelDetails&) override;
    void mouseMove(const juce::MouseEvent&) override;
    void mouseExit(const juce::MouseEvent&) override;
    void mouseUp(const juce::MouseEvent&) override;

    // "+7", "-12", "0" or a note name ("G3"); "-" for a rest.
    static juce::String label(int value, bool asNote);

private:
    void timerCallback() override;
    void setHover(int step);
    juce::Rectangle<float> stepArea() const;
    int stepAt(float x) const;
    int valueAt(float y) const;
    float yOf(int value) const;
    void setStep(int step, int value);

    ModerProcessor& processor;
    int index;
    juce::Colour accent;
    ModerProcessor::ArpSeqPattern shown{};
    int shownLength = 16, playStep = -1, pattern = 0;
    bool notes = false;
    int hoverStep = -1;
    bool dragging = false;
    juce::Point<float> lastDrag;
};

/** One arp sequencer page: the step grid with its controls on the right. */
class ArpSeqPanel final : public juce::Component {
public:
    ArpSeqPanel(ModerProcessor&, int arpSeqIndex, juce::Colour accent); // arpSeqIndex 0..

    void resized() override;
    void paint(juce::Graphics&) override;

private:
    void updateLook();

    ArpSeqSteps steps;
    juce::ToggleButton sync, notes;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> syncAttachment, notesAttachment;
    Selector trigger;
    Knob rate, division, length, swing, gate;
    Selector arp;
    Knob octaves, repeats, chance;
    juce::Rectangle<int> arpLabel, triggerLabel;
};

} // namespace moder
