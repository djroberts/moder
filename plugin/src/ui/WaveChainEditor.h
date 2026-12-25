#pragma once

#include "DxBrowser.h"
#include "Knob.h"
#include "../Parameters.h"
#include "../PluginProcessor.h"

#include "moder/WaveChain.h"

#include <juce_gui_extra/juce_gui_extra.h>

#include <memory>
#include <vector>

namespace moder
{

/** Peak outlines of a chain's sources (the zone C4 plays, else the first), for the step thumbnails. Message thread. */
class ChainThumbnails
{
public:
    static constexpr int kColumns = 2048; // fine enough for a step that plays a short stretch of a long sound
    struct Thumb
    {
        std::vector<float> peaks;   // 0..1, kColumns over the whole zone (start .. end)
        double seconds = 0.0;       // the zone's length at its own pitch
        int root = 60;
        float keyTrack = 1.0f;      // the zone's own pitch_keytrack (0: a fixed-pitch one-shot)
        // An oscillator source: one signed cycle (kCycle points, -1..1) per frame; peaks stays empty
        static constexpr int kCycle = 128;
        std::vector<std::vector<float>> cycles;
    };
    /** The source's thumbnail; null if the chain has no such source or it didn't load. */
    const Thumb* get (const WaveChain* chain, int source);

private:
    const WaveChain* of = nullptr;
    std::vector<std::unique_ptr<Thumb>> cache;   // per source, null until made / if missing
    std::vector<bool> made;
};

/** One colour per chain source, so the steps playing the same sound read as one family. */
juce::Colour chainSourceColour (int source);
/** The IDEAS list's problems (a missing sound, a synced idea that doesn't fill whole bars, too many steps). */
juce::StringArray waveChainIdeaProblems();

/** Where a chain's steps sit in `area`: one block per step, widths by length (with a minimum). */
std::vector<juce::Rectangle<float>> layoutChain (ModerProcessor&, int slot, juce::Rectangle<float> area, float minWidth, float gap);

/** Draws a chain into `area`: per step its sound's waveform over exactly the stretch the step plays (at its pitch, from
    its start point, cut at its length), scaled by its level; fixed-pitch steps hatched with a pin and the note they're
    fixed to, key-tracked ones solid with their transposition; the crossfade in as a ramp; rests as empty outlines; the
    loop range as a bracket; the voices' playheads as lines. `detailed`: labels and handles (the editor), else compact. */
void drawChain (juce::Graphics&, ModerProcessor&, int slot, const WaveChain*, ChainThumbnails&, juce::Rectangle<float> area,
                juce::Colour accent, int selected, bool detailed);

/** The editor of a WaveChain slot, a card over the whole editor (opened from the slot preview).

     Chain:   one block per step. Click selects; drag the right edge for the length, the top-left ramp handle for the
              crossfade, the body up / down for the level, sideways to move the step; double-click switches between key
              tracked and fixed pitch; right-click for its sound, duplicate, delete and the loop points; the wheel
              transposes. The bracket above sets the loop range (drag its ends). "+" adds a step.
     Contour: each step's pitch as a dot (key tracked: relative to the played note; fixed: the note it's pinned to);
              drag a dot to retune.
     Keys:    left / right select, delete removes, cmd+D duplicates, F toggles fixed pitch, esc deselects (again: closes).
     Files:   samples or .sfz files dropped on a step become its sound; dropped elsewhere, each becomes a new step. */
class WaveChainEditorPanel final : public OverlayContent,
                                   public juce::FileDragAndDropTarget,
                                   private juce::Timer
{
public:
    WaveChainEditorPanel (ModerProcessor&, int slotKey);
    ~WaveChainEditorPanel() override;

    void paint (juce::Graphics&) override;
    void resized() override;
    bool keyPressed (const juce::KeyPress&) override;
    void opened() override;

    bool isInterestedInFileDrag (const juce::StringArray&) override;
    void filesDropped (const juce::StringArray&, int x, int y) override;

    class Canvas;
    class Dial;
    class Chips;
    class SoundList;

private:
    friend class Canvas;
    friend class SoundList;
    void timerCallback() override;
    void select (int step);
    void refreshInspector();
    void refreshGlobals();
    int numSteps() const;
    float step (int k, int field) const;
    void setStep (int k, int field, float v);
    void addStep (int after);
    void removeStep (int k);
    void toggleFixed (int k);
    void soundMenu (int k, juce::Component* target);   // pick the step's sound (or add one)
    void stepMenu (int k);                             // right-click on a step
    void ideasMenu();
    void buildIdea (int idea);
    void addSoundsMenu (juce::PopupMenu&, std::vector<juce::File>& targets, int baseId) const;   // item ids baseId + 1 ..
    void browseSound (std::function<void (const juce::File&)> then);
    int soundFor (const juce::File&);                  // the file's source index (added if new), -1 if full

    ModerProcessor& processor;
    const int slot;
    const juce::Colour accent;
    std::shared_ptr<const WaveChain> chain;
    ChainThumbnails thumbs;
    int selected = 0;

    std::unique_ptr<Canvas> canvas;
    std::unique_ptr<SoundList> sounds;
    std::unique_ptr<Chips> playMode, syncMode, trackMode;
    std::vector<std::unique_ptr<Dial>> stepDials;   // params::StepField order: Seconds/Sixteenths (one shown), Fade, Level, Pan, Semis, Cents, Key, Start
    std::unique_ptr<Dial> rate;
    std::unique_ptr<Knob> startStep;
    int indexFrames = 0; // the selected step's wavetable frames (> 1: its Start dial is Index)
    static constexpr int kNumChainMacros = 4;                          // Rate, Wave, Start, X-Fade (the slot's Warp amounts)
    std::array<std::unique_ptr<Knob>, kNumChainMacros> macros;
    juce::TextButton soundButton, addSoundButton { "ADD SOUND" }, ideasButton { "IDEAS" }, addStepButton { "+ STEP" },
                     deleteButton { "DELETE STEP" };
    IconButton closeButton { IconButton::Icon::Close, "Close (Esc)" };
    std::unique_ptr<juce::FileChooser> chooser;
    juce::Rectangle<int> canvasPanel, inspectorPanel, playPanel, soundsPanel, headerArea;
};

void showWaveChainEditor (juce::Component& from, ModerProcessor&, int slotKey);

} // namespace moder
