#include "EnvSeqPanel.h"

#include "Theme.h"
#include "moder/EnvSeq.h"
#include "moder/Modulation.h"

#include <cmath>
#include <optional>
#include <vector>

namespace moder {

namespace {
constexpr float kHitRadius = 8.0f;
constexpr double kMinViewLen = 0.125, kMaxViewLen = static_cast<double>(kEnvSeqMaxLength) + 1.0;

juce::String unitFraction(int num, int den) {
    const int g = std::gcd(num, den);
    return juce::String(num / g) + "/" + juce::String(den / g);
}

// A position in beats as a note value of a whole (\"3/8\", \"1\", \"5/4\"); empty if no simple fraction fits.
juce::String noteFraction(double beats) {
    const double wholes = beats / 4.0;
    for (int den : {1, 2, 4, 8, 16, 32, 64, 3, 6, 12, 24, 48, 96, 128, 192}) {
        const double n = wholes * den;
        if (std::abs(n - std::round(n)) < 1.0e-6) {
            const int num = static_cast<int>(std::round(n));
            return den == 1 || num % den == 0 ? juce::String(num / den) : unitFraction(num, den);
        }
    }
    return {};
}
} // namespace

//==============================================================================
EnvSeqEditor::EnvSeqEditor(ModerProcessor& p, int i, juce::Colour a) : processor(p), index(i), accent(a) {
    shape = processor.envSeqPattern(index, processor.envSeqPatternIndex(index));
    fitView();
    startTimerHz(30);
}

void EnvSeqEditor::timerCallback() {
    if (!isShowing())
        return;
    auto& state = processor.state();
    auto raw = [&](const char* n) { return state.getRawParameterValue(params::envSeqId(index + 1, n))->load(); };
    bool changed = false;

    const int pat = processor.envSeqPatternIndex(index);
    if (drag == Drag::None) {
        const auto s = processor.envSeqPattern(index, pat);
        if (s != shape || pat != pattern) {
            shape = s;
            pattern = pat;
            if (autoFit)
                fitView();
            changed = true;
        }
    }
    const int g = params::kEnvSeqGridSteps[static_cast<size_t>(juce::jlimit(0, static_cast<int>(params::kEnvSeqGridSteps.size()) - 1,
                                                                             juce::roundToInt(raw("grid"))))];
    const bool bi = raw("bipolar") > 0.5f, lp = raw("mode") > 0.5f;
    const double sb = raw("sync") > 0.5f ? moder::lfoBeatsPerCycle(juce::roundToInt(raw("division"))) : 0.0;
    const float pos = processor.uiVoices().envSeqPos[static_cast<size_t>(index)].load(std::memory_order_relaxed);
    if (g != gridSteps || sb != syncBeats || bi != bipolar || lp != loop || std::abs(pos - playPos) > 1.0e-5f) {
        gridSteps = g;
        syncBeats = sb;
        bipolar = bi;
        loop = lp;
        playPos = pos;
        changed = true;
    }
    if (changed)
        repaint();
}

juce::Rectangle<float> EnvSeqEditor::plot() const {
    return getLocalBounds().toFloat().withTrimmedBottom(18.0f).withTrimmedLeft(30.0f).reduced(8.0f, 8.0f);
}

float EnvSeqEditor::xToPx(double u) const {
    const auto p = plot();
    return p.getX() + static_cast<float>((u - viewStart) / viewLen) * p.getWidth();
}

double EnvSeqEditor::pxToX(float px) const {
    const auto p = plot();
    return viewStart + static_cast<double>((px - p.getX()) / juce::jmax(1.0f, p.getWidth())) * viewLen;
}

float EnvSeqEditor::yToPx(float v) const {
    const auto p = plot();
    return p.getBottom() - v * p.getHeight();
}

float EnvSeqEditor::pxToY(float py) const {
    const auto p = plot();
    return juce::jlimit(0.0f, 1.0f, (p.getBottom() - py) / juce::jmax(1.0f, p.getHeight()));
}

double EnvSeqEditor::snap(double u, bool free) const {
    u = juce::jlimit(0.0, static_cast<double>(kEnvSeqMaxLength), u);
    if (free || gridSteps <= 0)
        return u;
    return std::round(u * gridSteps) / gridSteps;
}

void EnvSeqEditor::fitView() {
    viewStart = 0.0;
    viewLen = juce::jlimit(1.0, kMaxViewLen, std::ceil(envSeqLength(shape) + 1.0e-6) + 1.0); // a free unit to draw into
    autoFit = true;
}

EnvSeqEditor::Hit EnvSeqEditor::hitAt(juce::Point<float> m) const {
    Hit best;
    float bestD = kHitRadius;
    for (int i = 0; i < shape.count; ++i) {
        const auto& pt = shape.points[static_cast<size_t>(i)];
        const float d = m.getDistanceFrom({xToPx(pt.x), yToPx(pt.y)});
        if (d < bestD) {
            bestD = d;
            best = {Drag::Point, i};
        }
    }
    if (best.kind != Drag::None)
        return best;
    for (int i = 0; i + 1 < shape.count; ++i) {
        const auto& a = shape.points[static_cast<size_t>(i)];
        const auto& b = shape.points[static_cast<size_t>(i + 1)];
        if (xToPx(b.x) - xToPx(a.x) < 2.0f * kHitRadius)
            continue; // too narrow to hold a handle
        const double mx = 0.5 * (a.x + b.x);
        const float d = m.getDistanceFrom({xToPx(mx), yToPx(envSeqShapeAt(shape, mx))});
        if (d < bestD) {
            bestD = d;
            best = {Drag::Curve, i};
        }
    }
    return best;
}

void EnvSeqEditor::commit() {
    pattern = processor.envSeqPatternIndex(index); // a CC may have switched it
    processor.setEnvSeqPattern(index, pattern, shape);
    shape = processor.envSeqPattern(index, pattern);
    repaint();
}

void EnvSeqEditor::setPoint(double x, float y) {
    for (int i = 0; i < shape.count; ++i) {
        auto& pt = shape.points[static_cast<size_t>(i)];
        if (std::abs(static_cast<double>(pt.x) - x) < 1.0e-4) {
            pt.y = y;
            return;
        }
    }
    if (shape.count >= kEnvSeqMaxPoints)
        return;
    int at = shape.count;
    for (int i = 0; i < shape.count; ++i)
        if (static_cast<double>(shape.points[static_cast<size_t>(i)].x) > x) {
            at = i;
            break;
        }
    for (int i = shape.count; i > at; --i)
        shape.points[static_cast<size_t>(i)] = shape.points[static_cast<size_t>(i - 1)];
    shape.points[static_cast<size_t>(at)] = {static_cast<float>(x), y, 0.0f};
    ++shape.count;
}

// Freehand: the points between the two mouse positions are replaced by the line between them (at grid
// positions when snapping, else at the mouse positions).
void EnvSeqEditor::drawTo(juce::Point<float> from, juce::Point<float> to, bool free) {
    if (to.x < from.x)
        std::swap(from, to);
    const double x0 = juce::jlimit(0.0, static_cast<double>(kEnvSeqMaxLength), pxToX(from.x));
    const double x1 = juce::jlimit(0.0, static_cast<double>(kEnvSeqMaxLength), pxToX(to.x));
    auto yAt = [&](double x) {
        if (x1 - x0 < 1.0e-9)
            return pxToY(to.y);
        const float t = static_cast<float>((x - x0) / (x1 - x0));
        return pxToY(from.y + (to.y - from.y) * t);
    };
    const bool grid = !free && gridSteps > 0;
    const double s0 = grid ? snap(x0, false) : x0, s1 = grid ? snap(x1, false) : x1;

    // Drop the points strictly inside (the first point stays: it is the start)
    int w = 0;
    for (int i = 0; i < shape.count; ++i) {
        const auto& pt = shape.points[static_cast<size_t>(i)];
        const bool inside = i > 0 && pt.x > s0 + 1.0e-4 && pt.x < s1 - 1.0e-4;
        if (!inside)
            shape.points[static_cast<size_t>(w++)] = pt;
    }
    shape.count = w;

    if (grid) {
        const double step = 1.0 / gridSteps;
        for (double x = s0; x <= s1 + 1.0e-9; x += step)
            setPoint(x, yAt(juce::jlimit(x0, x1, x)));
    } else {
        setPoint(x0, yAt(x0));
        setPoint(x1, yAt(x1));
    }
}

void EnvSeqEditor::mouseDown(const juce::MouseEvent& e) {
    const auto hit = hitAt(e.position);
    if (e.mods.isPopupMenu()) {
        if (hit.kind == Drag::Point && hit.index > 0 && shape.count > 2) {
            for (int i = hit.index; i + 1 < shape.count; ++i)
                shape.points[static_cast<size_t>(i)] = shape.points[static_cast<size_t>(i + 1)];
            --shape.count;
            commit();
        } else if (hit.kind == Drag::None) {
            showMenu();
        }
        return;
    }
    autoFit = false; // the view stays put while editing
    drag = hit.kind;
    dragIndex = hit.index;
    if (drag == Drag::Curve) {
        dragCurveStart = shape.points[static_cast<size_t>(dragIndex)].curve;
        dragStartY = e.position.y;
    } else if (drag == Drag::None) {
        drag = Drag::Draw;
        lastDraw = e.position;
        drawTo(e.position, e.position, e.mods.isAltDown());
        commit();
    }
}

void EnvSeqEditor::mouseDrag(const juce::MouseEvent& e) {
    // Past the right edge: the view grows, so the envelope can be pulled on and on
    const auto p = plot();
    if ((drag == Drag::Point || drag == Drag::Draw) && e.position.x > p.getRight() && viewLen < kMaxViewLen) {
        viewLen = juce::jmin(kMaxViewLen, viewLen * 1.04);
        repaint();
    }
    if (drag == Drag::Point && dragIndex >= 0 && dragIndex < shape.count) {
        auto& pt = shape.points[static_cast<size_t>(dragIndex)];
        pt.y = pxToY(e.position.y);
        if (dragIndex > 0) {
            const double lo = shape.points[static_cast<size_t>(dragIndex - 1)].x + kEnvSeqMinGap;
            const double hi = dragIndex + 1 < shape.count ? shape.points[static_cast<size_t>(dragIndex + 1)].x - kEnvSeqMinGap
                                                          : static_cast<double>(kEnvSeqMaxLength);
            pt.x = static_cast<float>(juce::jlimit(lo, juce::jmax(lo, hi), snap(pxToX(e.position.x), e.mods.isAltDown())));
        }
        commit();
    } else if (drag == Drag::Curve && dragIndex >= 0 && dragIndex + 1 < shape.count) {
        const auto& a = shape.points[static_cast<size_t>(dragIndex)];
        const auto& b = shape.points[static_cast<size_t>(dragIndex + 1)];
        const float up = (dragStartY - e.position.y) / 120.0f; // dragging up lifts the middle of the segment
        const float dir = b.y >= a.y ? -1.0f : 1.0f;
        shape.points[static_cast<size_t>(dragIndex)].curve = juce::jlimit(-1.0f, 1.0f, dragCurveStart + dir * up);
        commit();
    } else if (drag == Drag::Draw) {
        drawTo(lastDraw, e.position, e.mods.isAltDown());
        lastDraw = e.position;
        commit();
    }
}

void EnvSeqEditor::mouseUp(const juce::MouseEvent&) {
    drag = Drag::None;
    dragIndex = -1;
}

void EnvSeqEditor::mouseMove(const juce::MouseEvent& e) {
    const auto h = hitAt(e.position);
    if (h.kind != hover.kind || h.index != hover.index) {
        hover = h;
        setMouseCursor(h.kind == Drag::Point   ? juce::MouseCursor::DraggingHandCursor
                       : h.kind == Drag::Curve ? juce::MouseCursor::UpDownResizeCursor
                                               : juce::MouseCursor::CrosshairCursor);
        repaint();
    }
}

void EnvSeqEditor::mouseExit(const juce::MouseEvent&) {
    if (hover.kind != Drag::None) {
        hover = {};
        repaint();
    }
}

void EnvSeqEditor::mouseDoubleClick(const juce::MouseEvent& e) {
    const auto hit = hitAt(e.position);
    if (hit.kind == Drag::Point && hit.index > 0 && shape.count > 2) { // remove the point
        for (int i = hit.index; i + 1 < shape.count; ++i)
            shape.points[static_cast<size_t>(i)] = shape.points[static_cast<size_t>(i + 1)];
        --shape.count;
        commit();
    } else if (hit.kind == Drag::Curve) { // straighten the segment
        shape.points[static_cast<size_t>(hit.index)].curve = 0.0f;
        commit();
    }
}

void EnvSeqEditor::mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& w) {
    autoFit = false;
    const bool scroll = e.mods.isShiftDown() || std::abs(w.deltaX) > std::abs(w.deltaY);
    if (scroll) {
        const float d = std::abs(w.deltaX) > std::abs(w.deltaY) ? w.deltaX : w.deltaY;
        viewStart = juce::jlimit(0.0, juce::jmax(0.0, kMaxViewLen - viewLen), viewStart - static_cast<double>(d) * viewLen * 0.5);
    } else {
        const double anchor = pxToX(e.position.x);
        const double len = juce::jlimit(kMinViewLen, kMaxViewLen, viewLen * std::pow(2.0, -static_cast<double>(w.deltaY) * 2.0));
        viewStart = juce::jlimit(0.0, juce::jmax(0.0, kMaxViewLen - len), anchor - (anchor - viewStart) * len / viewLen);
        viewLen = len;
    }
    repaint();
}

void EnvSeqEditor::showMenu() {
    juce::PopupMenu m, shapes;
    shapes.addItem(10, "Decay");
    shapes.addItem(11, "Ramp up");
    shapes.addItem(12, "Ramp down");
    shapes.addItem(13, "Triangle");
    shapes.addItem(14, "Sine");
    shapes.addItem(15, "Square");
    shapes.addItem(16, "Flat");
    m.addSubMenu("Shape", shapes);
    m.addSeparator();
    m.addItem(20, "Repeat (double the length)", shape.count * 2 <= kEnvSeqMaxPoints && envSeqLength(shape) * 2.0 <= kEnvSeqMaxLength);
    m.addItem(21, "Stretch x2", envSeqLength(shape) * 2.0 <= kEnvSeqMaxLength);
    m.addItem(22, "Squeeze x1/2");
    m.addItem(23, "Flip vertically");
    m.addItem(24, "Straighten all curves");
    m.addSeparator();
    m.addItem(30, "Fit view");
    juce::Component::SafePointer<EnvSeqEditor> safe(this);
    m.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this).withMousePosition(), [safe](int id) {
        if (safe != nullptr && id > 0)
            safe->applyPreset(id);
    });
}

void EnvSeqEditor::applyPreset(int id) {
    auto set = [this](std::initializer_list<EnvSeqPoint> pts) {
        shape = {};
        for (const auto& p : pts)
            shape.points[static_cast<size_t>(shape.count++)] = p;
    };
    const float len = static_cast<float>(envSeqLength(shape));
    switch (id) {
        case 10: set({{0.0f, 1.0f, -0.5f}, {1.0f, 0.0f, 0.0f}}); break;
        case 11: set({{0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 0.0f}}); break;
        case 12: set({{0.0f, 1.0f, 0.0f}, {1.0f, 0.0f, 0.0f}}); break;
        case 13: set({{0.0f, 0.0f, 0.0f}, {0.5f, 1.0f, 0.0f}, {1.0f, 0.0f, 0.0f}}); break;
        case 14: set({{0.0f, 0.5f, -0.35f}, {0.25f, 1.0f, 0.35f}, {0.5f, 0.5f, -0.35f}, {0.75f, 0.0f, 0.35f}, {1.0f, 0.5f, 0.0f}}); break;
        case 15: set({{0.0f, 1.0f, 0.0f}, {0.495f, 1.0f, 0.0f}, {0.5f, 0.0f, 0.0f}, {0.995f, 0.0f, 0.0f}, {1.0f, 1.0f, 0.0f}}); break;
        case 16: set({{0.0f, 0.5f, 0.0f}, {1.0f, 0.5f, 0.0f}}); break;
        case 20: {
            const int n = shape.count;
            for (int i = 1; i < n && shape.count < kEnvSeqMaxPoints; ++i) {
                auto pt = shape.points[static_cast<size_t>(i)];
                pt.x += len;
                shape.points[static_cast<size_t>(shape.count++)] = pt;
            }
            // the copy starts from the first point's level: a jump at the seam when the ends differ
            if (n > 0 && !juce::exactlyEqual(shape.points[0].y, shape.points[static_cast<size_t>(n - 1)].y) && shape.count < kEnvSeqMaxPoints) {
                setPoint(len + kEnvSeqMinGap * 2.0f, shape.points[0].y);
                shape.points[static_cast<size_t>(n - 1)].curve = 0.0f;
            }
            break;
        }
        case 21:
        case 22:
            for (int i = 0; i < shape.count; ++i)
                shape.points[static_cast<size_t>(i)].x *= id == 21 ? 2.0f : 0.5f;
            break;
        case 23:
            for (int i = 0; i < shape.count; ++i) {
                auto& pt = shape.points[static_cast<size_t>(i)];
                pt.y = 1.0f - pt.y;
                pt.curve = -pt.curve;
            }
            break;
        case 24:
            for (int i = 0; i < shape.count; ++i)
                shape.points[static_cast<size_t>(i)].curve = 0.0f;
            break;
        case 30: fitView(); repaint(); return;
        default: return;
    }
    commit();
    fitView();
}

void EnvSeqEditor::paint(juce::Graphics& g) {
    const auto bounds = getLocalBounds().toFloat().withTrimmedBottom(18.0f).withTrimmedLeft(30.0f);
    const auto p = plot();
    g.setColour(theme::well);
    g.fillRoundedRectangle(bounds, 8.0f);

    const double len = envSeqLength(shape);
    const double v0 = viewStart, v1 = viewStart + viewLen;
    g.saveState();
    g.reduceClipRegion(bounds.toNearestInt());

    // Past the end: shaded
    if (const float endPx = xToPx(len); endPx < bounds.getRight()) {
        g.setColour(theme::textMuted.withAlpha(0.06f));
        g.fillRect(juce::Rectangle<float>(endPx, bounds.getY(), bounds.getRight() - endPx, bounds.getHeight()));
    }

    // Horizontal guides: quarters; the zero line stands out when bipolar
    for (int k = 0; k <= 4; ++k) {
        const float y = yToPx(static_cast<float>(k) / 4.0f);
        const bool zero = bipolar && k == 2;
        g.setColour(zero ? theme::textMuted.withAlpha(0.45f) : theme::textMuted.withAlpha(k == 0 || k == 4 ? 0.18f : 0.1f));
        g.drawHorizontalLine(juce::roundToInt(y), p.getX(), p.getRight());
    }

    // Vertical grid: subdivisions faint, units strong (thinned when zoomed far out)
    const float unitPx = p.getWidth() / static_cast<float>(viewLen);
    int unitEvery = 1;
    while (unitPx * static_cast<float>(unitEvery) < 28.0f)
        unitEvery *= 2;
    const int subs = gridSteps > 0 ? gridSteps : 4;
    const bool showSubs = unitPx / static_cast<float>(subs) >= 6.0f;
    const bool labelSubs = unitPx / static_cast<float>(subs) >= 34.0f;
    // X-axis labels (drawn after the clip is lifted, below the well): units, or note values when synced
    struct AxisLabel { float x; juce::String text; bool strong; };
    std::vector<AxisLabel> axisLabels;
    auto label = [&](double pos, int k, int den) {
        if (syncBeats > 0.0)
            if (auto t = noteFraction(pos * syncBeats); t.isNotEmpty())
                return t;
        return k == 0 ? juce::String(juce::roundToInt(pos)) : unitFraction(k, den);
    };
    for (int u = static_cast<int>(std::floor(v0)); u <= static_cast<int>(std::ceil(v1)); ++u) {
        if (showSubs)
            for (int k = 1; k < subs; ++k) {
                const float x = xToPx(u + static_cast<double>(k) / subs);
                g.setColour(theme::textMuted.withAlpha(0.08f));
                g.drawVerticalLine(juce::roundToInt(x), p.getY(), p.getBottom());
                if (labelSubs)
                    axisLabels.push_back({x, label(u + static_cast<double>(k) / subs, k, subs), false});
            }
        if (u % unitEvery == 0) {
            const float x = xToPx(u);
            g.setColour(theme::textMuted.withAlpha(0.28f));
            g.drawVerticalLine(juce::roundToInt(x), p.getY(), p.getBottom());
            if (u > 0)
                axisLabels.push_back({x, label(u, 0, 1), true});
        }
    }

    // The curve (and its loop repeats, faded), filled from the baseline
    const float base = yToPx(bipolar ? 0.5f : 0.0f);
    auto curvePath = [&](double from, double to, double offset) {
        juce::Path path;
        const float xa = juce::jmax(p.getX(), xToPx(from)), xb = juce::jmin(p.getRight(), xToPx(to));
        bool started = false;
        for (float x = xa; x <= xb + 0.5f; x += 1.0f) {
            const float px = juce::jmin(x, xb);
            const float y = yToPx(envSeqShapeAt(shape, pxToX(px) - offset));
            if (!started) {
                path.startNewSubPath(px, y);
                started = true;
            } else {
                path.lineTo(px, y);
            }
        }
        return path;
    };
    auto drawCurve = [&](double from, double to, double offset, float alpha) {
        if (xToPx(to) < p.getX() || xToPx(from) > p.getRight())
            return;
        auto line = curvePath(from, to, offset);
        if (line.isEmpty())
            return;
        auto fill = line;
        const auto b = line.getBounds();
        fill.lineTo(b.getRight(), base);
        fill.lineTo(b.getX(), base);
        fill.closeSubPath();
        g.setColour(accent.withAlpha(0.14f * alpha));
        g.fillPath(fill);
        g.setColour(accent.withAlpha(alpha));
        g.strokePath(line, juce::PathStrokeType(2.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    };
    drawCurve(0.0, len, 0.0, 1.0f);
    if (loop) {
        for (double start = len; start < v1 && start < kMaxViewLen; start += len)
            drawCurve(start, start + len, start, 0.3f);
    } else if (len < v1) { // one shot: holds the last level
        const float y = yToPx(shape.count > 0 ? shape.points[static_cast<size_t>(shape.count - 1)].y : 0.0f);
        g.setColour(accent.withAlpha(0.3f));
        g.drawLine(xToPx(len), y, p.getRight(), y, 2.0f);
    }

    // End marker
    {
        const float x = xToPx(len);
        g.setColour(accent.withAlpha(0.7f));
        g.fillRect(juce::Rectangle<float>(x - 1.0f, p.getY(), 2.0f, p.getHeight()));
        g.setFont(theme::font(9.5f, true));
        g.drawText(loop ? "LOOP" : "END", juce::Rectangle<float>(x + 4.0f, bounds.getY() + 2.0f, 40.0f, 12.0f), juce::Justification::centredLeft);
    }

    // Curve handles, then the points
    for (int i = 0; i + 1 < shape.count; ++i) {
        const auto& a = shape.points[static_cast<size_t>(i)];
        const auto& b = shape.points[static_cast<size_t>(i + 1)];
        if (xToPx(b.x) - xToPx(a.x) < 2.0f * kHitRadius)
            continue;
        const double mx = 0.5 * (a.x + b.x);
        const juce::Point<float> c{xToPx(mx), yToPx(envSeqShapeAt(shape, mx))};
        const bool hot = (hover.kind == Drag::Curve && hover.index == i) || (drag == Drag::Curve && dragIndex == i);
        const float r = hot ? 4.5f : 3.0f;
        g.setColour(theme::panel);
        g.fillEllipse(c.x - r, c.y - r, 2.0f * r, 2.0f * r);
        g.setColour(accent.withAlpha(hot ? 1.0f : 0.6f));
        g.drawEllipse(c.x - r, c.y - r, 2.0f * r, 2.0f * r, 1.5f);
    }
    for (int i = 0; i < shape.count; ++i) {
        const auto& pt = shape.points[static_cast<size_t>(i)];
        const juce::Point<float> c{xToPx(pt.x), yToPx(pt.y)};
        const bool hot = (hover.kind == Drag::Point && hover.index == i) || (drag == Drag::Point && dragIndex == i);
        const float r = hot ? 5.5f : 4.0f;
        g.setColour(accent);
        g.fillEllipse(c.x - r, c.y - r, 2.0f * r, 2.0f * r);
        g.setColour(theme::panel);
        g.drawEllipse(c.x - r, c.y - r, 2.0f * r, 2.0f * r, 1.5f);
    }

    // Playhead
    if (playPos >= 0.0f) {
        const float x = xToPx(playPos);
        g.setColour(theme::textStrong.withAlpha(0.5f));
        g.drawVerticalLine(juce::roundToInt(x), p.getY(), p.getBottom());
        const float y = yToPx(envSeqShapeAt(shape, playPos));
        g.setColour(theme::textStrong);
        g.fillEllipse(x - 3.5f, y - 3.5f, 7.0f, 7.0f);
    }

    // Value readout of the point under the mouse / being dragged
    const int shownPoint = drag == Drag::Point ? dragIndex : hover.kind == Drag::Point ? hover.index : -1;
    if (shownPoint >= 0 && shownPoint < shape.count) {
        const auto& pt = shape.points[static_cast<size_t>(shownPoint)];
        const int v = juce::roundToInt((bipolar ? 2.0f * pt.y - 1.0f : pt.y) * 100.0f);
        const auto text = juce::String(v) + "%  @ " + juce::String(pt.x, juce::exactlyEqual(pt.x, std::floor(pt.x)) ? 0 : 3);
        const auto font = theme::font(10.5f, true);
        const float w = juce::GlyphArrangement::getStringWidth(font, text) + 12.0f, h = 16.0f;
        const float x = juce::jlimit(p.getX(), p.getRight() - w, xToPx(pt.x) - w * 0.5f);
        const float y = juce::jlimit(bounds.getY() + 2.0f, bounds.getBottom() - h - 2.0f, yToPx(pt.y) - h - 9.0f);
        g.setColour(theme::textStrong);
        g.fillRoundedRectangle(x, y, w, h, 4.0f);
        g.setColour(juce::Colours::white);
        g.setFont(font);
        g.drawText(text, juce::Rectangle<float>(x, y, w, h), juce::Justification::centred);
    }
    g.restoreState();
    for (const auto& l : axisLabels) {
        if (l.x < bounds.getX() || l.x > bounds.getRight())
            continue;
        g.setColour(l.strong ? theme::text : theme::textMuted.withAlpha(0.8f));
        g.setFont(theme::font(l.strong ? 10.5f : 10.0f, l.strong));
        g.drawText(l.text, juce::Rectangle<float>(l.x - 20.0f, bounds.getBottom() + 2.0f, 40.0f, 14.0f), juce::Justification::centred);
    }

    // Value scale on the left
    g.setColour(theme::textMuted);
    g.setFont(theme::font(9.5f));
    for (int k = 0; k <= 4; k += 2) {
        const float y = yToPx(static_cast<float>(k) / 4.0f);
        const int v = bipolar ? (k - 2) * 50 : k * 25;
        g.drawText(juce::String(v), juce::Rectangle<float>(0.0f, y - 7.0f, 26.0f, 14.0f), juce::Justification::centredRight);
    }
}

//==============================================================================
namespace {
std::optional<ModerProcessor::EnvSeqPattern> envSeqClipboard; // shared by the envelope sequencers
}

std::unique_ptr<PatternBar> makeEnvSeqPatternBar(ModerProcessor& p, int i, juce::Colour accent) {
    PatternBar::Patterns ps;
    ps.count = params::kEnvSeqPatterns;
    ps.selected = [&p, i] { return p.envSeqPatternIndex(i); };
    ps.select = [&p, i](int n) { p.selectEnvSeqPattern(i, n); };
    ps.edited = [&p, i](int n) { return p.envSeqPattern(i, n) != ModerProcessor::defaultEnvSeqPattern(); };
    ps.copy = [&p, i](int n) { envSeqClipboard = p.envSeqPattern(i, n); };
    ps.paste = [&p, i](int n) {
        if (envSeqClipboard)
            p.setEnvSeqPattern(i, n, *envSeqClipboard);
    };
    ps.reset = [&p, i](int n) { p.setEnvSeqPattern(i, n, ModerProcessor::defaultEnvSeqPattern()); };
    ps.canPaste = [] { return envSeqClipboard.has_value(); };
    return std::make_unique<PatternBar>(p, params::envSeqId(i + 1, "cc"), accent, std::move(ps));
}

//==============================================================================
EnvSeqPanel::EnvSeqPanel(ModerProcessor& p, int i, juce::Colour accent)
    : editor(p, i, accent),
      mode(p.state(), params::envSeqId(i + 1, "mode"), accent, "One Shot: plays once and holds the last level\nLoop: repeats"),
      trigger(p.state(), params::envSeqId(i + 1, "trigger"), accent,
              "Free: one clock for every voice (locks to the host beat when synced)\nRetrigger: restarts on every note"),
      grid(p.state(), params::envSeqId(i + 1, "grid"), accent, "Snap: subdivisions of a unit (hold Alt to place freely)"),
      rate(p.state(), params::envSeqId(i + 1, "rate"), "Rate", accent),
      division(p.state(), params::envSeqId(i + 1, "division"), "Unit", accent),
      amount(p.state(), params::envSeqId(i + 1, "amount"), "Amount", accent) {
    sync.setButtonText("SYNC");
    sync.setTooltip("Lock a unit to the host tempo (straight, dotted, triplet)");
    sync.setColour(juce::ToggleButton::tickColourId, accent);
    sync.onStateChange = [this] { updateLook(); };
    bipolar.setButtonText("BIPOLAR");
    bipolar.setTooltip("On: modulates around 0 (bottom = -100 %, middle = 0)\nOff: 0 at the bottom");
    bipolar.setColour(juce::ToggleButton::tickColourId, accent);
    division.slider.setTooltip("The length of one unit of the timeline");

    for (auto* c : std::initializer_list<juce::Component*>{&editor, &sync, &bipolar, &mode, &trigger, &grid, &rate, &division, &amount})
        addAndMakeVisible(c);

    syncAttachment = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(p.state(), params::envSeqId(i + 1, "sync"), sync);
    bipolarAttachment =
        std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(p.state(), params::envSeqId(i + 1, "bipolar"), bipolar);
    updateLook();
}

void EnvSeqPanel::updateLook() {
    const bool synced = sync.getToggleState();
    rate.setVisible(!synced);
    division.setVisible(synced);
}

void EnvSeqPanel::paint(juce::Graphics& g) {
    g.setColour(theme::textMuted);
    g.setFont(theme::font(10.5f, true));
    g.drawText("MODE", modeLabel, juce::Justification::centredRight);
    g.drawText("TRIGGER", triggerLabel, juce::Justification::centredRight);
    g.drawText("GRID", gridLabel, juce::Justification::centredRight);
}

void EnvSeqPanel::resized() {
    auto b = getLocalBounds();
    auto controls = b.removeFromRight(juce::jmin(460, b.getWidth() / 3));
    b.removeFromRight(18);
    editor.setBounds(b);

    auto top = controls.removeFromTop(26);
    controls.removeFromTop(6);
    sync.setBounds(top.removeFromLeft(76));
    bipolar.setBounds(top.removeFromLeft(96));
    mode.setBounds(top.removeFromRight(104).withSizeKeepingCentre(104, 24));
    top.removeFromRight(6);
    modeLabel = top;

    auto knobs = controls.removeFromTop(juce::jmin(96, controls.getHeight()));
    const int w = juce::jmin(80, knobs.getWidth() / 5);
    auto first = knobs.removeFromLeft(w);
    rate.setBounds(first);
    division.setBounds(first);
    amount.setBounds(knobs.removeFromLeft(w));
    knobs.removeFromLeft(10);
    auto rows = knobs.reduced(0, 10);
    auto row1 = rows.removeFromTop(rows.getHeight() / 2);
    trigger.setBounds(row1.removeFromRight(104).withSizeKeepingCentre(104, 24));
    row1.removeFromRight(6);
    triggerLabel = row1;
    grid.setBounds(rows.removeFromRight(104).withSizeKeepingCentre(104, 24));
    rows.removeFromRight(6);
    gridLabel = rows;
}

} // namespace moder
