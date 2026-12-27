#include "ModSeqPanel.h"

#include "Theme.h"
#include "../Parameters.h"
#include "moder/Modulation.h"

#include <optional>

namespace moder {

namespace {
const juce::StringArray kShapeNames{"Flat", "Ramp up", "Ramp down", "Triangle"};
constexpr float kEdgeGrab = 6.0f, kHandleRadius = 7.0f, kChipHeight = 16.0f;
} // namespace

void drawModSeqShapeIcon(juce::Graphics& g, juce::Rectangle<float> r, ModSeqShape shape, float curve, juce::Colour c, bool filled) {
    juce::Path line;
    constexpr int kPoints = 20;
    for (int n = 0; n <= kPoints; ++n) {
        const float x = static_cast<float>(n) / kPoints;
        const juce::Point<float> pt{r.getX() + r.getWidth() * x, r.getBottom() - r.getHeight() * modSeqShapeAt(shape, curve, x)};
        if (n == 0)
            line.startNewSubPath(pt);
        else
            line.lineTo(pt);
    }
    if (filled) {
        auto area = line;
        area.lineTo(r.getBottomRight());
        area.lineTo(r.getBottomLeft());
        area.closeSubPath();
        g.setColour(c.withMultipliedAlpha(0.3f));
        g.fillPath(area);
    }
    g.setColour(c);
    g.strokePath(line, juce::PathStrokeType(1.5f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
}

//==============================================================================
ModSeqSteps::ModSeqSteps(ModerProcessor& p, int i, juce::Colour a) : processor(p), index(i), accent(a) {
    startTimerHz(30);
}

void ModSeqSteps::timerCallback() {
    if (!isShowing())
        return;
    auto& state = processor.state();
    auto raw = [&](const char* n) { return state.getRawParameterValue(params::modSeqId(index + 1, n))->load(); };

    ModSeqSettings s;
    pattern = processor.modSeqPatternIndex(index);
    s.steps = processor.modSeqPattern(index, pattern);
    s.length = juce::jlimit(1, kModSeqMaxSteps, juce::roundToInt(raw("length")));
    s.swing = raw("swing");

    const float phase = processor.uiVoices().modSeqPhase[static_cast<size_t>(index)].load(std::memory_order_relaxed);
    const int step = phase < 0.0f ? -1 : modSeqStepAt(s, phase);

    if (s.steps != shown || s.length != shownLength || step != playStep) {
        shown = s.steps;
        shownLength = s.length;
        playStep = step;
        repaint();
    }
}

juce::Rectangle<float> ModSeqSteps::stepArea() const {
    return getLocalBounds().toFloat().withTrimmedBottom(18.0f + kChipHeight + 2.0f); // chips + step numbers below
}

juce::Rectangle<float> ModSeqSteps::chipRow() const {
    const auto a = stepArea();
    return {a.getX(), a.getBottom() + 2.0f, a.getWidth(), kChipHeight};
}

juce::Rectangle<float> ModSeqSteps::cellOf(int step) const {
    const auto area = stepArea();
    const float stepW = area.getWidth() / static_cast<float>(kModSeqMaxSteps);
    const auto column = juce::Rectangle<float>(area.getX() + stepW * static_cast<float>(step), area.getY(), stepW, area.getHeight());
    return column.reduced(juce::jmin(3.0f, stepW * 0.12f), 6.0f);
}

bool ModSeqSteps::hasCurve(int step) const {
    return shown.shapes[static_cast<size_t>(step)] != ModSeqShape::Flat && shown.levels[static_cast<size_t>(step)] > 0.05f;
}

// The curve dot: at the middle of the first bend (the triangle's rising half), on the curve.
juce::Point<float> ModSeqSteps::curveHandle(int step) const {
    const auto k = static_cast<size_t>(step);
    const auto cell = cellOf(step);
    const float w = juce::jlimit(kModSeqMinWidth, 1.0f, shown.widths[k]);
    const float x = shown.shapes[k] == ModSeqShape::Triangle ? 0.25f : 0.5f;
    const float y = shown.levels[k] * modSeqShapeAt(shown.shapes[k], shown.curves[k], x);
    return {cell.getX() + cell.getWidth() * w * x, cell.getBottom() - cell.getHeight() * y};
}

int ModSeqSteps::stepAt(float x) const {
    const auto area = stepArea();
    if (area.getWidth() <= 0.0f)
        return -1;
    return juce::jlimit(0, kModSeqMaxSteps - 1, static_cast<int>((x - area.getX()) / area.getWidth() * kModSeqMaxSteps));
}

float ModSeqSteps::valueAt(float y) const {
    const auto area = stepArea().reduced(0.0f, 6.0f);
    return juce::jlimit(0.0f, 1.0f, (area.getBottom() - y) / juce::jmax(1.0f, area.getHeight()));
}

ModSeqSteps::Target ModSeqSteps::targetAt(juce::Point<float> m) const {
    if (chipRow().contains(m))
        return {Hit::Chip, stepAt(m.x)};
    if (!stepArea().contains(m))
        return {};
    const int s = stepAt(m.x);
    // The curve dots of this step and its neighbours, then the width edges, else drawing levels
    for (int k : {s, s - 1, s + 1})
        if (k >= 0 && k < kModSeqMaxSteps && hasCurve(k) && m.getDistanceFrom(curveHandle(k)) < kHandleRadius)
            return {Hit::Curve, k};
    for (int k : {s, s - 1}) {
        if (k < 0)
            continue;
        const auto cell = cellOf(k);
        const float edge = cell.getX() + cell.getWidth() * juce::jlimit(kModSeqMinWidth, 1.0f, shown.widths[static_cast<size_t>(k)]);
        const float top = cell.getBottom() - cell.getHeight() * shown.levels[static_cast<size_t>(k)];
        if (std::abs(m.x - edge) < kEdgeGrab && m.y >= juce::jmin(top, cell.getBottom() - 14.0f) - 4.0f)
            return {Hit::Width, k};
    }
    return {Hit::Level, s};
}

void ModSeqSteps::setHover(Target t) {
    if (t.hit != hover.hit || t.step != hover.step) {
        hover = t;
        setMouseCursor(t.hit == Hit::Width   ? juce::MouseCursor::LeftRightResizeCursor
                       : t.hit == Hit::Curve ? juce::MouseCursor::UpDownResizeCursor
                       : t.hit == Hit::Chip  ? juce::MouseCursor::PointingHandCursor
                                             : juce::MouseCursor::CrosshairCursor);
        repaint();
    }
}

void ModSeqSteps::update(const std::function<void(ModSeqPattern&)>& change) {
    pattern = processor.modSeqPatternIndex(index); // a CC may have switched it since the last tick
    auto p = processor.modSeqPattern(index, pattern);
    change(p);
    processor.setModSeqPattern(index, pattern, p);
    shown = processor.modSeqPattern(index, pattern);
    repaint();
}

void ModSeqSteps::showShapeMenu(int step) {
    if (step < 0 || step >= kModSeqMaxSteps)
        return;
    const auto k = static_cast<size_t>(step);
    juce::PopupMenu menu;
    menu.addSectionHeader("Step " + juce::String(step + 1));
    for (int n = 0; n < static_cast<int>(ModSeqShape::Count); ++n) {
        juce::Image icon(juce::Image::ARGB, 28, 18, true);
        {
            juce::Graphics ig(icon);
            drawModSeqShapeIcon(ig, {2.0f, 2.0f, 24.0f, 14.0f}, static_cast<ModSeqShape>(n), 0.0f, accent, true);
        }
        auto drawable = std::make_unique<juce::DrawableImage>();
        drawable->setImage(icon);
        menu.addItem(n + 1, kShapeNames[n], true, static_cast<int>(shown.shapes[k]) == n, std::move(drawable));
    }
    menu.addSeparator();
    menu.addItem(100, "Full width", !juce::exactlyEqual(shown.widths[k], 1.0f));
    menu.addItem(101, "Straighten curve", !juce::exactlyEqual(shown.curves[k], 0.0f));
    juce::Component::SafePointer<ModSeqSteps> safe(this);
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this).withMousePosition(), [safe, k](int r) {
        if (safe == nullptr || r == 0)
            return;
        safe->update([k, r](ModSeqPattern& p) {
            if (r == 100)
                p.widths[k] = 1.0f;
            else if (r == 101)
                p.curves[k] = 0.0f;
            else
                p.shapes[k] = static_cast<ModSeqShape>(r - 1);
        });
    });
}

void ModSeqSteps::paintShapeAt(std::optional<juce::Point<int>> screenPos, ModSeqShape shape) {
    std::optional<int> over;
    if (screenPos) {
        const auto m = getLocalPoint(nullptr, *screenPos).toFloat();
        if (getLocalBounds().toFloat().contains(m))
            over = stepAt(m.x);
    }
    if (over && over != paintedStep) {
        const auto k = static_cast<size_t>(*over);
        update([k, shape](ModSeqPattern& p) { p.shapes[k] = shape; });
    }
    if (over != paintedStep) {
        paintedStep = over;
        repaint();
    }
}

void ModSeqSteps::paint(juce::Graphics& g) {
    const auto area = stepArea();
    const float stepW = area.getWidth() / static_cast<float>(kModSeqMaxSteps);

    g.setColour(theme::well);
    g.fillRoundedRectangle(area, 8.0f);

    const auto active = drag.hit != Hit::None ? drag : hover;
    for (int i = 0; i < kModSeqMaxSteps; ++i) {
        const auto k = static_cast<size_t>(i);
        const bool inPattern = i < shownLength;
        const auto column = juce::Rectangle<float>(area.getX() + stepW * static_cast<float>(i), area.getY(), stepW, area.getHeight());
        const auto cell = cellOf(i);

        if (i == playStep || paintedStep == i) {
            g.setColour(accent.withAlpha(0.16f));
            g.fillRoundedRectangle(column.reduced(1.0f, 2.0f), 5.0f);
        } else if (i % 4 == 0 && inPattern) {
            g.setColour(theme::grid);
            g.fillRoundedRectangle(cell, 4.0f);
        }

        const float v = shown.levels[k];
        const float w = juce::jlimit(kModSeqMinWidth, 1.0f, shown.widths[k]);
        const auto shape = shown.shapes[k];
        const auto colour = inPattern ? accent.withAlpha(i == playStep ? 1.0f : 0.8f) : theme::textMuted.withAlpha(0.18f);
        const float x0 = cell.getX(), wPx = juce::jmax(2.0f, cell.getWidth() * w), bottom = cell.getBottom();

        g.setColour(colour);
        if (shape == ModSeqShape::Flat) {
            const auto bar = cell.withTrimmedTop(cell.getHeight() * (1.0f - v)).withWidth(wPx);
            g.fillRoundedRectangle(bar.withHeight(juce::jmax(2.0f, bar.getHeight())), 3.0f);
        } else {
            juce::Path path;
            path.startNewSubPath(x0, bottom);
            constexpr int kPoints = 24;
            for (int n = 0; n <= kPoints; ++n) {
                const float x = static_cast<float>(n) / kPoints;
                path.lineTo(x0 + wPx * x, bottom - cell.getHeight() * v * modSeqShapeAt(shape, shown.curves[k], x));
            }
            path.lineTo(x0 + wPx, bottom);
            path.closeSubPath();
            g.fillPath(path);
            g.fillRect(juce::Rectangle<float>(x0, bottom - 2.0f, wPx, 2.0f)); // a floor, so a step at 0 still shows
        }

        // The touched step's handles: its width edge and its curve dot
        if (active.step == i && inPattern && active.hit != Hit::Chip) {
            const bool widthHot = active.hit == Hit::Width;
            g.setColour(widthHot ? theme::textStrong : accent.withAlpha(0.5f));
            g.fillRoundedRectangle(juce::Rectangle<float>(x0 + wPx - 1.5f, cell.getY(), 3.0f, cell.getHeight()), 1.5f);
            if (hasCurve(i)) {
                const auto c = curveHandle(i);
                const float r = active.hit == Hit::Curve ? 5.0f : 3.5f;
                g.setColour(theme::panel);
                g.fillEllipse(c.x - r, c.y - r, 2.0f * r, 2.0f * r);
                g.setColour(accent);
                g.drawEllipse(c.x - r, c.y - r, 2.0f * r, 2.0f * r, 1.5f);
            }
        }

        // Shape chip
        const auto chip = juce::Rectangle<float>(column.getX(), chipRow().getY(), column.getWidth(), kChipHeight).reduced(2.0f, 1.0f);
        const bool chipHot = active.hit == Hit::Chip && active.step == i;
        if (chipHot) {
            g.setColour(accent.withAlpha(0.15f));
            g.fillRoundedRectangle(chip, 3.0f);
        }
        drawModSeqShapeIcon(g, chip.reduced(3.0f, 3.0f), shape, shown.curves[k],
                            inPattern ? (chipHot ? accent : theme::textMuted) : theme::textMuted.withAlpha(0.35f), false);

        g.setColour(inPattern ? (i == playStep ? theme::textStrong : theme::textMuted) : theme::textMuted.withAlpha(0.4f));
        g.setFont(theme::font(10.0f, i == playStep));
        g.drawText(juce::String(i + 1), juce::Rectangle<float>(column.getX(), chipRow().getBottom() + 2.0f, column.getWidth(), 14.0f),
                   juce::Justification::centred);
    }

    // Pattern end marker
    if (shownLength < kModSeqMaxSteps) {
        const float x = area.getX() + stepW * static_cast<float>(shownLength);
        g.setColour(accent.withAlpha(0.6f));
        g.fillRect(juce::Rectangle<float>(x - 1.0f, area.getY() + 4.0f, 2.0f, area.getHeight() - 8.0f));
    }

    // Readout of what is touched: a pill above the step, inside the grid
    if (active.step >= 0 && active.hit != Hit::Chip && active.hit != Hit::None) {
        const auto k = static_cast<size_t>(active.step);
        const auto cell = cellOf(active.step);
        const float barTop = cell.getBottom() - cell.getHeight() * shown.levels[k];
        const auto text = active.hit == Hit::Width   ? "width " + juce::String(juce::roundToInt(shown.widths[k] * 100.0f)) + "%"
                          : active.hit == Hit::Curve ? "curve " + juce::String(juce::roundToInt(shown.curves[k] * 100.0f))
                                                     : juce::String(juce::roundToInt(shown.levels[k] * 100.0f)) + "%";
        const auto font = theme::font(10.5f, true);
        const float w = juce::jmax(stepW - 2.0f, juce::GlyphArrangement::getStringWidth(font, text) + 10.0f), h = 16.0f;
        const float x = juce::jlimit(area.getX() + 2.0f, area.getRight() - w - 2.0f, cell.getCentreX() - w * 0.5f);
        const float y = juce::jlimit(area.getY() + 2.0f, area.getBottom() - h - 2.0f, barTop - h - 3.0f);
        const auto pill = juce::Rectangle<float>(x, y, w, h);

        g.setColour(theme::textStrong);
        g.fillRoundedRectangle(pill, 4.0f);
        g.setColour(juce::Colours::white);
        g.setFont(font);
        g.drawText(text, pill, juce::Justification::centred);
    }
}

void ModSeqSteps::mouseMove(const juce::MouseEvent& e) { setHover(targetAt(e.position)); }

void ModSeqSteps::mouseExit(const juce::MouseEvent&) {
    if (!isMouseButtonDown()) // keep the readout while drawing past the edge
        setHover({});
}

void ModSeqSteps::mouseUp(const juce::MouseEvent& e) {
    drag = {};
    setHover(contains(e.getPosition()) ? targetAt(e.position) : Target{});
    repaint();
}

void ModSeqSteps::mouseDown(const juce::MouseEvent& e) {
    const auto t = targetAt(e.position);
    if (t.step < 0)
        return;
    if (e.mods.isPopupMenu() || t.hit == Hit::Chip) {
        showShapeMenu(t.step);
        return;
    }
    drag = t;
    lastDrag = e.position;
    dragStartY = e.position.y;
    dragCurveStart = shown.curves[static_cast<size_t>(t.step)];
    if (t.hit == Hit::Level) {
        const float v = valueAt(e.position.y);
        update([s = t.step, v](ModSeqPattern& p) { p.levels[static_cast<size_t>(s)] = v; });
    }
}

void ModSeqSteps::mouseDrag(const juce::MouseEvent& e) {
    if (drag.hit == Hit::None)
        return;
    const auto k = static_cast<size_t>(drag.step);
    if (drag.hit == Hit::Width) {
        const auto cell = cellOf(drag.step);
        const float w = juce::jlimit(kModSeqMinWidth, 1.0f, (e.position.x - cell.getX()) / juce::jmax(1.0f, cell.getWidth()));
        const float snapped = e.mods.isAltDown() ? w : juce::jmax(kModSeqMinWidth, std::round(w * 20.0f) / 20.0f); // 5% steps
        update([k, snapped](ModSeqPattern& p) { p.widths[k] = snapped; });
        return;
    }
    if (drag.hit == Hit::Curve) {
        // Dragging up lifts the middle of the bend: a rising curve bends negative, a falling one positive
        const float up = (dragStartY - e.position.y) / 120.0f;
        const float dir = shown.shapes[k] == ModSeqShape::RampDown ? 1.0f : -1.0f;
        const float c = juce::jlimit(-1.0f, 1.0f, dragCurveStart + dir * up);
        update([k, c](ModSeqPattern& p) { p.curves[k] = c; });
        return;
    }
    // Levels: fill every step the mouse crossed since the last event, along the line between the two points
    const int from = stepAt(lastDrag.x), to = stepAt(e.position.x);
    const int dir = to >= from ? 1 : -1;
    const auto area = stepArea();
    const float stepW = area.getWidth() / static_cast<float>(kModSeqMaxSteps);
    std::vector<std::pair<int, float>> values;
    for (int s = from;; s += dir) {
        float y = e.position.y;
        if (s != to && !juce::exactlyEqual(e.position.x, lastDrag.x)) {
            const float cx = area.getX() + stepW * (static_cast<float>(s) + 0.5f);
            const float t = juce::jlimit(0.0f, 1.0f, (cx - lastDrag.x) / (e.position.x - lastDrag.x));
            y = lastDrag.y + (e.position.y - lastDrag.y) * t;
        }
        values.emplace_back(s, valueAt(y));
        if (s == to)
            break;
    }
    update([&values](ModSeqPattern& p) {
        for (auto [s, v] : values)
            p.levels[static_cast<size_t>(s)] = v;
    });
    lastDrag = e.position;
    drag.step = to;
}

void ModSeqSteps::mouseDoubleClick(const juce::MouseEvent& e) {
    const auto t = targetAt(e.position);
    if (t.step < 0)
        return;
    const auto k = static_cast<size_t>(t.step);
    const float level = ModerProcessor::defaultModSeqPattern()[k];
    update([k, t, level](ModSeqPattern& p) {
        if (t.hit == Hit::Width)
            p.widths[k] = 1.0f;
        else if (t.hit == Hit::Curve)
            p.curves[k] = 0.0f;
        else if (t.hit == Hit::Chip)
            p.shapes[k] = ModSeqShape::Flat;
        else
            p.levels[k] = level;
    });
}

//==============================================================================
ModSeqShapePalette::ModSeqShapePalette(ModSeqSteps& s, juce::Colour a) : steps(s), accent(a) {
    setTooltip("Drag a shape onto the steps; sweep across to paint several");
    setMouseCursor(juce::MouseCursor::DraggingHandCursor);
}

juce::Rectangle<float> ModSeqShapePalette::tile(int k) const {
    const auto b = getLocalBounds().toFloat();
    const float w = b.getWidth() / static_cast<float>(ModSeqShape::Count);
    return {b.getX() + w * static_cast<float>(k), b.getY(), w, b.getHeight()};
}

int ModSeqShapePalette::tileAt(juce::Point<float> p) const {
    for (int k = 0; k < static_cast<int>(ModSeqShape::Count); ++k)
        if (tile(k).contains(p))
            return k;
    return -1;
}

void ModSeqShapePalette::paint(juce::Graphics& g) {
    for (int k = 0; k < static_cast<int>(ModSeqShape::Count); ++k) {
        const auto t = tile(k).reduced(3.0f, 0.0f);
        const bool on = k == hot || k == dragging;
        g.setColour(on ? accent.withAlpha(0.15f) : theme::well);
        g.fillRoundedRectangle(t, 6.0f);
        g.setColour(on ? accent : theme::grid);
        g.drawRoundedRectangle(t.reduced(0.5f), 6.0f, 1.0f);
        drawModSeqShapeIcon(g, t.reduced(t.getWidth() * 0.22f, t.getHeight() * 0.25f), static_cast<ModSeqShape>(k), 0.0f,
                            on ? accent : theme::textMuted, true);
    }
}

void ModSeqShapePalette::mouseMove(const juce::MouseEvent& e) {
    const int k = tileAt(e.position);
    if (k != hot) {
        hot = k;
        repaint();
    }
}

void ModSeqShapePalette::mouseExit(const juce::MouseEvent&) {
    if (dragging < 0 && hot >= 0) {
        hot = -1;
        repaint();
    }
}

void ModSeqShapePalette::mouseDown(const juce::MouseEvent& e) {
    dragging = tileAt(e.position);
    repaint();
}

void ModSeqShapePalette::mouseDrag(const juce::MouseEvent& e) {
    if (dragging >= 0)
        steps.paintShapeAt(e.getScreenPosition(), static_cast<ModSeqShape>(dragging));
}

void ModSeqShapePalette::mouseUp(const juce::MouseEvent& e) {
    if (dragging >= 0)
        steps.paintShapeAt(std::nullopt, static_cast<ModSeqShape>(dragging));
    dragging = -1;
    hot = tileAt(e.position);
    repaint();
}

//==============================================================================
namespace {
std::optional<ModerProcessor::ModSeqPattern> modSeqClipboard; // shared by the mod sequencers
std::optional<ModerProcessor::ArpSeqPattern> arpSeqClipboard; // shared by the arp sequencers
constexpr int kCopyId = 101, kPasteId = 102, kResetId = 103;
juce::String patternName(int n, bool edited) { return "Pattern " + juce::String(n + 1) + (edited ? " *" : ""); }
} // namespace

std::unique_ptr<PatternBar> makeModSeqPatternBar(ModerProcessor& p, int i, juce::Colour accent) {
    PatternBar::Patterns ps;
    ps.count = params::kModSeqPatterns;
    ps.selected = [&p, i] { return p.modSeqPatternIndex(i); };
    ps.select = [&p, i](int n) { p.selectModSeqPattern(i, n); };
    ps.edited = [&p, i](int n) { return p.modSeqPattern(i, n) != ModerProcessor::defaultModSeqPattern(); };
    ps.copy = [&p, i](int n) { modSeqClipboard = p.modSeqPattern(i, n); };
    ps.paste = [&p, i](int n) {
        if (modSeqClipboard)
            p.setModSeqPattern(i, n, *modSeqClipboard);
    };
    ps.reset = [&p, i](int n) { p.setModSeqPattern(i, n, ModerProcessor::defaultModSeqPattern()); };
    ps.canPaste = [] { return modSeqClipboard.has_value(); };
    return std::make_unique<PatternBar>(p, params::modSeqId(i + 1, "cc"), accent, std::move(ps));
}

std::unique_ptr<PatternBar> makeArpSeqPatternBar(ModerProcessor& p, int i, juce::Colour accent) {
    PatternBar::Patterns ps;
    ps.count = params::kArpSeqPatterns;
    ps.selected = [&p, i] { return p.arpSeqPatternIndex(i); };
    ps.select = [&p, i](int n) { p.selectArpSeqPattern(i, n); };
    ps.edited = [&p, i](int n) { return p.arpSeqPattern(i, n) != ModerProcessor::defaultArpSeqPattern(); };
    ps.copy = [&p, i](int n) { arpSeqClipboard = p.arpSeqPattern(i, n); };
    ps.paste = [&p, i](int n) {
        if (arpSeqClipboard)
            p.setArpSeqPattern(i, n, *arpSeqClipboard);
    };
    ps.reset = [&p, i](int n) { p.setArpSeqPattern(i, n, ModerProcessor::defaultArpSeqPattern()); };
    ps.canPaste = [] { return arpSeqClipboard.has_value(); };
    return std::make_unique<PatternBar>(p, params::arpSeqId(i + 1, "cc"), accent, std::move(ps));
}

PatternBar::PatternBar(ModerProcessor& p, const juce::String& ccParamId, juce::Colour a, Patterns ps)
    : patterns(std::move(ps)),
      cc(p.state(), ccParamId, a,
         "MIDI CC that selects the pattern: values 0-7 pick pattern 1, 8-15 pattern 2, ... 120-127 pattern 16") {
    edited.assign(static_cast<size_t>(patterns.count), false);
    for (int n = 0; n < patterns.count; ++n)
        pattern.addItem(patternName(n, false), n + 1);
    pattern.addSeparator();
    pattern.addItem("Copy pattern", kCopyId);
    pattern.addItem("Paste pattern", kPasteId);
    pattern.addItem("Reset pattern", kResetId);
    pattern.setColour(juce::ComboBox::focusedOutlineColourId, a);
    pattern.setTooltip("The pattern that plays and is edited (* = changed from the default)");
    pattern.onChange = [this] { patternChosen(); };
    addAndMakeVisible(pattern);
    copyButton.setTooltip("Copy the shown pattern (paste it into any pattern of the same kind of sequencer)");
    pasteButton.setTooltip("Paste the copied pattern over the shown one");
    copyButton.onClick = [this] { patterns.copy(selected); refresh(); };
    pasteButton.onClick = [this] { patterns.paste(selected); refresh(); };
    for (auto* b : {&copyButton, &pasteButton}) {
        b->setColour(juce::TextButton::textColourOffId, a);
        addAndMakeVisible(*b);
    }
    addAndMakeVisible(cc);
    refresh();
    startTimerHz(20);
}

void PatternBar::patternChosen() {
    const int id = pattern.getSelectedId();
    if (id >= 1 && id <= patterns.count) {
        patterns.select(id - 1);
    } else if (id == kCopyId) {
        patterns.copy(selected);
    } else if (id == kPasteId) {
        patterns.paste(selected);
    } else if (id == kResetId) {
        patterns.reset(selected);
    }
    refresh();
}

void PatternBar::refresh() {
    selected = juce::jlimit(0, patterns.count - 1, patterns.selected());
    for (int n = 0; n < patterns.count; ++n) {
        const bool e = patterns.edited(n);
        if (e != edited[static_cast<size_t>(n)] || pattern.getItemText(n) != patternName(n, e)) {
            edited[static_cast<size_t>(n)] = e;
            pattern.changeItemText(n + 1, patternName(n, e));
        }
    }
    pattern.setItemEnabled(kPasteId, patterns.canPaste());
    pasteButton.setEnabled(patterns.canPaste());
    pattern.setItemEnabled(kResetId, edited[static_cast<size_t>(selected)]);
    if (pattern.getSelectedId() != selected + 1 || pattern.getText() != patternName(selected, edited[static_cast<size_t>(selected)]))
        pattern.setSelectedId(selected + 1, juce::dontSendNotification);
}

void PatternBar::timerCallback() {
    if (isShowing() && !pattern.isPopupActive())
        refresh();
}

void PatternBar::resized() {
    auto b = getLocalBounds();
    cc.setBounds(b.removeFromRight(88).withSizeKeepingCentre(88, 24));
    b.removeFromRight(8);
    ccLabel = b.removeFromRight(22);
    b.removeFromRight(24); // gap between the pattern and CC groups
    pattern.setBounds(b.removeFromRight(124).withSizeKeepingCentre(124, 24));
    b.removeFromRight(8);
    label = b.removeFromRight(60);
    b.removeFromRight(12);
    pasteButton.setBounds(b.removeFromRight(54).withSizeKeepingCentre(54, 22));
    b.removeFromRight(6);
    copyButton.setBounds(b.removeFromRight(54).withSizeKeepingCentre(54, 22));
}

void PatternBar::paint(juce::Graphics& g) {
    g.setColour(theme::textMuted);
    g.setFont(theme::font(10.5f, true));
    g.drawText("PATTERN", label, juce::Justification::centredRight);
    g.drawText("CC", ccLabel, juce::Justification::centredRight);
}

//==============================================================================
ModSeqPanel::ModSeqPanel(ModerProcessor& p, int i, juce::Colour accent)
    : steps(p, i, accent),
      palette(steps, accent),
      trigger(p.state(), params::modSeqId(i + 1, "trigger"), accent,
              "Free: one clock for every voice (locks to the host beat when synced)\nRetrigger: restarts on every note"),
      rate(p.state(), params::modSeqId(i + 1, "rate"), "Rate", accent),
      division(p.state(), params::modSeqId(i + 1, "division"), "Step", accent),
      length(p.state(), params::modSeqId(i + 1, "length"), "Length", accent),
      swing(p.state(), params::modSeqId(i + 1, "swing"), "Swing", accent),
      glide(p.state(), params::modSeqId(i + 1, "glide"), "Glide", accent),
      amount(p.state(), params::modSeqId(i + 1, "amount"), "Amount", accent),
      gate(p.state(), params::modSeqId(i + 1, "gate"), "Gate", accent) {
    gate.slider.setTooltip("Env Gate: how much of each step its gate stays open (steps at 0 never open it)");
    sync.setButtonText("SYNC");
    sync.setTooltip("Lock the step length to the host tempo (straight, dotted, triplet)");
    sync.setColour(juce::ToggleButton::tickColourId, accent);
    sync.onStateChange = [this] { updateLook(); };

    for (auto* c : std::initializer_list<juce::Component*>{&steps, &palette, &sync, &trigger, &rate, &division, &length, &swing, &glide, &amount, &gate})
        addAndMakeVisible(c);

    syncAttachment = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(p.state(), params::modSeqId(i + 1, "sync"), sync);
    updateLook();
}

void ModSeqPanel::updateLook() {
    const bool synced = sync.getToggleState();
    rate.setVisible(!synced);
    division.setVisible(synced);
}

void ModSeqPanel::paint(juce::Graphics& g) {
    g.setColour(theme::textMuted);
    g.setFont(theme::font(10.5f, true));
    g.drawText("TRIGGER", triggerLabel, juce::Justification::centredRight);
    const auto pb = palette.getBounds();
    g.drawText("SHAPES", pb.withX(pb.getX() - 70).withWidth(64), juce::Justification::centredRight);
}

void ModSeqPanel::resized() {
    auto b = getLocalBounds();
    auto controls = b.removeFromRight(juce::jmin(520, b.getWidth() / 3));
    b.removeFromRight(18);
    steps.setBounds(b);

    auto top = controls.removeFromTop(26);
    controls.removeFromTop(6);
    sync.setBounds(top.removeFromLeft(84));
    trigger.setBounds(top.removeFromRight(110).withSizeKeepingCentre(110, 24));
    top.removeFromRight(6);
    triggerLabel = top;

    auto knobs = controls.removeFromTop(juce::jmin(96, controls.getHeight()));
    const int w = knobs.getWidth() / 6;
    auto first = knobs.removeFromLeft(w);
    rate.setBounds(first);
    division.setBounds(first);
    for (auto* k : {&length, &swing, &glide, &amount, &gate})
        k->setBounds(knobs.removeFromLeft(w));

    controls.removeFromTop(2);
    palette.setBounds(controls.removeFromTop(juce::jmin(30, controls.getHeight())).withTrimmedLeft(controls.getWidth() / 6 - 6));
}

} // namespace moder
