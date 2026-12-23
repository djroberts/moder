#include "ModSeqPanel.h"

#include "Theme.h"
#include "../Parameters.h"
#include "moder/Modulation.h"

#include <optional>

namespace moder {

//==============================================================================
ModSeqSteps::ModSeqSteps(ModerProcessor& p, int i, juce::Colour a) : processor(p), index(i), accent(a) {
    setMouseCursor(juce::MouseCursor::UpDownResizeCursor);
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
    return getLocalBounds().toFloat().withTrimmedBottom(18.0f); // room for the step numbers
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

void ModSeqSteps::setStep(int step, float value) {
    if (step < 0 || step >= kModSeqMaxSteps)
        return;
    pattern = processor.modSeqPatternIndex(index); // a CC may have switched it since the last tick
    processor.setModSeqStep(index, pattern, step, value);
    shown = processor.modSeqPattern(index, pattern);
    repaint();
}

void ModSeqSteps::paint(juce::Graphics& g) {
    const auto area = stepArea();
    const float stepW = area.getWidth() / static_cast<float>(kModSeqMaxSteps);

    g.setColour(theme::well);
    g.fillRoundedRectangle(area, 8.0f);

    for (int i = 0; i < kModSeqMaxSteps; ++i) {
        const bool inPattern = i < shownLength;
        const auto column = juce::Rectangle<float>(area.getX() + stepW * static_cast<float>(i), area.getY(), stepW, area.getHeight());
        const auto cell = column.reduced(juce::jmin(3.0f, stepW * 0.12f), 6.0f);

        if (i == playStep) {
            g.setColour(accent.withAlpha(0.16f));
            g.fillRoundedRectangle(column.reduced(1.0f, 2.0f), 5.0f);
        } else if (i % 4 == 0 && inPattern) {
            g.setColour(theme::grid);
            g.fillRoundedRectangle(cell, 4.0f);
        }

        const float v = shown[static_cast<size_t>(i)];
        const auto bar = cell.withTrimmedTop(cell.getHeight() * (1.0f - v));
        g.setColour(inPattern ? accent.withAlpha(i == playStep ? 1.0f : 0.8f) : theme::textMuted.withAlpha(0.18f));
        g.fillRoundedRectangle(bar.withHeight(juce::jmax(2.0f, bar.getHeight())), 3.0f);

        g.setColour(inPattern ? (i == playStep ? theme::textStrong : theme::textMuted) : theme::textMuted.withAlpha(0.4f));
        g.setFont(theme::font(10.0f, i == playStep));
        g.drawText(juce::String(i + 1), juce::Rectangle<float>(column.getX(), area.getBottom() + 2.0f, column.getWidth(), 14.0f),
                   juce::Justification::centred);
    }

    // Pattern end marker
    if (shownLength < kModSeqMaxSteps) {
        const float x = area.getX() + stepW * static_cast<float>(shownLength);
        g.setColour(accent.withAlpha(0.6f));
        g.fillRect(juce::Rectangle<float>(x - 1.0f, area.getY() + 4.0f, 2.0f, area.getHeight() - 8.0f));
    }

    // Value readout of the hovered / drawn step: a pill just above its bar, clamped inside the grid
    if (hoverStep >= 0 && hoverStep < kModSeqMaxSteps) {
        const float v = shown[static_cast<size_t>(hoverStep)];
        const auto column = juce::Rectangle<float>(area.getX() + stepW * static_cast<float>(hoverStep), area.getY(), stepW, area.getHeight());
        const auto cell = column.reduced(juce::jmin(3.0f, stepW * 0.12f), 6.0f);
        const float barTop = cell.getBottom() - cell.getHeight() * v;

        const auto text = juce::String(juce::roundToInt(v * 100.0f)) + "%";
        const auto font = theme::font(10.5f, true);
        const float w = juce::jmax(stepW - 2.0f, juce::GlyphArrangement::getStringWidth(font, text) + 10.0f), h = 16.0f;
        const float x = juce::jlimit(area.getX() + 2.0f, area.getRight() - w - 2.0f, column.getCentreX() - w * 0.5f);
        const float y = juce::jlimit(area.getY() + 2.0f, area.getBottom() - h - 2.0f, barTop - h - 3.0f);
        const auto pill = juce::Rectangle<float>(x, y, w, h);

        g.setColour(theme::textStrong);
        g.fillRoundedRectangle(pill, 4.0f);
        g.setColour(juce::Colours::white);
        g.setFont(font);
        g.drawText(text, pill, juce::Justification::centred);
    }
}

void ModSeqSteps::setHover(int step) {
    if (step != hoverStep) {
        hoverStep = step;
        repaint();
    }
}

void ModSeqSteps::mouseMove(const juce::MouseEvent& e) {
    setHover(stepArea().contains(e.position) ? stepAt(e.position.x) : -1);
}

void ModSeqSteps::mouseExit(const juce::MouseEvent&) {
    if (!isMouseButtonDown()) // keep the readout while drawing past the edge
        setHover(-1);
}

void ModSeqSteps::mouseUp(const juce::MouseEvent& e) {
    setHover(contains(e.getPosition()) && stepArea().contains(e.position) ? stepAt(e.position.x) : -1);
}

void ModSeqSteps::mouseDown(const juce::MouseEvent& e) {
    lastDrag = e.position;
    hoverStep = stepAt(e.position.x);
    setStep(hoverStep, valueAt(e.position.y));
}

void ModSeqSteps::mouseDrag(const juce::MouseEvent& e) {
    // Fill every step the mouse crossed since the last event, along the line between the two points
    const int from = stepAt(lastDrag.x), to = stepAt(e.position.x);
    const int dir = to >= from ? 1 : -1;
    const auto area = stepArea();
    const float stepW = area.getWidth() / static_cast<float>(kModSeqMaxSteps);
    for (int s = from;; s += dir) {
        float y = e.position.y;
        if (s != to && !juce::exactlyEqual(e.position.x, lastDrag.x)) {
            const float cx = area.getX() + stepW * (static_cast<float>(s) + 0.5f);
            const float t = juce::jlimit(0.0f, 1.0f, (cx - lastDrag.x) / (e.position.x - lastDrag.x));
            y = lastDrag.y + (e.position.y - lastDrag.y) * t;
        }
        setStep(s, valueAt(y));
        if (s == to)
            break;
    }
    lastDrag = e.position;
    setHover(to);
}

void ModSeqSteps::mouseDoubleClick(const juce::MouseEvent& e) {
    const int step = stepAt(e.position.x);
    if (step >= 0)
        setStep(step, ModerProcessor::defaultModSeqPattern()[static_cast<size_t>(step)]);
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

    for (auto* c : std::initializer_list<juce::Component*>{&steps, &sync, &trigger, &rate, &division, &length, &swing, &glide, &amount, &gate})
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
}

} // namespace moder
