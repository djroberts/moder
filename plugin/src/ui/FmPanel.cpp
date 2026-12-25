#include "FmPanel.h"
#include "DxBrowser.h"
#include "FmEditor.h"
#include "Theme.h"

#include "moder/Fm.h"
#include "moder/FmChip.h"

namespace moder
{

//==============================================================================
DxEnvelopeEditor::DxEnvelopeEditor (ModerProcessor& p, int s, int o, juce::Colour a)
    : processor (p), slot (s), op (o), accent (a)
{
    setTooltip (juce::String (op < 0 ? "Pitch envelope (50 = no change)" : "Envelope")
                + ": drag a handle up / down for its level, left / right for its rate (right = slower). "
                  "1-3 run from key down, the curve holds at 3, 4 is the release. Double-click a handle to reset it");
    shownValues.fill (-1);
}

int DxEnvelopeEditor::field (bool rate, int i) const
{
    if (op < 0)
        return (rate ? params::FmvPitchR1 : params::FmvPitchL1) + i;
    return (rate ? params::FmDxR1 : params::FmDxL1) + i;
}

float DxEnvelopeEditor::get (int f) const { return op < 0 ? processor.fmVoiceValue (slot, f) : processor.fmValue (slot, op, f); }

void DxEnvelopeEditor::set (int f, float v)
{
    if (op < 0)
        processor.setFmVoiceValue (slot, f, v);
    else
        processor.setFmValue (slot, op, f, v);
}

float DxEnvelopeEditor::defaultOf (int f) const { return op < 0 ? processor.fmVoiceDefault (f) : processor.fmDefault (op, f); }

std::array<std::uint8_t, 4> DxEnvelopeEditor::rates() const
{
    std::array<std::uint8_t, 4> r {};
    for (int i = 0; i < 4; ++i)
        r[(size_t) i] = (std::uint8_t) juce::jlimit (0, 99, juce::roundToInt (get (field (true, i))));
    return r;
}

std::array<std::uint8_t, 4> DxEnvelopeEditor::levels() const
{
    std::array<std::uint8_t, 4> l {};
    for (int i = 0; i < 4; ++i)
        l[(size_t) i] = (std::uint8_t) juce::jlimit (0, 99, juce::roundToInt (get (field (false, i))));
    return l;
}

juce::Rectangle<float> DxEnvelopeEditor::curveArea() const
{
    return getLocalBounds().toFloat().reduced (12.0f, 8.0f).withTrimmedTop (14.0f).withTrimmedBottom (16.0f);
}

std::array<juce::Point<float>, 5> DxEnvelopeEditor::handles() const
{
    std::array<juce::Point<float>, 5> pts;
    dxui::envelopePath (curveArea(), rates(), levels(), &pts);
    return pts;
}

int DxEnvelopeEditor::handleAt (juce::Point<float> p) const
{
    const auto pts = handles();
    int best = -1;
    float bestD = 12.0f;
    for (int i = 1; i <= 4; ++i)
    {
        const float d = pts[(size_t) i].getDistanceFrom (p);
        if (d < bestD)
        {
            bestD = d;
            best = i;
        }
    }
    return best;
}

void DxEnvelopeEditor::refresh()
{
    std::array<int, 8> v {};
    const auto r = rates(), l = levels();
    for (int i = 0; i < 4; ++i)
    {
        v[(size_t) i] = r[(size_t) i];
        v[(size_t) i + 4] = l[(size_t) i];
    }
    if (v != shownValues)
    {
        shownValues = v;
        repaint();
    }
}

void DxEnvelopeEditor::paint (juce::Graphics& g)
{
    const auto area = curveArea();
    const auto r = rates(), l = levels();
    g.setColour (theme::textMuted);
    g.setFont (theme::font (10.5f, true));
    g.drawText (op < 0 ? "PITCH ENVELOPE" : "ENVELOPE", getLocalBounds().reduced (12, 4), juce::Justification::topLeft);

    // grid
    g.setColour (theme::grid);
    for (int i = 1; i < 4; ++i)
        g.drawHorizontalLine ((int) (area.getY() + area.getHeight() * (float) i / 4.0f), area.getX(), area.getRight());

    std::array<juce::Point<float>, 5> pts;
    const auto path = dxui::envelopePath (area, r, l, &pts);
    juce::Path fill (path);
    fill.lineTo (area.getRight(), area.getBottom());
    fill.lineTo (area.getX(), area.getBottom());
    fill.closeSubPath();
    g.setGradientFill (juce::ColourGradient (accent.withAlpha (0.25f), 0.0f, area.getY(), accent.withAlpha (0.03f), 0.0f, area.getBottom(), false));
    g.fillPath (fill);
    g.setColour (accent);
    g.strokePath (path, juce::PathStrokeType (1.8f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    for (int i = 1; i <= 4; ++i)
    {
        const auto c = pts[(size_t) i];
        const bool hot = i == hover || i == dragging;
        g.setColour (theme::panel);
        g.fillEllipse (juce::Rectangle<float> (hot ? 11.0f : 9.0f, hot ? 11.0f : 9.0f).withCentre (c));
        g.setColour (accent);
        g.drawEllipse (juce::Rectangle<float> (hot ? 11.0f : 9.0f, hot ? 11.0f : 9.0f).withCentre (c), 1.6f);
        g.setColour (theme::textMuted);
        g.setFont (theme::font (10.0f, true));
        g.drawText (juce::String (i), juce::Rectangle<float> (14.0f, 12.0f).withCentre (c.translated (0.0f, c.y > area.getCentreY() ? -12.0f : 12.0f)),
                    juce::Justification::centred);
    }

    // values
    g.setColour (theme::textMuted);
    g.setFont (theme::font (10.5f));
    juce::String rt = "R", lt = "L";
    for (int i = 0; i < 4; ++i)
    {
        rt << " " << juce::String (r[(size_t) i]);
        lt << " " << juce::String (l[(size_t) i]);
    }
    auto bottom = getLocalBounds().reduced (12, 3).removeFromBottom (14);
    if (dragging > 0)
    {
        g.setColour (theme::textStrong);
        g.drawText ("Rate " + juce::String (dragging) + ": " + juce::String (r[(size_t) dragging - 1]) + "   Level " + juce::String (dragging) + ": "
                        + juce::String (l[(size_t) dragging - 1]),
                    bottom, juce::Justification::centredLeft);
    }
    else
        g.drawText (rt + "     " + lt, bottom, juce::Justification::centredLeft);
}

void DxEnvelopeEditor::mouseMove (const juce::MouseEvent& e)
{
    const int h = handleAt (e.position);
    if (h != hover)
    {
        hover = h;
        setMouseCursor (h > 0 ? juce::MouseCursor::DraggingHandCursor : juce::MouseCursor::NormalCursor);
        repaint();
    }
}

void DxEnvelopeEditor::mouseExit (const juce::MouseEvent&)
{
    hover = -1;
    repaint();
}

void DxEnvelopeEditor::mouseDown (const juce::MouseEvent& e)
{
    dragging = handleAt (e.position);
    if (dragging > 0)
    {
        dragRate = rates()[(size_t) dragging - 1];
        dragLevel = levels()[(size_t) dragging - 1];
    }
    repaint();
}

void DxEnvelopeEditor::mouseDrag (const juce::MouseEvent& e)
{
    if (dragging <= 0)
        return;
    const float fine = e.mods.isShiftDown() ? 0.25f : 1.0f;
    const auto area = curveArea();
    const int rate = juce::jlimit (0, 99, dragRate - juce::roundToInt ((float) e.getDistanceFromDragStartX() * fine * 99.0f / juce::jmax (40.0f, area.getWidth() * 0.6f)));
    const int level = juce::jlimit (0, 99, dragLevel - juce::roundToInt ((float) e.getDistanceFromDragStartY() * fine * 99.0f / juce::jmax (20.0f, area.getHeight())));
    set (field (true, dragging - 1), (float) rate);
    set (field (false, dragging - 1), (float) level);
    refresh();
}

void DxEnvelopeEditor::mouseUp (const juce::MouseEvent&)
{
    dragging = -1;
    repaint();
}

void DxEnvelopeEditor::mouseDoubleClick (const juce::MouseEvent& e)
{
    const int h = handleAt (e.position);
    if (h <= 0)
        return;
    set (field (true, h - 1), defaultOf (field (true, h - 1)));
    set (field (false, h - 1), defaultOf (field (false, h - 1)));
    refresh();
}

//==============================================================================
DxVoicePill::DxVoicePill (ModerProcessor& p, int s, juce::Colour a) : processor (p), slot (s), accent (a)
{
    setMouseCursor (juce::MouseCursor::PointingHandCursor);
    setTooltip ("FM voice: click to browse your FM library (loading a voice turns voice mode on). "
                "Right-click: engine model (6-op, 4-op, PC chip), chip character, leave voice mode");
}

void DxVoicePill::refresh()
{
    const auto name = processor.fmVoiceName (slot);
    const bool dx = processor.fmIsDx (slot);
    const int model = dx ? (int) processor.fmModel (slot) : 0;
    if (name != shownName || dx != shownDx || model != shownModel)
    {
        shownName = name;
        shownDx = dx;
        shownModel = model;
        repaint();
    }
}

void DxVoicePill::paint (juce::Graphics& g)
{
    auto r = getLocalBounds().toFloat().reduced (1.0f);
    const float rad = r.getHeight() * 0.5f;
    const bool over = isMouseOver (true);
    const juce::Colour dx (0xff19b39a);
    g.setColour (over ? dx.withAlpha (0.10f) : theme::panel);
    g.fillRoundedRectangle (r, rad);
    g.setColour (over ? dx.withAlpha (0.8f) : (shownDx ? dx.withAlpha (0.55f) : theme::panelBorder.darker (0.05f)));
    g.drawRoundedRectangle (r, rad, 1.2f);

    const auto label = shownDx ? params::fmModelShort[shownModel] : juce::String ("FM");
    auto chip = r.removeFromLeft (shownDx && shownModel > 0 ? 72.0f : 44.0f).reduced (5.0f, 5.0f);
    g.setColour (dx);
    g.fillRoundedRectangle (chip, chip.getHeight() * 0.5f);
    g.setColour (juce::Colours::white);
    g.setFont (theme::font (10.5f, true));
    g.drawFittedText (label, chip.toNearestInt(), juce::Justification::centred, 1, 0.7f);

    auto chev = r.removeFromRight (24.0f);
    const float cx = chev.getCentreX(), cy = chev.getCentreY();
    juce::Path chevron;
    chevron.startNewSubPath (cx - 3.5f, cy - 1.5f);
    chevron.lineTo (cx, cy + 2.0f);
    chevron.lineTo (cx + 3.5f, cy - 1.5f);
    g.setColour (dx);
    g.strokePath (chevron, { 1.6f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded });

    r.removeFromLeft (4.0f);
    const bool named = shownDx && shownName.isNotEmpty();
    g.setColour (named ? theme::textStrong : theme::textMuted);
    g.setFont (named ? juce::Font (juce::FontOptions (juce::Font::getDefaultMonospacedFontName(), 13.0f, juce::Font::bold)) : theme::font (12.0f, true));
    g.drawFittedText (named ? shownName : shownDx ? juce::String ("FM voice (edited)") : juce::String ("Load FM voice..."), r.toNearestInt(),
                      juce::Justification::centredLeft, 1, 0.8f);
}

void DxVoicePill::mouseUp (const juce::MouseEvent& e)
{
    if (! getLocalBounds().contains (e.getPosition()))
        return;
    if (! e.mods.isPopupMenu())
    {
        juce::SharedResourcePointer<DxLibrary> lib;
        if (lib->hasFolder())
            showDxBrowser (*this, processor, slot);
        else
            showSettings (*this);
        return;
    }
    const bool dx = processor.fmIsDx (slot);
    const auto model = processor.fmModel (slot);
    const auto voiceOn = [this] (int f) { return processor.fmVoiceValue (slot, f) > 0.5f; };
    juce::PopupMenu m;
    m.addItem (1, "Browse FM voices...");
    m.addItem (2, "Leave voice mode", dx);
    m.addSeparator();
    // the engine model: the same voice on another chip's envelopes, tables and waveforms
    juce::PopupMenu models;
    for (int i = 0; i < params::fmModels.size(); ++i)
        models.addItem (100 + i, params::fmModels[i], true, dx && (int) model == i);   // (picking one also enters voice mode)
    m.addSubMenu (dx ? "Engine model" : "Voice mode: engine model", models);
    const bool chip = dx && model != moder::FmChipModel::Classic6;
    m.addItem (4, "Chip output character (clip + DAC)", chip, chip && voiceOn (params::FmvChCharacter));
    if (chip && model == moder::FmChipModel::Arcade4)
    {
        juce::PopupMenu w;
        const int cur = juce::roundToInt (processor.fmVoiceValue (slot, params::FmvChLfoWave));
        for (int i = 0; i < params::chipLfoWaves.size(); ++i)
            w.addItem (200 + i, params::chipLfoWaves[i], true, cur == i);
        m.addSubMenu ("Chip LFO wave", w);
    }
    if (chip && model == moder::FmChipModel::Console4)
    {
        juce::PopupMenu r;
        static const char* const rates[] = { "3.98 Hz", "5.56 Hz", "6.02 Hz", "6.37 Hz", "6.88 Hz", "9.63 Hz", "48.1 Hz", "72.2 Hz" };
        const bool on = voiceOn (params::FmvChLfoOn);
        const int cur = juce::roundToInt (processor.fmVoiceValue (slot, params::FmvChLfoFreq)) & 7;
        r.addItem (300, "Off", true, ! on);
        for (int i = 0; i < 8; ++i)
            r.addItem (301 + i, rates[i], true, on && cur == i);
        m.addSubMenu ("Chip LFO rate", r);
    }
    if (chip && model == moder::FmChipModel::Pc)
    {
        m.addItem (5, "Deep tremolo (4.8 dB)", true, voiceOn (params::FmvChDeepAm));
        m.addItem (6, "Deep vibrato (14 cents)", true, voiceOn (params::FmvChDeepVib));
    }
    m.addSeparator();
    m.addItem (3, "Settings...");
    juce::Component::SafePointer<DxVoicePill> safe (this);
    m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (this), [safe] (int id)
    {
        if (safe == nullptr)
            return;
        auto& p = safe->processor;
        const int s = safe->slot;
        auto toggle = [&p, s] (int f) { p.setFmVoiceValue (s, f, p.fmVoiceValue (s, f) > 0.5f ? 0.0f : 1.0f); };
        if (id == 1)
            showDxBrowser (*safe, p, s);
        else if (id == 2)
            p.leaveDxMode (s);
        else if (id == 3)
            showSettings (*safe);
        else if (id == 4)
            toggle (params::FmvChCharacter);
        else if (id == 5)
            toggle (params::FmvChDeepAm);
        else if (id == 6)
            toggle (params::FmvChDeepVib);
        else if (id >= 100 && id < 100 + params::fmModels.size())
            p.setFmModel (s, static_cast<moder::FmChipModel> (id - 100));
        else if (id >= 200 && id < 204)
            p.setFmVoiceValue (s, params::FmvChLfoWave, (float) (id - 200));
        else if (id == 300)
            p.setFmVoiceValue (s, params::FmvChLfoOn, 0.0f);
        else if (id > 300 && id <= 308)
        {
            p.setFmVoiceValue (s, params::FmvChLfoOn, 1.0f);
            p.setFmVoiceValue (s, params::FmvChLfoFreq, (float) (id - 301));
        }
        safe->refresh();
    });
}

//==============================================================================
FmMatrixView::FmMatrixView (ModerProcessor& p, int s, juce::Colour a)
    : processor (p), slot (s), accent (a)
{
    setTooltip ("Routing: each row is an operator, each column what it modulates; OUT = how much of it is heard. "
                "The diagonal is self-feedback. Drag a cell to set it, double-click to toggle; click a row number to edit the operator");
}

void FmMatrixView::refresh()
{
    constexpr int n = params::kNumFmOps;
    std::array<float, n * (n + 2)> v {};
    for (int r = 0; r < n; ++r)
    {
        for (int c = 0; c <= n; ++c)
            v[(size_t) (r * (n + 2) + c)] = processor.fmRoute (slot, c == n ? r : c, c == n ? params::kFmOut : r);
        v[(size_t) (r * (n + 2) + n + 1)] = processor.fmValue (slot, r, params::FmLevel);
    }
    if (v != shown)
    {
        shown = v;
        repaint();
    }
}

// Rows = modulator (from), columns 0..5 = target (to), column 6 = OUT; plus a label column and a header row.
juce::Rectangle<float> FmMatrixView::grid() const
{
    auto b = getLocalBounds().toFloat().reduced (8.0f, 6.0f);
    b.removeFromTop (16.0f);   // title
    return b;
}

juce::Rectangle<float> FmMatrixView::cellBounds (int row, int col) const
{
    const auto g = grid();
    const float labelW = 20.0f, outGap = 6.0f;
    const float cw = (g.getWidth() - labelW - outGap) / (float) (params::kNumFmOps + 1);
    const float ch = g.getHeight() / (float) (params::kNumFmOps + 1);
    const float x = g.getX() + labelW + cw * (float) col + (col == params::kFmOut ? outGap : 0.0f);
    const float y = g.getY() + ch * (float) (row + 1);
    if (col < 0)
        return { g.getX(), y, labelW, ch };
    if (row < 0)
        return { x, g.getY(), cw, ch };
    return { x, y, cw, ch };
}

FmMatrixView::Hit FmMatrixView::cellAt (juce::Point<float> p) const
{
    for (int r = 0; r < params::kNumFmOps; ++r)
    {
        if (cellBounds (r, -1).contains (p))
            return { r, -1, true };
        for (int c = 0; c <= params::kFmOut; ++c)
            if (cellBounds (r, c).contains (p))
                return { r, c, false };
    }
    return {};
}

static float routeOf (ModerProcessor& p, int slot, int row, int col)
{
    return col == params::kFmOut ? p.fmRoute (slot, row, params::kFmOut) : p.fmRoute (slot, col, row);
}

static void setRoute (ModerProcessor& p, int slot, int row, int col, float v)
{
    if (col == params::kFmOut)
        p.setFmRoute (slot, row, params::kFmOut, v);
    else
        p.setFmRoute (slot, col, row, v);
}

void FmMatrixView::updateTip (const Hit& h)
{
    juce::String tip;
    if (h.rowLabel)
        tip = "Operator " + juce::String (h.row + 1) + ": click to edit it";
    else if (h.row >= 0)
    {
        const int pct = juce::roundToInt (routeOf (processor, slot, h.row, h.col) * 100.0f);
        if (h.col == params::kFmOut)
            tip = "Operator " + juce::String (h.row + 1) + " heard: " + juce::String (pct) + " %";
        else if (h.col == h.row)
            tip = "Operator " + juce::String (h.row + 1) + " self-feedback: " + juce::String (pct) + " % (times Feedback)";
        else
            tip = juce::String (h.row + 1) + " modulates " + juce::String (h.col + 1) + ": " + juce::String (pct) + " % (times Amount)"
                  + (h.row <= h.col ? ", one sample late" : "");
        tip += ". Drag to set, double-click to toggle";
    }
    setTooltip (tip);
}

void FmMatrixView::paint (juce::Graphics& g)
{
    constexpr int n = params::kNumFmOps;
    const auto b = getLocalBounds().toFloat().reduced (0.5f);
    g.setColour (juce::Colours::white.withAlpha (0.6f));
    g.fillRoundedRectangle (b, 10.0f);
    g.setColour (accent.withAlpha (0.25f));
    g.drawRoundedRectangle (b, 10.0f, 1.0f);

    g.setColour (theme::textMuted);
    g.setFont (theme::font (10.5f, true));
    g.drawText ("ROUTING", b.reduced (10.0f, 6.0f), juce::Justification::topLeft);
    g.setFont (theme::font (9.5f));
    g.drawText ("row modulates column", b.reduced (10.0f, 6.0f), juce::Justification::topRight);

    const float fs = juce::jlimit (8.0f, 11.0f, cellBounds (0, 0).getHeight() * 0.55f);
    for (int c = 0; c <= n; ++c)
    {
        g.setColour (c == n ? accent : theme::textMuted);
        g.setFont (theme::font (c == n ? fs - 1.0f : fs, true));
        g.drawText (c == n ? juce::String ("OUT") : juce::String (c + 1), cellBounds (-1, c), juce::Justification::centred);
    }
    for (int r = 0; r < n; ++r)
    {
        const bool sel = r == selected;
        const float level = shown[(size_t) (r * (n + 2) + n + 1)];
        auto lab = cellBounds (r, -1).reduced (1.5f);
        if (sel)
        {
            g.setColour (accent);
            g.fillRoundedRectangle (lab, 4.0f);
        }
        else if (hover.rowLabel && hover.row == r)
        {
            g.setColour (accent.withAlpha (0.15f));
            g.fillRoundedRectangle (lab, 4.0f);
        }
        g.setColour (sel ? juce::Colours::white : theme::textStrong.withAlpha (level > 0.0f ? 1.0f : 0.4f));
        g.setFont (theme::font (fs + 1.0f, true));
        g.drawText (juce::String (r + 1), lab, juce::Justification::centred);

        for (int c = 0; c <= n; ++c)
        {
            const auto cell = cellBounds (r, c).reduced (1.5f);
            const float v = shown[(size_t) (r * (n + 2) + c)];
            const bool diag = c == r, out = c == n;
            g.setColour (sel ? accent.withAlpha (0.10f) : diag ? theme::track.darker (0.04f) : theme::track);
            g.fillRoundedRectangle (cell, 3.0f);
            if (v > 0.0f)
            {
                const auto col = out ? accent : diag ? accent.interpolatedWith (theme::env, 0.5f) : accent.withRotatedHue (-0.04f);
                g.setColour (col.withAlpha ((0.25f + 0.75f * v) * (level > 0.0f ? 1.0f : 0.35f)));
                g.fillRoundedRectangle (cell.withTrimmedTop (cell.getHeight() * (1.0f - v)), 3.0f);
                if (cell.getWidth() >= 22.0f && cell.getHeight() >= 12.0f)
                {
                    g.setColour (v > 0.55f ? juce::Colours::white : theme::textStrong);
                    g.setFont (theme::font (fs - 1.5f));
                    g.drawText (juce::String (juce::roundToInt (v * 100.0f)), cell, juce::Justification::centred);
                }
            }
            if ((hover.row == r && hover.col == c && ! hover.rowLabel) || (drag.row == r && drag.col == c))
            {
                g.setColour (theme::textStrong.withAlpha (0.6f));
                g.drawRoundedRectangle (cell, 3.0f, 1.2f);
            }
            else if (diag)
            {
                g.setColour (theme::textMuted.withAlpha (0.25f));
                g.drawRoundedRectangle (cell, 3.0f, 0.8f);
            }
        }
    }
}

void FmMatrixView::mouseDown (const juce::MouseEvent& e)
{
    const auto h = cellAt (e.position);
    if (h.row < 0)
        return;
    if (h.rowLabel)
    {
        selected = h.row;
        repaint();
        if (onSelect)
            onSelect (h.row);
        return;
    }
    drag = h;
    dragStart = routeOf (processor, slot, h.row, h.col);
    repaint();
}

void FmMatrixView::mouseDrag (const juce::MouseEvent& e)
{
    if (drag.row < 0)
        return;
    const float sens = e.mods.isShiftDown() ? 600.0f : 120.0f;
    const float v = juce::jlimit (0.0f, 1.0f, dragStart - (float) e.getDistanceFromDragStartY() / sens);
    setRoute (processor, slot, drag.row, drag.col, v);
    updateTip (drag);
    refresh();
}

void FmMatrixView::mouseUp (const juce::MouseEvent&)
{
    drag = {};
    repaint();
}

void FmMatrixView::mouseDoubleClick (const juce::MouseEvent& e)
{
    const auto h = cellAt (e.position);
    if (h.row < 0 || h.rowLabel)
        return;
    setRoute (processor, slot, h.row, h.col, routeOf (processor, slot, h.row, h.col) > 0.0f ? 0.0f : 1.0f);
    updateTip (h);
    refresh();
}

void FmMatrixView::mouseMove (const juce::MouseEvent& e)
{
    const auto h = cellAt (e.position);
    if (h.row != hover.row || h.col != hover.col || h.rowLabel != hover.rowLabel)
    {
        hover = h;
        setMouseCursor (h.rowLabel ? juce::MouseCursor::PointingHandCursor
                        : h.row >= 0 ? juce::MouseCursor::UpDownResizeCursor : juce::MouseCursor::NormalCursor);
        updateTip (h);
        repaint();
    }
}

void FmMatrixView::mouseExit (const juce::MouseEvent&)
{
    hover = {};
    repaint();
}

//==============================================================================
FmOperatorPanel::FmOperatorPanel (ModerProcessor& p, int s, juce::Colour a)
    : processor (p), slot (s), accent (a)
{
    setTooltip ("The FM engine and its operators. Click (or OPEN EDITOR) for the FM editor: engine, algorithm, "
                "each operator's envelope and settings, the voice");
    setMouseCursor (juce::MouseCursor::PointingHandCursor);
    open.setTooltip ("Open the FM editor");
    open.onClick = [this] { showFmEditor (*this, processor, slot, op); };
    addAndMakeVisible (open);
}

void FmOperatorPanel::setOperator (int o)
{
    o = juce::jlimit (0, params::kNumFmOps - 1, o);
    if (o == op)
        return;
    op = o;
    repaint();
    if (onOperatorChanged)
        onOperatorChanged (o);
}

namespace
{
    // The slot summary's engine: -1 Moder, else the voice mode model.
    int summaryEngine (ModerProcessor& p, int slot) { return p.fmIsDx (slot) ? (int) p.fmModel (slot) : -1; }
    bool isChipEngine (int e) { return e > (int) moder::FmChipModel::Classic6; }
    juce::String opRatio (ModerProcessor& p, int slot, int op, int e)
    {
        auto trim = [] (double v)
        {
            auto s = juce::String (v, 2);
            return s.containsChar ('.') ? s.trimCharactersAtEnd ("0").trimCharactersAtEnd (".") : s;
        };
        if (isChipEngine (e))
        {
            const auto c = p.chipFields (slot, op);
            double r = moder::fmchip::mulRatio ((moder::FmChipModel) e, c.mul);
            if (e == (int) moder::FmChipModel::Arcade4)
                r *= moder::fmchip::dt2Ratio (c.dt2);
            return "x" + trim (r);
        }
        if (p.fmValue (slot, op, params::FmFixed) > 0.5f)
            return trim (p.fmValue (slot, op, params::FmFixedHz)) + "Hz";
        return "x" + trim (params::fmRatio (p.fmValue (slot, op, params::FmCoarse), p.fmValue (slot, op, params::FmFine)));
    }
    float opLevel (ModerProcessor& p, int slot, int op, int e)
    {
        if (e < 0)
            return p.fmValue (slot, op, params::FmLevel);
        if (e == (int) moder::FmChipModel::Classic6)
            return p.fmValue (slot, op, params::FmDxOut) / 99.0f;
        const float max = e == (int) moder::FmChipModel::Pc ? 63.0f : 127.0f;
        return 1.0f - juce::jlimit (0.0f, max, p.fmValue (slot, op, params::FmChTl)) / max;
    }
}

juce::String FmOperatorPanel::summaryKey() const
{
    const int e = summaryEngine (processor, slot);
    juce::String k;
    k << e << "|" << processor.fmVoiceName (slot) << "|" << op;
    for (int o = 0; o < params::kNumFmOps; ++o)
    {
        k << "|" << opRatio (processor, slot, o, e) << ":" << juce::roundToInt (opLevel (processor, slot, o, e) * 100.0f)
          << ":" << (processor.fmRoute (slot, o, params::kFmOut) > 0.0f ? 1 : 0);
        for (int t = 0; t < params::kNumFmOps; ++t)
            k << (processor.fmRoute (slot, t, o) > 0.0f ? "1" : "0");
    }
    return k;
}

void FmOperatorPanel::refresh()
{
    auto k = summaryKey();
    if (k != shown)
    {
        shown = std::move (k);
        repaint();
    }
}

void FmOperatorPanel::paint (juce::Graphics& g)
{
    const auto f = getLocalBounds().toFloat().reduced (0.5f);
    g.setColour (accent.withAlpha (0.06f));
    g.fillRoundedRectangle (f, 10.0f);
    g.setColour (accent.withAlpha (0.35f));
    g.drawRoundedRectangle (f, 10.0f, 1.0f);

    const int e = summaryEngine (processor, slot);
    static const char* const names[] = { "Moder", "6-op Classic", "4-op Arcade", "4-op Console", "2/4-op PC" };
    auto b = getLocalBounds().reduced (12, 6);
    auto title = b.removeFromTop (22).withTrimmedRight (open.getWidth() + 8);
    g.setColour (accent);
    g.setFont (theme::font (11.5f, true));
    g.drawText ("ENGINE", title.removeFromLeft (56), juce::Justification::centredLeft);
    g.setColour (theme::textStrong);
    g.setFont (theme::font (13.0f, true));
    auto voice = processor.fmVoiceName (slot);
    g.drawFittedText (juce::String (names[e + 1]) + (voice.isNotEmpty() && e >= 0 ? "   " + voice : juce::String()), title,
                      juce::Justification::centredLeft, 1, 0.8f);
    b.removeFromTop (4);

    // the operators: chips show their 4 (or 2) in chip order
    std::vector<int> ops;
    if (isChipEngine (e))
    {
        for (int i = 0; i < 4; ++i)
            ops.push_back (5 - i);
        if (e == (int) moder::FmChipModel::Pc && processor.fmValue (slot, 3, params::FmLevel) <= 0.0f
            && processor.fmValue (slot, 2, params::FmLevel) <= 0.0f)
            ops.resize (2);
    }
    else
        for (int i = 0; i < params::kNumFmOps; ++i)
            ops.push_back (i);
    const float gap = 6.0f;
    const float w = juce::jmin (120.0f, ((float) b.getWidth() - gap * (float) (ops.size() - 1)) / (float) ops.size());
    for (size_t i = 0; i < ops.size(); ++i)
    {
        const int o = ops[i];
        auto c = juce::Rectangle<float> ((float) b.getX() + (w + gap) * (float) i, (float) b.getY(), w, (float) b.getHeight());
        const bool heard = processor.fmRoute (slot, o, params::kFmOut) > 0.0f;
        bool mods = false;
        for (int t = 0; t < params::kNumFmOps; ++t)
            mods = mods || (t != o && processor.fmRoute (slot, t, o) > 0.0f);
        g.setColour (o == op ? accent.withAlpha (0.12f) : theme::panel);
        g.fillRoundedRectangle (c, 7.0f);
        g.setColour (o == op ? accent : theme::panelBorder.darker (0.05f));
        g.drawRoundedRectangle (c.reduced (0.5f), 7.0f, 1.0f);
        auto in = c.reduced (7.0f, 5.0f);
        g.setColour (theme::textStrong.withAlpha (heard || mods ? 1.0f : 0.4f));
        g.setFont (theme::font (11.0f, true));
        g.drawText (juce::String (isChipEngine (e) ? (int) i + 1 : o + 1), in.removeFromTop (14.0f), juce::Justification::centredLeft);
        g.setColour (heard ? accent : theme::textMuted);
        g.setFont (theme::font (9.0f, true));
        g.drawText (heard ? "OUT" : mods ? "MOD" : "-", c.reduced (7.0f, 5.0f).removeFromTop (14.0f), juce::Justification::centredRight);
        g.setColour (theme::textStrong);
        g.setFont (theme::font (12.5f, true));
        g.drawFittedText (opRatio (processor, slot, o, e), in.removeFromTop (18.0f).toNearestInt(), juce::Justification::centredLeft, 1, 0.7f);
        auto bar = in.removeFromBottom (5.0f);
        g.setColour (theme::track);
        g.fillRoundedRectangle (bar, 2.5f);
        g.setColour (accent);
        g.fillRoundedRectangle (bar.withWidth (juce::jmax (2.0f, bar.getWidth() * juce::jlimit (0.0f, 1.0f, opLevel (processor, slot, o, e)))), 2.5f);
    }
}

void FmOperatorPanel::resized()
{
    open.setBounds (getWidth() - 12 - 104, 6, 104, 22);
}

void FmOperatorPanel::mouseUp (const juce::MouseEvent& e)
{
    if (getLocalBounds().contains (e.getPosition()))
        showFmEditor (*this, processor, slot, op);
}

} // namespace moder
