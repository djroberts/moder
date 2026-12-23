#include "ArpSeqPanel.h"

#include "Theme.h"
#include "../Parameters.h"
#include "moder/ArpSeq.h"

namespace moder {

//==============================================================================
ArpSeqSteps::ArpSeqSteps(ModerProcessor& p, int i, juce::Colour a) : processor(p), index(i), accent(a) {
    setMouseCursor(juce::MouseCursor::UpDownResizeCursor);
    startTimerHz(30);
}

juce::String ArpSeqSteps::label(int value, bool asNote) {
    if (arpSeqIsRest(value))
        return "-";
    if (asNote)
        return juce::String(arpSeqNoteName(value)) + juce::String(arpSeqNoteOctave(value));
    return value > 0 ? "+" + juce::String(value) : juce::String(value);
}

void ArpSeqSteps::timerCallback() {
    if (!isShowing())
        return;
    auto& state = processor.state();
    auto raw = [&](const char* n) { return state.getRawParameterValue(params::arpSeqId(index + 1, n))->load(); };

    pattern = processor.arpSeqPatternIndex(index);
    const auto steps = processor.arpSeqPattern(index, pattern);
    const int length = juce::jlimit(1, kArpSeqMaxSteps, juce::roundToInt(raw("length")));
    const bool n = raw("notes") > 0.5f;
    const int step = processor.uiVoices().arpSeqStep[static_cast<size_t>(index)].load(std::memory_order_relaxed);

    if (steps != shown || length != shownLength || step != playStep || n != notes) {
        shown = steps;
        shownLength = length;
        playStep = step;
        notes = n;
        repaint();
    }
}

juce::Rectangle<float> ArpSeqSteps::stepArea() const {
    return getLocalBounds().toFloat().withTrimmedBottom(18.0f); // room for the step numbers
}

int ArpSeqSteps::stepAt(float x) const {
    const auto area = stepArea();
    if (area.getWidth() <= 0.0f)
        return -1;
    return juce::jlimit(0, kArpSeqMaxSteps - 1, static_cast<int>((x - area.getX()) / area.getWidth() * kArpSeqMaxSteps));
}

float ArpSeqSteps::yOf(int value) const {
    const auto area = stepArea().reduced(0.0f, 8.0f);
    return area.getCentreY() - area.getHeight() * 0.5f * static_cast<float>(value) / static_cast<float>(kArpSeqRange);
}

int ArpSeqSteps::valueAt(float y) const {
    const auto area = stepArea().reduced(0.0f, 8.0f);
    const float v = (area.getCentreY() - y) / juce::jmax(1.0f, area.getHeight() * 0.5f) * static_cast<float>(kArpSeqRange);
    return juce::jlimit(-kArpSeqRange, kArpSeqRange, juce::roundToInt(v));
}

void ArpSeqSteps::setStep(int step, int value) {
    if (step < 0 || step >= kArpSeqMaxSteps)
        return;
    pattern = processor.arpSeqPatternIndex(index); // a CC may have switched it since the last tick
    processor.setArpSeqStep(index, pattern, step, value);
    shown = processor.arpSeqPattern(index, pattern);
    repaint();
}

void ArpSeqSteps::paint(juce::Graphics& g) {
    const auto area = stepArea();
    const float stepW = area.getWidth() / static_cast<float>(kArpSeqMaxSteps);
    const float zeroY = yOf(0);

    g.setColour(theme::well);
    g.fillRoundedRectangle(area, 8.0f);

    // Octave lines and the root line
    for (int v = -kArpSeqRange; v <= kArpSeqRange; v += 12) {
        g.setColour(v == 0 ? accent.withAlpha(0.45f) : theme::grid);
        g.fillRect(juce::Rectangle<float>(area.getX() + 6.0f, yOf(v) - 0.5f, area.getWidth() - 12.0f, v == 0 ? 1.5f : 1.0f));
    }

    const auto barColour = [&](bool inPattern, bool playing) {
        if (!inPattern)
            return theme::textMuted.withAlpha(0.18f);
        return accent.withAlpha(playing ? 1.0f : 0.8f);
    };

    for (int i = 0; i < kArpSeqMaxSteps; ++i) {
        const bool inPattern = i < shownLength;
        const bool playing = i == playStep;
        const auto column = juce::Rectangle<float>(area.getX() + stepW * static_cast<float>(i), area.getY(), stepW, area.getHeight());
        const auto cell = column.reduced(juce::jmin(3.0f, stepW * 0.12f), 0.0f);

        if (playing) {
            g.setColour(accent.withAlpha(0.16f));
            g.fillRoundedRectangle(column.reduced(1.0f, 2.0f), 5.0f);
        } else if (i % 4 == 0 && inPattern) {
            g.setColour(theme::grid.withAlpha(0.5f));
            g.fillRoundedRectangle(column.reduced(1.0f, 2.0f), 5.0f);
        }

        const int v = shown[static_cast<size_t>(i)];
        if (arpSeqIsRest(v)) {
            g.setColour(theme::textMuted.withAlpha(inPattern ? 0.5f : 0.2f));
            g.setFont(theme::font(11.0f, true));
            g.drawText("rest", cell.withSizeKeepingCentre(cell.getWidth(), 16.0f), juce::Justification::centred);
        } else {
            const float y = yOf(v);
            auto bar = juce::Rectangle<float>::leftTopRightBottom(cell.getX(), juce::jmin(y, zeroY), cell.getRight(), juce::jmax(y, zeroY));
            if (bar.getHeight() < 4.0f) // the root: a short tab on the line
                bar = bar.withSizeKeepingCentre(bar.getWidth(), 4.0f).withCentre({bar.getCentreX(), zeroY});
            g.setColour(barColour(inPattern, playing));
            g.fillRoundedRectangle(bar, 3.0f);

            // The value beside the bar's tip (above it going up, below going down)
            if (inPattern) {
                const auto text = label(v, notes);
                g.setColour(playing ? theme::textStrong : theme::textMuted);
                g.setFont(theme::font(stepW < 30.0f ? 9.0f : 10.0f, playing));
                const float ty = v >= 0 ? bar.getY() - 15.0f : bar.getBottom() + 1.0f;
                g.drawText(text, juce::Rectangle<float>(column.getX() - 2.0f, ty, column.getWidth() + 4.0f, 14.0f),
                           juce::Justification::centred);
            }
        }

        g.setColour(inPattern ? (playing ? theme::textStrong : theme::textMuted) : theme::textMuted.withAlpha(0.4f));
        g.setFont(theme::font(10.0f, playing));
        g.drawText(juce::String(i + 1), juce::Rectangle<float>(column.getX(), area.getBottom() + 2.0f, column.getWidth(), 14.0f),
                   juce::Justification::centred);
    }

    // Pattern end marker
    if (shownLength < kArpSeqMaxSteps) {
        const float x = area.getX() + stepW * static_cast<float>(shownLength);
        g.setColour(accent.withAlpha(0.6f));
        g.fillRect(juce::Rectangle<float>(x - 1.0f, area.getY() + 4.0f, 2.0f, area.getHeight() - 8.0f));
    }

    // Readout of the step being drawn / hovered, in both forms: "+7  G3"
    if (hoverStep >= 0 && hoverStep < kArpSeqMaxSteps) {
        const int v = shown[static_cast<size_t>(hoverStep)];
        const auto text = arpSeqIsRest(v) ? juce::String("rest") : label(v, false) + "  " + label(v, true);
        const auto font = theme::font(10.5f, true);
        const float w = juce::GlyphArrangement::getStringWidth(font, text) + 12.0f, h = 16.0f;
        const float cx = area.getX() + stepW * (static_cast<float>(hoverStep) + 0.5f);
        const float x = juce::jlimit(area.getX() + 2.0f, area.getRight() - w - 2.0f, cx - w * 0.5f);
        const float tipY = arpSeqIsRest(v) ? zeroY : yOf(v);
        const float y = tipY > zeroY - 1.0f ? juce::jmin(area.getBottom() - h - 2.0f, tipY + 18.0f)
                                            : juce::jmax(area.getY() + 2.0f, tipY - h - 18.0f);
        const auto pill = juce::Rectangle<float>(x, y, w, h);
        g.setColour(theme::textStrong);
        g.fillRoundedRectangle(pill, 4.0f);
        g.setColour(juce::Colours::white);
        g.setFont(font);
        g.drawText(text, pill, juce::Justification::centred);
    }
}

void ArpSeqSteps::setHover(int step) {
    if (step != hoverStep) {
        hoverStep = step;
        repaint();
    }
}

void ArpSeqSteps::mouseMove(const juce::MouseEvent& e) {
    setHover(stepArea().contains(e.position) ? stepAt(e.position.x) : -1);
}

void ArpSeqSteps::mouseExit(const juce::MouseEvent&) {
    if (!isMouseButtonDown())
        setHover(-1);
}

void ArpSeqSteps::mouseUp(const juce::MouseEvent& e) {
    dragging = false;
    setHover(contains(e.getPosition()) && stepArea().contains(e.position) ? stepAt(e.position.x) : -1);
}

void ArpSeqSteps::mouseDown(const juce::MouseEvent& e) {
    lastDrag = e.position;
    hoverStep = stepAt(e.position.x);
    if (e.mods.isPopupMenu()) { // toggle a rest
        dragging = false;
        const int v = hoverStep >= 0 ? shown[static_cast<size_t>(hoverStep)] : 0;
        setStep(hoverStep, arpSeqIsRest(v) ? 0 : kArpSeqRest);
        return;
    }
    dragging = true;
    setStep(hoverStep, valueAt(e.position.y));
}

void ArpSeqSteps::mouseDrag(const juce::MouseEvent& e) {
    if (!dragging)
        return;
    // Fill every step the mouse crossed since the last event, along the line between the two points
    const int from = stepAt(lastDrag.x), to = stepAt(e.position.x);
    const int dir = to >= from ? 1 : -1;
    const auto area = stepArea();
    const float stepW = area.getWidth() / static_cast<float>(kArpSeqMaxSteps);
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

void ArpSeqSteps::mouseDoubleClick(const juce::MouseEvent& e) {
    if (e.mods.isPopupMenu())
        return;
    const int step = stepAt(e.position.x);
    if (step >= 0)
        setStep(step, ModerProcessor::defaultArpSeqPattern()[static_cast<size_t>(step)]);
}

void ArpSeqSteps::mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& w) {
    const int step = stepAt(e.position.x);
    const float d = std::abs(w.deltaY) >= std::abs(w.deltaX) ? w.deltaY : -w.deltaX;
    if (step < 0 || juce::exactlyEqual(d, 0.0f))
        return;
    const int v = shown[static_cast<size_t>(step)];
    const int by = (d > 0.0f ? 1 : -1) * (w.isReversed ? -1 : 1) * (e.mods.isShiftDown() ? 12 : 1);
    setStep(step, juce::jlimit(-kArpSeqRange, kArpSeqRange, (arpSeqIsRest(v) ? 0 : v) + by));
    setHover(step);
}

//==============================================================================
ArpSeqPanel::ArpSeqPanel(ModerProcessor& p, int i, juce::Colour accent)
    : steps(p, i, accent),
      trigger(p.state(), params::arpSeqId(i + 1, "trigger"), accent,
              "Free: one clock (locks to the host beat when synced), the pattern keeps its place between notes\n"
              "Retrigger: restarts from step 1 when you press a key with none held"),
      rate(p.state(), params::arpSeqId(i + 1, "rate"), "Rate", accent),
      division(p.state(), params::arpSeqId(i + 1, "division"), "Step", accent),
      length(p.state(), params::arpSeqId(i + 1, "length"), "Length", accent),
      swing(p.state(), params::arpSeqId(i + 1, "swing"), "Swing", accent),
      gate(p.state(), params::arpSeqId(i + 1, "gate"), "Gate", accent),
      arp(p.state(), params::arpSeqId(i + 1, "arp"), accent,
          "Off: every held key plays each step, transposed by it\n"
          "Up / Down / Up/Down / As Played / Random: each step plays one held key in turn (over the octave range), "
          "transposed by the step"),
      octaves(p.state(), params::arpSeqId(i + 1, "octaves"), "Octaves", accent),
      repeats(p.state(), params::arpSeqId(i + 1, "repeats"), "Repeats", accent),
      chance(p.state(), params::arpSeqId(i + 1, "chance"), "Chance", accent) {
    octaves.slider.setTooltip("Arp range: the held keys repeat this many octaves up");
    repeats.slider.setTooltip("Arp: how many steps each note plays before the next");
    chance.slider.setTooltip("How likely each step plays; a skipped step rests (and the arp waits)");
    sync.setButtonText("SYNC");
    sync.setTooltip("Lock the step length to the host tempo (straight, dotted, triplet)");
    notes.setButtonText("NOTES");
    notes.setTooltip("Show the steps as note names (from a C3 key) instead of semitones");
    for (auto* b : {&sync, &notes})
        b->setColour(juce::ToggleButton::tickColourId, accent);
    sync.onStateChange = [this] { updateLook(); };
    arp.onChange = [this] { updateLook(); };

    for (auto* c : std::initializer_list<juce::Component*>{&steps, &arp, &sync, &notes, &trigger, &rate, &division, &length,
                                                           &swing, &gate, &octaves, &repeats, &chance})
        addAndMakeVisible(c);

    auto& state = p.state();
    syncAttachment = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(state, params::arpSeqId(i + 1, "sync"), sync);
    notesAttachment = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(state, params::arpSeqId(i + 1, "notes"), notes);
    updateLook();
}

void ArpSeqPanel::updateLook() {
    const bool synced = sync.getToggleState();
    rate.setVisible(!synced);
    division.setVisible(synced);
    const float arpAlpha = arp.getSelectedItemIndex() > 0 ? 1.0f : 0.4f; // range and repeats only matter to an arp
    octaves.setAlpha(arpAlpha);
    repeats.setAlpha(arpAlpha);
}

void ArpSeqPanel::paint(juce::Graphics& g) {
    g.setColour(theme::textMuted);
    g.setFont(theme::font(10.5f, true));
    g.drawText("ARP", arpLabel, juce::Justification::centredLeft);
    g.drawText("TRIGGER", triggerLabel, juce::Justification::centredRight);
}

void ArpSeqPanel::resized() {
    auto b = getLocalBounds();
    auto controls = b.removeFromRight(juce::jmin(520, b.getWidth() / 3));
    b.removeFromRight(18);
    steps.setBounds(b);

    auto top = controls.removeFromTop(26);
    controls.removeFromTop(6);
    arpLabel = top.removeFromLeft(30);
    arp.setBounds(top.removeFromLeft(104).withSizeKeepingCentre(104, 24));
    top.removeFromLeft(10);
    sync.setBounds(top.removeFromLeft(74));
    notes.setBounds(top.removeFromLeft(80));
    trigger.setBounds(top.removeFromRight(100).withSizeKeepingCentre(100, 24));
    top.removeFromRight(6);
    triggerLabel = top;

    // Seven smaller knobs: timing, then the arp
    auto knobs = controls.removeFromTop(juce::jmin(80, controls.getHeight()));
    const int w = knobs.getWidth() / 7;
    auto first = knobs.removeFromLeft(w);
    rate.setBounds(first);
    division.setBounds(first);
    for (auto* k : {&length, &swing, &gate, &chance, &octaves, &repeats})
        k->setBounds(knobs.removeFromLeft(w));
}

} // namespace moder
