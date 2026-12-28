#include "LanePanel.h"
#include "Theme.h"
#include "../Parameters.h"
#include "InsertBinding.h"
#include "LevelMeter.h"
#include "moder/Distortion.h"
#include "moder/Resonance.h"
#include "moder/Filter.h"
#include "moder/Fft.h"
#include <complex>

namespace moder
{

namespace
{
    float rawParam (ModerProcessor& p, const juce::String& id) { return p.state().getRawParameterValue (id)->load(); }
    const juce::Colour kWarning { 0xffe5484d };   // routing that leaves something silent


}

//==============================================================================
void TransferView::paint (juce::Graphics& g)
{
    auto area = getLocalBounds().toFloat();
    g.setColour (theme::grid.withAlpha (0.55f));
    g.fillRoundedRectangle (area, 10.0f);
    auto plot = area.reduced (10.0f);
    g.setColour (theme::panelBorder);
    g.drawHorizontalLine ((int) plot.getCentreY(), plot.getX(), plot.getRight());
    g.drawVerticalLine ((int) plot.getCentreX(), plot.getY(), plot.getBottom());

    // input -1..1 (a full-scale sine's range) through the drive and the curve
    const auto m = static_cast<DistortionMode> (juce::jlimit (0, (int) DistortionMode::Count - 1, mode));
    const float gain = std::pow (10.0f, driveDb / 20.0f);
    const float bits = 16.0f - 14.0f * juce::jlimit (0.0f, 1.0f, driveDb / 48.0f);
    const float steps = std::exp2 (bits - 1.0f);
    juce::Path line;
    constexpr int n = 200;
    for (int i = 0; i <= n; ++i)
    {
        const float x = -1.0f + 2.0f * (float) i / (float) n;
        float y = m == DistortionMode::Crush ? std::round (x * steps) / steps : Distortion::curve (m, x * gain, shape);
        y = juce::jlimit (-1.2f, 1.2f, y);
        const auto pt = juce::Point<float> (plot.getX() + plot.getWidth() * (float) i / (float) n,
                                            plot.getCentreY() - y * plot.getHeight() * 0.45f);
        i == 0 ? line.startNewSubPath (pt) : line.lineTo (pt);
    }
    g.setColour (colour);
    g.strokePath (line, { 2.2f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded });
}

//==============================================================================
void ResponseView::paint (juce::Graphics& g)
{
    auto area = getLocalBounds().toFloat();
    g.setColour (theme::grid.withAlpha (0.55f));
    g.fillRoundedRectangle (area, 10.0f);
    auto plot = area.reduced (10.0f, 8.0f);
    constexpr float lo = 20.0f, hi = 20000.0f;
    auto xOf = [&] (float hz) { return plot.getX() + plot.getWidth() * std::log (hz / lo) / std::log (hi / lo); };
    auto yOf = [&] (float db) { return plot.getY() + plot.getHeight() * (dbTop - db) / (dbTop - dbBottom); };

    g.setColour (theme::panelBorder.withAlpha (0.7f));
    for (float hz : { 100.0f, 1000.0f, 10000.0f })
        g.drawVerticalLine ((int) xOf (hz), plot.getY(), plot.getBottom());
    g.drawHorizontalLine ((int) yOf (0.0f), plot.getX(), plot.getRight());
    g.setColour (theme::textMuted);
    g.setFont (theme::font (9.0f));
    g.drawText ("100", juce::Rectangle<float> (xOf (100.0f) + 2.0f, plot.getBottom() - 11.0f, 30.0f, 11.0f), juce::Justification::left);
    g.drawText ("1k", juce::Rectangle<float> (xOf (1000.0f) + 2.0f, plot.getBottom() - 11.0f, 30.0f, 11.0f), juce::Justification::left);
    g.drawText ("10k", juce::Rectangle<float> (xOf (10000.0f) + 2.0f, plot.getBottom() - 11.0f, 30.0f, 11.0f), juce::Justification::left);
    if (caption.isNotEmpty())
        g.drawText (caption, plot.removeFromTop (12.0f), juce::Justification::topRight);

    g.setColour (colour.withAlpha (0.35f));
    for (float hz : markers)
        if (hz > lo && hz < hi)
            g.drawVerticalLine ((int) xOf (hz), yOf (0.0f), plot.getBottom());

    if (! magnitude)
        return;
    const int n = juce::jmax (2, (int) plot.getWidth() * 4);   // dense: the flanger's notches crowd the top octaves
    auto curveOf = [&] (const std::function<float (float)>& mag, juce::Path& line, juce::Path& fill)
    {
        for (int i = 0; i <= n; ++i)
        {
            const float x = plot.getX() + plot.getWidth() * (float) i / (float) n;
            const float hz = lo * std::exp (std::log (hi / lo) * (float) i / (float) n);
            const float db = juce::jlimit (dbBottom, dbTop, 20.0f * std::log10 (juce::jmax (1.0e-5f, mag (hz))));
            const juce::Point<float> pt (x, yOf (db));
            if (i == 0) { line.startNewSubPath (pt); fill.startNewSubPath (x, plot.getBottom()); }
            else line.lineTo (pt);
            fill.lineTo (pt);
        }
        fill.lineTo (plot.getRight(), plot.getBottom());
        fill.closeSubPath();
    };
    juce::Path line, fill;
    curveOf (magnitude, line, fill);
    g.setColour (colour.withAlpha (0.12f));
    g.fillPath (fill);
    if (liveMagnitude)
    {
        juce::Path liveLine, liveFill;
        curveOf (liveMagnitude, liveLine, liveFill);
        g.setColour (colour.withAlpha (0.08f));
        g.fillPath (liveFill);
        g.setColour (colour.withAlpha (0.4f));
        g.strokePath (liveLine, { 1.6f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded });
    }
    g.setColour (colour);
    g.strokePath (line, { 2.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded });
}

//==============================================================================
InsertEditor::InsertEditor (ModerProcessor& p, int pa, int sl, juce::Colour c)
    : processor (p), path (pa), slot (sl), accent (c),
      kind (params::insertKinds, c, "Filter, waveshaper, distortion, ring modulator, resonator, flanger or formant (vowel) filter"),
      filterType (params::filterTypes, c,
                  "Filter model. Ladder and OTA models saturate and self-oscillate; with Drive or a nonlinear model the filter runs 2x oversampled"),
      shaperMode (params::shaperModes, c, "DC Block removes the offset of asymmetric curves"),
      distMode (params::distortionModes, c,
                "Soft: tanh.  Hard: clip.  Fold / Sine: wavefolders.  Rectify: half to full wave.  "
                "Asym: the negative half clips harder (even harmonics).  Crush: bits and sample rate"),
      ringMode (params::ringModes, c,
                "Ring: sum and difference only.  AM: the dry plus both.  Shift Up / Down: every partial moves by the carrier frequency"),
      ringTrack (params::ringTracks, c,
                 "Key: the carrier is Ratio x the note (harmonic at whole ratios).  Fixed: a set frequency"),
      resMode (params::resonatorModes, c,
               "Where the resonator rings: Harmonic: every partial of the note.  Odd: odd partials (hollow, clarinet-like).  "
               "Bar: a struck metal bar's modes.  Bell: a bell's partials"),
      cutoff    (params::fxId (pa, sl, "cutoff"),     "Cutoff", c),
      res       (params::fxId (pa, sl, "res"),        "Reso",   c),
      drive     (params::fxId (pa, sl, "drive"),      "Drive",  c),
      keyTrack  (params::fxId (pa, sl, "keytrack"),   "Key Trk", c),
      smooth    (params::fxId (pa, sl, "smooth"),     "Smooth", c),
      floor     (params::fxId (pa, sl, "floor"),      "Floor",  c),
      pre       (params::fxId (pa, sl, "pre"),        "Pre",    c),
      post      (params::fxId (pa, sl, "post"),       "Post",   c),
      distDrive (params::fxId (pa, sl, "dist_drive"), "Drive",  c),
      distShape (params::fxId (pa, sl, "dist_shape"), "Shape",  c),
      distOut   (params::fxId (pa, sl, "dist_out"),   "Output", c),
      ringRatio (params::fxId (pa, sl, "ring_ratio"), "Ratio",  c),
      ringHz    (params::fxId (pa, sl, "ring_hz"),    "Freq",   c),
      resTune   (params::fxId (pa, sl, "rs_tune"),    "Tune",   c),
      resDecay  (params::fxId (pa, sl, "rs_decay"),   "Decay",  c),
      resBright (params::fxId (pa, sl, "rs_bright"),  "Bright", c),
      flRate    (params::fxId (pa, sl, "fl_rate"),    "Rate",   c),
      flDepth   (params::fxId (pa, sl, "fl_depth"),   "Depth",  c),
      flDelay   (params::fxId (pa, sl, "fl_delay"),   "Delay",  c),
      flFeedback (params::fxId (pa, sl, "fl_feedback"), "Feedback", c),
      fmVowel   (params::fxId (pa, sl, "fm_vowel"),   "Vowel",  c),
      fmShift   (params::fxId (pa, sl, "fm_shift"),   "Shift",  c),
      fmSharp   (params::fxId (pa, sl, "fm_sharp"),   "Sharp",  c),
      mix       (params::fxId (pa, sl, "mix"),        "Mix",    c)
{
    auto bindKnob = [this] (Knob& k, int field) { k.binding = std::make_shared<InsertBinding> (processor, path, slot, field, k.slider); };
    auto bindBox = [this] (Selector& s, int field) { s.binding = std::make_shared<InsertBinding> (processor, path, slot, field, s); };
    filterType.setGroups (params::filterGroups());
    kind.setItemEnabled (params::KindOff + 1, false);   // removing is the chip's job
    bindBox (kind, params::FieldKind);
    bindBox (filterType, params::FieldFilter);
    bindBox (shaperMode, params::FieldShaperMode);
    bindBox (distMode, params::FieldDistMode);
    bindBox (ringMode, params::FieldRingMode);
    bindBox (ringTrack, params::FieldRingTrack);
    bindBox (resMode, params::FieldResMode);
    bindKnob (resTune, params::FieldResTune);
    bindKnob (resDecay, params::FieldResDecay);
    bindKnob (resBright, params::FieldResBright);
    bindKnob (flRate, params::FieldFlRate);
    bindKnob (flDepth, params::FieldFlDepth);
    bindKnob (flDelay, params::FieldFlDelay);
    bindKnob (flFeedback, params::FieldFlFeedback);
    bindKnob (fmVowel, params::FieldFmVowel);
    bindKnob (fmShift, params::FieldFmShift);
    bindKnob (fmSharp, params::FieldFmSharp);
    bindKnob (cutoff, params::FieldCutoff);
    bindKnob (res, params::FieldRes);
    bindKnob (drive, params::FieldDrive);
    bindKnob (keyTrack, params::FieldKeyTrack);
    bindKnob (smooth, params::FieldSmooth);
    bindKnob (floor, params::FieldFloor);
    bindKnob (pre, params::FieldPre);
    bindKnob (post, params::FieldPost);
    bindKnob (distDrive, params::FieldDistDrive);
    bindKnob (distShape, params::FieldDistShape);
    bindKnob (distOut, params::FieldDistOut);
    bindKnob (ringRatio, params::FieldRingRatio);
    bindKnob (ringHz, params::FieldRingHz);
    bindKnob (mix, params::FieldMix);

    addAndMakeVisible (kind);
    for (auto* comp : std::initializer_list<juce::Component*> { &filterType, &shaperMode, &distMode, &ringMode, &ringTrack,
                                                                &cutoff, &res, &drive, &keyTrack, &smooth, &floor, &pre, &post,
                                                                &distDrive, &distShape, &distOut, &ringRatio, &ringHz, &mix,
                                                                &resMode, &resTune, &resDecay, &resBright,
                                                                &flRate, &flDepth, &flDelay, &flFeedback, &fmVowel, &fmShift, &fmSharp,
                                                                &curve, &transfer, &response })
        addChildComponent (comp);
    transfer.colour = accent;
    transfer.setInterceptsMouseClicks (false, false);
    distDrive.slider.setTooltip ("Gain into the curve (Crush: bit depth, 16 bits down to 2)");
    distShape.slider.setTooltip ("Soft / Hard / Fold / Sine: bias (even harmonics).  Rectify: half -> full wave.  "
                                 "Asym: how much harder the negative half clips.  Crush: sample rate reduction");
    distOut.slider.setTooltip ("Gain after the distortion");
    ringRatio.slider.setTooltip ("Carrier frequency as a multiple of the note's");
    ringHz.slider.setTooltip ("Carrier frequency");
    cutoff.slider.setTooltip ("Cutoff frequency (for combs the pitch, for formants the vowel shift: 1 kHz = natural)");
    res.slider.setTooltip ("Resonance (combs: feedback)");
    drive.slider.setTooltip ("Input drive into the filter (tanh), runs the filter 2x oversampled");
    keyTrack.slider.setTooltip ("How far the cutoff follows the note: 100 % = 1:1 around C4");
    smooth.slider.setTooltip ("Rounds the corners of the curve");
    floor.slider.setTooltip ("Lowest level of the curve's graph (the curve spans floor .. 0 dB)");
    pre.slider.setTooltip ("Gain into the shaper: pushes the signal further up the curve");
    post.slider.setTooltip ("Gain after the shaper");
    mix.slider.setTooltip ("Dry / wet of this insert");
    resTune.slider.setTooltip ("The resonator's pitch, in semitones from the note");
    resDecay.slider.setTooltip ("How long the lowest partial rings (to -60 dB)");
    resBright.slider.setTooltip ("How loud and how long the upper partials ring");
    flRate.slider.setTooltip ("Speed of the sweep");
    flDepth.slider.setTooltip ("How far the delay sweeps around its centre");
    flDelay.slider.setTooltip ("Centre of the sweep: short = high, airy notches; long = low, chorus-like");
    flFeedback.slider.setTooltip ("Feeds the delay back: sharper, metallic peaks. Negative: hollow, odd-harmonic combs");
    fmVowel.slider.setTooltip ("A > E > I > O > U: morphs smoothly between neighbours (modulate it to make it talk)");
    fmShift.slider.setTooltip ("Moves all formants up (smaller throat) or down (larger)");
    fmSharp.slider.setTooltip ("Narrower, more resonant formants");
    response.colour = accent;
    response.setInterceptsMouseClicks (false, false);

    curve.colour = accent;
    curve.getPoints = [this] { return processor.insertCurve (path, slot); };
    curve.setPoints = [this] (std::vector<CurvePoint> pts) { processor.setInsertCurve (path, slot, pts); };
    curve.getFloorDb = [this] { return value (params::FieldFloor); };
    curve.getSmooth = [this] { return value (params::FieldSmooth); };

    refresh();
    startTimerHz (15);
}

void InsertEditor::refresh()
{
    const int k = juce::roundToInt (value (params::FieldKind));
    const int track = juce::roundToInt (value (params::FieldRingTrack));
    if (k != shownKind || track != shownTrack)
    {
        shownKind = k;
        shownTrack = track;
        const bool isFilter = k == params::KindFilter, isShaper = k == params::KindShaper;
        const bool isDist = k == params::KindDistortion, isRing = k == params::KindRing;
        filterType.setVisible (isFilter);
        for (auto* c : { &cutoff, &res, &drive, &keyTrack })
            c->setVisible (isFilter);
        shaperMode.setVisible (isShaper);
        curve.setVisible (isShaper);
        for (auto* c : { &smooth, &floor, &pre, &post })
            c->setVisible (isShaper);
        distMode.setVisible (isDist);
        transfer.setVisible (isDist);
        for (auto* c : { &distDrive, &distShape, &distOut })
            c->setVisible (isDist);
        ringMode.setVisible (isRing);
        ringTrack.setVisible (isRing);
        ringRatio.setVisible (isRing && track == 0);
        ringHz.setVisible (isRing && track != 0);
        const bool isRes = k == params::KindResonator, isFlanger = k == params::KindFlanger, isFormant = k == params::KindFormant;
        resMode.setVisible (isRes);
        for (auto* c : { &resTune, &resDecay, &resBright })
            c->setVisible (isRes);
        for (auto* c : { &flRate, &flDepth, &flDelay, &flFeedback })
            c->setVisible (isFlanger);
        for (auto* c : { &fmVowel, &fmShift, &fmSharp })
            c->setVisible (isFormant);
        response.setVisible (isFilter || isRes || isFlanger || isFormant);
        shownResponse.fill (-1.0e9f);
        mix.setVisible (k != params::KindOff);
        resized();
        repaint();
    }
    if (shownKind == params::KindDistortion)
    {
        const int m = juce::roundToInt (value (params::FieldDistMode));
        const float d = value (params::FieldDistDrive), sh = value (params::FieldDistShape);
        if (m != transfer.mode || ! juce::exactlyEqual (d, transfer.driveDb) || ! juce::exactlyEqual (sh, transfer.shape))
        {
            transfer.mode = m;
            transfer.driveDb = d;
            transfer.shape = sh;
            transfer.repaint();
        }
    }
    updateResponse();
    if (shownKind == params::KindShaper)
    {
        const float f = value (params::FieldFloor), s = value (params::FieldSmooth);
        if (! juce::exactlyEqual (f, shownFloor) || ! juce::exactlyEqual (s, shownSmooth))
        {
            shownFloor = f;
            shownSmooth = s;
            curve.repaint();
        }
    }
}

void InsertEditor::updateResponse()
{
    if (! response.isVisible())
        return;
    std::array<float, 8> now {};
    int first = 0;
    if (shownKind == params::KindFilter) first = params::FieldFilter;   // model, cutoff, res, drive
    else if (shownKind == params::KindResonator) first = params::FieldResMode;
    else if (shownKind == params::KindFlanger) first = params::FieldFlRate;
    else first = params::FieldFmVowel;
    for (int i = 0; i < 4 && first + i < params::kNumInsertFields && params::fieldBelongsTo (first + i, shownKind); ++i)
        now[(size_t) i] = value (first + i);
    if (shownKind == params::KindFilter)
    {
        now[4] = (float) cutoff.getLiveValue();   // where modulation has it now
        now[5] = (float) res.getLiveValue();
        now[6] = (float) drive.getLiveValue();
    }
    if (now == shownResponse)
        return;
    shownResponse = now;
    response.markers.clear();
    response.liveMagnitude = nullptr;
    response.caption = {};
    response.dbTop = 18.0f;
    response.dbBottom = -36.0f;
    if (shownKind == params::KindFilter)
    {
        // The real filter's impulse response through an FFT, so every model draws as it sounds
        FilterSettings s;
        s.type = juce::jlimit (0, kNumFilterTypes - 1, juce::roundToInt (now[0]));
        s.cutoff = now[1];
        s.res = now[2];
        s.drive = now[3];
        response.dbTop = 24.0f;
        response.dbBottom = -48.0f;
        if (s.type == FilterSampleHold)
        {
            response.caption = "no fixed response";
            response.magnitude = nullptr;
        }
        else
        {
            constexpr double rate = 48000.0;
            constexpr int size = 8192;   // ~6 Hz bins, enough for the 20 Hz end
            auto responseOf = [] (const FilterSettings& fs) -> std::function<float (float)>
            {
                std::vector<float> ir ((size_t) size);
                FilterSlot::impulseResponse (fs, rate, ir.data(), size);
                std::vector<std::complex<double>> spec (ir.begin(), ir.end());
                Fft (size).forward (spec.data());
                auto mags = std::make_shared<std::vector<float>> ((size_t) size / 2 + 1);
                for (size_t i = 0; i < mags->size(); ++i)
                    (*mags)[i] = (float) std::abs (spec[i]);
                return [mags] (float hz)
                {
                    const float bin = hz / (float) rate * (float) size;
                    const int b0 = juce::jlimit (0, (int) mags->size() - 2, (int) bin);
                    const float t = juce::jlimit (0.0f, 1.0f, bin - (float) b0);
                    return (*mags)[(size_t) b0] * (1.0f - t) + (*mags)[(size_t) b0 + 1] * t;
                };
            };
            response.magnitude = responseOf (s);
            // Modulated: a lighter curve where the newest voice's filter currently is
            FilterSettings m = s;
            m.cutoff = now[4];
            m.res = now[5];
            m.drive = now[6];
            if (std::abs (m.cutoff - s.cutoff) > 1.0e-3f * s.cutoff || std::abs (m.res - s.res) > 1.0e-4f
                || std::abs (m.drive - s.drive) > 1.0e-4f)
                response.liveMagnitude = responseOf (m);
        }
    }
    else if (shownKind == params::KindResonator)
    {
        ResonatorSettings s;
        s.mode = static_cast<ResonatorMode> (juce::jlimit (0, (int) ResonatorMode::Count - 1, juce::roundToInt (now[0])));
        s.tune = now[1];
        s.decayMs = now[2];
        s.bright = now[3];
        const auto bands = Resonator::bands (s, 48.0f);   // shown at C3
        for (const auto& b : bands)
            response.markers.push_back (b.hz);
        response.caption = "at C3";
        response.magnitude = [bands] (float hz)
        {
            float m = 0.0f;
            for (const auto& b : bands)
                m += Resonator::Bank::magnitude (b, hz);
            return m;
        };
    }
    else if (shownKind == params::KindFlanger)
    {
        FlangerSettings s;
        s.rateHz = now[0];
        s.depth = now[1];
        s.delayMs = now[2];
        s.feedback = now[3];
        response.caption = "at the sweep's centre";
        response.magnitude = [s] (float hz) { return Flanger::magnitude (s, hz); };
    }
    else
    {
        FormantSettings s;
        s.vowel = now[0];
        s.shift = now[1];
        s.sharp = now[2];
        const auto bands = Formant::bands (s);
        response.caption = params::vowelText (s.vowel);
        response.magnitude = [bands] (float hz)
        {
            float m = 0.0f;
            for (const auto& b : bands)
                m += Formant::Bank::magnitude (b, hz);
            return m;
        };
    }
    response.repaint();
}

void InsertEditor::paint (juce::Graphics& g)
{
    g.setColour (theme::textMuted);
    g.setFont (theme::font (10.5f, true));
    if (shownKind != params::KindOff && shownKind != params::KindFlanger && shownKind != params::KindFormant)
        g.drawText (shownKind == params::KindFilter ? "MODEL" : "MODE", modelLabel, juce::Justification::centredRight);
    if (shownKind == params::KindRing)
        g.drawText ("CARRIER", trackLabel, juce::Justification::centredRight);
}

void InsertEditor::resized()
{
    auto b = getLocalBounds();
    auto top = b.removeFromTop (24);
    kind.setBounds (top.removeFromLeft (100));
    top.removeFromLeft (8);
    modelLabel = top.removeFromLeft (48);
    top.removeFromLeft (6);
    filterType.setBounds (top.removeFromLeft (juce::jmin (150, top.getWidth())));
    shaperMode.setBounds (filterType.getBounds().withWidth (juce::jmin (110, filterType.getWidth())));
    distMode.setBounds (shaperMode.getBounds());
    resMode.setBounds (shaperMode.getBounds());
    ringMode.setBounds (filterType.getBounds().withWidth (juce::jmin (96, filterType.getWidth())));
    top.setLeft (ringMode.getRight());
    top.removeFromLeft (4);
    trackLabel = top.removeFromLeft (juce::jmin (52, top.getWidth()));
    top.removeFromLeft (6);
    ringTrack.setBounds (top.removeFromLeft (juce::jmin (84, top.getWidth())));
    b.removeFromTop (8);

    if (shownKind == params::KindDistortion)
    {
        transfer.setBounds (b.removeFromLeft (b.getWidth() * 2 / 5).withTrimmedBottom (4));
        b.removeFromLeft (6);
        auto knobs = b.withSizeKeepingCentre (b.getWidth(), juce::jmin (b.getHeight(), 96)).withY (b.getY());
        const int w = knobs.getWidth() / 4;
        for (auto* k : { &distDrive, &distShape, &distOut, &mix })
            k->setBounds (knobs.removeFromLeft (w));
    }
    else if (shownKind == params::KindRing)
    {
        auto knobs = b.withSizeKeepingCentre (b.getWidth(), juce::jmin (b.getHeight(), 96)).withY (b.getY());
        const int w = knobs.getWidth() / 5;
        auto first = knobs.removeFromLeft (w);
        ringRatio.setBounds (first);
        ringHz.setBounds (first);
        mix.setBounds (knobs.removeFromLeft (w));
    }
    else if (shownKind == params::KindFilter || shownKind == params::KindResonator || shownKind == params::KindFlanger
             || shownKind == params::KindFormant)
    {
        response.setBounds (b.removeFromLeft (b.getWidth() * 2 / 5).withTrimmedBottom (4));
        b.removeFromLeft (6);
        std::vector<Knob*> ks;
        if (shownKind == params::KindFilter) ks = { &cutoff, &res, &drive, &keyTrack, &mix };
        else if (shownKind == params::KindResonator) ks = { &resTune, &resDecay, &resBright, &mix };
        else if (shownKind == params::KindFlanger) ks = { &flRate, &flDepth, &flDelay, &flFeedback, &mix };
        else ks = { &fmVowel, &fmShift, &fmSharp, &mix };
        // one row while the knobs fit, else two
        const int rows = b.getWidth() / (int) ks.size() < 62 && b.getHeight() >= 150 ? 2 : 1;
        const int perRow = ((int) ks.size() + rows - 1) / rows;
        const int rowH = juce::jmin (96, b.getHeight() / rows);
        for (int r = 0; r < rows; ++r)
        {
            auto row = b.removeFromTop (rowH);
            const int w = row.getWidth() / perRow;
            for (int i = r * perRow; i < juce::jmin ((int) ks.size(), (r + 1) * perRow); ++i)
                ks[(size_t) i]->setBounds (row.removeFromLeft (w));
        }
    }
    else if (shownKind == params::KindShaper)
    {
        curve.setBounds (b.removeFromLeft (b.getWidth() * 11 / 20));
        b.removeFromLeft (6);
        const int rowH = b.getHeight() / 2;
        auto row1 = b.removeFromTop (rowH), row2 = b;
        const int w = row1.getWidth() / 3;
        for (auto* k : { &smooth, &floor, &pre })
            k->setBounds (row1.removeFromLeft (w).withSizeKeepingCentre (w, juce::jmin (rowH, 92)));
        for (auto* k : { &post, &mix })
            k->setBounds (row2.removeFromLeft (w).withSizeKeepingCentre (w, juce::jmin (rowH, 92)));
    }
}

//==============================================================================
LaneMask::SendDial::SendDial (juce::Colour c) : juce::Slider (juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::NoTextBox), colour (c)
{
    setMouseDragSensitivity (120);
}

void LaneMask::SendDial::paint (juce::Graphics& g)
{
    auto r = getLocalBounds().toFloat().reduced (1.5f);
    const float d = juce::jmin (r.getWidth(), r.getHeight());
    r = r.withSizeKeepingCentre (d, d);
    const float stroke = juce::jmax (2.0f, d * 0.16f);
    const float radius = (d - stroke) * 0.5f;
    const auto centre = r.getCentre();
    const float start = juce::MathConstants<float>::pi * 1.25f, end = juce::MathConstants<float>::pi * 2.75f;
    const float t = (float) valueToProportionOfLength (getValue());

    juce::Path track, fill;
    track.addCentredArc (centre.x, centre.y, radius, radius, 0.0f, start, end, true);
    g.setColour (theme::panelBorder);
    g.strokePath (track, juce::PathStrokeType (stroke, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    if (t > 0.001f)
    {
        fill.addCentredArc (centre.x, centre.y, radius, radius, 0.0f, start, start + (end - start) * t, true);
        g.setColour (colour);
        g.strokePath (fill, juce::PathStrokeType (stroke, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    }
}

LaneMask::LaneMask (juce::AudioProcessorValueTreeState& state, const juce::String& paramID, juce::StringArray sendIDs)
{
    if (auto* param = state.getParameter (paramID))
    {
        attachment = std::make_unique<juce::ParameterAttachment> (*param, [this] (float v)
        {
            value = juce::roundToInt (v);
            updateSends();
            repaint();
        });
        attachment->sendInitialUpdate();
    }
    for (int l = 0; l < sendIDs.size() && l < kNumLanes; ++l)
    {
        auto slider = std::make_unique<SendDial> (laneColour (l));
        auto* raw = slider.get();
        addAndMakeVisible (*slider);
        sendAttachments.push_back (std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment> (state, sendIDs[l], *slider));
        slider->setDoubleClickReturnValue (true, 1.0);
        auto updateTip = [raw, l]
        {
            raw->setTooltip ("Lane " + juce::String (l + 1) + " send: " + juce::String (juce::roundToInt (raw->getValue() * 100.0)) + " % (drag; double-click: 100 %)");
            raw->repaint();
        };
        slider->onValueChange = updateTip;
        updateTip();
        sends.push_back (std::move (slider));
    }
    updateSends();
    setTooltip ("The lanes this feeds: click to toggle");
    setMouseCursor (juce::MouseCursor::PointingHandCursor);
}

void LaneMask::setPath (ModerProcessor& p, int pathIndex, std::function<bool()> soundingFn)
{
    processor = &p;
    path = pathIndex;
    sounding = std::move (soundingFn);
    if (sounding != nullptr)
        startTimerHz (4);   // the source may be switched on or off elsewhere
}

void LaneMask::timerCallback()
{
    if (silent() != shownSilent)
    {
        shownSilent = silent();
        repaint();
    }
}

juce::String LaneMask::getTooltip()
{
    juce::String t;
    if (silent())
        t << "This feeds no lane, so it is silent: turn on at least one lane.\n\n";
    if (processor != nullptr)
        for (int l = 0; l < kNumLanes; ++l)
            if (box (l).contains (hover))
                return t + LanePanel::summary (*processor, path, l) + ((value >> l & 1) != 0 ? " (on: click to stop feeding it)" : " (click to feed it)");
    return t + juce::SettableTooltipClient::getTooltip();
}

LaneMask::~LaneMask()
{
    stopTimer();
    attachment.reset();
    sendAttachments.clear();
}

void LaneMask::updateSends()
{
    for (size_t l = 0; l < sends.size(); ++l)
        sends[l]->setAlpha ((value >> l & 1) != 0 ? 1.0f : 0.35f);
}

juce::Rectangle<float> LaneMask::cell (int lane) const
{
    const float w = (float) getWidth() / (float) kNumLanes;
    return { (float) lane * w, 0.0f, w, (float) getHeight() };
}

juce::Rectangle<float> LaneMask::box (int lane) const
{
    auto c = cell (lane);
    if (hasSends())
        return c.removeFromLeft (juce::jmin (c.getWidth() * 0.5f, 20.0f)).reduced (1.0f, 0.0f);
    if (chipWidth > 0.0f)
        return c.withSizeKeepingCentre (juce::jmin (chipWidth, c.getWidth() - 3.0f), c.getHeight());
    return c.reduced (1.5f, 0.0f);
}

void LaneMask::resized()
{
    for (size_t l = 0; l < sends.size(); ++l)
    {
        auto c = cell ((int) l);
        c.removeFromLeft (box ((int) l).getRight() - c.getX());
        const float d = juce::jmin (c.getWidth() - 2.0f, c.getHeight() + 2.0f);
        sends[l]->setBounds (c.withSizeKeepingCentre (d, d).toNearestInt());
    }
}

void LaneMask::paint (juce::Graphics& g)
{
    for (int l = 0; l < kNumLanes; ++l)
    {
        const bool on = (value >> l & 1) != 0;
        const auto r = box (l).withSizeKeepingCentre (box (l).getWidth(), juce::jmin (box (l).getHeight(), 18.0f));
        const auto c = laneColour (l);
        g.setColour (on ? c : theme::panel);
        g.fillRoundedRectangle (r, 4.0f);
        g.setColour (on ? c : theme::panelBorder.darker (0.05f));
        g.drawRoundedRectangle (r, 4.0f, 1.0f);
        g.setColour (on ? juce::Colours::white : theme::textMuted);
        g.setFont (theme::font (10.5f, true));
        g.drawText (juce::String (l + 1), r, juce::Justification::centred);
    }
    shownSilent = silent();
    if (shownSilent)   // a sounding source on no lane: outline the toggles
    {
        auto all = box (0).getUnion (box (kNumLanes - 1));
        all = all.withSizeKeepingCentre (all.getWidth() + 3.0f, juce::jmin (all.getHeight(), 18.0f) + 3.0f);
        g.setColour (kWarning);
        g.drawRoundedRectangle (all, 5.0f, 1.4f);
    }
}

void LaneMask::mouseDown (const juce::MouseEvent& e)
{
    if (attachment == nullptr)
        return;
    for (int l = 0; l < kNumLanes; ++l)
        if (box (l).contains (e.position))
        {
            attachment->setValueAsCompleteGesture ((float) (value ^ (1 << l)));
            return;
        }
}

//==============================================================================
LaneEditor::LaneEditor (ModerProcessor& p, int pa, int la, juce::Colour c)
    : processor (p), path (pa), lane (la),
      output (p.state(), params::laneId (pa, la, "out"), c,
              pa == params::kVoicePath ? "Where the lane goes: main out, a bus (its effects are in the Buses tab), or into a later lane"
                                       : "Where the lane goes: the path's output, or into a later lane (chains longer than three inserts)")
{
    addAndMakeVisible (output);
    timerCallback();
    startTimerHz (5);
}

void LaneEditor::timerCallback()
{
    const auto names = LanePanel::feeders (processor, path, lane);
    const auto text = names.isEmpty() ? juce::String ("nothing (route a source here with its lane toggles)")
                                      : names.joinIntoString (", ");
    if (text != fedBy)
    {
        fedBy = text;
        repaint();
    }
}

void LaneEditor::paint (juce::Graphics& g)
{
    g.setColour (theme::textMuted);
    g.setFont (theme::font (10.5f, true));
    g.drawText ("OUTPUT", outputLabel, juce::Justification::centredRight);
    g.drawText ("FED BY", fedLabel, juce::Justification::centredRight);
    g.setFont (theme::font (11.0f));
    g.setColour (theme::textStrong);
    g.drawFittedText (fedBy, fedText, juce::Justification::centredLeft, 2);
}

void LaneEditor::resized()
{
    auto b = getLocalBounds();
    auto top = b.removeFromTop (24);
    outputLabel = top.removeFromLeft (52);
    top.removeFromLeft (6);
    output.setBounds (top.removeFromLeft (juce::jmin (96, top.getWidth())));
    top.removeFromLeft (10);
    fedLabel = top.removeFromLeft (juce::jmin (48, top.getWidth()));
    top.removeFromLeft (6);
    fedText = top;
}

//==============================================================================
/** One lane: number (click: its routing), output tag, volume and pan, then its inserts and an add button. */
class LanePanel::Column final : public juce::Component, public juce::DragAndDropTarget, public juce::TooltipClient
{
public:
    struct Chip final : public juce::Component, public juce::SettableTooltipClient
    {
        Column& column;
        const int slot;
        juce::String text;
        bool selected = false, dragging = false;

        Chip (Column& c, int s) : column (c), slot (s)
        {
            setTooltip ("Click to edit, drag to reorder or move to another lane, right-click for type / remove");
            setMouseCursor (juce::MouseCursor::DraggingHandCursor);
        }
        void paint (juce::Graphics& g) override
        {
            const auto c = laneColour (column.lane);
            auto r = getLocalBounds().toFloat().reduced (1.0f);
            g.setColour (c.withAlpha (selected ? 0.22f : 0.1f));
            g.fillRoundedRectangle (r, 7.0f);
            g.setColour (selected ? c : c.withAlpha (0.45f));
            g.drawRoundedRectangle (r, 7.0f, selected ? 2.0f : 1.2f);
            g.setColour (theme::textStrong.withAlpha (dragging ? 0.4f : 1.0f));
            g.setFont (theme::font (11.0f, true));
            g.drawFittedText (text, getLocalBounds().reduced (6, 0), juce::Justification::centred, 1, 0.8f);
        }
        void mouseDown (const juce::MouseEvent& e) override
        {
            if (e.mods.isPopupMenu())
            {
                column.owner.select (slot);
                column.owner.showInsertMenu (slot, *this);
            }
        }
        void mouseDrag (const juce::MouseEvent& e) override
        {
            if (e.mods.isPopupMenu() || e.getDistanceFromDragStart() < 5 || dragging)
                return;
            if (auto* container = juce::DragAndDropContainer::findParentDragContainerFor (this))
            {
                dragging = true;
                repaint();
                container->startDragging ("fx" + juce::String (slot), this);
            }
        }
        void mouseUp (const juce::MouseEvent& e) override
        {
            const bool wasDragging = dragging;
            dragging = false;
            repaint();
            if (! wasDragging && ! e.mods.isPopupMenu())
                column.owner.select (column.owner.selected == slot ? -1 : slot);   // click again to close
        }
    };

    Column (LanePanel& o, int l)
        : owner (o), lane (l),
          volume (o.processor.state(), params::laneId (o.path, l, "volume"), "Vol", laneColour (l)),
          pan (o.processor.state(), params::laneId (o.path, l, "pan"), "Pan", laneColour (l)),
          meter (o.processor.uiVoices().laneLevel[(size_t) o.path][(size_t) l][0],
                 o.processor.uiVoices().laneLevel[(size_t) o.path][(size_t) l][1], laneColour (l))
    {
        volume.slider.setTooltip ("Lane " + juce::String (l + 1) + " level");
        pan.slider.setTooltip ("Lane " + juce::String (l + 1) + " stereo balance");
        addAndMakeVisible (volume);
        addAndMakeVisible (pan);
        addAndMakeVisible (meter);
        addButton.setButtonText ("+");
        addButton.setTooltip ("Add an insert to lane " + juce::String (l + 1));
        addButton.setColour (juce::TextButton::buttonColourId, theme::panel);
        addButton.setColour (juce::TextButton::textColourOffId, laneColour (l));
        addButton.onClick = [this] { owner.showAddMenu (lane, addButton); };
        addAndMakeVisible (addButton);
    }

    void setInserts (const std::vector<std::pair<int, juce::String>>& inserts)
    {
        chips.clear();
        for (const auto& [slot, text] : inserts)
        {
            auto chip = std::make_unique<Chip> (*this, slot);
            chip->text = text;
            chip->selected = owner.selected == slot;
            addAndMakeVisible (*chip);
            chips.push_back (std::move (chip));
        }
        resized();
    }
    void setSelected (int sel)
    {
        for (auto& c : chips)
            if (c->selected != (c->slot == sel))
            {
                c->selected = c->slot == sel;
                c->repaint();
            }
        repaint (badge);
    }

    static constexpr int kHeaderH = 22, kKnobsH = 56, kChipH = 24, kGap = 4, kMeterW = 10;
    int preferredHeight() const { return kHeaderH + kGap + kKnobsH + kGap + (int) chips.size() * (kChipH + kGap) + kChipH + 6; }

    // Channel-strip top: number then output on one row, volume / pan under it, the meter full height on the right
    void resized() override
    {
        auto b = getLocalBounds().reduced (4, 4);
        auto strip = b.removeFromTop (kHeaderH + kGap + kKnobsH);
        meter.setBounds (strip.removeFromRight (kMeterW).reduced (0, 1));
        strip.removeFromRight (4);
        auto header = strip.removeFromTop (kHeaderH);
        badge = header.removeFromLeft (kHeaderH);
        header.removeFromLeft (4);
        outTag = header;
        strip.removeFromTop (kGap);
        volume.setBounds (strip.removeFromLeft (strip.getWidth() / 2));
        pan.setBounds (strip);
        b.removeFromTop (kGap);
        chipTop = b.getY();
        for (auto& c : chips)
        {
            c->setBounds (b.removeFromTop (kChipH));
            b.removeFromTop (kGap);
        }
        addButton.setBounds (b.removeFromTop (kChipH - 2));
    }

    void paint (juce::Graphics& g) override
    {
        const auto c = laneColour (lane);
        const bool live = ! chips.empty() || ! LanePanel::feeders (owner.processor, owner.path, lane).isEmpty();
        g.setColour (c.withAlpha (live ? 0.05f : 0.025f));
        g.fillRoundedRectangle (getLocalBounds().toFloat(), 10.0f);

        const bool sel = owner.selected == kLaneSelection + lane;
        auto bb = badge.toFloat().withSizeKeepingCentre (22.0f, 22.0f);
        // Level halo: a ring around the number that lights with the lane's output (-48 .. 0 dB)
        const float peak = owner.processor.uiVoices().lanePeak[(size_t) owner.path][(size_t) lane].load (std::memory_order_relaxed);
        const float lit = juce::jlimit (0.0f, 1.0f, (juce::Decibels::gainToDecibels (peak, -100.0f) + 48.0f) / 48.0f);
        if (lit > 0.0f)
        {
            g.setColour (c.withAlpha (0.25f + 0.75f * lit));
            g.drawEllipse (bb.expanded (1.5f), 1.0f + 1.5f * lit);
        }
        g.setColour (c.withAlpha (sel ? 1.0f : live ? 0.2f : 0.1f));
        g.fillEllipse (bb);
        g.setColour (sel ? juce::Colours::white : c.withAlpha (live ? 1.0f : 0.55f));
        g.setFont (theme::font (11.5f, true));
        g.drawText (juce::String (lane + 1), bb, juce::Justification::centred);
        if (problem().isNotEmpty())   // a small warning mark on the badge; the tooltip says what is wrong
        {
            auto w = juce::Rectangle<float> (9.0f, 9.0f).withCentre ({ bb.getRight() - 1.0f, bb.getY() + 2.0f });
            g.setColour (kWarning);
            g.fillEllipse (w);
            g.setColour (juce::Colours::white);
            g.setFont (theme::font (8.0f, true));
            g.drawText ("!", w, juce::Justification::centred);
        }

        // Where the lane goes: OUT / MAIN, a bus (voice lanes) or "-> n" (a later lane)
        const int o = juce::roundToInt (owner.processor.state().getRawParameterValue (params::laneId (owner.path, lane, "out"))->load());
        const int target = o > lane + 1 && o <= kNumLanes ? o - 1 : -1;
        const bool voice = owner.path == params::kVoicePath;
        const int bus = voice && target < 0 && o >= params::kLaneOutBus1 ? juce::jmin (o - params::kLaneOutBus1, params::kNumBuses - 1) : -1;
        const auto tc = target >= 0 ? laneColour (target) : bus >= 0 ? busColour (bus) : theme::textMuted;
        auto r = outTag.toFloat().reduced (1.0f, 3.0f);
        g.setColour (tc.withAlpha (bus >= 0 ? 0.16f : 0.12f));
        g.fillRoundedRectangle (r, 6.0f);
        g.setColour (tc.withAlpha (0.6f));
        g.drawRoundedRectangle (r, 6.0f, 1.0f);
        g.setColour (target < 0 && bus < 0 ? theme::textStrong : tc);
        g.setFont (theme::font (10.0f, true));
        const auto arrow = juce::String::fromUTF8 ("\xe2\x86\x92 ");
        g.drawFittedText (target >= 0 ? arrow + juce::String (target + 1)
                            : bus >= 0 ? "BUS " + juce::String (bus + 1)
                            : voice ? juce::String ("MAIN") : juce::String ("OUT"),
                          r.toNearestInt(), juce::Justification::centred, 1, 0.8f);
        shownTarget = target;
        shownBus = bus;

        if (dropIndex >= 0)
        {
            const int y = chipTop + dropIndex * (kChipH + kGap) - kGap / 2;
            g.setColour (c);
            g.fillRoundedRectangle (juce::Rectangle<float> (4.0f, (float) y - 1.5f, (float) getWidth() - 8.0f, 3.0f), 1.5f);
        }
    }

    /** What looks wrong with the lane (empty when nothing does): it is shown as a mark and in the tooltip. */
    juce::String problem() const
    {
        const auto fed = LanePanel::feeders (owner.processor, owner.path, lane);
        if (! chips.empty() && fed.isEmpty())
            return "Nothing feeds this lane, so its inserts are silent: turn its number on in a slot's voice lanes.";
        if (! fed.isEmpty() && rawParam (owner.processor, params::laneId (owner.path, lane, "volume")) <= 0.0f)
            return "This lane is fed but its volume is at 0: nothing comes out.";
        return {};
    }

    juce::String getTooltip() override
    {
        const auto fed = LanePanel::feeders (owner.processor, owner.path, lane);
        juce::String t = "Lane " + juce::String (lane + 1) + ": an effect chain. "
                       + (fed.isEmpty() ? juce::String ("Fed by nothing yet.") : "Fed by " + fed.joinIntoString (", ") + ".")
                       + " Goes to " + (shownTarget >= 0 ? "lane " + juce::String (shownTarget + 1)
                                        : shownBus >= 0 ? "bus " + juce::String (shownBus + 1)
                                        : owner.path == params::kVoicePath ? juce::String ("main out") : juce::String ("the oscillator's output"))
                       + ". Click the number for its routing, the tag on the right to change where it goes.";
        if (const auto p = problem(); p.isNotEmpty())
            t << "\n\n" << p;
        return t;
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        if (badge.contains (e.getPosition()))
            owner.select (owner.selected == kLaneSelection + lane ? -1 : kLaneSelection + lane);
        else if (outTag.contains (e.getPosition()))
        {
            juce::PopupMenu menu;   // item id = choice index + 1
            if (owner.path == params::kVoicePath)
            {
                menu.addItem (1, "Main out", true, shownTarget < 0 && shownBus < 0);
                for (int b = 0; b < params::kNumBuses; ++b)
                    menu.addItem (params::kLaneOutBus1 + b + 1, "Bus " + juce::String (b + 1), true, shownTarget < 0 && shownBus == b);
                if (lane + 1 < kNumLanes)
                    menu.addSeparator();
            }
            else
                menu.addItem (1, "Oscillator output", true, shownTarget < 0);
            for (int l = lane + 1; l < kNumLanes; ++l)
                menu.addItem (l + 2, "Into lane " + juce::String (l + 1), true, shownTarget == l);
            juce::Component::SafePointer<Column> safe (this);
            menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (this), [safe] (int id)
            {
                if (safe == nullptr || id <= 0)
                    return;
                if (auto* param = safe->owner.processor.state().getParameter (params::laneId (safe->owner.path, safe->lane, "out")))
                    param->setValueNotifyingHost (param->convertTo0to1 ((float) (id - 1)));
                safe->repaint();
            });
        }
    }

    // Dropping a dragged insert: at the gap nearest the pointer
    bool isInterestedInDragSource (const SourceDetails& d) override { return d.description.toString().startsWith ("fx"); }
    void itemDragMove (const SourceDetails& d) override
    {
        const int i = juce::jlimit (0, (int) chips.size(), (d.localPosition.y - chipTop + kChipH / 2) / (kChipH + kGap));
        if (i != dropIndex)
        {
            dropIndex = i;
            repaint();
        }
    }
    void itemDragExit (const SourceDetails&) override { dropIndex = -1; repaint(); }
    void itemDropped (const SourceDetails& d) override
    {
        const int slot = d.description.toString().substring (2).getIntValue();
        int index = dropIndex;
        dropIndex = -1;
        for (size_t i = 0; i < chips.size(); ++i)   // the dragged chip's own place does not count
            if (chips[i]->slot == slot && (int) i < index)
                --index;
        owner.processor.moveInsert (owner.path, slot, lane, index);
        owner.refresh();
    }

    LanePanel& owner;
    const int lane;
    Knob volume, pan;
    LevelMeter meter;   // the lane's output (after volume and pan)
    juce::TextButton addButton;
    std::vector<std::unique_ptr<Chip>> chips;
    juce::Rectangle<int> badge, outTag;
    int chipTop = 0, dropIndex = -1, shownTarget = -2, shownBus = -1;
};

//==============================================================================
LanePanel::LanePanel (ModerProcessor& p, int pa, juce::Colour c, const juce::String& t)
    : processor (p), path (pa), accent (c), title (t)
{
    for (int l = 0; l < kNumLanes; ++l)
    {
        columns[(size_t) l] = std::make_unique<Column> (*this, l);
        grid.addAndMakeVisible (*columns[(size_t) l]);
    }
    view.setViewedComponent (&grid, false);
    view.setScrollBarsShown (true, false);
    view.setScrollBarThickness (6);
    addAndMakeVisible (view);

    closeButton.setButtonText (juce::String::fromUTF8 ("\xc3\x97  CLOSE"));
    closeButton.setTooltip ("Close the editor");
    closeButton.setMouseCursor (juce::MouseCursor::PointingHandCursor);
    closeButton.onClick = [this] { select (-1); };
    closeButton.setColour (juce::TextButton::buttonColourId, theme::panel);
    closeButton.setColour (juce::TextButton::textColourOffId, theme::textStrong);
    addChildComponent (closeButton);
    refresh();
    startTimerHz (10);
}

LanePanel::~LanePanel()
{
    stopTimer();
    editor.reset();
    for (auto& c : columns)
        c.reset();
}

bool LanePanel::anyActive (ModerProcessor& p, int path)
{
    for (int lane = 0; lane < kNumLanes; ++lane)
        if (! p.laneInserts (path, lane).empty())
            return true;
    return false;
}

juce::StringArray LanePanel::feeders (ModerProcessor& p, int path, int lane)
{
    juce::StringArray names;
    for (int o = 1; o <= params::kNumOscs; ++o)
        for (int s = 0; s < kNumGeneratorSlots; ++s)
            if (juce::roundToInt (rawParam (p, params::slotId (o, s, "type"))) != params::TypeOff
                && (juce::roundToInt (rawParam (p, params::slotLanesId (o, s))) >> lane & 1) != 0)
                names.add ("Osc " + juce::String (o) + " Slot " + juce::String (s + 1));
    for (int l = 0; l < lane; ++l)
        if (juce::roundToInt (rawParam (p, params::laneId (path, l, "out"))) == lane + 1)
            names.add ("Lane " + juce::String (l + 1));
    return names;
}

juce::String LanePanel::summary (ModerProcessor& p, int path, int lane)
{
    const auto arrow = juce::String::fromUTF8 (" \xe2\x86\x92 ");
    juce::StringArray chain;
    for (int slot : p.laneInserts (path, lane))
        chain.add (p.insertLabel (path, slot).upToLastOccurrenceOf (" (", false, false));
    const int o = juce::roundToInt (rawParam (p, params::laneId (path, lane, "out")));
    const bool voice = path == params::kVoicePath;
    const juce::String dest = o > lane + 1 && o <= kNumLanes ? "lane " + juce::String (o)
                            : voice && o >= params::kLaneOutBus1 ? "bus " + juce::String (juce::jmin (o - params::kLaneOutBus1, params::kNumBuses - 1) + 1)
                            : voice ? juce::String ("main out") : juce::String ("oscillator output");
    return "Lane " + juce::String (lane + 1) + ": " + (chain.isEmpty() ? juce::String ("no inserts") : chain.joinIntoString (arrow)) + arrow + dest;
}

void LanePanel::select (int index)
{
    if (index >= 0 && index < kLaneSelection && processor.insertLane (path, index) < 0)
        index = -1;   // not an insert (any more)
    if (index == selected && (index < 0 || editor != nullptr))
        return;
    const bool wasOpen = selected >= 0;
    selected = index;
    if (index < 0)
        editor.reset();
    else if (index >= kLaneSelection)
        editor = std::make_unique<LaneEditor> (processor, path, index - kLaneSelection, laneColour (index - kLaneSelection));
    else
        editor = std::make_unique<InsertEditor> (processor, path, index, laneColour (processor.insertLane (path, index)));
    if (editor != nullptr)
    {
        addAndMakeVisible (*editor);
        editor->sendLookAndFeelChange();   // built unparented: let its sliders pick up the editor's value boxes
    }
    closeButton.setVisible (selected >= 0);
    for (auto& c : columns)
        c->setSelected (selected);
    if (wasOpen != (selected >= 0))
        resized();
    else if (editor != nullptr)
        editor->setBounds (editorArea);
    repaint();
}

void LanePanel::mouseDown (const juce::MouseEvent& e)
{
    if (headerArea.contains (e.getPosition()) || hintArea.contains (e.getPosition()))
        select (-1);
}

void LanePanel::showAddMenu (int lane, juce::Component& target)
{
    juce::PopupMenu menu;
    for (int k = params::KindFilter; k < params::insertKinds.size(); ++k)
        menu.addItem (k, params::insertKinds[k]);
    juce::Component::SafePointer<LanePanel> safe (this);
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&target), [safe, lane] (int kind)
    {
        if (safe == nullptr || kind <= 0)
            return;
        const int slot = safe->processor.addInsert (safe->path, lane, kind);
        if (slot < 0)
        {
            juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::InfoIcon, "Inserts",
                                                    "This path already has " + juce::String (params::kInsertsPerPath) + " inserts.");
            return;
        }
        safe->refresh();
        safe->select (slot);
    });
}

void LanePanel::showInsertMenu (int slot, juce::Component& target)
{
    juce::PopupMenu type;
    const int kind = processor.insertKind (path, slot);
    for (int k = params::KindFilter; k < params::insertKinds.size(); ++k)
        type.addItem (k, params::insertKinds[k], true, k == kind);
    juce::PopupMenu move;
    const int lane = processor.insertLane (path, slot);
    for (int l = 0; l < kNumLanes; ++l)
        move.addItem (100 + l, "Lane " + juce::String (l + 1), l != lane);
    juce::PopupMenu menu;
    menu.addSectionHeader (processor.insertLabel (path, slot));
    menu.addSubMenu ("Type", type);
    menu.addSubMenu ("Move to", move);
    menu.addSeparator();
    menu.addItem (200, "Remove");
    juce::Component::SafePointer<LanePanel> safe (this);
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&target), [safe, slot] (int id)
    {
        if (safe == nullptr || id <= 0)
            return;
        auto& p = safe->processor;
        if (id == 200)
        {
            if (safe->selected == slot)
                safe->select (-1);
            p.removeInsert (safe->path, slot);
        }
        else if (id >= 100)
            p.moveInsert (safe->path, slot, id - 100, -1);
        else
            p.setInsertValue (safe->path, slot, params::FieldKind, (float) id);
        safe->refresh();
    });
}

void LanePanel::refresh()
{
    // Rebuild the chips when the lanes' inserts (or their names) change
    juce::String structure;
    std::array<std::vector<std::pair<int, juce::String>>, kNumLanes> lists;
    bool active = false;
    for (int l = 0; l < kNumLanes; ++l)
    {
        for (int slot : processor.laneInserts (path, l))
        {
            auto text = processor.insertLabel (path, slot);
            text = text.upToLastOccurrenceOf (" (", false, false);   // the column shows the order
            lists[(size_t) l].emplace_back (slot, text);
            structure << slot << ':' << text << ',';
            active = true;
        }
        structure << '|';
    }
    if (structure != shownStructure)
    {
        shownStructure = structure;
        for (int l = 0; l < kNumLanes; ++l)
            columns[(size_t) l]->setInserts (lists[(size_t) l]);
        if (selected >= 0 && selected < kLaneSelection && processor.insertLane (path, selected) < 0)
            select (-1);
        layoutColumns();
    }
    for (auto& c : columns)
        c->repaint();   // fed state, output tag
    if (active != shownActive)
    {
        shownActive = active;
        repaint();
    }
}

void LanePanel::paint (juce::Graphics& g)
{
    if (title.isNotEmpty())
    {
        // Card body, tinted when it has inserts (as SlotCard)
        const auto b = getLocalBounds().toFloat().reduced (1.0f);
        g.setColour (shownActive ? accent.withAlpha (0.06f) : theme::grid.withAlpha (0.5f));
        g.fillRoundedRectangle (b, 12.0f);
        g.setColour (shownActive ? accent.withAlpha (0.35f) : theme::panelBorder);
        g.drawRoundedRectangle (b, 12.0f, 1.2f);

        auto header = headerArea.toFloat();
        auto icon = header.removeFromLeft (24.0f).withSizeKeepingCentre (22.0f, 14.0f);
        for (int row = 0; row < kNumLanes; ++row)
        {
            const float y = icon.getY() + 1.0f + (float) row * 4.0f;
            g.setColour (shownActive ? laneColour (row) : theme::textMuted);
            g.drawLine (icon.getX(), y, icon.getRight(), y, 1.3f);
        }
        header.removeFromLeft (8.0f);
        g.setColour (shownActive ? theme::textStrong : theme::textMuted);
        g.setFont (theme::font (13.0f, true));
        g.drawText (title, header, juce::Justification::centredLeft);
    }

    g.setColour (theme::textMuted);
    g.setFont (theme::font (10.5f));
    g.drawText ("+ adds an insert. Drag inserts to reorder or move them. Click a lane number for its routing.",
                hintArea, juce::Justification::centredLeft);

    if (selected >= 0)
    {
        const int selLane = selected >= kLaneSelection ? selected - kLaneSelection : juce::jmax (0, processor.insertLane (path, selected));
        const auto c = laneColour (selLane);
        const auto f = editorWell.toFloat();
        g.setColour (c.withAlpha (0.07f));
        g.fillRoundedRectangle (f, 10.0f);
        g.setColour (c.withAlpha (0.4f));
        g.drawRoundedRectangle (f, 10.0f, 1.0f);
        g.setColour (c);
        g.setFont (theme::font (11.5f, true));
        g.drawText (selected >= kLaneSelection ? "LANE " + juce::String (selLane + 1) + "  ROUTING"
                                               : "LANE " + juce::String (selLane + 1) + "  " + processor.insertLabel (path, selected).toUpperCase(),
                    editorTitle, juce::Justification::centredLeft);
    }
}

void LanePanel::layoutColumns()
{
    constexpr int gap = 8;
    const int w = juce::jmax (0, view.getWidth() - 8);
    int h = 0;
    for (auto& c : columns)
        h = juce::jmax (h, c->preferredHeight());
    grid.setSize (w, juce::jmax (h, view.getHeight()));
    const int colW = (w - gap * (kNumLanes - 1)) / kNumLanes;
    for (int l = 0; l < kNumLanes; ++l)
        columns[(size_t) l]->setBounds (l * (colW + gap), 0, colW, h);
}

void LanePanel::resized()
{
    auto b = getLocalBounds();
    if (title.isNotEmpty())
    {
        b = b.reduced (12, 0);
        headerArea = b.removeFromTop (38);
        b.removeFromBottom (12);
    }
    hintArea = b.removeFromTop (16).withTrimmedLeft (4);
    b.removeFromTop (6);

    // With an editor open the lanes get up to 45 % (they scroll beyond), the editor the rest
    int contentH = 0;
    for (auto& c : columns)
        contentH = juce::jmax (contentH, c->preferredHeight());
    const int gridH = selected >= 0 ? juce::jmin (contentH, b.getHeight() * 45 / 100) : b.getHeight();
    view.setBounds (b.removeFromTop (gridH));
    layoutColumns();

    b.removeFromTop (8);
    editorWell = b;
    auto inner = b.reduced (10, 0);
    editorTitle = inner.removeFromTop (26);
    closeButton.setBounds (editorTitle.withLeft (editorTitle.getRight() - 72).withSizeKeepingCentre (72, 20).translated (0, 3));
    inner.removeFromBottom (8);
    editorArea = inner;
    if (editor != nullptr)
        editor->setBounds (editorArea);
}

} // namespace moder
