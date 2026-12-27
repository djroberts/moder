#include "GranularEditor.h"

#include "ModerLookAndFeel.h"
#include "Theme.h"
#include "Widgets.h"

#include <cmath>

namespace moder
{

namespace
{
    juce::Colour ink()   { return theme::textStrong; }
    juce::Colour muted() { return theme::textMuted; }
    juce::Colour line()  { return theme::panelBorder; }
    // The canvas is a deep "darkroom" in both themes, as the spectral editor's
    const juce::Colour kDeep { 0xff0b0e16 };

    bool isSourceFile (const juce::File& f) { return f.hasFileExtension ("wav;wave;aif;aiff;flac;ogg;sfz"); }

    juce::String noteName (int note)
    {
        static const char* const names[] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
        return juce::String (names[((note % 12) + 12) % 12]) + juce::String (note / 12 - 1);
    }
    juce::String percent (float v) { return juce::String (juce::roundToInt (v * 100.0f)) + "%"; }
    juce::String signedPercent (float v) { return (v > 0.0f ? "+" : "") + juce::String (juce::roundToInt (v * 100.0f)) + "%"; }
    juce::String semis (float v) { return (v > 0.0f ? "+" : "") + juce::String (v, std::abs (v) < 10.0f ? 1 : 0) + " st"; }

    // The note values a synced grain size / rate can take (sixteenths, 1/32 .. 1 bar)
    std::vector<float> divisions()
    {
        std::vector<float> out;
        for (const auto& d : params::chainDivisions)
            if (d.sixteenths <= 16.0f)
                out.push_back (d.sixteenths);
        return out;
    }
    juce::String divisionName (float sixteenths)
    {
        return params::chainDivisions[params::nearestChainDivision (sixteenths)].name;
    }

    void drawPanel (juce::Graphics& g, juce::Rectangle<int> r, juce::Colour accent, const char* number, const juce::String& heading)
    {
        auto b = r.toFloat();
        g.setColour (theme::background);
        g.fillRoundedRectangle (b, 12.0f);
        g.setColour (line());
        g.drawRoundedRectangle (b.reduced (0.5f), 12.0f, 1.0f);
        auto h = r.reduced (16, 10).removeFromTop (22);
        g.setFont (theme::font (11.0f, true));
        g.setColour (accent);
        g.drawText (number, h.removeFromLeft (25), juce::Justification::centredLeft);
        g.setColour (ink());
        g.setFont (theme::font (12.5f, true));
        g.drawText (heading, h, juce::Justification::centredLeft);
    }

    juce::RangedAudioParameter* positionParam (ModerProcessor& p, int slot) { return p.state().getParameter (params::keyId (slot, "index")); }
    float positionValue (ModerProcessor& p, int slot) { return p.state().getRawParameterValue (params::keyId (slot, "index"))->load(); }

    // A fixed pseudo-random 0..1 per index (grain dots keep their height while they live)
    float hash01 (int k)
    {
        auto x = (std::uint32_t) k * 2654435761u;
        x ^= x >> 15;
        x *= 2246822519u;
        x ^= x >> 13;
        return (float) (x & 0xffffu) / 65535.0f;
    }
}

//==============================================================================
const std::vector<GrainPeaks::Column>& GrainPeaks::get (const GranularSource* src, int region)
{
    if (src == of && region == ofRegion)
        return cols;
    of = src;
    ofRegion = region;
    cols.clear();
    if (src == nullptr || src->ms == nullptr || region < 0 || region >= (int) src->ms->regions.size())
        return cols;
    const auto& r = src->ms->regions[(size_t) region];
    if (r.sample < 0 || r.sample >= (int) src->ms->samples.size() || src->ms->samples[(size_t) r.sample] == nullptr)
        return cols;
    const auto& b = *src->ms->samples[(size_t) r.sample];
    const int len = juce::jmax (1, r.end - r.start + 1);
    cols.resize (kColumns, { 0.0f, 0.0f });
    float peak = 1.0e-6f;
    for (int c = 0; c < kColumns; ++c)
    {
        const int from = r.start + (int) ((long long) len * c / kColumns);
        const int to = juce::jmax (from + 1, r.start + (int) ((long long) len * (c + 1) / kColumns));
        float lo = 0.0f, hi = 0.0f;
        for (int i = from; i < to && i < b.frames(); ++i)
        {
            const float v = b.stereo() ? 0.5f * (b.left[(size_t) i] + b.right[(size_t) i]) : b.left[(size_t) i];
            lo = juce::jmin (lo, v);
            hi = juce::jmax (hi, v);
        }
        cols[(size_t) c] = { lo, hi };
        peak = juce::jmax (peak, -lo, hi);
    }
    for (auto& c : cols)   // normalised: quiet samples still show
    {
        c.lo /= peak;
        c.hi /= peak;
    }
    return cols;
}

void drawGranular (juce::Graphics& g, ModerProcessor& processor, int slot, const GranularSource* src, GrainPeaks& peaks,
                   juce::Rectangle<float> area, juce::Colour accent, int region, bool detailed)
{
    g.setColour (kDeep);
    g.fillRoundedRectangle (area, 10.0f);
    if (src == nullptr || src->ms == nullptr)
    {
        g.setColour (juce::Colours::white.withAlpha (0.8f));
        g.setFont (theme::font (12.0f, true));
        g.drawText (detailed ? "DROP A SAMPLE OR AN .SFZ HERE, OR PRESS LOAD" : "GRANULAR  -  CLICK TO LOAD A SOUND", area, juce::Justification::centred);
        return;
    }
    const auto plot = area.reduced (6.0f);
    const float mid = plot.getCentreY(), half = plot.getHeight() * 0.42f;
    auto xAt = [&] (float t) { return plot.getX() + plot.getWidth() * juce::jlimit (0.0f, 1.0f, t); };

    // The loop from Position (wrapping round the end in Loop mode)
    const int scan = juce::roundToInt (processor.granularValue (slot, params::GrScan));
    const float pos = positionValue (processor, slot);
    if (scan != (int) GrainScan::Freeze)
    {
        const float len = scan == (int) GrainScan::Once ? 1.0f - pos : processor.granularValue (slot, params::GrLoop);
        const float end = pos + len;
        g.setColour (accent.withAlpha (0.13f));
        g.fillRect (juce::Rectangle<float>::leftTopRightBottom (xAt (pos), plot.getY(), xAt (juce::jmin (end, 1.0f)), plot.getBottom()));
        if (end > 1.0f && scan == (int) GrainScan::Loop)
            g.fillRect (juce::Rectangle<float>::leftTopRightBottom (plot.getX(), plot.getY(), xAt (end - 1.0f), plot.getBottom()));
        if (detailed && scan != (int) GrainScan::Once)
        {
            const float ex = xAt (scan == (int) GrainScan::Loop && end > 1.0f ? end - 1.0f : juce::jmin (end, 1.0f));
            g.setColour (accent.withAlpha (0.8f));
            g.fillRect (juce::Rectangle<float> (ex - 1.0f, plot.getY(), 2.0f, plot.getHeight()));
            g.fillRoundedRectangle (juce::Rectangle<float> (ex - 5.0f, plot.getY(), 10.0f, 14.0f), 3.0f);
        }
    }

    // The waveform
    const auto& cols = peaks.get (src, region);
    if (! cols.empty())
    {
        const int w = juce::jmax (1, (int) plot.getWidth());
        g.setColour (accent.interpolatedWith (juce::Colours::white, 0.2f).withAlpha (0.5f));
        for (int x = 0; x < w; ++x)
        {
            const int c0 = (int) ((long long) x * (long long) cols.size() / w);
            const int c1 = juce::jmax (c0 + 1, (int) ((long long) (x + 1) * (long long) cols.size() / w));
            float lo = 0.0f, hi = 0.0f;
            for (int c = c0; c < c1 && c < (int) cols.size(); ++c)
            {
                lo = juce::jmin (lo, cols[(size_t) c].lo);
                hi = juce::jmax (hi, cols[(size_t) c].hi);
            }
            const float top = mid - hi * half, bottom = mid - lo * half;
            g.fillRect (plot.getX() + (float) x, top, 1.0f, juce::jmax (1.0f, bottom - top));
        }
    }

    // Position
    g.setColour (accent);
    g.fillRect (juce::Rectangle<float> (xAt (pos) - 1.0f, plot.getY(), 2.0f, plot.getHeight()));

    // Scan heads with their spray, then the grains
    const auto& heads = processor.playheads (slot);
    const float spray = processor.granularValue (slot, params::GrSpray);
    for (const auto& h : heads.heads (region))
    {
        const float hx = xAt (h.position);
        if (spray > 0.0f)
        {
            g.setColour (juce::Colours::white.withAlpha (0.07f));
            g.fillRect (juce::Rectangle<float>::leftTopRightBottom (xAt (h.position - spray), plot.getY(), xAt (h.position + spray), plot.getBottom()));
        }
        g.setColour (juce::Colours::white.withAlpha (0.9f));
        g.fillRect (juce::Rectangle<float> (hx - 0.75f, plot.getY(), 1.5f, plot.getHeight()));
    }
    const auto window = (GrainWindow) juce::roundToInt (processor.granularValue (slot, params::GrWindow));
    const float skew = processor.granularValue (slot, params::GrSkew);
    const auto grains = heads.heads (kGrainHeadTag + region);
    for (size_t k = 0; k < grains.size(); ++k)
    {
        const float wv = grainWindow (window, skew, juce::jlimit (0.001f, 0.999f, grains[k].speed));
        const float r = (detailed ? 2.5f : 1.8f) + (detailed ? 6.0f : 3.5f) * wv;
        const float y = mid + (hash01 ((int) k * 7 + (int) (grains[k].position * 997.0f)) * 2.0f - 1.0f) * half * 0.8f;
        const float x = xAt (grains[k].position);
        g.setColour (accent.interpolatedWith (juce::Colours::white, 0.5f).withAlpha (0.25f + 0.7f * wv));
        g.fillEllipse (x - r, y - r, 2.0f * r, 2.0f * r);
    }

    if (! detailed)
    {
        auto label = plot.reduced (8.0f, 6.0f);
        g.setColour (juce::Colours::white.withAlpha (0.9f));
        g.setFont (theme::font (11.0f, true));
        g.drawText (juce::String (src->name).toUpperCase() + "  (GRANULAR)", label, juce::Justification::topLeft);
        g.setColour (juce::Colours::white.withAlpha (0.6f));
        g.setFont (theme::font (10.0f));
        g.drawText ("CLICK TO EDIT", label, juce::Justification::topRight);
    }
}

//==============================================================================
/** A small rotary value: label above, value below. Drag up / down (shift: fine), double-click resets, wheel nudges.
    Linear, logarithmic (lo > 0) or over a list of allowed values. */
class GranularEditorPanel::Dial final : public juce::Component, public juce::SettableTooltipClient
{
public:
    enum class Scale { Linear, Log, Steps };

    Dial (juce::String n, float lo, float hi, float d, juce::Colour c, std::function<juce::String (float)> f, Scale s = Scale::Linear,
          bool integer = false, std::vector<float> stepValues = {})
        : name (std::move (n)), minV (lo), maxV (hi), def (d), value (d), colour (c), format (std::move (f)), scale (s), whole (integer),
          steps (std::move (stepValues)) {}

    std::function<void (float)> onChange;

    void setValue (float v) { v = clampValue (v); if (! juce::exactlyEqual (v, value)) { value = v; repaint(); } }
    float getValue() const { return value; }

    void paint (juce::Graphics& g) override
    {
        const float alpha = isEnabled() ? 1.0f : theme::disabledAlpha * 0.6f;
        auto b = getLocalBounds().toFloat();
        g.setFont (theme::font (10.0f, true));
        g.setColour (muted().withMultipliedAlpha (alpha));
        g.drawText (name.toUpperCase(), b.removeFromTop (14.0f), juce::Justification::centred);
        auto text = b.removeFromBottom (15.0f);
        const float size = juce::jmax (8.0f, juce::jmin (b.getWidth(), b.getHeight()) - 4.0f);
        const auto dial = b.withSizeKeepingCentre (size, size);
        const auto centre = dial.getCentre();
        const float r = size * 0.5f, lw = juce::jmax (3.0f, size * 0.11f);
        constexpr float a0 = -2.4f, a1 = 2.4f;
        const float norm = toNorm (value);
        const float from = scale == Scale::Linear && minV < 0.0f && maxV > 0.0f ? a0 + (a1 - a0) * (-minV / (maxV - minV)) : a0;
        const float to = a0 + (a1 - a0) * norm;
        juce::Path track, arc;
        track.addCentredArc (centre.x, centre.y, r - lw, r - lw, 0.0f, a0, a1, true);
        arc.addCentredArc (centre.x, centre.y, r - lw, r - lw, 0.0f, juce::jmin (from, to), juce::jmax (from, to), true);
        g.setColour (theme::track.withMultipliedAlpha (alpha));
        g.strokePath (track, juce::PathStrokeType (lw, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        g.setColour (colour.withMultipliedAlpha (alpha));
        g.strokePath (arc, juce::PathStrokeType (lw, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        g.setColour (ink().withMultipliedAlpha (alpha));
        g.drawLine ({ centre.getPointOnCircumference (r * 0.18f, to), centre.getPointOnCircumference (r - lw * 2.4f, to) }, 2.0f);
        g.setFont (theme::font (11.0f, true));
        g.drawText (format (value), text, juce::Justification::centred);
    }

    void mouseDown (const juce::MouseEvent&) override { startNorm = toNorm (value); }
    void mouseDrag (const juce::MouseEvent& e) override
    {
        const float scalePx = e.mods.isShiftDown() ? 1500.0f : 160.0f;
        set (fromNorm (startNorm - (float) e.getDistanceFromDragStartY() / scalePx));
    }
    void mouseDoubleClick (const juce::MouseEvent&) override { set (def); }
    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails& w) override
    {
        if (scale == Scale::Steps || whole)
        {
            const float step = scale == Scale::Steps ? 1.0f / (float) juce::jmax (1, (int) steps.size() - 1) : 1.0f / (maxV - minV);
            set (fromNorm (toNorm (value) + (w.deltaY > 0.0f ? step : -step)));
            return;
        }
        set (fromNorm (toNorm (value) + w.deltaY * 0.05f));
    }

private:
    float toNorm (float v) const
    {
        switch (scale)
        {
            case Scale::Log: return std::log (v / minV) / std::log (maxV / minV);
            case Scale::Steps:
            {
                int best = 0;
                for (int i = 1; i < (int) steps.size(); ++i)
                    if (std::abs (steps[(size_t) i] - v) < std::abs (steps[(size_t) best] - v))
                        best = i;
                return steps.size() > 1 ? (float) best / (float) (steps.size() - 1) : 0.0f;
            }
            case Scale::Linear: break;
        }
        return (v - minV) / (maxV - minV);
    }
    float fromNorm (float n) const
    {
        n = juce::jlimit (0.0f, 1.0f, n);
        switch (scale)
        {
            case Scale::Log: return minV * std::pow (maxV / minV, n);
            case Scale::Steps: return steps.empty() ? minV : steps[(size_t) juce::roundToInt (n * (float) (steps.size() - 1))];
            case Scale::Linear: break;
        }
        return minV + n * (maxV - minV);
    }
    float clampValue (float v) const { return juce::jlimit (minV, maxV, whole ? (float) juce::roundToInt (v) : v); }
    void set (float v)
    {
        v = clampValue (v);
        if (juce::exactlyEqual (v, value))
            return;
        value = v;
        repaint();
        if (onChange)
            onChange (value);
    }

    juce::String name;
    const float minV, maxV, def;
    float value, startNorm = 0.0f;
    juce::Colour colour;
    std::function<juce::String (float)> format;
    const Scale scale;
    const bool whole;
    const std::vector<float> steps;
};

//==============================================================================
/** A row of pill chips, one selected (-1: none). */
class GranularEditorPanel::Chips final : public juce::Component, public juce::SettableTooltipClient
{
public:
    explicit Chips (juce::StringArray i) : items (std::move (i)) {}

    std::function<void (int)> onSelect;
    int selected = 0;
    juce::Colour colour { 0xff2f9bff };

    void setSelected (int s) { if (s != selected) { selected = s; repaint(); } }

    void paint (juce::Graphics& g) override
    {
        const auto cells = layout();
        for (int i = 0; i < items.size(); ++i)
        {
            const auto r = cells[(size_t) i].toFloat().reduced (2.0f, 1.0f);
            const bool on = i == selected;
            g.setColour (on ? colour.withAlpha (0.22f) : theme::panel);
            g.fillRoundedRectangle (r, r.getHeight() * 0.5f);
            g.setColour (on ? colour : line());
            g.drawRoundedRectangle (r.reduced (0.5f), r.getHeight() * 0.5f, on ? 1.6f : 1.0f);
            g.setColour (on ? ink() : theme::text);
            g.setFont (theme::font (11.0f, on));
            g.drawFittedText (items[i], r.reduced (4.0f, 0.0f).toNearestInt(), juce::Justification::centred, 1, 0.75f);
        }
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        const auto cells = layout();
        for (int i = 0; i < (int) cells.size(); ++i)
            if (cells[(size_t) i].contains (e.getPosition()))
            {
                selected = i;
                repaint();
                if (onSelect)
                    onSelect (i);
                return;
            }
    }

private:
    std::vector<juce::Rectangle<int>> layout() const
    {
        std::vector<juce::Rectangle<int>> out;
        const int n = juce::jmax (1, items.size());
        auto b = getLocalBounds();
        const int w = b.getWidth() / n;
        for (int i = 0; i < n; ++i)
            out.push_back (b.removeFromLeft (i == n - 1 ? b.getWidth() : w));
        return out;
    }

    juce::StringArray items;
};

//==============================================================================
/** The grain window's shape (with Skew), and the grains' pitch glide as a line over it. */
class GranularEditorPanel::WindowView final : public juce::Component
{
public:
    explicit WindowView (GranularEditorPanel& o) : owner (o) {}

    void paint (juce::Graphics& g) override
    {
        auto b = getLocalBounds().toFloat();
        g.setColour (kDeep);
        g.fillRoundedRectangle (b, 8.0f);
        const auto plot = b.reduced (8.0f, 6.0f);
        const auto w = (GrainWindow) juce::roundToInt (owner.value (params::GrWindow));
        const float skew = owner.value (params::GrSkew);
        juce::Path p;
        p.startNewSubPath (plot.getX(), plot.getBottom());
        const int n = juce::jmax (2, (int) plot.getWidth());
        for (int i = 0; i <= n; ++i)
        {
            const float x = (float) i / (float) n;
            p.lineTo (plot.getX() + x * plot.getWidth(), plot.getBottom() - grainWindow (w, skew, juce::jlimit (0.0001f, 0.9999f, x)) * plot.getHeight());
        }
        p.lineTo (plot.getRight(), plot.getBottom());
        g.setColour (owner.accent.withAlpha (0.25f));
        g.fillPath (p);
        g.setColour (owner.accent);
        g.strokePath (p, juce::PathStrokeType (1.6f));
        if (const float glide = owner.value (params::GrGlide); std::abs (glide) > 0.01f)
        {
            const float y0 = plot.getCentreY(), y1 = y0 - glide / 24.0f * plot.getHeight() * 0.5f;
            g.setColour (juce::Colours::white.withAlpha (0.6f));
            g.drawLine (plot.getX(), y0, plot.getRight(), y1, 1.2f);
        }
    }

private:
    GranularEditorPanel& owner;
};

//==============================================================================
/** The zone's waveform: click / drag sets Position, the loop's end handle (or shift-drag) its length. */
class GranularEditorPanel::Canvas final : public juce::Component
{
public:
    explicit Canvas (GranularEditorPanel& o) : owner (o) {}

    void paint (juce::Graphics& g) override
    {
        drawGranular (g, owner.processor, owner.slot, owner.source.get(), peaks, getLocalBounds().toFloat(), owner.accent, owner.viewRegion, true);
        if (owner.source != nullptr)
        {
            g.setColour (muted());
            g.setFont (theme::font (10.5f));
            g.drawText ("Click / drag: Position    drag the handle or shift-drag: Loop", getLocalBounds().reduced (12, 8), juce::Justification::bottomLeft);
        }
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        draggingLoop = e.mods.isShiftDown() || nearLoopHandle (e.position.x);
        if (! draggingLoop)
        {
            owner.beginPositionGesture();
            owner.setPosition (tAt (e.position.x));
        }
        else
        {
            loopEnd (e.position.x);
        }
    }
    void mouseDrag (const juce::MouseEvent& e) override
    {
        if (draggingLoop)
            loopEnd (e.position.x);
        else
            owner.setPosition (tAt (e.position.x));
    }
    void mouseUp (const juce::MouseEvent&) override
    {
        if (! draggingLoop)
            owner.endPositionGesture();
        draggingLoop = false;
    }
    void mouseMove (const juce::MouseEvent& e) override
    {
        setMouseCursor (nearLoopHandle (e.position.x) ? juce::MouseCursor::LeftRightResizeCursor : juce::MouseCursor::PointingHandCursor);
    }

private:
    juce::Rectangle<float> plot() const { return getLocalBounds().toFloat().reduced (6.0f); }
    float tAt (float x) const { return juce::jlimit (0.0f, 1.0f, (x - plot().getX()) / juce::jmax (1.0f, plot().getWidth())); }
    float handleT() const
    {
        const float pos = positionValue (owner.processor, owner.slot), end = pos + owner.value (params::GrLoop);
        return juce::roundToInt (owner.value (params::GrScan)) == (int) GrainScan::Loop && end > 1.0f ? end - 1.0f : juce::jmin (end, 1.0f);
    }
    bool nearLoopHandle (float x) const
    {
        const int scan = juce::roundToInt (owner.value (params::GrScan));
        if (scan == (int) GrainScan::Freeze || scan == (int) GrainScan::Once)
            return false;
        return std::abs (x - (plot().getX() + handleT() * plot().getWidth())) < 7.0f;
    }
    void loopEnd (float x)
    {
        const float pos = positionValue (owner.processor, owner.slot);
        float len = tAt (x) - pos;
        if (len <= 0.0f)
            len += juce::roundToInt (owner.value (params::GrScan)) == (int) GrainScan::Loop ? 1.0f : 0.0f;
        owner.set (params::GrLoop, juce::jlimit (0.01f, 1.0f, len));
        owner.refresh();
        repaint();
    }

    GranularEditorPanel& owner;
    GrainPeaks peaks;
    bool draggingLoop = false;
};

//==============================================================================
GranularEditorPanel::GranularEditorPanel (ModerProcessor& p, int slotKey)
    : processor (p), slot (slotKey), accent (ui::slotAccent (slotKey))
{
    setWantsKeyboardFocus (true);
    canvas = std::make_unique<Canvas> (*this);
    addAndMakeVisible (*canvas);
    windowView = std::make_unique<WindowView> (*this);
    addAndMakeVisible (*windowView);

    auto chips = [this] (juce::StringArray items, int field, const char* tip)
    {
        auto c = std::make_unique<Chips> (std::move (items));
        c->colour = accent;
        c->setTooltip (tip);
        c->onSelect = [this, field] (int i) { set (field, (float) i); refresh(); canvas->repaint(); windowView->repaint(); };
        addAndMakeVisible (*c);
        return c;
    };
    scanMode = chips (params::granularScanModes, params::GrScan,
                      "Loop: the head runs through the loop from Position. Once: through to the end, then holds. "
                      "Ping-Pong: back and forth over the loop. Freeze: holds at Position (modulate it to scrub)");
    emitMode = chips (params::granularEmitModes, params::GrEmit,
                      "Density: grains overlap Density deep. Sync: one grain per note value at the host tempo. "
                      "Pitch: one grain per cycle of the played note (pulsar / formant tones: try Key Trk 0 and short grains)");
    quantMode = chips (params::granularQuants, params::GrQuant, "Snaps the random pitch: semitones, octaves, fifths (and octaves), or a major / minor scale");
    sizeMode = chips ({ "MS", "SYNC" }, params::GrSizeSync, "Grain size in milliseconds, or a note value at the host tempo");
    windowsA = std::make_unique<Chips> (juce::StringArray { "Hann", "Gauss", "Tri", "Tukey" });
    windowsB = std::make_unique<Chips> (juce::StringArray { "Perc", "Swell", "Rect" });
    for (auto* c : { windowsA.get(), windowsB.get() })
    {
        c->colour = accent;
        c->setTooltip ("The grain window: smooth (Hann, Gauss), pointed (Triangle), flat-topped (Tukey, Rect), plucked (Perc) or reversed (Swell)");
        addAndMakeVisible (*c);
    }
    windowsA->onSelect = [this] (int i) { set (params::GrWindow, (float) i); refresh(); windowView->repaint(); };
    windowsB->onSelect = [this] (int i) { set (params::GrWindow, (float) (i + 4)); refresh(); windowView->repaint(); };

    using S = Dial::Scale;
    struct D { int field; const char* name; S scale; std::function<juce::String (float)> fmt; const char* tip; bool whole; };
    const auto divs = divisions();
    const std::vector<D> ds = {
        // Scan
        { params::GrSpeed, "Speed", S::Linear, [] (float v) { return juce::String (v, 2) + "x"; }, "Scan speed: 1 = the sample's own pace, 0 stands still, negative runs backwards", false },
        { params::GrLoop, "Loop", S::Linear, percent, "The loop's length from Position (Loop / Ping-Pong); drag its handle on the waveform", false },
        { params::GrStartRand, "Start Rnd", S::Linear, percent, "Each note starts at a random point this far into the loop", false },
        { params::GrXFade, "X-Fade", S::Linear, percent, "Loop mode: the sample's end crossfades into its start (this much of the sample), so grains wrap round "
                                                          "without a click. 0: no wrap, grains fade out at the ends instead", false },
        // Grains
        { params::GrDensity, "Density", S::Log, [] (float v) { return juce::String (v, v < 10.0f ? 1 : 0) + "x"; }, "How many grains overlap (Density mode). The Density macro scales it", false },
        { params::GrRateDiv, "Rate", S::Steps, divisionName, "One grain per this note value (Sync mode). The Density macro moves it in powers of two", false },
        { params::GrJitter, "Jitter", S::Linear, percent, "Random timing between grains (scaled by Chaos)", false },
        { params::GrMaxGrains, "Max", S::Linear, [] (float v) { return juce::String (juce::roundToInt (v)); }, "The most grains sounding at once per note (more are skipped)", true },
        // Shape
        { params::GrSize, "Size", S::Log, [] (float v) { return v < 100.0f ? juce::String (v, 1) + " ms" : juce::String (juce::roundToInt (v)) + " ms"; }, "Grain length. The Size macro scales it", false },
        { params::GrSizeDiv, "Size", S::Steps, divisionName, "Grain length as a note value. The Size macro scales it", false },
        { params::GrSkew, "Skew", S::Linear, signedPercent, "Moves the window's peak earlier (snappy) or later (swelling)", false },
        { params::GrPitch, "Pitch", S::Linear, semis, "Transposes the grains' content (in Pitch mode the emission keeps the played note: a formant shift)", true },
        { params::GrGlide, "Glide", S::Linear, semis, "Each grain bends this far over its life", false },
        { params::GrKeyTrack, "Key Trk", S::Linear, percent, "How much the grains' pitch follows the keyboard (0: every key plays the sample's pitch)", false },
        { params::GrRoot, "Root", S::Linear, [] (float v) { return noteName (juce::roundToInt (v)); }, "The note the sample plays at its own pitch (single samples; .sfz zones use their roots)", true },
        // Random
        { params::GrSpray, "Spray", S::Linear, percent, "Random position around the head (of the whole sample). The Spray macro adds to it", false },
        { params::GrPitchRand, "Pitch", S::Linear, [] (float v) { return juce::String (v, 1) + " st"; }, "Random pitch up and down, snapped by the chips above", false },
        { params::GrPanRand, "Pan", S::Linear, percent, "Random pan per grain: stereo width", false },
        { params::GrLevelRand, "Level", S::Linear, percent, "Random level per grain", false },
        { params::GrSizeRand, "Size", S::Linear, percent, "Random length per grain", false },
        { params::GrReverse, "Reverse", S::Linear, percent, "The chance a grain plays backwards (100 %: all of them)", false },
    };
    for (const auto& d : ds)
    {
        const auto& f = params::granularFields[d.field];
        auto dial = std::make_unique<Dial> (d.name, f.min, f.max, f.def, accent, d.fmt, d.scale, d.whole,
                                            d.scale == S::Steps ? divs : std::vector<float> {});
        dial->setTooltip (juce::String (d.tip) + (d.field == params::GrPitchRand || d.field == params::GrPanRand || d.field == params::GrLevelRand
                                                     || d.field == params::GrSizeRand ? juce::String (". Scaled by the Chaos macro") : juce::String()));
        const int field = d.field;
        dial->onChange = [this, field] (float v) { set (field, v); refresh(); canvas->repaint(); windowView->repaint(); };
        dial->getProperties().set ("field", field);
        addAndMakeVisible (*dial);
        dials.push_back (std::move (dial));
    }

    position = std::make_unique<Knob> (processor.state(), params::keyId (slot, "index"), "Position", accent);
    position->slider.setTooltip ("Where the scan starts (Freeze: where it holds). A mod destination: an LFO here scrubs through the sound");
    addAndMakeVisible (*position);
    for (int m = 0; m < kNumGranularMacros; ++m)
    {
        macros[(size_t) m] = std::make_unique<Knob> (processor.state(), params::warpAmountId (slot, m), params::granularMacroNames[m],
                                                     accent.withRotatedHue (0.08f * (float) (m + 1)));
        static const char* const tips[] = { "Size macro: scales the grain length (x 1/4 .. x 4, 50 % = as set)",
                                            "Density macro: scales the density (x 1/4 .. x 4; in Sync, by powers of two)",
                                            "Spray macro: adds to or takes from Spray (+-25 %)",
                                            "Chaos macro: scales every random amount (pitch, pan, level, size, jitter: 0 .. x 2)" };
        macros[(size_t) m]->slider.setTooltip (juce::String (tips[m]) + ". Warp " + juce::String (m + 1) + " in the mod matrix; right-click to modulate");
        addAndMakeVisible (*macros[(size_t) m]);
    }

    for (auto* b : { &loadButton, &surpriseButton, &resetButton, &regionButton })
        addAndMakeVisible (*b);
    regionButton.setVisible (false);
    loadButton.setTooltip ("Load a sample or an .sfz multisample (or drop one on the editor)");
    surpriseButton.setTooltip ("Roll a new cloud: scan, grain and random settings from a set of recipes");
    resetButton.setTooltip ("Every granular setting back to its default (keeps the sound)");
    surpriseButton.setColour (juce::TextButton::buttonColourId, accent);
    surpriseButton.setColour (juce::TextButton::textColourOffId, juce::Colours::white);
    loadButton.onClick = [this] { loadMenu(); };
    surpriseButton.onClick = [this] { surprise(); };
    resetButton.onClick = [this] { processor.resetGranular (slot); recipe.clear(); refresh(); repaint(); };
    regionButton.onClick = [this]
    {
        if (source == nullptr || source->ms == nullptr)
            return;
        juce::PopupMenu menu;
        for (int r = 0; r < (int) source->ms->regions.size(); ++r)
        {
            const auto& reg = source->ms->regions[(size_t) r];
            menu.addItem (r + 1, noteName (reg.keyCenter) + "  " + noteName (reg.loKey) + ".." + noteName (reg.hiKey), true, r == viewRegion);
        }
        juce::Component::SafePointer<GranularEditorPanel> safe (this);
        menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&regionButton), [safe] (int r)
        {
            if (safe != nullptr && r > 0)
            {
                safe->viewRegion = r - 1;
                safe->refresh();
                safe->canvas->repaint();
            }
        });
    };
    addAndMakeVisible (closeButton);
    closeButton.onClick = [this] { close(); };

    refresh();
    timerCallback();
    startTimerHz (30);
}

GranularEditorPanel::~GranularEditorPanel() { stopTimer(); }

void GranularEditorPanel::opened() { grabKeyboardFocus(); }

void GranularEditorPanel::beginPositionGesture()
{
    if (auto* p = positionParam (processor, slot))
        p->beginChangeGesture();
}

void GranularEditorPanel::endPositionGesture()
{
    if (auto* p = positionParam (processor, slot))
        p->endChangeGesture();
}

void GranularEditorPanel::setPosition (float v)
{
    if (auto* p = positionParam (processor, slot))
        p->setValueNotifyingHost (p->convertTo0to1 (juce::jlimit (0.0f, 1.0f, v)));
    canvas->repaint();
}

void GranularEditorPanel::refresh()
{
    const int scan = juce::roundToInt (value (params::GrScan));
    const int emit = juce::roundToInt (value (params::GrEmit));
    const bool sync = value (params::GrSizeSync) > 0.5f;
    for (auto& d : dials)
    {
        const int field = d->getProperties()["field"];
        d->setValue (value (field));
        bool visible = true, enabled = true;
        switch (field)
        {
            case params::GrSize:      visible = ! sync; break;
            case params::GrSizeDiv:   visible = sync; break;
            case params::GrDensity:   visible = emit != (int) GrainEmit::Sync; enabled = emit == (int) GrainEmit::Density; break;
            case params::GrRateDiv:   visible = emit == (int) GrainEmit::Sync; break;
            case params::GrSpeed:     enabled = scan != (int) GrainScan::Freeze; break;
            case params::GrLoop:      enabled = scan == (int) GrainScan::Loop || scan == (int) GrainScan::PingPong; break;
            case params::GrStartRand: enabled = scan != (int) GrainScan::Freeze; break;
            case params::GrXFade:     enabled = scan == (int) GrainScan::Loop; break;
            case params::GrRoot:      enabled = source == nullptr || source->single; break;
            case params::GrSkew:
            {
                const int w = juce::roundToInt (value (params::GrWindow));
                enabled = w != (int) GrainWindow::Perc && w != (int) GrainWindow::Swell;
                break;
            }
            default: break;
        }
        d->setVisible (visible);
        d->setEnabled (enabled);
    }
    scanMode->setSelected (scan);
    emitMode->setSelected (emit);
    quantMode->setSelected (juce::roundToInt (value (params::GrQuant)));
    sizeMode->setSelected (sync ? 1 : 0);
    const int w = juce::roundToInt (value (params::GrWindow));
    windowsA->setSelected (w < 4 ? w : -1);
    windowsB->setSelected (w >= 4 ? w - 4 : -1);
    regionButton.setVisible (source != nullptr && ! source->single && source->ms != nullptr && source->ms->regions.size() > 1);
    if (regionButton.isVisible())
        regionButton.setButtonText ("ZONE " + noteName (source->ms->regions[(size_t) juce::jlimit (0, (int) source->ms->regions.size() - 1, viewRegion)].keyCenter) + "  v");
    windowView->repaint();
}

void GranularEditorPanel::timerCallback()
{
    if (juce::roundToInt (processor.state().getRawParameterValue (params::keyId (slot, "type"))->load()) != params::TypeGranular)
    {
        close();   // switched to another type from under the editor
        return;
    }
    if (auto now = processor.slotGranularForDisplay (slot); now != source)
    {
        source = std::move (now);
        if (source == nullptr || source->ms == nullptr || viewRegion >= (int) source->ms->regions.size())
            viewRegion = 0;
        refresh();
        repaint();
    }
    if (source != nullptr && ! source->single && source->ms != nullptr)
        for (int r = 0; r < (int) source->ms->regions.size(); ++r)   // follow the zone the last note played
            if (r != viewRegion && ! processor.playheads (slot).heads (r).empty())
            {
                viewRegion = r;
                refresh();
                break;
            }
    if (recipe.isNotEmpty() && juce::Time::getMillisecondCounterHiRes() - recipeShown > 4000.0)
    {
        recipe.clear();
        repaint (headerArea);
    }
    canvas->repaint();
}

void GranularEditorPanel::loadMenu()
{
    auto targets = std::make_shared<std::vector<juce::File>>();
    std::function<void (juce::PopupMenu&, const juce::File&, const juce::String&, int)> addTree;
    addTree = [&addTree, &targets] (juce::PopupMenu& menu, const juce::File& dir, const juce::String& pattern, int depth)
    {
        if (depth < 5)
            for (const auto& sub : dir.findChildFiles (juce::File::findDirectories, false))
            {
                juce::PopupMenu subMenu;
                addTree (subMenu, sub, pattern, depth + 1);
                if (subMenu.getNumItems() > 0)
                    menu.addSubMenu (sub.getFileName(), subMenu);
            }
        auto files = dir.findChildFiles (juce::File::findFiles, false, pattern);
        files.sort();
        for (const auto& f : files)
        {
            if (targets->size() >= 4000)   // a huge user folder: keep the menu usable (Browse... reaches the rest)
                return;
            targets->push_back (f);
            menu.addItem ((int) targets->size(), f.getFileNameWithoutExtension());
        }
    };
    juce::PopupMenu menu, ms, shots, samples, user;
    if (const auto root = ModerProcessor::multisampleRoot(); root.isDirectory())
        addTree (ms, root, "*.sfz;*.SFZ", 0);
    if (const auto root = ModerProcessor::oneShotRoot(); root.isDirectory())
        addTree (shots, root, "*.sfz;*.SFZ", 0);
    if (const auto root = ModerProcessor::presetRoot().getChildFile ("Samples"); root.isDirectory())
        addTree (samples, root, "*.wav;*.aif;*.aiff;*.flac;*.ogg", 0);
    const auto userRoot = juce::SharedResourcePointer<DxLibrary>()->sampleFolder();   // Settings: the extra sample folder
    if (userRoot.isDirectory())
        addTree (user, userRoot, "*.wav;*.wave;*.aif;*.aiff;*.flac;*.ogg;*.sfz", 0);
    if (ms.getNumItems() > 0)
        menu.addSubMenu ("Multisamples", ms);
    if (shots.getNumItems() > 0)
        menu.addSubMenu ("OneShots", shots);
    if (samples.getNumItems() > 0)
        menu.addSubMenu ("Samples", samples);
    if (user.getNumItems() > 0)
        menu.addSubMenu (userRoot.getFileName(), user);
    if (menu.getNumItems() > 0)
        menu.addSeparator();
    constexpr int kBrowse = 100000, kClear = 100001;
    menu.addItem (kBrowse, "Browse...");
    menu.addItem (kClear, "Clear", processor.slotSource (slot, ModerProcessor::SourceKind::Granular) != juce::File {});
    juce::Component::SafePointer<GranularEditorPanel> safe (this);
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&loadButton), [safe, targets] (int r)
    {
        if (safe == nullptr || r == 0)
            return;
        if (r == kBrowse)
            safe->browse();
        else if (r == kClear)
            safe->processor.setSlotSource (safe->slot, ModerProcessor::SourceKind::Granular, {});
        else if (r > 0 && r <= (int) targets->size())
            safe->processor.setSlotSource (safe->slot, ModerProcessor::SourceKind::Granular, (*targets)[(size_t) r - 1]);
    });
}

void GranularEditorPanel::browse()
{
    auto start = processor.slotSource (slot, ModerProcessor::SourceKind::Granular);
    if (start == juce::File {})
    {
        start = juce::SharedResourcePointer<DxLibrary>()->sampleFolder();
        if (! start.isDirectory())
            start = ModerProcessor::presetRoot();
    }
    chooser = std::make_unique<juce::FileChooser> ("Choose a sample or a multisample", start, "*.wav;*.aif;*.aiff;*.flac;*.ogg;*.sfz");
    juce::Component::SafePointer<GranularEditorPanel> safe (this);
    chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles, [safe] (const juce::FileChooser& fc)
    {
        if (safe != nullptr)
            if (const auto file = fc.getResult(); file != juce::File {})
                safe->processor.setSlotSource (safe->slot, ModerProcessor::SourceKind::Granular, file);
    });
}

bool GranularEditorPanel::isInterestedInFileDrag (const juce::StringArray& files)
{
    return files.size() == 1 && isSourceFile (juce::File (files[0]));
}

void GranularEditorPanel::filesDropped (const juce::StringArray& files, int, int)
{
    if (isInterestedInFileDrag (files))
        processor.setSlotSource (slot, ModerProcessor::SourceKind::Granular, juce::File (files[0]));
}

// Recipes: each a well-known granular gesture, randomised a little every roll
void GranularEditorPanel::surprise()
{
    processor.resetGranular (slot);
    auto rnd = [this] (float lo, float hi) { return lo + (hi - lo) * random.nextFloat(); };
    auto scan = [this] (GrainScan s, float speed, float loop) { set (params::GrScan, (float) s); set (params::GrSpeed, speed); set (params::GrLoop, loop); };
    auto grains = [this] (float sizeMs, float density, GrainWindow w) { set (params::GrSize, sizeMs); set (params::GrDensity, density); set (params::GrWindow, (float) w); };

    static const char* const names[] = { "Cloud Pad", "Frozen Shimmer", "Sixteenth Chop", "Reverse Swell", "Pulsar Voice",
                                         "Glitch Scatter", "Octave Rain", "Tape Stretch", "Major Sparkle" };
    int pick = random.nextInt ((int) std::size (names));
    if (recipe == names[pick])
        pick = (pick + 1) % (int) std::size (names);
    switch (pick)
    {
        case 0: // slow, wide, soft
            scan (GrainScan::Loop, rnd (0.05f, 0.2f), rnd (0.4f, 1.0f));
            grains (rnd (140.0f, 260.0f), rnd (6.0f, 10.0f), GrainWindow::Gauss);
            set (params::GrSpray, rnd (0.04f, 0.1f));
            set (params::GrJitter, 0.5f);
            set (params::GrPanRand, 0.85f);
            set (params::GrStartRand, 1.0f);
            break;
        case 1: // a held moment with octaves glittering in it
            scan (GrainScan::Freeze, 0.0f, 1.0f);
            grains (rnd (180.0f, 320.0f), rnd (8.0f, 12.0f), GrainWindow::Hann);
            set (params::GrPitchRand, 12.0f);
            set (params::GrQuant, (float) GrainQuant::Octaves);
            set (params::GrPanRand, 1.0f);
            set (params::GrSpray, 0.03f);
            set (params::GrJitter, 0.6f);
            break;
        case 2: // rhythmic: a grain on every sixteenth, some reversed, some an octave up
            scan (GrainScan::Loop, 1.0f, rnd (0.25f, 0.6f));
            set (params::GrEmit, (float) GrainEmit::Sync);
            set (params::GrRateDiv, 1.0f);
            set (params::GrSizeSync, 1.0f);
            set (params::GrSizeDiv, 1.0f);
            set (params::GrWindow, (float) GrainWindow::Tukey);
            set (params::GrSpray, 0.0f);
            set (params::GrJitter, 0.0f);
            set (params::GrReverse, 0.25f);
            set (params::GrPitchRand, 12.0f);
            set (params::GrQuant, (float) GrainQuant::Octaves);
            set (params::GrLevelRand, 0.3f);
            set (params::GrPanRand, 0.3f);
            break;
        case 3: // every grain swells in backwards
            scan (GrainScan::Loop, rnd (0.2f, 0.4f), 1.0f);
            grains (rnd (300.0f, 500.0f), 4.0f, GrainWindow::Swell);
            set (params::GrReverse, 1.0f);
            set (params::GrPanRand, 0.6f);
            set (params::GrSpray, 0.02f);
            break;
        case 4: // pulsar: a grain per cycle, the sample as a formant
            scan (GrainScan::Freeze, 0.0f, 1.0f);
            set (params::GrEmit, (float) GrainEmit::Pitch);
            grains (rnd (3.0f, 9.0f), 4.0f, GrainWindow::Gauss);
            set (params::GrKeyTrack, 0.0f);
            set (params::GrSpray, 0.005f);
            set (params::GrPanRand, 0.15f);
            set (params::GrJitter, 0.0f);
            break;
        case 5: // broken, stuttering, scattered
            scan (GrainScan::Loop, rnd (1.0f, 2.5f), 1.0f);
            grains (rnd (20.0f, 50.0f), rnd (2.0f, 4.0f), GrainWindow::Perc);
            set (params::GrJitter, 1.0f);
            set (params::GrSpray, rnd (0.2f, 0.4f));
            set (params::GrPitchRand, 7.0f);
            set (params::GrQuant, (float) GrainQuant::Fifths);
            set (params::GrReverse, 0.5f);
            set (params::GrLevelRand, 0.5f);
            set (params::GrSizeRand, 0.7f);
            set (params::GrPanRand, 1.0f);
            break;
        case 6: // plucked octaves falling everywhere
            scan (GrainScan::PingPong, rnd (0.15f, 0.35f), rnd (0.3f, 0.7f));
            grains (rnd (90.0f, 160.0f), 6.0f, GrainWindow::Perc);
            set (params::GrPitchRand, 24.0f);
            set (params::GrQuant, (float) GrainQuant::Octaves);
            set (params::GrGlide, -rnd (0.0f, 2.0f));
            set (params::GrPanRand, 1.0f);
            set (params::GrSpray, 0.05f);
            break;
        case 7: // classic time stretch: the sound, slowed, pitch kept
            scan (GrainScan::Loop, rnd (0.2f, 0.35f), 1.0f);
            grains (rnd (70.0f, 110.0f), 6.0f, GrainWindow::Hann);
            set (params::GrSpray, 0.005f);
            set (params::GrJitter, 0.15f);
            set (params::GrPanRand, 0.25f);
            break;
        default: // a major-scale sparkle drifting slowly
            scan (GrainScan::Loop, rnd (0.03f, 0.1f), rnd (0.3f, 0.8f));
            grains (rnd (50.0f, 90.0f), 5.0f, GrainWindow::Perc);
            set (params::GrPitchRand, 12.0f);
            set (params::GrQuant, (float) GrainQuant::Major);
            set (params::GrSpray, 0.05f);
            set (params::GrPanRand, 1.0f);
            set (params::GrLevelRand, 0.4f);
            set (params::GrJitter, 0.7f);
            break;
    }
    recipe = names[pick];
    recipeShown = juce::Time::getMillisecondCounterHiRes();
    refresh();
    repaint();
}

bool GranularEditorPanel::keyPressed (const juce::KeyPress& key)
{
    if (key == juce::KeyPress::escapeKey)
    {
        close();
        return true;
    }
    return false;
}

void GranularEditorPanel::paint (juce::Graphics& g)
{
    ModerLookAndFeel::drawCard (g, getLocalBounds().toFloat());
    auto top = headerArea;
    g.setColour (ink());
    g.setFont (theme::font (20.0f, true));
    g.drawText ("Granular", top.removeFromLeft (110), juce::Justification::centredLeft);
    g.setColour (muted());
    g.setFont (theme::font (13.0f));
    juce::String what;
    const auto status = processor.slotStatus (slot, ModerProcessor::SourceKind::Granular);
    if (status.loading)
        what = "Loading...";
    else if (! status.error.empty())
        what = juce::String (status.error);
    else if (source != nullptr)
    {
        what = juce::String (source->name) + "   " + juce::String (source->seconds (viewRegion), 2) + " s";
        if (! source->single && source->ms != nullptr)
            what << ", " << (int) source->ms->regions.size() << " zones";
    }
    else
        what = "No source";
    g.drawText (what, top.withTrimmedRight (480), juce::Justification::centredLeft);
    if (recipe.isNotEmpty())
    {
        g.setColour (accent);
        g.setFont (theme::font (13.0f, true));
        g.drawText (recipe, top.withTrimmedRight (430).removeFromRight (220), juce::Justification::centredRight);
    }

    drawPanel (g, canvasPanel, accent, "01", "SAMPLE");
    drawPanel (g, shapePanel, accent, "02", "GRAIN");
    drawPanel (g, scanPanel, accent, "03", "SCAN");
    drawPanel (g, grainsPanel, accent, "04", "EMIT");
    drawPanel (g, randomPanel, accent, "05", "RANDOM");
    drawPanel (g, macroPanel, accent, "06", "MACROS");

    if (const int active = [this] {
            int n = 0;
            if (source != nullptr)
                n = (int) processor.playheads (slot).heads (kGrainHeadTag + viewRegion).size();
            return n;
        }(); active > 0)
    {
        g.setColour (muted());
        g.setFont (theme::font (11.0f));
        g.drawText (juce::String (active) + " grains", canvasPanel.reduced (16, 10).removeFromTop (22), juce::Justification::centredRight);
    }
}

void GranularEditorPanel::resized()
{
    const int gap = 12;
    auto r = getLocalBounds().reduced (20, 0).withTrimmedBottom (20);
    headerArea = r.removeFromTop (60).withTrimmedLeft (4);
    {
        auto h = headerArea;
        closeButton.setBounds (h.removeFromRight (36).withSizeKeepingCentre (32, 32));
        h.removeFromRight (8);
        surpriseButton.setBounds (h.removeFromRight (110).withSizeKeepingCentre (110, 30));
        h.removeFromRight (8);
        resetButton.setBounds (h.removeFromRight (70).withSizeKeepingCentre (70, 30));
        h.removeFromRight (8);
        loadButton.setBounds (h.removeFromRight (80).withSizeKeepingCentre (80, 30));
        h.removeFromRight (8);
        regionButton.setBounds (h.removeFromRight (110).withSizeKeepingCentre (110, 30));
    }

    auto dial = [this] (int field) -> Dial*
    {
        for (auto& d : dials)
            if ((int) d->getProperties()["field"] == field)
                return d.get();
        return nullptr;
    };
    auto row = [&] (juce::Rectangle<int> area, std::initializer_list<int> fields, int columns)
    {
        const int w = area.getWidth() / juce::jmax (1, columns);
        for (const int f : fields)
            if (auto* d = dial (f))
                d->setBounds (area.removeFromLeft (w).reduced (3, 0));
    };

    auto bottom = r.removeFromBottom (juce::jlimit (120, 150, r.getHeight() / 4));
    r.removeFromBottom (gap);
    shapePanel = r.removeFromRight (juce::jlimit (280, 340, r.getWidth() / 4));
    r.removeFromRight (gap);
    canvasPanel = r;
    canvas->setBounds (canvasPanel.reduced (16, 0).withTrimmedTop (40).withTrimmedBottom (14));

    {
        auto s = shapePanel.reduced (14, 0).withTrimmedTop (40).withTrimmedBottom (12);
        windowsA->setBounds (s.removeFromTop (24));
        s.removeFromTop (4);
        windowsB->setBounds (s.removeFromTop (24).withTrimmedRight (s.getWidth() / 4));
        s.removeFromTop (8);
        windowView->setBounds (s.removeFromTop (juce::jlimit (50, 130, s.getHeight() / 3)));
        s.removeFromTop (12);
        sizeMode->setBounds (s.removeFromTop (22).removeFromLeft (110));
        s.removeFromTop (10);
        const int rowH = juce::jmin (112, s.getHeight() / 2);
        auto row1 = s.removeFromTop (rowH), row2 = s.removeFromTop (rowH);
        const int w = row1.getWidth() / 3;
        if (auto* d = dial (params::GrSize)) d->setBounds (row1.withWidth (w).reduced (3, 0));
        if (auto* d = dial (params::GrSizeDiv)) d->setBounds (row1.withWidth (w).reduced (3, 0));
        row1.removeFromLeft (w);
        row (row1, { params::GrSkew, params::GrPitch }, 2);
        row (row2, { params::GrGlide, params::GrKeyTrack, params::GrRoot }, 3);
    }

    macroPanel = bottom.removeFromRight (juce::jlimit (250, 300, bottom.getWidth() / 5));
    bottom.removeFromRight (gap);
    const int third = (bottom.getWidth() - 2 * gap) / 10;
    scanPanel = bottom.removeFromLeft (third * 3);
    bottom.removeFromLeft (gap);
    grainsPanel = bottom.removeFromLeft (third * 3);
    bottom.removeFromLeft (gap);
    randomPanel = bottom;

    auto chipsAt = [] (juce::Rectangle<int> panel, int width) { return juce::Rectangle<int> (panel.getX() + 100, panel.getY() + 9, juce::jmin (width, panel.getWidth() - 116), 24); };
    scanMode->setBounds (chipsAt (scanPanel, 300));
    emitMode->setBounds (chipsAt (grainsPanel, 240));
    quantMode->setBounds (chipsAt (randomPanel, 380));
    {
        auto s = scanPanel.reduced (14, 0).withTrimmedTop (40).withTrimmedBottom (10);
        position->setBounds (s.removeFromLeft (juce::jmin (76, s.getWidth() / 4)));
        s.removeFromLeft (6);
        row (s, { params::GrSpeed, params::GrLoop, params::GrStartRand, params::GrXFade }, 4);
    }
    {
        auto s = grainsPanel.reduced (14, 0).withTrimmedTop (40).withTrimmedBottom (10);
        const int w = s.getWidth() / 3;
        if (auto* d = dial (params::GrDensity)) d->setBounds (s.withWidth (w).reduced (3, 0));
        if (auto* d = dial (params::GrRateDiv)) d->setBounds (s.withWidth (w).reduced (3, 0));
        s.removeFromLeft (w);
        row (s, { params::GrJitter, params::GrMaxGrains }, 2);
    }
    row (randomPanel.reduced (14, 0).withTrimmedTop (40).withTrimmedBottom (10),
         { params::GrSpray, params::GrPitchRand, params::GrPanRand, params::GrLevelRand, params::GrSizeRand, params::GrReverse }, 6);
    {
        auto m = macroPanel.reduced (12, 0).withTrimmedTop (38).withTrimmedBottom (10);
        const int w = m.getWidth() / kNumGranularMacros;
        for (auto& k : macros)
            k->setBounds (m.removeFromLeft (w));
    }
}

void showGranularEditor (juce::Component& from, ModerProcessor& processor, int slotKey)
{
    if (auto* host = from.findParentComponentOfClass<OverlayHost>())
        host->showView (std::make_unique<GranularEditorPanel> (processor, slotKey));
}

} // namespace moder
