#include "LfoPanel.h"
#include "Theme.h"
#include "../Parameters.h"
#include "moder/Modulation.h"

namespace moder
{

namespace
{
    // Fixed pseudo-random steps so the random shapes have something representative to draw
    constexpr float drawRandoms[] = { 0.55f, -0.35f, 0.85f, -0.75f, 0.15f, -0.2f, 0.7f, -0.55f, 0.3f };

    /** Shape value for drawing: random shapes use 4 steps per drawn cycle. */
    float drawValue (int shape, double p, const ModerProcessor::LfoPull* pull = nullptr)
    {
        const auto s = static_cast<LfoShape> (juce::jlimit (0, (int) LfoShape::Count - 1, shape));
        if (pull != nullptr && lfoShapePullable (s))
            return juce::jlimit (-1.0f, 1.0f, lfoShapeValue (s, p, 0.0f, 0.0f) + lfoPullValue (*pull, p));
        if (s == LfoShape::SampleHold || s == LfoShape::SmoothRandom)
        {
            const double steps = p * 4.0;
            const int k = juce::jlimit (0, 3, (int) steps);
            return lfoShapeValue (s, steps - k, drawRandoms[k], drawRandoms[k + 1]);
        }
        return lfoShapeValue (s, p, 0.0f, 0.0f);
    }

    void drawShapeIcon (juce::Graphics& g, int shape, juce::Rectangle<float> r, float thickness)
    {
        juce::Path p;
        constexpr int n = 40;
        for (int i = 0; i <= n; ++i)
        {
            const double ph = (double) i / n * 0.9999;
            const float x = r.getX() + r.getWidth() * (float) i / (float) n;
            const float y = r.getCentreY() - drawValue (shape, ph) * r.getHeight() * 0.5f;
            i == 0 ? p.startNewSubPath (x, y) : p.lineTo (x, y);
        }
        g.strokePath (p, { thickness, juce::PathStrokeType::mitered, juce::PathStrokeType::rounded });
    }
}

//==============================================================================
LfoShapeSelector::LfoShapeSelector (juce::RangedAudioParameter& param, juce::Colour c)
    : accent (c),
      attachment (param, [this] (float v) { selected = juce::jlimit (0, (int) LfoShape::Count - 1, juce::roundToInt (v)); repaint(); })
{
    attachment.sendInitialUpdate();
    setMouseCursor (juce::MouseCursor::PointingHandCursor);
    setTooltip ("LFO shape: sine, triangle, saw up, saw down, square, sample & hold, smooth random");
}

juce::Rectangle<float> LfoShapeSelector::segment (int index) const
{
    auto b = getLocalBounds().toFloat().reduced (2.0f);
    const float w = b.getWidth() / (float) (int) LfoShape::Count;
    return b.withX (b.getX() + w * (float) index).withWidth (w).reduced (1.5f);
}

void LfoShapeSelector::paint (juce::Graphics& g)
{
    auto b = getLocalBounds().toFloat();
    g.setColour (theme::track);
    g.fillRoundedRectangle (b, b.getHeight() * 0.5f);

    for (int i = 0; i < (int) LfoShape::Count; ++i)
    {
        auto seg = segment (i);
        const bool on = i == selected;
        if (on)
        {
            g.setColour (accent);
            g.fillRoundedRectangle (seg, seg.getHeight() * 0.5f);
        }
        g.setColour (on ? juce::Colours::white : theme::textMuted);
        drawShapeIcon (g, i, seg.withSizeKeepingCentre (juce::jmin (22.0f, seg.getWidth() - 10.0f), seg.getHeight() * 0.42f), 1.8f);
    }
}

void LfoShapeSelector::mouseDown (const juce::MouseEvent& e)
{
    for (int i = 0; i < (int) LfoShape::Count; ++i)
        if (segment (i).contains (e.position))
        {
            attachment.setValueAsCompleteGesture ((float) i);
            if (onPicked)
                onPicked();
        }
}

//==============================================================================
LfoDisplay::LfoDisplay (ModerProcessor& p, int i, juce::Colour a)
    : processor (p), state (p.state()), index (i), accent (a)
{
    voicePhases.fill (-1.0f);
    pull = processor.lfoPull (index);
    startTimerHz (30);
}

void LfoDisplay::timerCallback()
{
    if (! isShowing())
        return;

    auto v = [this] (const char* key) { return state.getRawParameterValue (params::lfoId (index + 1, key))->load(); };
    const std::array<float, 7> now { v ("shape"), v ("phase"), v ("smooth"), v ("delay"), v ("fade"), v ("trigger"), v ("global") };
    const auto& ui = processor.uiVoices();
    const float p = ui.newestLfoPhase[(size_t) index].load (std::memory_order_relaxed);

    // Only the last few notes played; more dots just becomes a mess (free LFOs share one phase)
    std::array<float, ModerProcessor::UiVoices::kVoices> phases {};
    ui.newestLfo (phases, 3, index);
    const bool freeRunning = juce::roundToInt (now[5]) == (int) LfoTrigger::Free || now[6] > 0.5f;   // (global: one LFO)
    bool voicesChanged = false;
    for (size_t k = 0; k < voicePhases.size(); ++k)
    {
        const float vp = freeRunning ? -1.0f : phases[k];
        voicesChanged = voicesChanged || ! juce::exactlyEqual (vp, voicePhases[k]);
        voicePhases[k] = vp;
    }

    // Wired = some matrix slot routes this LFO to a destination
    bool isWired = false;
    for (int m = 0; m < params::kNumModSlots && ! isWired; ++m)
        isWired = juce::roundToInt (state.getRawParameterValue (params::modId (m, "src"))->load()) == (int) lfoModSource (index)
               && processor.modDest (m).isNotEmpty()
               && state.getRawParameterValue (params::modId (m, "on"))->load() > 0.5f;

    const auto storedPull = processor.lfoPull (index);   // presets / undo change it from outside
    const bool pullChanged = ! pulling && storedPull != pull;
    if (pullChanged)
        pull = storedPull;
    const bool pullable = lfoShapePullable (static_cast<LfoShape> (juce::jlimit (0, (int) LfoShape::Count - 1, juce::roundToInt (now[0]))));
    setMouseCursor (pullable ? juce::MouseCursor::UpDownResizeCursor : juce::MouseCursor::NormalCursor);

    if (pullChanged || now != last || ! juce::exactlyEqual (p, livePhase) || voicesChanged || isWired != wired)
    {
        wired = isWired;
        // Random shapes: follow the phase across 4 cycles and record the real output
        auto rel = [] (float ph, float off) { const double r = (double) ph - off; return r - std::floor (r); };
        if (p < 0.0f)
        {
            trace.clear();
            fastLfo = false;
        }
        else if (livePhase < 0.0f || ! juce::exactlyEqual (now[0], last[0]))
        {
            trace.clear();
            sweep = rel (p, now[1]);
        }
        else
        {
            double delta = rel (p, now[1]) - rel (livePhase, last[1]);
            if (delta < 0.0) delta += 1.0;   // wrapped into the next cycle
            fastLfo = delta > 0.25;          // >~7 Hz at 30 fps: a trace would alias
            sweep += delta;
        }

        if (p >= 0.0f)
        {
            trace.push_back ({ sweep, ui.lfoValue[(size_t) index].load (std::memory_order_relaxed) });
            const auto oldest = std::find_if (trace.begin(), trace.end(), [this] (const TracePoint& t) { return t.pos > sweep - 3.9; });
            trace.erase (trace.begin(), oldest);
        }
        last = now;
        livePhase = p;
        repaint();
    }
}

void LfoDisplay::paint (juce::Graphics& g)
{
    auto area = getLocalBounds().toFloat();
    g.setColour (theme::grid.withAlpha (0.55f));
    g.fillRoundedRectangle (area, 12.0f);

    auto plot = area.reduced (14.0f, 16.0f);
    g.setColour (theme::panelBorder);
    g.drawHorizontalLine ((int) plot.getCentreY(), plot.getX(), plot.getRight());
    for (int i = 1; i < 4; ++i)
        g.drawVerticalLine ((int) (plot.getX() + plot.getWidth() * (float) i / 4.0f), plot.getY(), plot.getBottom());

    const int shape = juce::roundToInt (last[0]);
    const float smooth = last[2];
    const bool oneShot = juce::roundToInt (last[5]) == (int) LfoTrigger::OneShot;

    // One cycle as it is evaluated (the phase knob shifts the start point), smoothed like the engine.
    // Random shapes draw 4 cycles (one random step each), so the width spans 4 LFO periods.
    const bool randomShape = shape == (int) LfoShape::SampleHold || shape == (int) LfoShape::SmoothRandom;
    const float cyclesDrawn = randomShape ? 4.0f : 1.0f;
    constexpr int n = 240;
    std::array<float, n + 1> ys {};
    const double drawOffset = (double) last[1] / cyclesDrawn;   // phase knob shifts within one cycle
    float y = drawValue (shape, std::fmod (drawOffset, 1.0), &pull);
    const float alpha = smooth > 0.0f ? 1.0f - std::exp (-1.0f / (smooth * 0.25f * (float) n / cyclesDrawn)) : 1.0f;
    for (int pass = 0; pass < 2; ++pass)   // second pass: settled (periodic) smoothing
        for (int i = 0; i <= n; ++i)
        {
            double ph = (double) i / n * 0.99999 + drawOffset;
            ph -= std::floor (ph);
            y += (drawValue (shape, ph, &pull) - y) * alpha;
            ys[(size_t) i] = y;
        }

    if (! randomShape && hoverX >= 0.0f && canPull())   // what a pull will touch (the wheel sets the width)
    {
        const float w = pullWidth * plot.getWidth();
        g.setColour (accent.withAlpha (0.10f));
        g.fillRect (juce::Rectangle<float> (hoverX - w, plot.getY(), 2.0f * w, plot.getHeight()).getIntersection (plot));
    }

    auto toY = [&plot] (float v) { return plot.getCentreY() - v * plot.getHeight() * 0.5f; };
    auto sweepX = [&plot] (double pos) { return plot.getX() + plot.getWidth() * (float) (std::fmod (pos, 4.0) / 4.0); };
    const bool live = wired && livePhase >= 0.0f;   // unwired: just the shape, no live dots
    const bool tracing = randomShape && live && ! fastLfo && ! trace.empty();

    if (tracing)
    {
        // Real output, sweeping left to right; the gap ahead of the dot is where the old sweep is erased
        juce::Path line;
        float prevX = 0.0f;
        for (size_t k = 0; k < trace.size(); ++k)
        {
            const float x = sweepX (trace[k].pos), py = toY (trace[k].value);
            (k == 0 || x < prevX) ? line.startNewSubPath (x, py) : line.lineTo (x, py);
            prevX = x;
        }
        g.setColour (accent);
        g.strokePath (line, { 2.6f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded });
    }
    else
    {
        juce::Path line;
        for (int i = 0; i <= n; ++i)
        {
            const float x = plot.getX() + plot.getWidth() * (float) i / (float) n;
            i == 0 ? line.startNewSubPath (x, toY (ys[(size_t) i])) : line.lineTo (x, toY (ys[(size_t) i]));
        }

        juce::Path fill (line);
        fill.lineTo (plot.getRight(), plot.getCentreY());
        fill.lineTo (plot.getX(), plot.getCentreY());
        fill.closeSubPath();
        g.setColour (accent.withAlpha (0.14f));
        g.fillPath (fill);
        g.setColour (accent);
        g.strokePath (line, { 2.6f, juce::PathStrokeType::mitered, juce::PathStrokeType::rounded });
    }

    auto curvePoint = [&] (float phase)
    {
        double rel = phase - last[1];
        rel -= std::floor (rel);
        const int i = juce::jlimit (0, n, juce::roundToInt (rel * n));
        return juce::Point<float> (plot.getX() + plot.getWidth() * (float) i / (float) n, toY (ys[(size_t) i]));
    };

    // Poly: the other sounding voices, smaller and behind the newest voice's dot. Random shapes
    // are skipped: every voice has its own random steps, so they don't sit on the drawn curve.
    // Voices on (nearly) the same spot as an already drawn dot are drawn once.
    if (live && ! randomShape)
    {
        std::array<juce::Point<float>, std::tuple_size_v<decltype (voicePhases)> + 1> drawn;
        size_t numDrawn = 0;
        drawn[numDrawn++] = curvePoint (livePhase);
        for (float vp : voicePhases)
        {
            if (vp < 0.0f)
                continue;
            const auto pt = curvePoint (vp);
            if (std::any_of (drawn.begin(), drawn.begin() + (std::ptrdiff_t) numDrawn,
                             [pt] (juce::Point<float> d) { return d.getDistanceFrom (pt) < 4.0f; }))
                continue;
            drawn[numDrawn++] = pt;
            auto dot = juce::Rectangle<float> (8.0f, 8.0f).withCentre (pt);
            g.setColour (juce::Colours::white.withAlpha (0.85f));
            g.fillEllipse (dot);
            g.setColour (accent.withAlpha (0.7f));
            g.drawEllipse (dot, 1.8f);
        }
    }

    // Live position
    if (live)
    {
        juce::Point<float> pt;
        if (tracing)
        {
            pt = { sweepX (trace.back().pos), toY (trace.back().value) };
        }
        else if (randomShape)
        {
            const int i = juce::jlimit (0, n, juce::roundToInt (std::fmod (sweep, 4.0) / 4.0 * n));
            pt = { plot.getX() + plot.getWidth() * (float) i / (float) n, toY (ys[(size_t) i]) };
        }
        else
        {
            pt = curvePoint (livePhase);
        }
        g.setColour (accent.withAlpha (0.25f));
        g.drawVerticalLine ((int) pt.x, plot.getY(), plot.getBottom());
        auto dot = juce::Rectangle<float> (12.0f, 12.0f).withCentre (pt);
        g.setColour (juce::Colours::white);
        g.fillEllipse (dot);
        g.setColour (accent);
        g.drawEllipse (dot, 2.4f);
    }

    g.setColour (theme::textMuted);
    g.setFont (theme::font (10.0f, true));
    if (oneShot)
        g.drawText ("ONE SHOT", area.reduced (10.0f, 6.0f), juce::Justification::topRight);
    if (! randomShape && (pulling || isMouseOver()))
        g.drawText ("PULL: drag the shape.  Wheel = width, double-click = reset", area.reduced (10.0f, 4.0f), juce::Justification::bottomLeft);
}

//==============================================================================
// Pull (the wave editor's PULL): the point under the mouse follows it, neighbours follow with a soft bump

bool LfoDisplay::canPull() const
{
    return lfoShapePullable (static_cast<LfoShape> (juce::jlimit (0, (int) LfoShape::Count - 1, juce::roundToInt (last[0]))));
}

juce::Rectangle<float> LfoDisplay::plotArea() const
{
    return getLocalBounds().toFloat().reduced (14.0f, 16.0f);
}

double LfoDisplay::phaseAt (float x) const
{
    const auto plot = plotArea();
    double ph = (double) juce::jlimit (0.0f, 1.0f, (x - plot.getX()) / plot.getWidth()) + (double) last[1];
    return ph - std::floor (ph);
}

float LfoDisplay::valueAt (float y) const
{
    const auto plot = plotArea();
    return juce::jlimit (-1.0f, 1.0f, (plot.getCentreY() - y) / (plot.getHeight() * 0.5f));
}

void LfoDisplay::mouseDown (const juce::MouseEvent& e)
{
    if (! canPull() || e.mods.isPopupMenu())
        return;
    pulling = true;
    pullBase = pull;
    pullAt = phaseAt (e.position.x);
    const auto shape = static_cast<LfoShape> (juce::roundToInt (last[0]));
    grabValue = lfoShapeValue (shape, pullAt, 0.0f, 0.0f) + lfoPullValue (pullBase, pullAt);
    hoverX = juce::jlimit (plotArea().getX(), plotArea().getRight(), e.position.x);
    mouseDrag (e);
}

void LfoDisplay::mouseDrag (const juce::MouseEvent& e)
{
    if (! pulling)
        return;
    dragY = e.position.y;
    applyPull();
}

void LfoDisplay::applyPull()
{
    pull = pullBase;
    lfoPullBump (pull, pullAt, valueAt (dragY) - grabValue, (double) pullWidth);
    processor.setLfoPull (index, pull);
    repaint();
}

void LfoDisplay::mouseUp (const juce::MouseEvent&)
{
    pulling = false;
    if (! isMouseOver())
        hoverX = -1.0f;
    repaint();
}

void LfoDisplay::mouseDoubleClick (const juce::MouseEvent&)
{
    if (! canPull())
        return;
    resetPull();
}

void LfoDisplay::resetPull()
{
    pulling = false;
    pull = {};
    processor.setLfoPull (index, pull);
    repaint();
}

void LfoDisplay::mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& w)
{
    if (! canPull())
    {
        Component::mouseWheelMove (e, w);
        return;
    }
    pullWidth = juce::jlimit (0.01f, 0.3f, pullWidth * std::exp (0.6f * w.deltaY));
    if (pulling)
        applyPull();   // like the wave editor: the wheel reshapes the pull being dragged
    repaint();
}

void LfoDisplay::mouseEnter (const juce::MouseEvent& e) { mouseMove (e); }
void LfoDisplay::mouseExit (const juce::MouseEvent&) { if (! pulling) hoverX = -1.0f; repaint(); }
void LfoDisplay::mouseMove (const juce::MouseEvent& e)
{
    hoverX = juce::jlimit (plotArea().getX(), plotArea().getRight(), e.position.x);
    repaint();
}

//==============================================================================
LfoScopeToggle::LfoScopeToggle (juce::Colour c) : juce::Button ("global"), accent (c)
{
    setClickingTogglesState (true);
    setMouseCursor (juce::MouseCursor::PointingHandCursor);
    setTooltip ("VOICE: every note runs its own LFO.\n"
                "GLOBAL: one LFO for the whole synth. All voices move together, it keeps running between notes, "
                "and it can also modulate the bus effects, bus volume and pan. Notes still restart it (Trigger).");
}

void LfoScopeToggle::paintButton (juce::Graphics& g, bool highlighted, bool down)
{
    // Segmented pill:  [ VOICE | GLOBAL ]  - the active side is a raised knob in the accent colour
    auto b = getLocalBounds().toFloat().reduced (1.0f, 1.0f);
    const bool global = getToggleState();
    const bool hoverRight = highlighted && getMouseXYRelative().x >= getWidth() / 2;

    g.setColour (theme::track);
    g.fillRoundedRectangle (b, b.getHeight() * 0.5f);

    auto left = b.withWidth (b.getWidth() * 0.5f), right = left.withX (b.getCentreX());
    auto knob = (global ? right : left).reduced (1.5f);
    if (down)
        knob = knob.reduced (0.5f);
    g.setColour (accent.withAlpha (highlighted ? 0.95f : 0.85f));
    g.fillRoundedRectangle (knob, knob.getHeight() * 0.5f);

    g.setFont (theme::font (10.0f, true).withExtraKerningFactor (0.06f));
    auto label = [&] (juce::Rectangle<float> seg, const char* text, bool active, bool hover)
    {
        g.setColour (active ? juce::Colours::white : hover ? theme::textStrong.withAlpha (0.75f) : theme::textMuted);
        g.drawText (text, seg, juce::Justification::centred);
    };
    label (left, "VOICE", ! global, highlighted && ! hoverRight && global);
    label (right, "GLOBAL", global, hoverRight && ! global);
}

//==============================================================================
LfoPanel::LfoPanel (ModerProcessor& p, int i, juce::Colour accent)
    : scope (accent),
      shape (*p.state().getParameter (params::lfoId (i + 1, "shape")), accent),
      display (p, i, accent),
      trigger (p.state(), params::lfoId (i + 1, "trigger"), accent,
               "Free: one clock for every voice (locks to the host beat when synced)\nRetrigger: restarts on every note\n"
               "One Shot: one cycle per note, then holds\n"
               "(Global: a note played legato, in Mono or Legato mode, carries on instead)"),
      rate     (p.state(), params::lfoId (i + 1, "rate"),     "Rate",   accent),
      division (p.state(), params::lfoId (i + 1, "division"), "Rate",   accent),
      phase    (p.state(), params::lfoId (i + 1, "phase"),    "Phase",  accent),
      delay    (p.state(), params::lfoId (i + 1, "delay"),    "Delay",  accent),
      fade     (p.state(), params::lfoId (i + 1, "fade"),     "Fade",   accent),
      smooth   (p.state(), params::lfoId (i + 1, "smooth"),   "Smooth", accent),
      amount   (p.state(), params::lfoId (i + 1, "amount"),   "Amount", accent)
{
    sync.setButtonText ("SYNC");
    sync.setTooltip ("Lock the rate to the host tempo (straight, dotted, triplet)");
    sync.setColour (juce::ToggleButton::tickColourId, accent);
    sync.onStateChange = [this] { updateLook(); };
    shape.onPicked = [this] { display.resetPull(); };   // a picked shape starts clean, without the old pull

    for (auto* c : std::initializer_list<juce::Component*> { &shape, &display, &sync, &trigger,
                                                             &rate, &division, &phase, &delay, &fade, &smooth, &amount })
        addAndMakeVisible (c);

    syncAttachment = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment> (p.state(), params::lfoId (i + 1, "sync"), sync);
    scopeAttachment = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment> (p.state(), params::lfoId (i + 1, "global"), scope);
    updateLook();
}

void LfoPanel::updateLook()
{
    const bool synced = sync.getToggleState();
    rate.setVisible (! synced);
    division.setVisible (synced);
}

void LfoPanel::paint (juce::Graphics& g)
{
    g.setColour (theme::textMuted);
    g.setFont (theme::font (10.5f, true));
    g.drawText ("TRIGGER", triggerLabel, juce::Justification::centredRight);
}

void LfoPanel::resized()
{
    auto b = getLocalBounds();
    auto knobs = b.removeFromBottom (90);
    b.removeFromBottom (8);
    auto controls = b.removeFromTop (26);
    b.removeFromTop (8);
    display.setBounds (b);

    shape.setBounds (controls.removeFromLeft (juce::jmin (164, controls.getWidth() * 2 / 5)));
    controls.removeFromLeft (8);
    sync.setBounds (controls.removeFromLeft (84));
    trigger.setBounds (controls.removeFromRight (100).withSizeKeepingCentre (100, 24));
    controls.removeFromRight (6);
    triggerLabel = controls;
    // (scope lives in the LFO card's title row: the editor places it)

    const int w = knobs.getWidth() / 6;
    auto first = knobs.removeFromLeft (w);
    rate.setBounds (first);
    division.setBounds (first);
    for (auto* k : { &phase, &delay, &fade, &smooth, &amount })
        k->setBounds (knobs.removeFromLeft (w));
}

} // namespace moder
