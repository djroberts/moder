#include "ModUI.h"
#include "Theme.h"
#include "../ModDestinations.h"
#include "../Parameters.h"
#include "LanePanel.h"
#include "../fx/FxTypes.h"

#include <map>

namespace moder
{

juce::Colour modSourceColour (int s)
{
    using S = ModSource;
    const auto src = static_cast<S> (s);
    if (modSourceEnvelope (src) >= 0) return theme::env;
    if (modSourceLfo (src) >= 0) return theme::lfo;
    if (modSourceModSeq (src) >= 0) return theme::unison;
    if (modSourceArpSeq (src) >= 0) return theme::pitch;
    if (modSourceEnvSeq (src) >= 0) return theme::tri;
    if (modSourceMacro (src) >= 0) return theme::macro;
    switch (src)
    {
        case S::Velocity:   return theme::saw;
        case S::Note:       return theme::pulse;
        case S::ModWheel:   return theme::sine;
        case S::Aftertouch: return theme::tri;
        case S::Random:     return theme::drift;
        case S::None:
        case S::Env1: case S::Env2: case S::Env3:
        case S::Env4: case S::Env5: case S::Env6: case S::Env7: case S::Env8:
        case S::Lfo1: case S::Lfo2: case S::Lfo3:
        case S::Lfo4: case S::Lfo5: case S::Lfo6: case S::Lfo7: case S::Lfo8:
        case S::ModSeq1: case S::ModSeq2: case S::ModSeq3:
        case S::ArpSeq1: case S::ArpSeq2: case S::ArpSeq3:
        case S::EnvSeq1: case S::EnvSeq2: case S::EnvSeq3:
        case S::ModSeq4: case S::ArpSeq4: case S::EnvSeq4:
        case S::Macro1: case S::Macro2: case S::Macro3: case S::Macro4:
        case S::Macro5: case S::Macro6: case S::Macro7: case S::Macro8:
        case S::Count:      break;
    }
    return theme::textMuted;
}

//==============================================================================
ModSourceHandle::ModSourceHandle()
{
    setMouseCursor (juce::MouseCursor::DraggingHandCursor);
}

void ModSourceHandle::setSource (int s, const juce::String& t, bool canDrag)
{
    source = s;
    text = t;
    draggable = canDrag;
    setMouseCursor (canDrag ? juce::MouseCursor::DraggingHandCursor : juce::MouseCursor::NormalCursor);
    setTooltip (canDrag ? "Drag onto any knob to modulate it (or right-click a knob)" : juce::String());
    repaint();
}

namespace
{
// Compact handle: the centred group's width (dot, gap, text, gap, grip)
constexpr float kCompactDot = 8.0f, kCompactGap = 5.0f, kCompactGrip = 7.0f;
juce::Font compactFont() { return theme::font (12.5f, true); }
float compactGroupWidth (const juce::String& text, bool draggable)
{
    return kCompactDot + kCompactGap + juce::GlyphArrangement::getStringWidth (compactFont(), text)
         + (draggable ? kCompactGap + kCompactGrip : 0.0f);
}
}

juce::Point<float> ModSourceHandle::socketCentre() const
{
    const float h = (float) getHeight() * 0.5f;
    if (! compact)
        return { 11.0f, h };
    if (leftAligned)
        return { kCompactDot * 0.5f + 2.0f, h };
    return { ((float) getWidth() - compactGroupWidth (text, draggable)) * 0.5f + kCompactDot * 0.5f, h };
}

void ModSourceHandle::paint (juce::Graphics& g)
{
    auto b = getLocalBounds().toFloat();
    const auto accent = draggable ? modSourceColour (source) : theme::textMuted;
    const bool hot = draggable && (isMouseOver() || dragging);

    if (compact)
    {
        // One centred group: socket dot, text, grip. The hover pill hugs the group (with padding).
        const auto font = compactFont();
        const float dotD = kCompactDot, gap = kCompactGap, gripW = kCompactGrip;
        float textW = juce::GlyphArrangement::getStringWidth (font, text);
        float groupW = compactGroupWidth (text, draggable);
        auto group = juce::Rectangle<float> (groupW, b.getHeight()).withCentre (b.getCentre());
        if (leftAligned)
        {
            // From the left edge (the hover pill's padding included); long text is cut to the width
            const float room = b.getWidth() - 2.0f;
            if (groupW > room)
            {
                textW = juce::jmax (0.0f, textW - (groupW - room));
                groupW = room;
            }
            group = juce::Rectangle<float> (2.0f, 0.0f, groupW, b.getHeight());
        }
        if (hot)
        {
            g.setColour (accent.withAlpha (0.12f));
            const auto pill = group.expanded (7.0f, 0.0f).withSizeKeepingCentre (groupW + 14.0f, 20.0f);
            g.fillRoundedRectangle (leftAligned ? pill.withX (0.0f).withWidth (groupW + 6.0f) : pill, 10.0f);
        }
        const auto dot = group.removeFromLeft (dotD).withSizeKeepingCentre (dotD, dotD);
        g.setColour (accent);
        g.fillEllipse (dot);
        group.removeFromLeft (gap);
        g.setColour (theme::textStrong);
        g.setFont (font);
        g.drawText (text, group.removeFromLeft (textW + 1.0f), juce::Justification::centredLeft, true);
        if (draggable)
        {
            group.removeFromLeft (gap - 1.0f);
            const auto grip = group.removeFromLeft (gripW).withSizeKeepingCentre (gripW, 11.0f);
            g.setColour (hot ? accent : theme::textMuted.withAlpha (0.7f));
            for (int y = 0; y < 3; ++y)
                for (int x = 0; x < 2; ++x)
                    g.fillEllipse (grip.getX() + (float) x * 4.6f, grip.getY() + (float) y * 4.3f, 2.2f, 2.2f);
        }
        return;
    }

    if (hot)
    {
        g.setColour (accent.withAlpha (0.10f));
        g.fillRoundedRectangle (b.reduced (0.0f, 6.0f), 8.0f);
    }

    auto row = b.reduced (6.0f, 0.0f);
    auto dot = row.removeFromLeft (10.0f).withSizeKeepingCentre (10.0f, 10.0f);
    g.setColour (accent);
    g.fillEllipse (dot);
    if (draggable)
    {
        // Ring around the dot hints "this is a socket you can pull a cable from"
        g.setColour (accent.withAlpha (hot ? 0.5f : 0.25f));
        g.drawEllipse (dot.expanded (3.0f), 1.4f);
    }

    row.removeFromLeft (10.0f);
    g.setColour (theme::textStrong);
    g.setFont (theme::font (15.0f, true));
    g.drawFittedText (text, row.toNearestInt().withTrimmedRight (12), juce::Justification::centredLeft, 1, 0.8f);

    if (! draggable)
        return;
    // Grip dots on the right
    auto grip = row.removeFromRight (10.0f).withSizeKeepingCentre (8.0f, 12.0f);
    g.setColour (hot ? accent : theme::textMuted.withAlpha (0.7f));
    for (int y = 0; y < 3; ++y)
        for (int x = 0; x < 2; ++x)
            g.fillEllipse (grip.getX() + (float) x * 5.0f, grip.getY() + (float) y * 5.0f, 2.4f, 2.4f);
}

void ModSourceHandle::mouseDown (const juce::MouseEvent& e)
{
    menuGesture = e.mods.isPopupMenu() && onMenu != nullptr;
    if (menuGesture)
        onMenu();
}

void ModSourceHandle::mouseDrag (const juce::MouseEvent& e)
{
    if (menuGesture || ! draggable || (! dragging && e.getDistanceFromDragStart() < 4))
        return;
    dragging = true;
    if (onDrag) onDrag (source, e);
}

void ModSourceHandle::mouseUp (const juce::MouseEvent& e)
{
    if (dragging && onDrop)
        onDrop (source, e);
    dragging = false;
    repaint();
}

//==============================================================================
void WireOverlay::show (juce::Point<float> from, juce::Point<float> to, juce::Colour c,
                        juce::Rectangle<float> t, const juce::String& name)
{
    active = true;
    start = from; end = to; colour = c; target = t; targetName = name;
    repaint();
}

void WireOverlay::hide()
{
    active = false;
    repaint();
}

void WireOverlay::paint (juce::Graphics& g)
{
    if (! active)
        return;

    if (! target.isEmpty())
    {
        // Light the control up: a soft, feathered glow with a gentle tint (no hard outline)
        const float corner = 8.0f;
        for (int i = 6; i >= 1; --i)
        {
            g.setColour (colour.withAlpha (0.035f));
            g.fillRoundedRectangle (target.expanded ((float) i * 2.0f), corner + (float) i * 2.0f);
        }
        g.setColour (colour.withAlpha (0.22f));
        g.fillRoundedRectangle (target.expanded (2.0f), corner);
    }

    // Cable with a little gravity sag
    const float sag = juce::jmin (70.0f, 20.0f + 0.1f * start.getDistanceFrom (end));
    juce::Path cable;
    cable.startNewSubPath (start);
    cable.cubicTo (start.translated (0.0f, sag), end.translated (0.0f, sag), end);

    g.setColour (theme::panel.withAlpha (0.9f));
    g.strokePath (cable, { 6.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded });
    g.setColour (colour);
    g.strokePath (cable, { 3.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded });

    for (auto p : { start, end })
    {
        auto plug = juce::Rectangle<float> (11.0f, 11.0f).withCentre (p);
        g.setColour (theme::knobTop);
        g.fillEllipse (plug);
        g.setColour (colour);
        g.drawEllipse (plug, 2.4f);
    }

    if (targetName.isNotEmpty())
    {
        const auto font = theme::font (11.5f, true);
        const float w = juce::GlyphArrangement::getStringWidth (font, targetName) + 18.0f;
        auto tag = juce::Rectangle<float> (w, 22.0f).withCentre (end.translated (0.0f, -24.0f));
        g.setColour (colour);
        g.fillRoundedRectangle (tag, 11.0f);
        g.setColour (juce::Colours::white);
        g.setFont (font);
        g.drawText (targetName, tag, juce::Justification::centred);
    }
}

//==============================================================================
PolarityToggle::PolarityToggle() : juce::Button ("bipolar"), accent (theme::textMuted)
{
    setClickingTogglesState (true);
    setMouseCursor (juce::MouseCursor::PointingHandCursor);
}

void PolarityToggle::paintButton (juce::Graphics& g, bool highlighted, bool down)
{
    // Segmented pill:  [ + | ± ]  - left = unipolar, right = bipolar
    auto b = getLocalBounds().toFloat().reduced (1.0f, 3.0f);
    const float radius = b.getHeight() * 0.5f;
    const bool on = getToggleState();
    const bool hoverRight = highlighted && getMouseXYRelative().x >= getWidth() / 2;

    g.setColour (theme::track);
    g.fillRoundedRectangle (b, radius);

    // Active segment: a raised knob in the source colour that slides between the halves
    auto half = b.withWidth (b.getWidth() * 0.5f).reduced (1.5f);
    if (on)
        half = half.withX (b.getCentreX() + 1.5f);
    if (down)
        half = half.reduced (0.5f);
    g.setColour (accent.withAlpha (highlighted ? 0.95f : 0.85f));
    g.fillRoundedRectangle (half, half.getHeight() * 0.5f);

    // Glyphs, drawn as strokes so they're crisp at any scale
    auto glyph = [&] (juce::Rectangle<float> seg, bool bipolarGlyph, bool active, bool hover)
    {
        const auto c = seg.getCentre();
        const float s = 3.5f;
        juce::Path p;
        if (bipolarGlyph)
        {
            // ±
            p.startNewSubPath (c.x - s, c.y - 1.5f);  p.lineTo (c.x + s, c.y - 1.5f);
            p.startNewSubPath (c.x, c.y - 1.5f - s);  p.lineTo (c.x, c.y - 1.5f + s);
            p.startNewSubPath (c.x - s, c.y + 3.5f);  p.lineTo (c.x + s, c.y + 3.5f);
        }
        else
        {
            // +
            p.startNewSubPath (c.x - s, c.y);  p.lineTo (c.x + s, c.y);
            p.startNewSubPath (c.x, c.y - s);  p.lineTo (c.x, c.y + s);
        }
        g.setColour (active ? juce::Colours::white
                            : hover ? theme::textStrong.withAlpha (0.75f) : theme::textMuted);
        g.strokePath (p, { 1.5f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded });
    };
    const auto left = b.withWidth (b.getWidth() * 0.5f), right = left.withX (b.getCentreX());
    glyph (left,  false, ! on, highlighted && ! hoverRight);
    glyph (right, true,  on,   hoverRight);
}

//==============================================================================
void DestButton::paintButton (juce::Graphics& g, bool highlighted, bool down)
{
    // Same shape as ModerLookAndFeel::drawComboBox
    auto r = getLocalBounds().toFloat().reduced (1.0f);
    const float radius = r.getHeight() * 0.5f;
    const bool hot = highlighted || down;

    g.setColour (hot ? accent.withAlpha (down ? 0.14f : 0.08f) : theme::panel);
    g.fillRoundedRectangle (r, radius);
    g.setColour (hot ? accent.withAlpha (0.7f) : theme::panelBorder.darker (0.05f));
    g.drawRoundedRectangle (r, radius, 1.2f);

    // Chevron pointing right: this opens a (sub-)menu tree
    const float cx = r.getRight() - 12.0f, cy = r.getCentreY();
    juce::Path chevron;
    chevron.startNewSubPath (cx - 1.5f, cy - 3.5f);
    chevron.lineTo (cx + 2.0f, cy);
    chevron.lineTo (cx - 1.5f, cy + 3.5f);
    g.setColour (accent);
    g.strokePath (chevron, { 1.6f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded });

    g.setColour (findColour (juce::TextButton::textColourOffId));
    g.setFont (theme::font (11.5f, true));
    g.drawFittedText (getButtonText(), r.withTrimmedLeft (10.0f).withTrimmedRight (22.0f).toNearestInt(),
                      juce::Justification::centredLeft, 1, 0.9f);
}

//==============================================================================
SlotCheckBox::SlotCheckBox() : juce::Button ("on"), accent (theme::textMuted)
{
    setClickingTogglesState (true);
    setMouseCursor (juce::MouseCursor::PointingHandCursor);
}

void SlotCheckBox::paintButton (juce::Graphics& g, bool highlighted, bool down)
{
    auto box = getLocalBounds().toFloat().withSizeKeepingCentre (15.0f, 15.0f);
    if (down)
        box = box.reduced (0.5f);
    const bool on = getToggleState();
    const float radius = 4.0f;

    if (on)
    {
        g.setColour (highlighted ? accent.brighter (0.1f) : accent);
        g.fillRoundedRectangle (box, radius);

        const auto c = box.reduced (3.5f, 4.0f);
        juce::Path tick;
        tick.startNewSubPath (c.getX(), c.getCentreY() + 0.5f);
        tick.lineTo (c.getX() + c.getWidth() * 0.38f, c.getBottom());
        tick.lineTo (c.getRight(), c.getY());
        g.setColour (juce::Colours::white);
        g.strokePath (tick, { 1.7f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded });
    }
    else
    {
        g.setColour (juce::Colours::white);
        g.fillRoundedRectangle (box, radius);
        g.setColour (highlighted ? accent : theme::panelBorder.darker (0.15f));
        g.drawRoundedRectangle (box.reduced (0.7f), radius, 1.4f);
    }
}

//==============================================================================
BipolarBar::BipolarBar (juce::RangedAudioParameter& p, juce::Colour c)
    : accent (c),
      attachment (p, [this] (float v) { value = v; repaint(); })
{
    attachment.sendInitialUpdate();
    setMouseCursor (juce::MouseCursor::LeftRightResizeCursor);
}

void BipolarBar::paint (juce::Graphics& g)
{
    auto b = getLocalBounds().toFloat().reduced (1.0f, 3.0f);
    const float radius = b.getHeight() * 0.5f;
    const bool hot = isMouseOver() || isMouseButtonDown();

    juce::Path trackShape;
    trackShape.addRoundedRectangle (b, radius);
    g.setColour (hot ? theme::track.darker (0.04f) : theme::track);
    g.fillPath (trackShape);

    // Fill grows out of the centre: square edge at zero, rounded edge at the tip.
    const float mid = b.getCentreX();
    const float x = mid + value * b.getWidth() * 0.5f;
    const auto fill = juce::Rectangle<float>::leftTopRightBottom (juce::jmin (mid, x), b.getY(), juce::jmax (mid, x), b.getBottom());
    const bool positive = x >= mid;

    // Bipolar: the source also swings the other way - show that half as a ghost
    if (mirrored && fill.getWidth() > 0.0f)
    {
        const auto ghost = fill.withX (2.0f * mid - fill.getRight());
        const float r = juce::jmin (radius, ghost.getWidth());
        juce::Path ghostShape;
        ghostShape.addRoundedRectangle (ghost.getX(), ghost.getY(), ghost.getWidth(), ghost.getHeight(), r, r,
                                        positive, ! positive, positive, ! positive);
        juce::Graphics::ScopedSaveState s (g);
        g.reduceClipRegion (trackShape);
        g.setColour (accent.withAlpha (0.28f));
        g.fillPath (ghostShape);
    }

    if (fill.getWidth() > 0.0f)
    {
        const float r = juce::jmin (radius, fill.getWidth());
        juce::Path fillShape;
        fillShape.addRoundedRectangle (fill.getX(), fill.getY(), fill.getWidth(), fill.getHeight(), r, r,
                                       ! positive, positive, ! positive, positive);
        juce::Graphics::ScopedSaveState s (g);
        g.reduceClipRegion (trackShape);
        g.setColour (accent);
        g.fillPath (fillShape);
    }

    // Zero marker
    g.setColour (theme::textStrong.withAlpha (0.22f));
    g.fillRect (juce::Rectangle<float> (1.5f, b.getHeight() - 6.0f).withCentre ({ mid, b.getCentreY() }));

    // Value: dark on the track, white where it sits on the fill
    const int pct = juce::roundToInt (value * 100.0f);
    const auto label = (pct > 0 ? "+" : pct < 0 ? juce::String::fromUTF8 ("\xe2\x88\x92") : juce::String())
                       + juce::String (std::abs (pct)) + "%";
    g.setFont (theme::font (11.5f, true));

    {
        juce::Graphics::ScopedSaveState s (g);
        g.excludeClipRegion (fill.toNearestInt());
        g.setColour (pct == 0 ? theme::textMuted : theme::textStrong);
        g.drawText (label, b, juce::Justification::centred);
    }
    if (fill.getWidth() > 0.0f)
    {
        juce::Graphics::ScopedSaveState s (g);
        g.reduceClipRegion (fill.toNearestInt());
        g.setColour (juce::Colours::white);
        g.drawText (label, b, juce::Justification::centred);
    }
}

void BipolarBar::mouseDown (const juce::MouseEvent&)
{
    dragStart = value;
    attachment.beginGesture();
}

void BipolarBar::mouseDrag (const juce::MouseEvent& e)
{
    const float sensitivity = e.mods.isShiftDown() ? 0.2f : 1.0f;
    const float v = juce::jlimit (-1.0f, 1.0f, dragStart + 2.0f * sensitivity * (float) e.getDistanceFromDragStartX() / (float) juce::jmax (1, getWidth()));
    attachment.setValueAsPartOfGesture (v);
}

void BipolarBar::mouseUp (const juce::MouseEvent&)
{
    attachment.endGesture();
}

void BipolarBar::mouseDoubleClick (const juce::MouseEvent&)
{
    attachment.setValueAsCompleteGesture (0.0f);
}

void BipolarBar::mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails& w)
{
    attachment.setValueAsCompleteGesture (juce::jlimit (-1.0f, 1.0f, value + (w.deltaY > 0 ? 0.01f : -0.01f)));
}

//==============================================================================
void CrossButton::paintButton (juce::Graphics& g, bool highlighted, bool down)
{
    auto b = getLocalBounds().toFloat();
    if (highlighted || down)
    {
        g.setColour (theme::saw.withAlpha (down ? 0.18f : 0.10f));
        g.fillRoundedRectangle (b, 5.0f);
    }

    auto x = b.withSizeKeepingCentre (7.0f, 7.0f);
    juce::Path cross;
    cross.startNewSubPath (x.getTopLeft());     cross.lineTo (x.getBottomRight());
    cross.startNewSubPath (x.getTopRight());    cross.lineTo (x.getBottomLeft());
    g.setColour (highlighted || down ? theme::saw : theme::textMuted);
    g.strokePath (cross, { 1.6f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded });
}

//==============================================================================
// Whether a slot destination does anything for the slot's current generator (the same rules as the
// slot card's visible knobs). Non-slot destinations always apply. The parameters themselves stay
// fixed (hosts need a static list); only the menu follows the slot.
static bool slotDestApplies (ModerProcessor& processor, const params::ModDest& dest)
{
    using P = ModParam;
    const auto p = dest.target.param;
    const int pi = (int) p;
    const bool slotParam = p == P::SlotLevel || p == P::SlotPan || p == P::SlotIndex || p == P::SlotPhase || p == P::SlotWidth
                           || p == P::SlotDetune || p == P::SlotBlend || p == P::SlotSpread || p == P::SlotNoiseTone
                           || p == P::SlotFmAmount || p == P::SlotFmFeedback || p == P::SlotVcoRing || p == P::SlotVcoRingHz
                           || (pi >= (int) P::SlotPhysDecay && pi <= (int) P::SlotPhysSpread) || p == P::SlotPdWarp
                           || (pi >= (int) P::SlotWarp1 && pi < (int) P::SlotWarp1 + moder::kNumWarpStages)
                           || (pi >= (int) P::SlotFmLevel1 && pi < (int) P::SlotFmLevel1 + params::kNumFmOps);
    if (! slotParam)
        return true;

    const int key = params::slotKey (dest.target.a + 1, dest.target.b);
    auto raw = [&] (const juce::String& id) { return processor.state().getRawParameterValue (id)->load(); };
    const int t = juce::roundToInt (raw (params::keyId (key, "type")));
    if (t == params::TypeOff)
        return false;   // an unused slot has no sub-menu at all
    const bool noise = t == params::TypeNoise, fm = t == params::TypeFm, vco = t == params::TypeVco64;
    const bool phys = t == params::TypePhysical;
    const bool pdSlot = t == params::TypePhaseDist;
    if (p == P::SlotPdWarp)
        return pdSlot;
    if (pi >= (int) P::SlotPhysDecay && pi <= (int) P::SlotPhysSpread)
    {
        if (! phys)
            return false;
        const bool modalRes = juce::roundToInt (raw (params::keyId (key, "phys_resonator"))) == 2;
        if (p == P::SlotPhysTension)
            return ! modalRes;   // the waveguides only
        if (p == P::SlotPhysSpread)
            return ! modalRes && juce::roundToInt (raw (params::keyId (key, "phys_courses"))) > 1;
        return true;
    }
    const bool sampleLayout = t == params::TypeMultisample || t == params::TypeSpectral || t == params::TypeWaveChain || t == params::TypeGranular;

    if (pi >= (int) P::SlotWarp1 && pi < (int) P::SlotWarp1 + moder::kNumWarpStages)
        return ! fm && ! vco && ! phys && ! pdSlot && ! sampleLayout
               && juce::roundToInt (raw (params::warpModeId (key, pi - (int) P::SlotWarp1))) != 0;   // a stage that's off moves nothing
    if (pi >= (int) P::SlotFmLevel1 && pi < (int) P::SlotFmLevel1 + params::kNumFmOps)
        return fm;
    switch (p)
    {
        case P::SlotLevel:
        case P::SlotPan:        return true;
        case P::SlotPhase:      return ! noise && ! fm && ! vco && ! phys && ! pdSlot && ! sampleLayout;
        case P::SlotIndex:      return t == params::TypeWavetable || t == params::TypeSpectral || t == params::TypeWaveChain || t == params::TypeGranular
                                       || (t == params::TypeCustom && processor.customFrameCount (key) > 1);
        case P::SlotWidth:      return vco || (t == params::TypeBasic && juce::roundToInt (raw (params::keyId (key, "shape"))) == params::ShapePulse);
        case P::SlotDetune:
        case P::SlotBlend:
        case P::SlotSpread:     return ! noise && ! vco && ! phys && ! pdSlot;   // the unison page (VCO64 has its own)
        case P::SlotNoiseTone:  return noise;
        case P::SlotFmAmount:
        case P::SlotFmFeedback: return fm;
        case P::SlotVcoRing:    return vco && juce::roundToInt (raw (params::keyId (key, "vco64_ring_mode"))) != 1;
        case P::SlotVcoRingHz:  return vco && juce::roundToInt (raw (params::keyId (key, "vco64_ring_mode"))) == 1;
        default:                return true;
    }
}

juce::PopupMenu buildModDestMenu (ModerProcessor& processor, const juce::String& current)
{
    // A tree of sub-menus following each destination's menu path ("Osc 1/Slot 2"); a path's lanes and
    // inserts are built from what exists instead
    struct Node
    {
        std::vector<std::pair<juce::String, std::unique_ptr<Node>>> children;   // in order of first appearance
        std::vector<int> items;
        int lanesOfPath = -1;
        bool buses = false;   // the buses, built from their effects as they are now
        Node& child (const juce::String& name)
        {
            for (auto& c : children)
                if (c.first == name)
                    return *c.second;
            children.emplace_back (name, std::make_unique<Node>());
            return *children.back().second;
        }
    };
    Node root;
    const auto& dests = params::modDestinations();
    auto indexOf = [&dests] (const juce::String& id)
    {
        const auto* d = params::modDestById (id);
        return d != nullptr ? (int) (d - dests.data()) : -1;
    };
    for (size_t d = 0; d < dests.size(); ++d)
    {
        const auto& dest = dests[d];
        const bool laneDest = dest.target.param == ModParam::LaneVolume || dest.target.param == ModParam::LanePan;
        int path = 0, slot = 0, field = 0;
        const bool fxDest = params::parseFxId (dest.id, path, slot, field);
        if (laneDest || fxDest)
        {
            const int p = fxDest ? path : dest.target.a;
            Node* node = &root;
            node = p == params::kVoicePath ? &node->child ("Voice Lanes") : &node->child (params::pathName (p)).child ("Lanes");
            node->lanesOfPath = p;
            continue;
        }
        if (dest.isGlobal())
        {
            root.child ("Buses (global)").buses = true;
            continue;
        }
        if (dest.id != current && ! slotDestApplies (processor, dest))
            continue;
        Node* node = &root;
        for (const auto& part : juce::StringArray::fromTokens (dest.menu, "/", {}))
            node = &node->child (part);
        node->items.push_back ((int) d);
    }

    auto item = [&] (juce::PopupMenu& m, const juce::String& id, const juce::String& name)
    {
        const int d = indexOf (id);
        if (d >= 0)
            m.addItem (d + 2, name, true, id == current);
    };
    // Lanes that have inserts or are fed: Volume, Pan, then each insert (by name) with its own settings
    auto lanesMenu = [&] (int path)
    {
        juce::PopupMenu m;
        for (int lane = 0; lane < params::kNumLanes; ++lane)
        {
            const auto inserts = processor.laneInserts (path, lane);
            if (inserts.empty() && LanePanel::feeders (processor, path, lane).isEmpty())
                continue;
            juce::PopupMenu lm;
            item (lm, params::laneId (path, lane, "volume"), "Volume");
            item (lm, params::laneId (path, lane, "pan"), "Pan");
            if (! inserts.empty())
                lm.addSeparator();
            for (int slot : inserts)
            {
                juce::PopupMenu im;
                const int kind = processor.insertKind (path, slot);
                for (int f = 0; f < params::kNumInsertFields; ++f)
                    if (params::fieldBelongsTo (f, kind))
                        item (im, params::fxId (path, slot, params::insertFieldNames[f]), processor.insertField (f).getName (64));
                lm.addSubMenu (processor.insertLabel (path, slot), im);
            }
            m.addSubMenu ("Lane " + juce::String (lane + 1), lm);
        }
        if (m.getNumItems() == 0)
            m.addItem (-1, "(no lanes in use)", false);
        return m;
    };

    // Each bus: Volume, Pan, then its effects in order (by name) with their own settings
    auto busesMenu = [&]
    {
        juce::PopupMenu m;
        m.addSectionHeader ("After the voices: global sources only");
        for (int bus = 0; bus < params::kNumFxBuses; ++bus)
        {
            juce::PopupMenu bm;
            item (bm, params::busId (bus, "volume"), "Volume");
            item (bm, params::busId (bus, "pan"), "Pan");
            const auto chain = processor.busFxChain (bus);
            if (! chain.empty())
                bm.addSeparator();
            for (size_t k = 0; k < chain.size(); ++k)
            {
                const int pool = chain[k];
                const int type = juce::roundToInt (processor.busFxValue (pool, params::BusFxType));
                const auto& info = moderfx::fxInfo (type);
                juce::PopupMenu fm;
                for (int q = 0; q < moderfx::numFxParams; ++q)
                    if (info.params[(size_t) q].isNotEmpty())
                        item (fm, params::busFxDestId (pool, params::BusFxP1 + q), info.params[(size_t) q]);
                item (fm, params::busFxDestId (pool, params::BusFxMix), "Mix");
                bm.addSubMenu (juce::String ((int) k + 1) + ". " + info.name, fm);
            }
            m.addSubMenu (params::busName (bus), bm);
        }
        return m;
    };

    std::function<juce::PopupMenu (const Node&)> make = [&] (const Node& n)
    {
        if (n.lanesOfPath >= 0)
            return lanesMenu (n.lanesOfPath);
        if (n.buses)
            return busesMenu();
        juce::PopupMenu m;
        for (int d : n.items)
            m.addItem (d + 2, dests[(size_t) d].name, true, dests[(size_t) d].id == current);
        if (! n.items.empty() && ! n.children.empty())
            m.addSeparator();
        for (const auto& c : n.children)
            m.addSubMenu (c.first, make (*c.second));
        return m;
    };
    auto menu = make (root);
    menu.addSeparator();
    menu.addItem (1, juce::String::fromUTF8 ("\xe2\x80\x94  none"), true, current.isEmpty());
    return menu;
}

//==============================================================================
void WarnChip::paintButton (juce::Graphics& g, bool highlighted, bool down)
{
    auto b = getLocalBounds().toFloat().reduced (1.0f, 5.0f);
    if (down)
        b = b.reduced (0.5f);
    const auto c = theme::pulse;
    const bool clickable = isEnabled();
    g.setColour (c.withAlpha (clickable && highlighted ? 0.28f : 0.16f));
    g.fillRoundedRectangle (b, b.getHeight() * 0.5f);
    g.setColour (c.withAlpha (0.9f));
    g.drawRoundedRectangle (b, b.getHeight() * 0.5f, 1.2f);
    g.setColour (c.darker (0.45f));
    g.setFont (theme::font (9.5f, true).withExtraKerningFactor (0.06f));
    g.drawText (getButtonText(), b, juce::Justification::centred);
}

//==============================================================================
ModRow::ModRow (ModerProcessor& p, int index)
    : processor (p), state (p.state()), slot (index),
      sourceAttachment (*p.state().getParameter (params::modId (index, "src")), [this] (float v)
      {
          source = juce::roundToInt (v);
          sourceBox.setSelectedId (source + 1, juce::dontSendNotification);
          updateLook();
      }),
      amount (*p.state().getParameter (params::modId (index, "amt")), theme::textMuted)
{
    for (int i = 0; i < params::modSources.size(); ++i)
        sourceBox.addItem (i == 0 ? juce::String::fromUTF8 ("\xe2\x80\x94") : p.modSourceName (i), i + 1);
    sourceBox.onChange = [this] { sourceAttachment.setValueAsCompleteGesture ((float) (sourceBox.getSelectedId() - 1)); };

    destButton.setTooltip ("Destination (or drag a source title onto a knob)");
    destButton.setColour (juce::TextButton::buttonColourId, theme::panel);
    destButton.setColour (juce::TextButton::buttonOnColourId, theme::panel);
    destButton.onClick = [this]
    {
        juce::Component::SafePointer<ModRow> safe (this);
        buildModDestMenu (processor, dest).showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&destButton), [safe] (int id)
        {
            if (safe == nullptr || id <= 0)
                return;
            const auto& dests = params::modDestinations();
            safe->processor.setModDest (safe->slot, id == 1 || id - 2 >= (int) dests.size() ? juce::String() : dests[(size_t) (id - 2)].id);
            safe->refresh();
        });
    };

    sourceBox.setTooltip ("Modulation source");
    enabled.setTooltip ("Slot " + juce::String (index + 1) + ": switch this route on or off");
    enabled.onStateChange = [this] { if (enabled.getToggleState() != isOn) updateLook(); };
    bipolar.onStateChange = [this] { if (bipolar.getToggleState() != isBipolar) updateLook(); };
    clear.setTooltip ("Clear this slot");
    clear.onClick = [this] { processor.clearModSlot (slot); refresh(); };
    fix.onClick = [this] { processor.makeModSourceGlobal (source); refresh(); };
    addChildComponent (fix);

    for (auto* c : std::initializer_list<juce::Component*> { &enabled, &sourceBox, &destButton, &amount, &bipolar, &clear })
        addAndMakeVisible (c);

    enabledAttachment = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment> (state, params::modId (index, "on"), enabled);
    bipolarAttachment = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment> (state, params::modId (index, "bipolar"), bipolar);
    sourceAttachment.sendInitialUpdate();
    refresh();
}

void ModRow::refresh()
{
    // Renamed macros (the editor, a patch)
    for (int m = 0; m < kNumMacros; ++m)
    {
        const int src = (int) macroModSource (m);
        const auto name = processor.modSourceName (src);
        if (sourceBox.getItemText (sourceBox.indexOfItemId (src + 1)) != name)
        {
            sourceBox.changeItemText (src + 1, name);
            if (source == src)
                sourceBox.setText (name, juce::dontSendNotification);
        }
    }
    if (const bool w = processor.modRouteWorks (slot); w != works)
    {
        works = w;
        updateLook();
    }
    const auto d = processor.modDest (slot);
    const auto name = d.isEmpty() ? juce::String() : processor.modDestName (d);   // inserts rename as they change
    if (d == dest && name == shownName && destButton.getButtonText().isNotEmpty())
        return;
    shownName = name;
    dest = d;
    const auto* info = params::modDestById (dest);
    destButton.setButtonText (info != nullptr ? processor.modDestName (dest) : juce::String::fromUTF8 ("\xe2\x80\x94"));
    destButton.setTooltip (info != nullptr ? processor.modDestName (dest) : "Destination (or drag a source title onto a knob)");
    updateLook();
}

void ModRow::updateLook()
{
    isOn = enabled.getToggleState();
    isBipolar = bipolar.getToggleState();

    const auto c = modSourceColour (source);
    enabled.setAccent (source != 0 ? c : theme::textMuted);
    amount.setAccent (c);
    amount.setMirrored (isBipolar);
    bipolar.setAccent (c);
    bipolar.setTooltip (isBipolar ? juce::String::fromUTF8 ("\xc2\xb1  Bipolar: swings both ways around the knob (click for one way)")
                                  : "+  Unipolar: swings one way from the knob (click for both ways)");
    sourceBox.setColour (juce::ComboBox::focusedOutlineColourId, c);
    destButton.setAccent (source != 0 ? c : theme::textMuted);

    // Placeholder ("—") reads as empty, real choices read as content
    sourceBox.setColour (juce::ComboBox::textColourId, source != 0 ? theme::textStrong : theme::textMuted);
    destButton.setColour (juce::TextButton::textColourOffId, dest.isNotEmpty() ? theme::textStrong : theme::textMuted);

    // A per-voice source on a global destination does nothing: say so, and offer the switch that fixes it
    works = processor.modRouteWorks (slot);
    const bool broken = isUsed() && ! works;
    const bool fixable = broken && processor.modSourceCanBeGlobal (source);
    if (broken)
    {
        const auto srcName = processor.modSourceName (source);
        const auto why = srcName + " runs per voice, but " + processor.modDestName (dest)
                       + " is global (one value for all voices): this route does nothing.";
        fix.setButtonText (fixable ? (modSourceLfo ((ModSource) source) >= 0 ? "GLOBAL?" : "FREE?") : "PER VOICE");
        fix.setTooltip (fixable ? why + "\nClick: " + processor.modSourceGlobalAction (source) + "."
                                : why + "\nPick a global source: a global LFO, a free-running sequencer, an arp sequencer, "
                                        "mod wheel, aftertouch or a macro.");
        fix.setEnabled (fixable);
        fix.setMouseCursor (fixable ? juce::MouseCursor::PointingHandCursor : juce::MouseCursor::NormalCursor);
    }
    if (fix.isVisible() != broken)
    {
        fix.setVisible (broken);
        resized();
    }

    // Unused slots and switched-off (or not working) routes fade back
    const float alpha = ! isUsed() ? 0.45f : (isOn && ! broken ? 1.0f : 0.5f);
    amount.setAlpha (alpha);
    bipolar.setAlpha (alpha);
    enabled.setAlpha (isUsed() ? 1.0f : 0.45f);
    for (auto* comp : std::initializer_list<juce::Component*> { &sourceBox, &destButton })
        comp->setAlpha (isUsed() && ! isOn ? 0.6f : 1.0f);
    clear.setVisible (isUsed());
    repaint();
}

void ModRow::paint (juce::Graphics& g)
{
    auto b = getLocalBounds().toFloat();
    const auto c = modSourceColour (source);

    if (isUsed() && isOn)
    {
        const auto card = b.reduced (0.0f, 1.0f);
        g.setColour (c.withAlpha (0.06f));
        g.fillRoundedRectangle (card, 8.0f);
        // Source-coloured spine on the left edge ties the row to its source
        g.setColour (c);
        g.fillRoundedRectangle (card.withWidth (3.0f).reduced (0.0f, 5.0f), 1.5f);
    }

    // Arrow between source and destination: a thin chevron, tinted when the slot is routed
    auto a = arrowArea.toFloat().withSizeKeepingCentre (6.0f, 10.0f);
    juce::Path arrow;
    arrow.startNewSubPath (a.getX(), a.getY());
    arrow.lineTo (a.getRight(), a.getCentreY());
    arrow.lineTo (a.getX(), a.getBottom());
    g.setColour (source != 0 && dest.isNotEmpty() && isOn && works ? c : theme::textMuted.withAlpha (0.6f));
    g.strokePath (arrow, { 1.6f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded });
}

void ModRow::resized()
{
    auto b = getLocalBounds().reduced (0, 2);
    b.removeFromLeft (4);   // room for the source spine
    enabled.setBounds (b.removeFromLeft (24));
    clear.setBounds (b.removeFromRight (22).withSizeKeepingCentre (20, 20));
    b.removeFromRight (4);
    bipolar.setBounds (b.removeFromRight (40));
    b.removeFromRight (6);
    amount.setBounds (b.removeFromRight (juce::jmin (86, b.getWidth() / 4)));
    b.removeFromRight (6);

    const int srcW = juce::jmin (104, (b.getWidth() - 14) * 2 / 5);
    sourceBox.setBounds (b.removeFromLeft (srcW));
    arrowArea = b.removeFromLeft (14);
    if (fix.isVisible())
    {
        fix.setBounds (b.removeFromRight (juce::jmin (66, b.getWidth() / 3)));
        b.removeFromRight (4);
    }
    destButton.setBounds (b);
}

//==============================================================================
ModMatrixPanel::ModMatrixPanel (ModerProcessor& p)
{
    for (int m = 0; m < params::kNumModSlots; ++m)
    {
        rows.push_back (std::make_unique<ModRow> (p, m));
        list.addAndMakeVisible (*rows.back());
    }
    viewport.setViewedComponent (&list, false);
    viewport.setScrollBarsShown (true, false);
    viewport.setScrollBarThickness (6);
    addAndMakeVisible (viewport);
    startTimerHz (5);
}

void ModMatrixPanel::timerCallback()
{
    if (! isShowing())
        return;
    for (auto& r : rows)
        r->refresh();
    layoutRows();
}

void ModMatrixPanel::layoutRows()
{
    std::vector<bool> want (rows.size(), false);
    bool freeShown = false;
    for (size_t i = 0; i < rows.size(); ++i)
    {
        want[i] = rows[i]->isUsed() || ! freeShown;
        freeShown = freeShown || ! rows[i]->isUsed();
    }
    if (want == shown && list.getWidth() == viewport.getWidth() - 10)
        return;
    shown = want;

    constexpr int rowH = 30;
    int y = 0;
    list.setSize (viewport.getWidth() - 10, list.getHeight());
    for (size_t i = 0; i < rows.size(); ++i)
    {
        rows[i]->setVisible (want[i]);
        rows[i]->setBounds (0, want[i] ? y : 0, list.getWidth(), rowH);
        if (want[i])
            y += rowH;
    }
    list.setSize (list.getWidth(), y);
    repaint();   // the empty-matrix hint
}

void ModMatrixPanel::paint (juce::Graphics& g)
{
    if (rows.empty())
        return;

    // Labels sit exactly over the row columns (text inset matches the combo label inset)
    const auto cols = rows.front()->getColumns();
    const auto dx = viewport.getX();
    auto col = [&] (juce::Rectangle<int> r) { return header.withX (r.getX() + dx).withWidth (r.getWidth()); };

    g.setColour (theme::textMuted);
    g.setFont (theme::font (10.0f, true).withExtraKerningFactor (0.08f));
    g.drawText ("SOURCE",      col (cols.source).withTrimmedLeft (8), juce::Justification::centredLeft);
    g.drawText ("DESTINATION", col (cols.dest).withTrimmedLeft (8),   juce::Justification::centredLeft);
    g.drawText ("AMOUNT",      col (cols.amount),                     juce::Justification::centred);

    // Nothing routed yet: say how to start
    if (list.getHeight() <= 30)
    {
        auto hint = viewport.getBounds().withTrimmedTop (list.getHeight() + 18).withHeight (40).reduced (8, 0);
        g.setFont (theme::font (11.5f));
        g.drawFittedText ("No routes yet. Drag the ENV or LFO title onto any knob, right-click a knob, "
                          "or pick a source and destination in the row above.",
                          hint, juce::Justification::centredLeft, 2);
    }
}

void ModMatrixPanel::resized()
{
    auto b = getLocalBounds();
    header = b.removeFromTop (18).withTrimmedRight (10);
    viewport.setBounds (b);
    shown.clear();
    layoutRows();
}

void ModMatrixPanel::showSlot (int slot)
{
    if (slot < 0 || slot >= (int) rows.size())
        return;
    rows[(size_t) slot]->refresh();
    layoutRows();
    const auto r = rows[(size_t) slot]->getBounds();
    const int y = viewport.getViewPositionY();
    if (r.getY() < y)
        viewport.setViewPosition (0, r.getY());
    else if (r.getBottom() > y + viewport.getViewHeight())
        viewport.setViewPosition (0, r.getBottom() - viewport.getViewHeight());
}

} // namespace moder
