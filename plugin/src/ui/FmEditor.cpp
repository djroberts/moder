#include "FmEditor.h"

#include "ModerLookAndFeel.h"
#include "Theme.h"
#include "Widgets.h"

#include "moder/Dx7.h"
#include "moder/Fm.h"
#include "moder/FmChip.h"
#include "moder/FmImport.h"

#include <cmath>

namespace moder
{

namespace
{
    constexpr int kOps = params::kNumFmOps;

    void drawPanel (juce::Graphics& g, juce::Rectangle<int> r, juce::Colour accent, const char* number, const juce::String& heading)
    {
        auto b = r.toFloat();
        g.setColour (theme::background);
        g.fillRoundedRectangle (b, 12.0f);
        g.setColour (theme::panelBorder);
        g.drawRoundedRectangle (b.reduced (0.5f), 12.0f, 1.0f);
        auto h = r.reduced (16, 8).removeFromTop (22);
        g.setFont (theme::font (11.0f, true));
        g.setColour (accent);
        g.drawText (number, h.removeFromLeft (25), juce::Justification::centredLeft);
        g.setColour (theme::textStrong);
        g.setFont (theme::font (12.5f, true));
        g.drawText (heading, h, juce::Justification::centredLeft);
    }

    juce::String trimmed (double v, int decimals)
    {
        auto s = juce::String (v, decimals);
        if (s.containsChar ('.'))
            s = s.trimCharactersAtEnd ("0").trimCharactersAtEnd (".");
        return s;
    }

    FmChipModel chipModelOf (int engine)
    {
        return engine == FmEditorPanel::Arcade ? FmChipModel::Arcade4 : engine == FmEditorPanel::Console ? FmChipModel::Console4
             : engine == FmEditorPanel::Pc ? FmChipModel::Pc : FmChipModel::Classic6;
    }
    bool isChip (int engine) { return engine >= FmEditorPanel::Arcade; }

    // Highest register value per chip field (the PC chip's are narrower).
    int chipMax (int engine, int field)
    {
        const bool pc = engine == FmEditorPanel::Pc;
        switch (field)
        {
            case params::FmChAr: case params::FmChD1r: return pc ? 15 : 31;
            case params::FmChD2r: return 31;
            case params::FmChRr: case params::FmChSl: case params::FmChMul: return 15;
            case params::FmChTl: return pc ? 63 : 127;
            case params::FmChKs: return pc ? 1 : 3;
            case params::FmChWave: return 7;
            default: return 127;
        }
    }

    // The routing of engine algorithm `a` (chips: with feedback fb 0..7).
    void algorithmRouting (int engine, int a, int fb, FmMatrix& mod, std::array<float, kOps>& out)
    {
        if (isChip (engine))
        {
            fmimport::ChipPatch p;
            p.model = chipModelOf (engine);
            p.algorithm = a;
            p.feedback = fb;
            fmimport::routing (p, mod, out);
        }
        else
        {
            for (auto& r : mod)
                r.fill (0.0f);
            applyFmAlgorithm (a, mod, out);
        }
    }

    juce::String msText (float ms)
    {
        if (ms >= 1000.0f)
            return trimmed (ms / 1000.0f, 2) + " s";
        return juce::String (juce::roundToInt (ms)) + " ms";
    }
}

//==============================================================================
class FmEditorPanel::Bar final : public juce::Component, public juce::SettableTooltipClient
{
public:
    Bar (Spec s, juce::Colour a) : spec (std::move (s)), accent (a)
    {
        setTooltip (spec.tip);
        setMouseCursor (spec.toggle || ! spec.choices.isEmpty() ? juce::MouseCursor::PointingHandCursor
                                                                : juce::MouseCursor::LeftRightResizeCursor);
        shown = spec.get();
    }

    void refresh()
    {
        const float v = spec.get();
        if (! juce::approximatelyEqual (v, shown))
        {
            shown = v;
            repaint();
        }
    }

    void paint (juce::Graphics& g) override
    {
        auto r = getLocalBounds().toFloat().reduced (1.0f, 2.0f);
        const bool over = isMouseOver() || dragging;
        g.setColour (theme::panel);
        g.fillRoundedRectangle (r, 7.0f);
        g.setColour (over ? accent.withAlpha (0.6f) : theme::panelBorder.darker (0.06f));
        g.drawRoundedRectangle (r, 7.0f, 1.0f);

        auto inner = r.reduced (10.0f, 0.0f);
        const float v = spec.get();
        if (spec.toggle)
        {
            const bool on = v > 0.5f;
            auto sw = inner.removeFromRight (30.0f).withSizeKeepingCentre (30.0f, 16.0f);
            g.setColour (on ? accent : theme::track);
            g.fillRoundedRectangle (sw, 8.0f);
            g.setColour (juce::Colours::white);
            g.fillEllipse (juce::Rectangle<float> (12.0f, 12.0f).withCentre ({ on ? sw.getRight() - 8.0f : sw.getX() + 8.0f, sw.getCentreY() }));
            g.setColour (theme::textStrong);
            g.setFont (theme::font (12.0f, true));
            g.drawFittedText (spec.name, inner.toNearestInt(), juce::Justification::centredLeft, 1, 0.8f);
            return;
        }
        // the value as a fill along the bottom
        const float span = juce::jmax (1.0e-6f, spec.hi - spec.lo);
        float frac = juce::jlimit (0.0f, 1.0f, (v - spec.lo) / span);
        auto line = r.reduced (8.0f, 0.0f).removeFromBottom (4.0f).translated (0.0f, -3.0f);
        g.setColour (theme::track);
        g.fillRoundedRectangle (line, 2.0f);
        if (spec.invert)
            frac = 1.0f - frac;
        if (spec.lo < 0.0f && spec.hi > 0.0f && ! spec.invert)
        {
            const float zero = line.getX() + line.getWidth() * (-spec.lo / span);
            const float at = line.getX() + line.getWidth() * frac;
            g.setColour (accent);
            g.fillRoundedRectangle (juce::Rectangle<float> (juce::jmin (zero, at), line.getY(), std::abs (at - zero) + 1.0f, line.getHeight()), 2.0f);
        }
        else
        {
            g.setColour (accent);
            g.fillRoundedRectangle (line.withWidth (juce::jmax (2.0f, line.getWidth() * frac)), 2.0f);
        }
        inner = inner.withTrimmedBottom (5.0f);
        auto valueText = spec.text ? spec.text (v) : juce::String (v, 2);
        if (dragging && spec.raw.isNotEmpty())
            valueText << "   " << spec.raw << " " << juce::String (juce::roundToInt (v));
        g.setFont (theme::font (12.0f, true));
        g.setColour (theme::textMuted);
        const float nameW = juce::jmin (inner.getWidth() * 0.55f, (float) juce::GlyphArrangement::getStringWidthInt (g.getCurrentFont(), spec.name) + 6.0f);
        g.drawFittedText (spec.name, inner.removeFromLeft (nameW).toNearestInt(), juce::Justification::centredLeft, 1, 0.8f);
        g.setColour (dragging ? accent.darker (0.2f) : theme::textStrong);
        g.setFont (theme::font (12.5f, true));
        g.drawFittedText (valueText, inner.toNearestInt(), juce::Justification::centredRight, 1, 0.7f);
        if (! spec.choices.isEmpty())
        {
            // (a list: a small chevron)
            g.setColour (theme::textMuted.withAlpha (0.6f));
            const float cx = r.getRight() - 6.0f, cy = r.getY() + 7.0f;
            juce::Path p;
            p.startNewSubPath (cx - 2.5f, cy - 1.0f);
            p.lineTo (cx, cy + 1.5f);
            p.lineTo (cx + 2.5f, cy - 1.0f);
            g.strokePath (p, juce::PathStrokeType (1.2f));
        }
    }

    void mouseEnter (const juce::MouseEvent&) override { repaint(); }
    void mouseExit (const juce::MouseEvent&) override { repaint(); }

    void mouseDown (const juce::MouseEvent& e) override
    {
        if (spec.toggle)
        {
            write (spec.get() > 0.5f ? 0.0f : 1.0f);
            return;
        }
        if (! spec.choices.isEmpty())
        {
            juce::PopupMenu m;
            const int cur = juce::roundToInt (spec.get());
            for (int i = 0; i < spec.choices.size(); ++i)
                m.addItem (i + 1, spec.choices[i], true, i == cur);
            juce::Component::SafePointer<Bar> safe (this);
            m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (this), [safe] (int id)
            {
                if (safe != nullptr && id > 0)
                    safe->write ((float) (id - 1));
            });
            return;
        }
        juce::ignoreUnused (e);
        dragging = true;
        dragStart = spec.get();
        repaint();
    }

    void mouseDrag (const juce::MouseEvent& e) override
    {
        if (! dragging)
            return;
        const float fine = e.mods.isShiftDown() ? 0.2f : 1.0f;
        const float travel = (float) (e.getDistanceFromDragStartX() - e.getDistanceFromDragStartY());
        const float dir = spec.invert ? -1.0f : 1.0f;
        const float w = juce::jmax (80.0f, (float) getWidth() * 1.2f);
        write (dragStart + dir * travel * fine * (spec.hi - spec.lo) / w);
    }

    void mouseUp (const juce::MouseEvent&) override
    {
        dragging = false;
        repaint();
    }

    void mouseDoubleClick (const juce::MouseEvent&) override
    {
        if (! spec.toggle && spec.choices.isEmpty())
            write (spec.def);
    }

    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails& w) override
    {
        if (spec.toggle)
            return;
        const float stepSize = spec.step > 0.0f ? spec.step : (spec.hi - spec.lo) / 100.0f;
        const float dir = (w.deltaY + w.deltaX) > 0.0f ? 1.0f : -1.0f;
        write (spec.get() + dir * stepSize * (spec.invert ? -1.0f : 1.0f));
    }

private:
    void write (float v)
    {
        v = juce::jlimit (spec.lo, spec.hi, v);
        if (spec.step > 0.0f)
            v = spec.lo + std::round ((v - spec.lo) / spec.step) * spec.step;
        spec.set (v);
        shown = spec.get();
        repaint();
    }

    Spec spec;
    const juce::Colour accent;
    float shown = 0.0f, dragStart = 0.0f;
    bool dragging = false;
};

//==============================================================================
class FmEditorPanel::EngineSwitch final : public juce::Component, public juce::SettableTooltipClient
{
public:
    explicit EngineSwitch (FmEditorPanel& o) : owner (o)
    {
        setTooltip ("Engine: Moder (its own operators, an A H D S R envelope each), or the same voice on the 6-op classic "
                    "engine, a 4-op arcade or console chip, or the 2/4-op PC chip: their envelopes, tables, LFO and "
                    "waveforms. Switching keeps each engine's own settings");
        setMouseCursor (juce::MouseCursor::PointingHandCursor);
    }

    void refresh()
    {
        const int e = owner.engine();
        if (e != shown)
        {
            shown = e;
            repaint();
        }
    }

    void paint (juce::Graphics& g) override
    {
        static const char* const names[] = { "MODER", "CLASSIC 6", "ARCADE 4", "CONSOLE 4", "PC 2/4" };
        auto r = getLocalBounds().toFloat().reduced (1.0f);
        g.setColour (theme::track);
        g.fillRoundedRectangle (r, r.getHeight() * 0.5f);
        const float w = r.getWidth() / (float) kNumEngines;
        for (int i = 0; i < kNumEngines; ++i)
        {
            auto seg = juce::Rectangle<float> (r.getX() + w * (float) i, r.getY(), w, r.getHeight()).reduced (2.0f);
            const bool on = i == shown;
            if (on)
            {
                g.setColour (owner.accentColour());
                g.fillRoundedRectangle (seg, seg.getHeight() * 0.5f);
            }
            else if (i == hover)
            {
                g.setColour (theme::panel);
                g.fillRoundedRectangle (seg, seg.getHeight() * 0.5f);
            }
            g.setColour (on ? juce::Colours::white : theme::textStrong);
            g.setFont (theme::font (11.5f, true));
            g.drawFittedText (names[i], seg.toNearestInt(), juce::Justification::centred, 1, 0.7f);
        }
    }

    void mouseMove (const juce::MouseEvent& e) override
    {
        const int h = segmentAt (e.position.x);
        if (h != hover)
        {
            hover = h;
            repaint();
        }
    }
    void mouseExit (const juce::MouseEvent&) override
    {
        hover = -1;
        repaint();
    }
    void mouseDown (const juce::MouseEvent& e) override
    {
        owner.setEngine (segmentAt (e.position.x));
    }

private:
    int segmentAt (float x) const
    {
        return juce::jlimit (0, kNumEngines - 1, (int) (x / juce::jmax (1.0f, (float) getWidth()) * (float) kNumEngines));
    }

    FmEditorPanel& owner;
    int shown = -1, hover = -1;
};

//==============================================================================
/** The routing as a diagram, ◀ ▶ through the engine's algorithms, feedback; Moder and 6-op: the free matrix below. */
class FmEditorPanel::Algorithm final : public juce::Component, public juce::SettableTooltipClient
{
public:
    explicit Algorithm (FmEditorPanel& o) : owner (o)
    {
        prev.setButtonText ("<");
        next.setButtonText (">");
        prev.setTooltip ("Previous algorithm ([)");
        next.setTooltip ("Next algorithm (])");
        prev.onClick = [this] { step (-1); };
        next.onClick = [this] { step (1); };
        addAndMakeVisible (prev);
        addAndMakeVisible (next);
        setTooltip ("The routing: modulators above the operators they modulate, the heard ones (carriers) on the bottom row "
                    "into OUT; a loop is feedback. Click an operator to edit it");
        matrix = std::make_unique<FmMatrixView> (owner.proc(), owner.slotKey(), owner.accentColour());
        matrix->onSelect = [this] (int op) { owner.select (op); };
        addChildComponent (*matrix);
    }

    void rebuild()
    {
        const int e = owner.engine();
        Spec fb;
        fb.name = "Feedback";
        fb.lo = 0.0f;
        fb.hi = 7.0f;
        fb.step = 1.0f;
        fb.raw = "FB";
        fb.text = [] (float v) { return juce::String (juce::roundToInt (v)); };
        fb.tip = "Feedback: the first operator modulating itself, 0 .. 7. Adds harmonics, towards a saw, then noise";
        auto& p = owner.proc();
        const int s = owner.slotKey();
        if (isChip (e))
        {
            fb.get = [&p, s] { return (float) dx7::feedbackFromCell (p.fmRoute (s, 5, 5)); };
            fb.set = [&p, s] (float v) { p.setFmRoute (s, 5, 5, dx7::feedbackCell (juce::roundToInt (v))); };
        }
        else if (e == Classic)
        {
            auto cell = [this]
            {
                const int a = owner.currentAlgorithm();
                const auto& def = fmAlgorithm (a < 0 ? 0 : a);
                return std::pair<int, int> { def.fbTo, def.fbFrom };
            };
            fb.get = [&p, s, cell] { const auto c = cell(); return (float) dx7::feedbackFromCell (p.fmRoute (s, c.first, c.second)); };
            fb.set = [&p, s, cell] (float v) { const auto c = cell(); p.setFmRoute (s, c.first, c.second, dx7::feedbackCell (juce::roundToInt (v))); };
        }
        feedback.reset();
        if (e != Moder)
        {
            feedback = std::make_unique<Bar> (fb, owner.accentColour());
            addAndMakeVisible (*feedback);
        }
        matrix->setVisible (! isChip (e));
        shownKey.clear();
        resized();
        refresh();
    }

    void refresh()
    {
        auto& p = owner.proc();
        const int s = owner.slotKey();
        std::vector<float> key;
        key.reserve (64);
        for (int t = 0; t < kOps; ++t)
            for (int f = 0; f <= kOps; ++f)
                key.push_back (p.fmRoute (s, t, f == kOps ? params::kFmOut : f));
        key.push_back ((float) owner.selectedOp());
        key.push_back ((float) owner.engine());
        if (key != shownKey)
        {
            shownKey = key;
            alg = owner.currentAlgorithm();
            repaint();
        }
        if (feedback != nullptr)
            feedback->refresh();
        if (matrix->isVisible())
        {
            matrix->selected = owner.selectedOp();
            matrix->refresh();
        }
    }

    void resized() override
    {
        auto b = getLocalBounds();
        auto top = b.removeFromTop (28);
        next.setBounds (top.removeFromRight (28).reduced (2));
        prev.setBounds (top.removeFromRight (28).reduced (2));
        auto bottom = b.removeFromBottom (matrix->isVisible() ? juce::jmin (230, b.getHeight() / 2) : 0);
        if (feedback != nullptr)
            feedback->setBounds (b.removeFromBottom (34));
        diagram = b.reduced (2, 6).toFloat();
        matrix->setBounds (bottom.withTrimmedTop (8));
    }

    void paint (juce::Graphics& g) override
    {
        const int e = owner.engine();
        auto top = getLocalBounds().removeFromTop (28).withTrimmedRight (60);
        g.setColour (theme::textStrong);
        g.setFont (theme::font (14.0f, true));
        const int n = owner.numAlgorithms();
        g.drawText (alg >= 0 ? "Algorithm " + juce::String (alg + 1) : juce::String ("Free routing"), top, juce::Justification::centredLeft);
        g.setColour (theme::textMuted);
        g.setFont (theme::font (11.0f));
        g.drawText (alg >= 0 ? "of " + juce::String (n) : (e == Moder || e == Classic ? juce::String ("edit below") : juce::String()),
                    top.withTrimmedLeft (120), juce::Justification::centredLeft);
        drawDiagram (g);
    }

    void mouseDown (const juce::MouseEvent& ev) override
    {
        for (size_t i = 0; i < boxes.size(); ++i)
            if (boxes[i].first.expanded (4.0f).contains (ev.position))
            {
                owner.select (boxes[i].second);
                return;
            }
    }

    void step (int d)
    {
        const int n = owner.numAlgorithms();
        const int cur = alg < 0 ? (d > 0 ? -1 : n) : alg;
        owner.applyAlgorithm ((cur + d + n) % n);
        refresh();
    }

private:
    void drawDiagram (juce::Graphics& g)
    {
        auto& p = owner.proc();
        const int s = owner.slotKey();
        const int cols = owner.numShownOps();
        std::vector<int> ops;
        for (int c = 0; c < cols; ++c)
            ops.push_back (owner.opOfColumn (c));
        auto mod = [&p, s] (int to, int from) { return p.fmRoute (s, to, from); };

        // depth: carriers 0, a modulator one above the deepest operator it modulates (downward edges only)
        std::array<int, kOps> depth {};
        for (int pass = 0; pass < kOps; ++pass)
            for (int from : ops)
                for (int to : ops)
                    if (to != from && to < from && mod (to, from) > 0.0f)
                        depth[(size_t) from] = juce::jmax (depth[(size_t) from], juce::jmin (kOps - 1, depth[(size_t) to] + 1));
        int rows = 1;
        for (int o : ops)
            rows = juce::jmax (rows, depth[(size_t) o] + 1);

        auto area = diagram.withTrimmedBottom (22.0f);
        const float rowH = juce::jmin (100.0f, area.getHeight() / (float) rows);
        area = area.withSizeKeepingCentre (area.getWidth(), rowH * (float) rows);
        const float box = juce::jlimit (22.0f, 44.0f, juce::jmin (rowH * 0.62f, area.getWidth() / (float) (cols + 1) * 0.8f));
        std::array<juce::Rectangle<float>, kOps> at {};
        std::array<float, kOps> xOf {};
        for (int d = 0; d < rows; ++d)
        {
            std::vector<int> row;
            for (int o : ops)
                if (depth[(size_t) o] == d)
                    row.push_back (o);
            if (d > 0)   // under-the-targets order, so the lines don't cross much
            {
                std::stable_sort (row.begin(), row.end(), [&] (int a, int b)
                {
                    auto meanX = [&] (int from)
                    {
                        float sum = 0.0f;
                        int k = 0;
                        for (int to : ops)
                            if (to < from && mod (to, from) > 0.0f && depth[(size_t) to] < d)
                            {
                                sum += xOf[(size_t) to];
                                ++k;
                            }
                        return k > 0 ? sum / (float) k : 0.0f;
                    };
                    return meanX (a) < meanX (b);
                });
            }
            const float y = area.getBottom() - rowH * ((float) d + 0.5f);
            const float slotW = area.getWidth() / (float) row.size();
            for (size_t i = 0; i < row.size(); ++i)
            {
                const float x = area.getX() + slotW * ((float) i + 0.5f);
                xOf[(size_t) row[i]] = x;
                at[(size_t) row[i]] = juce::Rectangle<float> (box, box).withCentre ({ x, y });
            }
        }

        const auto acc = owner.accentColour();
        // modulation lines
        g.setColour (theme::textMuted.withAlpha (0.7f));
        for (int from : ops)
            for (int to : ops)
            {
                if (to == from || mod (to, from) <= 0.0f)
                    continue;
                const auto a = at[(size_t) from], b = at[(size_t) to];
                juce::Path line;
                if (to < from && depth[(size_t) to] < depth[(size_t) from])
                {
                    line.startNewSubPath (a.getCentreX(), a.getBottom());
                    line.lineTo (b.getCentreX(), b.getY());
                    g.strokePath (line, juce::PathStrokeType (1.6f));
                }
                else
                {
                    // a backward or sideways modulation (free routing): a dashed curve
                    line.startNewSubPath (a.getRight(), a.getCentreY());
                    line.quadraticTo ((a.getRight() + b.getX()) * 0.5f, juce::jmin (a.getY(), b.getY()) - box * 0.6f, b.getX(), b.getCentreY());
                    juce::Path dashed;
                    const float dashes[] = { 4.0f, 3.0f };
                    juce::PathStrokeType (1.2f).createDashedStroke (dashed, line, dashes, 2);
                    g.fillPath (dashed);
                }
            }
        // carriers into OUT
        const float busY = diagram.getBottom() - 8.0f;
        float busL = 1.0e9f, busR = -1.0e9f;
        for (int o : ops)
            if (p.fmRoute (s, o, params::kFmOut) > 0.0f)
            {
                const auto b = at[(size_t) o];
                g.drawLine (b.getCentreX(), b.getBottom(), b.getCentreX(), busY, 1.6f);
                busL = juce::jmin (busL, b.getCentreX());
                busR = juce::jmax (busR, b.getCentreX());
            }
        if (busR >= busL)
        {
            g.drawLine (busL, busY, busR, busY, 1.6f);
            g.setColour (acc);
            g.setFont (theme::font (10.0f, true));
            g.drawText ("OUT", juce::Rectangle<float> (40.0f, 14.0f).withCentre ({ (busL + busR) * 0.5f, busY + 1.0f }).translated (0.0f, -9.0f),
                        juce::Justification::centred);
        }
        // boxes, feedback loops
        boxes.clear();
        for (int o : ops)
        {
            const auto b = at[(size_t) o];
            boxes.push_back ({ b, o });
            const bool sel = o == owner.selectedOp();
            const bool used = owner.heard (o) || owner.modulates (o);
            if (mod (o, o) > 0.0f)
            {
                juce::Path loop;
                loop.startNewSubPath (b.getCentreX(), b.getY());
                loop.cubicTo (b.getCentreX(), b.getY() - box * 0.45f, b.getRight() + box * 0.4f, b.getY() - box * 0.45f, b.getRight() + box * 0.4f, b.getCentreY());
                loop.lineTo (b.getRight(), b.getCentreY());
                g.setColour (acc.withAlpha (0.8f));
                g.strokePath (loop, juce::PathStrokeType (1.4f));
            }
            g.setColour (sel ? acc : theme::panel);
            g.fillRoundedRectangle (b, 7.0f);
            g.setColour (sel ? acc.darker (0.2f) : (owner.heard (o) ? acc.withAlpha (0.8f) : theme::panelBorder.darker (0.2f)));
            g.drawRoundedRectangle (b, 7.0f, sel ? 2.0f : 1.4f);
            g.setColour (sel ? juce::Colours::white : theme::textStrong.withAlpha (used ? 1.0f : 0.35f));
            g.setFont (theme::font (box * 0.42f, true));
            g.drawText (owner.opLabel (o), b, juce::Justification::centred);
        }
    }

    FmEditorPanel& owner;
    juce::TextButton prev, next;
    std::unique_ptr<Bar> feedback;
    std::unique_ptr<FmMatrixView> matrix;
    juce::Rectangle<float> diagram;
    std::vector<std::pair<juce::Rectangle<float>, int>> boxes;
    std::vector<float> shownKey;
    int alg = -1;
};

//==============================================================================
namespace
{
    // An envelope's shape for drawing: x 0..1 (key up at releaseX), level 0..1 (1 = full), plus where its stages end.
    struct Shape
    {
        std::vector<juce::Point<float>> pts;
        float releaseX = 0.7f;
        // chips: sample indices (ms) of the stage ends; Moder: the stage times
        float attackEnd = 0.0f, knee = 0.0f, held = 0.0f, releaseEnd = 0.0f, kneeLevel = 1.0f, heldLevel = 1.0f;
        float msPerX = 1.0f, releaseMsPerX = 1.0f;
    };

    Shape moderShape (ModerProcessor& p, int s, int op)
    {
        const float a = p.fmValue (s, op, params::FmAttack), h = p.fmValue (s, op, params::FmHold),
                    d = p.fmValue (s, op, params::FmDecay), su = p.fmValue (s, op, params::FmSustain),
                    r = p.fmValue (s, op, params::FmRelease);
        Shape sh;
        const float held = juce::jmax (300.0f, (a + h + d) * 1.35f);
        const float rel = juce::jmax (200.0f, r * 1.1f);
        constexpr float split = 0.7f;
        auto hx = [&] (float t) { return t / held * split; };
        auto rx = [&] (float t) { return split + t / rel * (1.0f - split); };
        sh.pts = { { 0.0f, 0.0f }, { hx (a), 1.0f }, { hx (a + h), 1.0f }, { hx (a + h + d), su }, { split, su }, { rx (r), 0.0f }, { 1.0f, 0.0f } };
        sh.releaseX = split;
        sh.attackEnd = hx (a);
        sh.held = hx (a + h);
        sh.knee = hx (a + h + d);
        sh.kneeLevel = su;
        sh.releaseEnd = rx (r);
        sh.msPerX = held / split;
        sh.releaseMsPerX = rel / (1.0f - split);
        return sh;
    }

    Shape chipShape (ModerProcessor& p, int s, int op, FmChipModel model)
    {
        const auto c = p.chipFields (s, op);
        constexpr double rate = 1000.0;   // one step per ms
        const int kc = fmchip::keyCode (60);
        auto run = [&] (int heldMs, int releaseMs, std::vector<float>& out)
        {
            fmchip::Envelope e;
            e.init (c, model, kc, rate, false);
            out.resize ((size_t) (heldMs + releaseMs));
            for (int i = 0; i < heldMs + releaseMs; ++i)
            {
                if (i == heldMs)
                    e.keyOff();
                out[(size_t) i] = (float) juce::jmin (1023, e.process());
            }
        };
        std::vector<float> att;
        run (4000, 0, att);
        const int slAtt = (c.sl & 15) == 15 ? 0x3e0 : (c.sl & 15) << 5;
        int attackEnd = 0, knee = -1;
        for (int i = 0; i < (int) att.size(); ++i)
            if (att[(size_t) i] <= 0.5f) { attackEnd = i; break; }
            else if (i == (int) att.size() - 1) attackEnd = (int) att.size();
        for (int i = attackEnd; i < (int) att.size(); ++i)
            if (att[(size_t) i] >= (float) slAtt - 0.5f) { knee = i; break; }
        if (knee < 0)
            knee = (int) att.size();
        const int held = juce::jlimit (300, 4000, juce::jmax (knee, attackEnd) * 2 + 150);
        std::vector<float> full;
        run (held, 3000, full);
        int relEnd = held + 3000;
        for (int i = held; i < (int) full.size(); ++i)
            if (full[(size_t) i] >= 1000.0f) { relEnd = i; break; }
        const int relShown = juce::jlimit (200, 3000, (int) ((float) (relEnd - held) * 1.15f) + 20);

        Shape sh;
        constexpr float split = 0.7f;
        auto xOf = [&] (int i) { return i < held ? (float) i / (float) held * split : split + (float) (i - held) / (float) relShown * (1.0f - split); };
        const int total = held + relShown;
        const int stepN = juce::jmax (1, total / 360);
        for (int i = 0; i < total; i += stepN)
            sh.pts.push_back ({ xOf (i), 1.0f - full[(size_t) juce::jmin (i, (int) full.size() - 1)] / 1023.0f });
        sh.pts.push_back ({ 1.0f, 1.0f - full[(size_t) juce::jmin (total, (int) full.size() - 1)] / 1023.0f });
        sh.releaseX = split;
        sh.attackEnd = xOf (juce::jmin (attackEnd, held));
        sh.knee = xOf (juce::jmin (knee, held));
        sh.kneeLevel = 1.0f - (float) slAtt / 1023.0f;
        sh.heldLevel = 1.0f - full[(size_t) (held - 1)] / 1023.0f;
        sh.releaseEnd = xOf (juce::jmin (relEnd, total));
        sh.msPerX = (float) held / split;
        sh.releaseMsPerX = (float) relShown / (1.0f - split);
        return sh;
    }

    juce::Path shapePath (const Shape& sh, juce::Rectangle<float> r)
    {
        juce::Path path;
        for (size_t i = 0; i < sh.pts.size(); ++i)
        {
            const juce::Point<float> q { r.getX() + r.getWidth() * sh.pts[i].x, r.getBottom() - r.getHeight() * sh.pts[i].y };
            if (i == 0)
                path.startNewSubPath (q);
            else
                path.lineTo (q);
        }
        return path;
    }

    void fillShape (juce::Graphics& g, const juce::Path& path, juce::Rectangle<float> r, juce::Colour c, float stroke)
    {
        juce::Path fill (path);
        fill.lineTo (r.getRight(), r.getBottom());
        fill.lineTo (r.getX(), r.getBottom());
        fill.closeSubPath();
        g.setGradientFill (juce::ColourGradient (c.withAlpha (0.25f), 0.0f, r.getY(), c.withAlpha (0.03f), 0.0f, r.getBottom(), false));
        g.fillPath (fill);
        g.setColour (c);
        g.strokePath (path, juce::PathStrokeType (stroke, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    }

    // What changes an operator's envelope picture (to recompute only then).
    std::vector<float> envelopeKey (ModerProcessor& p, int s, int op, int engine)
    {
        std::vector<float> k { (float) engine };
        if (engine == FmEditorPanel::Moder)
            for (int f : { params::FmAttack, params::FmHold, params::FmDecay, params::FmSustain, params::FmRelease })
                k.push_back (p.fmValue (s, op, f));
        else if (engine == FmEditorPanel::Classic)
            for (int f = params::FmDxR1; f <= params::FmDxL4; ++f)
                k.push_back (p.fmValue (s, op, f));
        else
            for (int f : { params::FmChAr, params::FmChD1r, params::FmChD2r, params::FmChRr, params::FmChSl, params::FmChKs,
                           params::FmChSsg, params::FmChSus })
                k.push_back (p.fmValue (s, op, f));
        return k;
    }
}

//==============================================================================
/** One column per operator: number and role, ratio, level (drag), its envelope. Click selects. */
class FmEditorPanel::Operators final : public juce::Component, public juce::SettableTooltipClient
{
public:
    explicit Operators (FmEditorPanel& o) : owner (o)
    {
        setTooltip ("The operators: click one to edit it, drag its level bar to set its level "
                    "(a carrier's volume, a modulator's brightness)");
    }

    void rebuild()
    {
        cols.clear();
        for (int c = 0; c < owner.numShownOps(); ++c)
        {
            Column col;
            col.op = owner.opOfColumn (c);
            col.level = owner.levelSpec (col.op);
            cols.push_back (std::move (col));
        }
        shownSel = -2;
        refresh();
        repaint();
    }

    void refresh()
    {
        auto& p = owner.proc();
        const int s = owner.slotKey(), e = owner.engine();
        bool dirty = owner.selectedOp() != shownSel;
        shownSel = owner.selectedOp();
        for (auto& c : cols)
        {
            auto key = envelopeKey (p, s, c.op, e);
            key.push_back (c.level.get());
            key.push_back (owner.heard (c.op) ? 1.0f : 0.0f);
            key.push_back (owner.modulates (c.op) ? 1.0f : 0.0f);
            const auto ratio = owner.ratioText (c.op);
            if (key != c.key || ratio != c.ratio)
            {
                c.key = key;
                c.ratio = ratio;
                if (e == Moder)
                    c.shape = moderShape (p, s, c.op);
                else if (isChip (e))
                    c.shape = chipShape (p, s, c.op, chipModelOf (e));
                dirty = true;
            }
        }
        if (dirty)
            repaint();
    }

    void paint (juce::Graphics& g) override
    {
        const auto acc = owner.accentColour();
        auto& p = owner.proc();
        const int s = owner.slotKey();
        for (size_t i = 0; i < cols.size(); ++i)
        {
            const auto& c = cols[i];
            const auto r = columnBounds ((int) i);
            const bool sel = c.op == owner.selectedOp();
            g.setColour (sel ? acc.withAlpha (0.10f) : theme::panel);
            g.fillRoundedRectangle (r, 9.0f);
            g.setColour (sel ? acc : theme::panelBorder.darker (0.05f));
            g.drawRoundedRectangle (r.reduced (0.5f), 9.0f, sel ? 2.0f : 1.0f);

            auto in = r.reduced (10.0f, 8.0f);
            auto head = in.removeFromTop (16.0f);
            g.setColour (sel ? acc.darker (0.3f) : theme::textStrong);
            g.setFont (theme::font (12.0f, true));
            g.drawText ("OP " + owner.opLabel (c.op), head, juce::Justification::centredLeft);
            const bool heard = owner.heard (c.op), mods = owner.modulates (c.op);
            g.setColour (heard ? acc : theme::textMuted);
            g.setFont (theme::font (9.5f, true));
            g.drawText (heard ? "CARRIER" : mods ? "MOD" : "OFF", head, juce::Justification::centredRight);

            auto ratio = in.removeFromTop (24.0f);
            g.setColour (theme::textStrong);
            g.setFont (theme::font (17.0f, true));
            g.drawFittedText (c.ratio, ratio.toNearestInt(), juce::Justification::centredLeft, 1, 0.7f);

            // level
            const auto lv = levelBounds ((int) i);
            const float span = juce::jmax (1.0e-6f, c.level.hi - c.level.lo);
            float frac = juce::jlimit (0.0f, 1.0f, (c.level.get() - c.level.lo) / span);
            if (c.level.invert)
                frac = 1.0f - frac;
            auto track = lv.withSizeKeepingCentre (lv.getWidth(), 6.0f);
            g.setColour (theme::track);
            g.fillRoundedRectangle (track, 3.0f);
            g.setColour (acc);
            g.fillRoundedRectangle (track.withWidth (juce::jmax (3.0f, track.getWidth() * frac)), 3.0f);
            g.setColour (theme::textMuted);
            g.setFont (theme::font (10.0f, true));
            g.drawText (c.level.text ? c.level.text (c.level.get()) : juce::String(), lv.translated (0.0f, -11.0f), juce::Justification::centredRight);
            g.drawText ("LEVEL", lv.translated (0.0f, -11.0f), juce::Justification::centredLeft);

            // envelope
            auto env = in.withTrimmedTop (lv.getBottom() - in.getY() + 6.0f);
            if (env.getHeight() > 12.0f)
            {
                const auto col = sel ? theme::env : theme::env.withAlpha (0.7f);
                if (owner.engine() == Classic)
                {
                    std::array<std::uint8_t, 4> rates {}, levels {};
                    for (int k = 0; k < 4; ++k)
                    {
                        rates[(size_t) k] = (std::uint8_t) juce::jlimit (0, 99, juce::roundToInt (p.fmValue (s, c.op, params::FmDxR1 + k)));
                        levels[(size_t) k] = (std::uint8_t) juce::jlimit (0, 99, juce::roundToInt (p.fmValue (s, c.op, params::FmDxL1 + k)));
                    }
                    fillShape (g, dxui::envelopePath (env, rates, levels), env, col, 1.4f);
                }
                else if (! c.shape.pts.empty())
                    fillShape (g, shapePath (c.shape, env), env, col, 1.4f);
            }
        }
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        dragCol = -1;
        for (int i = 0; i < (int) cols.size(); ++i)
            if (columnBounds (i).contains (e.position))
            {
                owner.select (cols[(size_t) i].op);
                if (levelBounds (i).expanded (0.0f, 8.0f).contains (e.position))
                {
                    dragCol = i;
                    dragStart = cols[(size_t) i].level.get();
                }
                return;
            }
    }

    void mouseDrag (const juce::MouseEvent& e) override
    {
        if (dragCol < 0)
            return;
        auto& spec = cols[(size_t) dragCol].level;
        const float w = juce::jmax (40.0f, levelBounds (dragCol).getWidth());
        const float fine = e.mods.isShiftDown() ? 0.2f : 1.0f;
        float v = dragStart + (spec.invert ? -1.0f : 1.0f) * (float) e.getDistanceFromDragStartX() * fine * (spec.hi - spec.lo) / w;
        v = juce::jlimit (spec.lo, spec.hi, v);
        if (spec.step > 0.0f)
            v = spec.lo + std::round ((v - spec.lo) / spec.step) * spec.step;
        spec.set (v);
        refresh();
    }

    void mouseUp (const juce::MouseEvent&) override { dragCol = -1; }

private:
    struct Column
    {
        int op = 0;
        Spec level;
        std::vector<float> key;
        juce::String ratio;
        Shape shape;
    };

    juce::Rectangle<float> columnBounds (int i) const
    {
        const int n = juce::jmax (1, (int) cols.size());
        const float gap = 8.0f;
        const float w = juce::jmin (220.0f, ((float) getWidth() - gap * (float) (n - 1)) / (float) n);
        return { (w + gap) * (float) i, 0.0f, w, (float) getHeight() };
    }
    juce::Rectangle<float> levelBounds (int i) const
    {
        auto in = columnBounds (i).reduced (10.0f, 8.0f);
        return { in.getX(), in.getY() + 16.0f + 24.0f + 16.0f, in.getWidth(), 10.0f };
    }

    FmEditorPanel& owner;
    std::vector<Column> cols;
    int shownSel = -2, dragCol = -1;
    float dragStart = 0.0f;
};

//==============================================================================
/** The selected operator's envelope with handles for the engine's own stages (Moder and the chips). */
class FmEditorPanel::Envelope final : public juce::Component, public juce::SettableTooltipClient
{
public:
    explicit Envelope (FmEditorPanel& o) : owner (o) {}

    void rebuild()
    {
        key.clear();
        const int e = owner.engine();
        if (e == Moder)
            setTooltip ("Envelope: drag 1 (attack) and 2 (hold) sideways, 3 sideways for the decay and up / down for the "
                        "sustain level, 4 sideways for the release. Double-click a handle to reset it");
        else if (e == Pc)
            setTooltip ("Envelope: drag 1 sideways (attack), 2 sideways for the decay and up / down for the sustain level, "
                        "4 sideways for the release. Sustain off: the sound keeps fading while the key is held");
        else
            setTooltip ("Envelope: drag 1 sideways (attack), 2 sideways for the decay and up / down for the sustain level, "
                        "3 up / down for how fast it keeps fading while held (top: it holds), 4 sideways for the release. "
                        "Double-click a handle to reset it");
        refresh();
    }

    void refresh()
    {
        auto& p = owner.proc();
        const int s = owner.slotKey(), op = owner.selectedOp(), e = owner.engine();
        auto k = envelopeKey (p, s, op, e);
        k.push_back ((float) op);
        if (k == key)
            return;
        key = k;
        shape = e == Moder ? moderShape (p, s, op) : chipShape (p, s, op, chipModelOf (e));
        repaint();
    }

    void paint (juce::Graphics& g) override
    {
        const auto r = area();
        g.setColour (theme::panel);
        g.fillRoundedRectangle (getLocalBounds().toFloat(), 9.0f);
        g.setColour (theme::grid);
        for (int i = 1; i < 4; ++i)
            g.drawHorizontalLine ((int) (r.getY() + r.getHeight() * (float) i / 4.0f), r.getX(), r.getRight());
        const float rx = r.getX() + r.getWidth() * shape.releaseX;
        g.setColour (theme::textMuted.withAlpha (0.35f));
        g.drawVerticalLine ((int) rx, r.getY(), r.getBottom());
        g.setFont (theme::font (9.5f, true));
        g.drawText ("KEY UP", juce::Rectangle<float> (rx + 4.0f, r.getY(), 60.0f, 12.0f), juce::Justification::topLeft);
        if (! shape.pts.empty())
            fillShape (g, shapePath (shape, r), r, theme::env, 2.0f);
        const auto hs = handles();
        for (size_t i = 0; i < hs.size(); ++i)
        {
            const auto c = pos (hs[i]);
            const bool hot = (int) i == hover || (int) i == dragging;
            const float d = hot ? 13.0f : 10.0f;
            g.setColour (theme::panel);
            g.fillEllipse (juce::Rectangle<float> (d, d).withCentre (c));
            g.setColour (theme::env);
            g.drawEllipse (juce::Rectangle<float> (d, d).withCentre (c), 1.8f);
            g.setColour (theme::textMuted);
            g.setFont (theme::font (10.0f, true));
            g.drawText (juce::String (hs[i].number), juce::Rectangle<float> (14.0f, 12.0f).withCentre (c.translated (0.0f, c.y > r.getCentreY() ? -13.0f : 13.0f)),
                        juce::Justification::centred);
        }
        // the readout: plain words, the engine's own values while dragging
        auto bottom = getLocalBounds().reduced (12, 4).removeFromBottom (16);
        const int which = dragging >= 0 ? dragging : hover;
        g.setFont (theme::font (11.5f, which >= 0));
        g.setColour (which >= 0 ? theme::textStrong : theme::textMuted);
        g.drawText (which >= 0 ? readout (hs[(size_t) which], dragging >= 0) : summary(), bottom, juce::Justification::centredLeft);
    }

    void mouseMove (const juce::MouseEvent& e) override
    {
        const int h = handleAt (e.position);
        if (h != hover)
        {
            hover = h;
            setMouseCursor (h >= 0 ? juce::MouseCursor::DraggingHandCursor : juce::MouseCursor::NormalCursor);
            repaint();
        }
    }
    void mouseExit (const juce::MouseEvent&) override
    {
        hover = -1;
        repaint();
    }
    void mouseDown (const juce::MouseEvent& e) override
    {
        dragging = handleAt (e.position);
        if (dragging >= 0)
        {
            const auto h = handles()[(size_t) dragging];
            startX = h.xField >= 0 ? value (h.xField) : 0.0f;
            startY = h.yField >= 0 ? value (h.yField) : 0.0f;
        }
        repaint();
    }
    void mouseDrag (const juce::MouseEvent& e) override
    {
        if (dragging < 0)
            return;
        const auto h = handles()[(size_t) dragging];
        const float fine = e.mods.isShiftDown() ? 0.25f : 1.0f;
        const float dx = (float) e.getDistanceFromDragStartX() * fine, dy = (float) e.getDistanceFromDragStartY() * fine;
        const auto r = area();
        const bool moder = owner.engine() == Moder;
        if (h.xField >= 0)
        {
            if (moder)   // times: twice as long per 60 px
                write (h.xField, juce::jmax (0.0f, (startX + 5.0f) * std::exp2 (dx / 60.0f) - 5.0f));
            else         // rates: right = slower
                write (h.xField, startX - dx * (float) (chipMax (owner.engine(), h.xField) + 1) / juce::jmax (60.0f, r.getWidth() * 0.5f));
        }
        if (h.yField >= 0)
        {
            if (moder)
                write (h.yField, startY - dy / juce::jmax (20.0f, r.getHeight()));
            else if (h.yField == params::FmChSl)   // down = lower sustain level (more attenuation)
                write (h.yField, startY + dy * 16.0f / juce::jmax (20.0f, r.getHeight()));
            else                                   // decay 2: down = fades faster
                write (h.yField, startY + dy * 32.0f / juce::jmax (20.0f, r.getHeight() * 0.7f));
        }
        refresh();
    }
    void mouseUp (const juce::MouseEvent&) override
    {
        dragging = -1;
        repaint();
    }
    void mouseDoubleClick (const juce::MouseEvent& e) override
    {
        const int i = handleAt (e.position);
        if (i < 0)
            return;
        const auto h = handles()[(size_t) i];
        auto& p = owner.proc();
        const int op = owner.selectedOp();
        for (int f : { h.xField, h.yField })
            if (f >= 0)
                p.setFmValue (owner.slotKey(), op, f, p.fmDefault (op, f));
        refresh();
    }

private:
    struct Handle
    {
        int number;
        float x, y;            // shape coordinates
        int xField = -1, yField = -1;
    };

    juce::Rectangle<float> area() const { return getLocalBounds().toFloat().reduced (14.0f, 10.0f).withTrimmedBottom (16.0f); }
    juce::Point<float> pos (const Handle& h) const
    {
        const auto r = area();
        return { r.getX() + r.getWidth() * h.x, r.getBottom() - r.getHeight() * h.y };
    }

    std::vector<Handle> handles() const
    {
        const int e = owner.engine();
        if (e == Moder)
            return { { 1, shape.attackEnd, 1.0f, params::FmAttack, -1 },
                     { 2, shape.held, 1.0f, params::FmHold, -1 },
                     { 3, shape.knee, shape.kneeLevel, params::FmDecay, params::FmSustain },
                     { 4, shape.releaseEnd, 0.0f, params::FmRelease, -1 } };
        std::vector<Handle> h { { 1, shape.attackEnd, 1.0f, params::FmChAr, -1 },
                                { 2, shape.knee, juce::jmax (0.0f, shape.kneeLevel), params::FmChD1r, params::FmChSl } };
        if (e != Pc)
            h.push_back ({ 3, shape.releaseX, shape.heldLevel, -1, params::FmChD2r });
        h.push_back ({ 4, shape.releaseEnd, 0.0f, params::FmChRr, -1 });
        return h;
    }

    int handleAt (juce::Point<float> p) const
    {
        const auto hs = handles();
        int best = -1;
        float bestD = 14.0f;
        for (size_t i = 0; i < hs.size(); ++i)
        {
            const float d = pos (hs[i]).getDistanceFrom (p);
            if (d < bestD)
            {
                bestD = d;
                best = (int) i;
            }
        }
        return best;
    }

    float value (int field) const { return owner.proc().fmValue (owner.slotKey(), owner.selectedOp(), field); }
    void write (int field, float v)
    {
        auto& p = owner.proc();
        if (owner.engine() == Moder)
        {
            auto& t = p.fmField (field);
            const auto range = t.getNormalisableRange();
            v = juce::jlimit (range.start, range.end, v);
        }
        else
            v = (float) juce::jlimit (0, chipMax (owner.engine(), field), juce::roundToInt (v));
        p.setFmValue (owner.slotKey(), owner.selectedOp(), field, v);
    }

    juce::String fieldText (int field) const
    {
        auto& t = owner.proc().fmField (field);
        return t.getText (t.convertTo0to1 (value (field)), 0);
    }

    juce::String readout (const Handle& h, bool withRaw) const
    {
        const int e = owner.engine();
        if (e == Moder)
        {
            static const char* const names[] = { "", "Attack", "Hold", "Decay", "Release" };
            juce::String s = juce::String (names[h.number]) + " " + fieldText (h.xField);
            if (h.yField >= 0)
                s << ",  sustain " << fieldText (h.yField);
            return s;
        }
        auto raw = [this, withRaw] (const char* name, int field)
        {
            return withRaw ? juce::String ("   (") + name + " " + juce::String (juce::roundToInt (value (field))) + ")" : juce::String();
        };
        const float heldMs = shape.msPerX * shape.releaseX;
        switch (h.number)
        {
            case 1: return "Attack " + msText (shape.attackEnd * shape.msPerX) + raw ("AR", params::FmChAr);
            case 2: return "Decay " + msText (juce::jmax (0.0f, (shape.knee - shape.attackEnd) * shape.msPerX))
                           + (shape.knee >= shape.releaseX - 1.0e-4f && heldMs >= 3999.0f ? juce::String ("+") : juce::String())
                           + " to " + fieldText (params::FmChSl) + raw ("D1R", params::FmChD1r) + raw ("SL", params::FmChSl);
            case 3: return (value (params::FmChD2r) < 0.5f ? juce::String ("Holds while the key is down")
                                                           : juce::String ("Keeps fading while held"))
                           + raw ("D2R", params::FmChD2r);
            default: return "Release " + msText (juce::jmax (0.0f, (shape.releaseEnd - shape.releaseX) * shape.releaseMsPerX))
                            + raw ("RR", params::FmChRr);
        }
    }

    juce::String summary() const
    {
        const int e = owner.engine();
        if (e == Moder)
            return "A " + fieldText (params::FmAttack) + "   H " + fieldText (params::FmHold) + "   D " + fieldText (params::FmDecay)
                   + "   S " + fieldText (params::FmSustain) + "   R " + fieldText (params::FmRelease);
        return "Attack " + msText (shape.attackEnd * shape.msPerX) + "   Sustain " + fieldText (params::FmChSl) + "   Release "
               + msText (juce::jmax (0.0f, (shape.releaseEnd - shape.releaseX) * shape.releaseMsPerX)) + "     drag the handles";
    }

    FmEditorPanel& owner;
    Shape shape;
    std::vector<float> key;
    int hover = -1, dragging = -1;
    float startX = 0.0f, startY = 0.0f;
};

//==============================================================================
FmEditorPanel::FmEditorPanel (ModerProcessor& p, int slotKey, int op)
    : processor (p), slot (slotKey), accent (ui::slotAccent (slotKey)), selected (juce::jlimit (0, kOps - 1, op))
{
    setWantsKeyboardFocus (true);
    pill = std::make_unique<DxVoicePill> (processor, slot, accent);
    addAndMakeVisible (*pill);
    engineSwitch = std::make_unique<EngineSwitch> (*this);
    addAndMakeVisible (*engineSwitch);
    {
        Spec c = voiceSpec (params::FmvChCharacter, "Chip character",
                            "Chip character: the output clipped and quantised as the chip's own converter does (grit, a little noise)");
        character = std::make_unique<Bar> (c, accent);
        addChildComponent (*character);
    }
    algorithm = std::make_unique<Algorithm> (*this);
    addAndMakeVisible (*algorithm);
    operators = std::make_unique<Operators> (*this);
    addAndMakeVisible (*operators);
    envelope = std::make_unique<Envelope> (*this);
    addChildComponent (*envelope);
    moreButton.setClickingTogglesState (true);
    moreButton.setTooltip ("More settings of this operator (key scaling, inharmonic detune, ...)");
    moreButton.onClick = [this]
    {
        showMore = moreButton.getToggleState();
        rebuild();
    };
    addAndMakeVisible (moreButton);
    closeButton.onClick = [this] { close(); };
    addAndMakeVisible (closeButton);
    rebuild();
    startTimerHz (30);
}

FmEditorPanel::~FmEditorPanel() { stopTimer(); }

void FmEditorPanel::opened() { grabKeyboardFocus(); }

int FmEditorPanel::engine() const
{
    if (! processor.fmIsDx (slot))
        return Moder;
    return 1 + (int) processor.fmModel (slot);
}

void FmEditorPanel::setEngine (int e)
{
    if (e == engine())
        return;
    if (e == Moder)
        processor.leaveDxMode (slot);
    else
        processor.setFmModel (slot, static_cast<FmChipModel> (e - 1));
    // a chip plays only its own algorithms: a routing made on another engine snaps to one
    if (isChip (e) && currentAlgorithm() < 0)
        applyAlgorithm (e == Pc ? 0 : 4);
    timerCallback();
}

int FmEditorPanel::numShownOps() const
{
    const int e = engine();
    if (! isChip (e))
        return kOps;
    if (e == Pc)
    {
        // the 2-op algorithms leave operators 3 and 4 out of the routing
        bool four = false;
        for (int o : { 2, 3 })
        {
            four = four || processor.fmRoute (slot, o, params::kFmOut) > 0.0f;
            for (int t = 0; t < kOps; ++t)
                four = four || processor.fmRoute (slot, t, o) > 0.0f || processor.fmRoute (slot, o, t) > 0.0f;
        }
        return four ? 4 : 2;
    }
    return 4;
}

int FmEditorPanel::opOfColumn (int c) const { return isChip (engine()) ? fmimport::engineOp (c) : c; }

int FmEditorPanel::columnOfOp (int op) const
{
    for (int c = 0; c < numShownOps(); ++c)
        if (opOfColumn (c) == op)
            return c;
    return -1;
}

juce::String FmEditorPanel::opLabel (int op) const
{
    return juce::String (isChip (engine()) ? 6 - op : op + 1);
}

bool FmEditorPanel::heard (int op) const { return processor.fmRoute (slot, op, params::kFmOut) > 0.0f; }

bool FmEditorPanel::modulates (int op) const
{
    for (int t = 0; t < kOps; ++t)
        if (t != op && processor.fmRoute (slot, t, op) > 0.0f)
            return true;
    return false;
}

void FmEditorPanel::select (int op)
{
    if (columnOfOp (op) < 0)
        op = opOfColumn (0);
    if (op == selected)
        return;
    selected = op;
    rebuild();
}

int FmEditorPanel::numAlgorithms() const
{
    const int e = engine();
    return e == Pc ? 6 : isChip (e) ? 8 : params::kNumFmAlgorithms;
}

int FmEditorPanel::currentAlgorithm() const
{
    const int e = engine();
    FmMatrix cur {};
    std::array<float, kOps> curOut {};
    for (int t = 0; t < kOps; ++t)
    {
        for (int f = 0; f < kOps; ++f)
            cur[(size_t) t][(size_t) f] = processor.fmRoute (slot, t, f);
        curOut[(size_t) t] = processor.fmRoute (slot, t, params::kFmOut);
    }
    int best = -1, bestScore = -1;
    for (int a = 0; a < numAlgorithms(); ++a)
    {
        FmMatrix mod {};
        std::array<float, kOps> out {};
        algorithmRouting (e, a, 0, mod, out);
        bool same = true;
        for (int t = 0; t < kOps && same; ++t)
        {
            same = (out[(size_t) t] > 0.0f) == (curOut[(size_t) t] > 0.0f);
            for (int f = t + 1; f < kOps && same; ++f)   // (downward modulations; feedback compared below)
                same = (mod[(size_t) t][(size_t) f] > 0.0f) == (cur[(size_t) t][(size_t) f] > 0.0f);
        }
        if (! same)
            continue;
        int score = 1;
        if (! isChip (e))
        {
            const auto& alg = fmAlgorithm (a);
            if (cur[alg.fbTo][alg.fbFrom] > 0.0f)
                score += 2;
        }
        if (a == lastAlgorithm)
            score += 1;
        if (score > bestScore)
        {
            bestScore = score;
            best = a;
        }
    }
    if (best >= 0)
        lastAlgorithm = best;
    return best;
}

void FmEditorPanel::applyAlgorithm (int a)
{
    const int e = engine();
    if (isChip (e))
    {
        const int fb = dx7::feedbackFromCell (processor.fmRoute (slot, 5, 5));
        FmMatrix mod {};
        std::array<float, kOps> out {};
        algorithmRouting (e, a, fb, mod, out);
        for (int t = 0; t < kOps; ++t)
        {
            for (int f = 0; f < kOps; ++f)
                processor.setFmRoute (slot, t, f, mod[(size_t) t][(size_t) f]);
            processor.setFmRoute (slot, t, params::kFmOut, out[(size_t) t]);
        }
        // the operators the algorithm uses play, the others stay off
        const int n = e == Pc && a < 2 ? 2 : 4;
        for (int i = 0; i < kOps; ++i)
            processor.setFmValue (slot, i, params::FmLevel, i >= kOps - n ? 1.0f : 0.0f);
    }
    else
    {
        int fb = -1;
        if (e == Classic)
        {
            const int cur = currentAlgorithm();
            const auto& old = fmAlgorithm (cur < 0 ? 0 : cur);
            fb = dx7::feedbackFromCell (processor.fmRoute (slot, old.fbTo, old.fbFrom));
        }
        processor.applyFmPreset (slot, a);
        if (fb >= 0)
        {
            const auto& now = fmAlgorithm (a);
            processor.setFmRoute (slot, now.fbTo, now.fbFrom, dx7::feedbackCell (fb));
        }
    }
    lastAlgorithm = a;
    timerCallback();
}

juce::String FmEditorPanel::ratioText (int op) const
{
    const int e = engine();
    if (isChip (e))
    {
        const auto c = processor.chipFields (slot, op);
        double r = fmchip::mulRatio (chipModelOf (e), c.mul);
        if (e == Arcade)
            r *= fmchip::dt2Ratio (c.dt2);
        return juce::String::charToString (0x00d7) + trimmed (r, 2);
    }
    if (processor.fmValue (slot, op, params::FmFixed) > 0.5f)
        return trimmed (processor.fmValue (slot, op, params::FmFixedHz), 1) + " Hz";
    return juce::String::charToString (0x00d7)
           + trimmed (params::fmRatio (processor.fmValue (slot, op, params::FmCoarse), processor.fmValue (slot, op, params::FmFine)), 2);
}

FmEditorPanel::Spec FmEditorPanel::opSpec (int op, int field, const juce::String& name, const juce::String& tip, const juce::String& raw)
{
    auto& t = processor.fmField (field);
    Spec s;
    s.name = name;
    s.tip = tip;
    s.raw = raw;
    auto& p = processor;
    const int sl = slot;
    s.get = [&p, sl, op, field] { return p.fmValue (sl, op, field); };
    s.set = [&p, sl, op, field] (float v) { p.setFmValue (sl, op, field, v); };
    const auto range = t.getNormalisableRange();
    s.lo = range.start;
    s.hi = range.end;
    s.step = range.interval;
    s.def = processor.fmDefault (op, field);
    if (dynamic_cast<juce::AudioParameterBool*> (&t) != nullptr)
        s.toggle = true;
    else if (auto* c = dynamic_cast<juce::AudioParameterChoice*> (&t))
        s.choices = c->choices;
    if (field >= params::FmChAr && field <= params::FmChVib)
        s.hi = juce::jmin (s.hi, (float) chipMax (engine(), field));
    s.text = [&t] (float v) { return t.getText (t.convertTo0to1 (v), 0); };
    return s;
}

FmEditorPanel::Spec FmEditorPanel::voiceSpec (int field, const juce::String& name, const juce::String& tip, const juce::String& raw)
{
    auto& t = processor.fmVoiceField (field);
    Spec s;
    s.name = name;
    s.tip = tip;
    s.raw = raw;
    auto& p = processor;
    const int sl = slot;
    s.get = [&p, sl, field] { return p.fmVoiceValue (sl, field); };
    s.set = [&p, sl, field] (float v) { p.setFmVoiceValue (sl, field, v); };
    const auto range = t.getNormalisableRange();
    s.lo = range.start;
    s.hi = range.end;
    s.step = range.interval;
    s.def = processor.fmVoiceDefault (field);
    if (dynamic_cast<juce::AudioParameterBool*> (&t) != nullptr)
        s.toggle = true;
    else if (auto* c = dynamic_cast<juce::AudioParameterChoice*> (&t))
        s.choices = c->choices;
    s.text = [&t] (float v) { return t.getText (t.convertTo0to1 (v), 0); };
    return s;
}

FmEditorPanel::Spec FmEditorPanel::levelSpec (int op)
{
    const int e = engine();
    if (e == Moder)
        return opSpec (op, params::FmLevel, "Level", "Output level: a carrier's volume, a modulator's brightness. Mod matrix destination");
    if (e == Classic)
    {
        auto s = opSpec (op, params::FmDxOut, "Level", "Output level, about 0.75 dB per step: a carrier's volume, a modulator's brightness", "OUT");
        s.text = [] (float v) { return juce::String (juce::roundToInt (v)); };
        return s;
    }
    auto s = opSpec (op, params::FmChTl, "Level", "Level (the chip's total level, an attenuation in 0.75 dB steps): a carrier's volume, "
                                                  "a modulator's brightness", "TL");
    s.invert = true;
    return s;
}

std::vector<FmEditorPanel::Spec> FmEditorPanel::opSpecs (int op, bool more)
{
    std::vector<Spec> v;
    const int e = engine();
    auto add = [&] (int f, const char* name, const char* tip, const char* raw = "") { v.push_back (opSpec (op, f, name, tip, raw)); };
    if (e == Moder || e == Classic)
    {
        if (! more)
        {
            add (params::FmCoarse, "Ratio", "Frequency ratio to the note (0 = 0.5). Whole numbers: harmonic; others: bells, metal");
            add (params::FmFine, "Fine", "Fine ratio: adds up to +99 % of the ratio (inharmonic, bell-like)");
            add (params::FmFixed, "Fixed pitch", "The operator plays Hz whatever the note (drums, formants, metallic noise)");
            add (params::FmFixedHz, "Hz", "Fixed frequency, used while Fixed pitch is on");
            if (e == Moder)
                add (params::FmDetune, "Detune", "Detune in cents on top of the ratio (slow beating against the other operators)");
            else
                add (params::FmDxDetune, "Detune", "Detune, -7 .. +7: small steps (beats at about the same rate across the keyboard)", "DET");
            v.push_back (levelSpec (op));
            if (e == Moder)
            {
                add (params::FmVelocity, "Velocity", "How much note velocity scales this operator's level");
                add (params::FmKeyScale, "Key track", "Level across the keyboard from C4: + = quieter up high (darker as a modulator)");
            }
            else
            {
                add (params::FmDxVel, "Velocity", "Key velocity sensitivity, 0 .. 7 (soft notes quieter)", "VEL");
                add (params::FmDxRateScale, "Env key track", "Higher notes run this operator's envelope faster, 0 .. 7", "RS");
                add (params::FmDxAms, "Tremolo", "How much the voice tremolo (LFO amp depth) moves this operator, 0 .. 3", "AMS");
            }
        }
        else if (e == Classic)
        {
            add (params::FmDxBreak, "Key split", "The key where the level key tracking below and above starts", "BP");
            add (params::FmDxLeftDepth, "Below: depth", "Level change below the split", "LD");
            add (params::FmDxLeftCurve, "Below: curve", "Shape of the level change below the split", "LC");
            add (params::FmDxRightDepth, "Above: depth", "Level change above the split", "RD");
            add (params::FmDxRightCurve, "Above: curve", "Shape of the level change above the split", "RC");
        }
        return v;
    }
    if (! more)
    {
        add (params::FmChMul, "Ratio", "Frequency multiple of the note (0 = x0.5)", "MUL");
        if (e == Pc)
            add (params::FmChWave, "Wave", "Waveform: sine, half sine, abs sine, pulse sine, alternating, camel, square, log saw", "WS");
        else
            add (params::FmChDt1, "Detune", "A small offset that grows up the keyboard (the chip's detune table)", "DT1");
        v.push_back (levelSpec (op));
        add (params::FmChAm, "Tremolo", "The chip LFO's tremolo on this operator", "AM");
        if (e == Pc)
        {
            add (params::FmChVib, "Vibrato", "The chip's vibrato on this operator", "VIB");
            add (params::FmChSus, "Sustain", "Hold at the sustain level while the key is down (off: keeps fading)", "EG");
        }
        if (e == Console)
            add (params::FmChSsg, "Loop", "Looping envelope: repeating, alternating or holding decay shapes", "SSG");
        add (params::FmChKs, "Env key track", "Higher notes run the envelope faster", e == Pc ? "KSR" : "KS");
    }
    else
    {
        if (e == Arcade)
            add (params::FmChDt2, "Inharmonic", "Coarse inharmonic ratio steps (x1, x1.41, x1.57, x1.73)", "DT2");
        if (e == Pc)
            add (params::FmChKsl, "Level key track", "Quieter up the keyboard: 0, 1.5, 3, 6 dB per octave", "KSL");
    }
    return v;
}

std::vector<FmEditorPanel::Spec> FmEditorPanel::voiceSpecs()
{
    std::vector<Spec> v;
    auto add = [&] (int f, const char* name, const char* tip, const char* raw = "") { v.push_back (voiceSpec (f, name, tip, raw)); };
    switch (engine())
    {
        case Classic:
            add (params::FmvLfoPmd, "Vibrato", "Vibrato depth (the voice LFO on pitch)", "PMD");
            add (params::FmvLfoAmd, "Tremolo", "Tremolo depth (the voice LFO on level; per operator: Tremolo)", "AMD");
            add (params::FmvLfoSpeed, "LFO speed", "Speed of the vibrato / tremolo LFO", "SPD");
            add (params::FmvLfoDelay, "LFO delay", "The LFO fades in after key down", "DLY");
            add (params::FmvLfoWave, "LFO wave", "The LFO's waveform");
            add (params::FmvPitchModSens, "Vibrato range", "How far the vibrato reaches, 0 .. 7", "PMS");
            add (params::FmvLfoSync, "LFO restarts", "Restart the LFO on every note");
            add (params::FmvTranspose, "Transpose", "Transpose the voice in semitones");
            break;
        case Arcade:
            add (params::FmvChPmd, "Vibrato", "Vibrato depth (the chip LFO on pitch)", "PMD");
            add (params::FmvChAmd, "Tremolo", "Tremolo depth (operators with Tremolo on)", "AMD");
            add (params::FmvChLfoFreq, "LFO speed", "Speed of the chip LFO (about 0.008 .. 53 Hz)", "LFRQ");
            add (params::FmvChLfoWave, "LFO wave", "The chip LFO's waveform", "W");
            add (params::FmvChPms, "Vibrato range", "How far the vibrato reaches, 0 .. 7", "PMS");
            add (params::FmvChAms, "Tremolo range", "How deep the tremolo reaches, 0 .. 3", "AMS");
            add (params::FmvTranspose, "Transpose", "Transpose the voice in semitones");
            break;
        case Console:
        {
            add (params::FmvChLfoOn, "LFO", "The chip LFO on (vibrato and tremolo)");
            auto rate = voiceSpec (params::FmvChLfoFreq, "LFO speed", "The chip LFO's speed", "LFO");
            rate.hi = 7.0f;
            rate.step = 1.0f;
            rate.text = [] (float x)
            {
                static const char* const hz[] = { "3.98 Hz", "5.56 Hz", "6.02 Hz", "6.37 Hz", "6.88 Hz", "9.63 Hz", "48.1 Hz", "72.2 Hz" };
                return juce::String (hz[juce::jlimit (0, 7, juce::roundToInt (x))]);
            };
            v.push_back (rate);
            add (params::FmvChPms, "Vibrato", "Vibrato depth, 0 .. 7", "PMS");
            add (params::FmvChAms, "Tremolo", "Tremolo depth, 0 .. 3 (operators with Tremolo on)", "AMS");
            add (params::FmvTranspose, "Transpose", "Transpose the voice in semitones");
            break;
        }
        case Pc:
            add (params::FmvChDeepVib, "Deep vibrato", "Vibrato 14 cents instead of 7 (operators with Vibrato on)");
            add (params::FmvChDeepAm, "Deep tremolo", "Tremolo 4.8 dB instead of 1 dB (operators with Tremolo on)");
            add (params::FmvTranspose, "Transpose", "Transpose the voice in semitones");
            break;
        default:
            break;
    }
    return v;
}

void FmEditorPanel::rebuild()
{
    const int e = engine();
    if (columnOfOp (selected) < 0)
        selected = opOfColumn (0);
    shownEngine = e;
    shownOps = numShownOps();

    opBars.clear();
    for (auto& s : opSpecs (selected, false))
        opBars.push_back (std::make_unique<Bar> (s, accent));
    if (showMore)
        for (auto& s : opSpecs (selected, true))
            opBars.push_back (std::make_unique<Bar> (s, accent));
    for (auto& b : opBars)
        addAndMakeVisible (*b);
    const bool hasMore = ! opSpecs (selected, true).empty();
    moreButton.setVisible (hasMore);
    moreButton.setButtonText (showMore ? "LESS" : "MORE");
    moreButton.setToggleState (showMore, juce::dontSendNotification);

    voiceBars.clear();
    for (auto& s : voiceSpecs())
        voiceBars.push_back (std::make_unique<Bar> (s, accent));
    for (auto& b : voiceBars)
        addAndMakeVisible (*b);

    character->setVisible (isChip (e));
    envelope->setVisible (e == Moder || isChip (e));
    dxEnvelope.reset();
    pitchEnvelope.reset();
    if (e == Classic)
    {
        dxEnvelope = std::make_unique<DxEnvelopeEditor> (processor, slot, selected, theme::env);
        addAndMakeVisible (*dxEnvelope);
        pitchEnvelope = std::make_unique<DxEnvelopeEditor> (processor, slot, -1, theme::pitch);
        addAndMakeVisible (*pitchEnvelope);
    }
    envelope->rebuild();
    algorithm->rebuild();
    operators->rebuild();
    pill->refresh();
    engineSwitch->refresh();
    character->refresh();
    resized();
    repaint();
}

void FmEditorPanel::timerCallback()
{
    if (engine() != shownEngine || numShownOps() != shownOps)
    {
        rebuild();
        return;
    }
    pill->refresh();
    engineSwitch->refresh();
    character->refresh();
    algorithm->refresh();
    operators->refresh();
    if (envelope->isVisible())
        envelope->refresh();
    if (dxEnvelope != nullptr)
        dxEnvelope->refresh();
    if (pitchEnvelope != nullptr)
        pitchEnvelope->refresh();
    for (auto& b : opBars)
        b->refresh();
    for (auto& b : voiceBars)
        b->refresh();
}

bool FmEditorPanel::keyPressed (const juce::KeyPress& key)
{
    if (key == juce::KeyPress::escapeKey)
    {
        close();
        return true;
    }
    if (key == juce::KeyPress::leftKey || key == juce::KeyPress::rightKey)
    {
        const int n = numShownOps();
        const int c = juce::jmax (0, columnOfOp (selected));
        select (opOfColumn ((c + (key == juce::KeyPress::rightKey ? 1 : n - 1)) % n));
        return true;
    }
    if (key.getTextCharacter() == '[' || key.getTextCharacter() == ']')
    {
        algorithm->step (key.getTextCharacter() == ']' ? 1 : -1);
        return true;
    }
    return false;
}

void FmEditorPanel::paint (juce::Graphics& g)
{
    ModerLookAndFeel::drawCard (g, getLocalBounds().toFloat());
    auto top = headerArea;
    g.setColour (theme::textStrong);
    g.setFont (theme::font (20.0f, true));
    g.drawText ("FM", top.removeFromLeft (52), juce::Justification::centredLeft);

    const int e = engine();
    static const char* const engineNames[] = { "Moder", "6-op Classic", "4-op Arcade", "4-op Console", "2/4-op PC" };
    drawPanel (g, algorithmPanel, accent, "01", "ALGORITHM");
    drawPanel (g, operatorsPanel, accent, "02", juce::String ("OPERATORS  ") + engineNames[e]);
    drawPanel (g, operatorPanel, accent, "03", "OPERATOR " + opLabel (selected)
                                                   + (heard (selected) ? "  CARRIER" : modulates (selected) ? "  MODULATOR" : "  NOT ROUTED"));
    drawPanel (g, voicePanel, accent, "04", "VOICE");
    if (e == Moder)
    {
        g.setColour (theme::textMuted);
        g.setFont (theme::font (12.0f));
        g.drawFittedText ("Moder's own operators: each has its own A H D S R envelope, and the slot's FM Amount and Feedback "
                          "knobs scale the routing. Pick another engine above for the classic or a chip's envelopes, LFO and "
                          "waveforms, or load a voice from the FM library.",
                          voiceBarsArea, juce::Justification::centredLeft, 3);
    }
}

void FmEditorPanel::layoutBars (std::vector<std::unique_ptr<Bar>>& bars, juce::Rectangle<int> r)
{
    if (bars.empty())
        return;
    constexpr int h = 34, gap = 8;
    const int cols = juce::jlimit (1, (int) bars.size(), (r.getWidth() + gap) / (150 + gap));
    const int w = (r.getWidth() - gap * (cols - 1)) / cols;
    for (size_t i = 0; i < bars.size(); ++i)
    {
        const int c = (int) i % cols, row = (int) i / cols;
        bars[i]->setBounds (r.getX() + c * (w + gap), r.getY() + row * (h + 4), w, h);
    }
}

void FmEditorPanel::resized()
{
    auto b = getLocalBounds().reduced (20, 14);
    auto h = b.removeFromTop (40);
    headerArea = h;
    closeButton.setBounds (h.removeFromRight (36).withSizeKeepingCentre (32, 32));
    h.removeFromLeft (52);
    pill->setBounds (h.removeFromLeft (juce::jmin (280, h.getWidth() / 4)).withSizeKeepingCentre (juce::jmin (280, h.getWidth() / 4), 32));
    h.removeFromLeft (16);
    h.removeFromRight (12);
    character->setBounds (h.removeFromRight (170).withSizeKeepingCentre (170, 34));
    h.removeFromRight (16);
    engineSwitch->setBounds (h.withSizeKeepingCentre (juce::jmin (560, h.getWidth()), 32));
    b.removeFromTop (12);

    algorithmPanel = b.removeFromLeft (juce::jlimit (300, 400, b.getWidth() * 3 / 10));
    b.removeFromLeft (12);
    algorithm->setBounds (algorithmPanel.reduced (14, 10).withTrimmedTop (28));

    operatorsPanel = b.removeFromTop (juce::jlimit (130, 170, b.getHeight() / 4));
    operators->setBounds (operatorsPanel.reduced (14, 10).withTrimmedTop (28));
    b.removeFromTop (12);

    const int e = engine();
    const int voiceRows = juce::jmax (1, ((int) voiceBars.size() + 3) / 4);
    voicePanel = b.removeFromBottom (juce::jmax (e == Classic ? 150 : 90, 50 + voiceRows * 38));
    b.removeFromBottom (12);
    operatorPanel = b;

    auto op = operatorPanel.reduced (14, 10);
    moreButton.setBounds (op.getRight() - 70, op.getY(), 70, 24);
    op.removeFromTop (30);
    const int barRows = juce::jmax (1, ((int) opBars.size() + 3) / 4);
    auto bars = op.removeFromBottom (juce::jmin (op.getHeight() / 2, barRows * 38));
    op.removeFromBottom (8);
    envelopeArea = op;
    barsArea = bars;
    envelope->setBounds (envelopeArea);
    if (dxEnvelope != nullptr)
        dxEnvelope->setBounds (envelopeArea);
    layoutBars (opBars, barsArea);

    auto v = voicePanel.reduced (14, 10).withTrimmedTop (30);
    if (pitchEnvelope != nullptr)
    {
        pitchEnvelope->setBounds (v.removeFromRight (juce::jmin (320, v.getWidth() / 3)).withTrimmedTop (-24));
        v.removeFromRight (12);
    }
    voiceBarsArea = v;
    layoutBars (voiceBars, v);
}

void showFmEditor (juce::Component& from, ModerProcessor& processor, int slotKey, int op)
{
    if (auto* host = from.findParentComponentOfClass<OverlayHost>())
        host->showView (std::make_unique<FmEditorPanel> (processor, slotKey, op));
}

} // namespace moder
