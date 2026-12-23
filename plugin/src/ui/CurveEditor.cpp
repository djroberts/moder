#include "CurveEditor.h"
#include "Theme.h"

namespace moder
{

namespace
{
    std::vector<CurvePoint> linearCurve() { return { { 0.0f, 0.0f }, { 1.0f, 1.0f } }; }
}

juce::Rectangle<float> CurveEditor::plot() const
{
    return getLocalBounds().toFloat().withTrimmedLeft (26.0f).withTrimmedBottom (16.0f).reduced (4.0f);
}

juce::Point<float> CurveEditor::toScreen (CurvePoint n) const
{
    const auto r = plot();
    return { r.getX() + n.x * r.getWidth(), r.getBottom() - n.y * r.getHeight() };
}

CurvePoint CurveEditor::fromScreen (juce::Point<float> p) const
{
    const auto r = plot();
    return { juce::jlimit (0.0f, 1.0f, (p.x - r.getX()) / r.getWidth()),
             juce::jlimit (0.0f, 1.0f, (r.getBottom() - p.y) / r.getHeight()) };
}

int CurveEditor::hit (juce::Point<float> p, const std::vector<CurvePoint>& pts) const
{
    for (int k = (int) pts.size() - 1; k >= 0; --k)
        if (toScreen (pts[(size_t) k]).getDistanceFrom (p) <= 8.0f)
            return k;
    return -1;
}

void CurveEditor::paint (juce::Graphics& g)
{
    if (! getPoints)
        return;
    const auto pts = getPoints();
    const float floorDb = getFloorDb ? getFloorDb() : -54.0f;
    const float range = -floorDb;
    const auto r = plot();

    g.setColour (theme::panel);
    g.fillRoundedRectangle (r.expanded (2.0f), 6.0f);
    g.setColour (theme::panelBorder);
    g.drawRoundedRectangle (r.expanded (2.0f), 6.0f, 1.0f);

    // Grid with dB labels
    const float step = range <= 36.0f ? 6.0f : range <= 72.0f ? 12.0f : 24.0f;
    g.setFont (theme::font (9.0f));
    for (float db = 0.0f; db > floorDb - 0.01f; db -= step)
    {
        const float n = (db - floorDb) / range;
        const auto px = toScreen ({ n, n });
        g.setColour (theme::grid.darker (0.05f));
        g.drawVerticalLine (juce::roundToInt (px.x), r.getY(), r.getBottom());
        g.drawHorizontalLine (juce::roundToInt (px.y), r.getX(), r.getRight());
        g.setColour (theme::textMuted);
        const auto label = juce::String (juce::roundToInt (db));
        g.drawText (label, juce::Rectangle<float> (0.0f, px.y - 7.0f, 26.0f, 14.0f), juce::Justification::centredRight);
        g.drawText (label, juce::Rectangle<float> (px.x - 16.0f, r.getBottom() + 3.0f, 32.0f, 12.0f), juce::Justification::centred);
    }

    // Unity line
    g.setColour (theme::textMuted.withAlpha (0.4f));
    const float dash[] { 3.0f, 3.0f };
    g.drawDashedLine ({ toScreen ({ 0, 0 }), toScreen ({ 1, 1 }) }, dash, 2, 1.0f);

    // The curve as heard (smoothing included)
    ShaperCurve curve;
    curve.count = (int) std::min<size_t> (pts.size(), (size_t) kMaxCurvePoints);
    std::copy_n (pts.begin(), curve.count, curve.points.begin());
    curve.smooth = getSmooth ? getSmooth() : 0.0f;
    CurveTable table;
    buildCurveTable (curve, table);
    juce::Path line;
    for (int i = 0; i < kCurveTableSize; ++i)
    {
        const auto q = toScreen ({ (float) i / (float) (kCurveTableSize - 1), table[(size_t) i] });
        if (i == 0) line.startNewSubPath (q); else line.lineTo (q);
    }
    g.saveState();
    g.reduceClipRegion (r.expanded (2.0f).toNearestInt());
    juce::Path fill (line);
    fill.lineTo (r.getBottomRight());
    fill.lineTo (r.getBottomLeft());
    fill.closeSubPath();
    g.setColour (colour.withAlpha (0.12f));
    g.fillPath (fill);
    g.setColour (colour);
    g.strokePath (line, juce::PathStrokeType (2.2f, juce::PathStrokeType::curved));
    g.restoreState();

    for (size_t k = 0; k < pts.size(); ++k)
    {
        const auto q = toScreen (pts[k]);
        g.setColour (theme::panel);
        g.fillEllipse (q.x - 5.0f, q.y - 5.0f, 10.0f, 10.0f);
        g.setColour ((int) k == dragging ? theme::textStrong : colour);
        g.drawEllipse (q.x - 5.0f, q.y - 5.0f, 10.0f, 10.0f, 2.0f);
    }
    if (dragging >= 0 && dragging < (int) pts.size())
    {
        const auto q = pts[(size_t) dragging];
        g.setColour (theme::textStrong);
        g.setFont (theme::font (10.0f, true));
        g.drawText ("in " + juce::String (floorDb + q.x * range, 1) + "  >  out " + juce::String (floorDb + q.y * range, 1) + " dB",
                    r.reduced (6.0f).removeFromTop (14.0f), juce::Justification::centredLeft);
    }
}

void CurveEditor::removePoint (int index)
{
    auto pts = getPoints();
    if (index <= 0 || index >= (int) pts.size() - 1)
        return;   // end points stay
    pts.erase (pts.begin() + index);
    setPoints (pts);
    dragging = -1;
    repaint();
}

void CurveEditor::mouseDown (const juce::MouseEvent& e)
{
    if (! getPoints || ! setPoints)
        return;
    auto pts = getPoints();
    const int k = hit (e.position, pts);
    if (e.mods.isPopupMenu())
    {
        if (k >= 0)
            removePoint (k);
        else
        {
            juce::PopupMenu menu;
            menu.addItem (1, "Reset to linear");
            juce::Component::SafePointer<CurveEditor> safe (this);
            menu.showMenuAsync ({}, [safe] (int id)
            {
                if (safe != nullptr && id == 1 && safe->setPoints)
                {
                    safe->setPoints (linearCurve());
                    safe->repaint();
                }
            });
        }
        return;
    }
    if (k >= 0)
    {
        dragging = k;
        repaint();
        return;
    }
    if ((int) pts.size() >= kMaxCurvePoints || ! plot().expanded (4.0f).contains (e.position))
        return;
    const auto n = fromScreen (e.position);
    const auto at = std::upper_bound (pts.begin(), pts.end(), n.x, [] (float x, auto q) { return x < q.x; });
    if (at == pts.begin() || at == pts.end())
        return;
    dragging = (int) (at - pts.begin());
    pts.insert (at, n);
    setPoints (pts);
    repaint();
}

void CurveEditor::mouseDrag (const juce::MouseEvent& e)
{
    if (dragging < 0 || ! getPoints)
        return;
    auto pts = getPoints();
    if (dragging >= (int) pts.size())
        return;
    auto n = fromScreen (e.position);
    const size_t k = (size_t) dragging;
    if (k == 0)                    n.x = 0.0f;
    else if (k == pts.size() - 1)  n.x = 1.0f;
    else                           n.x = juce::jlimit (pts[k - 1].x + 0.001f, pts[k + 1].x - 0.001f, n.x);
    pts[k] = n;
    setPoints (pts);
    repaint();
}

void CurveEditor::mouseUp (const juce::MouseEvent&)
{
    dragging = -1;
    repaint();
}

void CurveEditor::mouseDoubleClick (const juce::MouseEvent& e)
{
    if (getPoints)
        removePoint (hit (e.position, getPoints()));
}

} // namespace moder
