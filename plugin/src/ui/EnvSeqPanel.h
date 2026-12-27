#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include "Knob.h"
#include "ModSeqPanel.h"
#include "Widgets.h"
#include "../Parameters.h"
#include "../PluginProcessor.h"

namespace moder {

/** The drawing of an envelope sequencer's selected pattern: breakpoints joined by curved segments.
    Drag a point to move it (snaps to the grid, Alt = free), drag the round handle in the middle of a segment
    to bend it, drag on empty space to draw (past the end extends the envelope), double-click / right-click a
    point to remove it. Wheel zooms, Shift + wheel scrolls; right-click empty space for shapes and the view.
    Shows a playhead where the newest voice (or the free clock) is. */
class EnvSeqEditor final : public juce::Component, private juce::Timer {
public:
    EnvSeqEditor(ModerProcessor&, int envSeqIndex, juce::Colour accent); // envSeqIndex 0..
    ~EnvSeqEditor() override { stopTimer(); }

    void paint(juce::Graphics&) override;
    void mouseDown(const juce::MouseEvent&) override;
    void mouseDrag(const juce::MouseEvent&) override;
    void mouseUp(const juce::MouseEvent&) override;
    void mouseMove(const juce::MouseEvent&) override;
    void mouseExit(const juce::MouseEvent&) override;
    void mouseDoubleClick(const juce::MouseEvent&) override;
    void mouseWheelMove(const juce::MouseEvent&, const juce::MouseWheelDetails&) override;

private:
    enum class Drag { None, Point, Curve, Draw };
    struct Hit {
        Drag kind = Drag::None;
        int index = -1; // point, or the segment starting at this point
    };

    void timerCallback() override;
    juce::Rectangle<float> plot() const;
    float xToPx(double units) const;
    double pxToX(float px) const;
    float yToPx(float v) const;
    float pxToY(float py) const;
    double snap(double units, bool free) const;
    Hit hitAt(juce::Point<float>) const;
    void commit(); // shape -> processor (sanitised), shape <- processor
    void fitView();
    void drawTo(juce::Point<float> from, juce::Point<float> to, bool free);
    void setPoint(double x, float y);
    void showMenu();
    void applyPreset(int id);

    ModerProcessor& processor;
    int index;
    juce::Colour accent;
    ModerProcessor::EnvSeqPattern shape;
    int pattern = 0, gridSteps = 4;
    bool bipolar = false, loop = true;
    double syncBeats = 0.0; // beats per unit when synced, else 0
    float playPos = -1.0f;
    double viewStart = 0.0, viewLen = 3.0;
    bool autoFit = true;

    Drag drag = Drag::None;
    int dragIndex = -1;
    float dragCurveStart = 0.0f, dragStartY = 0.0f;
    juce::Point<float> lastDraw;
    Hit hover;
};

/** One envelope sequencer page: the drawing with its controls on the right. */
class EnvSeqPanel final : public juce::Component {
public:
    EnvSeqPanel(ModerProcessor&, int envSeqIndex, juce::Colour accent); // envSeqIndex 0..

    void resized() override;
    void paint(juce::Graphics&) override;

private:
    void updateLook();

    EnvSeqEditor editor;
    juce::ToggleButton sync, bipolar;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> syncAttachment, bipolarAttachment;
    Selector mode, trigger, grid;
    Knob rate, division, amount;
    juce::Rectangle<int> modeLabel, triggerLabel, gridLabel;
};

std::unique_ptr<PatternBar> makeEnvSeqPatternBar(ModerProcessor&, int envSeqIndex, juce::Colour accent);

} // namespace moder
