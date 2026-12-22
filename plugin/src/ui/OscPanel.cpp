#include "OscPanel.h"
#include "Theme.h"
#include "../Parameters.h"

namespace moder
{

namespace
{
    constexpr int kOsc = 1;
    constexpr int titleHeight = 40;
    constexpr int kBrowseId = 1'000'000;
    constexpr int kClearId = 1'000'001;

    juce::Array<juce::File> sortedChildren (const juce::File& dir, int what, const juce::String& pattern = "*")
    {
        auto files = dir.findChildFiles (what, false, pattern);
        files.sort();
        return files;
    }

    juce::Array<juce::File> wavFiles (const juce::File& dir)
    {
        return sortedChildren (dir, juce::File::findFiles, "*.wav;*.WAV");
    }

    // Waveform mode: mirrors the folder tree; every .wav is an item. Each item's id indexes `targets` (id - 1).
    void addWaveformMenu (juce::PopupMenu& menu, const juce::File& dir, std::vector<juce::File>& targets, int depth)
    {
        if (depth < 6)
            for (const auto& sub : sortedChildren (dir, juce::File::findDirectories))
            {
                juce::PopupMenu subMenu;
                addWaveformMenu (subMenu, sub, targets, depth + 1);
                if (subMenu.getNumItems() > 0)
                    menu.addSubMenu (sub.getFileName(), subMenu);
            }

        for (const auto& f : wavFiles (dir))
        {
            targets.push_back (f);
            menu.addItem ((int) targets.size(), f.getFileNameWithoutExtension());
        }
    }

    // Wavetable mode: a folder of single cycles is itself a wavetable (one frame per file), so folders
    // are the items. Only real multi-frame .wav files are listed as files (single cycles would be one
    // frame: Index would have nothing to move through).
    bool isMultiFrameWav (const juce::File& f)
    {
        constexpr juce::int64 singleCycleMaxBytes = 2048 * 4 * 2 + 4096;   // < two 2048-sample frames of stereo 16-bit (+ chunks)
        return f.getSize() > singleCycleMaxBytes && wavetableFrameCount (f.getFullPathName().toStdString()) > 1;
    }

    void addWavetableMenu (juce::PopupMenu& menu, const juce::File& dir, std::vector<juce::File>& targets, int depth)
    {
        const auto wavs = wavFiles (dir);
        const auto subs = sortedChildren (dir, juce::File::findDirectories);

        if (depth > 0 && wavs.size() > 1 && ! subs.isEmpty())
        {
            targets.push_back (dir);
            menu.addItem ((int) targets.size(), "This folder  -  " + juce::String (wavs.size()) + " frames");
            menu.addSeparator();
        }

        if (depth < 6)
            for (const auto& sub : subs)
            {
                const auto subWavs = wavFiles (sub);
                const bool hasSubdirs = ! sortedChildren (sub, juce::File::findDirectories).isEmpty();
                const bool hasMultiFrame = std::any_of (subWavs.begin(), subWavs.end(), isMultiFrameWav);

                if (! hasSubdirs && ! hasMultiFrame)
                {
                    // Plain folder of single cycles: pick it directly
                    if (subWavs.size() > 1)
                    {
                        targets.push_back (sub);
                        menu.addItem ((int) targets.size(), sub.getFileName() + "  -  " + juce::String (subWavs.size()) + " frames");
                    }
                    continue;
                }

                juce::PopupMenu subMenu;
                addWavetableMenu (subMenu, sub, targets, depth + 1);
                if (subMenu.getNumItems() > 0)
                    menu.addSubMenu (sub.getFileName(), subMenu);
            }

        for (const auto& f : wavs)
            if (isMultiFrameWav (f))
            {
                targets.push_back (f);
                menu.addItem ((int) targets.size(), f.getFileNameWithoutExtension()
                                                        + "  -  " + juce::String (wavetableFrameCount (f.getFullPathName().toStdString())) + " frames");
            }
    }

    float raw (ModerProcessor& p, const juce::String& id) { return p.state().getRawParameterValue (id)->load(); }
}

//==============================================================================
SlotCard::SlotCard (ModerProcessor& p, int s)
    : processor (p),
      slot (s),
      accent (ui::slotAccent (s)),
      type (p.state(), params::slotId (kOsc, s, "type"), ui::slotAccent (s), "Generator: off, basic shape, single-cycle waveform or wavetable"),
      model (p.state(), params::slotId (kOsc, s, "model"), ui::slotAccent (s),
             "Analog character: Ideal, or a model of a classic VCO / DCO (shape changes with pitch, like the hardware)"),
      noiseKind (p.state(), params::slotId (kOsc, s, "noise_type"), ui::slotAccent (s),
                 "White / Pink / Brown / Blue: random points (Pink, Brown: darker; Blue: brighter). Arcade: C64 SID noise. "
                 "Dust: sparse clicks. Metallic: NES short-cycle noise, a harsh pitched buzz"),
      shape (p.state(), params::slotId (kOsc, s, "shape"), ui::slotAccent (s)),
      source (ui::slotAccent (s)),
      preview (p, s),
      noiseWave (p, s, NoiseView::Mode::Wave),
      noiseSpectrum (p, s, NoiseView::Mode::Spectrum),
      sculpt (p, s, ui::slotAccent (s)),
      level (p.state(), params::slotId (kOsc, s, "level"), "Level", ui::slotAccent (s)),
      pan (p.state(), params::slotId (kOsc, s, "pan"), "Pan", ui::slotAccent (s)),
      octave (p.state(), params::slotId (kOsc, s, "octave"), "Octave", ui::slotAccent (s)),
      semitones (p.state(), params::slotId (kOsc, s, "semitones"), "Semi", ui::slotAccent (s)),
      phase (p.state(), params::slotId (kOsc, s, "phase"), "Phase", ui::slotAccent (s)),
      width (p.state(), params::slotId (kOsc, s, "width"), "Width", ui::slotAccent (s)),
      index (p.state(), params::slotId (kOsc, s, "index"), "Index", ui::slotAccent (s)),
      noiseTone (p.state(), params::slotId (kOsc, s, "noise_tone"), "Tone", ui::slotAccent (s)),
      noiseKeyTrack (p.state(), params::slotId (kOsc, s, "noise_keytrack"), "Key Trk", ui::slotAccent (s)),
      voices (p.state(), params::slotId (kOsc, s, "unison"), "Voices", theme::unison),
      detune (p.state(), params::slotId (kOsc, s, "detune"), "Detune", theme::unison),
      blend (p.state(), params::slotId (kOsc, s, "blend"), "Blend", theme::unison),
      spread (p.state(), params::slotId (kOsc, s, "spread"), "Spread", theme::unison),
      stack (p.state(), params::slotId (kOsc, s, "stack"), "Pitches", theme::unison),
      unisonPhase (p.state(), params::slotId (kOsc, s, "unison_phase"), "Rand", theme::unison),
      interval (p.state(), params::slotId (kOsc, s, "stack_interval"), theme::unison,
                "Stack pitches: octaves, octaves + fifths or a chord (root, then each stack step adds the next pitch)"),
      direction (p.state(), params::slotId (kOsc, s, "stack_direction"), theme::unison,
                 "Stack up from the note, down from it, or centred around it (each step adds a pitch above and below)"),
      assign (p.state(), params::slotId (kOsc, s, "stack_assign"), theme::unison,
              "Which voices get which stack pitch: Outward = centre root, outer voices highest; Alternate = cycle "
              "walking out from the centre; Low > High = pitch rises left to right; Scatter = fixed random deal"),
      curve (p.state(), params::slotId (kOsc, s, "detune_curve"), theme::unison,
             "Detune spacing: Linear; Super = inner voices close, outer far; Inverse = the opposite; Random = fixed random"),
      groupTabs (juce::StringArray { "UNISON", "WARP" }, { theme::unison, ui::slotAccent (s) }),
      noiseTabs (juce::StringArray { "SPECTRUM", "WARP" }, { ui::slotAccent (s), ui::slotAccent (s) }),
      oversample (p.state(), params::slotId (kOsc, s, "oversample"), ui::slotAccent (s),
                  "Oversampling while a warp is on: higher = less aliasing, more CPU (every unison / stack voice of this slot). "
                  "Auto picks it from the pitch played: low notes need far less than high ones")
{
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
        p.state(), params::slotId (kOsc, s, "stack_on"), stackOn);
    addAndMakeVisible (stackOn);
    addChildComponent (width);
    addChildComponent (index);

    source.onClick = [this] { showSourceMenu(); };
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

SlotCard::WarpRow::WarpRow (juce::AudioProcessorValueTreeState& state, int slot, int stage, juce::Colour colour)
    : mode (state, params::warpModeId (kOsc, slot, stage), colour,
            "Modifier " + juce::String (stage + 1) + ". Spectral modes rebuild the table (baked in the background), phase modes bend "
            "the phase before the table is read, amplitude modes shape the value that was read. Within each kind the stages "
            "apply in order; the kinds apply in that order too"),
      source (state, params::warpSourceId (kOsc, slot, stage), colour,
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
    amountAttachment = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment> (state, params::warpAmountId (kOsc, slot, stage), amount);
    secondAttachment = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment> (state, params::warpSecondId (kOsc, slot, stage), second);
}

int SlotCard::currentType() const
{
    return juce::roundToInt (raw (processor, params::slotId (kOsc, slot, "type")));
}

ModerProcessor::SourceKind SlotCard::currentKind() const
{
    return currentType() == params::TypeWavetable ? ModerProcessor::SourceKind::Wavetable : ModerProcessor::SourceKind::Waveform;
}

void SlotCard::refresh()
{
    const int t = currentType();
    if (t != params::TypeCustom && sculpt.isVisible())   // the type was changed away from under the editor
        closeSculpt();
    const bool isFile = t == params::TypeWaveform || t == params::TypeWavetable;
    const int sh = juce::roundToInt (raw (processor, params::slotId (kOsc, slot, "shape")));
    const bool uni = juce::roundToInt (raw (processor, params::slotId (kOsc, slot, "unison"))) > 1;
    const bool stk = raw (processor, params::slotId (kOsc, slot, "stack_on")) > 0.5f;
    int wm = 0;   // which stages are on, as a bit set (also what the controls' enabled state depends on)
    for (int w = 0; w < kNumWarpStages; ++w)
        if (juce::roundToInt (raw (processor, params::warpModeId (kOsc, slot, w))) != 0)
            wm |= 1 << w;
    groupTabs.setBadge (0, warpPage && (uni || stk), theme::unison);
    groupTabs.setBadge (1, ! warpPage && wm != 0, accent);
    noiseTabs.setBadge (1, ! warpPage && wm != 0, accent);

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
        applyNoiseLayout();
        shape.setVisible (t == params::TypeBasic);
        model.setVisible (t == params::TypeBasic);
        noiseKind.setVisible (isNoise);
        noiseTone.setVisible (isNoise);
        noiseKeyTrack.setVisible (isNoise);
        phase.setVisible (! isNoise);
        octave.slider.setTooltip (isNoise ? "Noise rate in octaves, on top of Key Track (plain steps, no phase lock: noise has its own clock)"
                                          : "Slot octave: plays at 2^octave times the oscillator pitch, locked to the shared phase");
        semitones.slider.setTooltip (isNoise ? "Noise rate in semitones, on top of the octave"
                                             : "Slot semitones above the octave, in just intonation (exact ratios, so the slot stays phase-locked to the others)");
        source.setVisible (isFile);
        width.setVisible (t == params::TypeBasic && sh == params::ShapePulse);
        index.setVisible (t == params::TypeWavetable || customFrames > 1);   // a Custom table sweeps with Index too
        const float alpha = t == params::TypeOff ? theme::disabledAlpha : 1.0f;
        for (auto* c : std::initializer_list<juce::Component*> { &level, &pan, &octave, &semitones, &phase, &width, &index, &noiseTone, &noiseKeyTrack, &preview, &voices })
            c->setAlpha (alpha);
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

    for (int w = 0; w < kNumWarpStages; ++w)   // a stage switched to another mode: show its matching controls
        if (juce::roundToInt (raw (processor, params::warpModeId (kOsc, slot, w))) != warpRows[(size_t) w]->shownMode)
            layoutWarpRow (w);

    juce::String text;
    bool error = false;
    if (isFile)
    {
        const auto st = processor.slotStatus (slot, currentKind());
        source.setText (juce::String (st.name), t == params::TypeWavetable ? "Choose a wavetable..." : "Choose a waveform...");
        if (st.loading)
            text = "Loading...";
        else if (! st.error.empty())
        {
            text = juce::String (st.error);
            error = true;
        }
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
        const int m = juce::roundToInt (raw (processor, params::slotId (kOsc, slot, "model")));
        text = m == 0 ? "Band-limited, alias-free up to 20 kHz"
                      : params::analogModels[m] + " character - the shape follows the pitch, alias-free";
    }
    else if (t == params::TypeCustom)
        text = "Custom wave. Press SCULPT on the preview to shape it";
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
        const int nt = juce::jlimit (0, (int) std::size (blurbs) - 1, juce::roundToInt (raw (processor, params::slotId (kOsc, slot, "noise_type"))));
        text = juce::String (blurbs[nt]) + " Octave / Semi set the rate; Key Trk 0 keeps every note the same."
               + (warpPage ? " Warp: amplitude stages only." : "");
    }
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

    // Header: icon + name
    auto header = b.reduced (12.0f, 0.0f).removeFromTop (38.0f);
    auto icon = header.removeFromLeft (24.0f).withSizeKeepingCentre (22.0f, 13.0f);
    g.setColour (on ? accent : theme::textMuted);
    if (shownType == params::TypeBasic)
        ui::drawShapeIcon (g, (Waveform) juce::roundToInt (raw (processor, params::slotId (kOsc, slot, "shape"))), icon);
    else if (shownType == params::TypeWavetable)
        ui::drawWavetableIcon (g, icon.expanded (2.0f, 4.0f), on ? accent : theme::textMuted);
    else
        ui::drawWaveformIcon (g, icon);

    header.removeFromLeft (8.0f);
    g.setColour (on ? theme::textStrong : theme::textMuted);
    g.setFont (theme::font (13.0f, true));
    g.drawText ("SLOT " + juce::String (slot + 1), header, juce::Justification::centredLeft);

    if (model.isVisible() || noiseKind.isVisible())
    {
        g.setColour (theme::textMuted);
        g.setFont (theme::font (11.0f, true));
        g.drawText (noiseKind.isVisible() ? "NOISE" : "MODEL", modelLabelArea, juce::Justification::centredRight);
    }

    g.setFont (theme::font (11.0f));
    g.setColour (statusIsError ? juce::Colour (0xffe5484d) : theme::textMuted);
    g.drawFittedText (statusText, statusArea, juce::Justification::topLeft, 2, 0.9f);

    if (isNoiseSlot() && ! warpPage)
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
    if (warpPage)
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
    groupTabs.setBounds (header.withTrimmedLeft (112).withWidth (150).withSizeKeepingCentre (150, 24));
    noiseTabs.setBounds (groupTabs.getBounds().withWidth (170));
    type.setBounds (header.removeFromRight (124).withSizeKeepingCentre (124, 24));
    header.removeFromRight (12);
    model.setBounds (header.removeFromRight (136).withSizeKeepingCentre (136, 24));
    noiseKind.setBounds (model.getBounds());
    header.removeFromRight (8);
    modelLabelArea = header.removeFromRight (52);
    b.removeFromBottom (10);

    // Bottom: UNISON panel (left) and STACK panel (right), each with a title row
    auto groups = b.removeFromBottom (isNoiseSlot() ? juce::jmin (150, b.getHeight() * 11 / 20) : juce::jmin (124, b.getHeight() / 3));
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

    // Above: controls on the left (shapes / source, status, then the slot knobs), preview on the right
    auto left = b.removeFromLeft (juce::jmin (370, b.getWidth() * 3 / 5));
    b.removeFromLeft (12);
    preview.setBounds (b);
    noiseWave.setBounds (b);
    noiseSpectrum.setBounds (warpArea);
    sculpt.setBounds (getLocalBounds().reduced (12, 0).withTrimmedTop (38).withTrimmedBottom (10));   // covers the whole card body

    auto knobs = left.removeFromBottom (juce::jmin (92, left.getHeight() / 2));
    left.removeFromBottom (4);
    const int knobW = knobs.getWidth() / 6;
    for (auto* k : { &level, &pan, &octave, &semitones, &phase })
        k->setBounds (knobs.removeFromLeft (knobW));
    noiseTone.setBounds (phase.getBounds());
    const auto fifth = knobs.removeFromLeft (knobW);
    width.setBounds (fifth);
    index.setBounds (fifth);
    noiseKeyTrack.setBounds (fifth);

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
    statusArea = left;
}

// Which controls of a stage make sense for its mode: the amount is used by every mode, the second
// parameter by some, and the cross-slot modes use a source slot instead of a second parameter.
void SlotCard::layoutWarpRow (int stage)
{
    auto& row = *warpRows[(size_t) stage];
    const int m = juce::roundToInt (raw (processor, params::warpModeId (kOsc, slot, stage)));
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
        c->setVisible (! warp && ! isNoiseSlot());
    oversample.setVisible (warp && ! isNoiseSlot() && params::kOversampleUserSelectable);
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
void SlotCard::applyNoiseLayout()
{
    const bool noise = isNoiseSlot();
    groupTabs.setVisible (! noise);
    noiseTabs.setVisible (noise);
    preview.setVisible (! noise);
    noiseWave.setVisible (noise);
    noiseSpectrum.setVisible (noise && ! warpPage);
    for (auto* c : std::initializer_list<juce::Component*> { &voices, &detune, &blend, &spread, &unisonPhase, &curve,
                                                              &stack, &stackOn, &interval, &direction, &assign })
        c->setVisible (! noise && ! warpPage);
    oversample.setVisible (! noise && warpPage && params::kOversampleUserSelectable);
    for (int w = 0; w < kNumWarpStages; ++w)
    {
        auto& mode = warpRows[(size_t) w]->mode;
        mode.setVisible (warpPage);
        for (int m = 0; m < kNumWarpModes; ++m)   // the stages that need a table are greyed out for noise
            mode.setItemEnabled (m + 1, ! noise || m == 0 || warpWorksOnNoise ((WarpMode) m));
        layoutWarpRow (w);
    }
}

void SlotCard::showSourceMenu()
{
    const auto kind = currentKind();
    const auto root = ModerProcessor::presetRoot();

    auto targets = std::make_shared<std::vector<juce::File>>();
    juce::PopupMenu menu;
    if (root.isDirectory())
    {
        if (kind == ModerProcessor::SourceKind::Wavetable)
            addWavetableMenu (menu, root, *targets, 0);
        else
            addWaveformMenu (menu, root, *targets, 0);
    }
    else
        menu.addItem (-1, "No presets at " + root.getFullPathName(), false);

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
    auto start = processor.slotSource (slot, kind);
    if (start == juce::File {})
        start = ModerProcessor::presetRoot();

    chooser = std::make_unique<juce::FileChooser> (wavetable ? "Choose a wavetable (.wav or folder)" : "Choose a single-cycle waveform",
                                                   start, "*.wav");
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
OscPanel::OscPanel (ModerProcessor& p)
    : processor (p),
      display (p),
      stage(),
      tabs ([] { juce::StringArray l; for (int s = 1; s <= kNumGeneratorSlots; ++s) l.add (juce::String (s)); return l; }(),
            [] { std::vector<juce::Colour> c; for (int s = 0; s < kNumGeneratorSlots; ++s) c.push_back (ui::slotAccent (s)); return c; }()),
      octave (p.state(), params::oscId (kOsc, "octave"), "Octave", theme::pitch),
      semi   (p.state(), params::oscId (kOsc, "semi"),   "Step",   theme::pitch),
      fine   (p.state(), params::oscId (kOsc, "fine"),   "Fine",   theme::pitch),
      master (p.state(), params::masterLevel,             "Master", theme::master)
{
    addAndMakeVisible (display);
    addChildComponent (stage);
    addAndMakeVisible (tabs);
    for (int s = 0; s < kNumGeneratorSlots; ++s)
    {
        cards.push_back (std::make_unique<SlotCard> (p, s));
        addChildComponent (*cards.back());
        cards.back()->onSculptChanged = [this, s] (bool on)
        {
            // Locked onto the slot until DONE: no switching slots, the big stage replaces the overview
            sculpting = on;
            tabs.setInterceptsMouseClicks (! on, ! on);
            tabs.setAlpha (on ? 0.4f : 1.0f);
            display.setVisible (! on);
            stage.setVisible (on);
            stage.attach (on ? &cards[(size_t) s]->sculptEditor() : nullptr);
            resized();
        };
    }
    for (auto* k : { &octave, &semi, &fine, &master })
        addAndMakeVisible (k);

    tabs.onChange = [this] (int i) { showSlot (i); };
    showSlot (0);
    timerCallback();
    startTimerHz (10);
}

void OscPanel::showSlot (int s)
{
    for (int i = 0; i < (int) cards.size(); ++i)
        cards[(size_t) i]->setVisible (i == s);
    cards[(size_t) s]->refresh();
}

void OscPanel::timerCallback()
{
    // Dot on tabs whose slot is switched on
    for (int s = 0; s < kNumGeneratorSlots; ++s)
    {
        const bool on = juce::roundToInt (raw (processor, params::slotId (kOsc, s, "type"))) != params::TypeOff;
        tabs.setBadge (s, on, ui::slotAccent (s));
    }
    cards[(size_t) tabs.getSelected()]->refresh();
}

void OscPanel::resized()
{
    auto b = getLocalBounds().reduced (18, 0);
    b.removeFromTop (titleHeight);
    b.removeFromBottom (14);

    auto knobRow = b.removeFromBottom (96);
    b.removeFromBottom (14);

    // While sculpting, the stage takes the room the (covered) slot card does not need
    const int cardNeeds = 262;
    const int baseH = juce::jlimit (90, 130, b.getHeight() - 412);
    const int extra = sculpting ? juce::jlimit (0, 200, b.getHeight() - baseH - 12 - 30 - 10 - cardNeeds) : 0;
    const auto displayArea = b.removeFromTop (baseH + extra);
    display.setBounds (displayArea);
    stage.setBounds (displayArea);
    b.removeFromTop (12);
    tabs.setBounds (b.removeFromTop (30));
    b.removeFromTop (10);
    for (auto& c : cards)
        c->setBounds (b);

    const int knobW = 84;
    for (auto* k : { &octave, &semi, &fine })
        k->setBounds (knobRow.removeFromLeft (knobW).reduced (2, 0));
    master.setBounds (knobRow.removeFromRight (knobW).reduced (2, 0));
}

} // namespace moder
