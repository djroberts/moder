#include "FmPanel.h"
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

FmMatrixView::Hit FmMatrixView::hitTest (juce::Point<float> p) const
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
    const auto h = hitTest (e.position);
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
    const auto h = hitTest (e.position);
    if (h.row < 0 || h.rowLabel)
        return;
    setRoute (processor, slot, h.row, h.col, routeOf (processor, slot, h.row, h.col) > 0.0f ? 0.0f : 1.0f);
    updateTip (h);
    refresh();
}

void FmMatrixView::mouseMove (const juce::MouseEvent& e)
{
    const auto h = hitTest (e.position);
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
    for (size_t i = 0; i < std::size (kFields); ++i)
    {
        const int f = kFields[i];
        auto k = std::make_unique<Knob> (params::fmOpId (slot, op, params::fmFieldNames[f]), kNames[i],
                                         (int) i >= kFirstEnvKnob ? theme::env : accent);
        k->binding = std::make_shared<FmBinding> (processor, slot, op, f, k->slider);
        k->slider.setTooltip (kTips[i]);
        addAndMakeVisible (*k);
        k->sendLookAndFeelChange();   // built after the editor: let its slider pick up the editor's value box
        knobs.push_back (std::move (k));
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
        tabs.setBadge (k, routed && processor.fmValue (slot, k, params::FmLevel) > 0.0f, accent);
    }
    const int fx = processor.fmValue (slot, op, params::FmFixed) > 0.5f ? 1 : 0;
    if (fx != shownFixed && knobs.size() == std::size (kFields))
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
    g.drawText ("OPERATOR", titleArea, juce::Justification::centredLeft);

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
