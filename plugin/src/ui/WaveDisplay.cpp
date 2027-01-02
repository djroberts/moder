#include "WaveDisplay.h"
#include "PdEditor.h"
#include "Theme.h"
#include "Widgets.h"
#include "SpectralEditor.h"
#include "ZoneEditor.h"
#include "../Parameters.h"

namespace moder
{

namespace
{

    float raw (ModerProcessor& p, const juce::String& id)
    {
        return p.state().getRawParameterValue (id)->load();
    }

    void drawBackground (juce::Graphics& g, juce::Rectangle<float> area, juce::Rectangle<float> plot, int verticals)
    {
        g.setColour (theme::grid.withAlpha (0.55f));
        g.fillRoundedRectangle (area, 12.0f);

        g.setColour (theme::panelBorder);
        for (int i = 1; i < verticals; ++i)
        {
            const float x = plot.getX() + plot.getWidth() * (float) i / (float) verticals;
            g.drawVerticalLine ((int) x, plot.getY(), plot.getBottom());
        }
        g.setColour (theme::textMuted.withAlpha (0.35f));
        g.drawHorizontalLine ((int) plot.getCentreY(), plot.getX(), plot.getRight());
    }

    void drawBadge (juce::Graphics& g, juce::Rectangle<float> badge, const juce::String& text, juce::Colour c)
    {
        g.setColour (theme::panel.withAlpha (0.92f));
        g.fillRoundedRectangle (badge, badge.getHeight() * 0.5f);
        g.setColour (c.withAlpha (0.12f));
        g.fillRoundedRectangle (badge, badge.getHeight() * 0.5f);
        g.setColour (c);
        g.setFont (theme::font (11.0f, true));
        g.drawText (text, badge, juce::Justification::centred);
    }
}

/** The live modulation offset (normalised) of a destination in the newest voice; false when nothing modulates it. */
static bool liveModOffset (ModerProcessor& p, const juce::String& destId, float& offset)
{
    auto& s = p.state();
    bool found = false;
    for (int m = 0; m < params::kNumModSlots; ++m)
        if (s.getRawParameterValue (params::modId (m, "on"))->load() > 0.5f
            && juce::roundToInt (s.getRawParameterValue (params::modId (m, "src"))->load()) != 0
            && p.modDest (m) == destId)
        {
            offset = p.uiVoices().modOffset[(size_t) m].load (std::memory_order_relaxed);   // the destination's sum
            found = true;
        }
    return found;
}

SlotView readSlot (ModerProcessor& p, int slot)
{
    SlotView v;
    v.type = juce::roundToInt (raw (p, params::keyId (slot, "type")));
    v.index = raw (p, params::keyId (slot, "index"));
    if (float off = 0.0f; liveModOffset (p, params::keyId (slot, "index"), off))
        v.liveIndex = juce::jlimit (0.0f, 1.0f, v.index + off);
    v.level = raw (p, params::keyId (slot, "level"));
    v.table = p.slotTableForDisplay (slot);
    v.analog = p.slotAnalogForDisplay (slot);
    v.pan = raw (p, params::keyId (slot, "pan"));
    v.octave = juce::roundToInt (raw (p, params::keyId (slot, "octave")));
    v.phase = raw (p, params::keyId (slot, "phase"));
    if (v.type == params::TypeBasic && juce::roundToInt (raw (p, params::keyId (slot, "shape"))) == params::ShapePulse)
        v.pulseWidth = raw (p, params::keyId (slot, "width"));
    for (int w = 0; w < kNumWarpStages; ++w)
    {
        v.warp.mode[(size_t) w] = (WarpMode) juce::jlimit (0, kNumWarpModes - 1, juce::roundToInt (raw (p, params::warpModeId (slot, w))));
        v.warp.amount[(size_t) w] = raw (p, params::warpAmountId (slot, w));
        v.warp.second[(size_t) w] = raw (p, params::warpSecondId (slot, w));
        v.warp.src[(size_t) w] = juce::roundToInt (raw (p, params::warpSourceId (slot, w)));
    }
    if (auto baked = p.slotBakedForDisplay (slot))   // spectral stages: show the baked table (the pulse is baked in)
    {
        v.table = baked;
        v.analog = nullptr;
        v.pulseWidth = 0.0f;
    }
    v.unison = juce::roundToInt (raw (p, params::keyId (slot, "unison")));
    v.detune = raw (p, params::keyId (slot, "detune"));
    v.blend = raw (p, params::keyId (slot, "blend"));
    v.spread = raw (p, params::keyId (slot, "spread"));
    v.stack = raw (p, params::keyId (slot, "stack_on")) > 0.5f
                  ? juce::roundToInt (raw (p, params::keyId (slot, "stack"))) : 0;
    v.interval = juce::roundToInt (raw (p, params::keyId (slot, "stack_interval")));
    v.direction = juce::roundToInt (raw (p, params::keyId (slot, "stack_direction")));
    v.assign = juce::roundToInt (raw (p, params::keyId (slot, "stack_assign")));
    v.curve = juce::roundToInt (raw (p, params::keyId (slot, "detune_curve")));
    if (v.type == params::TypeSpectral)
    {
        v.spectral = p.slotSpectralForDisplay (slot);
        v.table = nullptr;
        v.analog = nullptr;
        v.warp = {};
    }
    if (v.type == params::TypeGranular)
    {
        v.granular = p.slotGranularForDisplay (slot);
        v.table = nullptr;
        v.analog = nullptr;
        v.warp = {};
    }
    if (v.type == params::TypeWaveChain)
    {
        v.waveChain = p.slotWaveChainForDisplay (slot);
        v.table = nullptr;
        v.analog = nullptr;
        v.warp = {};
    }
    if (v.type == params::TypeMultisample)
    {
        v.multisample = p.slotMultisampleForDisplay (slot);
        v.table = nullptr;
        v.analog = nullptr;
        v.warp = {};
    }
    if (v.type == params::TypeFm)
    {
        v.fm = true;
        v.fmSet = p.fmSettings (slot);
        v.table = nullptr;
        v.analog = nullptr;
        v.pulseWidth = 0.0f;
        v.phase = 0.0f;
        v.unison = 1;
        v.stack = 0;
        v.warp = {};
    }
    if (v.type == params::TypePhysical)
    {
        v.physical = true;
        v.physSet.exciter = (PhysExciter) juce::jlimit (0, kNumPhysExciters - 1, juce::roundToInt (raw (p, params::keyId (slot, "phys_exciter"))));
        v.physSet.resonator = (PhysResonator) juce::jlimit (0, kNumPhysResonators - 1, juce::roundToInt (raw (p, params::keyId (slot, "phys_resonator"))));
        v.physSet.decay = raw (p, params::keyId (slot, "phys_decay"));
        v.physSet.tone = raw (p, params::keyId (slot, "phys_tone"));
        v.physSet.position = raw (p, params::keyId (slot, "phys_position"));
        v.physSet.material = raw (p, params::keyId (slot, "phys_material"));
        v.physSet.force = raw (p, params::keyId (slot, "phys_force"));
        v.physSet.body = raw (p, params::keyId (slot, "phys_body"));
        v.physSet.tension = raw (p, params::keyId (slot, "phys_tension"));
        v.physSet.spread = raw (p, params::keyId (slot, "phys_spread"));
        v.physSet.bridge = (PhysBridge) juce::jlimit (0, kNumPhysBridges - 1, juce::roundToInt (raw (p, params::keyId (slot, "phys_bridge"))));
        v.physSet.courses = juce::jlimit (1, kMaxPhysCourses, juce::roundToInt (raw (p, params::keyId (slot, "phys_courses"))));
        v.table = nullptr;
        v.analog = nullptr;
        v.pulseWidth = 0.0f;
        v.phase = 0.0f;
        v.unison = 1;
        v.stack = 0;
        v.warp = {};
    }
    if (v.type == params::TypeVco64)
    {
        v.vco = true;
        v.vcoSet.wave = juce::jlimit (1, kNumVco64Waves, juce::roundToInt (raw (p, params::keyId (slot, "vco64_wave"))) + 1);
        v.vcoSet.ring = raw (p, params::keyId (slot, "vco64_ring")) > 0.5f;
        v.vcoSet.ringSemis = raw (p, params::keyId (slot, "vco64_ring_semis"));
        v.vcoSet.ringFixed = juce::roundToInt (raw (p, params::keyId (slot, "vco64_ring_mode"))) == 1;
        v.vcoSet.ringHz = raw (p, params::keyId (slot, "vco64_ring_hz"));
        v.vcoWidth = raw (p, params::keyId (slot, "width"));
        v.table = nullptr;
        v.analog = nullptr;
        v.pulseWidth = 0.0f;
        v.phase = 0.0f;
        // its own unison (the copies above / below) drawn like the slot's: no blend, no spread
        v.unison = juce::jlimit (1, params::kVco64MaxVoices, juce::roundToInt (raw (p, params::keyId (slot, "vco64_voices"))));
        v.detune = raw (p, params::keyId (slot, "vco64_detune")) * 100.0f;
        v.blend = 1.0f;
        v.spread = 0.0f;
        v.curve = 0;
        v.stack = 0;
        v.warp = {};
    }
    if (v.type == params::TypePhaseDist)
    {
        v.pd = true;
        v.pdSet = p.pdSettings (slot);
        v.pdWarp = raw (p, params::keyId (slot, "pd_warp"));
        v.table = nullptr;
        v.analog = nullptr;
        v.pulseWidth = 0.0f;
        v.phase = 0.0f;
        v.unison = 1;
        v.stack = 0;
        v.warp = {};
    }
    return v;
}

// An FM slot's value with every operator at the top of its envelope. Feedback is the loop's settled value
// (a few passes through the operators), so the picture is close to what plays once the note has started.
static float fmValueAt (const FmSettings& fs, double ph, double displayHz)
{
    std::array<float, kNumFmOps> out {}, prev {};
    float y = 0.0f;
    for (int pass = 0; pass < 4; ++pass)
    {
        y = 0.0f;
        for (int k = kNumFmOps - 1; k >= 0; --k)
        {
            const auto& op = fs.ops[(size_t) k];
            const auto ks = (size_t) k;
            if (op.level <= 0.0f)
            {
                out[ks] = 0.0f;
                continue;
            }
            const double ratio = (op.fixed ? (double) op.fixedHz / displayHz : (double) op.ratio) * std::exp2 ((double) op.detuneCents / 1200.0);
            float m = 0.0f;
            for (size_t q = 0; q < out.size(); ++q)
                if (q != ks)
                    m += out[q] * fs.mod[ks][q];
            double pm = (double) m * kFmIndexTurns * (double) fs.amount;
            pm += (double) (out[ks] + prev[ks]) * kFmFeedbackTurns * 0.5 * (double) fs.feedback * (double) fs.mod[ks][ks];
            prev[ks] = out[ks];
            out[ks] = sinTurns (ph * ratio + pm) * op.level;
            y += out[ks] * fs.out[ks];
        }
    }
    return y;
}

float SlotView::valueAtIndex (float idx, double t, double extraPhase) const
{
    if (fm)
    {
        const double ph = t * std::exp2 ((double) octave) + extraPhase;
        return fmValueAt (fmSet, ph, displayHz());
    }
    if (vco)
        return vco64::valueAt (vcoSet, t * std::exp2 ((double) octave) + extraPhase, vcoWidth, displayHz());
    if (pd)
        return (float) pd::displayValue (pdSet, t * std::exp2 ((double) octave) + extraPhase, pdWarp);
    if (table == nullptr)
        return 0.0f;
    double ph = t * std::exp2 ((double) octave) + (double) phase + extraPhase;
    ph -= std::floor (ph);
    return ui::sampleSlot (*table, idx, ph, pulseWidth, analog, displayHz(), warp.active() ? &warp : nullptr);
}

//==============================================================================
WaveDisplay::WaveDisplay (ModerProcessor& p, int o) : processor (p), osc (o)
{
    update();
    startTimerHz (30);
}

void WaveDisplay::update()
{
    bool changed = false;
    for (int s = 0; s < kNumGeneratorSlots; ++s)
    {
        auto v = readSlot (processor, params::slotKey (osc, s));
        if (! (v == slots[(size_t) s]))
        {
            slots[(size_t) s] = std::move (v);
            changed = true;
        }
    }
    const std::array<float, 3> t { raw (processor, params::oscId (osc, "octave")), raw (processor, params::oscId (osc, "semi")),
                                   raw (processor, params::oscId (osc, "fine")) };
    changed = changed || t != tuning;
    tuning = t;

    if (changed)
        repaint();
}

void WaveDisplay::paint (juce::Graphics& g)
{
    auto area = getLocalBounds().toFloat();
    auto plot = area.reduced (14.0f, 16.0f);
    const float midY = plot.getCentreY();
    const float halfH = plot.getHeight() * 0.5f;
    // Enough base cycles to show one full cycle of the lowest slot; enough points for the highest one.
    int minOct = 0, maxOct = 0;
    for (const auto& v : slots)
        if (v.sounding())
        {
            minOct = juce::jmin (minOct, v.octave);
            maxOct = juce::jmax (maxOct, v.octave);
        }
    const double cycles = juce::jmax (2.0, std::exp2 ((double) -minOct));
    const int numPoints = juce::jlimit (64, 8192, juce::jmax ((int) plot.getWidth() * 2, (int) (cycles * std::exp2 ((double) maxOct) * 48.0)));
    drawBackground (g, area, plot, cycles <= 2.0 ? 8 : (int) cycles);
    std::vector<float> mix ((size_t) numPoints + 1, 0.0f), liveMix ((size_t) numPoints + 1, 0.0f);
    bool any = false, anyLive = false;

    // Individual slots (faint)
    for (int s = 0; s < kNumGeneratorSlots; ++s)
    {
        const auto& v = slots[(size_t) s];
        if (! v.sounding())
            continue;

        any = true;
        anyLive = anyLive || v.indexModulated();
        juce::Path p;
        for (int i = 0; i <= numPoints; ++i)
        {
            const double t = cycles * (double) i / (double) numPoints;
            const float x = plot.getX() + plot.getWidth() * (float) i / (float) numPoints;
            const float val = v.valueAt (t);
            mix[(size_t) i] += val * v.level;
            liveMix[(size_t) i] += (v.indexModulated() ? v.valueAtIndex (v.liveIndex, t) : val) * v.level;
            const float y = midY - juce::jlimit (-1.2f, 1.2f, val * v.displayScale()) * halfH * 0.8f;
            i == 0 ? p.startNewSubPath (x, y) : p.lineTo (x, y);
        }
        g.setColour (ui::slotAccent (s).withAlpha (0.35f));
        g.strokePath (p, juce::PathStrokeType (1.4f));
    }

    // Multisample slots have no single cycle to draw: name them instead (in their slot colour)
    struct SampleTag { juce::String text; juce::Colour colour; };
    std::vector<SampleTag> samples;
    for (int s = 0; s < kNumGeneratorSlots; ++s)
    {
        const auto& v = slots[(size_t) s];
        if (v.type == params::TypeMultisample && v.level > 0.0f && v.multisample != nullptr && ! v.multisample->regions.empty())
            samples.push_back ({ juce::String (s + 1) + "  " + juce::String (v.multisample->name).toUpperCase(), ui::slotAccent (s) });
        else if (v.type == params::TypeSpectral && v.level > 0.0f && v.spectral != nullptr)
            samples.push_back ({ juce::String (s + 1) + "  " + juce::String (v.spectral->name).toUpperCase() + " (SPECTRAL)", ui::slotAccent (s) });
        else if (v.type == params::TypeGranular && v.level > 0.0f && v.granular != nullptr)
            samples.push_back ({ juce::String (s + 1) + "  " + juce::String (v.granular->name).toUpperCase() + " (GRANULAR)", ui::slotAccent (s) });
        else if (v.type == params::TypePhysical && v.level > 0.0f)
            samples.push_back ({ juce::String (s + 1) + "  " + params::physExciters[(int) v.physSet.exciter].toUpperCase() + " > "
                                     + params::physResonators[(int) v.physSet.resonator].toUpperCase() + " (PHYSICAL)", ui::slotAccent (s) });
        else if (v.type == params::TypeWaveChain && v.level > 0.0f && v.waveChain != nullptr)
            samples.push_back ({ juce::String (s + 1) + "  WAVECHAIN, " + juce::String ((int) v.waveChain->sources.size()) + " SOUNDS", ui::slotAccent (s) });
    }

    if (! any)
    {
        if (samples.empty())
        {
            g.setColour (theme::textMuted);
            g.setFont (theme::font (13.0f, true));
            g.drawText ("ALL SLOTS OFF", area, juce::Justification::centred);
            return;
        }
        // Samples only: one centred line per multisample slot
        const float lineH = 20.0f;
        auto rows = area.withSizeKeepingCentre (area.getWidth(), lineH * (float) (samples.size() + 1));
        g.setColour (theme::textMuted);
        g.setFont (theme::font (11.0f, true));
        g.drawText ("SAMPLES", rows.removeFromTop (lineH), juce::Justification::centred);
        g.setFont (theme::font (14.0f, true));
        for (const auto& t : samples)
        {
            g.setColour (t.colour);
            g.drawText (t.text, rows.removeFromTop (lineH), juce::Justification::centred);
        }
        return;
    }


    float peak = 0.0f;
    for (auto v : mix)
        peak = juce::jmax (peak, std::abs (v));
    const float scale = peak > 0.0f ? 0.9f / peak : 1.0f;

    // Mix: filled area + gradient stroke
    juce::Path line, fill;
    for (int i = 0; i <= numPoints; ++i)
    {
        const float x = plot.getX() + plot.getWidth() * (float) i / (float) numPoints;
        const float y = midY - mix[(size_t) i] * scale * halfH;
        if (i == 0) { line.startNewSubPath (x, y); fill.startNewSubPath (x, midY); }
        line.lineTo (x, y);
        fill.lineTo (x, y);
    }
    fill.lineTo (plot.getRight(), midY);
    fill.closeSubPath();

    juce::ColourGradient grad (theme::saw, plot.getX(), 0.0f, theme::tri, plot.getRight(), 0.0f, false);
    grad.addColour (0.35, theme::pulse);
    grad.addColour (0.65, theme::sine);

    if (anyLive)   // the mix as modulation plays it (table index), lighter, behind the set shape
    {
        juce::Path live;
        for (int i = 0; i <= numPoints; ++i)
        {
            const float x = plot.getX() + plot.getWidth() * (float) i / (float) numPoints;
            const float y = midY - juce::jlimit (-1.2f, 1.2f, liveMix[(size_t) i] * scale) * halfH;
            i == 0 ? live.startNewSubPath (x, y) : live.lineTo (x, y);
        }
        auto liveGrad = grad;
        liveGrad.multiplyOpacity (0.4f);
        g.setGradientFill (liveGrad);
        g.strokePath (live, { 1.8f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded });
    }

    auto fillGrad = grad;
    fillGrad.multiplyOpacity (0.12f);
    g.setGradientFill (fillGrad);
    g.fillPath (fill);

    g.setGradientFill (grad);
    g.strokePath (line, { 2.6f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded });

    // Tuning badge
    const int oct = juce::roundToInt (tuning[0]), semi = juce::roundToInt (tuning[1]);
    const float fine = tuning[2];
    juce::StringArray parts;
    if (oct != 0)  parts.add ((oct > 0 ? "+" : "") + juce::String (oct) + " OCT");
    if (semi != 0) parts.add ((semi > 0 ? "+" : "") + juce::String (semi) + " ST");
    if (std::abs (fine) > 0.04f) parts.add ((fine > 0 ? "+" : "") + juce::String (fine, 1) + " CT");
    if (! parts.isEmpty())
    {
        const auto text = parts.joinIntoString ("  ");
        const float w = juce::GlyphArrangement::getStringWidth (theme::font (11.0f, true), text) + 22.0f;
        drawBadge (g, area.reduced (10.0f).removeFromTop (20.0f).removeFromRight (w), text, theme::pitch);
    }

    // Multisample slots alongside the drawn wave: small badges bottom-left
    auto strip = area.reduced (10.0f).removeFromBottom (20.0f);
    for (const auto& t : samples)
    {
        const auto text = juce::String ("+ ") + t.text;
        const float w = juce::GlyphArrangement::getStringWidth (theme::font (11.0f, true), text) + 22.0f;
        if (w > strip.getWidth())
            break;
        drawBadge (g, strip.removeFromLeft (w), text, t.colour);
        strip.removeFromLeft (6.0f);
    }
}

//==============================================================================
SlotPreview::SlotPreview (ModerProcessor& p, int s) : processor (p), slot (s)
{
    setMouseCursor (juce::MouseCursor::CrosshairCursor);
    update();
    startTimerHz (30);
}

void SlotPreview::update()
{
    auto v = readSlot (processor, slot);
    if (! (v == view))
    {
        view = std::move (v);
        repaint();
    }
    else if ((isSpectral() && view.spectral != nullptr) || isWaveChain() || (isGranular() && view.granular != nullptr))
        repaint();   // scan heads and lens edits; chain playheads and step edits
}

void SlotPreview::mouseDown (const juce::MouseEvent& e)
{
    if (hasSculpt() && sculptButton().contains (e.position) && onSculpt)
        onSculpt();
    else if (isMultisample())
        showZoneEditor (*this, processor, slot);
    else if (isSpectral())
        showSpectralEditor (*this, processor, slot);
    else if (isWaveChain())
        showWaveChainEditor (*this, processor, slot);
    else if (isGranular())
        showGranularEditor (*this, processor, slot);
    else if (isPd())
        showPdEditor (*this, processor, slot);
}

void SlotPreview::mouseMove (const juce::MouseEvent& e)
{
    setMouseCursor ((hasSculpt() && sculptButton().contains (e.position)) || isMultisample() || isSpectral() || isWaveChain() || isGranular() || isPd() ? juce::MouseCursor::PointingHandCursor
                                                                                            : juce::MouseCursor::NormalCursor);
}

void SlotPreview::paint (juce::Graphics& g)
{
    if (isSpectral())
    {
        paintSpectral (g);
        return;
    }
    if (isWaveChain())
    {
        paintWaveChain (g);
        return;
    }
    if (isGranular())
    {
        paintGranular (g);
        return;
    }
    if (view.physical)
    {
        paintPhysical (g);
        return;
    }
    if (view.vco || view.pd)   // the chip waveform / the phase distortion cycle, no sculpting
    {
        paintContent (g);
        return;
    }
    if (! hasSculpt())
    {
        paintKeyMap (g);
        return;
    }
    paintContent (g);
    // SCULPT pill, top left: opens the wave editor
    const auto r = sculptButton();
    const auto accent = ui::slotAccent (slot);
    g.setColour (juce::Colours::white.withAlpha (0.9f));
    g.fillRoundedRectangle (r, r.getHeight() * 0.5f);
    g.setColour (accent);
    g.drawRoundedRectangle (r, r.getHeight() * 0.5f, 1.4f);
    g.setFont (theme::font (11.0f, true));
    g.drawText ("SCULPT", r, juce::Justification::centred);
}

void SlotPreview::paintSpectral (juce::Graphics& g)
{
    const auto accent = ui::slotAccent (slot);
    auto area = getLocalBounds().toFloat();
    g.setColour (juce::Colour (0xff0b0e16));
    g.fillRoundedRectangle (area, 12.0f);
    const auto& src = view.spectral;
    const SpectralFrames* frames = src != nullptr && ! src->regions.empty() && src->regions.front().frames >= 0
                                       ? src->frames[(size_t) src->regions.front().frames].get() : nullptr;
    if (frames == nullptr)
    {
        g.setColour (juce::Colours::white.withAlpha (0.8f));
        g.setFont (theme::font (12.0f, true));
        g.drawText ("SPECTRAL  -  CLICK TO LOAD A SOUND", area, juce::Justification::centred);
        return;
    }
    if (frames != spectralImageOf)
    {
        spectralImage = spectrogramImage (*frames, 600, 160, accent);
        spectralImageOf = frames;
    }
    const auto plot = area.reduced (6.0f);
    {
        juce::Graphics::ScopedSaveState save (g);
        juce::Path clip;
        clip.addRoundedRectangle (plot, 8.0f);
        g.reduceClipRegion (clip);
        g.setImageResamplingQuality (juce::Graphics::highResamplingQuality);
        g.drawImage (spectralImage, plot, juce::RectanglePlacement::stretchToFit);
    }
    // Lenses as outlines, the Position and the scan heads
    for (int l = 0; l < kNumSpectralLenses; ++l)
    {
        const int type = juce::roundToInt (processor.lensValue (slot, l, params::LnType));
        if (type == 0)
            continue;
        const float t0 = processor.lensValue (slot, l, params::LnT0), t1 = processor.lensValue (slot, l, params::LnT1);
        const float f0 = processor.lensValue (slot, l, params::LnF0), f1 = processor.lensValue (slot, l, params::LnF1);
        const auto box = juce::Rectangle<float>::leftTopRightBottom (plot.getX() + plot.getWidth() * juce::jmin (t0, t1),
                                                                     plot.getBottom() - plot.getHeight() * juce::jmax (f0, f1),
                                                                     plot.getX() + plot.getWidth() * juce::jmax (t0, t1),
                                                                     plot.getBottom() - plot.getHeight() * juce::jmin (f0, f1));
        const auto c = SpectralEditorPanel::lensColour (type);
        g.setColour (c.withAlpha (0.12f));
        g.fillRoundedRectangle (box, 4.0f);
        g.setColour (c.withAlpha (0.9f));
        g.drawRoundedRectangle (box, 4.0f, 1.2f);
    }
    const float x = plot.getX() + plot.getWidth() * view.index;
    g.setColour (accent);
    g.fillRect (juce::Rectangle<float> (x - 1.0f, plot.getY(), 2.0f, plot.getHeight()));
    for (const auto& h : processor.playheads (slot).heads (0))
    {
        const float hx = plot.getX() + plot.getWidth() * juce::jlimit (0.0f, 1.0f, h.position);
        g.setColour (juce::Colours::white.withAlpha (0.9f));
        g.fillRect (juce::Rectangle<float> (hx - 0.75f, plot.getY(), 1.5f, plot.getHeight()));
    }
    g.setColour (juce::Colours::white.withAlpha (0.9f));
    g.setFont (theme::font (11.0f, true));
    g.drawText (juce::String (src->name).toUpperCase(), plot.reduced (8.0f, 6.0f), juce::Justification::topLeft);
    g.setColour (juce::Colours::white.withAlpha (0.6f));
    g.setFont (theme::font (10.0f));
    g.drawText ("CLICK TO EDIT", plot.reduced (8.0f, 6.0f), juce::Justification::topRight);
}

void SlotPreview::paintWaveChain (juce::Graphics& g)
{
    const auto accent = ui::slotAccent (slot);
    auto area = getLocalBounds().toFloat();
    g.setColour (juce::Colour (0xff0b0e16));
    g.fillRoundedRectangle (area, 12.0f);
    if (processor.waveChainSources (slot).isEmpty())
    {
        g.setColour (juce::Colours::white.withAlpha (0.8f));
        g.setFont (theme::font (12.0f, true));
        g.drawText ("WAVECHAIN  -  CLICK TO BUILD A CHAIN", area, juce::Justification::centred);
        return;
    }
    auto plot = area.reduced (8.0f);
    auto label = plot.removeFromTop (16.0f);
    plot.removeFromTop (4.0f);
    drawChain (g, processor, slot, view.waveChain.get(), chainThumbs, plot, accent, -1, false);
    const int n = juce::roundToInt (processor.chainValue (slot, params::ChSteps));
    g.setColour (juce::Colours::white.withAlpha (0.9f));
    g.setFont (theme::font (11.0f, true));
    g.drawText (juce::String (n) + (n == 1 ? " STEP  " : " STEPS  ") + params::chainPlayModes[juce::roundToInt (processor.chainValue (slot, params::ChPlay))].toUpperCase(),
                label, juce::Justification::centredLeft);
    g.setColour (juce::Colours::white.withAlpha (0.6f));
    g.setFont (theme::font (10.0f));
    g.drawText ("CLICK TO EDIT", label, juce::Justification::centredRight);
}

void SlotPreview::paintPhysical (juce::Graphics& g)
{
    const auto accent = ui::slotAccent (slot);
    auto area = getLocalBounds().toFloat();
    g.setColour (juce::Colour (0xff0b0e16));
    g.fillRoundedRectangle (area, 12.0f);
    const auto plot = area.reduced (10.0f, 14.0f);
    constexpr int kCols = 240;
    const auto& ps = view.physSet;
    const bool same = physPeaksValid && ps.sameAs (physPeaksOf);
    if (! same)
    {
        // One note (C3 at 48 kHz, velocity 0.8), as the engine plays it: the peak of each column
        constexpr double sr = 48000.0;
        constexpr int total = 36000, per = total / kCols;
        auto voice = std::make_unique<PhysicalVoice>();
        voice->restart (false);
        const PhysicalMacros m = ps.macros();
        std::array<float, per> l {}, r {};
        physPeaks.assign (kCols, 0.0f);
        for (int c = 0; c < kCols; ++c)
        {
            l.fill (0.0f);
            r.fill (0.0f);
            voice->render (ps, m, 130.8128, sr, 0.8f, 1.0f, 1.0f, 0.0f, 0.0f, l.data(), r.data(), nullptr, per);
            float pk = 0.0f;
            for (int i = 0; i < per; ++i)
                pk = juce::jmax (pk, std::abs (l[(size_t) i]));
            physPeaks[(size_t) c] = pk / juce::MathConstants<float>::sqrt2;   // (centre pan: equal power)
        }
        physPeaksOf = ps;
        physPeaksValid = true;
    }
    float peak = 1.0e-4f;
    for (auto v : physPeaks)
        peak = juce::jmax (peak, v);
    juce::Path p;
    const float midY = plot.getCentreY(), halfH = plot.getHeight() * 0.5f;
    p.startNewSubPath (plot.getX(), midY);
    for (int c = 0; c < kCols; ++c)
        p.lineTo (plot.getX() + plot.getWidth() * (float) c / (float) (kCols - 1), midY - halfH * physPeaks[(size_t) c] / peak);
    for (int c = kCols - 1; c >= 0; --c)
        p.lineTo (plot.getX() + plot.getWidth() * (float) c / (float) (kCols - 1), midY + halfH * physPeaks[(size_t) c] / peak);
    p.closeSubPath();
    g.setColour (accent.withAlpha (view.level > 0.0f ? 0.55f : 0.2f));
    g.fillPath (p);
    g.setColour (accent);
    g.strokePath (p, juce::PathStrokeType (1.0f));
    g.setColour (juce::Colours::white.withAlpha (0.6f));
    g.setFont (theme::font (10.5f, true));
    g.drawText (params::physExciters[(int) ps.exciter].toUpperCase() + " > " + params::physResonators[(int) ps.resonator].toUpperCase()
                    + "  -  0.75 S",
                area.reduced (12.0f, 6.0f), juce::Justification::topLeft);
}

void SlotPreview::paintGranular (juce::Graphics& g)
{
    const auto& src = view.granular;
    int region = 0;   // the zone the last note played (multisamples)
    if (src != nullptr && ! src->single && src->ms != nullptr)
        for (int r = 0; r < (int) src->ms->regions.size(); ++r)
            if (! processor.playheads (slot).heads (r).empty())
            {
                region = r;
                break;
            }
    drawGranular (g, processor, slot, src.get(), grainPeaks, getLocalBounds().toFloat(), ui::slotAccent (slot), region, false);
}

void SlotPreview::paintKeyMap (juce::Graphics& g)
{
    const auto accent = ui::slotAccent (slot);
    auto area = getLocalBounds().toFloat();
    g.setColour (theme::panel);
    g.fillRoundedRectangle (area, 12.0f);
    if (view.multisample == nullptr || view.multisample->regions.empty())
    {
        g.setColour (theme::textMuted);
        g.setFont (theme::font (12.0f, true));
        g.drawText ("NO MULTISAMPLE", area, juce::Justification::centred);
        return;
    }
    const auto& ms = *view.multisample;

    // Keys across (the mapped range, padded to whole octaves), velocity up; a C label every octave
    int lo = 127, hi = 0;
    for (const auto& r : ms.regions)
    {
        lo = juce::jmin (lo, r.loKey);
        hi = juce::jmax (hi, r.hiKey);
    }
    lo = juce::jmax (0, lo - lo % 12);
    hi = juce::jmin (127, hi + 11 - hi % 12);
    auto plot = area.reduced (14.0f, 12.0f);
    auto labels = plot.removeFromBottom (14.0f);
    plot.removeFromBottom (4.0f);
    const float keyW = plot.getWidth() / (float) (hi - lo + 1);
    auto keyX = [&] (int key) { return plot.getX() + (float) (key - lo) * keyW; };
    auto velY = [&] (int vel) { return plot.getBottom() - plot.getHeight() * (float) vel / 127.0f; };

    g.setFont (theme::font (10.0f, true));
    for (int c = lo; c <= hi; c += 12)
    {
        g.setColour (theme::panelBorder);
        g.drawVerticalLine ((int) keyX (c), plot.getY(), plot.getBottom());
        g.setColour (theme::textMuted);
        g.drawText ("C" + juce::String (c / 12 - 1), juce::Rectangle<float> (keyX (c), labels.getY(), 30.0f, labels.getHeight()),
                    juce::Justification::centredLeft);
    }

    // Regions: translucent, so overlapping layers build up; a tick at each root key
    for (const auto& r : ms.regions)
    {
        const juce::Rectangle<float> box (keyX (r.loKey), velY (r.hiVel), (float) (r.hiKey - r.loKey + 1) * keyW,
                                          velY (r.loVel - 1) - velY (r.hiVel));
        g.setColour (accent.withAlpha (0.16f));
        g.fillRect (box.reduced (0.5f));
        g.setColour (accent.withAlpha (0.7f));
        g.drawRect (box.reduced (0.5f), 1.0f);
        if (r.keyCenter >= r.loKey && r.keyCenter <= r.hiKey)
            g.fillRect (juce::Rectangle<float> (keyX (r.keyCenter), box.getBottom() - 4.0f, juce::jmax (2.0f, keyW), 4.0f));
    }

    juce::String info = juce::String (ms.regions.size()) + " regions";
    if (ms.layers > 1)
        info << "  ·  " << ms.layers << " layers";
    if (ms.velocityZones > 1)
        info << "  ·  " << ms.velocityZones << " vel zones";
    g.setColour (theme::textStrong);
    g.setFont (theme::font (11.0f, true));
    g.drawText (juce::String (ms.name), plot.reduced (6.0f, 4.0f), juce::Justification::topLeft);
    g.setColour (theme::textMuted);
    g.setFont (theme::font (10.0f));
    g.drawText (info, plot.reduced (6.0f, 4.0f), juce::Justification::topRight);
}

void SlotPreview::paintContent (juce::Graphics& g)
{
    const auto accent = ui::slotAccent (slot);
    auto area = getLocalBounds().toFloat();
    auto plot = area.reduced (12.0f, 12.0f);
    drawBackground (g, area, plot, 4);

    if (view.table == nullptr && ! view.vco && ! view.pd)
    {
        g.setColour (theme::textMuted);
        g.setFont (theme::font (12.0f, true));
        g.drawText (view.type == params::TypeOff ? "OFF" : "NO SOURCE", area, juce::Justification::centred);
        return;
    }

    // (a VCO64 slot has no table: one frame, its values come from the chip model below)
    const auto& table = view.table != nullptr ? *view.table : builtinWavetable (Waveform::Sine);
    const int frames = table.numFrames();
    const int numPoints = juce::jmax (48, (int) plot.getWidth() / 2);

    auto wavePath = [&] (juce::Rectangle<float> r, auto&& valueAt, bool closeToMid, float amp)
    {
        juce::Path p;
        const float mid = r.getCentreY(), half = r.getHeight() * 0.5f;
        for (int i = 0; i <= numPoints; ++i)
        {
            const double t = (double) i / (double) numPoints;
            const float x = r.getX() + r.getWidth() * (float) t;
            const float y = mid - juce::jlimit (-1.1f, 1.1f, valueAt (t)) * half * amp;
            if (i == 0) p.startNewSubPath (x, closeToMid ? mid : y);
            p.lineTo (x, y);
        }
        if (closeToMid)
        {
            p.lineTo (r.getRight(), mid);
            p.closeSubPath();
        }
        return p;
    };

    // One cycle of the slot itself (after its octave), starting at its phase offset
    auto slotValue = [&] (float idx, double t, double extra)
    {
        if (view.vco)
            return vco64::valueAt (view.vcoSet, t + extra, view.vcoWidth, view.displayHz());
        if (view.pd)
            return (float) pd::displayValue (view.pdSet, t + extra, view.pdWarp);
        double ph = t + (double) view.phase + extra;
        return ui::sampleSlot (table, idx, ph - std::floor (ph), view.pulseWidth, view.analog, view.displayHz(), view.warp.active() ? &view.warp : nullptr) * view.displayScale();
    };

    // Unison: faint copies drifting apart in proportion to detune, as many as voices (up to 8 drawn)
    auto drawUnisonGhosts = [&] (juce::Rectangle<float> r, float idx, float amp)
    {
        if (view.unison <= 1 && view.stack <= 0)
            return;
        // The engine's own layout: stacked voices are drawn at their pitch (more cycles), detune as a
        // small phase drift, and each ghost as loud as its voice.
        std::array<UnisonVoice, kMaxUnison> layout;
        const int voices = layoutUnison (view.unisonSettings(), layout);
        const float mid = r.getCentreY(), half = r.getHeight() * 0.5f;
        float maxGain = 0.0f;
        for (int k = 0; k < voices; ++k)
            maxGain = juce::jmax (maxGain, layout[(size_t) k].gainL + layout[(size_t) k].gainR);
        for (int k = 0; k < voices; ++k)
        {
            const auto& v = layout[(size_t) k];
            if (v.centre || maxGain <= 0.0f)
                continue;
            const float weight = (v.gainL + v.gainR) / maxGain;
            if (weight <= 0.01f)
                continue;
            const double ratio = std::exp2 ((double) v.semitones / 12.0);
            const double offset = (double) v.pos * 0.015 + 0.10 * (double) v.detuneCents / 100.0;
            const int points = juce::jlimit (48, 2048, juce::jmax ((int) r.getWidth() / 2, (int) (ratio * 40.0)));
            juce::Path p;
            for (int i = 0; i <= points; ++i)
            {
                const double t = (double) i / (double) points;
                const float x = r.getX() + r.getWidth() * (float) t;
                const float y = mid - juce::jlimit (-1.1f, 1.1f, slotValue (idx, t * ratio, offset)) * half * amp;
                i == 0 ? p.startNewSubPath (x, y) : p.lineTo (x, y);
            }
            g.setColour ((v.semitones != 0 ? theme::unison : accent).withAlpha (0.08f + 0.30f * weight));
            g.strokePath (p, juce::PathStrokeType (1.1f));
        }
    };

    // Badges along the top (left for wavetables, whose frames recede to the top right), wrapping onto
    // more rows when they don't fit: unison, stack, octave, pan, width.
    std::vector<std::pair<juce::String, juce::Colour>> badges;
    {
        if (view.unison > 1)
            badges.emplace_back ("UNISON x" + juce::String (view.unison), theme::unison);
        if (view.stack > 0)
        {
            std::array<int, 2 * kMaxStack + 1> degrees {};
            const int m = stackDegrees (view.unisonSettings(), degrees);
            std::sort (degrees.begin(), degrees.begin() + m);
            juce::StringArray parts;
            for (int i = 0; i < m; ++i)
                parts.add ((degrees[(size_t) i] > 0 ? "+" : "") + juce::String (degrees[(size_t) i]));
            badges.emplace_back ("STACK " + parts.joinIntoString (" "), theme::unison);
        }
    }
    if (view.octave != 0)
        badges.emplace_back ((view.octave > 0 ? "OCT +" : "OCT ") + juce::String (view.octave), theme::pitch);
    if (const int panPct = juce::roundToInt (view.pan * 100.0f); panPct != 0)
        badges.emplace_back ((panPct < 0 ? "PAN L " : "PAN R ") + juce::String (std::abs (panPct)), theme::pitch);
    for (size_t w = 0; w < view.warp.mode.size(); ++w)
        if (view.warp.mode[w] != WarpMode::Off)
            badges.emplace_back (params::warpModes[(int) view.warp.mode[w]].toUpperCase() + " "
                                     + juce::String (juce::roundToInt (view.warp.amount[w] * 100.0f)) + " %", accent);
    if (view.pulseWidth > 0.0f)
        badges.emplace_back ("PW " + juce::String (juce::roundToInt (view.pulseWidth * 100.0f)) + " %", accent);
    if (view.vco && (view.vcoSet.wave & kVco64Pulse) != 0)
        badges.emplace_back ("PW " + juce::String (juce::roundToInt (view.vcoWidth * 100.0f)) + " %", accent);
    if (view.vco && view.vcoSet.ring)
        badges.emplace_back (view.vcoSet.ringFixed ? "RING " + juce::String (juce::roundToInt (view.vcoSet.ringHz)) + " HZ"
                                                   : "RING " + juce::String (view.vcoSet.ringSemis, 1) + " ST", accent);

    constexpr float badgeH = 20.0f, badgeGap = 6.0f, rowGap = 4.0f;
    auto badgeWidth = [] (const juce::String& text)
    {
        return juce::GlyphArrangement::getStringWidth (theme::font (11.0f, true), text) + 22.0f;
    };
    // Rows each badge lands on (same rule as drawing)
    std::vector<int> badgeRow;
    int numBadgeRows = 0;
    {
        const float avail = area.reduced (8.0f).getWidth();
        float used = 0.0f;
        int row = 0;
        for (const auto& b : badges)
        {
            const float w = badgeWidth (b.first);
            if (used > 0.0f && used + w > avail)
            {
                ++row;
                used = 0.0f;
            }
            badgeRow.push_back (row);
            used += w + badgeGap;
            numBadgeRows = row + 1;
        }
    }

    auto drawTopBadges = [&] (bool fromLeft)
    {
        const auto top = area.reduced (8.0f);
        int currentRow = -1;
        juce::Rectangle<float> row;
        for (size_t i = 0; i < badges.size(); ++i)
        {
            if (badgeRow[i] != currentRow)
            {
                currentRow = badgeRow[i];
                row = top.withHeight (badgeH).translated (0.0f, (float) currentRow * (badgeH + rowGap));
            }
            const float w = badgeWidth (badges[i].first);
            drawBadge (g, fromLeft ? row.removeFromLeft (w) : row.removeFromRight (w), badges[i].first, badges[i].second);
            fromLeft ? row.removeFromLeft (badgeGap) : row.removeFromRight (badgeGap);
        }
    };

    if (frames <= 1)
    {
        auto value = [&] (double t) { return slotValue (0.0f, t, 0.0); };
        constexpr float amp = 0.9f;
        if (numBadgeRows > 0)
            plot.removeFromTop ((float) numBadgeRows * (badgeH + rowGap) - 2.0f);   // room for the badges
        drawUnisonGhosts (plot, 0.0f, amp);
        g.setGradientFill (juce::ColourGradient (accent.withAlpha (0.25f), 0.0f, plot.getY(),
                                                 accent.withAlpha (0.03f), 0.0f, plot.getBottom(), false));
        g.fillPath (wavePath (plot, value, true, amp));
        g.setColour (accent);
        g.strokePath (wavePath (plot, value, false, amp), { 2.4f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded });
        drawTopBadges (false);
        return;
    }

    // Wavetable: frames recede up and to the right; the current morph frame sits at its depth, in full colour.
    const int shown = juce::jmin (frames, 14);
    const float depthX = plot.getWidth() * 0.22f, depthY = plot.getHeight() * 0.38f;
    auto frameRect = [&] (float depth)   // depth 0 = front .. 1 = back
    {
        auto r = plot.withTrimmedRight (depthX).withTrimmedTop (depthY);
        return r.translated (depthX * depth, -depthY * depth);
    };

    for (int k = shown - 1; k >= 0; --k)
    {
        const float depth = (float) k / (float) (shown - 1);
        const float idx = depth;   // frame position 0..1
        auto value = [&] (double t) { return slotValue (idx, t, 0.0); };
        g.setColour (accent.withAlpha (0.07f + 0.13f * (1.0f - depth)));
        g.strokePath (wavePath (frameRect (depth), value, false, 0.85f), juce::PathStrokeType (1.0f));
    }

    if (view.indexModulated())   // where modulation has moved the index: lighter, at its own depth
    {
        auto live = [&] (double t) { return slotValue (view.liveIndex, t, 0.0); };
        g.setColour (accent.withAlpha (0.45f));
        g.strokePath (wavePath (frameRect (view.liveIndex), live, false, 0.85f), { 1.8f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded });
    }

    auto current = [&] (double t) { return slotValue (view.index, t, 0.0); };
    const auto rect = frameRect (view.index);
    drawUnisonGhosts (rect, view.index, 0.85f);
    g.setGradientFill (juce::ColourGradient (accent.withAlpha (0.22f), 0.0f, rect.getY(),
                                             accent.withAlpha (0.03f), 0.0f, rect.getBottom(), false));
    g.fillPath (wavePath (rect, current, true, 0.85f));
    g.setColour (accent);
    g.strokePath (wavePath (rect, current, false, 0.85f), { 2.4f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded });

    const auto frameText = "FRAME " + juce::String (1.0f + view.index * (float) (frames - 1), 1) + " / " + juce::String (frames);
    const float w = juce::GlyphArrangement::getStringWidth (theme::font (11.0f, true), frameText) + 22.0f;
    drawBadge (g, area.reduced (8.0f).removeFromBottom (20.0f).removeFromRight (w), frameText, accent);
    drawTopBadges (true);
}

} // namespace moder
