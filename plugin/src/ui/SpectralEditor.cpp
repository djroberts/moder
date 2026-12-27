#include "SpectralEditor.h"

#include "ModerLookAndFeel.h"
#include "Theme.h"
#include "Widgets.h"

#include <cmath>

namespace moder
{

namespace
{
    juce::Colour ink()     { return theme::textStrong; }
    juce::Colour muted()   { return theme::textMuted; }
    juce::Colour line()    { return theme::panelBorder; }
    // The canvas is always a deep "darkroom", in both themes: spectrograms read best on black
    const juce::Colour kDeep { 0xff0b0e16 };
    const juce::Colour kDeepEdge { 0xff252b3d };

    bool isSourceFile (const juce::File& f) { return f.hasFileExtension ("wav;wave;aif;aiff;flac;ogg;sfz"); }

    juce::String noteName (int note)
    {
        static const char* const names[] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
        return juce::String (names[((note % 12) + 12) % 12]) + juce::String (note / 12 - 1);
    }

    juce::String percent (float v) { return juce::String (juce::roundToInt (v * 100.0f)) + "%"; }
    juce::String signedPercent (float v) { return (v > 0.0f ? "+" : "") + juce::String (juce::roundToInt (v * 100.0f)) + "%"; }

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

    // What a lens type's Param shows
    juce::String paramText (int type, float p)
    {
        switch ((LensType) type)
        {
            case LensType::Smear:     return juce::String (0.05 * std::pow (40.0, (p + 1.0) * 0.5), 2) + " s";
            case LensType::Shift:
            case LensType::Comb:      return (p > 0.0f ? "+" : "") + juce::String (p * 2.0f, 2) + " oct";
            case LensType::Harmonize: return p < -0.33f ? "Odd" : p > 0.33f ? "Oct + 5th" : "All";
            case LensType::Scatter:   return percent (0.05f + 0.9f * (p + 1.0f) * 0.5f);
            default:                  return "-";
        }
    }

    // A sensible Param for a new lens of `type`
    float defaultParam (int type)
    {
        switch ((LensType) type)
        {
            case LensType::Smear: return 0.2f;
            case LensType::Shift: return 0.5f;    // an octave up
            case LensType::Scatter: return 0.2f;
            default: return 0.0f;
        }
    }

    const char* const kLensHelp[] = {
        "",
        "Keep: only what's inside the Keep lenses plays (in time and frequency). Draw several to combine them.",
        "Cut: removes what's under it.",
        "Boost: up to +12 dB under it.",
        "Freeze: while the scan crosses it, holds the spectrum found at its left edge.",
        "Smear: blurs over time, turns anything into a pad. Param: the tail.",
        "Shift: moves the frequencies under it. Param: -2 .. +2 octaves.",
        "Harmonize: pulls the frequencies onto the played note's harmonics. Param: odd only / all / octaves + fifths.",
        "Comb: a comb tuned to the played note. Param: its spacing.",
        "Scatter: per-bin random flicker, glitter. Param: how sparse.",
    };
}

juce::Colour SpectralEditorPanel::lensColour (int type)
{
    static const juce::uint32 colours[] = { 0xff8a90a6, 0xffc9d3f2, 0xffff4f6d, 0xffffa41b, 0xff5ad8ff,
                                            0xffb18cff, 0xff2f9bff, 0xff22e3a0, 0xffff5cc8, 0xfffff06a };
    return juce::Colour (colours[juce::jlimit (0, (int) std::size (colours) - 1, type)]);
}

juce::Image spectrogramImage (const SpectralFrames& f, int width, int height, juce::Colour accent)
{
    const int w = juce::jlimit (1, juce::jmax (1, width), juce::jmax (1, f.frames));
    const int h = juce::jmax (8, height);
    juce::Image img (juce::Image::RGB, w, h, false);
    if (f.frames <= 0)
        return img;

    // Colour ramp: deep -> accent (dark) -> accent -> near white
    std::array<juce::Colour, 256> ramp;
    for (int i = 0; i < 256; ++i)
    {
        const float v = (float) i / 255.0f;
        juce::Colour c = v < 0.45f ? kDeep.interpolatedWith (accent.darker (0.9f), v / 0.45f)
                       : v < 0.8f  ? accent.darker (0.9f).interpolatedWith (accent, (v - 0.45f) / 0.35f)
                                   : accent.interpolatedWith (juce::Colour (0xfffff8f0), (v - 0.8f) / 0.2f);
        ramp[(size_t) i] = c;
    }

    const float floorDb = f.peakDb - 78.0f;
    const auto binHz = (float) f.binHz();
    // Per row: the analysis bins it spans
    std::vector<std::pair<int, int>> rows ((size_t) h);
    for (int y = 0; y < h; ++y)
    {
        const float top = 1.0f - (float) y / (float) h, bottom = 1.0f - (float) (y + 1) / (float) h;
        int b0 = (int) std::floor (spectralYToHz (bottom) / binHz), b1 = (int) std::ceil (spectralYToHz (top) / binHz);
        b0 = juce::jlimit (1, kSpectralBins - 1, b0);
        b1 = juce::jlimit (b0, kSpectralBins - 1, b1);
        rows[(size_t) y] = { b0, b1 };
    }
    juce::Image::BitmapData data (img, juce::Image::BitmapData::writeOnly);
    for (int x = 0; x < w; ++x)
    {
        const int frame = w > 1 ? juce::roundToInt ((double) x * (f.frames - 1) / (double) (w - 1)) : 0;
        for (int y = 0; y < h; ++y)
        {
            float db = -140.0f;
            for (int b = rows[(size_t) y].first; b <= rows[(size_t) y].second; ++b)
                db = juce::jmax (db, f.db (frame, b));
            const float v = juce::jlimit (0.0f, 1.0f, (db - floorDb) / 78.0f);
            data.setPixelColour (x, y, ramp[(size_t) juce::roundToInt (v * v * 255.0f)]);   // (the native pixel order differs per platform)
        }
    }
    return img;
}

//==============================================================================
/** A small rotary value: label above, value below. Drag up / down (shift: fine), double-click resets, wheel nudges. */
class SpectralEditorPanel::Dial final : public juce::Component, public juce::SettableTooltipClient
{
public:
    Dial (juce::String n, float lo, float hi, float d, juce::Colour c, std::function<juce::String (float)> f, bool integer = false)
        : name (std::move (n)), minV (lo), maxV (hi), def (d), value (d), colour (c), format (std::move (f)), whole (integer) {}

    std::function<void (float)> onChange;

    void setValue (float v)
    {
        v = juce::jlimit (minV, maxV, v);
        if (! juce::exactlyEqual (v, value))
        {
            value = v;
            repaint();
        }
    }
    float getValue() const { return value; }
    void setLabel (const juce::String& n) { if (n != name) { name = n; repaint(); } }

    void paint (juce::Graphics& g) override
    {
        const float alpha = isEnabled() ? 1.0f : theme::disabledAlpha * 0.6f;
        auto b = getLocalBounds().toFloat();
        g.setFont (theme::font (10.0f, true));
        g.setColour (muted().withMultipliedAlpha (alpha));
        g.drawText (name.toUpperCase(), b.removeFromTop (14.0f), juce::Justification::centred);
        auto text = b.removeFromBottom (15.0f);
        const float size = juce::jmin (b.getWidth(), b.getHeight()) - 4.0f;
        const auto dial = b.withSizeKeepingCentre (size, size);
        const auto centre = dial.getCentre();
        const float r = size * 0.5f, lw = juce::jmax (3.0f, size * 0.11f);
        constexpr float a0 = -2.4f, a1 = 2.4f;
        const float norm = (value - minV) / (maxV - minV);
        const float from = minV < 0.0f && maxV > 0.0f ? a0 + (a1 - a0) * (-minV / (maxV - minV)) : a0;
        const float to = a0 + (a1 - a0) * norm;
        juce::Path track, arc;
        track.addCentredArc (centre.x, centre.y, r - lw, r - lw, 0.0f, a0, a1, true);
        arc.addCentredArc (centre.x, centre.y, r - lw, r - lw, 0.0f, juce::jmin (from, to), juce::jmax (from, to), true);
        g.setColour (theme::track.withMultipliedAlpha (alpha));
        g.strokePath (track, juce::PathStrokeType (lw, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        g.setColour (colour.withMultipliedAlpha (alpha));
        g.strokePath (arc, juce::PathStrokeType (lw, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        const auto tip = centre.getPointOnCircumference (r - lw * 2.4f, to);
        g.setColour (ink().withMultipliedAlpha (alpha));
        g.drawLine ({ centre.getPointOnCircumference (r * 0.18f, to), tip }, 2.0f);
        g.setFont (theme::font (11.0f, true));
        g.setColour (ink().withMultipliedAlpha (alpha));
        g.drawText (format (value), text, juce::Justification::centred);
    }

    void mouseDown (const juce::MouseEvent&) override { startValue = value; }
    void mouseDrag (const juce::MouseEvent& e) override
    {
        const float scale = e.mods.isShiftDown() ? 1500.0f : 160.0f;
        set (startValue - (float) e.getDistanceFromDragStartY() / scale * (maxV - minV));
    }
    void mouseDoubleClick (const juce::MouseEvent&) override { set (def); }
    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails& w) override
    {
        set (value + w.deltaY * (maxV - minV) * (whole ? 0.25f : 0.05f));
    }

private:
    void set (float v)
    {
        v = juce::jlimit (minV, maxV, whole ? (float) juce::roundToInt (v) : v);
        if (juce::exactlyEqual (v, value))
            return;
        value = v;
        repaint();
        if (onChange)
            onChange (value);
    }

    juce::String name;
    const float minV, maxV, def;
    float value, startValue = 0.0f;
    juce::Colour colour;
    std::function<juce::String (float)> format;
    const bool whole;
};

//==============================================================================
/** A row of pill chips, one selected. */
class SpectralEditorPanel::Chips final : public juce::Component, public juce::SettableTooltipClient
{
public:
    Chips (juce::StringArray i, std::vector<juce::Colour> c) : items (std::move (i)), colours (std::move (c)) {}

    std::function<void (int)> onSelect;
    int selected = 0;
    int dimFrom = 1 << 30; // items before this index show as available, the rest dimmed (unused unless set)

    void setSelected (int s) { if (s != selected) { selected = s; repaint(); } }

    void paint (juce::Graphics& g) override
    {
        const auto cells = layout();
        for (int i = 0; i < items.size(); ++i)
        {
            const auto r = cells[(size_t) i].toFloat().reduced (2.0f, 1.0f);
            const auto c = colours.empty() ? juce::Colour (0xff2f9bff) : colours[(size_t) i % colours.size()];
            const bool on = i == selected;
            g.setColour (on ? c.withAlpha (0.22f) : theme::panel);
            g.fillRoundedRectangle (r, r.getHeight() * 0.5f);
            g.setColour (on ? c : line());
            g.drawRoundedRectangle (r.reduced (0.5f), r.getHeight() * 0.5f, on ? 1.6f : 1.0f);
            auto inner = r.reduced (8.0f, 0.0f);
            if (! colours.empty())
            {
                g.setColour (c);
                g.fillEllipse (inner.removeFromLeft (8.0f).withSizeKeepingCentre (8.0f, 8.0f));
                inner.removeFromLeft (5.0f);
            }
            g.setColour (on ? ink() : theme::text);
            g.setFont (theme::font (11.0f, on));
            g.drawFittedText (items[i], inner.toNearestInt(), juce::Justification::centred, 1, 0.8f);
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
    std::vector<juce::Colour> colours;
};

//==============================================================================
/** The spectrogram with its lenses, the scan heads and the time ruler. */
class SpectralEditorPanel::Canvas final : public juce::Component
{
public:
    explicit Canvas (SpectralEditorPanel& o) : owner (o) { setWantsKeyboardFocus (false); }

    void setFrames (std::shared_ptr<const SpectralFrames> f)
    {
        if (f == frames)
            return;
        frames = std::move (f);
        image = frames != nullptr ? spectrogramImage (*frames, 1400, 320, owner.accent) : juce::Image();
        repaint();
    }

    juce::Rectangle<float> plot() const { return getLocalBounds().toFloat().withTrimmedLeft (40.0f).withTrimmedBottom (26.0f).reduced (0.0f, 2.0f); }
    juce::Rectangle<float> ruler() const { const auto p = plot(); return { p.getX(), p.getBottom() + 4.0f, p.getWidth(), 20.0f }; }
    float xOf (float t) const { const auto p = plot(); return p.getX() + p.getWidth() * t; }
    float yOf (float f) const { const auto p = plot(); return p.getBottom() - p.getHeight() * f; }
    float tOf (float x) const { const auto p = plot(); return juce::jlimit (0.0f, 1.0f, (x - p.getX()) / p.getWidth()); }
    float fOf (float y) const { const auto p = plot(); return juce::jlimit (0.0f, 1.0f, (p.getBottom() - y) / p.getHeight()); }

    juce::Rectangle<float> lensBox (int l) const
    {
        const float t0 = owner.lens (l, params::LnT0), t1 = owner.lens (l, params::LnT1);
        const float f0 = owner.lens (l, params::LnF0), f1 = owner.lens (l, params::LnF1);
        return juce::Rectangle<float>::leftTopRightBottom (xOf (juce::jmin (t0, t1)), yOf (juce::jmax (f0, f1)),
                                                           xOf (juce::jmax (t0, t1)), yOf (juce::jmin (f0, f1)));
    }
    bool active (int l) const { return juce::roundToInt (owner.lens (l, params::LnType)) != 0; }

    void paint (juce::Graphics& g) override
    {
        const auto all = getLocalBounds().toFloat();
        const auto p = plot();
        g.setColour (kDeep);
        g.fillRoundedRectangle (p.expanded (2.0f), 8.0f);
        if (frames == nullptr || ! image.isValid())
        {
            g.setColour (juce::Colours::white.withAlpha (0.85f));
            g.setFont (theme::font (16.0f, true));
            g.drawText ("Drop a sample or an .sfz here", p.withTrimmedBottom (p.getHeight() * 0.5f - 6.0f).toNearestInt(), juce::Justification::centredBottom);
            g.setColour (juce::Colours::white.withAlpha (0.5f));
            g.setFont (theme::font (12.0f));
            g.drawText ("or press LOAD. Any sound becomes a texture: draw lenses over it to reshape it",
                        p.withTrimmedTop (p.getHeight() * 0.5f + 6.0f).toNearestInt(), juce::Justification::centredTop);
            return;
        }

        {
            juce::Graphics::ScopedSaveState save (g);
            juce::Path clip;
            clip.addRoundedRectangle (p, 6.0f);
            g.reduceClipRegion (clip);
            g.setImageResamplingQuality (juce::Graphics::highResamplingQuality);
            g.drawImage (image, p, juce::RectanglePlacement::stretchToFit);

            // Keep lenses: everything outside them sinks into the dark
            juce::Path outside;
            outside.setUsingNonZeroWinding (false);
            outside.addRectangle (p);
            bool keeps = false;
            for (int l = 0; l < kNumSpectralLenses; ++l)
                if (juce::roundToInt (owner.lens (l, params::LnType)) == (int) LensType::Keep)
                {
                    outside.addRectangle (lensBox (l));
                    keeps = true;
                }
            if (keeps)
            {
                g.setColour (kDeep.withAlpha (0.72f));
                g.fillPath (outside);
            }
        }

        // Frequency grid
        g.setFont (theme::font (10.0f, true));
        for (float hz : { 50.0f, 100.0f, 200.0f, 500.0f, 1000.0f, 2000.0f, 5000.0f, 10000.0f })
        {
            const float y = yOf (spectralHzToY (hz));
            g.setColour (juce::Colours::white.withAlpha (0.07f));
            g.drawHorizontalLine ((int) y, p.getX(), p.getRight());
            g.setColour (muted());
            g.drawText (hz >= 1000.0f ? juce::String ((int) (hz / 1000.0f)) + "k" : juce::String ((int) hz),
                        juce::Rectangle<float> (all.getX(), y - 7.0f, 34.0f, 14.0f), juce::Justification::centredRight);
        }

        // Time ruler: seconds, the loop span and the Position marker
        const auto r = ruler();
        g.setColour (theme::panel);
        g.fillRoundedRectangle (r, 5.0f);
        g.setColour (line());
        g.drawRoundedRectangle (r.reduced (0.5f), 5.0f, 1.0f);
        const double secs = frames->seconds();
        const double step = secs > 20 ? 5.0 : secs > 8 ? 2.0 : secs > 3 ? 1.0 : secs > 1 ? 0.25 : 0.1;
        g.setFont (theme::font (9.5f));
        for (double s = 0.0; s <= secs + 1e-9; s += step)
        {
            const float x = xOf ((float) (s / juce::jmax (secs, 1e-6)));
            g.setColour (line());
            g.drawVerticalLine ((int) x, r.getY() + 13.0f, r.getBottom());
            g.setColour (muted());
            g.drawText (juce::String (s, step < 1.0 ? 2 : 0) + "s", juce::Rectangle<float> (x + 2.0f, r.getY(), 40.0f, 12.0f), juce::Justification::centredLeft);
        }
        const float pos = owner.processor.state().getRawParameterValue (params::keyId (owner.slot, "index"))->load();
        const int play = juce::roundToInt (owner.processor.spectralValue (owner.slot, params::SpPlay));
        if (play == (int) SpectralPlay::Loop || play == (int) SpectralPlay::PingPong)
        {
            const float len = owner.processor.spectralValue (owner.slot, params::SpLoop);
            const float end = pos + len;
            g.setColour (owner.accent.withAlpha (0.16f));
            g.fillRect (juce::Rectangle<float>::leftTopRightBottom (xOf (pos), p.getY(), xOf (juce::jmin (1.0f, end)), p.getBottom()).withTrimmedTop (p.getHeight() - 3.0f));
            g.setColour (owner.accent.withAlpha (0.5f));
            g.fillRect (juce::Rectangle<float>::leftTopRightBottom (xOf (pos), r.getY() + 2.0f, xOf (juce::jmin (1.0f, end)), r.getY() + 5.0f));
            if (play == (int) SpectralPlay::Loop)
            {
                // The crossfade: where the end fades out, and the audio before Position it fades into
                const float fade = len * owner.processor.spectralValue (owner.slot, params::SpLoopFade);
                if (fade > 0.0f && end <= 1.0f)
                {
                    juce::ColourGradient out (owner.accent.withAlpha (0.0f), xOf (end - fade), 0.0f, owner.accent.withAlpha (0.9f), xOf (end), 0.0f, false);
                    g.setGradientFill (out);
                    g.fillRect (juce::Rectangle<float>::leftTopRightBottom (xOf (end - fade), r.getY() + 1.0f, xOf (end), r.getY() + 7.0f));
                    juce::ColourGradient in (owner.accent.withAlpha (0.0f), xOf (juce::jmax (0.0f, pos - fade)), 0.0f, owner.accent.withAlpha (0.6f), xOf (pos), 0.0f, false);
                    g.setGradientFill (in);
                    g.fillRect (juce::Rectangle<float>::leftTopRightBottom (xOf (juce::jmax (0.0f, pos - fade)), r.getY() + 2.0f, xOf (pos), r.getY() + 5.0f));
                }
            }
            if (end > 1.0f)
                g.fillRect (juce::Rectangle<float>::leftTopRightBottom (xOf (0.0f), r.getY() + 2.0f, xOf (end - 1.0f), r.getY() + 5.0f));
        }
        {
            const float x = xOf (pos);
            juce::Path tri;
            tri.addTriangle (x - 6.0f, r.getBottom(), x + 6.0f, r.getBottom(), x, r.getY() + 6.0f);
            g.setColour (owner.accent);
            g.fillPath (tri);
            g.setColour (owner.accent.withAlpha (0.55f));
            g.drawVerticalLine ((int) x, p.getY(), p.getBottom());
        }

        // Painted effects: one tinted layer per type
        if (const auto* paint = owner.processor.spectralPaint (owner.slot, false))
        {
            const unsigned used = paint->used.load();
            if (paintShown != owner.paintVersion)
            {
                paintShown = owner.paintVersion;
                for (int type = 1; type < kNumLensTypes; ++type)
                {
                    auto& img = paintImages[(size_t) type];
                    if ((used >> type & 1u) == 0)
                    {
                        img = {};
                        continue;
                    }
                    img = juce::Image (juce::Image::ARGB, SpectralPaint::kW, SpectralPaint::kH, true);
                    juce::Image::BitmapData data (img, juce::Image::BitmapData::writeOnly);
                    const auto c = lensColour (type);
                    for (int y = 0; y < SpectralPaint::kH; ++y)
                        for (int x = 0; x < SpectralPaint::kW; ++x)
                            if (const auto v = paint->cell (type, x, y); v != 0)
                                data.setPixelColour (x, SpectralPaint::kH - 1 - y, c.withAlpha ((float) v / 255.0f * 0.55f));
                }
            }
            juce::Graphics::ScopedSaveState save (g);
            g.reduceClipRegion (p.toNearestInt());
            g.setImageResamplingQuality (juce::Graphics::highResamplingQuality);
            // (cell centres sit on the grid's edges: stretch half a cell past each side)
            const auto grid = p.expanded (p.getWidth() * 0.5f / (SpectralPaint::kW - 1), p.getHeight() * 0.5f / (SpectralPaint::kH - 1));
            for (int type = 1; type < kNumLensTypes; ++type)
                if (paintImages[(size_t) type].isValid())
                    g.drawImage (paintImages[(size_t) type], grid, juce::RectanglePlacement::stretchToFit);
        }

        // Lenses (faded while painting)
        const double now = juce::Time::getMillisecondCounterHiRes() * 0.001;
        for (int l = 0; l < kNumSpectralLenses; ++l)
        {
            if (! active (l))
                continue;
            const int type = juce::roundToInt (owner.lens (l, params::LnType));
            const auto c = lensColour (type).withMultipliedAlpha (owner.painting ? 0.45f : 1.0f);
            const auto box = lensBox (l);
            const bool sel = l == owner.selected;
            const float amount = owner.lens (l, params::LnAmount);
            const float feather = owner.lens (l, params::LnFeather);
            if (type != (int) LensType::Keep)
            {
                // Soft core: the feathered edge drawn as a gradient-ish inner fill
                g.setColour (c.withAlpha ((sel ? 0.20f : 0.12f) * (0.4f + 0.6f * amount)));
                g.fillRoundedRectangle (box, 6.0f);
                const auto core = box.reduced (box.getWidth() * feather * 0.25f, box.getHeight() * feather * 0.25f);
                g.setColour (c.withAlpha ((sel ? 0.16f : 0.09f) * (0.4f + 0.6f * amount)));
                g.fillRoundedRectangle (core, 5.0f);
            }
            g.setColour (c.withAlpha (sel ? 1.0f : 0.8f));
            g.drawRoundedRectangle (box, 6.0f, sel ? 2.2f : 1.4f);

            // Drift: a ghost where the lens is right now (it wanders per note)
            if (owner.lens (l, params::LnDrift) > 0.0f)
            {
                SpectralLens L;
                L.t0 = owner.lens (l, params::LnT0);
                L.t1 = owner.lens (l, params::LnT1);
                L.f0 = owner.lens (l, params::LnF0);
                L.f1 = owner.lens (l, params::LnF1);
                L.drift = owner.lens (l, params::LnDrift);
                L.driftRate = owner.lens (l, params::LnRate);
                const auto rr = lensRectAt (L, l, std::fmod (now, 1000.0));
                const auto ghost = juce::Rectangle<float>::leftTopRightBottom (xOf (rr.t0), yOf (rr.f1), xOf (rr.t1), yOf (rr.f0));
                juce::Path gp;
                gp.addRoundedRectangle (ghost, 6.0f);
                juce::Path dashed;
                const float dashes[] = { 4.0f, 4.0f };
                juce::PathStrokeType (1.2f).createDashedStroke (dashed, gp, dashes, 2);
                g.setColour (c.withAlpha (0.55f));
                g.fillPath (dashed);
            }

            // Tag: number, type, amount
            juce::String tag = juce::String (l + 1) + "  " + params::lensTypes[type].toUpperCase() + "  " + percent (amount);
            const int macro = juce::roundToInt (owner.lens (l, params::LnMacro));
            if (macro > 0)
                tag << "  M" << macro;
            g.setFont (theme::font (10.0f, true));
            const float tw = juce::GlyphArrangement::getStringWidth (theme::font (10.0f, true), tag) + 14.0f;
            auto tagBox = juce::Rectangle<float> (box.getX() + 4.0f, box.getY() + 4.0f, tw, 16.0f);
            if (tagBox.getRight() > p.getRight())
                tagBox.setX (p.getRight() - tw - 2.0f);
            g.setColour (kDeep.withAlpha (0.8f));
            g.fillRoundedRectangle (tagBox, 8.0f);
            g.setColour (c);
            g.drawText (tag, tagBox, juce::Justification::centred);

            if (sel)
                for (auto pt : { box.getTopLeft(), box.getTopRight(), box.getBottomLeft(), box.getBottomRight() })
                {
                    g.setColour (kDeep);
                    g.fillEllipse (juce::Rectangle<float> (9.0f, 9.0f).withCentre (pt));
                    g.setColour (c);
                    g.drawEllipse (juce::Rectangle<float> (9.0f, 9.0f).withCentre (pt), 1.8f);
                }
        }

        // The brush under the pointer
        if (owner.painting && hovering && p.contains (lastPos))
        {
            const auto c = owner.erasing ? juce::Colours::white : lensColour (owner.brush);
            const float br = owner.brushSize;
            g.setColour (c.withAlpha (0.9f));
            if (owner.brushShape == 3)   // Band: the whole length
                g.drawRect (juce::Rectangle<float> (p.getX(), lastPos.y - br, p.getWidth(), 2.0f * br), 1.2f);
            else
                g.drawEllipse (juce::Rectangle<float> (2.0f * br, 2.0f * br).withCentre (lastPos), 1.4f);
            if (owner.brushShape == 2)   // Harmonics: where the overtones land
            {
                const float hz = spectralYToHz (fOf (lastPos.y));
                for (int n = 2; n <= 24 && hz * (float) n < kSpectralMaxHz; ++n)
                {
                    const float yy = yOf (spectralHzToY (hz * (float) n));
                    g.setColour (c.withAlpha (0.6f / std::sqrt ((float) n)));
                    g.drawHorizontalLine ((int) yy, lastPos.x - br, lastPos.x + br);
                }
            }
        }

        // The lens being drawn
        if (drag == Drag::Create)
        {
            const auto c = lensColour (owner.brush);
            const auto box = juce::Rectangle<float> (downPos, lastPos).getIntersection (p);
            g.setColour (c.withAlpha (0.15f));
            g.fillRoundedRectangle (box, 6.0f);
            g.setColour (c);
            g.drawRoundedRectangle (box, 6.0f, 1.6f);
        }

        // Scan heads of the voices playing this zone
        for (const auto& h : owner.processor.playheads (owner.slot).heads (owner.viewRegion))
        {
            const float x = xOf (juce::jlimit (0.0f, 1.0f, h.position));
            for (int k = 3; k >= 1; --k)
            {
                g.setColour (juce::Colours::white.withAlpha (0.08f * (float) (4 - k)));
                g.fillRect (juce::Rectangle<float> (x - (float) k * 2.0f, p.getY(), (float) k * 4.0f, p.getHeight()));
            }
            g.setColour (juce::Colours::white.withAlpha (0.95f));
            g.fillRect (juce::Rectangle<float> (x - 0.75f, p.getY(), 1.5f, p.getHeight()));
        }

        g.setColour (kDeepEdge);
        g.drawRoundedRectangle (p.expanded (2.0f), 8.0f, 1.0f);
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        downPos = lastPos = e.position;
        drag = Drag::None;
        if (frames == nullptr)
        {
            owner.loadMenu();
            return;
        }
        if (ruler().expanded (0.0f, 4.0f).contains (e.position))
        {
            if (auto* prm = owner.processor.state().getParameter (params::keyId (owner.slot, "index")))
            {
                prm->beginChangeGesture();
                prm->setValueNotifyingHost (prm->convertTo0to1 (tOf (e.position.x)));
            }
            drag = Drag::Position;
            return;
        }
        if (owner.painting)
        {
            if (plot().contains (e.position) && ! e.mods.isPopupMenu())
            {
                drag = Drag::Paint;
                stroke (e.position, e.position, e.mods.isAltDown());
            }
            return;
        }
        int edges = 0;
        const int hit = hitLens (e.position, edges);
        if (e.mods.isPopupMenu())
        {
            if (hit >= 0)
            {
                owner.selectLens (hit);
                lensMenu (hit);
            }
            return;
        }
        if (hit >= 0)
        {
            owner.selectLens (hit);
            drag = edges != 0 ? Drag::Resize : Drag::Move;
            dragEdges = edges;
            for (int f = params::LnT0; f <= params::LnF1; ++f)
                start[(size_t) f] = owner.lens (hit, f);
            // normalise: t0 < t1, f0 < f1
            if (start[params::LnT0] > start[params::LnT1]) std::swap (start[params::LnT0], start[params::LnT1]);
            if (start[params::LnF0] > start[params::LnF1]) std::swap (start[params::LnF0], start[params::LnF1]);
            return;
        }
        if (plot().contains (e.position))
            drag = Drag::Create;
    }

    void mouseDrag (const juce::MouseEvent& e) override
    {
        prevPos = lastPos;
        lastPos = e.position;
        const int l = owner.selected;
        switch (drag)
        {
            case Drag::Position:
                if (auto* prm = owner.processor.state().getParameter (params::keyId (owner.slot, "index")))
                    prm->setValueNotifyingHost (prm->convertTo0to1 (tOf (e.position.x)));
                break;
            case Drag::Create:
                repaint();
                break;
            case Drag::Paint:
                stroke (prevPos, e.position, e.mods.isAltDown());
                break;
            case Drag::Move:
            {
                const auto p = plot();
                float dt = (e.position.x - downPos.x) / p.getWidth();
                float df = -(e.position.y - downPos.y) / p.getHeight();
                dt = juce::jlimit (-start[params::LnT0], 1.0f - start[params::LnT1], dt);
                df = juce::jlimit (-start[params::LnF0], 1.0f - start[params::LnF1], df);
                owner.setLens (l, params::LnT0, start[params::LnT0] + dt);
                owner.setLens (l, params::LnT1, start[params::LnT1] + dt);
                owner.setLens (l, params::LnF0, start[params::LnF0] + df);
                owner.setLens (l, params::LnF1, start[params::LnF1] + df);
                break;
            }
            case Drag::Resize:
            {
                const float t = tOf (e.position.x), f = fOf (e.position.y);
                constexpr float minT = 0.01f, minF = 0.02f;
                if (dragEdges & kLeft)   owner.setLens (l, params::LnT0, juce::jmin (t, start[params::LnT1] - minT));
                if (dragEdges & kRight)  owner.setLens (l, params::LnT1, juce::jmax (t, start[params::LnT0] + minT));
                if (dragEdges & kBottom) owner.setLens (l, params::LnF0, juce::jmin (f, start[params::LnF1] - minF));
                if (dragEdges & kTop)    owner.setLens (l, params::LnF1, juce::jmax (f, start[params::LnF0] + minF));
                break;
            }
            case Drag::None:
                break;
        }
        if (drag == Drag::Move || drag == Drag::Resize)
            repaint();
    }

    void mouseUp (const juce::MouseEvent& e) override
    {
        if (drag == Drag::Position)
            if (auto* prm = owner.processor.state().getParameter (params::keyId (owner.slot, "index")))
                prm->endChangeGesture();
        if (drag == Drag::Create)
        {
            const auto box = juce::Rectangle<float> (downPos, e.position).getIntersection (plot());
            if (box.getWidth() > 6.0f && box.getHeight() > 6.0f)
            {
                const int l = owner.addLens (owner.brush, tOf (box.getX()), tOf (box.getRight()), fOf (box.getBottom()), fOf (box.getY()));
                owner.selectLens (l);
            }
            else
                owner.selectLens (-1);
        }
        drag = Drag::None;
        repaint();
    }

    void mouseDoubleClick (const juce::MouseEvent& e) override
    {
        if (owner.painting)
            return;
        int edges = 0;
        if (const int hit = hitLens (e.position, edges); hit >= 0)
            owner.removeLens (hit);
    }

    void mouseExit (const juce::MouseEvent&) override
    {
        hovering = false;
        repaint();
    }

    void mouseMove (const juce::MouseEvent& e) override
    {
        hovering = true;
        lastPos = e.position;
        if (owner.painting)
        {
            setMouseCursor (ruler().contains (e.position) ? juce::MouseCursor::PointingHandCursor : juce::MouseCursor::NoCursor);
            repaint();
            return;
        }
        int edges = 0;
        const int hit = hitLens (e.position, edges);
        if (ruler().contains (e.position))
            setMouseCursor (juce::MouseCursor::PointingHandCursor);
        else if (hit < 0)
            setMouseCursor (frames != nullptr ? juce::MouseCursor::CrosshairCursor : juce::MouseCursor::PointingHandCursor);
        else if ((edges & (kLeft | kRight)) && (edges & (kTop | kBottom)))
            setMouseCursor ((edges & kLeft) == (edges & kTop ? kLeft : 0) ? juce::MouseCursor::TopLeftCornerResizeCursor
                                                                          : juce::MouseCursor::TopRightCornerResizeCursor);
        else if (edges & (kLeft | kRight))
            setMouseCursor (juce::MouseCursor::LeftRightResizeCursor);
        else if (edges & (kTop | kBottom))
            setMouseCursor (juce::MouseCursor::UpDownResizeCursor);
        else
            setMouseCursor (juce::MouseCursor::DraggingHandCursor);
    }

    void mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& w) override
    {
        if (owner.painting)
        {
            owner.brushSize = juce::jlimit (3.0f, 120.0f, owner.brushSize * (1.0f + w.deltaY));
            owner.refreshInspector();
            repaint();
            return;
        }
        int edges = 0;
        const int hit = hitLens (e.position, edges);
        if (hit < 0)
            return;
        const int field = e.mods.isShiftDown() ? params::LnParam : params::LnAmount;
        const float range = field == params::LnParam ? 2.0f : 1.0f;
        owner.setLens (hit, field, owner.lens (hit, field) + w.deltaY * range * 0.06f);
        owner.selectLens (hit);
    }

private:
    enum class Drag { None, Create, Move, Resize, Position, Paint };

    // Paints (or erases) along a drag segment with the owner's brush
    void stroke (juce::Point<float> from, juce::Point<float> to, bool alt)
    {
        auto* paint = owner.processor.spectralPaint (owner.slot, true);
        const bool erase = owner.erasing != alt;
        const auto p = plot();
        const float r = owner.brushSize;
        const float rt = r / p.getWidth(), ry = r / p.getHeight();
        const float strength = owner.brushStrength, hard = owner.brushHardness;
        const int type = owner.brush;
        const float len = from.getDistanceFrom (to);
        const int steps = juce::jmax (1, (int) std::ceil (len / juce::jmax (1.5f, r * 0.3f)));
        for (int i = (len > 0.0f ? 1 : 0); i <= steps; ++i)
        {
            const auto pt = from + (to - from) * ((float) i / (float) steps);
            const float t = tOf (pt.x), y = fOf (pt.y);
            switch (owner.brushShape)
            {
                case 1:   // Spray: speckles inside the circle
                    for (int k = 0; k < 6; ++k)
                    {
                        const float a = rnd.nextFloat() * juce::MathConstants<float>::twoPi, d = std::sqrt (rnd.nextFloat());
                        paint->dab (type, t + std::cos (a) * d * rt, y + std::sin (a) * d * ry, rt * 0.16f, ry * 0.16f,
                                    strength * (0.5f + 0.5f * rnd.nextFloat()), hard, erase);
                    }
                    break;
                case 2:   // Harmonics: the stroke and its overtones, softer as they go up
                {
                    const float hz = spectralYToHz (y);
                    for (int n = 1; n <= 24 && hz * (float) n < kSpectralMaxHz; ++n)
                        paint->dab (type, t, spectralHzToY (hz * (float) n), rt, ry * 0.45f, strength / std::sqrt ((float) n), hard, erase);
                    break;
                }
                case 3:   // Band: the whole length at this height
                    paint->dab (type, 0.5f, y, 50.0f, ry, strength, hard, erase);
                    break;
                default:
                    paint->dab (type, t, y, rt, ry, strength, hard, erase);
                    break;
            }
        }
        ++owner.paintVersion;
        repaint();
    }
    static constexpr int kLeft = 1, kRight = 2, kTop = 4, kBottom = 8;

    // The topmost lens under `pt` (the selected one first), and which of its edges are within reach
    int hitLens (juce::Point<float> pt, int& edges) const
    {
        constexpr float reach = 6.0f;
        auto test = [&] (int l)
        {
            if (l < 0 || ! active (l))
                return false;
            const auto box = lensBox (l);
            if (! box.expanded (reach).contains (pt))
                return false;
            edges = 0;
            if (std::abs (pt.x - box.getX()) <= reach) edges |= kLeft;
            else if (std::abs (pt.x - box.getRight()) <= reach) edges |= kRight;
            if (std::abs (pt.y - box.getY()) <= reach) edges |= kTop;
            else if (std::abs (pt.y - box.getBottom()) <= reach) edges |= kBottom;
            return true;
        };
        if (test (owner.selected))
            return owner.selected;
        for (int l = kNumSpectralLenses - 1; l >= 0; --l)
            if (test (l))
                return l;
        return -1;
    }

    void lensMenu (int l)
    {
        juce::PopupMenu types;
        const int current = juce::roundToInt (owner.lens (l, params::LnType));
        for (int t = 1; t < params::lensTypes.size(); ++t)
            types.addItem (100 + t, params::lensTypes[t], true, t == current);
        juce::PopupMenu menu;
        menu.addSectionHeader ("Lens " + juce::String (l + 1));
        menu.addSubMenu ("Type", types);
        menu.addItem (1, "Duplicate", owner.freeLens() >= 0);
        menu.addItem (2, "Full height");
        menu.addItem (3, "Full length");
        menu.addItem (4, owner.lens (l, params::LnDrift) > 0.0f ? "Stop drifting" : "Drift");
        menu.addSeparator();
        menu.addItem (5, "Delete");
        juce::Component::SafePointer<Canvas> safe (this);
        menu.showMenuAsync (juce::PopupMenu::Options().withMousePosition(), [safe, l] (int r)
        {
            if (safe == nullptr || r == 0)
                return;
            auto& o = safe->owner;
            if (r > 100)
                o.setLens (l, params::LnType, (float) (r - 100));
            else if (r == 1)
                o.duplicateLens (l);
            else if (r == 2)
            {
                o.setLens (l, params::LnF0, 0.0f);
                o.setLens (l, params::LnF1, 1.0f);
            }
            else if (r == 3)
            {
                o.setLens (l, params::LnT0, 0.0f);
                o.setLens (l, params::LnT1, 1.0f);
            }
            else if (r == 4)
                o.setLens (l, params::LnDrift, o.lens (l, params::LnDrift) > 0.0f ? 0.0f : 0.5f);
            else if (r == 5)
                o.removeLens (l);
            o.refreshInspector();
            safe->repaint();
        });
    }

    SpectralEditorPanel& owner;
    std::shared_ptr<const SpectralFrames> frames;
    juce::Image image;
    Drag drag = Drag::None;
    int dragEdges = 0;
    juce::Point<float> downPos, lastPos, prevPos;
    std::array<float, params::kNumLensFields> start {};
    std::array<juce::Image, kNumLensTypes> paintImages;
    std::uint32_t paintShown = 0;
    bool hovering = false;
    juce::Random rnd;
};

//==============================================================================
SpectralEditorPanel::SpectralEditorPanel (ModerProcessor& p, int slotKey)
    : processor (p), slot (slotKey), accent (ui::slotAccent (slotKey))
{
    setWantsKeyboardFocus (true);
    canvas = std::make_unique<Canvas> (*this);
    addAndMakeVisible (*canvas);

    // Brushes: the lens types (also retypes the selected lens)
    {
        juce::StringArray names;
        std::vector<juce::Colour> colours;
        for (int t = 1; t < params::lensTypes.size(); ++t)
        {
            names.add (params::lensTypes[t]);
            colours.push_back (lensColour (t));
        }
        brushes = std::make_unique<Chips> (names, colours);
        brushes->setTooltip ("Lens type: what a new lens does (drag on the spectrogram to draw one). With a lens selected, changes it");
        brushes->selected = brush - 1;
        brushes->onSelect = [this] (int i)
        {
            brush = i + 1;
            if (painting)
            {
                refreshInspector();
                canvas->repaint();
                return;
            }
            if (selected >= 0)
            {
                setLens (selected, params::LnType, (float) brush);
                setLens (selected, params::LnParam, defaultParam (brush));
                refreshInspector();
            }
            canvas->repaint();
        };
        addAndMakeVisible (*brushes);
    }

    toolPick = std::make_unique<Chips> (juce::StringArray { "LENS", "PAINT" }, std::vector<juce::Colour> {});
    toolPick->setTooltip ("LENS: draw rectangles that move and drift. PAINT: brush the effect straight onto the spectrum (B toggles)");
    toolPick->onSelect = [this] (int i) { setTool (i == 1); };
    addAndMakeVisible (*toolPick);
    shapePick = std::make_unique<Chips> (juce::StringArray { "Round", "Spray", "Harmonics", "Band" }, std::vector<juce::Colour> {});
    shapePick->setTooltip ("Round: a soft circle. Spray: speckles. Harmonics: the stroke plus its overtones. Band: the whole length at that height");
    shapePick->onSelect = [this] (int i) { brushShape = i; canvas->repaint(); };
    addChildComponent (*shapePick);
    erasePick = std::make_unique<Chips> (juce::StringArray { "Paint", "Erase" }, std::vector<juce::Colour> {});
    erasePick->setTooltip ("Erase rubs out the selected type's paint (or hold alt while painting)");
    erasePick->onSelect = [this] (int i) { erasing = i == 1; canvas->repaint(); };
    addChildComponent (*erasePick);
    {
        struct P { const char* name; float lo, hi, def; float* value; std::function<juce::String (float)> fmt; const char* tip; };
        const std::vector<P> ps = {
            { "Size", 3.0f, 120.0f, 22.0f, &brushSize, [] (float v) { return juce::String (juce::roundToInt (v)) + " px"; }, "Brush radius (wheel over the spectrum, [ and ])" },
            { "Hardness", 0.0f, 1.0f, 0.4f, &brushHardness, percent, "0: airbrush, 100 %: a solid edge" },
            { "Strength", 0.05f, 1.0f, 1.0f, &brushStrength, percent, "How strongly the effect acts where you paint (painting again only raises it)" },
        };
        for (const auto& pd : ps)
        {
            auto d = std::make_unique<Dial> (pd.name, pd.lo, pd.hi, pd.def, accent, pd.fmt);
            d->setTooltip (pd.tip);
            float* target = pd.value;
            d->onChange = [this, target] (float v) { *target = v; canvas->repaint(); };
            d->setValue (*pd.value);
            addChildComponent (*d);
            paintDials.push_back (std::move (d));
        }
        auto d = std::make_unique<Dial> ("Param", -1.0f, 1.0f, 0.0f, accent, [] (float v) { return juce::String (v, 2); });
        d->setTooltip ("The painted type's Param (one per type, for all of its paint)");
        d->onChange = [this] (float v) { processor.setSpectralValue (slot, params::SpPaintParam + brush, v); refreshInspector(); };
        addChildComponent (*d);
        paintDials.push_back (std::move (d));
    }
    for (auto* b : { &clearPaintType, &clearPaintAll })
        addChildComponent (*b);
    clearPaintType.onClick = [this]
    {
        if (auto* paint = processor.spectralPaint (slot, false))
            paint->clear (brush);
        ++paintVersion;
        canvas->repaint();
    };
    clearPaintAll.onClick = [this]
    {
        if (auto* paint = processor.spectralPaint (slot, false))
            paint->clear (-1);
        ++paintVersion;
        canvas->repaint();
    };

    playMode = std::make_unique<Chips> (params::spectralPlayModes, std::vector<juce::Colour> {});
    playMode->setTooltip ("Loop: from Position over Loop. Once: plays through, then silence. Ping-Pong: back and forth. Freeze: holds Position (modulate it to scrub)");
    playMode->onSelect = [this] (int i) { processor.setSpectralValue (slot, params::SpPlay, (float) i); refreshGlobals(); canvas->repaint(); };
    addAndMakeVisible (*playMode);

    macroPick = std::make_unique<Chips> (juce::StringArray { "-", "M1", "M2", "M3", "M4" }, std::vector<juce::Colour> {});
    macroPick->setTooltip ("Scale the lens's amount by a macro (0..200 %, 50 % = as set). Macros are mod destinations");
    macroPick->onSelect = [this] (int i) { if (selected >= 0) setLens (selected, params::LnMacro, (float) i); canvas->repaint(); };
    addChildComponent (*macroPick);

    // Scan globals (params::SpectralField order from Speed on)
    struct G { int field; const char* name; std::function<juce::String (float)> fmt; const char* tip; bool whole; };
    const std::vector<G> gs = {
        { params::SpSpeed, "Speed", [] (float v) { return juce::String (v, 2) + "x"; }, "Scan speed: 1 = the sample's own pace, negative plays backwards", false },
        { params::SpLoop, "Loop", percent, "Loop length from Position (Loop / Ping-Pong)", false },
        { params::SpLoopFade, "X-Fade", percent, "Loop crossfade (Loop mode): the last part of the loop fades into the audio before Position, so the wrap has no seam", false },
        { params::SpJitter, "Jitter", percent, "Random jumps of the scan head every hop: grains", false },
        { params::SpDiffuse, "Diffuse", percent, "Random phase: 0 keeps tones coherent, 100 % washes them into a cloud", false },
        { params::SpContrast, "Contrast", signedPercent, "Negative flattens into noise, positive keeps only the strongest partials", false },
        { params::SpTilt, "Tilt", signedPercent, "Dark .. bright, 6 dB per octave at the ends", false },
        { params::SpStereo, "Stereo", percent, "Decorrelates left and right (more with Diffuse)", false },
        { params::SpKeyTrack, "Key Trk", percent, "How much the pitch follows the keyboard (0: every key plays the sample's pitch)", false },
        { params::SpRoot, "Root", [] (float v) { return noteName (juce::roundToInt (v)); }, "The note the sample plays at its own pitch (single samples; .sfz zones use their roots)", true },
    };
    for (const auto& gd : gs)
    {
        const auto& f = params::spectralFields[gd.field];
        auto d = std::make_unique<Dial> (gd.name, f.min, f.max, f.def, accent, gd.fmt, gd.whole);
        d->setTooltip (gd.tip);
        const int field = gd.field;
        d->onChange = [this, field] (float v) { processor.setSpectralValue (slot, field, v); canvas->repaint(); };
        d->getProperties().set ("field", field);
        addAndMakeVisible (*d);
        globals.push_back (std::move (d));
    }

    // The selected lens
    struct L { int field; const char* name; std::function<juce::String (float)> fmt; const char* tip; };
    const std::vector<L> ls = {
        { params::LnAmount, "Amount", percent, "How strongly the lens acts (wheel over the lens)" },
        { params::LnParam, "Param", [] (float v) { return juce::String (v, 2); }, "What it means depends on the type (shift+wheel over the lens)" },
        { params::LnFeather, "Feather", percent, "Soft edges" },
        { params::LnDrift, "Drift", percent, "The lens wanders on its own, a different path for each lens" },
        { params::LnRate, "Rate", [] (float v) { return juce::String (v, 2) + " Hz"; }, "How fast it drifts" },
    };
    for (const auto& ld : ls)
    {
        const auto& f = params::lensFields[ld.field];
        auto d = std::make_unique<Dial> (ld.name, f.min, f.max, f.def, accent, ld.fmt);
        d->setTooltip (ld.tip);
        const int field = ld.field;
        d->onChange = [this, field] (float v)
        {
            if (selected >= 0)
                setLens (selected, field, v);
            refreshInspector();
            canvas->repaint();
        };
        addChildComponent (*d);
        lensDials.push_back (std::move (d));
    }

    position = std::make_unique<Knob> (processor.state(), params::keyId (slot, "index"), "Position", accent);
    position->slider.setTooltip ("Where the scan starts (Freeze: where it holds). A mod destination: an LFO here scrubs through the sound");
    addAndMakeVisible (*position);
    for (int m = 0; m < kNumSpectralMacros; ++m)
    {
        macros[(size_t) m] = std::make_unique<Knob> (processor.state(), params::warpAmountId (slot, m), "M" + juce::String (m + 1), lensColour (m + 5));
        macros[(size_t) m]->slider.setTooltip ("Macro " + juce::String (m + 1) + ": scales the lenses assigned to it. Right-click to modulate");
        addAndMakeVisible (*macros[(size_t) m]);
    }

    for (auto* b : { &loadButton, &surpriseButton, &clearButton, &deleteButton, &regionButton })
        addAndMakeVisible (*b);
    deleteButton.setVisible (false);
    regionButton.setVisible (false);
    loadButton.setTooltip ("Load a sample or an .sfz multisample (or drop one on the editor)");
    surpriseButton.setTooltip ("Roll a new lens constellation and scan settings");
    surpriseButton.setColour (juce::TextButton::buttonColourId, accent);
    surpriseButton.setColour (juce::TextButton::textColourOffId, juce::Colours::white);
    surpriseButton.setColour (juce::TextButton::textColourOnId, juce::Colours::white);
    loadButton.onClick = [this] { loadMenu(); };
    surpriseButton.onClick = [this] { surprise(); };
    clearButton.onClick = [this]
    {
        for (int l = 0; l < kNumSpectralLenses; ++l)
            removeLens (l);
    };
    deleteButton.onClick = [this] { if (selected >= 0) removeLens (selected); };
    regionButton.onClick = [this]
    {
        if (source == nullptr)
            return;
        juce::PopupMenu menu;
        for (int r = 0; r < (int) source->regions.size(); ++r)
        {
            const auto& reg = source->regions[(size_t) r];
            juce::String name = noteName (reg.keyCenter) + "  " + noteName (reg.loKey) + ".." + noteName (reg.hiKey);
            if (reg.frames >= 0)
                name << "  " << juce::String (source->frames[(size_t) reg.frames]->name);
            menu.addItem (r + 1, name, true, r == viewRegion);
        }
        juce::Component::SafePointer<SpectralEditorPanel> safe (this);
        menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&regionButton), [safe] (int r)
        {
            if (safe != nullptr && r > 0)
            {
                safe->viewRegion = r - 1;
                safe->source = nullptr; // re-picked by the timer
                safe->timerCallback();
            }
        });
    };
    addAndMakeVisible (closeButton);
    closeButton.onClick = [this] { close(); };

    refreshGlobals();
    refreshInspector();
    timerCallback();
    startTimerHz (30);
}

SpectralEditorPanel::~SpectralEditorPanel() { stopTimer(); }

void SpectralEditorPanel::opened() { grabKeyboardFocus(); }

float SpectralEditorPanel::lens (int l, int field) const { return processor.lensValue (slot, l, field); }
void SpectralEditorPanel::setLens (int l, int field, float v) { processor.setLensValue (slot, l, field, v); }

int SpectralEditorPanel::freeLens() const
{
    for (int l = 0; l < kNumSpectralLenses; ++l)
        if (juce::roundToInt (lens (l, params::LnType)) == 0)
            return l;
    return -1;
}

int SpectralEditorPanel::addLens (int type, float t0, float t1, float f0, float f1)
{
    const int l = freeLens();
    if (l < 0)
    {
        recipe = "All " + juce::String (kNumSpectralLenses) + " lenses are in use: delete one first";
        recipeShown = juce::Time::getMillisecondCounterHiRes();
        repaint();
        return -1;
    }
    for (int f = 0; f < params::kNumLensFields; ++f)
        setLens (l, f, params::lensFields[f].def);
    setLens (l, params::LnType, (float) type);
    setLens (l, params::LnT0, juce::jmin (t0, t1));
    setLens (l, params::LnT1, juce::jmax (t0, t1));
    setLens (l, params::LnF0, juce::jmin (f0, f1));
    setLens (l, params::LnF1, juce::jmax (f0, f1));
    setLens (l, params::LnParam, defaultParam (type));
    return l;
}

void SpectralEditorPanel::removeLens (int l)
{
    for (int f = 0; f < params::kNumLensFields; ++f)
        setLens (l, f, params::lensFields[f].def);
    if (selected == l)
        selectLens (-1);
    canvas->repaint();
}

void SpectralEditorPanel::duplicateLens (int l)
{
    const int to = freeLens();
    if (to < 0)
        return;
    for (int f = 0; f < params::kNumLensFields; ++f)
        setLens (to, f, lens (l, f));
    const float w = lens (l, params::LnT1) - lens (l, params::LnT0);
    const float shift = lens (l, params::LnT1) + w <= 1.0f ? w : -juce::jmin (w, lens (l, params::LnT0));
    setLens (to, params::LnT0, lens (l, params::LnT0) + shift);
    setLens (to, params::LnT1, lens (l, params::LnT1) + shift);
    selectLens (to);
}

void SpectralEditorPanel::selectLens (int l)
{
    selected = l;
    if (l >= 0)
    {
        brush = juce::jmax (1, juce::roundToInt (lens (l, params::LnType)));
        brushes->setSelected (brush - 1);
    }
    refreshInspector();
    canvas->repaint();
    repaint();
}

void SpectralEditorPanel::setTool (bool paint)
{
    painting = paint;
    toolPick->setSelected (paint ? 1 : 0);
    if (paint)
        selected = -1;
    refreshInspector();
    canvas->repaint();
    repaint();
}

void SpectralEditorPanel::refreshInspector()
{
    for (auto& d : paintDials)
        d->setVisible (painting);
    for (juce::Component* c : { (juce::Component*) shapePick.get(), (juce::Component*) erasePick.get(), (juce::Component*) &clearPaintType, (juce::Component*) &clearPaintAll })
        c->setVisible (painting);
    if (painting)
    {
        for (auto& d : lensDials)
            d->setVisible (false);
        macroPick->setVisible (false);
        deleteButton.setVisible (false);
        paintDials[0]->setValue (brushSize);
        auto& pd = *paintDials[3];
        const auto pname = params::lensParamNames[brush];
        pd.setLabel (pname.isNotEmpty() ? pname : juce::String ("Param"));
        pd.setEnabled (pname.isNotEmpty());
        pd.setValue (processor.spectralValue (slot, params::SpPaintParam + brush));
        shapePick->setSelected (brushShape);
        erasePick->setSelected (erasing ? 1 : 0);
        clearPaintType.setButtonText ("CLEAR " + params::lensTypes[brush].toUpperCase() + " PAINT");
        repaint (inspectorPanel);
        return;
    }
    const bool on = selected >= 0 && juce::roundToInt (lens (selected, params::LnType)) != 0;
    if (selected >= 0 && ! on)
        selected = -1;
    for (auto& d : lensDials)
        d->setVisible (on);
    macroPick->setVisible (on);
    deleteButton.setVisible (on);
    if (! on)
    {
        repaint (inspectorPanel);
        return;
    }
    const int type = juce::roundToInt (lens (selected, params::LnType));
    const int fields[] = { params::LnAmount, params::LnParam, params::LnFeather, params::LnDrift, params::LnRate };
    for (size_t i = 0; i < lensDials.size(); ++i)
        lensDials[i]->setValue (lens (selected, fields[i]));
    auto& paramDial = *lensDials[1];
    const auto pname = params::lensParamNames[type];
    paramDial.setLabel (pname.isNotEmpty() ? pname : juce::String ("Param"));
    paramDial.setEnabled (pname.isNotEmpty());
    lensDials[4]->setEnabled (lens (selected, params::LnDrift) > 0.0f);
    macroPick->setSelected (juce::roundToInt (lens (selected, params::LnMacro)));
    repaint (inspectorPanel);
}

void SpectralEditorPanel::refreshGlobals()
{
    for (auto& d : globals)
    {
        const int field = d->getProperties()["field"];
        d->setValue (processor.spectralValue (slot, field));
        if (field == params::SpRoot)
            d->setEnabled (source == nullptr || source->single);
        if (field == params::SpSpeed || field == params::SpLoop || field == params::SpLoopFade)
        {
            const int play = juce::roundToInt (processor.spectralValue (slot, params::SpPlay));
            d->setEnabled (field == params::SpLoopFade ? play == (int) SpectralPlay::Loop
                                                       : play != (int) SpectralPlay::Freeze && (field != params::SpLoop || play != (int) SpectralPlay::Once));
        }
    }
    playMode->setSelected (juce::roundToInt (processor.spectralValue (slot, params::SpPlay)));
}

void SpectralEditorPanel::timerCallback()
{
    if (juce::roundToInt (processor.state().getRawParameterValue (params::keyId (slot, "type"))->load()) != params::TypeSpectral)
    {
        close();   // switched to another type from under the editor
        return;
    }
    auto now = processor.slotSpectralForDisplay (slot);
    if (now != source)
    {
        source = std::move (now);
        if (source == nullptr || viewRegion >= (int) source->regions.size())
            viewRegion = 0;
        std::shared_ptr<const SpectralFrames> f;
        if (source != nullptr && ! source->regions.empty())
        {
            // Show the zone that's playing, else the chosen one
            const auto& reg = source->regions[(size_t) viewRegion];
            if (reg.frames >= 0)
                f = source->frames[(size_t) reg.frames];
        }
        canvas->setFrames (f);
        regionButton.setVisible (source != nullptr && ! source->single && source->regions.size() > 1);
        if (regionButton.isVisible())
            regionButton.setButtonText ("ZONE " + noteName (source->regions[(size_t) viewRegion].keyCenter) + "  v");
        refreshGlobals();
        repaint();
    }
    if (source != nullptr && ! source->single)
    {
        // Follow the zone the last note played
        for (int r = 0; r < (int) source->regions.size(); ++r)
            if (r != viewRegion && ! processor.playheads (slot).heads (r).empty())
            {
                viewRegion = r;
                source = nullptr;
                break;
            }
    }
    if (recipe.isNotEmpty() && juce::Time::getMillisecondCounterHiRes() - recipeShown > 4000.0)
    {
        recipe.clear();
        repaint (headerArea);
    }
    canvas->repaint();
}

void SpectralEditorPanel::loadMenu()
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
    menu.addItem (kClear, "Clear", processor.slotSource (slot, ModerProcessor::SourceKind::Spectral) != juce::File {});
    juce::Component::SafePointer<SpectralEditorPanel> safe (this);
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&loadButton), [safe, targets] (int r)
    {
        if (safe == nullptr || r == 0)
            return;
        if (r == kBrowse)
            safe->browse();
        else if (r == kClear)
            safe->processor.setSlotSource (safe->slot, ModerProcessor::SourceKind::Spectral, {});
        else if (r > 0 && r <= (int) targets->size())
            safe->processor.setSlotSource (safe->slot, ModerProcessor::SourceKind::Spectral, (*targets)[(size_t) r - 1]);
    });
}

void SpectralEditorPanel::browse()
{
    auto start = processor.slotSource (slot, ModerProcessor::SourceKind::Spectral);
    if (start == juce::File {})
    {
        start = juce::SharedResourcePointer<DxLibrary>()->sampleFolder();
        if (! start.isDirectory())
            start = ModerProcessor::presetRoot();
    }
    chooser = std::make_unique<juce::FileChooser> ("Choose a sample or a multisample", start, "*.wav;*.aif;*.aiff;*.flac;*.ogg;*.sfz");
    juce::Component::SafePointer<SpectralEditorPanel> safe (this);
    chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles, [safe] (const juce::FileChooser& fc)
    {
        if (safe != nullptr)
            if (const auto file = fc.getResult(); file != juce::File {})
                safe->processor.setSlotSource (safe->slot, ModerProcessor::SourceKind::Spectral, file);
    });
}

bool SpectralEditorPanel::isInterestedInFileDrag (const juce::StringArray& files)
{
    return files.size() == 1 && isSourceFile (juce::File (files[0]));
}

void SpectralEditorPanel::filesDropped (const juce::StringArray& files, int, int)
{
    if (isInterestedInFileDrag (files))
        processor.setSlotSource (slot, ModerProcessor::SourceKind::Spectral, juce::File (files[0]));
}

// Recipes: each a small, musical lens constellation with scan settings, randomised a little every roll
void SpectralEditorPanel::surprise()
{
    for (int l = 0; l < kNumSpectralLenses; ++l)
        for (int f = 0; f < params::kNumLensFields; ++f)
            setLens (l, f, params::lensFields[f].def);
    auto rnd = [this] (float lo, float hi) { return lo + (hi - lo) * random.nextFloat(); };
    auto y = [] (float hz) { return spectralHzToY (hz); };
    auto add = [this] (LensType t, float t0, float t1, float f0, float f1, float amount, float param, float drift = 0.0f, float rate = 0.15f)
    {
        const int l = addLens ((int) t, juce::jlimit (0.0f, 1.0f, t0), juce::jlimit (0.0f, 1.0f, t1), juce::jlimit (0.0f, 1.0f, f0), juce::jlimit (0.0f, 1.0f, f1));
        if (l < 0)
            return;
        setLens (l, params::LnAmount, amount);
        setLens (l, params::LnParam, param);
        setLens (l, params::LnDrift, drift);
        setLens (l, params::LnRate, rate);
    };
    auto set = [this] (int field, float v) { processor.setSpectralValue (slot, field, v); };
    auto play = [&] (SpectralPlay p, float speed, float loop) { set (params::SpPlay, (float) p); set (params::SpSpeed, speed); set (params::SpLoop, loop); };
    set (params::SpJitter, 0.0f);
    set (params::SpTilt, 0.0f);
    set (params::SpContrast, 0.0f);

    static const char* const names[] = { "Glass Choir", "Frozen Breath", "Tidal Comb", "Dust Halo", "Ghost Organ", "Shifted Rain", "Slow Bloom", "Crystal Lattice" };
    int pick = random.nextInt ((int) std::size (names));
    if (recipe == names[pick])
        pick = (pick + 1) % (int) std::size (names);
    const float a = rnd (0.0f, 0.4f);
    switch (pick)
    {
        case 0: // pitched, open, airy
            add (LensType::Harmonize, 0.0f, 1.0f, y (120.0f), y (9000.0f), rnd (0.75f, 1.0f), 0.66f);
            add (LensType::Smear, 0.0f, 1.0f, 0.0f, 1.0f, 0.8f, rnd (-0.2f, 0.5f));
            add (LensType::Scatter, 0.0f, 1.0f, y (5000.0f), 1.0f, 0.5f, 0.4f, 0.3f, 0.1f);
            play (SpectralPlay::Loop, rnd (0.15f, 0.4f), rnd (0.4f, 1.0f));
            set (params::SpDiffuse, 0.35f);
            set (params::SpContrast, 0.3f);
            break;
        case 1: // a held breath with glitter on top
            add (LensType::Freeze, a, a + rnd (0.3f, 0.6f), 0.0f, 1.0f, 1.0f, 0.0f);
            add (LensType::Scatter, 0.0f, 1.0f, y (4000.0f), 1.0f, 0.9f, 0.3f, 0.4f, 0.08f);
            add (LensType::Boost, 0.0f, 1.0f, y (2500.0f), y (8000.0f), 0.4f, 0.0f, 0.5f, 0.05f);
            play (SpectralPlay::Loop, rnd (0.3f, 0.7f), 1.0f);
            set (params::SpDiffuse, 0.6f);
            break;
        case 2: // a comb sweeping like a tide
            add (LensType::Comb, 0.0f, 1.0f, y (80.0f), y (12000.0f), 0.85f, rnd (-0.5f, 0.5f), 0.7f, rnd (0.04f, 0.1f));
            add (LensType::Smear, 0.0f, 1.0f, 0.0f, 1.0f, 0.6f, 0.1f);
            play (SpectralPlay::PingPong, rnd (0.2f, 0.5f), rnd (0.3f, 0.8f));
            set (params::SpDiffuse, 0.25f);
            break;
        case 3: // one narrow band, wandering, in a cloud
        {
            const float c = rnd (0.35f, 0.7f);
            add (LensType::Keep, 0.0f, 1.0f, c - 0.09f, c + 0.09f, 0.95f, 0.0f, 0.6f, 0.06f);
            add (LensType::Boost, 0.0f, 1.0f, c - 0.05f, c + 0.05f, 0.7f, 0.0f);
            add (LensType::Scatter, 0.0f, 1.0f, 0.0f, 1.0f, 0.6f, 0.2f);
            play (SpectralPlay::Freeze, 0.0f, 1.0f);
            set (params::SpDiffuse, 0.85f);
            set (params::SpJitter, 0.25f);
            break;
        }
        case 4: // hollow, odd harmonics, clean
            add (LensType::Harmonize, 0.0f, 1.0f, 0.0f, 1.0f, 1.0f, -0.7f);
            add (LensType::Cut, 0.0f, 1.0f, 0.0f, y (70.0f), 1.0f, 0.0f);
            play (SpectralPlay::Loop, rnd (0.08f, 0.2f), 1.0f);
            set (params::SpDiffuse, 0.05f);
            set (params::SpContrast, 0.6f);
            break;
        case 5: // octaves pulled apart, raining down
            add (LensType::Shift, 0.0f, 1.0f, y (1500.0f), 1.0f, 1.0f, 0.5f, 0.3f, 0.1f);
            add (LensType::Shift, 0.0f, 1.0f, 0.0f, y (400.0f), 1.0f, -0.5f);
            add (LensType::Scatter, 0.0f, 1.0f, y (1500.0f), 1.0f, 0.7f, 0.5f);
            play (SpectralPlay::Loop, rnd (0.5f, 1.0f), rnd (0.2f, 0.6f));
            set (params::SpJitter, 0.3f);
            set (params::SpDiffuse, 0.3f);
            break;
        case 6: // everything blooms slowly, a warm band breathing
            add (LensType::Smear, 0.0f, 1.0f, 0.0f, 1.0f, 1.0f, 0.9f);
            add (LensType::Boost, 0.0f, 1.0f, y (300.0f), y (1500.0f), 0.6f, 0.0f, 0.5f, 0.07f);
            play (SpectralPlay::Loop, 0.1f, 1.0f);
            set (params::SpDiffuse, 0.5f);
            set (params::SpTilt, -0.3f);
            break;
        default: // crystalline: only the strongest partials, on a harmonic grid
            add (LensType::Harmonize, 0.0f, 1.0f, 0.0f, 1.0f, 1.0f, 0.0f);
            add (LensType::Comb, 0.0f, 1.0f, y (500.0f), 1.0f, 0.5f, 1.0f, 0.4f, 0.12f);
            play (SpectralPlay::PingPong, rnd (0.2f, 0.4f), rnd (0.2f, 0.5f));
            set (params::SpContrast, 0.8f);
            set (params::SpStereo, 1.0f);
            set (params::SpDiffuse, 0.1f);
            break;
    }
    recipe = names[pick];
    recipeShown = juce::Time::getMillisecondCounterHiRes();
    selectLens (-1);
    refreshGlobals();
    repaint();
}

bool SpectralEditorPanel::keyPressed (const juce::KeyPress& key)
{
    if (key == juce::KeyPress::escapeKey)
    {
        if (selected >= 0)
            selectLens (-1);
        else
            close();
        return true;
    }
    if ((key == juce::KeyPress::deleteKey || key == juce::KeyPress::backspaceKey) && selected >= 0)
    {
        removeLens (selected);
        return true;
    }
    if (key.getModifiers().isCommandDown() && key.getKeyCode() == 'D' && selected >= 0)
    {
        duplicateLens (selected);
        return true;
    }
    const auto c = key.getTextCharacter();
    if ((c == 'b' || c == 'B') && ! key.getModifiers().isCommandDown())
    {
        setTool (! painting);
        return true;
    }
    if ((c == '[' || c == ']') && painting)
    {
        brushSize = juce::jlimit (3.0f, 120.0f, brushSize * (c == ']' ? 1.25f : 0.8f));
        refreshInspector();
        canvas->repaint();
        return true;
    }
    if (c >= '1' && c <= '9' && ! key.getModifiers().isCommandDown())
    {
        brush = (int) (c - '0');
        brushes->setSelected (brush - 1);
        refreshInspector();
        return true;
    }
    return false;
}

void SpectralEditorPanel::paint (juce::Graphics& g)
{
    ModerLookAndFeel::drawCard (g, getLocalBounds().toFloat());
    auto top = headerArea;
    g.setColour (ink());
    g.setFont (theme::font (20.0f, true));
    g.drawText ("Spectral", top.removeFromLeft (100), juce::Justification::centredLeft);
    g.setColour (muted());
    g.setFont (theme::font (13.0f));
    juce::String what;
    const auto status = processor.slotStatus (slot, ModerProcessor::SourceKind::Spectral);
    if (status.loading)
        what = "Analysing...";
    else if (! status.error.empty())
        what = juce::String (status.error);
    else if (source != nullptr)
    {
        what = juce::String (source->name);
        if (! source->frames.empty())
            what << "   " << juce::String (source->frames.front()->seconds(), 2) << " s";
        if (! source->single)
            what << ", " << (int) source->regions.size() << " zones";
    }
    else
        what = "No source";
    g.drawText (what, top.withTrimmedRight (420), juce::Justification::centredLeft);
    if (recipe.isNotEmpty())
    {
        g.setColour (accent);
        g.setFont (theme::font (13.0f, true));
        g.drawText (recipe, top.withTrimmedRight (330).removeFromRight (300), juce::Justification::centredRight);
    }

    drawPanel (g, canvasPanel, accent, "01", "SPECTRUM");
    drawPanel (g, inspectorPanel, accent, "02", painting ? juce::String ("BRUSH") : selected >= 0 ? "LENS " + juce::String (selected + 1) : juce::String ("LENS"));
    drawPanel (g, scanPanel, accent, "03", "SCAN");
    drawPanel (g, macroPanel, accent, "04", "MACROS");

    // Inspector text: the type and what it does / how to start
    auto ins = inspectorPanel.reduced (16, 0).withTrimmedTop (40);
    if (painting)
    {
        auto head = ins.removeFromTop (24);
        g.setColour (lensColour (brush));
        g.fillEllipse (head.removeFromLeft (12).toFloat().withSizeKeepingCentre (10.0f, 10.0f));
        head.removeFromLeft (8);
        g.setColour (ink());
        g.setFont (theme::font (15.0f, true));
        g.drawText ("Paint " + params::lensTypes[brush], head, juce::Justification::centredLeft);
        g.setColour (muted());
        g.setFont (theme::font (11.0f));
        g.drawText (paramText (brush, processor.spectralValue (slot, params::SpPaintParam + brush)), head, juce::Justification::centredRight);
        g.setColour (theme::text);
        g.setFont (theme::font (11.5f));
        const juce::String help = brush == (int) LensType::Freeze ? "Freeze: each painted bin holds its level from just before the paint."
                                : brush == (int) LensType::Keep   ? "Keep: only what's painted plays."
                                : juce::String (kLensHelp[juce::jlimit (0, (int) std::size (kLensHelp) - 1, brush)]).upToFirstOccurrenceOf (".", true, false);
        g.drawFittedText (help + " Alt rubs out.", ins.removeFromTop (46), juce::Justification::topLeft, 3, 0.9f);
        g.setFont (theme::font (10.0f, true));
        g.setColour (muted());
        g.drawText ("BRUSH", shapePick->getBounds().translated (0, -16).withHeight (14), juce::Justification::centredLeft);
        g.drawText ("MODE", erasePick->getBounds().translated (0, -16).withHeight (14), juce::Justification::centredLeft);
    }
    else if (selected >= 0)
    {
        const int type = juce::roundToInt (lens (selected, params::LnType));
        auto head = ins.removeFromTop (24);
        g.setColour (lensColour (type));
        g.fillEllipse (head.removeFromLeft (12).toFloat().withSizeKeepingCentre (10.0f, 10.0f));
        head.removeFromLeft (8);
        g.setColour (ink());
        g.setFont (theme::font (15.0f, true));
        g.drawText (params::lensTypes[type], head, juce::Justification::centredLeft);
        g.setColour (muted());
        g.setFont (theme::font (11.0f));
        g.drawText (paramText (type, lens (selected, params::LnParam)), head, juce::Justification::centredRight);
        g.setColour (theme::text);
        g.setFont (theme::font (11.5f));
        g.drawFittedText (kLensHelp[juce::jlimit (0, (int) std::size (kLensHelp) - 1, type)], ins.removeFromTop (46), juce::Justification::topLeft, 3, 0.9f);
        g.setFont (theme::font (10.0f, true));
        g.setColour (muted());
        if (macroPick->isVisible())
            g.drawText ("MACRO", macroPick->getBounds().translated (0, -16).withHeight (14), juce::Justification::centredLeft);
    }
    else
    {
        g.setColour (theme::text);
        g.setFont (theme::font (12.0f));
        g.drawFittedText ("Pick a lens type above the spectrum, then drag across the picture to draw a lens: "
                          "what's under it changes as the scan passes.\n\n"
                          "Drag lenses to move them, their edges to resize, wheel to set the amount.\n\n"
                          "Stuck? Press SURPRISE.",
                          ins.reduced (0, 4), juce::Justification::topLeft, 12, 0.9f);
    }
}

void SpectralEditorPanel::resized()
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
        loadButton.setBounds (h.removeFromRight (80).withSizeKeepingCentre (80, 30));
        h.removeFromRight (8);
        regionButton.setBounds (h.removeFromRight (110).withSizeKeepingCentre (110, 30));
    }

    auto bottom = r.removeFromBottom (juce::jlimit (120, 150, r.getHeight() / 4));
    r.removeFromBottom (gap);
    inspectorPanel = r.removeFromRight (juce::jlimit (250, 300, r.getWidth() / 4));
    r.removeFromRight (gap);
    canvasPanel = r;

    {
        auto c = canvasPanel.reduced (16, 0).withTrimmedTop (40).withTrimmedBottom (14);
        auto chips = c.removeFromTop (26);
        toolPick->setBounds (chips.removeFromLeft (150));
        chips.removeFromLeft (12);
        clearButton.setBounds (chips.removeFromRight (110).reduced (0, 1));
        chips.removeFromRight (8);
        brushes->setBounds (chips);
        c.removeFromTop (8);
        canvas->setBounds (c);
    }
    {
        auto ins = inspectorPanel.reduced (16, 0).withTrimmedTop (40 + 24 + 50).withTrimmedBottom (14);
        deleteButton.setBounds (ins.removeFromBottom (28));
        ins.removeFromBottom (10);
        macroPick->setBounds (ins.removeFromBottom (24));
        ins.removeFromBottom (24);
        const int rowH = juce::jmin (84, ins.getHeight() / 2);
        auto row1 = ins.removeFromTop (rowH), row2 = ins.removeFromTop (rowH);
        const int w1 = row1.getWidth() / 3;
        for (int i = 0; i < 3; ++i)
            lensDials[(size_t) i]->setBounds (row1.removeFromLeft (w1).reduced (2));
        const int w2 = row2.getWidth() / 3;
        for (int i = 3; i < 5; ++i)
            lensDials[(size_t) i]->setBounds (row2.removeFromLeft (w2).reduced (2));
    }
    {
        auto ins = inspectorPanel.reduced (16, 0).withTrimmedTop (40 + 24 + 50 + 16).withTrimmedBottom (14);
        clearPaintAll.setBounds (ins.removeFromBottom (28));
        ins.removeFromBottom (8);
        clearPaintType.setBounds (ins.removeFromBottom (28));
        ins.removeFromBottom (12);
        shapePick->setBounds (ins.removeFromTop (24));
        ins.removeFromTop (22);
        erasePick->setBounds (ins.removeFromTop (24).removeFromLeft (ins.getWidth() * 2 / 3));
        ins.removeFromTop (8);
        const int rowH = juce::jmin (84, ins.getHeight() / 2);
        auto row1 = ins.removeFromTop (rowH), row2 = ins.removeFromTop (rowH);
        const int w = row1.getWidth() / 2;
        paintDials[0]->setBounds (row1.removeFromLeft (w).reduced (2));
        paintDials[1]->setBounds (row1.reduced (2));
        paintDials[2]->setBounds (row2.removeFromLeft (w).reduced (2));
        paintDials[3]->setBounds (row2.reduced (2));
    }

    macroPanel = bottom.removeFromRight (juce::jlimit (250, 300, bottom.getWidth() / 4));
    bottom.removeFromRight (gap);
    scanPanel = bottom;
    {
        auto s = scanPanel.reduced (16, 0).withTrimmedTop (38).withTrimmedBottom (10);
        auto chipsRow = juce::Rectangle<int> (scanPanel.getX() + 120, scanPanel.getY() + 9, juce::jmin (360, scanPanel.getWidth() - 140), 24);
        playMode->setBounds (chipsRow);
        position->setBounds (s.removeFromLeft (76));
        s.removeFromLeft (8);
        const int w = s.getWidth() / juce::jmax (1, (int) globals.size());
        for (auto& d : globals)
            d->setBounds (s.removeFromLeft (w).reduced (3, 0));
    }
    {
        auto m = macroPanel.reduced (12, 0).withTrimmedTop (38).withTrimmedBottom (10);
        const int w = m.getWidth() / kNumSpectralMacros;
        for (auto& k : macros)
            k->setBounds (m.removeFromLeft (w));
    }
}

void showSpectralEditor (juce::Component& from, ModerProcessor& processor, int slotKey)
{
    if (auto* host = from.findParentComponentOfClass<OverlayHost>())
        host->showView (std::make_unique<SpectralEditorPanel> (processor, slotKey));
}

} // namespace moder
