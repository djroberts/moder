#include "SeqPanel.h"

#include "Theme.h"
#include "../Parameters.h"
#include "moder/Modulation.h"

#include <optional>

namespace moder {

//==============================================================================
SeqSteps::SeqSteps(ModerProcessor& p, int i, juce::Colour a) : processor(p), index(i), accent(a) {
    setMouseCursor(juce::MouseCursor::UpDownResizeCursor);
    startTimerHz(30);
}

void SeqSteps::timerCallback() {
    if (!isShowing())
        return;
    auto& state = processor.state();
    auto raw = [&](const char* n) { return state.getRawParameterValue(params::seqId(index + 1, n))->load(); };

    SeqSettings s;
    pattern = processor.seqPatternIndex(index);
    s.steps = processor.seqPattern(index, pattern);
    s.length = juce::jlimit(1, kSeqMaxSteps, juce::roundToInt(raw("length")));
    s.swing = raw("swing");

    const float phase = processor.uiVoices().seqPhase[static_cast<size_t>(index)].load(std::memory_order_relaxed);
    const int step = phase < 0.0f ? -1 : seqStepAt(s, phase);

    if (s.steps != shown || s.length != shownLength || step != playStep) {
        shown = s.steps;
        shownLength = s.length;
        playStep = step;
        repaint();
    }
}

juce::Rectangle<float> SeqSteps::stepArea() const {
    return getLocalBounds().toFloat().withTrimmedBottom(18.0f); // room for the step numbers
}

int SeqSteps::stepAt(float x) const {
    const auto area = stepArea();
    if (area.getWidth() <= 0.0f)
        return -1;
    return juce::jlimit(0, kSeqMaxSteps - 1, static_cast<int>((x - area.getX()) / area.getWidth() * kSeqMaxSteps));
}

float SeqSteps::valueAt(float y) const {
    const auto area = stepArea().reduced(0.0f, 6.0f);
    return juce::jlimit(0.0f, 1.0f, (area.getBottom() - y) / juce::jmax(1.0f, area.getHeight()));
}

void SeqSteps::setStep(int step, float value) {
    if (step < 0 || step >= kSeqMaxSteps)
        return;
    pattern = processor.seqPatternIndex(index); // a CC may have switched it since the last tick
    processor.setSeqStep(index, pattern, step, value);
    shown = processor.seqPattern(index, pattern);
    repaint();
}

void SeqSteps::paint(juce::Graphics& g) {
    const auto area = stepArea();
    const float stepW = area.getWidth() / static_cast<float>(kSeqMaxSteps);

    g.setColour(theme::well);
    g.fillRoundedRectangle(area, 8.0f);

    for (int i = 0; i < kSeqMaxSteps; ++i) {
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
    if (shownLength < kSeqMaxSteps) {
        const float x = area.getX() + stepW * static_cast<float>(shownLength);
        g.setColour(accent.withAlpha(0.6f));
        g.fillRect(juce::Rectangle<float>(x - 1.0f, area.getY() + 4.0f, 2.0f, area.getHeight() - 8.0f));
    }

    // Value readout of the hovered / drawn step: a pill just above its bar, clamped inside the grid
    if (hoverStep >= 0 && hoverStep < kSeqMaxSteps) {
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

void SeqSteps::setHover(int step) {
    if (step != hoverStep) {
        hoverStep = step;
        repaint();
    }
}

void SeqSteps::mouseMove(const juce::MouseEvent& e) {
    setHover(stepArea().contains(e.position) ? stepAt(e.position.x) : -1);
}

void SeqSteps::mouseExit(const juce::MouseEvent&) {
    if (!isMouseButtonDown()) // keep the readout while drawing past the edge
        setHover(-1);
}

void SeqSteps::mouseUp(const juce::MouseEvent& e) {
    setHover(contains(e.getPosition()) && stepArea().contains(e.position) ? stepAt(e.position.x) : -1);
}

void SeqSteps::mouseDown(const juce::MouseEvent& e) {
    lastDrag = e.position;
    hoverStep = stepAt(e.position.x);
    setStep(hoverStep, valueAt(e.position.y));
}

void SeqSteps::mouseDrag(const juce::MouseEvent& e) {
    // Fill every step the mouse crossed since the last event, along the line between the two points
    const int from = stepAt(lastDrag.x), to = stepAt(e.position.x);
    const int dir = to >= from ? 1 : -1;
    const auto area = stepArea();
    const float stepW = area.getWidth() / static_cast<float>(kSeqMaxSteps);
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

void SeqSteps::mouseDoubleClick(const juce::MouseEvent& e) {
    const int step = stepAt(e.position.x);
    if (step >= 0)
        setStep(step, ModerProcessor::defaultSeqPattern()[static_cast<size_t>(step)]);
}

//==============================================================================
namespace {
std::optional<ModerProcessor::SeqPattern> patternClipboard; // shared by the sequencers
constexpr int kCopyId = 101, kPasteId = 102, kResetId = 103;
juce::String patternName(int n, bool edited) { return "Pattern " + juce::String(n + 1) + (edited ? " *" : ""); }
} // namespace

SeqPatternBar::SeqPatternBar(ModerProcessor& p, int i, juce::Colour a)
    : processor(p), index(i), accent(a),
      cc(p.state(), params::seqId(i + 1, "cc"), a,
         "MIDI CC that selects the pattern: values 0-7 pick pattern 1, 8-15 pattern 2, ... 120-127 pattern 16") {
    for (int n = 0; n < params::kSeqPatterns; ++n)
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

void SeqPatternBar::patternChosen() {
    const int id = pattern.getSelectedId();
    if (id >= 1 && id <= params::kSeqPatterns) {
        processor.selectSeqPattern(index, id - 1);
    } else if (id == kCopyId) {
        patternClipboard = processor.seqPattern(index, selected);
    } else if (id == kPasteId && patternClipboard) {
        processor.setSeqPattern(index, selected, *patternClipboard);
    } else if (id == kResetId) {
        processor.setSeqPattern(index, selected, ModerProcessor::defaultSeqPattern());
    }
    refresh();
}

void SeqPatternBar::refresh() {
    selected = processor.seqPatternIndex(index);
    const auto def = ModerProcessor::defaultSeqPattern();
    for (int n = 0; n < params::kSeqPatterns; ++n) {
        const bool e = processor.seqPattern(index, n) != def;
        if (e != edited[static_cast<size_t>(n)] || pattern.getItemText(n) != patternName(n, e)) {
            edited[static_cast<size_t>(n)] = e;
            pattern.changeItemText(n + 1, patternName(n, e));
        }
    }
    pattern.setItemEnabled(kPasteId, patternClipboard.has_value());
    pattern.setItemEnabled(kResetId, edited[static_cast<size_t>(selected)]);
    if (pattern.getSelectedId() != selected + 1 || pattern.getText() != patternName(selected, edited[static_cast<size_t>(selected)]))
        pattern.setSelectedId(selected + 1, juce::dontSendNotification);
}

void SeqPatternBar::timerCallback() {
    if (isShowing() && !pattern.isPopupActive())
        refresh();
}

void SeqPatternBar::resized() {
    auto b = getLocalBounds();
    cc.setBounds(b.removeFromRight(88).withSizeKeepingCentre(88, 24));
    b.removeFromRight(8);
    ccLabel = b.removeFromRight(22);
    b.removeFromRight(24); // gap between the pattern and CC groups
    pattern.setBounds(b.removeFromRight(124).withSizeKeepingCentre(124, 24));
    b.removeFromRight(8);
    label = b.removeFromRight(60);
}

void SeqPatternBar::paint(juce::Graphics& g) {
    g.setColour(theme::textMuted);
    g.setFont(theme::font(10.5f, true));
    g.drawText("PATTERN", label, juce::Justification::centredRight);
    g.drawText("CC", ccLabel, juce::Justification::centredRight);
}

//==============================================================================
SeqPanel::SeqPanel(ModerProcessor& p, int i, juce::Colour accent)
    : steps(p, i, accent),
      trigger(p.state(), params::seqId(i + 1, "trigger"), accent,
              "Free: one clock for every voice (locks to the host beat when synced)\nRetrigger: restarts on every note"),
      rate(p.state(), params::seqId(i + 1, "rate"), "Rate", accent),
      division(p.state(), params::seqId(i + 1, "division"), "Step", accent),
      length(p.state(), params::seqId(i + 1, "length"), "Length", accent),
      swing(p.state(), params::seqId(i + 1, "swing"), "Swing", accent),
      glide(p.state(), params::seqId(i + 1, "glide"), "Glide", accent),
      amount(p.state(), params::seqId(i + 1, "amount"), "Amount", accent) {
    sync.setButtonText("SYNC");
    sync.setTooltip("Lock the step length to the host tempo (straight, dotted, triplet)");
    sync.setColour(juce::ToggleButton::tickColourId, accent);
    sync.onStateChange = [this] { updateLook(); };

    for (auto* c : std::initializer_list<juce::Component*>{&steps, &sync, &trigger, &rate, &division, &length, &swing, &glide, &amount})
        addAndMakeVisible(c);

    syncAttachment = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(p.state(), params::seqId(i + 1, "sync"), sync);
    updateLook();
}

void SeqPanel::updateLook() {
    const bool synced = sync.getToggleState();
    rate.setVisible(!synced);
    division.setVisible(synced);
}

void SeqPanel::paint(juce::Graphics& g) {
    g.setColour(theme::textMuted);
    g.setFont(theme::font(10.5f, true));
    g.drawText("TRIGGER", triggerLabel, juce::Justification::centredRight);
}

void SeqPanel::resized() {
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
    const int w = knobs.getWidth() / 5;
    auto first = knobs.removeFromLeft(w);
    rate.setBounds(first);
    division.setBounds(first);
    for (auto* k : {&length, &swing, &glide, &amount})
        k->setBounds(knobs.removeFromLeft(w));
}

} // namespace moder
