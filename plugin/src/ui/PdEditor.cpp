#include "PdEditor.h"

#include "../PdLibrary.h"
#include "ModerLookAndFeel.h"
#include "Theme.h"
#include "Widgets.h"

#include <cmath>
#include <tuple>

namespace moder
{

namespace
{
    juce::Colour ink()   { return theme::textStrong; }
    juce::Colour muted() { return theme::textMuted; }
    juce::Colour line()  { return theme::panelBorder; }
    const juce::Colour kDeep { 0xff0b0e16 };   // the wave views are dark in both themes, as the other editors' canvases

    void drawPanel (juce::Graphics& g, juce::Rectangle<int> r, juce::Colour accent, const char* number, const juce::String& heading,
                    const juce::String& hint = {})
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
        const float w = juce::GlyphArrangement::getStringWidth (theme::font (12.5f, true), heading) + 12.0f;
        g.drawText (heading, h.removeFromLeft ((int) w), juce::Justification::centredLeft);
        g.setColour (muted());
        g.setFont (theme::font (11.0f));
        g.drawText (hint, h, juce::Justification::centredLeft);
    }

    const char* const kEnvTips[3] = {
        "DCO: the pitch envelope, in semitones above the note (level 63 = two octaves up)",
        "DCW: how far the phase is warped. 0 = a sine, 99 = the full wave (saw, square ...; the resonant waves sweep up)",
        "DCA: the line's volume (0.5 dB per level step; 0 is silent)",
    };

    // Which lines sound in a line mode (1+1' sounds line 1 twice)
    bool lineSounds (int mode, int l) { return mode == kPdLine12 || (l == 0 ? mode != kPdLine2 : mode == kPdLine2); }

    juce::String voiceSummary (const PdSettings& s)
    {
        auto waveText = [] (const PdLine& l)
        {
            auto t = params::pdWaves[juce::jlimit (0, kNumPdWaves - 1, l.wave1)];
            if (l.wave2 >= 0)
                t << " / " << params::pdWaves[juce::jlimit (0, kNumPdWaves - 1, l.wave2)];
            return t;
        };
        const int mode = juce::jlimit (0, kNumPdLineModes - 1, s.lineMode);
        juce::String t = "Line " + params::pdLineModes[mode] + ": ";
        if (mode == kPdLine2)
            t << waveText (s.lines[1]);
        else if (mode == kPdLine12)
            t << waveText (s.lines[0]) << " + " << waveText (s.lines[1]);
        else
            t << waveText (s.lines[0]);
        if (mode >= kPdLine11 && (s.ring || s.noise))
            t << (s.ring ? ", ring" : "") << (s.noise ? ", noise" : "");
        return t;
    }
} // namespace

//==============================================================================
pdui::EnvLayout pdui::envelopeLayout (const PdEnvelope& e, juce::Rectangle<float> r, int maxLevel)
{
    EnvLayout out;
    out.end = juce::jlimit (0, kPdSteps - 1, e.end);
    out.sustain = e.sustain >= 0 && e.sustain <= out.end ? e.sustain : -1;
    std::array<float, kPdSteps> w {};
    float total = 0.0f, prev = 0.0f;
    constexpr float kHold = 0.6f;   // the sustain's stretch, in the same units
    for (int i = 0; i <= out.end; ++i)
    {
        const float target = e.level[(size_t) i];
        const double secs = std::abs (target - prev) / pd::segmentPerSecond (e.rate[(size_t) i]);
        w[(size_t) i] = juce::jmax (0.08f, (float) std::sqrt (secs));
        total += w[(size_t) i] + (i == out.sustain ? kHold : 0.0f);
        prev = target;
    }
    const float scale = r.getWidth() / juce::jmax (0.01f, total);
    auto yOf = [&] (float level) { return r.getBottom() - r.getHeight() * juce::jlimit (0.0f, 1.0f, level / (float) maxLevel); };
    float x = r.getX();
    out.origin = { x, yOf (0.0f) };
    out.path.startNewSubPath (out.origin);
    for (int i = 0; i <= out.end; ++i)
    {
        out.from[(size_t) i] = { x, i == 0 ? out.origin.y : out.point[(size_t) i - 1].y };
        x += w[(size_t) i] * scale;
        out.point[(size_t) i] = { x, yOf (e.level[(size_t) i]) };
        out.path.lineTo (out.point[(size_t) i]);
        if (i == out.sustain)
        {
            x += kHold * scale;
            out.holdEnd = { x, out.point[(size_t) i].y };
            out.path.lineTo (out.holdEnd);
        }
    }
    return out;
}

juce::Path pdui::envelopePath (const PdEnvelope& e, juce::Rectangle<float> r, int maxLevel, float* sustainX)
{
    auto l = envelopeLayout (e, r, maxLevel);
    if (sustainX != nullptr && l.sustain >= 0)
        *sustainX = l.point[(size_t) l.sustain].x;
    return l.path;
}

bool pdui::loadSysexFile (juce::Component& target, ModerProcessor& processor, int slot, const juce::File& file, std::function<void()> done)
{
    juce::MemoryBlock data;
    if (! file.loadFileAsData (data))
        return false;
    auto voices = pd::parseSysex (static_cast<const std::uint8_t*> (data.getData()), data.getSize());
    if (voices.empty())
        return false;
    const auto base = file.getFileNameWithoutExtension();
    auto nameOf = [base, n = voices.size()] (const pd::SysexVoice& v, size_t k)
    {
        if (! v.name.empty())
            return juce::String (v.name);
        return n == 1 ? base : base + " " + juce::String ((int) k + 1);
    };
    if (voices.size() == 1)
    {
        processor.loadPdVoice (slot, voices[0].settings, nameOf (voices[0], 0), true);
        if (done)
            done();
        return true;
    }
    juce::PopupMenu menu;
    menu.addSectionHeader (file.getFileName() + ": " + juce::String ((int) voices.size()) + " voices");
    for (size_t k = 0; k < voices.size(); ++k)
        menu.addItem ((int) k + 1, juce::String ((int) k + 1).paddedLeft ('0', 2) + "  " + nameOf (voices[k], k) + "   ("
                                       + voiceSummary (voices[k].settings) + ")");
    juce::Component::SafePointer<juce::Component> safe (&target);
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&target).withMaximumNumColumns (2),
                        [safe, &processor, slot, found = std::move (voices), nameOf, done] (int r)
                        {
                            if (r <= 0 || safe == nullptr)
                                return;
                            const auto k = (size_t) (r - 1);
                            processor.loadPdVoice (slot, found[k].settings, nameOf (found[k], k), true);
                            if (done)
                                done();
                        });
    return true;
}

void pdui::openLoad (juce::Component& target, ModerProcessor& processor, int slot, std::function<void()> done)
{
    if (juce::SharedResourcePointer<PdLibrary>()->hasFolder())
        showPdBrowser (target, processor, slot, std::move (done));
    else
        chooseSysex (target, processor, slot, std::move (done));
}

void pdui::chooseSysex (juce::Component& target, ModerProcessor& processor, int slot, std::function<void()> done)
{
    static std::unique_ptr<juce::FileChooser> chooser;   // (one at a time; kept alive while it is open)
    chooser = std::make_unique<juce::FileChooser> ("Load a phase distortion voice (sysex)", juce::File(), "*.syx;*.SYX;*.mid;*.bin");
    juce::Component::SafePointer<juce::Component> safe (&target);
    chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                          [safe, &processor, slot, done] (const juce::FileChooser& fc)
                          {
                              const auto f = fc.getResult();
                              if (f == juce::File() || safe == nullptr)
                                  return;
                              if (! loadSysexFile (*safe, processor, slot, f, done))
                                  juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon, "Load voice",
                                                                          f.getFileName() + " has no phase distortion tone dumps.");
                          });
}

//==============================================================================
PdOverview::PdOverview (ModerProcessor& p, int slotKey, juce::Colour a) : processor (p), slot (slotKey), accent (a)
{
    setMouseCursor (juce::MouseCursor::PointingHandCursor);
    setTooltip ("The voice's envelopes (DCO pitch, DCW warp, DCA volume) per line. Click to edit");
    shown = processor.pdSettings (slot);
}

void PdOverview::refresh()
{
    const auto s = processor.pdSettings (slot);
    if (! (s == shown))
    {
        shown = s;
        repaint();
    }
}

void PdOverview::mouseDown (const juce::MouseEvent&) { showPdEditor (*this, processor, slot); }

void PdOverview::paint (juce::Graphics& g)
{
    const auto f = getLocalBounds().toFloat();
    g.setColour (accent.withAlpha (0.08f));
    g.fillRoundedRectangle (f, 10.0f);
    g.setColour (accent.withAlpha (0.4f));
    g.drawRoundedRectangle (f.reduced (0.5f), 10.0f, 1.0f);
    auto r = getLocalBounds().reduced (12, 4);
    auto title = r.removeFromTop (20);
    g.setColour (accent);
    g.setFont (theme::font (11.5f, true));
    g.drawText ("ENVELOPES", title.removeFromLeft (84), juce::Justification::centredLeft);
    g.setColour (theme::textMuted.withMultipliedAlpha (0.85f));
    g.setFont (theme::font (10.5f));
    g.drawText ("click to edit the voice", title, juce::Justification::centredLeft);

    const int mode = juce::jlimit (0, kNumPdLineModes - 1, shown.lineMode);
    std::vector<int> rows;
    for (int l = 0; l < 2; ++l)
        if (lineSounds (mode, l))
            rows.push_back (l);
    const int rowH = r.getHeight() / juce::jmax (1, (int) rows.size());
    for (int l : rows)
    {
        auto row = r.removeFromTop (rowH).reduced (0, 2);
        g.setColour (theme::textMuted);
        g.setFont (theme::font (10.0f, true));
        g.drawText ("LINE " + juce::String (l + 1), row.removeFromLeft (46), juce::Justification::centredLeft);
        const auto& ln = shown.lines[(size_t) l];
        const PdEnvelope* e[3] = { &ln.dco, &ln.dcw, &ln.dca };
        const int w = row.getWidth() / 3;
        for (int k = 0; k < 3; ++k)
        {
            auto cell = row.removeFromLeft (w).reduced (4, 0);
            g.setColour (theme::textMuted.withMultipliedAlpha (0.8f));
            g.setFont (theme::font (9.5f, true));
            g.drawText (params::pdEnvNames[k], cell.removeFromLeft (30), juce::Justification::centredLeft);
            const auto area = cell.toFloat().reduced (0.0f, 3.0f);
            g.setColour (juce::Colours::white.withAlpha (0.35f));
            g.fillRoundedRectangle (area, 4.0f);
            float sx = -1.0f;
            const auto path = pdui::envelopePath (*e[k], area.reduced (3.0f, 2.0f), k == 0 ? 63 : 99, &sx);
            g.setColour (accent);
            g.strokePath (path, juce::PathStrokeType (1.4f));
            if (sx >= 0.0f)
            {
                g.setColour (accent.withAlpha (0.5f));
                g.drawVerticalLine ((int) sx, area.getY() + 2.0f, area.getBottom() - 2.0f);
            }
        }
    }
}

//==============================================================================
/** A value in the voice's units: the name above, the value in a box. Drag up / down or use the wheel; double-click for
    the default. With choices: a click opens them (two choices: a click toggles). */
class PdEditorPanel::Field final : public juce::Component, public juce::SettableTooltipClient
{
public:
    Field (PdEditorPanel& o, int f, juce::String n, juce::StringArray c = {}, std::function<juce::String (int)> fmt = {})
        : owner (o), field (f), name (std::move (n)), choices (std::move (c)), format (std::move (fmt)) {}

    int get() const { return juce::roundToInt (owner.value (field)); }
    void put (int v)
    {
        const auto& d = params::pdFields[field];
        v = juce::jlimit ((int) d.min, (int) d.max, v);
        if (v != get())
            owner.set (field, (float) v);
    }

    void paint (juce::Graphics& g) override
    {
        const float alpha = isEnabled() ? 1.0f : theme::disabledAlpha;
        auto b = getLocalBounds().toFloat();
        g.setFont (theme::font (9.5f, true));
        g.setColour (muted().withMultipliedAlpha (alpha));
        g.drawText (name.toUpperCase(), b.removeFromTop (14.0f), juce::Justification::centredLeft);
        auto box = b.reduced (0.0f, 1.0f);
        const bool lit = ! choices.isEmpty() && choices.size() == 2 && get() != (int) params::pdFields[field].min;
        g.setColour ((lit ? owner.accent.withAlpha (0.25f) : juce::Colours::white.withAlpha (0.5f)).withMultipliedAlpha (alpha));
        g.fillRoundedRectangle (box, 5.0f);
        g.setColour ((hover ? owner.accent : line()).withMultipliedAlpha (alpha));
        g.drawRoundedRectangle (box.reduced (0.5f), 5.0f, 1.0f);
        g.setColour (ink().withMultipliedAlpha (alpha));
        g.setFont (theme::font (12.0f, true));
        g.drawText (text(), box.reduced (6.0f, 0.0f), juce::Justification::centred);
    }

    juce::String text() const
    {
        const int v = get();
        if (! choices.isEmpty())
        {
            const int i = v - (int) params::pdFields[field].min;
            return juce::isPositiveAndBelow (i, choices.size()) ? choices[i] : juce::String (v);
        }
        return format ? format (v) : juce::String (v);
    }

    void mouseEnter (const juce::MouseEvent&) override { hover = true; repaint(); }
    void mouseExit (const juce::MouseEvent&) override { hover = false; repaint(); }
    void mouseDown (const juce::MouseEvent&) override { start = get(); dragged = false; }
    void mouseDrag (const juce::MouseEvent& e) override
    {
        const int steps = -e.getDistanceFromDragStartY() / (e.mods.isShiftDown() ? 12 : 4);
        if (steps != 0)
            dragged = true;
        if (dragged)
            put (start + steps);
    }
    void mouseUp (const juce::MouseEvent&) override
    {
        if (dragged || choices.isEmpty())
            return;
        const int lo = (int) params::pdFields[field].min;
        if (choices.size() == 2)
        {
            put (get() == lo ? lo + 1 : lo);
            return;
        }
        juce::PopupMenu menu;
        for (int i = 0; i < choices.size(); ++i)
            menu.addItem (i + 1, choices[i], true, get() == lo + i);
        juce::Component::SafePointer<Field> safe (this);
        menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (this), [safe, lo] (int r)
                            {
                                if (safe != nullptr && r > 0)
                                    safe->put (lo + r - 1);
                            });
    }
    void mouseDoubleClick (const juce::MouseEvent&) override { put ((int) params::pdFields[field].def); }
    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails& w) override
    {
        if (std::abs (w.deltaY) > 0.0f)
            put (get() + (w.deltaY > 0.0f ? 1 : -1));
    }

private:
    PdEditorPanel& owner;
    const int field;
    const juce::String name;
    const juce::StringArray choices;
    const std::function<juce::String (int)> format;
    int start = 0;
    bool dragged = false, hover = false;
};

//==============================================================================
/** One 8-step envelope: its curve (drag a breakpoint: up / down = level, left / right = rate; right-click it for the
    sustain / end), the playing voices as dots on it, then a grid of the steps (number = click for the end step,
    S = sustain, the rate and level rows = drag up / down). */
class PdEditorPanel::EnvEditor final : public juce::Component, public juce::SettableTooltipClient
{
public:
    EnvEditor (PdEditorPanel& o, int l, int k) : owner (o), lineIndex (l), kind (k) { setOpaque (false); }

    juce::String getTooltip() override
    {
        const auto p = getMouseXYRelative();
        if (p.x < kHeadW)
            return kEnvTips[kind];
        return hitTestCell (p).row >= 0 ? juce::String ("Drag up / down; double-click for the default. Click a step number to end there, the S row for the sustain step")
                                        : juce::String();
    }

    int field (int f) const { return params::pdEnvField (lineIndex, kind, f); }
    int get (int f) const { return juce::roundToInt (owner.value (field (f))); }
    int maxLevel() const { return kind == params::PdDco ? 63 : 99; }

    /** The live voices' dots changed (or appeared / went): repaint. */
    void liveChanged() { repaint (curveArea().toNearestInt()); }

    void paint (juce::Graphics& g) override
    {
        auto b = getLocalBounds();
        auto head = b.removeFromLeft (kHeadW);
        const bool playing = isPlaying();
        g.setColour (owner.accent);
        g.setFont (theme::font (12.0f, true));
        g.drawText (params::pdEnvNames[kind], head.removeFromTop (20), juce::Justification::centredLeft);
        g.setColour (muted());
        g.setFont (theme::font (9.5f));
        g.drawText (kind == params::PdDco ? "pitch" : kind == params::PdDcw ? "warp" : "volume", head.removeFromTop (14), juce::Justification::centredLeft);
        if (playing)   // the newest voice's level, as the LFO / envelope cards read out
        {
            g.setColour (owner.accent);
            g.setFont (theme::font (11.0f, true));
            g.drawText (juce::String (juce::roundToInt (newestValue())), head.removeFromTop (18), juce::Justification::centredLeft);
        }

        const auto e = envelope();
        const auto curve = curveArea();
        g.setColour (kDeep);
        g.fillRoundedRectangle (curve, 6.0f);
        const auto plot = plotArea();
        // level grid: quarters (DCO: each octave)
        g.setColour (juce::Colours::white.withAlpha (0.05f));
        for (float q : kind == params::PdDco ? std::initializer_list<float> { 12.0f / 24.0f, 1.0f } : std::initializer_list<float> { 0.25f, 0.5f, 0.75f })
            g.drawHorizontalLine ((int) (plot.getBottom() - plot.getHeight() * q), plot.getX(), plot.getRight());

        const auto lay = pdui::envelopeLayout (e, plot, maxLevel());
        juce::Path fill (lay.path);
        fill.lineTo (fill.getCurrentPosition().x, plot.getBottom());
        fill.closeSubPath();
        g.setGradientFill (juce::ColourGradient (owner.accent.withAlpha (0.32f), 0.0f, plot.getY(), owner.accent.withAlpha (0.04f), 0.0f,
                                                 plot.getBottom(), false));
        g.fillPath (fill);
        g.setColour (owner.accent.withAlpha (playing ? 0.75f : 1.0f));
        g.strokePath (lay.path, juce::PathStrokeType (1.6f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));

        if (lay.sustain >= 0)
        {
            const float sx = lay.point[(size_t) lay.sustain].x;
            g.setColour (juce::Colours::white.withAlpha (0.22f));
            const float dash[] = { 3.0f, 3.0f };
            g.drawDashedLine ({ sx, curve.getY() + 4.0f, sx, curve.getBottom() - 4.0f }, dash, 2);
            g.drawDashedLine ({ lay.holdEnd.x, curve.getY() + 4.0f, lay.holdEnd.x, curve.getBottom() - 4.0f }, dash, 2);
            g.setColour (juce::Colours::white.withAlpha (0.45f));
            g.setFont (theme::font (9.0f, true));
            g.drawText ("HOLD", juce::Rectangle<float> (sx, curve.getY() + 3.0f, juce::jmax (30.0f, lay.holdEnd.x - sx), 12.0f),
                        juce::Justification::centred);
            g.drawText ("KEY UP", juce::Rectangle<float> (lay.holdEnd.x + 3.0f, curve.getY() + 3.0f, 50.0f, 12.0f), juce::Justification::centredLeft);
        }

        // the live voices: the segment the newest plays lit, a dot per voice
        const int newest = newestVoice();
        if (newest >= 0)
        {
            const auto& v = owner.live[(size_t) newest];
            const int k = stepOf (v.step[index()]);
            if (k >= 0 && k <= lay.end)
            {
                const auto from = k == lay.sustain + 1 && lay.sustain >= 0 ? lay.holdEnd : lay.from[(size_t) k];
                g.setColour (juce::Colours::white.withAlpha (0.9f));
                g.drawLine ({ from, lay.point[(size_t) k] }, 2.2f);
            }
        }
        for (size_t vi = 0; vi < owner.live.size(); ++vi)
        {
            const auto& v = owner.live[vi];
            if (v.step[index()] < 0.0f)
                continue;
            const auto p = livePoint (lay, e, v.step[index()], v.value[index()], plot, maxLevel());
            const bool top = (int) vi == newest;
            g.setColour (owner.accent.withAlpha (top ? 0.35f : 0.18f));
            g.fillEllipse (juce::Rectangle<float> (top ? 16.0f : 10.0f, top ? 16.0f : 10.0f).withCentre (p));
            g.setColour (top ? juce::Colours::white : juce::Colours::white.withAlpha (0.55f));
            g.fillEllipse (juce::Rectangle<float> (top ? 7.0f : 5.0f, top ? 7.0f : 5.0f).withCentre (p));
        }

        // breakpoints
        for (int i = 0; i <= lay.end; ++i)
        {
            const auto p = lay.point[(size_t) i];
            const bool hot = i == hoverPoint || i == dragPoint;
            const float d = hot ? 11.0f : 7.0f;
            g.setColour (kDeep);
            g.fillEllipse (juce::Rectangle<float> (d + 3.0f, d + 3.0f).withCentre (p));
            g.setColour (i == lay.sustain ? juce::Colours::white : owner.accent);
            g.fillEllipse (juce::Rectangle<float> (d, d).withCentre (p));
            if (i == lay.end || i == lay.sustain)
            {
                g.setColour (juce::Colours::white.withAlpha (0.7f));
                g.setFont (theme::font (8.5f, true));
                g.drawText (i == lay.end ? "END" : "S", juce::Rectangle<float> (40.0f, 11.0f).withCentre (p.translated (0.0f, p.y > plot.getCentreY() ? -12.0f : 12.0f)),
                            juce::Justification::centred);
            }
        }
        const int shownPoint = dragPoint >= 0 ? dragPoint : hoverPoint;
        if (shownPoint >= 0 && shownPoint <= lay.end)
            drawReadout (g, e, shownPoint, lay.point[(size_t) shownPoint], curve);
        else if (! playing && hoverCurve)
        {
            g.setColour (juce::Colours::white.withAlpha (0.35f));
            g.setFont (theme::font (9.0f));
            g.drawText ("drag a point: up / down = level, left / right = rate. Right-click it: sustain / end",
                        curve.reduced (8.0f, 3.0f), juce::Justification::bottomRight);
        }

        // grid
        auto grid = gridArea();
        const float cw = (float) grid.getWidth() / kPdSteps;
        const int rh = grid.getHeight() / 4;
        const int liveStep = newest >= 0 ? stepOf (owner.live[(size_t) newest].step[index()]) : -1;
        for (int i = 0; i < kPdSteps; ++i)
        {
            const auto col = juce::Rectangle<float> ((float) grid.getX() + cw * (float) i, (float) grid.getY(), cw, (float) grid.getHeight()).reduced (1.5f, 0.0f);
            const bool on = i <= lay.end;
            auto rows = col;
            auto number = rows.removeFromTop ((float) rh);
            auto sus = rows.removeFromTop ((float) rh);
            auto rate = rows.removeFromTop ((float) rh);
            auto level = rows;
            g.setColour (i == lay.end ? owner.accent : juce::Colours::white.withAlpha (on ? 0.45f : 0.18f));
            g.fillRoundedRectangle (number.reduced (0.0f, 1.0f), 3.0f);
            if (i == liveStep)
            {
                g.setColour (i == lay.end ? juce::Colours::white : owner.accent);
                g.drawRoundedRectangle (number.reduced (0.5f, 1.5f), 3.0f, 1.5f);
            }
            g.setColour (i == lay.end ? juce::Colours::white : (on ? ink() : muted()));
            g.setFont (theme::font (10.0f, true));
            g.drawText (i == lay.end ? juce::String (i + 1) + " END" : juce::String (i + 1), number, juce::Justification::centred);
            if (i == e.sustain)
            {
                g.setColour (owner.accent.withAlpha (0.8f));
                g.fillRoundedRectangle (sus.reduced (cw * 0.2f, 2.0f), 3.0f);
                g.setColour (juce::Colours::white);
                g.drawText ("S", sus, juce::Justification::centred);
            }
            else
            {
                g.setColour (muted().withMultipliedAlpha (on ? 0.6f : 0.25f));
                g.drawText ("-", sus, juce::Justification::centred);
            }
            const float alpha = on ? 1.0f : 0.35f;
            const bool hotCol = i == hoverPoint || i == dragPoint;
            for (auto [cell, v, top] : { std::tuple { rate, (int) e.rate[(size_t) i], 99 }, std::tuple { level, (int) e.level[(size_t) i], maxLevel() } })
            {
                const auto c = cell.reduced (0.0f, 1.0f);
                g.setColour (juce::Colours::white.withAlpha (0.4f * alpha));
                g.fillRoundedRectangle (c, 3.0f);
                g.setColour (owner.accent.withAlpha ((hotCol ? 0.6f : 0.35f) * alpha));
                g.fillRoundedRectangle (c.withWidth (c.getWidth() * (float) v / (float) top), 3.0f);
                g.setColour (ink().withMultipliedAlpha (alpha));
                g.setFont (theme::font (11.0f, true));
                g.drawText (juce::String (v), c, juce::Justification::centred);
            }
        }
        g.setColour (muted());
        g.setFont (theme::font (9.0f, true));
        const char* const labels[] = { "STEP", "SUS", "RATE", "LEVEL" };
        for (int k = 0; k < 4; ++k)
            g.drawText (labels[k], juce::Rectangle<int> (0, grid.getY() + k * rh, kHeadW, rh), juce::Justification::centredLeft);
    }

    void mouseMove (const juce::MouseEvent& e) override
    {
        const int p = pointAt (e.position);
        const bool inCurve = curveArea().contains (e.position);
        if (p != hoverPoint || inCurve != hoverCurve)
        {
            hoverPoint = p;
            hoverCurve = inCurve;
            repaint();
        }
        setMouseCursor (p >= 0 ? juce::MouseCursor::DraggingHandCursor
                               : hitTestCell (e.getPosition()).row >= 0 ? juce::MouseCursor::UpDownResizeCursor : juce::MouseCursor::NormalCursor);
    }
    void mouseExit (const juce::MouseEvent&) override
    {
        if (hoverPoint >= 0 || hoverCurve)
        {
            hoverPoint = -1;
            hoverCurve = false;
            repaint();
        }
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        dragPoint = pointAt (e.position);
        hit = {};
        if (dragPoint >= 0)
        {
            if (e.mods.isPopupMenu())
            {
                pointMenu (dragPoint);
                dragPoint = -1;
                return;
            }
            dragRate = get (params::PdRate + dragPoint);
            dragLevel = get (params::PdLevel + dragPoint);
            repaint();
            return;
        }
        hit = hitTestCell (e.getPosition());
        dragStart = hit.f >= 0 ? get (hit.f) : 0;
        if (hit.row == 0)   // the step number: the end step (the sustain can't be after it)
        {
            owner.set (field (params::PdEnd), (float) hit.step);
            if (get (params::PdSus) > hit.step)
                owner.set (field (params::PdSus), -1.0f);
        }
        else if (hit.row == 1)   // the sustain step (again: none)
        {
            const int sus = get (params::PdSus) == hit.step ? -1 : hit.step;
            owner.set (field (params::PdSus), (float) sus);
            if (sus > get (params::PdEnd))
                owner.set (field (params::PdEnd), (float) sus);
        }
    }
    void mouseDrag (const juce::MouseEvent& e) override
    {
        if (dragPoint >= 0)
        {
            const auto plot = plotArea();
            const bool fine = e.mods.isShiftDown();
            const float perLevel = plot.getHeight() / (float) maxLevel();
            const int dl = juce::roundToInt ((float) -e.getDistanceFromDragStartY() / perLevel * (fine ? 0.25f : 1.0f));
            const int dr = juce::roundToInt ((float) -e.getDistanceFromDragStartX() / (fine ? 12.0f : 4.0f));   // right = longer = a lower rate
            const int level = juce::jlimit (0, maxLevel(), dragLevel + dl), rate = juce::jlimit (0, 99, dragRate + dr);
            if (level != get (params::PdLevel + dragPoint))
                owner.set (field (params::PdLevel + dragPoint), (float) level);
            if (rate != get (params::PdRate + dragPoint))
                owner.set (field (params::PdRate + dragPoint), (float) rate);
            return;
        }
        if (hit.f < 0)
            return;
        const int steps = -e.getDistanceFromDragStartY() / (e.mods.isShiftDown() ? 6 : 2);
        const int v = juce::jlimit (0, hit.row == 2 ? 99 : maxLevel(), dragStart + steps);
        if (v != get (hit.f))
            owner.set (field (hit.f), (float) v);
    }
    void mouseUp (const juce::MouseEvent&) override
    {
        if (dragPoint >= 0)
        {
            dragPoint = -1;
            repaint();
        }
    }
    void mouseDoubleClick (const juce::MouseEvent& e) override
    {
        const auto h = hitTestCell (e.getPosition());
        if (h.f >= 0)
            owner.set (field (h.f), h.row == 2 ? 99.0f : 0.0f);
    }
    void mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& w) override
    {
        auto h = hitTestCell (e.getPosition());
        if (const int p = pointAt (e.position); p >= 0)   // the wheel over a point: its rate
            h = { 2, p, params::PdRate + p };
        if (h.f >= 0 && std::abs (w.deltaY) > 0.0f)
            owner.set (field (h.f), (float) juce::jlimit (0, h.row == 2 ? 99 : maxLevel(), get (h.f) + (w.deltaY > 0.0f ? 1 : -1)));
    }

private:
    static constexpr int kGridH = 84, kHeadW = 44;
    struct Hit { int row = -1, step = -1, f = -1; };

    size_t index() const { return (size_t) (lineIndex * 3 + kind); }
    static int stepOf (float code) { return code < 0.0f ? -1 : juce::roundToInt (code) % 100; }
    bool isPlaying() const { return newestVoice() >= 0; }
    int newestVoice() const
    {
        int best = -1;
        for (size_t v = 0; v < owner.live.size(); ++v)
            if (owner.live[v].step[index()] >= 0.0f && (best < 0 || owner.live[v].age > owner.live[(size_t) best].age))
                best = (int) v;
        return best;
    }
    float newestValue() const
    {
        const int v = newestVoice();
        return v < 0 ? 0.0f : owner.live[(size_t) v].value[index()];
    }

    /** Where a voice at step `code` and `value` sits on the drawn curve: along its segment by how far the level got. */
    static juce::Point<float> livePoint (const pdui::EnvLayout& lay, const PdEnvelope& e, float code, float value, juce::Rectangle<float> plot,
                                         int maxLevel)
    {
        const int k = juce::jlimit (0, lay.end, stepOf (code));
        const auto to = lay.point[(size_t) k];
        const auto from = lay.sustain >= 0 && k == lay.sustain + 1 ? lay.holdEnd : lay.from[(size_t) k];
        const float target = e.level[(size_t) k];
        const float start = k == 0 ? 0.0f : (float) e.level[(size_t) k - 1];
        const float t = std::abs (target - start) < 0.01f ? 1.0f : juce::jlimit (0.0f, 1.0f, (value - start) / (target - start));
        return { from.x + (to.x - from.x) * t, plot.getBottom() - plot.getHeight() * juce::jlimit (0.0f, 1.0f, value / (float) maxLevel) };
    }

    void drawReadout (juce::Graphics& g, const PdEnvelope& e, int i, juce::Point<float> p, juce::Rectangle<float> curve) const
    {
        const float prev = i == 0 ? 0.0f : (float) e.level[(size_t) i - 1];
        const double secs = std::abs ((float) e.level[(size_t) i] - prev) / pd::segmentPerSecond (e.rate[(size_t) i]);
        juce::String t = "STEP " + juce::String (i + 1) + "   RATE " + juce::String ((int) e.rate[(size_t) i]) + "   LEVEL "
                         + juce::String ((int) e.level[(size_t) i]);
        if (kind == params::PdDco)
            t << " (+" << juce::String (pd::dcoSemis (e.level[(size_t) i]), 1) << " st)";
        t << "   " << (secs < 1.0 ? juce::String (juce::roundToInt (secs * 1000.0)) + " ms" : juce::String (secs, 2) + " s");
        const auto f = theme::font (10.0f, true);
        const float w = juce::GlyphArrangement::getStringWidth (f, t) + 16.0f;
        auto box = juce::Rectangle<float> (w, 18.0f).withCentre (p.translated (0.0f, p.y > curve.getCentreY() ? -20.0f : 20.0f));
        box = box.constrainedWithin (curve.reduced (4.0f));
        g.setColour (juce::Colours::black.withAlpha (0.75f));
        g.fillRoundedRectangle (box, 4.0f);
        g.setColour (juce::Colours::white);
        g.setFont (f);
        g.drawText (t, box, juce::Justification::centred);
    }

    void pointMenu (int i)
    {
        juce::PopupMenu m;
        const int sus = get (params::PdSus), end = get (params::PdEnd);
        m.addSectionHeader ("Step " + juce::String (i + 1));
        m.addItem (1, "Sustain here", true, sus == i);
        m.addItem (2, "No sustain", sus >= 0);
        m.addItem (3, "End here", true, end == i);
        juce::Component::SafePointer<EnvEditor> safe (this);
        m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (this).withMousePosition(), [safe, i, sus] (int r)
                         {
                             if (safe == nullptr || r <= 0)
                                 return;
                             auto& o = safe->owner;
                             if (r == 1)
                                 o.set (safe->field (params::PdSus), sus == i ? -1.0f : (float) i);
                             else if (r == 2)
                                 o.set (safe->field (params::PdSus), -1.0f);
                             else if (r == 3)
                             {
                                 o.set (safe->field (params::PdEnd), (float) i);
                                 if (safe->get (params::PdSus) > i)
                                     o.set (safe->field (params::PdSus), -1.0f);
                             }
                         });
    }

    juce::Rectangle<float> curveArea() const
    {
        auto b = getLocalBounds();
        b.removeFromLeft (kHeadW);
        return b.removeFromTop (b.getHeight() - kGridH).toFloat().reduced (0.0f, 3.0f);
    }
    juce::Rectangle<float> plotArea() const { return curveArea().reduced (10.0f, 16.0f).withTrimmedBottom (-8.0f); }
    juce::Rectangle<int> gridArea() const
    {
        auto b = getLocalBounds();
        b.removeFromLeft (kHeadW);
        return b.removeFromBottom (kGridH).reduced (0, 2);
    }

    int pointAt (juce::Point<float> p) const
    {
        if (! curveArea().contains (p))
            return -1;
        const auto lay = pdui::envelopeLayout (envelope(), plotArea(), maxLevel());
        int best = -1;
        float bestD = 10.0f;
        for (int i = 0; i <= lay.end; ++i)
            if (const float d = lay.point[(size_t) i].getDistanceFrom (p); d < bestD)
            {
                bestD = d;
                best = i;
            }
        return best;
    }

    Hit hitTestCell (juce::Point<int> p) const
    {
        const auto grid = gridArea();
        if (! grid.contains (p))
            return {};
        Hit h;
        h.step = juce::jlimit (0, kPdSteps - 1, (int) ((float) (p.x - grid.getX()) / ((float) grid.getWidth() / kPdSteps)));
        h.row = juce::jlimit (0, 3, (p.y - grid.getY()) / juce::jmax (1, grid.getHeight() / 4));
        if (h.row == 2)
            h.f = params::PdRate + h.step;
        else if (h.row == 3)
            h.f = params::PdLevel + h.step;
        return h;
    }
    PdEnvelope envelope() const
    {
        const auto& s = owner.shown.lines[(size_t) lineIndex];
        return kind == params::PdDco ? s.dco : kind == params::PdDcw ? s.dcw : s.dca;
    }

    PdEditorPanel& owner;
    const int lineIndex, kind;
    Hit hit;
    int dragStart = 0, dragPoint = -1, hoverPoint = -1, dragRate = 0, dragLevel = 0;
    bool hoverCurve = false;
};

//==============================================================================
/** Two cycles of a line (its first and second wave): faint at full warp for the range, the peak DCW, and while a note
    plays, the wave as it sounds now (the newest voice's DCW plus Warp). */
class PdEditorPanel::WaveView final : public juce::Component
{
public:
    WaveView (PdEditorPanel& o, int l) : owner (o), lineIndex (l) {}

    /** The live DCW (0..1, -1 none) and Warp changed enough to redraw. */
    void update (double liveDcw, float warpNow)
    {
        if (std::abs (liveDcw - live) > 0.004 || std::abs (warpNow - warp) > 0.004f)
        {
            live = liveDcw;
            warp = warpNow;
            repaint();
        }
    }

    void paint (juce::Graphics& g) override
    {
        auto area = getLocalBounds().toFloat();
        g.setColour (kDeep);
        g.fillRoundedRectangle (area, 6.0f);
        const auto plot = area.reduced (8.0f, 8.0f);
        const auto& ln = owner.shown.lines[(size_t) lineIndex];
        const double peak = juce::jlimit (0.0, 1.0, pd::peakDcw (ln.dcw) + warp);
        auto path = [&] (double dcw)
        {
            juce::Path p;
            const int n = juce::jmax (64, (int) plot.getWidth());
            for (int i = 0; i <= n; ++i)
            {
                const double t = 2.0 * i / n;
                const int cyc = juce::jmin (1, (int) t);
                const int wave = ln.wave2 >= 0 && cyc == 1 ? ln.wave2 : ln.wave1;
                const float y = plot.getCentreY() - (float) pd::sample (juce::jlimit (0, kNumPdWaves - 1, wave), t - std::floor (t), dcw) * plot.getHeight() * 0.45f;
                const float x = plot.getX() + plot.getWidth() * (float) (t / 2.0);
                i == 0 ? p.startNewSubPath (x, y) : p.lineTo (x, y);
            }
            return p;
        };
        g.setColour (juce::Colours::white.withAlpha (0.12f));
        g.drawVerticalLine ((int) plot.getCentreX(), plot.getY(), plot.getBottom());
        g.strokePath (path (1.0), juce::PathStrokeType (1.0f));
        const bool playing = live >= 0.0;
        g.setColour (owner.accent.withAlpha (playing ? 0.35f : 1.0f));
        g.strokePath (path (peak), juce::PathStrokeType (playing ? 1.2f : 1.8f));
        if (playing)
        {
            const double now = juce::jlimit (0.0, 1.0, live + warp);
            g.setColour (juce::Colours::white);
            g.strokePath (path (now), juce::PathStrokeType (1.8f));
            g.setColour (juce::Colours::white.withAlpha (0.85f));
            g.setFont (theme::font (9.5f, true));
            g.drawText ("DCW NOW " + juce::String (juce::roundToInt (now * 99.0)), area.reduced (8.0f, 4.0f), juce::Justification::topRight);
        }
        else
        {
            g.setColour (juce::Colours::white.withAlpha (0.6f));
            g.setFont (theme::font (9.5f, true));
            g.drawText ("DCW PEAK " + juce::String (juce::roundToInt (peak * 99.0)), area.reduced (8.0f, 4.0f), juce::Justification::topRight);
        }
    }

    void refresh() { repaint(); }

private:
    PdEditorPanel& owner;
    const int lineIndex;
    double live = -1.0;
    float warp = 0.0f;
};

//==============================================================================
PdEditorPanel::PdEditorPanel (ModerProcessor& p, int slotKey) : processor (p), slot (slotKey), accent (ui::slotAccent (slotKey))
{
    setWantsKeyboardFocus (true);
    setOpaque (true);   // (nothing behind repaints with it: the editor's cards stay out of every edit's repaint)
    shown = processor.pdSettings (slot);
    processor.watchPd (slot);

    auto field = [this] (std::vector<std::unique_ptr<Field>>& into, int f, const char* name, const char* tip, juce::StringArray choices = {},
                         std::function<juce::String (int)> fmt = {})
    {
        auto c = std::make_unique<Field> (*this, f, name, std::move (choices), std::move (fmt));
        c->setTooltip (tip);
        addAndMakeVisible (*c);
        into.push_back (std::move (c));
    };
    const juce::StringArray offOn { "Off", "On" };
    field (voiceFields, params::PdLine, "Line", "Line mode: 1 or 2 alone, 1+1' (line 1 and a detuned copy of it) or 1+2' (both lines, line 2 detuned)",
           params::pdLineModes);
    field (voiceFields, params::PdRing, "Ring", "Ring modulation: the second line multiplied by the first (two-line modes)", offOn);
    field (voiceFields, params::PdNoise, "Noise", "Noise modulation: the second line's pitch shaken by noise (two-line modes)", offOn);
    field (voiceFields, params::PdOctave, "Octave", "The voice's octave", {}, [] (int v) { return (v > 0 ? "+" : "") + juce::String (v); });
    field (voiceFields, params::PdDetDown, "Detune", "Detune direction of the second line", { "Up", "Down" });
    field (voiceFields, params::PdDetOct, "Oct", "Detune: octaves");
    field (voiceFields, params::PdDetNote, "Note", "Detune: semitones");
    field (voiceFields, params::PdDetFine, "Fine", "Detune: fine (60 = a semitone)");
    field (vibFields, params::PdVibWave, "Wave", "Vibrato wave", params::pdVibWaves);
    field (vibFields, params::PdVibDelay, "Delay", "Vibrato delay: how long after the note start it fades in",
           {}, [] (int v) { return juce::String (pd::vibratoDelay (v), 2) + " s"; });
    field (vibFields, params::PdVibRate, "Rate", "Vibrato rate", {}, [] (int v) { return juce::String (pd::vibratoHz (v), 2) + " Hz"; });
    field (vibFields, params::PdVibDepth, "Depth", "Vibrato depth", {}, [] (int v) { return juce::String (pd::vibratoSemis (v), 2) + " st"; });

    juce::StringArray second { "Off" };
    second.addArray (params::pdWaves);
    for (int l = 0; l < 2; ++l)
    {
        field (lineFields[(size_t) l], params::pdLineField (l, params::PdWave1), "Wave 1", "The line's wave", params::pdWaves);
        field (lineFields[(size_t) l], params::pdLineField (l, params::PdWave2), "Wave 2",
               "A second wave, played every other cycle (Off: the first wave only). Gives a sub-octave colour", second);
        field (lineFields[(size_t) l], params::pdLineField (l, params::PdDcwKf), "DCW Key", "DCW key follow: higher notes get less warp (0 .. 9)");
        field (lineFields[(size_t) l], params::pdLineField (l, params::PdDcaKf), "DCA Key", "DCA key follow: higher notes run the volume envelope faster (0 .. 9)");
        for (int k = 0; k < 3; ++k)
        {
            envs[(size_t) l][(size_t) k] = std::make_unique<EnvEditor> (*this, l, k);
            addAndMakeVisible (*envs[(size_t) l][(size_t) k]);
        }
        waves[(size_t) l] = std::make_unique<WaveView> (*this, l);
        addAndMakeVisible (*waves[(size_t) l]);
    }

    warp = std::make_unique<Knob> (processor.state(), params::keyId (slot, "pd_warp"), "Warp", accent);
    warp->slider.setTooltip ("Warp: added to every DCW (-100 .. +100 %). A mod matrix destination: velocity, an envelope or an LFO for timbre sweeps");
    addAndMakeVisible (*warp);

    for (auto* b : { &loadButton, &initButton, &copyButton })
        addAndMakeVisible (*b);
    loadButton.setTooltip ("Load a voice: the library (folder set in Settings) or a sysex file (.syx). Or drop a file on the editor");
    initButton.setTooltip ("Start from a plain voice (line 1, saw, a short DCW decay)");
    copyButton.setTooltip ("Copy line 1 (waves, key follow, envelopes) onto line 2");
    loadButton.setColour (juce::TextButton::buttonColourId, accent);
    loadButton.setColour (juce::TextButton::textColourOffId, juce::Colours::white);
    juce::Component::SafePointer<PdEditorPanel> safe (this);
    loadButton.onClick = [this, safe] { pdui::openLoad (loadButton, processor, slot, [safe] { if (safe != nullptr) safe->changed(); }); };
    initButton.onClick = [this]
    {
        processor.loadPdVoice (slot, PdSettings::init(), {}, false);
        changed();
    };
    copyButton.onClick = [this] { copyLine(); };
    addAndMakeVisible (closeButton);
    closeButton.onClick = [this] { close(); };
    startTimerHz (30);
}

PdEditorPanel::~PdEditorPanel()
{
    stopTimer();
    processor.watchPd (-1);
}

void PdEditorPanel::opened() { grabKeyboardFocus(); }

void PdEditorPanel::set (int field, float v)
{
    processor.setPdValue (slot, field, v);   // (an edited import keeps its name)
    changed();
}

void PdEditorPanel::changed()
{
    const auto before = shown;
    shown = processor.pdSettings (slot);
    if (shown == before)
        return;
    // the header (summary) and the panels' hints follow the voice settings and line mode
    const bool voiceChanged = shown.lineMode != before.lineMode || shown.ring != before.ring || shown.noise != before.noise
                              || shown.lines[0].wave1 != before.lines[0].wave1 || shown.lines[0].wave2 != before.lines[0].wave2
                              || shown.lines[1].wave1 != before.lines[1].wave1 || shown.lines[1].wave2 != before.lines[1].wave2;
    if (voiceChanged)
    {
        repaint (headerArea);
        repaint (voicePanel);
        for (auto& p : linePanels)
            repaint (p.withHeight (40));
    }
    for (auto* group : { &voiceFields, &vibFields })
        for (auto& f : *group)
            f->repaint();
    for (size_t l = 0; l < 2; ++l)
    {
        const auto& a = shown.lines[l];
        const auto& b = before.lines[l];
        if (a.wave1 != b.wave1 || a.wave2 != b.wave2 || a.dcwKeyFollow != b.dcwKeyFollow || a.dcaKeyFollow != b.dcaKeyFollow)
            for (auto& f : lineFields[l])
                f->repaint();
        const PdEnvelope* na[3] = { &a.dco, &a.dcw, &a.dca };
        const PdEnvelope* nb[3] = { &b.dco, &b.dcw, &b.dca };
        for (size_t k = 0; k < 3; ++k)
            if (! (*na[k] == *nb[k]))
                envs[l][k]->repaint();
        if (a.wave1 != b.wave1 || a.wave2 != b.wave2 || ! (a.dcw == b.dcw))
            waves[l]->refresh();
    }
}

void PdEditorPanel::readLive()
{
    const auto& ui = processor.uiVoices();
    live.clear();
    for (size_t v = 0; v < (size_t) ModerProcessor::UiVoices::kVoices; ++v)
    {
        LiveVoice lv;
        bool any = false;
        for (size_t i = 0; i < 6; ++i)
        {
            lv.step[i] = ui.pdLive[v][i].load (std::memory_order_relaxed);
            lv.value[i] = ui.pdLive[v][6 + i].load (std::memory_order_relaxed);
            any = any || lv.step[i] >= 0.0f;
        }
        if (! any)
            continue;
        lv.age = ui.age[v].load (std::memory_order_relaxed);
        live.push_back (lv);
    }
}

void PdEditorPanel::timerCallback()
{
    // undo / a preset / the host may change the voice under the editor
    changed();

    // the playing voices: repaint the envelopes whose dots moved (and once more when they stop)
    const auto before = live;
    readLive();
    for (size_t i = 0; i < 6; ++i)
    {
        bool moved = before.size() != live.size();
        for (size_t v = 0; ! moved && v < live.size(); ++v)
            moved = std::abs (before[v].step[i] - live[v].step[i]) > 0.0f || std::abs (before[v].value[i] - live[v].value[i]) > 0.05f;
        if (moved)
            envs[i / 3][i % 3]->liveChanged();
    }
    const float warpNow = processor.state().getRawParameterValue (params::keyId (slot, "pd_warp"))->load();
    for (size_t l = 0; l < 2; ++l)
    {
        const LiveVoice* newest = nullptr;
        for (const auto& v : live)
            if (v.step[l * 3 + 1] >= 0.0f && (newest == nullptr || v.age > newest->age))
                newest = &v;
        waves[l]->update (newest != nullptr ? newest->value[l * 3 + 1] / 99.0 : -1.0, warpNow);
    }
}

void PdEditorPanel::copyLine()
{
    auto s = processor.pdSettings (slot);
    s.lines[1] = s.lines[0];
    processor.setPdSettings (slot, s);
    changed();
}

bool PdEditorPanel::keyPressed (const juce::KeyPress& key)
{
    if (key == juce::KeyPress::escapeKey)
    {
        close();
        return true;
    }
    return false;
}

bool PdEditorPanel::isInterestedInFileDrag (const juce::StringArray& files)
{
    return files.size() == 1 && juce::File (files[0]).hasFileExtension ("syx");
}

void PdEditorPanel::filesDropped (const juce::StringArray& files, int, int)
{
    juce::Component::SafePointer<PdEditorPanel> safe (this);
    if (! files.isEmpty())
        pdui::loadSysexFile (loadButton, processor, slot, juce::File (files[0]), [safe] { if (safe != nullptr) safe->changed(); });
}

void PdEditorPanel::paint (juce::Graphics& g)
{
    // (no drop shadow: a blur the size of the card on every repaint made each edit lag)
    g.fillAll (theme::background);
    const auto card = getLocalBounds().toFloat();
    g.setColour (theme::panel);
    g.fillRoundedRectangle (card, 12.0f);
    g.setColour (theme::panelBorder);
    g.drawRoundedRectangle (card.reduced (0.5f), 12.0f, 1.0f);
    auto top = headerArea;
    g.setColour (ink());
    g.setFont (theme::font (20.0f, true));
    g.drawText ("Phase Distortion", top.removeFromLeft (190), juce::Justification::centredLeft);
    g.setColour (muted());
    g.setFont (theme::font (13.0f));
    const auto name = processor.pdVoiceName (slot);
    g.drawText ((name.isNotEmpty() ? name + "   " : juce::String()) + voiceSummary (shown), top.withTrimmedRight (330),
                juce::Justification::centredLeft);

    const int mode = juce::jlimit (0, kNumPdLineModes - 1, shown.lineMode);
    drawPanel (g, voicePanel, accent, "01", "VOICE", mode >= kPdLine11 ? "detune: the second line" : "one line sounds");
    drawPanel (g, vibPanel, accent, "02", "VIBRATO");
    for (int l = 0; l < 2; ++l)
        drawPanel (g, linePanels[(size_t) l], accent, l == 0 ? "03" : "04", "LINE " + juce::String (l + 1),
                   lineSounds (mode, l) ? (mode == kPdLine11 && l == 0 ? "plays twice (1 and 1')" : "sounding") : "not in this line mode");
}

void PdEditorPanel::resized()
{
    const int gap = 12;
    auto r = getLocalBounds().reduced (20, 0).withTrimmedBottom (20);
    headerArea = r.removeFromTop (60).withTrimmedLeft (4);
    {
        auto h = headerArea;
        closeButton.setBounds (h.removeFromRight (36).withSizeKeepingCentre (32, 32));
        h.removeFromRight (8);
        copyButton.setBounds (h.removeFromRight (100).withSizeKeepingCentre (100, 30));
        h.removeFromRight (8);
        initButton.setBounds (h.removeFromRight (70).withSizeKeepingCentre (70, 30));
        h.removeFromRight (8);
        loadButton.setBounds (h.removeFromRight (80).withSizeKeepingCentre (80, 30));
    }

    auto topRow = r.removeFromTop (96);
    r.removeFromTop (gap);
    vibPanel = topRow.removeFromRight (juce::jmin (420, topRow.getWidth() / 3));
    topRow.removeFromRight (gap);
    voicePanel = topRow;
    {
        auto v = voicePanel.reduced (16, 10).withTrimmedTop (28);
        warp->setBounds (v.removeFromRight (70).withTrimmedTop (-24));
        v.removeFromRight (8);
        const int w = juce::jmin (90, v.getWidth() / (int) voiceFields.size());
        for (auto& f : voiceFields)
            f->setBounds (v.removeFromLeft (w).reduced (3, 2).withHeight (40));
    }
    {
        auto v = vibPanel.reduced (16, 10).withTrimmedTop (28);
        const int w = v.getWidth() / (int) vibFields.size();
        for (auto& f : vibFields)
            f->setBounds (v.removeFromLeft (w).reduced (3, 2).withHeight (40));
    }

    const int lineW = (r.getWidth() - gap) / 2;
    for (int l = 0; l < 2; ++l)
    {
        auto panel = l == 0 ? r.removeFromLeft (lineW) : r.removeFromRight (lineW);
        linePanels[(size_t) l] = panel;
        auto in = panel.reduced (16, 10).withTrimmedTop (28);
        auto head = in.removeFromTop (78);
        waves[(size_t) l]->setBounds (head.removeFromRight (juce::jmin (220, head.getWidth() / 2)));
        head.removeFromRight (8);
        auto fieldsRow = head.withSizeKeepingCentre (head.getWidth(), 42);
        const int w = fieldsRow.getWidth() / 4;
        for (auto& f : lineFields[(size_t) l])
            f->setBounds (fieldsRow.removeFromLeft (w).reduced (3, 0));
        in.removeFromTop (8);
        const int envH = in.getHeight() / 3;
        for (auto& e : envs[(size_t) l])
            e->setBounds (in.removeFromTop (envH).reduced (0, 3));
    }
}

void showPdEditor (juce::Component& from, ModerProcessor& processor, int slotKey)
{
    if (auto* host = from.findParentComponentOfClass<OverlayHost>())
        host->showView (std::make_unique<PdEditorPanel> (processor, slotKey));
}

//==============================================================================
namespace
{
class PdBrowserPanel final : public OverlayContent, private juce::ChangeListener, private juce::ListBoxModel
{
public:
    PdBrowserPanel (ModerProcessor& p, int slotKey, std::function<void()> d)
        : processor (p), slot (slotKey), accent (ui::slotAccent (slotKey)), done (std::move (d))
    {
        before = processor.pdSettings (slot);
        beforeName = processor.pdVoiceName (slot);
        ampEnv = juce::roundToInt (processor.state().getRawParameterValue (params::oscAmpEnvId (params::keyOsc (slot)))->load());
        if (ampEnv >= 0 && ampEnv < params::kAmpEnvNone)
            for (size_t k = 0; k < kStages.size(); ++k)
                ampValues[k] = processor.state().getRawParameterValue (params::envId (ampEnv + 1, kStages[k]))->load();

        lib->addChangeListener (this);
        addAndMakeVisible (search);
        search.setTextToShowWhenEmpty ("Search name, bank or folder", muted());
        search.setFont (theme::font (14.0f));
        search.setColour (juce::TextEditor::backgroundColourId, theme::well);
        search.setColour (juce::TextEditor::outlineColourId, theme::panelBorder);
        search.setColour (juce::TextEditor::focusedOutlineColourId, accent);
        search.setColour (juce::TextEditor::textColourId, theme::textStrong);
        search.onTextChange = [this] { refilter(); };
        search.onReturnKey = [this] { commit(); };
        search.onEscapeKey = [this] { dismiss(); };
        list.setModel (this);
        list.setRowHeight (30);
        list.setColour (juce::ListBox::backgroundColourId, juce::Colours::transparentBlack);
        list.setColour (juce::ListBox::outlineColourId, juce::Colours::transparentBlack);
        addAndMakeVisible (list);
        for (auto* b : { &loadButton, &cancelButton, &fileButton })
            addAndMakeVisible (*b);
        loadButton.setColour (juce::TextButton::buttonColourId, accent);
        loadButton.setColour (juce::TextButton::textColourOffId, juce::Colours::white);
        loadButton.onClick = [this] { commit(); };
        cancelButton.onClick = [this] { dismiss(); };
        fileButton.setTooltip ("Load a .syx file from anywhere (not only the library)");
        fileButton.onClick = [this]
        {
            auto* host = dynamic_cast<juce::Component*> (findParentComponentOfClass<OverlayHost>());
            auto& proc = processor;
            const int s = slot;
            auto then = done;
            close();
            if (host != nullptr)
                pdui::chooseSysex (*host, proc, s, then);
        };
        refilter();
    }
    ~PdBrowserPanel() override { lib->removeChangeListener (this); }

    void opened() override { search.grabKeyboardFocus(); }

    void dismissed() override
    {
        if (! auditioned)
            return;
        processor.loadPdVoice (slot, before, beforeName, false);
        if (ampEnv >= 0 && ampEnv < params::kAmpEnvNone)
            for (size_t k = 0; k < kStages.size(); ++k)
                setPlain (params::envId (ampEnv + 1, kStages[k]), ampValues[k]);
    }

    void paint (juce::Graphics& g) override
    {
        auto b = getLocalBounds().reduced (24, 18);
        auto title = b.removeFromTop (30);
        g.setColour (ink());
        g.setFont (theme::font (19.0f, true));
        g.drawText ("Phase distortion library", title, juce::Justification::centredLeft);
        g.setColour (muted());
        g.setFont (theme::font (12.0f));
        g.drawText (lib->status() + (shown.size() != all->size() ? "  -  " + juce::String ((int) shown.size()) + " shown" : juce::String()),
                    statusArea, juce::Justification::centredLeft);
        if (shown.empty())
        {
            g.drawFittedText (! lib->hasFolder() ? juce::String ("No library folder: choose one in Settings (gear, top right), or use Load file...")
                                  : lib->isScanning() ? juce::String ("Scanning the library...")
                                  : all->empty() ? juce::String ("No phase distortion tone dumps in the library folder")
                                                : juce::String ("Nothing matches the search"),
                              list.getBounds(), juce::Justification::centred, 2);
        }
    }

    void resized() override
    {
        auto b = getLocalBounds().reduced (24, 18);
        b.removeFromTop (30 + 8);
        search.setBounds (b.removeFromTop (34));
        b.removeFromTop (6);
        statusArea = b.removeFromTop (18);
        auto buttons = b.removeFromBottom (36);
        loadButton.setBounds (buttons.removeFromRight (96).reduced (0, 2));
        buttons.removeFromRight (8);
        cancelButton.setBounds (buttons.removeFromRight (90).reduced (0, 2));
        fileButton.setBounds (buttons.removeFromLeft (120).reduced (0, 2));
        b.removeFromBottom (8);
        list.setBounds (b);
    }

    bool keyPressed (const juce::KeyPress& k) override
    {
        if (k == juce::KeyPress::escapeKey)
        {
            dismiss();
            return true;
        }
        return false;
    }

private:
    static constexpr std::array<const char*, 5> kStages { "attack", "hold", "decay", "sustain", "release" };

    void setPlain (const juce::String& id, float v)
    {
        if (auto* prm = processor.state().getParameter (id))
            prm->setValueNotifyingHost (prm->convertTo0to1 (v));
    }

    void changeListenerCallback (juce::ChangeBroadcaster*) override { refilter(); }

    void refilter()
    {
        all = lib->voices();
        shown.clear();
        const auto words = juce::StringArray::fromTokens (search.getText().toLowerCase(), " ", "");
        for (const auto& v : *all)
        {
            bool ok = true;
            for (const auto& w : words)
                if (w.isNotEmpty() && ! v.searchText.contains (w))
                    ok = false;
            if (ok)
                shown.push_back (&v);
        }
        list.updateContent();
        list.deselectAllRows();
        repaint();
    }

    int getNumRows() override { return (int) shown.size(); }
    void paintListBoxItem (int row, juce::Graphics& g, int w, int h, bool selected) override
    {
        if (! juce::isPositiveAndBelow (row, (int) shown.size()))
            return;
        const auto& v = *shown[(size_t) row];
        auto r = juce::Rectangle<int> (0, 0, w, h).reduced (2, 1);
        if (selected)
        {
            g.setColour (accent.withAlpha (0.18f));
            g.fillRoundedRectangle (r.toFloat(), 6.0f);
        }
        r.reduce (10, 0);
        g.setColour (ink());
        g.setFont (theme::font (13.0f, true));
        g.drawText (v.name, r.removeFromLeft (r.getWidth() * 3 / 10), juce::Justification::centredLeft);
        g.setColour (muted());
        g.setFont (theme::font (11.5f));
        const auto where = (v.folder.isNotEmpty() ? v.folder + " / " : juce::String()) + v.bank + " #" + juce::String (v.index + 1)
                           + (v.copies > 1 ? "  (x" + juce::String (v.copies) + ")" : juce::String());
        g.drawText (where, r.removeFromLeft (r.getWidth() * 4 / 10), juce::Justification::centredLeft);
        g.drawText (voiceSummary (v.settings), r, juce::Justification::centredLeft);
    }
    void selectedRowsChanged (int row) override
    {
        if (! juce::isPositiveAndBelow (row, (int) shown.size()))
            return;
        const auto& v = *shown[(size_t) row];
        processor.loadPdVoice (slot, v.settings, v.name, lib->fitAmpEnvelope());   // audition
        auditioned = true;
    }
    void listBoxItemDoubleClicked (int, const juce::MouseEvent&) override { commit(); }
    void returnKeyPressed (int) override { commit(); }

    void commit()
    {
        if (! auditioned && list.getSelectedRow() < 0 && ! shown.empty())
            list.selectRow (0);
        if (! auditioned)
            return;
        auditioned = false;   // keep it (no restore on close)
        if (done)
            done();
        close();
    }

    ModerProcessor& processor;
    const int slot;
    const juce::Colour accent;
    std::function<void()> done;
    juce::SharedResourcePointer<PdLibrary> lib;
    std::shared_ptr<const PdLibrary::VoiceList> all;
    std::vector<const PdLibrary::Voice*> shown;
    PdSettings before;
    juce::String beforeName;
    int ampEnv = -1;
    std::array<float, 5> ampValues {};
    bool auditioned = false;
    juce::TextEditor search;
    juce::ListBox list;
    juce::TextButton loadButton { "Load" }, cancelButton { "Cancel" }, fileButton { "Load file..." };
    juce::Rectangle<int> statusArea;
};
} // namespace

void showPdBrowser (juce::Component& from, ModerProcessor& processor, int slotKey, std::function<void()> done)
{
    auto* host = dynamic_cast<OverlayHost*> (&from);
    if (host == nullptr)
        host = from.findParentComponentOfClass<OverlayHost>();
    if (host != nullptr)
        host->showOverlay (std::make_unique<Overlay> (std::make_unique<PdBrowserPanel> (processor, slotKey, std::move (done)), 1000, 680));
}

} // namespace moder
