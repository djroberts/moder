#include "Vco64Table.h"

#include "Theme.h"

#include "moder/Vco64.h"

namespace moder
{

namespace
{
    constexpr int kSteps = moder::kVco64TableRows;
    const char* const laneNames[3] = { "SEMI", "WAVE", "PW" };
    // Pixels of drag per step: the semitone lane has the most values, so it moves fastest
    constexpr float pxPerStep[3] = { 5.0f, 12.0f, 9.0f };
    int cellField (int step, int lane) { return params::VtRows + 3 * step + lane; }
}

Vco64Table::Vco64Table (ModerProcessor& p, int slotKey, juce::Colour a) : processor (p), slot (slotKey), accent (a)
{
    shown.fill (-1000.0f);
    setRepaintsOnMouseActivity (false);
    startTimerHz (30);   // (the step indicator)
}

void Vco64Table::set (int field, float v)
{
    processor.setVco64TableValue (slot, field, v);
    timerCallback();
}

void Vco64Table::timerCallback()
{
    bool changed = false;
    for (int f = 0; f < params::kNumVco64TableFields; ++f)
        if (const float v = value (f); ! juce::approximatelyEqual (v, shown[(size_t) f]))
        {
            shown[(size_t) f] = v;
            changed = true;
        }
    const auto& heads = processor.playheads (slot);
    for (int r = 0; r < kSteps; ++r)
        if (const bool p = ! heads.heads (r).empty(); p != playing[(size_t) r])
        {
            playing[(size_t) r] = p;
            changed = true;
        }
    if (changed)
        repaint();
}

juce::String Vco64Table::cellText (int lane, int v) const
{
    if (v == 0)
        return "--";
    if (lane == params::VtWave)
        return params::vco64TableWaveLabels[juce::jlimit (0, 7, v)];
    return (v > 0 ? "+" : "") + juce::String (v);
}

void Vco64Table::resized()
{
    auto b = getLocalBounds().reduced (8, 4);
    title = b.removeFromTop (20);
    {
        auto t = title;
        ratePill = t.removeFromRight (66).withSizeKeepingCentre (66, 18);
        t.removeFromRight (4);
        lengthPill = t.removeFromRight (58).withSizeKeepingCentre (58, 18);
        t.removeFromRight (4);
        modePill = t.removeFromRight (74).withSizeKeepingCentre (74, 18);
        t.removeFromRight (4);
        onPill = t.removeFromRight (34).withSizeKeepingCentre (34, 18);
    }
    b.removeFromTop (2);
    labels = b.removeFromLeft (34);
    numbers = b.removeFromTop (12);
    labels.removeFromTop (12);
    stepW = (float) b.getWidth() / (float) kSteps;
    const int laneH = b.getHeight() / 3;
    for (int l = 0; l < 3; ++l)
        lanes[(size_t) l] = b.removeFromTop (laneH);
}

Vco64Table::Target Vco64Table::targetAt (juce::Point<int> p) const
{
    if (onPill.contains (p))
        return { Hit::On };
    if (modePill.contains (p))
        return { Hit::Mode };
    if (ratePill.contains (p))
        return { Hit::Rate };
    if (lengthPill.contains (p))
        return { Hit::Length };
    auto stepAt = [&] (int x) { return juce::jlimit (0, kSteps - 1, (int) ((float) (x - numbers.getX()) / stepW)); };
    if (numbers.contains (p))
        return { Hit::Step, stepAt (p.x) };
    for (int l = 0; l < 3; ++l)
        if (lanes[(size_t) l].contains (p))
            return { Hit::Cell, stepAt (p.x), l };
    return {};
}

int Vco64Table::fieldOf (const Target& t) const
{
    switch (t.hit)
    {
        case Hit::Rate: return params::VtSpeed;
        case Hit::Length: return params::VtLength;
        case Hit::Cell: return cellField (t.step, t.lane);
        default: return -1;
    }
}

void Vco64Table::mouseDown (const juce::MouseEvent& e)
{
    drag = targetAt (e.getPosition());
    switch (drag.hit)
    {
        case Hit::On: set (params::VtOn, value (params::VtOn) > 0.5f ? 0.0f : 1.0f); break;
        case Hit::Mode: set (params::VtMode, (float) ((juce::roundToInt (value (params::VtMode)) + (e.mods.isRightButtonDown() ? 2 : 1)) % 3)); break;
        case Hit::Step: set (params::VtLength, (float) juce::jmax (2, drag.step + 1)); break;
        case Hit::Cell:
            if (e.mods.isRightButtonDown() || e.mods.isAltDown())   // quick clear
            {
                set (fieldOf (drag), 0.0f);
                drag = {};
                break;
            }
            [[fallthrough]];
        case Hit::Rate:
        case Hit::Length: dragStart = value (fieldOf (drag)); break;
        case Hit::None: break;
    }
}

void Vco64Table::mouseDrag (const juce::MouseEvent& e)
{
    const int field = fieldOf (drag);
    if (field < 0)
    {
        if (drag.hit == Hit::Step)   // drag across the numbers: the end follows
            if (const auto t = targetAt ({ e.getPosition().x, numbers.getCentreY() }); t.hit == Hit::Step)
                set (params::VtLength, (float) juce::jmax (2, t.step + 1));
        return;
    }
    const float dy = (float) -e.getDistanceFromDragStartY();
    const float fine = e.mods.isShiftDown() ? 0.25f : 1.0f;
    if (drag.hit == Hit::Rate)
        set (field, dragStart + dy * fine / 200.0f);
    else if (drag.hit == Hit::Length)
        set (field, dragStart + std::trunc (dy * fine / 8.0f));
    else
        set (field, dragStart + std::trunc (dy * fine / pxPerStep[drag.lane]));
}

void Vco64Table::mouseUp (const juce::MouseEvent&) { drag = {}; repaint(); }

void Vco64Table::mouseDoubleClick (const juce::MouseEvent& e)
{
    const auto t = targetAt (e.getPosition());
    if (t.hit == Hit::Rate || t.hit == Hit::Length)
        set (fieldOf (t), params::vco64TableFields[fieldOf (t)].def);
    else if (t.hit == Hit::Cell)
        set (fieldOf (t), 0.0f);
}

void Vco64Table::mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& w)
{
    const auto t = targetAt (e.getPosition());
    const int field = fieldOf (t);
    if (field < 0 || juce::approximatelyEqual (w.deltaY, 0.0f))
        return;
    const float dir = w.deltaY > 0.0f ? 1.0f : -1.0f;
    set (field, value (field) + (t.hit == Hit::Rate ? dir * 0.02f : dir));
}

void Vco64Table::mouseMove (const juce::MouseEvent& e)
{
    const auto t = targetAt (e.getPosition());
    if (t.hit != hover.hit || t.step != hover.step || t.lane != hover.lane)
    {
        hover = t;
        static const char* const tips[] = {
            "",
            "Table on / off: steps through the rows below, each adding its semitones (and wave / width when set)",
            "Play mode: One-Shot (holds the last row), Loop or Ping-Pong; restarts with each new note",
            "Table rate: rows per second (drag; double-click resets)",
            "Click a step number to end the table there (2 .. 12 steps)",
            "Drag up / down or scroll; double-click or right-click clears (--: the slot's own setting). Shift = fine",
            "Table length: the steps played, 2 .. 12 (drag or scroll; double-click: 12)"
        };
        setTooltip (tips[(int) t.hit]);
        setMouseCursor (t.hit == Hit::Cell || t.hit == Hit::Rate || t.hit == Hit::Length ? juce::MouseCursor::UpDownResizeCursor
                        : t.hit == Hit::None                    ? juce::MouseCursor::NormalCursor
                                                                : juce::MouseCursor::PointingHandCursor);
        repaint();
    }
}

void Vco64Table::mouseExit (const juce::MouseEvent&)
{
    hover = {};
    repaint();
}

void Vco64Table::paint (juce::Graphics& g)
{
    const bool on = value (params::VtOn) > 0.5f;
    const bool enabled = isEnabled();
    const float dim = enabled ? 1.0f : theme::disabledAlpha;
    const int length = juce::jlimit (2, kSteps, juce::roundToInt (value (params::VtLength)));

    // The well, as the unison / stack ones (tinted, brighter when on)
    const auto f = getLocalBounds().toFloat();
    g.setColour (theme::unison.withAlpha (on && enabled ? 0.08f : 0.03f));
    g.fillRoundedRectangle (f, 10.0f);
    g.setColour (theme::unison.withAlpha (on && enabled ? 0.4f : 0.15f));
    g.drawRoundedRectangle (f.reduced (0.5f), 10.0f, 1.0f);

    {
        auto t = title.withTrimmedLeft (4);
        g.setColour (on && enabled ? theme::unison : theme::textMuted.withMultipliedAlpha (dim));
        g.setFont (theme::font (11.5f, true));
        g.drawText ("TABLE", t.removeFromLeft (50), juce::Justification::centredLeft);
        g.setColour (theme::textMuted.withMultipliedAlpha (0.85f * dim));
        g.setFont (theme::font (10.5f));
        g.drawText (on ? juce::String (length) + " steps over the note" : "off: switch on to step it",
                    t.withRight (onPill.getX() - 4), juce::Justification::centredLeft);
    }

    auto pill = [&] (juce::Rectangle<int> r, const juce::String& text, bool lit, bool hot)
    {
        const auto rf = r.toFloat();
        g.setColour ((lit ? theme::unison.withAlpha (0.9f) : theme::panel).withMultipliedAlpha (dim));
        g.fillRoundedRectangle (rf, 9.0f);
        g.setColour ((lit ? theme::unison : theme::unison.withAlpha (hot ? 0.6f : 0.3f)).withMultipliedAlpha (dim));
        g.drawRoundedRectangle (rf.reduced (0.5f), 9.0f, 1.0f);
        g.setColour ((lit ? juce::Colours::white : theme::text).withMultipliedAlpha (dim));
        g.setFont (theme::font (10.0f, true));
        g.drawText (text, r, juce::Justification::centred);
    };
    const int mode = juce::jlimit (0, 2, juce::roundToInt (value (params::VtMode)));
    pill (onPill, on ? "ON" : "OFF", on, hover.hit == Hit::On);
    pill (modePill, params::vco64TableModes[mode].toUpperCase(), false, hover.hit == Hit::Mode);
    const double hz = moder::vco64::arpRateHz (value (params::VtSpeed));
    pill (lengthPill, "LEN " + juce::String (length), false, hover.hit == Hit::Length || drag.hit == Hit::Length);
    pill (ratePill, juce::String (hz, hz < 10.0 ? 1 : 0) + " Hz", false, hover.hit == Hit::Rate || drag.hit == Hit::Rate);

    // Lane names
    g.setFont (theme::font (9.5f, true));
    for (int l = 0; l < 3; ++l)
    {
        g.setColour (theme::textMuted.withMultipliedAlpha (dim));
        g.drawText (laneNames[l], lanes[(size_t) l].withTrimmedLeft (labels.getX() - lanes[(size_t) l].getX()).withWidth (labels.getWidth()),
                    juce::Justification::centredLeft);
    }

    // Steps: number on top, three cells below; past the end dimmed
    const float x0 = (float) numbers.getX();
    for (int s = 0; s < kSteps; ++s)
    {
        const bool inside = s < length;
        const float cx = x0 + stepW * (float) s;
        const auto col = juce::Rectangle<float> (cx, (float) numbers.getY(), stepW, (float) numbers.getHeight());
        const bool endHot = hover.hit == Hit::Step && hover.step == s;
        g.setColour ((s == length - 1 ? theme::unison : theme::textMuted.withMultipliedAlpha (inside ? 0.9f : 0.45f))
                         .withMultipliedAlpha (endHot ? 1.0f : 0.9f * dim));
        g.setFont (theme::font (9.0f, s == length - 1 || endHot));
        if (playing[(size_t) s] && on)   // the step playing: a lit number and a column behind its cells
        {
            g.setColour (accent.withAlpha (0.9f * dim));
            g.fillRoundedRectangle (col.reduced (1.5f, 0.0f), 3.0f);
            g.setColour (juce::Colours::white);
            g.drawText (juce::String (s + 1), col, juce::Justification::centred);
            g.setColour (accent.withAlpha (0.18f * dim));
            g.fillRoundedRectangle (juce::Rectangle<float> (cx, (float) lanes[0].getY(), stepW, (float) (lanes[2].getBottom() - lanes[0].getY())).reduced (0.5f, 0.0f), 5.0f);
        }
        else
            g.drawText (juce::String (s + 1), col, juce::Justification::centred);

        for (int l = 0; l < 3; ++l)
        {
            const auto lane = lanes[(size_t) l].toFloat();
            const auto cell = juce::Rectangle<float> (cx, lane.getY(), stepW, lane.getHeight()).reduced (1.5f, 1.5f);
            const int v = juce::roundToInt (value (cellField (s, l)));
            const bool hot = (hover.hit == Hit::Cell && hover.step == s && hover.lane == l) || (drag.hit == Hit::Cell && drag.step == s && drag.lane == l);
            const float a = (inside ? 1.0f : 0.4f) * dim * (on ? 1.0f : 0.7f);
            const auto fill = v != 0 ? accent.withAlpha (0.16f + (l == 0 ? 0.3f * std::abs ((float) v) / 24.0f : 0.14f)) : theme::panel;
            g.setColour (fill.withMultipliedAlpha (a));
            g.fillRoundedRectangle (cell, 4.0f);
            g.setColour ((hot || (playing[(size_t) s] && on) ? accent : theme::panelBorder).withMultipliedAlpha (a));
            g.drawRoundedRectangle (cell, 4.0f, hot ? 1.5f : 1.0f);
            g.setColour ((v != 0 ? theme::textStrong : theme::textMuted.withMultipliedAlpha (0.55f)).withMultipliedAlpha (a));
            g.setFont (theme::font (stepW < 24.0f ? 9.0f : 10.0f, v != 0));
            g.drawText (cellText (l, v), cell, juce::Justification::centred);
        }
    }
    // The end marker: a line after the last step
    const float endX = x0 + stepW * (float) length;
    if (length < kSteps)
    {
        g.setColour (theme::unison.withAlpha (0.6f * dim));
        g.drawLine (endX, (float) lanes[0].getY(), endX, (float) lanes[2].getBottom(), 1.5f);
    }
}

} // namespace moder
