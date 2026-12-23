#include "Knob.h"
#include "Theme.h"

namespace moder
{

Knob::Knob (juce::AudioProcessorValueTreeState& state, const juce::String& id,
            const juce::String& name, juce::Colour accent)
    : paramID (id)
{
    init (name, accent);
    attachment = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment> (state, paramID, slider);

    if (auto* param = state.getParameter (paramID))
        slider.setDoubleClickReturnValue (true, param->convertFrom0to1 (param->getDefaultValue()));
}

Knob::Knob (const juce::String& id, const juce::String& name, juce::Colour accent)
    : paramID (id)
{
    init (name, accent);
}

void Knob::init (const juce::String& name, juce::Colour accent)
{
    slider.setSliderStyle (juce::Slider::RotaryHorizontalVerticalDrag);
    slider.setTextBoxStyle (juce::Slider::TextBoxBelow, false, 72, 16);
    slider.setColour (juce::Slider::rotarySliderFillColourId, accent);
    slider.setMouseDragSensitivity (220);
    addAndMakeVisible (slider);

    label.setText (name.toUpperCase(), juce::dontSendNotification);
    label.setFont (theme::font (10.5f, true));
    label.setColour (juce::Label::textColourId, theme::textMuted);
    label.setJustificationType (juce::Justification::centred);
    label.setInterceptsMouseClicks (false, false);
    addAndMakeVisible (label);
}

void Knob::resized()
{
    auto b = getLocalBounds();
    label.setBounds (b.removeFromTop (14));
    slider.setBounds (b);
}

juce::Rectangle<float> Knob::getDialBounds() const
{
    auto layout = slider.getLookAndFeel().getSliderLayout (const_cast<DialSlider&> (slider));
    return layout.sliderBounds.toFloat().translated ((float) slider.getX(), (float) slider.getY()).reduced (3.0f);
}

void Knob::setCurveParameter (juce::AudioProcessorValueTreeState& state, const juce::String& curveParamID)
{
    curveParam = state.getParameter (curveParamID);
    jassert (curveParam != nullptr);
    if (curveParam == nullptr)
        return;

    curveAttachment = std::make_unique<juce::ParameterAttachment> (*curveParam, [this] (float v)
    {
        curve = v;
        repaint();
    });
    curveAttachment->sendInitialUpdate();

    slider.onCurveDown = [this] (const juce::MouseEvent& e)
    {
        if (! (e.mods.isPopupMenu()))
            return false;

        if (e.getNumberOfClicks() >= 2)
        {
            curveAttachment->setValueAsCompleteGesture (0.0f);
            return true;
        }
        curveAtDragStart = curve;
        draggingCurve = true;
        curveAttachment->beginGesture();
        slider.setMouseCursor (juce::MouseCursor::UpDownResizeCursor);
        repaint();
        return true;
    };
    slider.onCurveDrag = [this] (const juce::MouseEvent& e)
    {
        if (! draggingCurve)
            return;
        // Up = more positive (faster start). Shift for fine control.
        const float sens = e.mods.isShiftDown() ? 600.0f : 150.0f;
        float v = juce::jlimit (-1.0f, 1.0f, curveAtDragStart - (float) e.getDistanceFromDragStartY() / sens);
        if (std::abs (v) < 0.02f)
            v = 0.0f;   // easy to get back to straight
        curveAttachment->setValueAsPartOfGesture (v);
    };
    slider.onCurveUp = [this] (const juce::MouseEvent&)
    {
        if (! draggingCurve)
            return;
        draggingCurve = false;
        curveAttachment->endGesture();
        slider.setMouseCursor (juce::MouseCursor::NormalCursor);
        repaint();
    };
    slider.setTooltip ("Right-drag: curve (right double-click resets)");
}

void Knob::setModulation (std::vector<ModRing> newRings, float liveOffset, bool exactRange)
{
    if (newRings == rings && juce::exactlyEqual (liveOffset, live) && exactRange == exact)
        return;
    rings = std::move (newRings);
    live = liveOffset;
    exact = exactRange;
    repaint();
}

void Knob::DialSlider::mouseDown (const juce::MouseEvent& e)
{
    curveGesture = onCurveDown != nullptr && onCurveDown (e);
    menuGesture = false;
    if (curveGesture)
        return;
    // Right-click (knobs without a curve): the modulation menu, if the editor offers one
    if (e.mods.isPopupMenu())
        if (auto* knob = findParentComponentOfClass<Knob>())
            if (auto* host = findParentComponentOfClass<ModMenuHost>())
            {
                menuGesture = true;
                host->showModMenu (*knob);
                return;
            }
    juce::Slider::mouseDown (e);
}

void Knob::DialSlider::mouseDrag (const juce::MouseEvent& e)
{
    if (curveGesture)
    {
        if (onCurveDrag) onCurveDrag (e);
        return;
    }
    if (! menuGesture)
        juce::Slider::mouseDrag (e);
}

void Knob::DialSlider::mouseUp (const juce::MouseEvent& e)
{
    if (curveGesture)
    {
        curveGesture = false;
        if (onCurveUp) onCurveUp (e);
        return;
    }
    if (std::exchange (menuGesture, false))
        return;
    juce::Slider::mouseUp (e);
}

void Knob::paintOverChildren (juce::Graphics& g)
{
    const bool showCurve = curveParam != nullptr && (std::abs (curve) > 1.0e-4f || draggingCurve);
    if (rings.empty() && ! showCurve)
        return;

    // Same geometry as ModerLookAndFeel::drawRotarySlider
    const auto bounds = getDialBounds();
    const auto centre = bounds.getCentre();
    const float radius = juce::jmin (bounds.getWidth(), bounds.getHeight()) * 0.5f;
    const float lineW = juce::jmax (3.0f, radius * 0.15f);
    const float arcR = radius - lineW * 0.5f;
    const auto rp = slider.getRotaryParameters();
    const float a0 = rp.startAngleRadians, a1 = rp.endAngleRadians;

    const float base = (float) slider.valueToProportionOfLength (slider.getValue());
    auto angleAt = [&] (float prop) { return a0 + juce::jlimit (0.0f, 1.0f, prop) * (a1 - a0); };

    if (showCurve)
        paintCurveRing (g, centre, arcR, lineW, a0, a1, base);

    if (rings.empty())
        return;

    if (! exact)
    {
        // Alias knob (e.g. Step -> the oscillator's Pitch): small badge in the source colour
        auto badge = juce::Rectangle<float> (7.0f, 7.0f).withCentre ({ bounds.getRight() - 2.0f, bounds.getY() + 3.0f });
        g.setColour (rings.front().colour);
        g.fillEllipse (badge);
        return;
    }

    // Range rings, stacked inwards just inside the value track
    for (size_t i = 0; i < rings.size() && i < 3; ++i)
    {
        const auto& ring = rings[i];
        const float from = ring.bipolar ? base - std::abs (ring.amount) : juce::jmin (base, base + ring.amount);
        const float to   = ring.bipolar ? base + std::abs (ring.amount) : juce::jmax (base, base + ring.amount);
        const float r = arcR - lineW * 1.1f - (float) i * 3.4f;

        juce::Path arc;
        arc.addCentredArc (centre.x, centre.y, r, r, 0.0f, angleAt (from), angleAt (juce::jmax (to, from + 0.004f)), true);
        g.setColour (ring.colour.withAlpha (0.9f));
        g.strokePath (arc, { 2.4f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded });
    }

    // Live position of the newest voice
    if (std::abs (live) > 1.0e-4f)
    {
        const auto pt = centre.getPointOnCircumference (arcR, angleAt (base + live));
        auto dot = juce::Rectangle<float> (lineW * 1.5f, lineW * 1.5f).withCentre (pt);
        g.setColour (theme::knobTop);
        g.fillEllipse (dot);
        g.setColour (rings.front().colour);
        g.drawEllipse (dot, 1.6f);
    }
}

void Knob::paintCurveRing (juce::Graphics& g, juce::Point<float> centre, float arcR, float lineW, float a0, float a1, float base)
{
    // Curve ring: centred on the knob's value; swings clockwise for positive curves, counter-clockwise for negative
    constexpr float maxSwing = 0.22f;   // proportion of the knob's travel at curve = +-1
    const float r = arcR - lineW * 1.1f - (float) juce::jmin<size_t> (rings.size(), 3) * 3.4f;
    const float aBase = a0 + base * (a1 - a0);
    const float aEnd  = a0 + (base + curve * maxSwing) * (a1 - a0);
    const auto colour = slider.findColour (juce::Slider::rotarySliderFillColourId);

    if (draggingCurve)
    {
        // Faint guide showing the full curve range while dragging
        juce::Path guide;
        guide.addCentredArc (centre.x, centre.y, r, r, 0.0f, a0 + (base - maxSwing) * (a1 - a0), a0 + (base + maxSwing) * (a1 - a0), true);
        g.setColour (colour.withAlpha (0.18f));
        g.strokePath (guide, { 2.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded });
    }

    if (std::abs (aEnd - aBase) > 0.002f)
    {
        juce::Path arc;
        arc.addCentredArc (centre.x, centre.y, r, r, 0.0f, juce::jmin (aBase, aEnd), juce::jmax (aBase, aEnd), true);
        g.setColour (colour.withAlpha (0.75f));
        g.strokePath (arc, { 2.4f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded });
    }

    // Centre tick (= straight) at the value
    g.setColour (colour.withAlpha (0.9f));
    g.fillEllipse (juce::Rectangle<float> (3.6f, 3.6f).withCentre (centre.getPointOnCircumference (r, aBase)));

    if (draggingCurve)
    {
        const int pct = juce::roundToInt (curve * 100.0f);
        const auto txt = pct == 0 ? juce::String ("Linear") : (pct > 0 ? "+" : "") + juce::String (pct) + " %";
        // Over the value text box while dragging
        const auto box = juce::Rectangle<float> (0.0f, (float) slider.getBottom() - 16.0f, (float) getWidth(), 16.0f);
        g.setColour (theme::panel);
        g.fillRect (box);
        g.setFont (theme::font (11.0f, true));
        g.setColour (colour);
        g.drawText ("Curve " + txt, box, juce::Justification::centred);
    }
}

} // namespace moder
