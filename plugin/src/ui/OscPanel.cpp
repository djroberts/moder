#include "OscPanel.h"
#include "Theme.h"
#include "GranularEditor.h"
#include "WaveChainEditor.h"
#include "../Parameters.h"

namespace moder
{

namespace
{
    constexpr int titleHeight = 40;
    constexpr int kBrowseId = 1'000'000;
    constexpr int kClearId = 1'000'001;

    // The menus are built from LibraryIndex snapshots (scanned off the message thread): no disk access here.
    using Node = LibraryIndex::Node;
    using Entry = LibraryIndex::Entry;

    std::vector<const Entry*> wavFiles (const Node& node)
    {
        std::vector<const Entry*> out;
        for (const auto& e : node.files)
            if (e.file.hasFileExtension ("wav"))
                out.push_back (&e);
        return out;
    }

    // Waveform mode: mirrors the folder tree; every single-cycle .wav is an item, and a multi-frame .wav is a
    // submenu of its frames ("<file>#N", 1-based). Each item's id indexes `targets` (id - 1).
    void addWaveformMenu (juce::PopupMenu& menu, const Node& node, std::vector<juce::File>& targets)
    {
        for (const auto& sub : node.subs)
        {
            juce::PopupMenu subMenu;
            addWaveformMenu (subMenu, sub, targets);
            if (subMenu.getNumItems() > 0)
                menu.addSubMenu (sub.dir.getFileName(), subMenu);
        }

        for (const auto* e : wavFiles (node))
        {
            const auto& f = e->file;
            if (e->frames > 1)
            {
                juce::PopupMenu framesMenu;
                for (int n = 1; n <= e->frames; ++n)
                {
                    targets.push_back (juce::File (f.getFullPathName() + "#" + juce::String (n)));
                    framesMenu.addItem ((int) targets.size(), "Frame " + juce::String (n));
                }
                menu.addSubMenu (f.getFileNameWithoutExtension() + "  -  " + juce::String (e->frames) + " frames", framesMenu);
                continue;
            }
            targets.push_back (f);
            menu.addItem ((int) targets.size(), f.getFileNameWithoutExtension());
        }
    }

    // Wavetable mode: a folder of single cycles is itself a wavetable (one frame per file), so folders
    // are the items. Only real multi-frame .wav files are listed as files (single cycles would be one
    // frame: Index would have nothing to move through).
    void addWavetableMenu (juce::PopupMenu& menu, const Node& node, std::vector<juce::File>& targets, int depth)
    {
        const auto wavs = wavFiles (node);

        if (depth > 0 && wavs.size() > 1 && ! node.subs.empty())
        {
            targets.push_back (node.dir);
            menu.addItem ((int) targets.size(), "This folder  -  " + juce::String ((int) wavs.size()) + " frames");
            menu.addSeparator();
        }

        for (const auto& sub : node.subs)
        {
            const auto subWavs = wavFiles (sub);
            const bool hasMultiFrame = std::any_of (subWavs.begin(), subWavs.end(), [] (const Entry* e) { return e->frames > 1; });

            if (sub.subs.empty() && ! hasMultiFrame)
            {
                // Plain folder of single cycles: pick it directly
                if (subWavs.size() > 1)
                {
                    targets.push_back (sub.dir);
                    menu.addItem ((int) targets.size(), sub.dir.getFileName() + "  -  " + juce::String ((int) subWavs.size()) + " frames");
                }
                continue;
            }

            juce::PopupMenu subMenu;
            addWavetableMenu (subMenu, sub, targets, depth + 1);
            if (subMenu.getNumItems() > 0)
                menu.addSubMenu (sub.dir.getFileName(), subMenu);
        }

        for (const auto* e : wavs)
            if (e->frames > 1)
            {
                targets.push_back (e->file);
                menu.addItem ((int) targets.size(), e->file.getFileNameWithoutExtension() + "  -  " + juce::String (e->frames) + " frames");
            }
    }

    // Multisample mode: mirrors the folder tree; every .sfz is an item.
    void addMultisampleMenu (juce::PopupMenu& menu, const Node& node, std::vector<juce::File>& targets)
    {
        for (const auto& sub : node.subs)
        {
            juce::PopupMenu subMenu;
            addMultisampleMenu (subMenu, sub, targets);
            if (subMenu.getNumItems() > 0)
                menu.addSubMenu (sub.dir.getFileName(), subMenu);
        }

        for (const auto& e : node.files)
            if (e.file.hasFileExtension ("sfz"))
            {
                targets.push_back (e.file);
                menu.addItem ((int) targets.size(), e.file.getFileNameWithoutExtension());
            }
    }

    float raw (ModerProcessor& p, const juce::String& id) { return p.state().getRawParameterValue (id)->load(); }
}

//==============================================================================
SlotCard::SlotCard (ModerProcessor& p, int s)
    : processor (p),
      slot (s),
      accent (ui::slotAccent (s)),
      type (p.state(), params::keyId (s, "type"), ui::slotAccent (s), "Generator: off, basic shape, single-cycle waveform or wavetable"),
      model (p.state(), params::keyId (s, "model"), ui::slotAccent (s),
             "Analog character: Ideal, or a model of a classic VCO / DCO (shape changes with pitch, like the hardware)"),
      noiseKind (p.state(), params::keyId (s, "noise_type"), ui::slotAccent (s),
                 "White / Pink / Brown / Blue: random points (Pink, Brown: darker; Blue: brighter). Arcade: C64 SID noise. "
                 "Dust: sparse clicks. Metallic: NES short-cycle noise, a harsh pitched buzz"),
      shape (p.state(), params::keyId (s, "shape"), ui::slotAccent (s)),
      source (ui::slotAccent (s)),
      preview (p, s),
      noiseWave (p, s, NoiseView::Mode::Wave),
      noiseSpectrum (p, s, NoiseView::Mode::Spectrum),
      sculpt (p, s, ui::slotAccent (s)),
      level (p.state(), params::keyId (s, "level"), "Level", ui::slotAccent (s)),
      pan (p.state(), params::keyId (s, "pan"), "Pan", ui::slotAccent (s)),
      octave (p.state(), params::keyId (s, "octave"), "Octave", ui::slotAccent (s)),
      semitones (p.state(), params::keyId (s, "semitones"), "Semi", ui::slotAccent (s)),
      phase (p.state(), params::keyId (s, "phase"), "Phase", ui::slotAccent (s)),
      width (p.state(), params::keyId (s, "width"), "Width", ui::slotAccent (s)),
      index (p.state(), params::keyId (s, "index"), "Index", ui::slotAccent (s)),
      noiseTone (p.state(), params::keyId (s, "noise_tone"), "Tone", ui::slotAccent (s)),
      noiseKeyTrack (p.state(), params::keyId (s, "noise_keytrack"), "Key Trk", ui::slotAccent (s)),
      voices (p.state(), params::keyId (s, "unison"), "Voices", theme::unison),
      detune (p.state(), params::keyId (s, "detune"), "Detune", theme::unison),
      blend (p.state(), params::keyId (s, "blend"), "Blend", theme::unison),
      spread (p.state(), params::keyId (s, "spread"), "Spread", theme::unison),
      stack (p.state(), params::keyId (s, "stack"), "Pitches", theme::unison),
      unisonPhase (p.state(), params::keyId (s, "unison_phase"), "Rand", theme::unison),
      interval (p.state(), params::keyId (s, "stack_interval"), theme::unison,
                "Stack pitches: octaves, octaves + fifths or a chord (root, then each stack step adds the next pitch)"),
      direction (p.state(), params::keyId (s, "stack_direction"), theme::unison,
                 "Stack up from the note, down from it, or centred around it (each step adds a pitch above and below)"),
      assign (p.state(), params::keyId (s, "stack_assign"), theme::unison,
              "Which voices get which stack pitch: Outward = centre root, outer voices highest; Alternate = cycle "
              "walking out from the centre; Low > High = pitch rises left to right; Scatter = fixed random deal"),
      curve (p.state(), params::keyId (s, "detune_curve"), theme::unison,
             "Detune spacing: Linear; Super = inner voices close, outer far; Inverse = the opposite; Random = fixed random"),
      fmPreset ([] { juce::StringArray a { "Init (1 alone)" }; for (int i = 1; i <= params::kNumFmAlgorithms; ++i) a.add ("Algorithm " + juce::String (i)); return a; }(),
                ui::slotAccent (s), "Routing presets: fill the matrix with a classic six-operator algorithm, then edit it freely"),
      fmAmount (p.state(), params::keyId (s, "fm_amount"), "Amount", ui::slotAccent (s)),
      fmFeedback (p.state(), params::keyId (s, "fm_feedback"), "Feedback", ui::slotAccent (s)),
      vcoWave (p.state(), params::keyId (s, "vco64_wave"), ui::slotAccent (s),
               "Chip waveform: triangle, saw, pulse, or a combination (the chip ANDs them: thin, nasal, metallic tones)"),
      vcoRingMode (p.state(), params::keyId (s, "vco64_ring_mode"), ui::slotAccent (s),
                   "Ring pitch: Track = an interval above the played note (same timbre on every key); "
                   "Fixed = one frequency whatever the note, like SID with its ring input unpatched (clangy, changes per key)"),
      vcoRingSemis (p.state(), params::keyId (s, "vco64_ring_semis"), "Ring", ui::slotAccent (s)),
      vcoRingHz (p.state(), params::keyId (s, "vco64_ring_hz"), "Ring Hz", ui::slotAccent (s)),
      vcoVoices (p.state(), params::keyId (s, "vco64_voices"), "Voices", theme::unison),
      vcoDetune (p.state(), params::keyId (s, "vco64_detune"), "Detune", theme::unison),
      vcoArp (p.state(), params::keyId (s, "vco64_arp"), theme::unison,
              "Arpeggiator: the held notes, low to high, played one after another by one voice (Up, Down or Ping-Pong); "
              "a single note just plays"),
      vcoArpSpeed (p.state(), params::keyId (s, "vco64_arp_speed"), "Speed", theme::unison),
      vcoTable (p, s, ui::slotAccent (s)),
      physExciter (p.state(), params::keyId (s, "phys_exciter"), ui::slotAccent (s),
                   "What excites the resonator: Pluck (a noise burst), Strike (a hammer, Force = harder), "
                   "Bow (friction, held), Blow (a reed and breath, held), Noise (held)"),
      physResonator (p.state(), params::keyId (s, "phys_resonator"), ui::slotAccent (s),
                     "What rings: String (a waveguide, every harmonic), Tube (half as long, inverted: odd harmonics, "
                     "clarinet-like), Modal (16 tuned resonators: bars, bells, glass, drums)"),
      physDecay (p.state(), params::keyId (s, "phys_decay"), "Decay", ui::slotAccent (s)),
      physTone (p.state(), params::keyId (s, "phys_tone"), "Tone", ui::slotAccent (s)),
      physPosition (p.state(), params::keyId (s, "phys_position"), "Position", ui::slotAccent (s)),
      physMaterial (p.state(), params::keyId (s, "phys_material"), "Material", ui::slotAccent (s)),
      physForce (p.state(), params::keyId (s, "phys_force"), "Force", ui::slotAccent (s)),
      physBridge (p.state(), params::keyId (s, "phys_bridge"), ui::slotAccent (s),
                  "String / Tube bridge: Flat (clean), Buzz (a curved bridge the string wraps against: the sitar / tanpura buzz "
                  "while it is loud), Rattle (a loose contact: fret buzz, a rattling body)"),
      physBody (p.state(), params::keyId (s, "phys_body"), "Body", ui::slotAccent (s)),
      physTension (p.state(), params::keyId (s, "phys_tension"), "Tension", ui::slotAccent (s)),
      physCourses (p.state(), params::keyId (s, "phys_courses"), "Courses", ui::slotAccent (s)),
      physSpread (p.state(), params::keyId (s, "phys_spread"), "Spread", ui::slotAccent (s)),
      pdWarp (p.state(), params::keyId (s, "pd_warp"), "Warp", ui::slotAccent (s)),
      pdOverview (p, s, ui::slotAccent (s)),
      fmTabs (juce::StringArray { "OPERATOR", "UNISON" }, { ui::slotAccent (s), theme::unison }),
      groupTabs (juce::StringArray { "UNISON", "WARP" }, { theme::unison, ui::slotAccent (s) }),
      noiseTabs (juce::StringArray { "SPECTRUM", "WARP" }, { ui::slotAccent (s), ui::slotAccent (s) }),
      oversample (p.state(), params::keyId (s, "oversample"), ui::slotAccent (s),
                  "Oversampling while a warp is on: higher = less aliasing, more CPU (every unison / stack voice of this slot). "
                  "Auto picks it from the pitch played: low notes need far less than high ones")
{
    // Scan the library now, so the source menu is ready when first opened
    library->prefetch (ModerProcessor::wavetableRoot());
    library->prefetch (ModerProcessor::multisampleRoot());
    library->prefetch (ModerProcessor::oneShotRoot());

    type.setOrder ({ params::TypeOff, params::TypeBasic, params::TypeWaveform, params::TypeWavetable, params::TypeFm,
                     params::TypeMultisample, params::TypeVco64, params::TypePhysical, params::TypePhaseDist, params::TypeNoise, params::TypeWaveChain,
                     params::TypeGranular, params::TypeSpectral, params::TypeCustom });
    addAndMakeVisible (groupTabs);
    addChildComponent (noiseTabs);
    addChildComponent (oversample);
    for (int w = 0; w < kNumWarpStages; ++w)
    {
        warpRows[(size_t) w] = std::make_unique<WarpRow> (p.state(), s, w, ui::slotAccent (s));
        auto& row = *warpRows[(size_t) w];
        for (auto* c : std::initializer_list<juce::Component*> { &row.mode, &row.source, &row.amount, &row.second })
            addChildComponent (c);
    }
    groupTabs.onChange = [this] (int i) { showPage (i == 1); };
    noiseTabs.onChange = [this] (int i) { showPage (i == 1); };

    addAndMakeVisible (type);
    for (int l = 0; l < kNumLanes; ++l)
    {
        laneSends[(size_t) l] = std::make_unique<Knob> (p.state(), params::slotSendId (params::keyOsc (s), params::keySlot (s), l), "", laneColour (l));
        laneSends[(size_t) l]->slider.setTooltip ("Send level of this slot into voice lane " + juce::String (l + 1));
        addAndMakeVisible (*laneSends[(size_t) l]);
    }
    laneMask.setChipWidth (26.0f);
    laneMask.setTooltip ("The voice lanes this slot feeds: click to toggle");
    laneMask.setPath (processor, params::kVoicePath, [this]
    {
        return juce::roundToInt (processor.state().getRawParameterValue (params::keyId (slot, "type"))->load()) != params::TypeOff;
    });
    addAndMakeVisible (laneMask);   // after the knobs: the chips sit over their (empty) title rows
    addChildComponent (model);
    addChildComponent (noiseKind);
    addChildComponent (noiseTone);
    addChildComponent (noiseKeyTrack);
    addChildComponent (shape);
    addChildComponent (source);
    addAndMakeVisible (preview);
    addChildComponent (noiseWave);
    addChildComponent (noiseSpectrum);
    preview.onSculpt = [this] { openSculpt(); };
    addChildComponent (sculpt);
    sculpt.onClose = [this] { closeSculpt(); };
    for (auto* k : { &level, &pan, &octave, &semitones, &phase, &voices, &detune, &blend, &spread, &stack, &unisonPhase })
        addAndMakeVisible (k);
    for (auto* c : { &interval, &direction, &assign, &curve })
        addAndMakeVisible (c);

    stackOn.setColour (juce::ToggleButton::tickColourId, theme::unison);
    stackOn.setTooltip ("Stack: add pitches (octaves / intervals / chords) on top of the note");
    stackOnAttachment = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment> (
        p.state(), params::keyId (s, "stack_on"), stackOn);
    addAndMakeVisible (stackOn);
    addChildComponent (width);
    addChildComponent (index);
    addChildComponent (fmPreset);
    addChildComponent (fmAmount);
    addChildComponent (fmFeedback);
    addChildComponent (fmTabs);
    fmTabs.onChange = [this] (int i) { showFmPage (i == 1); };
    fmPreset.setTextWhenNothingSelected ("Load...");
    fmPreset.onChange = [this]
    {
        const int id = fmPreset.getSelectedId();
        if (id <= 0)
            return;
        processor.applyFmPreset (slot, id - 2);   // id 1 = Init
        fmPreset.setSelectedId (0, juce::dontSendNotification);
        if (fmView != nullptr)
            fmView->refresh();
    };
    addChildComponent (vcoWave);
    addChildComponent (vcoRingSemis);
    addChildComponent (vcoRingHz);
    addChildComponent (vcoRingMode);
    vcoRingHz.slider.setTooltip ("Ring frequency (Fixed mode): the ring oscillator's pitch in Hz, the same for every note. "
                                 "Mod matrix destination: sweep it for ring-mod zaps");
    addChildComponent (vcoVoices);
    addChildComponent (vcoDetune);
    addChildComponent (vcoArp);
    addChildComponent (vcoArpSpeed);
    addChildComponent (vcoTable);
    for (auto* c : std::initializer_list<juce::Component*> { &physExciter, &physResonator, &physBridge, &physDecay, &physTone,
                                                              &physPosition, &physMaterial, &physForce, &physBody,
                                                              &physTension, &physCourses, &physSpread })
        addChildComponent (c);
    physDecay.slider.setTooltip ("Decay: how long the resonator rings (T60, 50 ms .. 20 s). The amp envelope still ends the note");
    physTone.slider.setTooltip ("Tone: high-frequency loss. Low = dark and soft (upper partials die first), high = bright and metallic");
    physPosition.slider.setTooltip ("Position: where it is plucked, struck or bowed. Near the end = thin and bright, the middle = hollow");
    physMaterial.slider.setTooltip ("Material. String / Tube: stiffness (partials stretch sharp, piano-like). "
                                    "Modal: harmonic -> wooden bar -> bell -> drum membrane");
    physForce.slider.setTooltip ("Force: Pluck / Strike hardness (brighter, shorter), Bow / Blow pressure, Noise level. Velocity adds to it");
    physBody.slider.setTooltip ("Body: a resonating body under the resonator, at fixed frequencies. Off at 0, then a small wooden box "
                                "(mandolin, koto) -> a large one (guitar, oud) -> a drum-head membrane (banjo, shamisen)");
    physTension.slider.setTooltip ("Tension (String / Tube): the pitch rises with the swing, so a loud note starts sharp and settles "
                                   "as it rings (koto, guzheng, slapped strings). Up to ~2 semitones; harder plucks bend more");
    physCourses.slider.setTooltip ("Courses (String / Tube): strings per note, 1 to 3, detuned by Spread (mandolin and 12-string pairs, "
                                   "santur choirs)");
    physSpread.slider.setTooltip ("Spread: the detune between courses (0 .. 25 cents). Slow beating at a few cents, a chorus further up");
    for (auto* c : std::initializer_list<juce::Component*> { &pdWarp, &pdLoad, &pdEdit, &pdOverview })
        addChildComponent (c);
    pdWarp.slider.setTooltip ("Warp: added to every DCW of the voice (-100 .. +100 %). Mod matrix destination: velocity or an envelope for timbre sweeps");
    pdLoad.setTooltip ("Load a voice: browse the phase distortion library (its folder is set in Settings) or pick a sysex file (.syx)");
    pdEdit.setTooltip ("Open the voice editor: line mode, waves, detune, vibrato and the 8-step DCO / DCW / DCA envelopes");
    pdLoad.onClick = [this] { pdui::openLoad (pdLoad, processor, slot, [] {}); };
    pdEdit.onClick = [this] { showPdEditor (*this, processor, slot); };
    vcoArpSpeed.slider.setTooltip ("Arp speed: notes per second (0.5 .. 128 Hz; the fast end is the classic C64 chord shimmer)");
    vcoVoices.slider.setTooltip ("Unison as on SID: 1 = the voice alone, 2 = plus a copy detuned up, 3 = plus one detuned down");
    vcoDetune.slider.setTooltip ("Unison detune: how far the copies sit above / below the voice (0 .. 100 cents)");
    vcoRing.setColour (juce::ToggleButton::tickColourId, ui::slotAccent (s));
    vcoRing.setTooltip ("Ring modulation: the waveform is flipped by a second oscillator at the Ring pitch above the note "
                        "(the chip's triangle ring mod; SID applies it to saw and pulse too)");
    vcoRingAttachment = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment> (p.state(), params::keyId (s, "vco64_ring"), vcoRing);
    addChildComponent (vcoRing);
    vcoRingSemis.slider.setTooltip ("Ring pitch (Track mode): the ring oscillator's interval above the played note, in semitones. "
                                    "Mod matrix destination: sweep it for ring-mod zaps");
    fmAmount.slider.setTooltip ("FM amount: scales every modulator at once (overall brightness). Mod matrix destination, e.g. velocity or an envelope");
    fmFeedback.slider.setTooltip ("Feedback: scales every self-feedback (the matrix diagonal): adds harmonics, towards a saw, then noise");

    source.onClick = [this] { showSourceMenu(); };
    source.onStep = [this] (int dir) { stepSource (dir); };
    source.setTooltip ("Click to choose a source; the arrows step to the previous / next one in the library");
    pan.slider.setTooltip ("Stereo position of this slot (equal power); unison spread is applied around it");
    octave.slider.setTooltip ("Slot octave: plays at 2^octave times the oscillator pitch, locked to the shared phase");
    semitones.slider.setTooltip ("Slot semitones above the octave, in just intonation (exact ratios, so the slot stays phase-locked to the others)");
    phase.slider.setTooltip ("Start phase within this slot's own cycle (after its octave)");
    width.slider.setTooltip ("Pulse width (duty cycle): 50 % is a square");
    index.slider.setTooltip ("Position in the wavetable: morphs smoothly between neighbouring frames");
    noiseTone.slider.setTooltip ("Tone filter: left = darker (lowpass), right = brighter (highpass), centre = off");
    noiseKeyTrack.slider.setTooltip ("How much the noise rate follows the played note: 0 = fixed pitch (every note sounds the same), "
                                     "100 % = the rate follows the note, like an oscillator");
    voices.slider.setTooltip ("Unison voices for this slot");
    detune.slider.setTooltip ("Detune of the outermost unison voices (cents)");
    blend.slider.setTooltip ("Level of the detuned voices relative to the centre voice");
    spread.slider.setTooltip ("Stereo spread of the unison voices");
    stack.slider.setTooltip ("How many stack pitches are added (each one gets at least one voice; with more unison voices they are dealt out by Assign)");
    unisonPhase.slider.setTooltip ("Unison start phases per note: 0 = all voices start together (phase-locked attack), 100 % = random");
    refresh();
}

SlotCard::WarpRow::WarpRow (juce::AudioProcessorValueTreeState& state, int slotIndex, int stage, juce::Colour colour)
    : mode (state, params::warpModeId (slotIndex, stage), colour,
            "Modifier " + juce::String (stage + 1) + ". Spectral modes rebuild the table (baked in the background), phase modes bend "
            "the phase before the table is read, amplitude modes shape the value that was read. Within each kind the stages "
            "apply in order; the kinds apply in that order too"),
      source (state, params::warpSourceId (slotIndex, stage), colour,
              "Source slot: its output drives this stage. It has to be an earlier slot; a slot at level 0 that is used as a "
              "source is silent but still modulates")
{
    mode.setHeadings ({ { 1, "PHASE" }, { 15, "AMPLITUDE" }, { 27, "SPECTRAL" }, { 32, "FROM ANOTHER SLOT" } });
    for (auto* sl : { &amount, &second })
    {
        sl->setSliderStyle (juce::Slider::LinearHorizontal);
        sl->setTextBoxStyle (juce::Slider::TextBoxRight, false, 44, 18);
        sl->setColour (juce::Slider::trackColourId, colour);
        sl->setColour (juce::Slider::thumbColourId, colour);
    }
    amount.setTooltip ("Amount");
    second.setTooltip ("Second parameter: what it does depends on the mode (ratio, harmonic, asymmetry, mix, centre ...)");
    amountAttachment = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment> (state, params::warpAmountId (slotIndex, stage), amount);
    secondAttachment = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment> (state, params::warpSecondId (slotIndex, stage), second);
}

int SlotCard::currentType() const
{
    return juce::roundToInt (raw (processor, params::keyId (slot, "type")));
}

ModerProcessor::SourceKind SlotCard::currentKind() const
{
    const int t = currentType();
    return t == params::TypeWavetable     ? ModerProcessor::SourceKind::Wavetable
         : t == params::TypeMultisample ? ModerProcessor::SourceKind::Multisample
         : t == params::TypeSpectral    ? ModerProcessor::SourceKind::Spectral
         : t == params::TypeWaveChain   ? ModerProcessor::SourceKind::WaveChain
         : t == params::TypeGranular    ? ModerProcessor::SourceKind::Granular
                                          : ModerProcessor::SourceKind::Waveform;
}

void SlotCard::ensureFm()
{
    if (fmView != nullptr)
        return;
    fmView = std::make_unique<FmMatrixView> (processor, slot, accent);
    fmOps = std::make_unique<FmOperatorPanel> (processor, slot, accent);
    fmView->onSelect = [this] (int op) { fmOps->setOperator (op); };
    fmOps->onOperatorChanged = [this] (int op)
    {
        fmView->selected = op;
        fmView->repaint();
    };
    addChildComponent (*fmView);
    addChildComponent (*fmOps);
    dxPill = std::make_unique<DxVoicePill> (processor, slot, accent);
    addChildComponent (*dxPill);
    fmOps->sendLookAndFeelChange();   // built unparented: let its sliders pick up the editor's value boxes
}

void SlotCard::refresh()
{
    const int t = currentType();
    if (t == params::TypeFm)
    {
        ensureFm();
        fmView->refresh();
        fmOps->refresh();
        dxPill->refresh();
    }
    {
        const bool showPill = t == params::TypeFm && (dxLibrary->hasFolder() || processor.fmIsDx (slot));
        if (dxPill != nullptr && showPill != dxPillShown)
        {
            dxPillShown = showPill;
            dxPill->setVisible (showPill);
            resized();
        }
    }
    if (t != params::TypeCustom && sculpt.isVisible())   // the type was changed away from under the editor
        closeSculpt();
    const bool isFile = t == params::TypeWaveform || t == params::TypeWavetable || t == params::TypeMultisample || t == params::TypeSpectral
                        || t == params::TypeWaveChain || t == params::TypeGranular;
    const int sh = juce::roundToInt (raw (processor, params::keyId (slot, "shape")));
    const bool uni = juce::roundToInt (raw (processor, params::keyId (slot, "unison"))) > 1;
    const bool stk = raw (processor, params::keyId (slot, "stack_on")) > 0.5f;
    int wm = 0;   // which stages are on, as a bit set (also what the controls' enabled state depends on)
    for (int w = 0; w < kNumWarpStages; ++w)
        if (juce::roundToInt (raw (processor, params::warpModeId (slot, w))) != 0)
            wm |= 1 << w;
    groupTabs.setBadge (0, warpPage && (uni || stk), theme::unison);
    fmTabs.setBadge (1, ! fmUnisonPage && (uni || stk), theme::unison);
    groupTabs.setBadge (1, ! warpPage && wm != 0, accent);
    noiseTabs.setBadge (1, ! warpPage && wm != 0, accent);

    if (t == params::TypePhysical)   // the string options do nothing on the modal resonator; Spread needs courses
    {
        const bool waveguide = juce::roundToInt (raw (processor, params::keyId (slot, "phys_resonator"))) != 2;
        const bool courses = juce::roundToInt (raw (processor, params::keyId (slot, "phys_courses"))) > 1;
        for (auto [c, active] : { std::pair<juce::Component*, bool> { &physBridge, waveguide }, { &physTension, waveguide },
                                  { &physCourses, waveguide }, { &physSpread, waveguide && courses } })
            if (c->isEnabled() != active)
            {
                c->setEnabled (active);
                c->setAlpha (active ? 1.0f : theme::disabledAlpha);
            }
    }

    const int customFrames = t == params::TypeCustom ? processor.customFrameCount (slot) : 0;
    if (wm != shownWarp || t != shownType || sh != shownShape || uni != shownUnison || stk != shownStack || customFrames != shownCustomFrames)
    {
        shownType = t;
        shownCustomFrames = customFrames;
        shownShape = sh;
        shownUnison = uni;
        shownStack = stk;
        shownWarp = wm;
        for (int w = 0; w < kNumWarpStages; ++w)
            layoutWarpRow (w);
        oversample.setEnabled (wm != 0);
        oversample.setAlpha (wm != 0 ? 1.0f : theme::disabledAlpha);
        const bool isNoise = t == params::TypeNoise;
        const bool isFm = t == params::TypeFm;
        applyNoiseLayout();
        shape.setVisible (t == params::TypeBasic);
        model.setVisible (t == params::TypeBasic);
        noiseKind.setVisible (isNoise);
        noiseTone.setVisible (isNoise);
        noiseKeyTrack.setVisible (isNoise);
        fmPreset.setVisible (isFm);
        fmAmount.setVisible (isFm);
        fmFeedback.setVisible (isFm);
        const bool isMs = t == params::TypeMultisample;
        const bool isSpec = t == params::TypeSpectral;
        const bool isChain = t == params::TypeWaveChain;
        const bool isGrain = t == params::TypeGranular;
        const bool isVco = t == params::TypeVco64;
        vcoWave.setVisible (isVco);
        vcoRing.setVisible (isVco);
        shownRingFixed = juce::roundToInt (raw (processor, params::keyId (slot, "vco64_ring_mode"))) == 1;
        vcoRingMode.setVisible (isVco);
        vcoRingSemis.setVisible (isVco && ! shownRingFixed);
        vcoRingHz.setVisible (isVco && shownRingFixed);
        vcoVoices.setVisible (isVco);
        vcoDetune.setVisible (isVco);
        vcoArp.setVisible (isVco);
        vcoArpSpeed.setVisible (isVco);
        vcoTable.setVisible (isVco);
        const bool isPhys = t == params::TypePhysical;
        for (auto* c : std::initializer_list<juce::Component*> { &physExciter, &physResonator, &physBridge, &physDecay, &physTone,
                                                                  &physPosition, &physMaterial, &physForce, &physBody,
                                                                  &physTension, &physCourses, &physSpread })
            c->setVisible (isPhys);
        const bool isPd = t == params::TypePhaseDist;
        for (auto* c : std::initializer_list<juce::Component*> { &pdWarp, &pdLoad, &pdEdit, &pdOverview })
            c->setVisible (isPd);
        phase.setVisible (! isNoise && ! isFm && ! isMs && ! isSpec && ! isChain && ! isGrain && ! isVco && ! isPhys && ! isPd);
        octave.slider.setTooltip (isNoise ? "Noise rate in octaves, on top of Key Track (plain steps, no phase lock: noise has its own clock)"
                                  : isFm  ? "Octave of the FM slot: every operator's ratio is relative to this pitch"
                                  : isMs  ? "Multisample octave: transposes the samples, and picks the regions for the transposed note"
                                  : isSpec ? "Spectral octave: transposes the resynthesis (with Key Trk), and picks the .sfz zone for the transposed note"
                                  : isChain ? "WaveChain octave: transposes the key-tracked steps (fixed-pitch steps stay where they are)"
                                  : isGrain ? "Granular octave: transposes the grains (with Key Trk) and, in Pitch mode, their emission rate"
                                  : isPhys ? "Physical octave: the resonator's pitch (the exciter follows it)"
                                  : isPd ? "Phase distortion octave: both lines follow it (with the voice's own octave on top)"
                                  : isVco ? "SID octave: locked to the shared phase like the other slots (the arp, table semitone steps and detuned voices run free)"
                                          : "Slot octave: plays at 2^octave times the oscillator pitch, locked to the shared phase");
        semitones.slider.setTooltip (isNoise ? "Noise rate in semitones, on top of the octave"
                                     : isFm  ? "Semitones of the FM slot above the octave (just intonation), the operators follow"
                                             : "Slot semitones above the octave, in just intonation (exact ratios, so the slot stays phase-locked to the others)");
        source.setVisible (isFile);
        width.setVisible ((t == params::TypeBasic && sh == params::ShapePulse) || isVco);
        index.setVisible (t == params::TypeWavetable || customFrames > 1 || isSpec || isChain || isGrain);   // a Custom table sweeps with Index too; Spectral: Position
        index.slider.setTooltip (isSpec || isGrain ? "Position: where the scan starts (Freeze: where it holds). Modulate it to scrub"
                                 : isChain ? "Start step: which step a note starts on (0 = the first, 100 % = the last). Modulate it (velocity, random) for variation"
                                           : "Position in the wavetable: morphs smoothly between neighbouring frames");
        const float alpha = t == params::TypeOff ? theme::disabledAlpha : 1.0f;
        for (auto* c : std::initializer_list<juce::Component*> { &level, &pan, &octave, &semitones, &phase, &width, &index, &noiseTone, &noiseKeyTrack, &preview, &voices })
            c->setAlpha (alpha);
        width.slider.setTooltip (isVco ? "Pulse width (the chip's 12-bit duty cycle): used by the waveforms with pulse; 50 % is a square"
                                       : "Pulse width (duty cycle): 50 % is a square");
        // Controls that would do nothing are disabled (not just dimmed):
        //   unison: Detune / Blend / Curve need Voices > 1; Spread / Rand need more than one voice of any kind
        //   stack:  Pitches / Interval / Direction / Assign need the STACK switch on
        const bool on = t != params::TypeOff && ! isNoise;   // noise has no unison / stack
        const auto enable = [] (juce::Component& c, bool active)
        {
            c.setEnabled (active);
            c.setAlpha (active ? 1.0f : theme::disabledAlpha);
        };
        enable (voices, on);
        enable (stackOn, on);
        for (auto* c : std::initializer_list<juce::Component*> { &detune, &blend, &curve })
            enable (*c, on && uni);
        for (auto* c : std::initializer_list<juce::Component*> { &spread, &unisonPhase })
            enable (*c, on && (uni || stk));
        for (auto* c : std::initializer_list<juce::Component*> { &stack, &interval, &direction, &assign })
            enable (*c, on && stk);
        resized();
        repaint();
    }

    const int lanesOn = laneMask.mask();   // a lane that is off keeps its send but dims it
    const int lanesKey = lanesOn | (t == params::TypeOff ? 1 << 16 : 0);
    if (lanesKey != shownLanes)
    {
        shownLanes = lanesKey;
        for (int l = 0; l < kNumLanes; ++l)
            laneSends[(size_t) l]->setAlpha ((lanesOn >> l & 1) != 0 && t != params::TypeOff ? 1.0f : theme::disabledAlpha);
    }

    if (t == params::TypePhaseDist)
        pdOverview.refresh();

    if (t == params::TypeVco64)   // Ring pitch only does something with the ring on
    {
        const auto enableIf = [] (juce::Component& c, bool active)
        {
            if (c.isEnabled() != active)
            {
                c.setEnabled (active);
                c.setAlpha (active ? 1.0f : theme::disabledAlpha);
            }
        };
        const bool ringOn = raw (processor, params::keyId (slot, "vco64_ring")) > 0.5f;
        const bool fixed = juce::roundToInt (raw (processor, params::keyId (slot, "vco64_ring_mode"))) == 1;
        if (fixed != shownRingFixed)   // Track <-> Fixed: swap the knob
        {
            shownRingFixed = fixed;
            vcoRingSemis.setVisible (! fixed);
            vcoRingHz.setVisible (fixed);
        }
        enableIf (vcoRingSemis, ringOn);
        enableIf (vcoRingHz, ringOn);
        enableIf (vcoRingMode, ringOn);
        const bool vcoUni = juce::roundToInt (raw (processor, params::keyId (slot, "vco64_voices"))) > 1;   // Detune needs a copy
        enableIf (vcoDetune, vcoUni);
        const bool arpOn = juce::roundToInt (raw (processor, params::keyId (slot, "vco64_arp"))) != 0;
        enableIf (vcoArpSpeed, arpOn);
        if (arpOn != shownVcoArp)
        {
            shownVcoArp = arpOn;
            repaint (unisonArea.getUnion (stackArea));
        }
        if (vcoUni != shownVcoUnison)
        {
            shownVcoUnison = vcoUni;
            repaint (unisonArea.getUnion (stackArea));
        }
    }

    for (int w = 0; w < kNumWarpStages; ++w)   // a stage switched to another mode: show its matching controls
        if (juce::roundToInt (raw (processor, params::warpModeId (slot, w))) != warpRows[(size_t) w]->shownMode)
            layoutWarpRow (w);

    juce::String text;
    bool error = false;
    if (isFile)
    {
        const auto st = processor.slotStatus (slot, currentKind());
        const int chainSteps = juce::roundToInt (processor.chainValue (slot, params::ChSteps));
        source.setText (t == params::TypeWaveChain ? (st.regions > 0 ? juce::String (chainSteps) + (chainSteps == 1 ? " step" : " steps") : juce::String())
                                                   : juce::String (st.name),
                        t == params::TypeWaveChain                         ? "Build a chain..."
                                                : t == params::TypeWavetable     ? "Choose a wavetable..."
                                                : t == params::TypeMultisample ? "Choose a multisample (.sfz)..."
                                                : t == params::TypeSpectral || t == params::TypeGranular ? "Choose a sample or .sfz..."
                                                                               : "Choose a waveform...");
        if (st.loading)
            text = "Loading...";
        else if (! st.error.empty())
        {
            text = juce::String (st.error);
            error = true;
        }
        else if (t == params::TypeMultisample && st.regions > 0)
        {
            text = juce::String (st.regions) + (st.regions == 1 ? " region" : " regions");
            if (st.layers > 1)
                text << ", " << st.layers << " layers";
            if (st.velocityZones > 1)
                text << ", " << st.velocityZones << " velocity zones";
            text << "  -  volume from the oscillator's envelope";
            if (! st.warnings.empty())
                text << ". Not supported: " << juce::String (st.warnings.size()) << " opcodes";
        }
        else if (t == params::TypeMultisample)
            text = "Pick an .sfz from the presets folder or browse";
        else if (t == params::TypeSpectral && st.regions > 0)
            text = juce::String (st.regions > 1 ? juce::String (st.regions) + " zones resynthesised" : juce::String ("Resynthesised"))
                   + "  -  click the spectrum to draw lenses, Index is the scan Position";
        else if (t == params::TypeSpectral)
            text = "Any sample or .sfz becomes a playable texture: pick one, then click the spectrum";
        else if (t == params::TypeGranular && st.regions > 0)
            text = juce::String (st.regions > 1 ? juce::String (st.regions) + " zones as grains" : juce::String ("Grains"))
                   + "  -  click the waveform to edit, Index is the Position";
        else if (t == params::TypeGranular)
            text = "Any sample or .sfz becomes a cloud of grains: pick one, then click the preview";
        else if (t == params::TypeWaveChain && st.regions > 0)
            text = juce::String (st.regions) + (st.regions == 1 ? " sound" : " sounds") + " chained  -  click the chain to edit, Index is the start step";
        else if (t == params::TypeWaveChain)
            text = "Chain samples into rhythmic steps, pitched and fixed: click the preview to start";
        else if (st.numFrames > 1)
            text = juce::String (st.numFrames) + " frames  -  Index morphs between them";
        else if (st.numFrames == 1 && t == params::TypeWavetable)
        {
            text = "Only 1 frame: Index has nothing to move through. Pick a folder or multi-frame .wav";
            error = true;
        }
        else if (st.numFrames == 1)
            text = "Single cycle, band-limited";
        else
            text = "Pick from the presets folder or browse";
    }
    else if (t == params::TypeBasic)
    {
        const int m = juce::roundToInt (raw (processor, params::keyId (slot, "model")));
        text = m == 0 ? "Band-limited, alias-free up to 20 kHz"
                      : params::analogModels[m] + " character - the shape follows the pitch, alias-free";
    }
    else if (t == params::TypeCustom)
        text = "Custom wave. Press SCULPT on the preview to shape it";
    else if (t == params::TypePhysical)
    {
        const int ex = juce::roundToInt (raw (processor, params::keyId (slot, "phys_exciter")));
        const int rs = juce::roundToInt (raw (processor, params::keyId (slot, "phys_resonator")));
        text = params::physExciters[ex] + " into a " + params::physResonators[rs].toLowerCase()
               + (ex <= 1 ? ": fires at the note start, rings for Decay." : ": plays while the note is held.")
               + " Velocity hits harder.";
    }
    else if (t == params::TypePhaseDist)
    {
        const auto name = processor.pdVoiceName (slot);
        const auto ps = processor.pdSettings (slot);
        const int mode = juce::jlimit (0, kNumPdLineModes - 1, ps.lineMode);
        text = (name.isNotEmpty() ? name + ": " : juce::String ("Phase distortion: ")) + "line " + params::pdLineModes[mode] + ", "
               + params::pdWaves[juce::jlimit (0, kNumPdWaves - 1, ps.lines[mode == kPdLine2 ? 1 : 0].wave1)].toLowerCase()
               + ". The DCW envelope warps a sine into the wave; click the preview to edit, LOAD browses the library / sysex files.";
    }
    else if (t == params::TypeVco64)
        text = "C64-style chip oscillator (6581 DAC and combined waveforms), oversampled 2x..16x by pitch. "
               "Width is the pulse width; up to 3 unison voices.";
    else if (t == params::TypeNoise)
    {
        static const char* const blurbs[] = {
            "White: the same energy at every frequency.",
            "Pink: -3 dB per octave, equal energy in every octave.",
            "Arcade: C64 SID noise, an LFSR clocked at 16x the pitch.",
            "Brown: -6 dB per octave, a deep rumble.",
            "Blue: +3 dB per octave, thin and hissy.",
            "Dust: sparse random clicks; a higher rate makes them denser.",
            "Metallic: NES short-cycle noise, a buzz tuned to the note at Key Trk 100 %."
        };
        const int nt = juce::jlimit (0, (int) std::size (blurbs) - 1, juce::roundToInt (raw (processor, params::keyId (slot, "noise_type"))));
        text = juce::String (blurbs[nt]) + " Octave / Semi set the rate; Key Trk 0 keeps every note the same."
               + (warpPage ? " Warp: amplitude stages only." : "");
    }
    else if (t == params::TypeFm && processor.fmIsDx (slot))
    {
        static const char* const waves[] = { "triangle", "saw down", "saw up", "square", "sine", "S&H" };
        int fb = 0;
        for (int k = 0; k < params::kNumFmOps; ++k)
            for (int j = 0; j <= k; ++j)
                fb = juce::jmax (fb, dx7::feedbackFromCell (processor.fmRoute (slot, k, j)));
        const int pmd = juce::roundToInt (processor.fmVoiceValue (slot, params::FmvLfoPmd));
        const int amd = juce::roundToInt (processor.fmVoiceValue (slot, params::FmvLfoAmd));
        const auto engine = processor.fmModel (slot);
        if (engine != moder::FmChipModel::Classic6)
            text = params::fmModels[(int) engine] + " engine: the chip's envelopes, tables" + (engine == moder::FmChipModel::Pc ? ", waveforms" : "")
                   + " and LFO. Feedback " + juce::String (fb)
                   + (processor.fmVoiceValue (slot, params::FmvChCharacter) > 0.5f ? ", chip character on" : "")
                   + ". Right-click the voice to switch the engine model.";
        else
            text = "Voice mode (6-op classic): its envelopes, levels and scaling. Feedback " + juce::String (fb) + ", LFO "
                   + waves[juce::jlimit (0, 5, juce::roundToInt (processor.fmVoiceValue (slot, params::FmvLfoWave)))]
                   + (pmd > 0 || amd > 0 ? " (PMD " + juce::String (pmd) + ", AMD " + juce::String (amd) + ")" : juce::String (" (off)"));
    }
    else if (t == params::TypeFm)
        text = "Six operators, any routing: drag a matrix cell, OUT is heard, the diagonal is feedback. "
               "Click a row number to edit it.";
    else
        text = "Pick a generator to switch this slot on";

    if (text != statusText || error != statusIsError)
    {
        statusText = text;
        statusIsError = error;
        repaint (statusArea);
    }
}

void SlotCard::paint (juce::Graphics& g)
{
    auto b = getLocalBounds().toFloat().reduced (1.0f);
    const bool on = shownType != params::TypeOff;

    // Card body, tinted when active
    g.setColour (on ? accent.withAlpha (0.06f) : theme::grid.withAlpha (0.5f));
    g.fillRoundedRectangle (b, 12.0f);
    g.setColour (on ? accent.withAlpha (0.35f) : theme::panelBorder);
    g.drawRoundedRectangle (b, 12.0f, 1.2f);

    // LANES group: an inset panel holding the lane chips and their send knobs
    if (! lanesPanel.isEmpty())
    {
        const auto lp = lanesPanel.toFloat().reduced (0.5f);
        g.setColour (juce::Colours::white.withAlpha (on ? 0.55f : 0.35f));
        g.fillRoundedRectangle (lp, 8.0f);
        g.setColour (on ? accent.withAlpha (0.22f) : theme::panelBorder);
        g.drawRoundedRectangle (lp, 8.0f, 1.0f);
        g.setColour (theme::textMuted.withMultipliedAlpha (on ? 1.0f : theme::disabledAlpha));
        g.setFont (theme::font (10.5f, true));
        g.drawText ("VOICE LANES", lanesTitle, juce::Justification::centredLeft);
    }

    // Header: icon + name
    auto header = b.reduced (12.0f, 0.0f).removeFromTop (38.0f);
    auto icon = header.removeFromLeft (24.0f).withSizeKeepingCentre (22.0f, 13.0f);
    g.setColour (on ? accent : theme::textMuted);
    if (shownType == params::TypeBasic)
        ui::drawShapeIcon (g, (Waveform) juce::roundToInt (raw (processor, params::keyId (slot, "shape"))), icon);
    else if (shownType == params::TypeWavetable)
        ui::drawWavetableIcon (g, icon.expanded (2.0f, 4.0f), on ? accent : theme::textMuted);
    else
        ui::drawWaveformIcon (g, icon);

    header.removeFromLeft (8.0f);
    g.setColour (on ? theme::textStrong : theme::textMuted);
    g.setFont (theme::font (13.0f, true));
    g.drawText ("SLOT " + juce::String (params::keySlot (slot) + 1), header, juce::Justification::centredLeft);

    if (model.isVisible() || noiseKind.isVisible() || fmPreset.isVisible() || vcoWave.isVisible() || physExciter.isVisible() || pdLoad.isVisible())
    {
        g.setColour (theme::textMuted);
        g.setFont (theme::font (11.0f, true));
        g.drawText (noiseKind.isVisible() ? "NOISE" : fmPreset.isVisible() ? "ROUTING" : vcoWave.isVisible() ? "WAVE"
                    : physExciter.isVisible() ? "EXCITER" : pdLoad.isVisible() ? "VOICE" : "MODEL",
                    modelLabelArea, juce::Justification::centredRight);
    }
    if (physResonator.isVisible())
    {
        g.setColour (theme::textMuted);
        g.setFont (theme::font (10.0f, true));
        g.drawText ("RESONATOR", physResLabel, juce::Justification::centredLeft);
        g.drawText ("BRIDGE", physBridgeLabel, juce::Justification::centredLeft);
    }

    g.setFont (theme::font (11.0f));
    g.setColour (statusIsError ? juce::Colour (0xffe5484d) : theme::textMuted);
    g.drawFittedText (statusText, statusArea, juce::Justification::topLeft, 2, 0.9f);

    if ((isNoiseSlot() && ! warpPage) || (isFmSlot() && ! fmUnisonPage))
        return;

    // Unison and stack groups: tinted wells with a title, brighter when active
    auto well = [&] (juce::Rectangle<int> r, juce::Rectangle<int> title, const juce::String& name, const juce::String& hint, bool active)
    {
        const auto f = r.toFloat();
        g.setColour (theme::unison.withAlpha (on && active ? 0.08f : 0.03f));
        g.fillRoundedRectangle (f, 10.0f);
        g.setColour (theme::unison.withAlpha (on && active ? 0.4f : 0.15f));
        g.drawRoundedRectangle (f, 10.0f, 1.0f);

        auto t = title;
        g.setColour (on && active ? theme::unison : theme::textMuted);
        g.setFont (theme::font (11.5f, true));
        const float w = juce::GlyphArrangement::getStringWidth (theme::font (11.5f, true), name) + 8.0f;
        g.drawText (name, t.removeFromLeft ((int) w), juce::Justification::centredLeft);
        g.setColour (theme::textMuted.withMultipliedAlpha (0.85f));
        g.setFont (theme::font (10.5f));
        g.drawText (hint, t, juce::Justification::centredLeft);
    };
    if (warpPage && ! isFmSlot())
    {
        const bool active = on && shownWarp != 0;
        const auto f = warpArea.toFloat();
        g.setColour (accent.withAlpha (active ? 0.08f : 0.03f));
        g.fillRoundedRectangle (f, 10.0f);
        g.setColour (accent.withAlpha (active ? 0.4f : 0.15f));
        g.drawRoundedRectangle (f, 10.0f, 1.0f);
        g.setColour (active ? accent : theme::textMuted);
        g.setFont (theme::font (11.5f, true));
        g.drawText ("WARP", warpTitle, juce::Justification::centredLeft);
        g.setColour (theme::textMuted.withMultipliedAlpha (0.85f));
        g.setFont (theme::font (10.5f));
        g.drawText ("4 stages, applied in order", warpTitle.withTrimmedLeft (50), juce::Justification::centredLeft);
        if (params::kOversampleUserSelectable)
        {
            g.setColour (theme::textMuted);
            g.setFont (theme::font (10.0f, true));
            g.drawText ("OVERSAMPLE", oversampleLabel, juce::Justification::centredRight);
        }
        for (int w = 0; w < kNumWarpStages; ++w)
        {
            g.setColour ((shownWarp >> w & 1) != 0 ? accent : theme::textMuted);
            g.setFont (theme::font (11.0f, true));
            g.drawText (juce::String (w + 1), warpNumbers[(size_t) w], juce::Justification::centred);
        }
        return;
    }

    if (isPdSlot())   // the envelopes paint their own well
        return;
    if (isPhysicalSlot())   // its macros: one well over the band
    {
        const auto f = physArea.toFloat();
        const bool active = on;
        g.setColour (accent.withAlpha (active ? 0.08f : 0.03f));
        g.fillRoundedRectangle (f, 10.0f);
        g.setColour (accent.withAlpha (active ? 0.4f : 0.15f));
        g.drawRoundedRectangle (f, 10.0f, 1.0f);
        g.setColour (active ? accent : theme::textMuted);
        g.setFont (theme::font (11.5f, true));
        g.drawText ("RESONATOR", physTitle, juce::Justification::centredLeft);
        g.setColour (theme::textMuted.withMultipliedAlpha (0.85f));
        g.setFont (theme::font (10.5f));
        g.drawText ("all knobs are mod matrix destinations", physTitle.withTrimmedLeft (86), juce::Justification::centredLeft);
        return;
    }
    if (isVco64Slot())   // its own unison: one well over the band, no stack
    {
        well (vcoUnisonArea, vcoUnisonTitle, "UNISON + ARP",
              shownVcoArp ? "held notes, one voice" : shownVcoUnison ? "copies above / below" : "1 voice",
              shownVcoUnison || shownVcoArp);
        g.setColour (theme::textMuted.withMultipliedAlpha (shownType != params::TypeOff ? 1.0f : theme::disabledAlpha));
        g.setFont (theme::font (10.0f, true));
        g.drawText ("ARP", vcoArpLabel, juce::Justification::bottomLeft);
        return;
    }
    well (unisonArea, unisonTitle, "UNISON", shownUnison ? "detuned copies of the slot" : "turn Voices up to detune", shownUnison);
    well (stackArea, stackTitle, "STACK", shownStack ? "extra pitches" : "off", shownStack);

    static const char* const names[] = { "INTERVAL", "DIRECTION", "ASSIGN", "CURVE" };
    g.setFont (theme::font (10.0f, true));
    for (size_t i = 0; i < selectorLabels.size(); ++i)
    {
        const bool active = on && (i < 3 ? shownStack : shownUnison);
        g.setColour (theme::textMuted.withMultipliedAlpha (active ? 1.0f : theme::disabledAlpha));
        g.drawText (names[i], selectorLabels[i], i < 3 ? juce::Justification::centredLeft : juce::Justification::bottomLeft);
    }
}

void SlotCard::resized()
{
    auto b = getLocalBounds().reduced (12, 0);
    auto header = b.removeFromTop (38);
    groupTabs.setBounds (header.withTrimmedLeft (112).withWidth (132).withSizeKeepingCentre (132, 24));
    noiseTabs.setBounds (groupTabs.getBounds().withWidth (170));
    fmTabs.setBounds (groupTabs.getBounds().withWidth (170));
    type.setBounds (header.removeFromRight (110).withSizeKeepingCentre (110, 24));
    header.removeFromRight (8);
    model.setBounds (header.removeFromRight (92).withSizeKeepingCentre (92, 24));
    noiseKind.setBounds (model.getBounds());
    fmPreset.setBounds (model.getBounds());
    vcoWave.setBounds (model.getBounds().withLeft (model.getX() - 34));   // ("Tri + Saw + Pulse" is long)
    physExciter.setBounds (model.getBounds());
    pdLoad.setBounds (model.getBounds());
    header.removeFromRight (isVco64Slot() ? 40 : 6);
    modelLabelArea = header.removeFromRight (isFmSlot() ? 60 : 50);
    b.removeFromBottom (10);

    // Bottom: UNISON panel (left) and STACK panel (right), each with a title row
    auto groups = b.removeFromBottom (isNoiseSlot() || isFmSlot() ? juce::jmin (150, b.getHeight() * 11 / 20) : juce::jmin (124, b.getHeight() / 3));
    b.removeFromBottom (10);
    stackArea = groups.removeFromRight (juce::jmin (250, groups.getWidth() * 2 / 5));
    groups.removeFromRight (8);
    unisonArea = groups;
    warpArea = groups.getUnion (stackArea);
    {
        auto w = warpArea.reduced (8, 4);
        auto titleRow = w.removeFromTop (20);
        oversample.setBounds (titleRow.removeFromRight (64).withSizeKeepingCentre (64, 20));
        oversampleLabel = titleRow.removeFromRight (84);
        warpTitle = titleRow.withTrimmedLeft (4);
        const int rowH = w.getHeight() / kNumWarpStages;
        for (int i = 0; i < kNumWarpStages; ++i)
        {
            auto row = w.removeFromTop (rowH);
            warpNumbers[(size_t) i] = row.removeFromLeft (16);
            warpRows[(size_t) i]->mode.setBounds (row.removeFromLeft (130).withSizeKeepingCentre (130, juce::jmin (22, rowH - 2)));
            row.removeFromLeft (8);
            auto& wr = *warpRows[(size_t) i];
            wr.amount.setBounds (row.removeFromLeft (row.getWidth() * 11 / 20));
            row.removeFromLeft (8);
            wr.second.setBounds (row);
            wr.source.setBounds (row.withSizeKeepingCentre (row.getWidth(), juce::jmin (22, rowH - 2)));
        }
    }
    {
        auto u = unisonArea.reduced (8, 4);
        unisonTitle = u.removeFromTop (20).withTrimmedLeft (4);
        auto curveCol = u.removeFromRight (juce::jmin (96, u.getWidth() / 4));
        const int knobW = u.getWidth() / 5;
        for (auto* k : { &voices, &detune, &blend, &spread, &unisonPhase })
            k->setBounds (u.removeFromLeft (knobW));
        curveCol.reduce (0, 10);
        selectorLabels[3] = curveCol.removeFromTop (curveCol.getHeight() / 2).withTrimmedLeft (4);
        curve.setBounds (curveCol.removeFromTop (26).withSizeKeepingCentre (curveCol.getWidth(), 24));
    }
    {
        // VCO64: the table on the left (as wide as it can be), unison + arp in a compact well on the right:
        // Voices, Detune, the ARP mode (labelled, like the CURVE column) and its Speed
        auto band = unisonArea.getUnion (stackArea);
        vcoUnisonArea = band.removeFromRight (juce::jlimit (230, 300, band.getWidth() * 2 / 5));
        band.removeFromRight (8);
        vcoTable.setBounds (band);
        auto u = vcoUnisonArea.reduced (8, 4);
        vcoUnisonTitle = u.removeFromTop (20).withTrimmedLeft (4);
        const int knobW = juce::jmin (64, (u.getWidth() - 88) / 3);
        vcoVoices.setBounds (u.removeFromLeft (knobW));
        vcoDetune.setBounds (u.removeFromLeft (knobW));
        vcoArpSpeed.setBounds (u.removeFromRight (knobW));
        auto arpCol = u.reduced (2, 10);
        vcoArpLabel = arpCol.removeFromTop (arpCol.getHeight() / 2).withTrimmedLeft (4);
        vcoArp.setBounds (arpCol.removeFromTop (26).withSizeKeepingCentre (arpCol.getWidth(), 24));
    }
    pdOverview.setBounds (unisonArea.getUnion (stackArea));
    {
        // Physical: the macros across the whole band (the string ones after a small gap)
        physArea = unisonArea.getUnion (stackArea);
        auto u = physArea.reduced (8, 4);
        physTitle = u.removeFromTop (20).withTrimmedLeft (4);
        constexpr int gap = 12;
        const int knobW = juce::jmin (84, (u.getWidth() - gap) / 9);
        u = u.withSizeKeepingCentre (knobW * 9 + gap, u.getHeight());
        for (auto* k : { &physDecay, &physTone, &physPosition, &physMaterial, &physForce })
            k->setBounds (u.removeFromLeft (knobW));
        u.removeFromLeft (gap);
        for (auto* k : { &physBody, &physTension, &physCourses, &physSpread })
            k->setBounds (u.removeFromLeft (knobW));
    }
    {
        auto st = stackArea.reduced (8, 4);
        auto titleRow = st.removeFromTop (20);
        stackOn.setBounds (titleRow.removeFromRight (40));
        stackTitle = titleRow.withTrimmedLeft (4);
        stack.setBounds (st.removeFromLeft (juce::jmin (66, st.getWidth() / 3)));
        st.removeFromLeft (4);
        Selector* selectors[] = { &interval, &direction, &assign };
        const int rowH = st.getHeight() / 3;
        for (int i = 0; i < 3; ++i)
        {
            auto row = st.removeFromTop (rowH);
            selectorLabels[(size_t) i] = row.removeFromLeft (62);
            selectors[i]->setBounds (row.withSizeKeepingCentre (row.getWidth(), juce::jmin (24, rowH - 2)));
        }
    }

    if (isSampleLayout())
    {
        // Multisample / Spectral: the loader sits in the header beside the slot name, the key map gets the full width,
        // a one-line status under it, then the slot knobs (left) level with the LANES panel (right).
        source.setBounds (header.withTrimmedLeft (100).withSizeKeepingCentre (header.getWidth() - 100, 26));
        auto bottom = b.removeFromBottom (juce::jmin (92, b.getHeight() / 2));
        b.removeFromBottom (6);
        statusArea = b.removeFromBottom (16).withTrimmedLeft (2);
        b.removeFromBottom (4);
        preview.setBounds (b);

        auto knobs = bottom.removeFromLeft (juce::jmin (370, bottom.getWidth() * 3 / 5));
        bottom.removeFromLeft (12);
        lanesPanel = bottom;
        auto inner = lanesPanel.reduced (6, 4);
        lanesTitle = inner.removeFromTop (14).withTrimmedLeft (4);
        const int kw = juce::jmin (46, inner.getWidth() / kNumLanes);
        inner = inner.withSizeKeepingCentre (kw * kNumLanes, inner.getHeight());
        laneMask.setBounds (inner.getX(), inner.getY() - 1, inner.getWidth(), 16);
        auto lk = inner;
        for (auto& k : laneSends)
            k->setBounds (lk.removeFromLeft (kw).reduced (1, 0));

        const int knobW = knobs.getWidth() / 6;
        for (auto* k : { &level, &pan, &octave, &semitones, &phase })
            k->setBounds (knobs.removeFromLeft (knobW));
        width.setBounds (knobs.removeFromLeft (knobW));
        index.setBounds (phase.getBounds());   // Spectral: Position where a multisample has nothing
        sculpt.setBounds (getLocalBounds().reduced (12, 0).withTrimmedTop (38).withTrimmedBottom (10));
        return;
    }

    // Above: controls on the left (shapes / source, status, then the slot knobs), preview on the right
    auto left = b.removeFromLeft (juce::jmin (370, b.getWidth() * 3 / 5));
    b.removeFromLeft (12);
    {
        // LANES panel under the preview, level with the slot knobs: a chip (on / off) over each send knob
        const int h = juce::jmin (92, left.getHeight() / 2);
        lanesPanel = b.removeFromBottom (h);
        b.removeFromBottom (4);
        auto inner = lanesPanel.reduced (6, 4);
        lanesTitle = inner.removeFromTop (14).withTrimmedLeft (4);
        const int kw = juce::jmin (46, inner.getWidth() / kNumLanes);
        inner = inner.withSizeKeepingCentre (kw * kNumLanes, inner.getHeight());
        laneMask.setBounds (inner.getX(), inner.getY() - 1, inner.getWidth(), 16);
        auto knobs = inner;
        for (auto& k : laneSends)
            k->setBounds (knobs.removeFromLeft (kw).reduced (1, 0));
    }
    preview.setBounds (b);
    noiseWave.setBounds (b);
    noiseSpectrum.setBounds (warpArea);
    if (fmView != nullptr)
    {
        fmView->setBounds (b);
        fmOps->setBounds (warpArea);
    }
    sculpt.setBounds (getLocalBounds().reduced (12, 0).withTrimmedTop (38).withTrimmedBottom (10));   // covers the whole card body

    auto knobs = left.removeFromBottom (juce::jmin (92, left.getHeight() / 2));
    left.removeFromBottom (4);
    const int knobW = knobs.getWidth() / 6;
    for (auto* k : { &level, &pan, &octave, &semitones, &phase })
        k->setBounds (knobs.removeFromLeft (knobW));
    noiseTone.setBounds (phase.getBounds());
    fmAmount.setBounds (phase.getBounds());
    vcoRingSemis.setBounds (phase.getBounds());
    vcoRingHz.setBounds (phase.getBounds());
    pdWarp.setBounds (phase.getBounds());
    const auto fifth = knobs.removeFromLeft (knobW);
    width.setBounds (fifth);
    index.setBounds (fifth);
    noiseKeyTrack.setBounds (fifth);
    fmFeedback.setBounds (fifth);

    if (shape.isVisible())
    {
        shape.setBounds (left.removeFromTop (juce::jmin (60, left.getHeight() - 22)));
        left.removeFromTop (6);
    }
    else if (source.isVisible())
    {
        source.setBounds (left.removeFromTop (30));
        left.removeFromTop (8);
    }
    else if (dxPill != nullptr && dxPillShown)
    {
        dxPill->setBounds (left.removeFromTop (30));
        left.removeFromTop (8);
    }
    else if (physResonator.isVisible())
    {
        auto row = left.removeFromTop (26);
        physResLabel = row.removeFromLeft (76);
        physResonator.setBounds (row.removeFromLeft (110).withSizeKeepingCentre (110, 24));
        left.removeFromTop (4);
        row = left.removeFromTop (26);
        physBridgeLabel = row.removeFromLeft (76);
        physBridge.setBounds (row.removeFromLeft (110).withSizeKeepingCentre (110, 24));
        left.removeFromTop (6);
    }
    else if (pdEdit.isVisible())
    {
        pdEdit.setBounds (left.removeFromTop (28).withWidth (120));
        left.removeFromTop (6);
    }
    else if (vcoRing.isVisible())
    {
        auto row = left.removeFromTop (26);
        vcoRing.setBounds (row.removeFromLeft (110));
        row.removeFromLeft (6);
        vcoRingMode.setBounds (row.removeFromLeft (84).withSizeKeepingCentre (84, 24));
        left.removeFromTop (6);
    }
    statusArea = left;
}

// Which controls of a stage make sense for its mode: the amount is used by every mode, the second
// parameter by some, and the cross-slot modes use a source slot instead of a second parameter.
void SlotCard::layoutWarpRow (int stage)
{
    auto& row = *warpRows[(size_t) stage];
    const int m = juce::roundToInt (raw (processor, params::warpModeId (slot, stage)));
    const auto mode = (WarpMode) juce::jlimit (0, kNumWarpModes - 1, m);
    const bool on = mode != WarpMode::Off && (! isNoiseSlot() || warpWorksOnNoise (mode));   // a noise slot only runs some stages
    const bool useSource = warpUsesSource (mode);
    const bool useSecond = warpUsesSecond (mode);
    row.shownMode = m;
    const bool show = warpPage;
    row.amount.setVisible (show);
    row.amount.setEnabled (on);
    row.amount.setAlpha (on ? 1.0f : theme::disabledAlpha);
    row.second.setVisible (show && ! useSource);
    row.second.setEnabled (on && useSecond);
    row.second.setAlpha (on && useSecond ? 1.0f : theme::disabledAlpha);
    row.source.setVisible (show && useSource);
}

void SlotCard::openSculpt()
{
    processor.sculptFromSource (slot);   // no-op if the slot is Custom already
    sculpt.open();
    sculpt.setVisible (true);
    sculpt.toFront (false);
    if (onSculptChanged)
        onSculptChanged (true);
}

void SlotCard::closeSculpt()
{
    if (! sculpt.isVisible())
        return;
    sculpt.finish();   // bake the moods into the wave
    sculpt.setVisible (false);
    if (onSculptChanged)
        onSculptChanged (false);
}

void SlotCard::showPage (bool warp)
{
    warpPage = warp;
    groupTabs.setSelected (warp ? 1 : 0);   // (both strips follow the page whichever one was clicked)
    noiseTabs.setSelected (warp ? 1 : 0);
    for (auto* c : std::initializer_list<juce::Component*> { &voices, &detune, &blend, &spread, &unisonPhase, &curve,
                                                              &stack, &stackOn, &interval, &direction, &assign })
        c->setVisible (unisonShown());
    oversample.setVisible (warp && ! isNoiseSlot() && ! isFmSlot() && params::kOversampleUserSelectable);
    noiseSpectrum.setVisible (isNoiseSlot() && ! warp);
    for (int w = 0; w < kNumWarpStages; ++w)
    {
        warpRows[(size_t) w]->mode.setVisible (warp);
        warpRows[(size_t) w]->shownMode = -1;   // re-decide what else shows
        layoutWarpRow (w);
    }
    refresh();
    repaint();
}

// A noise slot has no unison or stack, and only some warp stages (the amplitude ones). Its bottom band is SPECTRUM | WARP:
// the preview shows the noise, the spectrum panel its spectrum.
// An FM slot has no warp: its bottom band is OPERATOR (the operator editor) | UNISON, the matrix takes the preview's place.
// A multisample slot has no warp either: its bottom band is the unison page alone, the preview shows its key map.
bool SlotCard::unisonShown() const
{
    return ! isNoiseSlot() && ! isVco64Slot() && ! isPhysicalSlot() && ! isPdSlot() && (isFmSlot() ? fmUnisonPage : ! warpPage);   // (VCO64: its own unison knobs)
}

void SlotCard::showFmPage (bool unison)
{
    fmUnisonPage = unison;
    fmTabs.setSelected (unison ? 1 : 0);
    applyNoiseLayout();
    refresh();
    repaint();
}

void SlotCard::applyNoiseLayout()
{
    const bool noise = isNoiseSlot();
    const bool fm = isFmSlot();
    const bool ms = isSampleLayout() || isVco64Slot() || isPhysicalSlot() || isPdSlot();   // (VCO64: no warp either, the unison page alone)
    if ((fm || ms) && warpPage)
    {
        warpPage = false;   // no warp page for FM, multisamples or VCO64 (switching back shows the unison page)
        groupTabs.setSelected (0);
        noiseTabs.setSelected (0);
    }
    groupTabs.setVisible (! noise && ! fm && ! ms);   // a multisample has only the unison page: no tabs
    fmTabs.setVisible (fm);
    noiseTabs.setVisible (noise);
    preview.setVisible (! noise && ! fm);
    noiseWave.setVisible (noise);
    noiseSpectrum.setVisible (noise && ! warpPage);
    if (fmView != nullptr)
    {
        fmView->setVisible (fm);
        fmOps->setVisible (fm && ! fmUnisonPage);
    }
    for (auto* c : std::initializer_list<juce::Component*> { &voices, &detune, &blend, &spread, &unisonPhase, &curve,
                                                              &stack, &stackOn, &interval, &direction, &assign })
        c->setVisible (unisonShown());
    oversample.setVisible (! noise && ! fm && warpPage && params::kOversampleUserSelectable);
    for (int w = 0; w < kNumWarpStages; ++w)
    {
        auto& mode = warpRows[(size_t) w]->mode;
        mode.setVisible (warpPage);
        for (int m = 0; m < kNumWarpModes; ++m)   // the stages that need a table are greyed out for noise
            mode.setItemEnabled (m + 1, ! noise || m == 0 || warpWorksOnNoise ((WarpMode) m));
        layoutWarpRow (w);
    }
}

void SlotCard::buildSourceMenu (ModerProcessor::SourceKind kind, juce::PopupMenu& menu, std::vector<juce::File>& targets)
{
    const bool spectral = kind == ModerProcessor::SourceKind::Spectral || kind == ModerProcessor::SourceKind::Granular;
    const bool multisample = kind == ModerProcessor::SourceKind::Multisample || spectral;   // Spectral: the .sfz tree (and Browse for audio)
    const auto root = multisample ? ModerProcessor::multisampleRoot() : ModerProcessor::wavetableRoot();
    const auto tree = library->get (root);

    if (tree == nullptr)
        menu.addItem (-1, "Scanning the library...", false);
    else if (! tree->subs.empty() || ! tree->files.empty())
    {
        if (multisample)
        {
            addMultisampleMenu (menu, *tree, targets);
            juce::PopupMenu shots;   // the one-shots live beside Multisamples; offered as their own submenu
            if (const auto shotTree = library->get (ModerProcessor::oneShotRoot()))
                addMultisampleMenu (shots, *shotTree, targets);
            if (shots.getNumItems() > 0)
                menu.addSubMenu ("OneShots", shots);
        }
        else if (kind == ModerProcessor::SourceKind::Wavetable)
            addWavetableMenu (menu, *tree, targets, 0);
        else
            addWaveformMenu (menu, *tree, targets);
    }
    else
        menu.addItem (-1, (multisample ? "No multisamples at " : "No wavetables at ") + root.getFullPathName(), false);
}

void SlotCard::stepSource (int dir)
{
    const auto kind = currentKind();
    if (kind == ModerProcessor::SourceKind::WaveChain)
        return;   // a chain has many sources, managed in its editor

    // The same list, in the same order, as the source menu.
    std::vector<juce::File> targets;
    juce::PopupMenu unused;
    buildSourceMenu (kind, unused, targets);
    if (targets.empty())
        return;

    const auto current = processor.slotSource (slot, kind);
    const auto it = std::find (targets.begin(), targets.end(), current);
    const int n = (int) targets.size();
    const int next = it == targets.end() ? (dir > 0 ? 0 : n - 1)                        // not from the library: start at an end
                                         : ((int) (it - targets.begin()) + dir + n) % n;  // wrap around
    processor.setSlotSource (slot, kind, targets[(size_t) next]);
}

void SlotCard::showSourceMenu()
{
    const auto kind = currentKind();
    if (kind == ModerProcessor::SourceKind::WaveChain)
    {
        showWaveChainEditor (*this, processor, slot);   // a chain has many sources: they are managed in its editor
        return;
    }
    auto targets = std::make_shared<std::vector<juce::File>>();
    juce::PopupMenu menu;
    buildSourceMenu (kind, menu, *targets);

    menu.addSeparator();
    menu.addItem (kBrowseId, "Browse...");
    menu.addItem (kClearId, "Clear", processor.slotSource (slot, kind) != juce::File {});

    juce::Component::SafePointer<SlotCard> safe (this);
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&source), [safe, targets, kind] (int result)
    {
        if (safe == nullptr || result == 0)
            return;
        if (result == kBrowseId)
            safe->browse (kind);
        else if (result == kClearId)
            safe->processor.setSlotSource (safe->slot, kind, {});
        else if (result > 0 && result <= (int) targets->size())
            safe->processor.setSlotSource (safe->slot, kind, (*targets)[(size_t) result - 1]);
    });
}

void SlotCard::browse (ModerProcessor::SourceKind kind)
{
    const bool wavetable = kind == ModerProcessor::SourceKind::Wavetable;
    const bool multisample = kind == ModerProcessor::SourceKind::Multisample;
    const bool spectral = kind == ModerProcessor::SourceKind::Spectral || kind == ModerProcessor::SourceKind::Granular;
    auto start = processor.slotSource (slot, kind);
    if (start == juce::File {})
        start = multisample || spectral ? ModerProcessor::multisampleRoot() : ModerProcessor::wavetableRoot();

    chooser = std::make_unique<juce::FileChooser> (spectral ? "Choose a sample or a multisample (.sfz)"
                                                   : multisample ? "Choose a multisample (.sfz)"
                                                   : wavetable ? "Choose a wavetable (.wav or folder)" : "Choose a single-cycle waveform",
                                                   start, spectral ? "*.wav;*.aif;*.aiff;*.flac;*.ogg;*.sfz" : multisample ? "*.sfz" : "*.wav");
    auto flags = juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles;
    if (wavetable)
        flags |= juce::FileBrowserComponent::canSelectDirectories;

    juce::Component::SafePointer<SlotCard> safe (this);
    chooser->launchAsync (flags, [safe, kind] (const juce::FileChooser& fc)
    {
        if (safe == nullptr)
            return;
        if (const auto file = fc.getResult(); file != juce::File {})
            safe->processor.setSlotSource (safe->slot, kind, file);
    });
}

//==============================================================================
OscPanel::OscPanel (ModerProcessor& p, int o)
    : processor (p),
      osc (o),
      display (p, o),
      stage(),
      tabs ([] { juce::StringArray l; for (int s = 1; s <= kNumGeneratorSlots; ++s) l.add (juce::String (s)); return l; }(),
            [] { std::vector<juce::Colour> c; for (int s = 0; s < kNumGeneratorSlots; ++s) c.push_back (ui::slotAccent (s)); return c; }()),
      ampEnv (p.state(), params::oscAmpEnvId (o), theme::env,
              "Amp envelope: the envelope shaping this oscillator's volume. Its amount is the volume; route velocity "
              "to it for velocity response. None: full volume while the voice plays"),
      octave (p.state(), params::oscId (o, "octave"), "Octave", theme::pitch),
      semi   (p.state(), params::oscId (o, "semi"),   "Step",   theme::pitch),
      fine   (p.state(), params::oscId (o, "fine"),   "Fine",   theme::pitch),
      macroCard (p)
{
    addAndMakeVisible (macroCard);
    addAndMakeVisible (display);
    addChildComponent (stage);
    addAndMakeVisible (tabs);
    for (int s = 0; s < kNumGeneratorSlots; ++s)
    {
        cards.push_back (std::make_unique<SlotCard> (p, params::slotKey (o, s)));
        addChildComponent (*cards.back());
        cards.back()->onSculptChanged = [this, s] (bool on)
        {
            // Locked onto the slot until DONE: no switching slots, the big stage replaces the overview
            sculpting = on;
            tabs.setInterceptsMouseClicks (! on, ! on);
            tabs.setAlpha (on ? 0.4f : 1.0f);
            display.setVisible (! on);
            stage.setVisible (on);
            for (auto* k : { &octave, &semi, &fine })
                k->setVisible (! on);
            ampEnv.setVisible (! on);
            stage.attach (on ? &cards[(size_t) s]->sculptEditor() : nullptr);
            resized();
        };
    }
    for (auto* k : { &octave, &semi, &fine })
    {
        // Inline knobs (like Glide): the name is painted on the left, the value sits right of the dial
        k->label.setVisible (false);
        k->slider.setTextBoxStyle (juce::Slider::TextBoxRight, false, 54, 16);
        addAndMakeVisible (k);
    }

    addAndMakeVisible (ampEnv);

    tabs.onChange = [this] (int i) { showSlot (i); };
    tabs.monitorCount = kNumGeneratorSlots;
    tabs.onMonitor = [this] (int s, int action)
    {
        using M = ModerProcessor::Monitor;
        if (action == 2)
            for (int i = 0; i < kNumGeneratorSlots; ++i) { processor.setMonitor (M::Mute, osc - 1, i, false); processor.setMonitor (M::Solo, osc - 1, i, false); }
        else
        {
            const M m = action == 0 ? M::Mute : M::Solo;
            processor.setMonitor (m, osc - 1, s, ! processor.monitor (m, osc - 1, s));
        }
        timerCallback();
    };
    tabs.setTooltip ("Slots. M / S: mute / solo (also right-click, Alt-click, Alt+Shift-click)");
    showSlot (0);
    timerCallback();
    startTimerHz (10);
}

void OscPanel::showSlot (int s)
{
    for (int i = 0; i < (int) cards.size(); ++i)
        cards[(size_t) i]->setVisible (i == s);
    timerCallback();
    if (s < (int) cards.size())
        cards[(size_t) s]->refresh();
}

void OscPanel::timerCallback()
{
    // Dot on tabs whose slot is switched on
    for (int s = 0; s < kNumGeneratorSlots; ++s)
    {
        const bool on = juce::roundToInt (raw (processor, params::keyId (params::slotKey (osc, s), "type"))) != params::TypeOff;
        tabs.setBadge (s, on, ui::slotAccent (s));
    }
    for (int s = 0; s < kNumGeneratorSlots; ++s)
        tabs.setMonitorState (s, processor.monitor (ModerProcessor::Monitor::Mute, osc - 1, s),
                              processor.monitor (ModerProcessor::Monitor::Solo, osc - 1, s), processor.monitorSilenced (osc - 1, s));
    if (tabs.getSelected() < (int) cards.size())
        cards[(size_t) tabs.getSelected()]->refresh();
}

bool OscPanel::anySlotOn (ModerProcessor& p, int osc)
{
    for (int s = 0; s < kNumGeneratorSlots; ++s)
        if (juce::roundToInt (raw (p, params::keyId (params::slotKey (osc, s), "type"))) != params::TypeOff)
            return true;
    return false;
}

void OscPanel::paint (juce::Graphics& g)
{
    if (sculpting)
        return;
    g.setColour (theme::textMuted);
    g.setFont (theme::font (10.5f, true));
    const char* names[] = { "AMP", "OCTAVE", "STEP", "FINE" };
    for (size_t i = 0; i < pitchLabels.size(); ++i)
        g.drawText (names[i], pitchLabels[i], juce::Justification::centredRight);
}

void OscPanel::resized()
{
    auto b = getLocalBounds().reduced (18, 0);
    b.removeFromTop (titleHeight);
    b.removeFromBottom (14);

    macroCard.setBounds (b.removeFromBottom (112));
    b.removeFromBottom (14);

    // While sculpting, the stage takes the room the (covered) slot card does not need
    const int cardNeeds = 262;
    const int baseH = juce::jlimit (90, 130, b.getHeight() - 412);
    const int extra = sculpting ? juce::jlimit (0, 200, b.getHeight() - baseH - 12 - 30 - 10 - cardNeeds) : 0;
    auto displayArea = b.removeFromTop (baseH + extra);
    stage.setBounds (displayArea);   // the full row: the pitch column is hidden while sculpting

    // The oscillator's amp envelope and pitch: a column right of the display (selector, then inline knobs)
    auto pitch = displayArea.removeFromRight (140);
    displayArea.removeFromRight (10);
    display.setBounds (displayArea);
    {
        auto row = pitch.removeFromTop (24);
        pitchLabels[0] = row.removeFromLeft (50);
        row.removeFromLeft (8);
        ampEnv.setBounds (row);
        pitch.removeFromTop (2);
    }
    const int rowH = pitch.getHeight() / 3;
    Knob* knobs[] = { &octave, &semi, &fine };
    for (size_t i = 0; i < 3; ++i)
    {
        auto row = pitch.removeFromTop (rowH);
        pitchLabels[i + 1] = row.removeFromLeft (50);
        row.removeFromLeft (4);
        const int dial = juce::jmin (36, rowH - 4);
        knobs[i]->setBounds (row.withWidth (dial + 54).withSizeKeepingCentre (dial + 54, dial).withTrimmedTop (-14));
    }

    b.removeFromTop (12);
    tabs.setBounds (b.removeFromTop (30));
    b.removeFromTop (10);
    for (auto& c : cards)
        c->setBounds (b);
}

//==============================================================================
OscPanel::MacroCard::MacroCard (ModerProcessor& p) : processor (p)
{
    for (int m = 0; m < params::kNumMacros; ++m)
    {
        auto k = std::make_unique<Knob> (p.state(), params::macroId (m), juce::String(), theme::macro);
        k->label.setVisible (false);
        k->slider.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
        k->slider.onValueChange = [this, m]
        {
            if ((size_t) m < valueAreas.size())
                repaint (valueAreas[(size_t) m]);
        };
        addAndMakeVisible (*k);
        knobs.push_back (std::move (k));

        // The name: a handle that drags the macro onto a knob, and renames it
        auto h = std::make_unique<ModSourceHandle>();
        h->setSource (static_cast<int> (moder::macroModSource (m)), p.macroName (m));
        h->setCompact (true);
        h->setLeftAligned (true);
        h->setTooltip ("Macro " + juce::String (m + 1) + ": drag onto a knob to modulate it. Double-click or right-click to rename.");
        h->onDoubleClick = [this, m] { startRename (m); };
        h->onMenu = [this, m] { showMenu (m); };
        addAndMakeVisible (*h);
        handles.push_back (std::move (h));
    }
    valueAreas.resize (knobs.size());

    editor.setFont (theme::font (12.5f, true));
    editor.setInputRestrictions (params::kMacroNameMaxLength);
    editor.setJustification (juce::Justification::centredLeft);
    editor.setIndents (4, 0);
    editor.setColour (juce::TextEditor::backgroundColourId, theme::panel);
    editor.setColour (juce::TextEditor::textColourId, theme::textStrong);
    editor.setColour (juce::TextEditor::outlineColourId, theme::macro.withAlpha (0.6f));
    editor.setColour (juce::TextEditor::focusedOutlineColourId, theme::macro);
    editor.setColour (juce::TextEditor::highlightColourId, theme::macro.withAlpha (0.25f));
    auto finish = [this] (bool commit)
    {
        if (renaming < 0)
            return;
        const int m = std::exchange (renaming, -1);
        editor.setVisible (false);
        if (commit)
            processor.setMacroName (m, editor.getText());
        timerCallback();
    };
    editor.onReturnKey = [finish] { finish (true); };
    editor.onFocusLost = [finish] { finish (true); };
    editor.onEscapeKey = [finish] { finish (false); };
    addChildComponent (editor);

    startTimerHz (4);
}

void OscPanel::MacroCard::timerCallback()
{
    for (size_t m = 0; m < handles.size(); ++m)
        handles[m]->setText (processor.macroName ((int) m));
}

void OscPanel::MacroCard::startRename (int m)
{
    if (m < 0 || m >= (int) handles.size())
        return;
    renaming = m;
    editor.setText (processor.macroHasName (m) ? processor.macroName (m) : juce::String(), juce::dontSendNotification);
    editor.setTextToShowWhenEmpty ("Macro " + juce::String (m + 1), theme::textMuted);
    editor.setBounds (handles[(size_t) m]->getBounds().withSizeKeepingCentre (handles[(size_t) m]->getWidth(), 22));
    editor.setVisible (true);
    editor.toFront (false);
    editor.grabKeyboardFocus();
    editor.selectAll();
}

void OscPanel::MacroCard::showMenu (int m)
{
    juce::PopupMenu menu;
    menu.addSectionHeader (processor.macroName (m));
    menu.addItem (1, "Rename...");
    menu.addItem (2, "Reset name", processor.macroHasName (m));
    juce::Component::SafePointer<MacroCard> safe (this);
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (handles[(size_t) m].get()), [safe, m] (int id)
    {
        if (safe == nullptr)
            return;
        if (id == 1)
            safe->startRename (m);
        else if (id == 2)
        {
            safe->processor.setMacroName (m, {});
            safe->timerCallback();
        }
    });
}

void OscPanel::MacroCard::paint (juce::Graphics& g)
{
    const auto b = getLocalBounds().toFloat().reduced (1.0f);
    g.setColour (theme::macro.withAlpha (0.06f));
    g.fillRoundedRectangle (b, 12.0f);
    g.setColour (theme::macro.withAlpha (0.35f));
    g.drawRoundedRectangle (b, 12.0f, 1.2f);
    g.setColour (theme::textMuted);
    g.setFont (theme::font (10.5f, true));
    g.drawText ("MACROS", getLocalBounds().reduced (12, 0).removeFromTop (22), juce::Justification::centredLeft);

    g.setFont (theme::font (10.5f));
    for (size_t m = 0; m < knobs.size(); ++m)
    {
        auto& s = knobs[m]->slider;
        g.drawText (s.getTextFromValue (s.getValue()), valueAreas[m], juce::Justification::centredLeft);
    }
}

void OscPanel::MacroCard::resized()
{
    // 2 rows x 4 cells: knob | name over value
    auto b = getLocalBounds().reduced (10, 0);
    b.removeFromTop (22);   // title
    b.removeFromBottom (6);
    constexpr int cols = 4;
    const int rowH = b.getHeight() / 2, colW = b.getWidth() / cols;
    for (size_t m = 0; m < knobs.size(); ++m)
    {
        auto cell = juce::Rectangle<int> (b.getX() + (int) (m % cols) * colW, b.getY() + (int) (m / cols) * rowH, colW, rowH);
        const int dial = juce::jmin (36, rowH - 2);
        auto dialArea = cell.removeFromLeft (dial).withSizeKeepingCentre (dial, dial);
        knobs[m]->setBounds (dialArea.withTrimmedTop (-14));   // (its hidden name row sits above)
        cell.removeFromLeft (8);
        cell.removeFromRight (6);
        auto text = cell.withSizeKeepingCentre (cell.getWidth(), 36);
        handles[m]->setBounds (text.removeFromTop (20));
        valueAreas[m] = text.withTrimmedLeft (13);   // under the name, past the socket dot
    }
    if (renaming >= 0)
        editor.setBounds (handles[(size_t) renaming]->getBounds().withSizeKeepingCentre (handles[(size_t) renaming]->getWidth(), 22));
}

} // namespace moder
