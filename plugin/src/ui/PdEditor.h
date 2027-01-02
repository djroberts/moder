#pragma once

#include "DxBrowser.h"
#include "Knob.h"
#include "../Parameters.h"
#include "../PluginProcessor.h"

#include "moder/PhaseDist.h"

#include <juce_gui_extra/juce_gui_extra.h>

#include <functional>
#include <memory>
#include <vector>

namespace moder
{

namespace pdui
{
    /** A line's envelope as a curve: each step's segment as wide as the square root of its time (so fast and slow steps
        both read), the sustain held for a fixed stretch, steps past the end left out. `maxLevel`: 63 (DCO) or 99. */
    juce::Path envelopePath (const PdEnvelope&, juce::Rectangle<float>, int maxLevel, float* sustainX = nullptr);

    /** The same curve with its breakpoints: `point[i]` where step i arrives, `from[i]` where it starts, `holdEnd`
        the end of the sustain stretch (after it, step sustain + 1 starts there). Steps past `end` are not set. */
    struct EnvLayout
    {
        juce::Path path;
        juce::Point<float> origin, holdEnd;
        std::array<juce::Point<float>, kPdSteps> point {}, from {};
        int end = 0, sustain = -1;
    };
    EnvLayout envelopeLayout (const PdEnvelope&, juce::Rectangle<float>, int maxLevel);

    /** Opens the sysex file chooser (message thread) and loads a voice into the slot: one voice loads straight away,
        a bank shows a menu of its voices beside `target`. `done` runs after a voice was loaded. */
    void chooseSysex (juce::Component& target, ModerProcessor&, int slot, std::function<void()> done);
    /** LOAD: the library browser when a library folder is set in Settings, else the sysex file chooser. */
    void openLoad (juce::Component& target, ModerProcessor&, int slot, std::function<void()> done);
    /** Loads `file` (a .syx) as chooseSysex does once a file is picked. False: no tone dumps in it. */
    bool loadSysexFile (juce::Component& target, ModerProcessor&, int slot, const juce::File& file, std::function<void()> done);
}

/** The slot card's bottom band for a phase distortion slot: the envelopes of the sounding lines, small (DCO, DCW,
    DCA across, a row per line). A click opens the editor. */
class PdOverview final : public juce::Component, public juce::SettableTooltipClient
{
public:
    PdOverview (ModerProcessor&, int slotKey, juce::Colour accent);
    void refresh();   // repaints when the voice changed (the card's timer)
    void paint (juce::Graphics&) override;
    void mouseDown (const juce::MouseEvent&) override;

private:
    ModerProcessor& processor;
    const int slot;
    const juce::Colour accent;
    PdSettings shown;
};

/** The editor of a phase distortion slot, a card over the whole editor (opened from the slot preview).

     Voice:   line mode (1, 2, 1+1' = line 1 and a detuned copy, 1+2' = both lines, line 2 detuned), ring and noise
              modulation (two-line modes), the voice octave, the second line's detune (octaves, notes, fine), Warp.
     Vibrato: wave, delay, rate, depth.
     Line 1 / Line 2: two waves (the second plays every other cycle), DCW / DCA key follow, and the three 8-step
              envelopes: DCO (pitch), DCW (warp) and DCA (amplitude). Drag a curve's breakpoints (level / rate), or a
              step's rate or level up / down in the grid; playing voices show as dots on the curves. Click a step
              number to make it the end, the S row to set the sustain step.

    LOAD imports voices from sysex files (or drop one on the editor); INIT starts from a plain voice. */
class PdEditorPanel final : public OverlayContent,
                            public juce::FileDragAndDropTarget,
                            private juce::Timer
{
public:
    PdEditorPanel (ModerProcessor&, int slotKey);
    ~PdEditorPanel() override;

    void paint (juce::Graphics&) override;
    void resized() override;
    bool keyPressed (const juce::KeyPress&) override;
    void opened() override;

    bool isInterestedInFileDrag (const juce::StringArray&) override;
    void filesDropped (const juce::StringArray&, int x, int y) override;

    class Field;
    class EnvEditor;
    class WaveView;

    float value (int field) const { return processor.pdValue (slot, field); }
    void set (int field, float v);

private:
    void timerCallback() override;
    void changed();   // after an edit: repaint what shows the voice (only what changed)
    void copyLine();
    void readLive();  // the playing voices' envelopes (the processor's UiVoices) into `live`

    struct LiveVoice
    {
        std::array<float, 6> step {}, value {};   // [line * 3 + dco / dcw / dca]: step (+100 released, -1 idle), level
        std::uint64_t age = 0;
    };
    std::vector<LiveVoice> live;

    ModerProcessor& processor;
    const int slot;
    const juce::Colour accent;
    PdSettings shown;

    std::vector<std::unique_ptr<Field>> voiceFields, vibFields;
    std::array<std::vector<std::unique_ptr<Field>>, 2> lineFields;
    std::array<std::array<std::unique_ptr<EnvEditor>, 3>, 2> envs;
    std::array<std::unique_ptr<WaveView>, 2> waves;
    std::unique_ptr<Knob> warp;
    juce::TextButton loadButton { "LOAD" }, initButton { "INIT" }, copyButton { "COPY 1 > 2" };
    IconButton closeButton { IconButton::Icon::Close, "Close (Esc)" };
    juce::Rectangle<int> headerArea, voicePanel, vibPanel;
    std::array<juce::Rectangle<int>, 2> linePanels;
};

void showPdEditor (juce::Component& from, ModerProcessor&, int slotKey);

/** The phase distortion library browser (a modal sheet): search, then pick a voice (it plays right away); Load keeps
    it, Cancel / Esc puts the slot back. Load file... reads a .syx from anywhere. `done` runs after a voice was kept. */
void showPdBrowser (juce::Component& from, ModerProcessor&, int slotKey, std::function<void()> done = {});

} // namespace moder
