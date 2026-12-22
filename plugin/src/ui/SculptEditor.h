#pragma once

#include "../PluginProcessor.h"
#include "Theme.h"
#include "Widgets.h"

#include <array>
#include <functional>
#include <vector>

namespace moder
{

/** Wave editor for a Custom slot. The big wave lives in SculptStage (over the top display); this panel,
    inside the slot card, holds the rest:
      - BREED: the current wave in the middle of a 3x3 grid, eight mutations around it. Hover one to hear
        it, click to adopt it, shift-click to breed it with the current wave.
      - MORPH PAD: four corner waves (A-D); dragging inside blends between them, releasing keeps the blend.
        The A-D buttons store the current wave into a corner.
      - MOODS: six character sliders (bright, hollow, gritty, warm, nasal, fat).
    The stage tools (pull / pluck) drive this class through gestureBegin / Drag / End. */
class SculptEditor final : public juce::Component, private juce::Timer
{
public:
    enum class Tool { Pull, Pluck };

    SculptEditor (ModerProcessor&, int slot, juce::Colour accent);
    ~SculptEditor() override;

    std::function<void()> onClose;     // DONE pressed
    std::function<void()> onChanged;   // what the stage shows changed

    void open();     // start fresh from the slot's wave: moods baked in, undo / tools / wild back to defaults
    void finish();   // DONE: apply everything to the wave and drop any preview

    // ---- for the stage
    Tool tool() const noexcept { return currentTool; }
    void setTool (Tool t) { currentTool = t; if (onChanged) onChanged(); }
    float tension() const noexcept { return pullWidth; }
    void setTension (float t) { pullWidth = juce::jlimit (0.01f, 0.3f, t); if (onChanged) onChanged(); }
    const std::vector<float>& shownCycle() const noexcept { return previewActive ? previewCycle : resultCycle; }
    const std::vector<float>& ghostCycle() const noexcept { return ghost; }   // the wave before the gesture, empty if none
    const moder::Harmonics& shownHarmonics() const noexcept { return previewActive ? previewH : resultH; }
    bool gestureActive() const noexcept { return gesturing; }
    double gestureX() const noexcept { return gestureAt; }
    juce::Colour accentColour() const noexcept { return accent; }
    /** Plain words for what the current tool will change ("" for a single wave). */
    juce::String scopeSummary() const;
    /** x = position in the cycle 0..1, v = vertical position as a wave value (-1..1 is the plot range). */
    void gestureBegin (double x, float v);
    void gestureDrag (double x, float v);
    void gestureEnd();

    void paint (juce::Graphics&) override;
    void resized() override;
    void mouseMove (const juce::MouseEvent&) override;
    void mouseExit (const juce::MouseEvent&) override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;
    void visibilityChanged() override;

private:
    void timerCallback() override;
    static std::vector<float> sineCycle();
    void reloadFrames();
    void analyseFrames();
    int frameFromIndex() const;
    void updateResults();
    void bakeMoods();   // fold the mood sliders into the stored frames and zero them (the sound does not change)
    void rollKids (bool newSeed);
    void adoptFrames (const std::vector<moder::Harmonics>&);
    void undo();
    void buildTable();
    void showPreview (std::vector<moder::Harmonics> all, bool normalise);
    std::vector<moder::Harmonics> withCurrent (const moder::Harmonics&) const;
    std::vector<moder::Harmonics> kidFrames (int k, bool breed) const;   // honours the scope
    void previewKid (int k);
    void clearPreview();
    void notify() { if (onChanged) onChanged(); }
    void setScope (bool all);   // which frames moods, pluck and the mutation grid change
    int cellAt (juce::Point<int>) const;   // 0..8 in reading order, -1 = none
    int kidOfCell (int cell) const { return cell < 4 ? cell : cell - 1; }
    void setHover (int cell);
    juce::Rectangle<float> cellRect (int cell) const;
    void setCorner (int i);
    void padBlend (juce::Point<float>);
    void drawCycle (juce::Graphics&, const std::vector<float>&, juce::Rectangle<float>, juce::Colour, bool fill) const;

    ModerProcessor& processor;
    const int slot;
    const juce::Colour accent;

    // The wave being sculpted: one cycle per frame (a single wave has one frame)
    std::vector<std::vector<float>> frames;
    std::vector<moder::Harmonics> baseHs, resultHs;   // as stored / with the moods applied (per scope)
    int frame = 0;
    bool scopeAll = true;
    std::vector<float> resultCycle;
    moder::Harmonics resultH;
    std::array<moder::Harmonics, 8> kidH;
    std::array<std::vector<float>, 8> kidCycle;
    std::array<moder::Harmonics, 4> corner;
    std::array<std::vector<float>, 4> cornerCycle;
    std::vector<std::vector<std::vector<float>>> undoStack;   // snapshots of all frames
    std::uint32_t batch = 1;
    moder::Moods lastMoods {};
    int hover = -1;

    // live preview (a candidate, a gesture or the pad): played in the slot and shown on the stage
    bool previewActive = false, previewDirty = false;
    std::vector<moder::Harmonics> previewFrames;   // what the slot plays while previewing
    moder::Harmonics previewH;                      // the shown frame of it
    std::vector<float> previewCycle;

    // stage gesture
    Tool currentTool = Tool::Pull;
    float pullWidth = 0.06f;
    bool gesturing = false;
    double gestureAt = 0.0;
    float grabValue = 0.0f;
    std::vector<float> pullBase, ghost;
    std::vector<moder::Harmonics> pluckBases;

    juce::Point<float> padPos { 0.5f, 0.5f };
    bool padDragging = false;

    juce::TextButton newBatchButton { "NEW BATCH" }, undoButton { "UNDO" }, doneButton { "DONE" };
    juce::TextButton tableButton { "TABLE" }, scopeThisButton { "THIS FRAME" }, scopeAllButton { "ALL" };
    juce::Slider frameSlider;
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> frameAttachment;
    std::array<juce::TextButton, 4> cornerButtons;
    juce::Slider wild;
    std::array<juce::Slider, moder::kNumMoods> moods;
    std::array<std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment>, moder::kNumMoods> moodAttachments;

    juce::Rectangle<float> gridArea, padArea;
    std::array<juce::Rectangle<int>, moder::kNumMoods> moodLabels;
    juce::Rectangle<int> wildLabel, hintArea, titleArea;
};

/** The big editing surface: covers the top display while a slot is being sculpted. One cycle of the wave
    across the full width, with its harmonics along the bottom. PULL grabs the wave like rubber (the wheel
    sets how wide); PLUCK picks a position along a string: sideways = where, up = how much. */
class SculptStage final : public juce::Component
{
public:
    SculptStage();
    void attach (SculptEditor*);   // nullptr detaches

    void paint (juce::Graphics&) override;
    void resized() override;
    void mouseMove (const juce::MouseEvent&) override;
    void mouseExit (const juce::MouseEvent&) override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;
    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails&) override;

private:
    juce::Rectangle<float> plot() const;
    double xOf (const juce::MouseEvent&) const;
    float valueOf (const juce::MouseEvent&) const;

    SculptEditor* editor = nullptr;
    juce::TextButton pullButton { "PULL" }, pluckButton { "PLUCK" };
    double hoverX = -1.0;
    float hoverV = 0.0f;
};

} // namespace moder
