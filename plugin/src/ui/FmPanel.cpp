#include "FmPanel.h"
#include "DxBrowser.h"
#include "Theme.h"

#include "moder/Fm.h"

namespace moder
{

namespace
{
    // The operator knobs, left to right (the envelope ones from kFirstEnvKnob on).
    constexpr int kFields[] = { params::FmCoarse, params::FmFine, params::FmFixedHz, params::FmDetune, params::FmLevel,
                                params::FmVelocity, params::FmKeyScale,
                                params::FmAttack, params::FmHold, params::FmDecay, params::FmSustain, params::FmRelease };
    constexpr int kFirstEnvKnob = 7;
    const char* const kNames[] = { "Ratio", "Fine", "Hz", "Detune", "Level", "Vel", "Key Scl", "A", "H", "D", "S", "R" };
    const char* const kTips[] = {
        "Frequency ratio to the slot's pitch (0.5, 1 .. 32). Whole numbers give harmonic spectra",
        "Fine ratio: adds up to +99 % of the ratio (inharmonic, bell-like)",
        "Fixed frequency, used while FIXED is on: the operator ignores the note",
        "Detune in cents, on top of the ratio (slow beating against the other operators)",
        "Output level. A carrier (heard) gets louder; a modulator modulates more (brighter). Mod matrix destination",
        "How much note velocity scales this operator's level (0 = not at all)",
        "Level change across the keyboard from C4: + = quieter (darker, as a modulator) up high, - = the opposite",
        "Operator envelope: attack", "Operator envelope: hold", "Operator envelope: decay",
        "Operator envelope: sustain level. On a modulator this is the brightness that remains while the key is held",
        "Operator envelope: release. A carrier is also cut by the oscillator's amp envelope"
    };

    // DX7 mode: the operator knobs, then the DX7 envelope editor.
    constexpr int kDxFields[] = { params::FmCoarse, params::FmFine, params::FmFixedHz, params::FmDxDetune, params::FmDxOut,
                                  params::FmDxVel, params::FmDxAms, params::FmDxRateScale };
    const char* const kDxNames[] = { "Ratio", "Fine", "Hz", "Detune", "Output", "Vel", "Amp Mod", "Rate Scl" };
    const char* const kDxTips[] = {
        "Frequency ratio to the note (DX7 coarse: 0 = 0.5, 1 .. 31)",
        "Fine ratio: adds up to +99 % of the ratio",
        "Fixed frequency, used while FIXED is on (the DX7's 1 / 10 / 100 / 1000 Hz ranges times fine)",
        "DX7 detune, -7 .. +7: small steps on the DX7's pitch scale (beats at nearly the same rate across the keyboard)",
        "Output level, 0 .. 99, on the DX7's logarithmic scale: about 0.75 dB per step. A modulator's brightness, a carrier's volume",
        "Key velocity sensitivity, 0 .. 7 (as on a DX7: soft notes quieter, hard ones a little louder)",
        "Amplitude modulation sensitivity, 0 .. 3: how much the voice LFO's amp depth (AMD) moves this operator",
        "Envelope rate scaling, 0 .. 7: higher notes run this operator's envelope faster"
    };
}

//==============================================================================
DxEnvelopeEditor::DxEnvelopeEditor (ModerProcessor& p, int s, int o, juce::Colour a)
    : processor (p), slot (s), op (o), accent (a)
{
    setTooltip ("DX7 envelope: drag a handle up / down for its level, left / right for its rate (right = slower). "
                "1-3 run from key down, the curve holds at 3, 4 is the release. Double-click a handle to reset it");
    shownValues.fill (-1);
}

std::array<std::uint8_t, 4> DxEnvelopeEditor::rates() const
{
    std::array<std::uint8_t, 4> r {};
    for (int i = 0; i < 4; ++i)
        r[(size_t) i] = (std::uint8_t) juce::jlimit (0, 99, juce::roundToInt (processor.fmValue (slot, op, params::FmDxR1 + i)));
    return r;
}

std::array<std::uint8_t, 4> DxEnvelopeEditor::levels() const
{
    std::array<std::uint8_t, 4> l {};
    for (int i = 0; i < 4; ++i)
        l[(size_t) i] = (std::uint8_t) juce::jlimit (0, 99, juce::roundToInt (processor.fmValue (slot, op, params::FmDxL1 + i)));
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
    g.drawText ("DX7 ENVELOPE", getLocalBounds().reduced (12, 4), juce::Justification::topLeft);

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
    processor.setFmValue (slot, op, params::FmDxR1 + dragging - 1, (float) rate);
    processor.setFmValue (slot, op, params::FmDxL1 + dragging - 1, (float) level);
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
    processor.setFmValue (slot, op, params::FmDxR1 + h - 1, processor.fmDefault (op, params::FmDxR1 + h - 1));
    processor.setFmValue (slot, op, params::FmDxL1 + h - 1, processor.fmDefault (op, params::FmDxL1 + h - 1));
    refresh();
}

//==============================================================================
DxVoicePill::DxVoicePill (ModerProcessor& p, int s, juce::Colour a) : processor (p), slot (s), accent (a)
{
    setMouseCursor (juce::MouseCursor::PointingHandCursor);
    setTooltip ("DX7 voice: click to browse your sysex library (right-click for more)");
}

void DxVoicePill::refresh()
{
    const auto name = processor.fmVoiceName (slot);
    const bool dx = processor.fmIsDx (slot);
    if (name != shownName || dx != shownDx)
    {
        shownName = name;
        shownDx = dx;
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

    auto chip = r.removeFromLeft (44.0f).reduced (5.0f, 5.0f);
    g.setColour (dx);
    g.fillRoundedRectangle (chip, chip.getHeight() * 0.5f);
    g.setColour (juce::Colours::white);
    g.setFont (theme::font (10.5f, true));
    g.drawText ("DX7", chip, juce::Justification::centred);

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
    g.drawFittedText (named ? shownName : shownDx ? juce::String ("DX7 voice (edited)") : juce::String ("Load DX7 voice..."), r.toNearestInt(),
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
    juce::PopupMenu m;
    m.addItem (1, "Browse DX7 voices...");
    m.addItem (2, "Leave DX7 mode", processor.fmIsDx (slot));
    m.addSeparator();
    m.addItem (3, "Settings...");
    juce::Component::SafePointer<DxVoicePill> safe (this);
    m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (this), [safe] (int id)
    {
        if (safe == nullptr)
            return;
        if (id == 1)
            showDxBrowser (*safe, safe->processor, safe->slot);
        else if (id == 2)
            safe->processor.leaveDxMode (safe->slot);
        else if (id == 3)
            showSettings (*safe);
        safe->refresh();
    });
}

//==============================================================================
FmBinding::FmBinding (ModerProcessor& p, int s, int o, int f, juce::Slider& sl)
    : processor (p), slot (s), op (o), field (f), slider (&sl)
{
    auto& t = p.fmField (f);
    auto range = t.getNormalisableRange();
    sl.setNormalisableRange ({ (double) range.start, (double) range.end,
                               [range] (double, double, double v) mutable { return (double) range.convertFrom0to1 ((float) v); },
                               [range] (double, double, double v) mutable { return (double) range.convertTo0to1 ((float) v); },
                               [range] (double, double, double v) mutable { return (double) range.snapToLegalValue ((float) v); } });
    sl.textFromValueFunction = [&t] (double v) { return t.getText (t.convertTo0to1 ((float) v), 0); };
    sl.valueFromTextFunction = [&t] (const juce::String& text) { return (double) t.convertFrom0to1 (t.getValueForText (text)); };
    sl.setDoubleClickReturnValue (true, p.fmDefault (o, f));
    sl.setValue (p.fmValue (s, o, f), juce::dontSendNotification);
    sl.updateText();
    sl.onValueChange = [this] { if (! updating) processor.setFmValue (slot, op, field, (float) slider->getValue()); };
    startTimerHz (15);
}

FmBinding::FmBinding (ModerProcessor& p, int s, int o, int f, juce::Button& b)
    : processor (p), slot (s), op (o), field (f), button (&b)
{
    b.setClickingTogglesState (true);
    b.setToggleState (p.fmValue (s, o, f) > 0.5f, juce::dontSendNotification);
    b.onClick = [this] { if (! updating) processor.setFmValue (slot, op, field, button->getToggleState() ? 1.0f : 0.0f); };
    startTimerHz (10);
}

void FmBinding::timerCallback()
{
    const float v = processor.fmValue (slot, op, field);
    const juce::ScopedValueSetter<bool> guard (updating, true);
    if (slider != nullptr && slider->getThumbBeingDragged() < 0 && ! juce::approximatelyEqual ((float) slider->getValue(), v))
        slider->setValue (v, juce::dontSendNotification);
    if (button != nullptr && button->getToggleState() != (v > 0.5f))
        button->setToggleState (v > 0.5f, juce::dontSendNotification);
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
    : processor (p),
      slot (s),
      accent (a),
      tabs ({ "1", "2", "3", "4", "5", "6" }, std::vector<juce::Colour> (6, a))
{
    tabs.setTooltip ("Operator to edit (a dot: the operator is routed, i.e. heard or modulating)");
    tabs.onChange = [this] (int i) { setOperator (i); };
    addAndMakeVisible (tabs);
    fixed.setColour (juce::ToggleButton::tickColourId, a);
    fixed.setTooltip ("Fixed frequency: the operator plays Hz whatever the note (drums, formants, metallic noise)");
    addAndMakeVisible (fixed);
    setOperator (0);
}

void FmOperatorPanel::setOperator (int o)
{
    o = juce::jlimit (0, params::kNumFmOps - 1, o);
    if (o == op)
        return;
    op = o;
    tabs.setSelected (o);
    rebuild();
    if (onOperatorChanged)
        onOperatorChanged (o);
}

void FmOperatorPanel::rebuild()
{
    knobs.clear();
    dxEnv.reset();
    dxMode = processor.fmIsDx (slot);
    const size_t count = dxMode ? std::size (kDxFields) : std::size (kFields);
    for (size_t i = 0; i < count; ++i)
    {
        const int f = dxMode ? kDxFields[i] : kFields[i];
        auto k = std::make_unique<Knob> (params::fmOpId (slot, op, params::fmFieldNames[f]), dxMode ? kDxNames[i] : kNames[i],
                                         ! dxMode && (int) i >= kFirstEnvKnob ? theme::env : accent);
        k->binding = std::make_shared<FmBinding> (processor, slot, op, f, k->slider);
        k->slider.setTooltip (dxMode ? kDxTips[i] : kTips[i]);
        addAndMakeVisible (*k);
        k->sendLookAndFeelChange();   // built after the editor: let its slider pick up the editor's value box
        knobs.push_back (std::move (k));
    }
    if (dxMode)
    {
        dxEnv = std::make_unique<DxEnvelopeEditor> (processor, slot, op, theme::env);
        addAndMakeVisible (*dxEnv);
    }
    fixedBinding = std::make_shared<FmBinding> (processor, slot, op, params::FmFixed, fixed);
    shownFixed = -1;
    refresh();
    resized();
}

void FmOperatorPanel::refresh()
{
    for (int k = 0; k < params::kNumFmOps; ++k)
    {
        bool routed = processor.fmRoute (slot, k, params::kFmOut) > 0.0f;
        for (int t = 0; t < params::kNumFmOps; ++t)
            routed = routed || processor.fmRoute (slot, t, k) > 0.0f;
        const bool heard = processor.fmValue (slot, k, params::FmLevel) > 0.0f
                           && (! processor.fmIsDx (slot) || processor.fmValue (slot, k, params::FmDxOut) > 0.0f);
        tabs.setBadge (k, routed && heard, accent);
    }
    if (processor.fmIsDx (slot) != dxMode)
    {
        rebuild();   // (calls refresh again)
        return;
    }
    if (dxEnv != nullptr)
        dxEnv->refresh();
    const int fx = processor.fmValue (slot, op, params::FmFixed) > 0.5f ? 1 : 0;
    if (fx != shownFixed && knobs.size() >= 3)
    {
        shownFixed = fx;
        const auto enable = [] (juce::Component& c, bool on)
        {
            c.setEnabled (on);
            c.setAlpha (on ? 1.0f : theme::disabledAlpha);
        };
        enable (*knobs[0], fx == 0);   // ratio / fine
        enable (*knobs[1], fx == 0);
        enable (*knobs[2], fx == 1);   // hz
    }
}

void FmOperatorPanel::paint (juce::Graphics& g)
{
    const auto f = getLocalBounds().toFloat().reduced (0.5f);
    g.setColour (accent.withAlpha (0.06f));
    g.fillRoundedRectangle (f, 10.0f);
    g.setColour (accent.withAlpha (0.35f));
    g.drawRoundedRectangle (f, 10.0f, 1.0f);

    g.setColour (accent);
    g.setFont (theme::font (11.5f, true));
    g.drawText (dxMode ? "DX7 OP" : "OPERATOR", titleArea, juce::Justification::centredLeft);

    const auto e = envArea.toFloat();
    g.setColour (theme::env.withAlpha (0.06f));
    g.fillRoundedRectangle (e, 8.0f);
    g.setColour (theme::env.withAlpha (0.3f));
    g.drawRoundedRectangle (e, 8.0f, 1.0f);
}

void FmOperatorPanel::resized()
{
    auto b = getLocalBounds().reduced (8, 4);
    auto title = b.removeFromTop (22);
    titleArea = title.removeFromLeft (76).withTrimmedLeft (4);
    fixed.setBounds (title.removeFromRight (70));
    tabs.setBounds (title.removeFromLeft (juce::jmin (220, title.getWidth())).withSizeKeepingCentre (juce::jmin (220, title.getWidth()), 22));
    b.removeFromTop (4);
    if (dxMode)
    {
        if (knobs.size() != std::size (kDxFields) || dxEnv == nullptr)
            return;
        auto envBounds = b.removeFromRight (juce::jmax (200, b.getWidth() * 2 / 5));
        b.removeFromRight (8);
        envArea = envBounds.withTrimmedTop (-2).expanded (0, 2);
        dxEnv->setBounds (envArea);
        const int knobW = b.getWidth() / (int) knobs.size();
        for (auto& k : knobs)
            k->setBounds (b.removeFromLeft (knobW));
        return;
    }
    if (knobs.size() != std::size (kFields))
        return;
    const int total = (int) std::size (kFields);
    const int knobW = (b.getWidth() - 8) / total;
    for (int i = 0; i < kFirstEnvKnob; ++i)
        knobs[(size_t) i]->setBounds (b.removeFromLeft (knobW));
    b.removeFromLeft (8);
    envArea = b.withTrimmedTop (-2).expanded (0, 2);
    for (int i = kFirstEnvKnob; i < total; ++i)
        knobs[(size_t) i]->setBounds (b.removeFromLeft (knobW));
}

} // namespace moder
