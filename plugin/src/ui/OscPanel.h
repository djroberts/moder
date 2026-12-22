#pragma once

#include "../Parameters.h"
#include "Knob.h"
#include "NoiseView.h"
#include "SculptEditor.h"
#include "TabBar.h"
#include "WaveDisplay.h"
#include "Widgets.h"

namespace moder
{

/** One generator slot, as a card (aptum's WaveCard look): header with icon, name and generator type;
    the shape tiles or source picker next to a preview; then Level / Octave / Phase / (Width | Index)
    and the unison group (Voices / Detune / Blend / Spread). */
class SlotCard final : public juce::Component
{
public:
    SlotCard (ModerProcessor&, int slot);

    void paint (juce::Graphics&) override;
    void resized() override;
    void refresh();   // poll parameters / load status (editor timer)

    /** Sculpting a slot locks the UI onto it: the owner shows the big stage and disables the slot tabs. */
    std::function<void (bool)> onSculptChanged;
    SculptEditor& sculptEditor() { return sculpt; }
    void closeSculpt();

private:
    int currentType() const;
    ModerProcessor::SourceKind currentKind() const;
    void showSourceMenu();
    void browse (ModerProcessor::SourceKind);
    void showPage (bool warp);
    void applyNoiseLayout();
    bool isNoiseSlot() const { return shownType == params::TypeNoise; }

    ModerProcessor& processor;
    const int slot;
    const juce::Colour accent;

    Selector type, model, noiseKind;
    ShapePicker shape;
    SourcePill source;
    SlotPreview preview;
    NoiseView noiseWave, noiseSpectrum;     // a noise slot's own views (time domain in the preview's place, spectrum at the bottom)
    SculptEditor sculpt;
    Knob level, pan, octave, semitones, phase, width, index, noiseTone, noiseKeyTrack;
    Knob voices, detune, blend, spread, stack, unisonPhase;
    Selector interval, direction, assign, curve;
    TabBar groupTabs;                       // bottom band: UNISON | WARP
    TabBar noiseTabs;                       // a noise slot's bottom band: SPECTRUM | WARP
    /** One modifier stage: mode selector, amount and second-parameter sliders; cross-slot modes show a
        source selector in place of the second slider. */
    struct WarpRow
    {
        WarpRow (juce::AudioProcessorValueTreeState&, int slot, int stage, juce::Colour colour);

        Selector mode, source;
        juce::Slider amount, second;
        std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> amountAttachment, secondAttachment;
        int shownMode = -1;
    };
    std::array<std::unique_ptr<WarpRow>, kNumWarpStages> warpRows;
    Selector oversample;
    juce::Rectangle<int> warpArea, warpTitle, oversampleLabel;
    std::array<juce::Rectangle<int>, kNumWarpStages> warpNumbers;
    bool warpPage = false;
    void openSculpt();
    int shownWarp = -1;
    void layoutWarpRow (int stage);
    std::array<juce::Rectangle<int>, 4> selectorLabels;   // interval, direction, assign, curve
    juce::ToggleButton stackOn;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> stackOnAttachment;
    juce::Rectangle<int> stackArea, unisonTitle, stackTitle;
    std::unique_ptr<juce::FileChooser> chooser;

    int shownType = -1, shownShape = -1, shownCustomFrames = 0;
    juce::Rectangle<int> modelLabelArea;
    bool shownUnison = false, shownStack = false;
    juce::Rectangle<int> unisonArea;
    juce::String statusText;
    bool statusIsError = false;
    juce::Rectangle<int> statusArea;
};

/** OSC 1: output display, slot tabs + the selected slot's card, and the pitch row.
    Fills the whole OSC card (title row included). */
class OscPanel final : public juce::Component, private juce::Timer
{
public:
    explicit OscPanel (ModerProcessor&);
    ~OscPanel() override { stopTimer(); }

    void resized() override;

private:
    void timerCallback() override;
    void showSlot (int slot);

    ModerProcessor& processor;
    WaveDisplay display;
    SculptStage stage;   // replaces the display while a slot is being sculpted
    TabBar tabs;
    std::vector<std::unique_ptr<SlotCard>> cards;
    Knob octave, semi, fine, master;
    bool sculpting = false;
};

} // namespace moder
