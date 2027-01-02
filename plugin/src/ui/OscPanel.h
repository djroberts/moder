#pragma once

#include "../LibraryIndex.h"
#include "../Parameters.h"
#include "FmPanel.h"
#include "Knob.h"
#include "LanePanel.h"
#include "ModUI.h"
#include "NoiseView.h"
#include "PdEditor.h"
#include "SculptEditor.h"
#include "TabBar.h"
#include "Vco64Table.h"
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
    SlotCard (ModerProcessor&, int slotKey);   // see params::slotKey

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
    void buildSourceMenu (ModerProcessor::SourceKind, juce::PopupMenu&, std::vector<juce::File>& targets);   // the library list, menu order
    void stepSource (int dir);   // ‹ › on the source pill: previous / next in the library, wrapping
    void browse (ModerProcessor::SourceKind);
    void showPage (bool warp);
    void applyNoiseLayout();
    bool isNoiseSlot() const { return shownType == params::TypeNoise; }
    bool isFmSlot() const { return shownType == params::TypeFm; }
    bool isMultisampleSlot() const { return shownType == params::TypeMultisample; }
    bool isSpectralSlot() const { return shownType == params::TypeSpectral; }
    bool isWaveChainSlot() const { return shownType == params::TypeWaveChain; }
    bool isGranularSlot() const { return shownType == params::TypeGranular; }
    bool isVco64Slot() const { return shownType == params::TypeVco64; }   // no warp: the bottom band is the unison page alone
    bool isPhysicalSlot() const { return shownType == params::TypePhysical; }
    bool isPdSlot() const { return shownType == params::TypePhaseDist; }   // no warp or unison: the bottom band shows its envelopes   // no warp or unison: the bottom band is its macros
    bool isSampleLayout() const { return isMultisampleSlot() || isSpectralSlot() || isWaveChainSlot() || isGranularSlot(); }   // loader in the header, big preview
    void ensureFm();   // the FM views are made the first time the slot is FM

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
    // FM: routing presets (header), routing matrix (in the preview's place), Amount / Feedback (knob row),
    // bottom band OPERATOR (operator editor) | UNISON (the unison / stack wells)
    Selector fmPreset;
    Knob fmAmount, fmFeedback;
    // VCO64: waveform (header), RING switch (above the status), Ring pitch (knob row, in Phase's place); Width is the pulse width
    // and its own unison in the bottom band (Voices 1..3, Detune) in place of the unison / stack wells
    Selector vcoWave, vcoRingMode;                   // ring mode: Track (Ring knob, semitones) / Fixed (Ring Hz knob)
    Knob vcoRingSemis, vcoRingHz, vcoVoices, vcoDetune;
    Selector vcoArp;   // VCO64Arp's arpeggiator (in the unison well): Off / Up / Down / Ping-Pong, and its Speed
    Knob vcoArpSpeed;
    Vco64Table vcoTable;           // VCO64Arp's table: the left of the bottom band, unison + arp on the right
    // Physical: exciter (header), resonator and bridge (above the status), the macros in one well over the bottom band
    Selector physExciter, physResonator;
    Knob physDecay, physTone, physPosition, physMaterial, physForce;
    Selector physBridge;
    Knob physBody, physTension, physCourses, physSpread;
    juce::Rectangle<int> physArea, physTitle, physResLabel, physBridgeLabel;
    // Phase distortion: LOAD (header), EDIT (above the status), Warp (knob row, in Phase's place), the envelopes over the band
    Knob pdWarp;
    juce::TextButton pdLoad { "LOAD..." }, pdEdit { "EDIT VOICE" };
    PdOverview pdOverview;
    juce::Rectangle<int> vcoArpLabel, vcoUnisonArea, vcoUnisonTitle;
    bool shownVcoArp = false;
    bool shownRingFixed = false;
    juce::ToggleButton vcoRing { "RING MOD" };
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> vcoRingAttachment;
    bool shownVcoUnison = false;
    std::unique_ptr<FmMatrixView> fmView;
    std::unique_ptr<FmOperatorPanel> fmOps;
    std::unique_ptr<DxVoicePill> dxPill;   // the DX7 voice (shown once a sysex library is set, or in DX7 mode)
    bool dxPillShown = false;
    juce::SharedResourcePointer<DxLibrary> dxLibrary;
    juce::SharedResourcePointer<LibraryIndex> library;   // the source menus' folder trees, scanned off the message thread
    TabBar fmTabs;
    bool fmUnisonPage = false;
    void showFmPage (bool unison);
    bool unisonShown() const;   // the unison / stack wells are on screen
    TabBar groupTabs;                      // bottom band: UNISON | WARP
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
    LaneMask laneMask { processor.state(), params::keyId (slot, "lanes") };   // the voice lanes this slot feeds (chips over the send knobs)
    std::array<std::unique_ptr<Knob>, kNumLanes> laneSends;                  // per-lane send level
    juce::Rectangle<int> lanesPanel, lanesTitle;
    int shownLanes = -1;
};

/** One oscillator (1..8): a group of slots sharing pitch and amp envelope. Output display, slot tabs + the
    selected slot's card, and the pitch row. Fills the whole OSC card (title row included). */
class OscPanel final : public juce::Component, private juce::Timer
{
public:
    OscPanel (ModerProcessor&, int osc);
    ~OscPanel() override { stopTimer(); }

    void paint (juce::Graphics&) override;
    void resized() override;

    /** True when any slot of the oscillator is switched on (for badges). */
    static bool anySlotOn (ModerProcessor&, int osc);

    /** Shows a slot's card (0..7) (the routing view's links). */
    void selectTab (int tab) { tabs.setSelected (tab); }

private:

    void timerCallback() override;
    void showSlot (int slot);

    ModerProcessor& processor;
    const int osc;
    WaveDisplay display;
    SculptStage stage;   // replaces the display while a slot is being sculpted
    TabBar tabs;
    std::vector<std::unique_ptr<SlotCard>> cards;
    Selector ampEnv;           // the oscillator's amp envelope, atop the pitch column
    Knob octave, semi, fine;   // a column beside the display (hidden while sculpting: the stage takes the row)
    std::array<juce::Rectangle<int>, 4> pitchLabels;   // AMP, OCTAVE, STEP, FINE

    /** The macro knobs (global mod sources, not oscillator settings): their own card across the bottom, a 2 x 4
        grid. Each cell: a small knob, the macro's name (a handle that drags the macro onto any knob, like the
        ENV / LFO titles; double-click or right-click to rename) and its value. */
    struct MacroCard final : public juce::Component, private juce::Timer
    {
        explicit MacroCard (ModerProcessor&);
        ~MacroCard() override { stopTimer(); }
        void paint (juce::Graphics&) override;
        void resized() override;
        void timerCallback() override;   // names changed elsewhere (another OSC page, a patch)
        void startRename (int macro);
        void showMenu (int macro);

        ModerProcessor& processor;
        std::vector<std::unique_ptr<ModSourceHandle>> handles;
        std::vector<std::unique_ptr<Knob>> knobs;
        std::vector<juce::Rectangle<int>> valueAreas;
        juce::TextEditor editor;   // the rename field, over the macro's name
        int renaming = -1;
    };
    MacroCard macroCard;

public:
    /** The editor's drag-to-modulate handlers, for the macro handles. */
    void setSourceDragHandlers (std::function<void (int, const juce::MouseEvent&)> onDrag,
                                std::function<void (int, const juce::MouseEvent&)> onDrop)
    {
        for (auto& h : macroCard.handles) { h->onDrag = onDrag; h->onDrop = onDrop; }
    }
    bool sculpting = false;
};

} // namespace moder
