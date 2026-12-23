#include "SculptEditor.h"

#include "../Parameters.h"

#include <algorithm>
#include <cmath>

namespace moder
{

namespace { constexpr int kN = moder::kCustomCycleSize; constexpr int kTableFrames = 16; }

SculptEditor::SculptEditor (ModerProcessor& p, int s, juce::Colour c) : processor (p), slot (s), accent (c)
{
    for (auto* b : { &newBatchButton, &undoButton, &doneButton })
    {
        b->setColour (juce::TextButton::buttonColourId, theme::grid);
        b->setColour (juce::TextButton::textColourOffId, theme::textStrong);
        addAndMakeVisible (*b);
    }
    newBatchButton.setTooltip ("Roll eight new mutations of the current wave");
    undoButton.setTooltip ("Go back to the wave before the last change");
    doneButton.setTooltip ("Finish sculpting and unlock the slots");
    newBatchButton.onClick = [this] { rollKids (true); repaint(); };
    undoButton.onClick = [this] { undo(); };
    doneButton.onClick = [this] { if (onClose) onClose(); };

    for (int i = 0; i < 4; ++i)
    {
        auto& b = cornerButtons[(size_t) i];
        b.setButtonText (juce::String::charToString ((juce::juce_wchar) ('A' + i)));
        b.setColour (juce::TextButton::buttonColourId, theme::grid);
        b.setColour (juce::TextButton::textColourOffId, theme::textStrong);
        b.setTooltip ("Store the current wave in corner " + b.getButtonText() + " of the morph pad");
        b.onClick = [this, i] { setCorner (i); };
        addAndMakeVisible (b);
    }
    tableButton.setColour (juce::TextButton::buttonColourId, theme::grid);
    tableButton.setColour (juce::TextButton::textColourOffId, theme::textStrong);
    tableButton.setTooltip ("Build a 16-frame wavetable that morphs A > B > C > D. The Frame slider sweeps it");
    tableButton.onClick = [this] { buildTable(); };
    addAndMakeVisible (tableButton);

    for (auto* b : { &scopeThisButton, &scopeAllButton })
    {
        b->setClickingTogglesState (true);
        b->setRadioGroupId (4712);
        b->setColour (juce::TextButton::buttonColourId, theme::grid);
        b->setColour (juce::TextButton::buttonOnColourId, accent);
        b->setColour (juce::TextButton::textColourOffId, theme::textStrong);
        b->setColour (juce::TextButton::textColourOnId, juce::Colours::white);
        addChildComponent (*b);
    }
    scopeThisButton.setTooltip ("Moods, pluck and the mutation grid change only the frame you are editing");
    scopeAllButton.setTooltip ("Moods, pluck and the mutation grid change every frame of the table");
    scopeThisButton.onClick = [this] { setScope (false); };
    scopeAllButton.onClick = [this] { setScope (true); };

    frameSlider.setSliderStyle (juce::Slider::LinearHorizontal);
    frameSlider.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
    frameSlider.setColour (juce::Slider::trackColourId, accent);
    frameSlider.setColour (juce::Slider::thumbColourId, accent);
    frameSlider.setTooltip ("Which frame of the table you are editing (it is also the Index knob)");
    addChildComponent (frameSlider);
    frameAttachment = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment> (
        processor.state(), params::keyId (slot, "index"), frameSlider);

    wild.setSliderStyle (juce::Slider::LinearHorizontal);
    wild.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
    wild.setRange (0.0, 1.0, 0.01);
    wild.setValue (0.45, juce::dontSendNotification);
    wild.setColour (juce::Slider::trackColourId, accent);
    wild.setColour (juce::Slider::thumbColourId, accent);
    wild.setTooltip ("How far the mutations stray from the current wave");
    wild.onDragEnd = [this] { rollKids (false); repaint(); };
    addAndMakeVisible (wild);

    for (int i = 0; i < moder::kNumMoods; ++i)
    {
        auto& sl = moods[(size_t) i];
        sl.setSliderStyle (juce::Slider::LinearHorizontal);
        sl.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
        sl.setColour (juce::Slider::trackColourId, accent);
        sl.setColour (juce::Slider::thumbColourId, accent);
        sl.setDoubleClickReturnValue (true, 0.0);
        sl.setTooltip (params::moodNames[i] + ". Double-click to reset");
        sl.onDragEnd = [this] { rollKids (false); repaint(); };
        addAndMakeVisible (sl);
        moodAttachments[(size_t) i] = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment> (
            processor.state(), params::moodId (slot, i), sl);
    }
}

SculptEditor::~SculptEditor()
{
    stopTimer();
    processor.setCustomPreview (slot, nullptr);
}

void SculptEditor::visibilityChanged()
{
    if (isVisible())
        startTimerHz (30);
    else
    {
        stopTimer();
        clearPreview();
        hover = -1;
        gesturing = padDragging = false;
    }
}

//==============================================================================
// Frames

std::vector<float> SculptEditor::sineCycle()
{
    return moder::harmonicsToCycle (moder::cycleToHarmonics (
        moder::sampleCycle (moder::builtinWavetable (moder::Waveform::Sine), 0.0f, 0.0f, kN)));
}

void SculptEditor::reloadFrames()
{
    frames = processor.customFrames (slot);
    if (frames.empty())
        frames.push_back (sineCycle());
    analyseFrames();
}

void SculptEditor::analyseFrames()
{
    baseHs.clear();
    for (const auto& f : frames)
        baseHs.push_back (moder::cycleToHarmonics (f));
    frame = juce::jlimit (0, (int) frames.size() - 1, frame);
    const bool table = frames.size() > 1;
    frameSlider.setVisible (table);
    scopeThisButton.setVisible (table);
    scopeAllButton.setVisible (table);
    scopeAllButton.setButtonText ("ALL " + juce::String ((int) frames.size()));
    resized();
}

int SculptEditor::frameFromIndex() const
{
    const int n = (int) frames.size();
    if (n <= 1)
        return 0;
    const float idx = processor.state().getRawParameterValue (params::keyId (slot, "index"))->load();
    return juce::jlimit (0, n - 1, juce::roundToInt (idx * (float) (n - 1)));
}

void SculptEditor::updateResults()
{
    resultHs.resize (baseHs.size());
    for (size_t f = 0; f < baseHs.size(); ++f)
        resultHs[f] = scopeAll || (int) f == frame ? moder::applyMoods (baseHs[f], lastMoods) : baseHs[f];
    resultH = resultHs[(size_t) frame];
    resultCycle = moder::harmonicsToCycle (resultH);
}

void SculptEditor::bakeMoods()
{
    bool any = false;
    for (float v : lastMoods)
        any = any || std::abs (v) > 1e-4f;
    if (! any)
        return;
    for (size_t f = 0; f < frames.size(); ++f)
        if (scopeAll || (int) f == frame)
        {
            frames[f] = moder::harmonicsToCycle (resultHs[f]);
            baseHs[f] = moder::cycleToHarmonics (frames[f]);
        }
    processor.setCustomFrames (slot, frames);
    processor.resetCustomMoods (slot);
    lastMoods = {};
    updateResults();
}

void SculptEditor::open()
{
    undoStack.clear();
    reloadFrames();
    frame = frameFromIndex();
    scopeAll = frames.size() > 1;
    (scopeAll ? scopeAllButton : scopeThisButton).setToggleState (true, juce::dontSendNotification);
    processor.setCustomMoodScope (slot, scopeAll ? -1 : frame);
    lastMoods = processor.customMoods (slot);
    updateResults();
    bakeMoods();
    wild.setValue (0.45, juce::dontSendNotification);
    pullWidth = 0.06f;
    currentTool = Tool::Pull;
    ghost.clear();
    clearPreview();
    rollKids (true);
    for (int i = 0; i < 4; ++i)   // pad corners: the current wave and three mutations of it
    {
        corner[(size_t) i] = i == 0 ? resultH : moder::mutate (resultH, 7000u + (std::uint32_t) i, 0.7f);
        cornerCycle[(size_t) i] = moder::harmonicsToCycle (corner[(size_t) i]);
    }
    padPos = { 0.0f, 0.0f };
    repaint();
    notify();
}

void SculptEditor::finish()
{
    lastMoods = processor.customMoods (slot);
    updateResults();
    gesturing = padDragging = false;
    clearPreview();
    bakeMoods();
}

void SculptEditor::rollKids (bool newSeed)
{
    if (newSeed)
        ++batch;
    for (int k = 0; k < 8; ++k)
    {
        kidH[(size_t) k] = moder::mutate (resultH, batch * 8u + (std::uint32_t) k, (float) wild.getValue());
        kidCycle[(size_t) k] = moder::harmonicsToCycle (kidH[(size_t) k]);
    }
    if (hover >= 0 && hover != 4)   // the candidate under the mouse just changed
        previewKid (kidOfCell (hover));
}

//==============================================================================
// Previews and applying

void SculptEditor::showPreview (std::vector<moder::Harmonics> all, bool normalise)
{
    previewFrames = std::move (all);
    previewH = previewFrames[(size_t) frame];
    previewCycle = moder::harmonicsToCycle (previewH, kN, normalise);
    if (! normalise)   // keep the grabbed point where the mouse is, only compress overshoot
    {
        float peak = 1.0f;
        for (float v : previewCycle)
            peak = std::max (peak, std::abs (v));
        for (auto& v : previewCycle)
            v /= peak;
    }
    previewActive = previewDirty = true;
    notify();
}

std::vector<moder::Harmonics> SculptEditor::withCurrent (const moder::Harmonics& h) const
{
    auto all = resultHs;
    all[(size_t) frame] = h;
    return all;
}

std::vector<moder::Harmonics> SculptEditor::kidFrames (int k, bool breed) const
{
    const auto seed = batch * 8u + (std::uint32_t) k;
    auto all = resultHs;
    for (size_t f = 0; f < all.size(); ++f)
    {
        if (! scopeAll && (int) f != frame)
            continue;
        const auto kid = (int) f == frame ? kidH[(size_t) k] : moder::mutate (resultHs[f], seed, (float) wild.getValue());
        all[f] = breed ? moder::crossBreed (resultHs[f], kid, batch * 31u + (std::uint32_t) k) : kid;
    }
    return all;
}

void SculptEditor::previewKid (int k) { showPreview (kidFrames (k, false), true); }

void SculptEditor::clearPreview()
{
    if (! previewActive)
        return;
    previewActive = previewDirty = false;
    processor.setCustomPreview (slot, nullptr);
    notify();
}

void SculptEditor::adoptFrames (const std::vector<moder::Harmonics>& all)
{
    undoStack.push_back (frames);
    if (undoStack.size() > 24)
        undoStack.erase (undoStack.begin());
    frames.clear();
    for (const auto& h : all)
        frames.push_back (moder::harmonicsToCycle (h));
    previewActive = previewDirty = false;
    processor.setCustomPreview (slot, nullptr);
    processor.setCustomFrames (slot, frames);
    processor.resetCustomMoods (slot);   // the moods are now part of the wave
    lastMoods = {};
    analyseFrames();
    updateResults();
    hover = -1;
    ghost.clear();
    rollKids (true);
    repaint();
    notify();
}

void SculptEditor::undo()
{
    if (undoStack.empty())
        return;
    frames = std::move (undoStack.back());
    undoStack.pop_back();
    previewActive = previewDirty = false;
    processor.setCustomPreview (slot, nullptr);
    processor.setCustomFrames (slot, frames);
    processor.resetCustomMoods (slot);
    lastMoods = {};
    analyseFrames();
    updateResults();
    rollKids (true);
    repaint();
    notify();
}

void SculptEditor::buildTable()
{
    // corners A > B > C > D become the keyframes of a 16-frame table
    bakeMoods();
    adoptFrames (moder::morphPath ({ corner[0], corner[1], corner[2], corner[3] }, kTableFrames));
    if (auto* p = processor.state().getParameter (params::keyId (slot, "index")))
        p->setValueNotifyingHost (0.0f);
    scopeAll = true;
    scopeAllButton.setToggleState (true, juce::dontSendNotification);
    processor.setCustomMoodScope (slot, -1);
    frame = 0;
    updateResults();
    rollKids (false);
    repaint();
    notify();
}

void SculptEditor::setScope (bool all)
{
    if (all == scopeAll)
        return;
    bakeMoods();   // what is dialled in so far stays with the scope it was dialled in with
    scopeAll = all;
    processor.setCustomMoodScope (slot, scopeAll ? -1 : frame);
    updateResults();
    rollKids (false);
    repaint();
    notify();
}

juce::String SculptEditor::scopeSummary() const
{
    const int n = (int) frames.size();
    if (n <= 1)
        return {};
    const auto head = "FRAME " + juce::String (frame + 1) + " OF " + juce::String (n) + "  -  ";
    const auto target = scopeAll ? "ALL " + juce::String (n) + " FRAMES" : "THIS FRAME ONLY";
    return head + (currentTool == Tool::Pull ? "pull changes this frame only" : "pluck changes " + target);
}

void SculptEditor::setCorner (int i)
{
    corner[(size_t) i] = resultH;
    cornerCycle[(size_t) i] = resultCycle;
    repaint();
}

void SculptEditor::timerCallback()
{
    if (previewDirty)
    {
        previewDirty = false;
        processor.setCustomPreview (slot, &previewFrames);
    }
    if (const int f = frameFromIndex(); f != frame)   // the Frame / Index slider moved
    {
        bakeMoods();
        frame = f;
        processor.setCustomMoodScope (slot, scopeAll ? -1 : frame);
        updateResults();
        rollKids (false);
        repaint();
        notify();
    }
    const auto now = processor.customMoods (slot);
    if (now != lastMoods)
    {
        lastMoods = now;
        updateResults();
        repaint();
        notify();
    }
}

//==============================================================================
// Stage gestures

void SculptEditor::gestureBegin (double x, float v)
{
    gesturing = true;
    gestureAt = x;
    pullBase = resultCycle;
    pluckBases = resultHs;
    ghost = resultCycle;
    const double pos = x * (double) kN;
    const size_t i0 = (size_t) pos % (size_t) kN, i1 = (i0 + 1) % (size_t) kN;
    const float f = (float) (pos - std::floor (pos));
    grabValue = pullBase[i0] + (pullBase[i1] - pullBase[i0]) * f;
    gestureDrag (x, v);
}

void SculptEditor::gestureDrag (double x, float v)
{
    if (! gesturing)
        return;
    gestureAt = juce::jlimit (0.0, 1.0, x);
    if (currentTool == Tool::Pluck)
    {
        const float amount = juce::jlimit (0.0f, 1.0f, (v + 1.0f) * 0.5f);
        auto all = pluckBases;
        for (size_t f = 0; f < all.size(); ++f)
            if (scopeAll || (int) f == frame)
                all[f] = moder::pluck (pluckBases[f], (float) gestureAt, amount);
        showPreview (std::move (all), true);
        return;
    }
    // PULL (always the shown frame): the point under the mouse follows it, neighbours follow with a soft bump
    const float delta = juce::jlimit (-2.0f, 2.0f, v) - grabValue;
    std::vector<float> pulled (pullBase);
    const double sigma = (double) pullWidth;
    for (int i = 0; i < kN; ++i)
    {
        double d = std::abs ((double) i / kN - gestureAt);
        d = std::min (d, 1.0 - d);   // the cycle is circular
        pulled[(size_t) i] += delta * (float) std::exp (-0.5 * (d / sigma) * (d / sigma));
    }
    auto all = resultHs;
    all[(size_t) frame] = moder::cycleToHarmonics (pulled);   // through the partials: always band-limited
    showPreview (std::move (all), false);
}

void SculptEditor::gestureEnd()
{
    if (! gesturing)
        return;
    gesturing = false;
    if (previewActive)
        adoptFrames (previewFrames);
    ghost.clear();
    notify();
}

//==============================================================================
void SculptEditor::resized()
{
    auto b = getLocalBounds().reduced (10);
    auto top = b.removeFromTop (22);
    titleArea = top.removeFromLeft (100);
    doneButton.setBounds (top.removeFromRight (50));
    top.removeFromRight (4);
    undoButton.setBounds (top.removeFromRight (50));
    top.removeFromRight (4);
    newBatchButton.setBounds (top.removeFromRight (84));
    top.removeFromRight (6);
    wild.setBounds (top.removeFromRight (64));
    wildLabel = top.removeFromRight (30);
    top.removeFromRight (6);
    scopeAllButton.setBounds (top.removeFromRight (52));
    top.removeFromRight (2);
    scopeThisButton.setBounds (top.removeFromRight (74));
    top.removeFromRight (6);
    frameSlider.setBounds (top.removeFromRight (juce::jmin (70, top.getWidth())));
    b.removeFromTop (6);

    hintArea = b.removeFromBottom (14);
    b.removeFromBottom (2);

    const int side = juce::jmax (60, b.getHeight());
    gridArea = b.removeFromLeft (juce::jmin (side, b.getWidth() / 3)).toFloat();
    b.removeFromLeft (10);

    auto padCol = b.removeFromLeft (juce::jmin (gridArea.toNearestInt().getWidth(), b.getWidth() / 2));
    auto buttons = padCol.removeFromBottom (20);
    padCol.removeFromBottom (3);
    padArea = padCol.toFloat();
    tableButton.setBounds (buttons.removeFromRight (46).reduced (1, 0));
    const int bw = buttons.getWidth() / 4;
    for (auto& cb : cornerButtons)
        cb.setBounds (buttons.removeFromLeft (bw).reduced (1, 0));
    b.removeFromLeft (10);

    const int rowH = juce::jmin (26, b.getHeight() / moder::kNumMoods);
    for (int i = 0; i < moder::kNumMoods; ++i)
    {
        auto row = b.removeFromTop (rowH);
        moodLabels[(size_t) i] = row.removeFromLeft (50);
        moods[(size_t) i].setBounds (row);
    }
}

juce::Rectangle<float> SculptEditor::cellRect (int cell) const
{
    const float gap = 5.0f;
    const float w = (gridArea.getWidth() - 2.0f * gap) / 3.0f, h = (gridArea.getHeight() - 2.0f * gap) / 3.0f;
    return { gridArea.getX() + (float) (cell % 3) * (w + gap), gridArea.getY() + (float) (cell / 3) * (h + gap), w, h };
}

int SculptEditor::cellAt (juce::Point<int> p) const
{
    for (int c = 0; c < 9; ++c)
        if (cellRect (c).contains (p.toFloat()))
            return c;
    return -1;
}

void SculptEditor::setHover (int cell)
{
    if (cell == hover)
        return;
    hover = cell;
    if (cell >= 0 && cell != 4)
        previewKid (kidOfCell (cell));
    else if (! gesturing && ! padDragging)
        clearPreview();
    repaint (gridArea.toNearestInt().expanded (4));
}

void SculptEditor::padBlend (juce::Point<float> p)
{
    const float u = juce::jlimit (0.0f, 1.0f, (p.x - padArea.getX()) / padArea.getWidth());
    const float v = juce::jlimit (0.0f, 1.0f, (p.y - padArea.getY()) / padArea.getHeight());
    padPos = { u, v };
    const float w[4] = { (1 - u) * (1 - v), u * (1 - v), (1 - u) * v, u * v };   // A top left, B top right, C bottom left, D bottom right
    moder::Harmonics h (corner[0].size());
    for (size_t i = 0; i < 4; ++i)
        for (size_t k = 1; k < h.size() && k < corner[i].size(); ++k)
            h[k] += (double) w[i] * corner[i][k];
    showPreview (withCurrent (h), true);   // the pad makes the shown frame
    repaint (padArea.toNearestInt().expanded (4));
}

void SculptEditor::mouseMove (const juce::MouseEvent& e) { setHover (cellAt (e.getPosition())); }
void SculptEditor::mouseExit (const juce::MouseEvent&) { setHover (-1); }

void SculptEditor::mouseDown (const juce::MouseEvent& e)
{
    if (padArea.contains (e.position))
    {
        padDragging = true;
        padBlend (e.position);
        return;
    }
    const int cell = cellAt (e.getPosition());
    if (cell < 0 || cell == 4)
        return;
    adoptFrames (kidFrames (kidOfCell (cell), e.mods.isShiftDown()));   // shift: breed the candidate with the current wave
}

void SculptEditor::mouseDrag (const juce::MouseEvent& e)
{
    if (padDragging)
        padBlend (e.position);
}

void SculptEditor::mouseUp (const juce::MouseEvent&)
{
    if (! padDragging)
        return;
    padDragging = false;
    if (previewActive)
        adoptFrames (previewFrames);
}

void SculptEditor::drawCycle (juce::Graphics& g, const std::vector<float>& cycle, juce::Rectangle<float> r, juce::Colour c, bool fill) const
{
    if (cycle.empty())
        return;
    const int n = juce::jmax (24, (int) r.getWidth() / 2);
    const float mid = r.getCentreY(), half = r.getHeight() * 0.5f * 0.86f;
    juce::Path p;
    for (int i = 0; i <= n; ++i)
    {
        const float x = r.getX() + r.getWidth() * (float) i / (float) n;
        const float v = cycle[(size_t) ((double) i / n * (double) (cycle.size() - 1))];
        const float y = mid - v * half;
        i == 0 ? p.startNewSubPath (x, y) : p.lineTo (x, y);
    }
    if (fill)
    {
        juce::Path f (p);
        f.lineTo (r.getRight(), mid);
        f.lineTo (r.getX(), mid);
        f.closeSubPath();
        g.setColour (c.withAlpha (0.16f));
        g.fillPath (f);
    }
    g.setColour (c);
    g.strokePath (p, juce::PathStrokeType (fill ? 2.0f : 1.4f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
}

void SculptEditor::paint (juce::Graphics& g)
{
    auto all = getLocalBounds().toFloat();
    g.setColour (theme::panel);
    g.fillRoundedRectangle (all, 12.0f);
    g.setColour (accent.withAlpha (0.35f));
    g.drawRoundedRectangle (all.reduced (0.5f), 12.0f, 1.2f);

    g.setColour (theme::textStrong);
    g.setFont (theme::font (12.0f, true));
    g.drawText ("SCULPT  OSC " + juce::String (params::keyOsc (slot)) + "  SLOT " + juce::String (params::keySlot (slot) + 1), titleArea, juce::Justification::centredLeft);
    g.setColour (theme::textMuted);
    g.setFont (theme::font (10.0f, true));
    g.drawText ("WILD", wildLabel, juce::Justification::centredRight);

    // Breeding grid
    for (int c = 0; c < 9; ++c)
    {
        const auto r = cellRect (c);
        const bool centre = c == 4, hot = c == hover;
        g.setColour (centre ? accent.withAlpha (0.10f) : theme::grid.withAlpha (hot ? 0.95f : 0.55f));
        g.fillRoundedRectangle (r, 7.0f);
        g.setColour (hot && ! centre ? accent : centre ? accent.withAlpha (0.55f) : theme::panelBorder);
        g.drawRoundedRectangle (r, 7.0f, hot && ! centre ? 2.0f : 1.2f);
        g.setColour (theme::textMuted.withAlpha (0.3f));
        g.drawHorizontalLine ((int) r.getCentreY(), r.getX() + 5.0f, r.getRight() - 5.0f);
        drawCycle (g, centre ? resultCycle : kidCycle[(size_t) kidOfCell (c)], r.reduced (5.0f, 3.0f), accent.withAlpha (centre ? 1.0f : 0.8f), centre);
    }

    // Morph pad: the four corner waves, and where the blend sits
    g.setColour (theme::grid.withAlpha (0.55f));
    g.fillRoundedRectangle (padArea, 8.0f);
    g.setColour (padDragging ? accent : theme::panelBorder);
    g.drawRoundedRectangle (padArea, 8.0f, padDragging ? 2.0f : 1.2f);
    {
        const float cw = padArea.getWidth() * 0.34f, ch = padArea.getHeight() * 0.28f;
        const juce::Rectangle<float> corners[4] = {
            { padArea.getX() + 4, padArea.getY() + 4, cw, ch }, { padArea.getRight() - cw - 4, padArea.getY() + 4, cw, ch },
            { padArea.getX() + 4, padArea.getBottom() - ch - 4, cw, ch }, { padArea.getRight() - cw - 4, padArea.getBottom() - ch - 4, cw, ch } };
        for (int i = 0; i < 4; ++i)
            drawCycle (g, cornerCycle[(size_t) i], corners[i], accent.withAlpha (0.55f), false);
        const juce::Point<float> c (padArea.getX() + padPos.x * padArea.getWidth(), padArea.getY() + padPos.y * padArea.getHeight());
        g.setColour (juce::Colours::white);
        g.fillEllipse (c.x - 6.0f, c.y - 6.0f, 12.0f, 12.0f);
        g.setColour (accent);
        g.drawEllipse (c.x - 6.0f, c.y - 6.0f, 12.0f, 12.0f, 2.0f);
    }

    g.setColour (theme::textMuted);
    g.setFont (theme::font (10.0f, true));
    for (int i = 0; i < moder::kNumMoods; ++i)
        g.drawText (params::moodNames[i].toUpperCase(), moodLabels[(size_t) i], juce::Justification::centredLeft);

    g.setFont (theme::font (10.0f));
    {
        auto hint = juce::String ("Grid: hover = hear, click = adopt, shift-click = breed.   Pad: drag to morph.");
        if (frames.size() > 1)
            hint += "   Moods + grid: " + (scopeAll ? "all " + juce::String ((int) frames.size()) + " frames" : "this frame");
        g.drawText (hint, hintArea, juce::Justification::centredLeft);
    }
}

//==============================================================================
SculptStage::SculptStage()
{
    for (auto* b : { &pullButton, &pluckButton })
    {
        b->setClickingTogglesState (true);
        b->setRadioGroupId (4711);
        b->setColour (juce::TextButton::buttonColourId, theme::grid);
        b->setColour (juce::TextButton::buttonOnColourId, theme::textStrong);
        b->setColour (juce::TextButton::textColourOffId, theme::textStrong);
        b->setColour (juce::TextButton::textColourOnId, theme::panel);
        addAndMakeVisible (*b);
    }
    pullButton.setToggleState (true, juce::dontSendNotification);
    pullButton.setTooltip ("Grab the wave and pull it like rubber. Mouse wheel: how wide the pull is");
    pluckButton.setTooltip ("Pluck a string: sideways = where it is plucked, up = how much. Plucked near an end it is thin and bright, in the middle mellow");
    pullButton.onClick = [this] { if (editor) editor->setTool (SculptEditor::Tool::Pull); };
    pluckButton.onClick = [this] { if (editor) editor->setTool (SculptEditor::Tool::Pluck); };
}

void SculptStage::attach (SculptEditor* e)
{
    if (editor != nullptr)
        editor->onChanged = nullptr;
    editor = e;
    if (editor != nullptr)
    {
        editor->onChanged = [this] { repaint(); };
        (editor->tool() == SculptEditor::Tool::Pull ? pullButton : pluckButton).setToggleState (true, juce::dontSendNotification);
    }
    repaint();
}

void SculptStage::resized()
{
    auto top = getLocalBounds().reduced (10, 8).removeFromTop (22);
    pluckButton.setBounds (top.removeFromRight (60));
    top.removeFromRight (4);
    pullButton.setBounds (top.removeFromRight (60));
}

juce::Rectangle<float> SculptStage::plot() const
{
    auto r = getLocalBounds().toFloat().reduced (14.0f, 10.0f);
    r.removeFromTop (38.0f);
    r.removeFromBottom (34.0f);
    return r;
}

double SculptStage::xOf (const juce::MouseEvent& e) const
{
    const auto r = plot();
    return juce::jlimit (0.0, 1.0, (double) (e.position.x - r.getX()) / (double) r.getWidth());
}

float SculptStage::valueOf (const juce::MouseEvent& e) const
{
    const auto r = plot();
    return (r.getCentreY() - e.position.y) / (r.getHeight() * 0.5f * 0.86f);
}

void SculptStage::mouseMove (const juce::MouseEvent& e) { hoverX = xOf (e); hoverV = valueOf (e); repaint(); }
void SculptStage::mouseExit (const juce::MouseEvent&) { hoverX = -1.0; repaint(); }
void SculptStage::mouseDown (const juce::MouseEvent& e) { if (editor) editor->gestureBegin (xOf (e), valueOf (e)); }
void SculptStage::mouseDrag (const juce::MouseEvent& e) { hoverX = xOf (e); hoverV = valueOf (e); if (editor) editor->gestureDrag (xOf (e), valueOf (e)); }
void SculptStage::mouseUp (const juce::MouseEvent&) { if (editor) editor->gestureEnd(); }

void SculptStage::mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails& w)
{
    if (editor)
        editor->setTension (editor->tension() * std::exp (0.6f * w.deltaY));
}

void SculptStage::paint (juce::Graphics& g)
{
    auto all = getLocalBounds().toFloat();
    g.setColour (theme::grid.withAlpha (0.9f));
    g.fillRoundedRectangle (all, 12.0f);
    if (editor == nullptr)
        return;

    const auto accent = editor->accentColour();
    const auto r = plot();
    const float mid = r.getCentreY(), half = r.getHeight() * 0.5f * 0.86f;

    g.setColour (theme::panelBorder);
    for (int i = 1; i < 8; ++i)
        g.drawVerticalLine ((int) (r.getX() + r.getWidth() * (float) i / 8.0f), r.getY(), r.getBottom());
    g.setColour (theme::textMuted.withAlpha (0.4f));
    g.drawHorizontalLine ((int) mid, r.getX(), r.getRight());

    auto path = [&] (const std::vector<float>& cycle, bool close)
    {
        juce::Path p;
        const int n = juce::jmax (64, (int) r.getWidth());
        for (int i = 0; i <= n; ++i)
        {
            const float x = r.getX() + r.getWidth() * (float) i / (float) n;
            const float y = mid - cycle[(size_t) ((double) i / n * (double) (cycle.size() - 1))] * half;
            i == 0 ? p.startNewSubPath (x, y) : p.lineTo (x, y);
        }
        if (close)
        {
            p.lineTo (r.getRight(), mid);
            p.lineTo (r.getX(), mid);
            p.closeSubPath();
        }
        return p;
    };

    const bool pluck = editor->tool() == SculptEditor::Tool::Pluck;
    const double gx = editor->gestureActive() ? editor->gestureX() : hoverX;
    if (gx >= 0.0)   // what the tool will touch
    {
        const float x = r.getX() + (float) gx * r.getWidth();
        if (pluck)
        {
            // a taut string, pulled up at the pluck point; how far = how much
            const float amount = juce::jlimit (0.0f, 1.0f, (hoverV + 1.0f) * 0.5f);
            const float tipY = mid - amount * half;
            g.setColour (accent.withAlpha (0.25f));
            g.drawLine (x, r.getY(), x, r.getBottom(), 1.0f);
            juce::Path string;
            string.startNewSubPath (r.getX(), mid);
            string.lineTo (x, tipY);
            string.lineTo (r.getRight(), mid);
            const float dashes[] = { 6.0f, 4.0f };
            juce::Path dashed;
            juce::PathStrokeType (2.0f).createDashedStroke (dashed, string, dashes, 2);
            g.setColour (accent);
            g.fillPath (dashed);
            g.fillEllipse (x - 5.0f, tipY - 5.0f, 10.0f, 10.0f);
            g.fillEllipse (r.getX() - 3.0f, mid - 3.0f, 6.0f, 6.0f);
            g.fillEllipse (r.getRight() - 3.0f, mid - 3.0f, 6.0f, 6.0f);
        }
        else
        {
            const float w = editor->tension() * r.getWidth();
            g.setColour (accent.withAlpha (0.10f));
            g.fillRect (x - w, r.getY(), 2.0f * w, r.getHeight());
        }
    }

    if (! editor->ghostCycle().empty())   // the wave before this gesture
    {
        g.setColour (theme::textMuted.withAlpha (0.55f));
        g.strokePath (path (editor->ghostCycle(), false), juce::PathStrokeType (1.4f));
    }
    const auto& cycle = editor->shownCycle();
    if (! cycle.empty())
    {
        g.setColour (accent.withAlpha (0.18f));
        g.fillPath (path (cycle, true));
        g.setColour (accent);
        g.strokePath (path (cycle, false), juce::PathStrokeType (2.6f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    }

    // Harmonics along the bottom (first 64 partials, 54 dB)
    {
        const auto& h = editor->shownHarmonics();
        constexpr int kBars = 64;
        auto bars = getLocalBounds().toFloat().reduced (14.0f, 6.0f).removeFromBottom (28.0f);
        double peak = 1e-12;
        for (int k = 1; k <= kBars && k < (int) h.size(); ++k)
            peak = std::max (peak, std::abs (h[(size_t) k]));
        const float bw = bars.getWidth() / (float) kBars;
        for (int k = 1; k <= kBars && k < (int) h.size(); ++k)
        {
            const double db = 20.0 * std::log10 (std::max (std::abs (h[(size_t) k]) / peak, 1e-6));
            const float bh = (float) juce::jlimit (0.0, 1.0, (db + 54.0) / 54.0) * bars.getHeight();
            g.setColour (accent.withAlpha (0.3f + 0.6f * bh / bars.getHeight()));
            g.fillRect (bars.getX() + (float) (k - 1) * bw + 0.5f, bars.getBottom() - bh, juce::jmax (1.0f, bw - 1.0f), bh);
        }
    }

    if (pluck && gx >= 0.0)   // what the pick position does to each harmonic
    {
        const float amount = juce::jlimit (0.0f, 1.0f, (hoverV + 1.0f) * 0.5f);
        auto bars = getLocalBounds().toFloat().reduced (14.0f, 6.0f).removeFromBottom (28.0f);
        constexpr int kBars = 64;
        const float bw = bars.getWidth() / (float) kBars;
        juce::Path curve;
        for (int k = 1; k <= kBars; ++k)
        {
            const float gain = (1.0f - amount) + amount * (float) std::abs (std::sin (juce::MathConstants<double>::pi * k * gx));
            const float px = bars.getX() + ((float) k - 0.5f) * bw, py = bars.getBottom() - gain * bars.getHeight();
            k == 1 ? curve.startNewSubPath (px, py) : curve.lineTo (px, py);
        }
        g.setColour (theme::textStrong.withAlpha (0.8f));
        g.strokePath (curve, juce::PathStrokeType (1.4f));
    }

    g.setColour (theme::textMuted);
    g.setFont (theme::font (10.0f, true));
    g.drawText (pluck ? "PLUCK: like a guitar string. Sideways = where you pluck (near an end: thin, bright; middle: round). Up = how much" : "PULL: drag the wave.  Mouse wheel = width of the pull",
                getLocalBounds().toFloat().reduced (14.0f, 8.0f).removeFromTop (16.0f).withTrimmedRight (140.0f), juce::Justification::centredLeft);
    if (const auto summary = editor->scopeSummary(); summary.isNotEmpty())
    {
        g.setColour (accent);
        g.drawText (summary, getLocalBounds().toFloat().reduced (14.0f, 8.0f).withTrimmedTop (16.0f).removeFromTop (14.0f).withTrimmedRight (140.0f),
                    juce::Justification::centredLeft);
    }
}

} // namespace moder
