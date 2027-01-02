#pragma once

#include <functional>

#include <juce_gui_basics/juce_gui_basics.h>

#include "../PluginProcessor.h"
#include "GranularEditor.h"
#include "WaveChainEditor.h"

#include <array>
#include <memory>

namespace moder
{

/** Snapshot of what one slot plays, as the displays need it. */
struct SlotView
{
    std::shared_ptr<const Wavetable> table;   // nullptr = silent
    const AnalogTable* analog = nullptr;      // Basic slot with a non-ideal model
    int type = 0;
    float index = 0.0f, level = 0.0f, pan = 0.0f;
    float liveIndex = -1.0f;                  // index after modulation in the newest voice; -1 = unmodulated
    int octave = 0;
    float phase = 0.0f;
    float pulseWidth = 0.0f;                  // > 0 only for a Basic pulse
    WarpStack warp;
    int unison = 1;
    float detune = 0.0f, blend = 1.0f, spread = 0.0f;
    int stack = 0, interval = 0, direction = 0, assign = 0, curve = 0;
    bool fm = false;                          // an FM slot: drawn from fmSet (operators at full envelope)
    FmSettings fmSet;
    std::shared_ptr<const Multisample> multisample;   // a Multisample slot's loaded instrument: the preview draws its key map
    std::shared_ptr<const SpectralSource> spectral;   // a Spectral slot's analysed source: the preview draws its spectrogram
    std::shared_ptr<const WaveChain> waveChain;       // a WaveChain slot's loaded sounds: the preview draws its steps
    std::shared_ptr<const GranularSource> granular;   // a Granular slot's loaded sound: the preview draws its waveform and grains
    bool vco = false;                         // a VCO64 slot: drawn from vcoSet (one voice) at vcoWidth
    Vco64Settings vcoSet;
    float vcoWidth = 0.5f;
    bool physical = false;                    // a Physical slot: the preview renders its response (no single cycle)
    PhysicalSettings physSet;
    bool pd = false;                          // a phase distortion slot: drawn from pdSet at its peak DCW (+ pdWarp)
    PdSettings pdSet;
    float pdWarp = 0.0f;

    UnisonSettings unisonSettings() const noexcept
    {
        UnisonSettings u;
        u.voices = unison;
        u.detuneCents = detune;
        u.blend = blend;
        u.spread = spread;
        u.stack = stack;
        u.interval = (StackInterval) interval;
        u.direction = (StackDirection) direction;
        u.assign = (StackAssign) assign;
        u.curve = (DetuneCurve) curve;
        return u;
    }

    bool sounding() const noexcept { return (table != nullptr || fm || vco || pd) && level > 0.0f; }

    /** Display gain: a pulse (saw - shifted saw) peaks at max(2w, 2 - 2w); scale it back to +-1. */
    float displayScale() const noexcept
    {
        return pulseWidth > 0.0f ? 1.0f / juce::jmax (2.0f * pulseWidth, 2.0f - 2.0f * pulseWidth) : 1.0f;
    }

    /** Pitch the displays draw analog models at: 110 Hz, moved by the slot octave. */
    double displayHz() const noexcept { return kModelRefHz * std::exp2 ((double) octave); }

    /** The slot's value at base-oscillator phase t (in base cycles, any range). */
    float valueAt (double t, double extraPhase = 0.0) const { return valueAtIndex (index, t, extraPhase); }
    float valueAtIndex (float idx, double t, double extraPhase = 0.0) const;
    bool indexModulated() const noexcept { return liveIndex >= 0.0f && std::abs (liveIndex - index) > 1.0e-3f; }

    bool operator== (const SlotView& o) const noexcept
    {
        return table == o.table && analog == o.analog && type == o.type && octave == o.octave && unison == o.unison
            && juce::exactlyEqual (index, o.index) && juce::exactlyEqual (liveIndex, o.liveIndex) && juce::exactlyEqual (level, o.level) && juce::exactlyEqual (pan, o.pan)
            && juce::exactlyEqual (phase, o.phase) && juce::exactlyEqual (pulseWidth, o.pulseWidth)
            && warp.mode == o.warp.mode && warp.amount == o.warp.amount
            && warp.second == o.warp.second && warp.src == o.warp.src
            && juce::exactlyEqual (detune, o.detune) && juce::exactlyEqual (blend, o.blend)
            && juce::exactlyEqual (spread, o.spread) && stack == o.stack && interval == o.interval
            && direction == o.direction && assign == o.assign && curve == o.curve && fm == o.fm && (! fm || sameFm (o))
            && multisample == o.multisample && spectral == o.spectral && waveChain == o.waveChain
            && granular == o.granular && vco == o.vco && physical == o.physical
            && pd == o.pd && (! pd || (pdSet == o.pdSet && juce::exactlyEqual (pdWarp, o.pdWarp)))
            && (! physical || (physSet.exciter == o.physSet.exciter && physSet.resonator == o.physSet.resonator
                               && juce::exactlyEqual (physSet.decay, o.physSet.decay) && juce::exactlyEqual (physSet.tone, o.physSet.tone)
                               && juce::exactlyEqual (physSet.position, o.physSet.position)
                               && juce::exactlyEqual (physSet.material, o.physSet.material)
                               && juce::exactlyEqual (physSet.force, o.physSet.force)))
            && (! vco || (vcoSet.wave == o.vcoSet.wave && vcoSet.ring == o.vcoSet.ring
                          && juce::exactlyEqual (vcoSet.ringSemis, o.vcoSet.ringSemis) && juce::exactlyEqual (vcoWidth, o.vcoWidth)
                          && vcoSet.ringFixed == o.vcoSet.ringFixed && juce::exactlyEqual (vcoSet.ringHz, o.vcoSet.ringHz)));
    }

private:
    bool sameFm (const SlotView& o) const noexcept
    {
        const auto& a = fmSet;
        const auto& b = o.fmSet;
        if (a.mod != b.mod || a.out != b.out || ! juce::exactlyEqual (a.amount, b.amount) || ! juce::exactlyEqual (a.feedback, b.feedback))
            return false;
        for (size_t k = 0; k < a.ops.size(); ++k)
            if (! juce::exactlyEqual (a.ops[k].ratio, b.ops[k].ratio) || ! juce::exactlyEqual (a.ops[k].level, b.ops[k].level)
                || a.ops[k].fixed != b.ops[k].fixed || ! juce::exactlyEqual (a.ops[k].fixedHz, b.ops[k].fixedHz)
                || ! juce::exactlyEqual (a.ops[k].detuneCents, b.ops[k].detuneCents))
                return false;
        return true;
    }
};

SlotView readSlot (ModerProcessor& processor, int slotKey);

/** The oscillator's output over two cycles (more when a slot plays octaves down) (aptum's wave display): each sounding slot faintly in its
    own colour, and their level-weighted mix as a gradient line. All slots share one phase, so this
    is exactly the shape the voices produce (before the envelope). */
class WaveDisplay final : public juce::Component, private juce::Timer
{
public:
    WaveDisplay (ModerProcessor&, int osc);   // osc 1..8
    ~WaveDisplay() override { stopTimer(); }

    void paint (juce::Graphics&) override;
    void update();   // re-read parameters / sources, repaint if anything changed

private:
    void timerCallback() override { if (isShowing()) update(); }

    ModerProcessor& processor;
    const int osc;
    std::array<SlotView, kNumGeneratorSlots> slots;
    std::array<float, 3> tuning { 0.0f, 0.0f, 0.0f };
};

/** One slot's source: a filled single cycle, or for wavetables a receding stack of frames with the
    current (morphed) frame highlighted. */
class SlotPreview final : public juce::Component, private juce::Timer
{
public:
    SlotPreview (ModerProcessor&, int slot);
    ~SlotPreview() override { stopTimer(); }

    void paint (juce::Graphics&) override;
    void update();

    std::function<void()> onSculpt;   // set by the owner; called from the SCULPT pill

    void mouseDown (const juce::MouseEvent&) override;
    void mouseMove (const juce::MouseEvent&) override;

private:
    void timerCallback() override { if (isShowing()) update(); }
    void paintContent (juce::Graphics&);
    void paintKeyMap (juce::Graphics&);                 // a Multisample slot: its regions over keys and velocities
    void paintSpectral (juce::Graphics&);               // a Spectral slot: its spectrogram, lenses and scan heads
    void paintWaveChain (juce::Graphics&);              // a WaveChain slot: its steps and playheads
    void paintGranular (juce::Graphics&);               // a Granular slot: its waveform, loop, heads and grains
    void paintPhysical (juce::Graphics&);               // a Physical slot: the envelope of one rendered note
    bool hasSculpt() const { return view.type != params::TypeMultisample && view.type != params::TypeSpectral && ! isWaveChain() && ! isGranular() && ! view.vco && ! view.physical && ! view.pd; }
    bool isSpectral() const { return view.type == params::TypeSpectral; }   // a click opens the spectral editor
    bool isWaveChain() const { return view.type == params::TypeWaveChain; } // a click opens the chain editor
    bool isGranular() const { return view.type == params::TypeGranular; }   // a click opens the granular editor
    bool isMultisample() const { return view.type == params::TypeMultisample; }   // a click opens the zone editor
    bool isPd() const { return view.pd; }                                         // a click opens the phase distortion editor
    juce::Rectangle<float> sculptButton() const { return { 16.0f, 16.0f, 68.0f, 24.0f }; }

    ModerProcessor& processor;
    const int slot;
    SlotView view;
    juce::Image spectralImage;                          // cached for view.spectral's first zone
    const SpectralFrames* spectralImageOf = nullptr;
    ChainThumbnails chainThumbs;
    GrainPeaks grainPeaks;
    std::vector<float> physPeaks;                       // view.physSet's rendered note: peak per column (cached)
    PhysicalSettings physPeaksOf;
    bool physPeaksValid = false;
};

} // namespace moder
