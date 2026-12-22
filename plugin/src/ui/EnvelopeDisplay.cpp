#include "EnvelopeDisplay.h"
#include "Theme.h"
#include "../Parameters.h"
#include "moder/Envelope.h"

namespace moder
{

namespace
{
    const char* const envKeys[] = { "attack", "hold", "decay", "sustain", "release", "attack_curve", "decay_curve", "release_curve" };

    // Parameters each handle edits (for host gestures)
    const char* const keysFor[8][2] = { { "attack", nullptr }, { "hold", nullptr }, { "decay", "sustain" }, { "sustain", nullptr },
                                        { "release", nullptr }, { "attack_curve", nullptr }, { "decay_curve", nullptr },
                                        { "release_curve", nullptr } };
}

EnvelopeDisplay::EnvelopeDisplay (juce::AudioProcessorValueTreeState& s, int index, juce::Colour a, VoiceSource voices)
    : state (s), envIndex (index), accent (a), voiceSource (std::move (voices))
{
    voicePos.fill (-1.0f);
    startTimerHz (30);
}

void EnvelopeDisplay::timerCallback()
{
    if (! isShowing())
        return;

    std::array<float, 8> now {};
    for (size_t i = 0; i < now.size(); ++i)
        now[i] = getParam (envKeys[i]);

    std::array<float, maxVoices> pos;
    pos.fill (-1.0f);
    if (voiceSource)
        voiceSource (pos);

    bool voicesChanged = false;
    for (size_t v = 0; v < pos.size(); ++v)
    {
        voicesChanged = voicesChanged || ! juce::exactlyEqual (pos[v], voicePos[v]);
        voicePos[v] = pos[v];
    }

    if (now != last || voicesChanged)
    {
        last = now;
        repaint();
    }
}

EnvelopeDisplay::Geo EnvelopeDisplay::geometry() const
{
    auto plot = getLocalBounds().toFloat().reduced (14.0f, 18.0f);
    Geo g {};
    const float a = getParam ("attack"), h = getParam ("hold"), d = getParam ("decay"), r = getParam ("release");
    g.s = getParam ("sustain");
    g.ca = getParam ("attack_curve");
    g.cd = getParam ("decay_curve");
    g.cr = getParam ("release_curve");

    // Square-root time compression keeps short and long times readable
    const float wa = std::sqrt (a), wh = std::sqrt (h), wd = std::sqrt (d), wr = std::sqrt (r);
    const float sustainW = std::sqrt (10000.0f) * 0.35f;
    const float total = juce::jmax (wa + wh + wd + sustainW + wr, std::sqrt (10000.0f) * 1.2f);
    g.k = plot.getWidth() / total;
    g.x0 = plot.getX();
    g.xA = g.x0 + wa * g.k;
    g.xH = g.xA + wh * g.k;
    g.xD = g.xH + wd * g.k;
    g.xS = g.xD + sustainW * g.k;
    g.xR = g.xS + wr * g.k;
    g.top = plot.getY();
    g.bottom = plot.getBottom();
    return g;
}

float EnvelopeDisplay::getParam (const char* key) const
{
    return state.getRawParameterValue (params::envId (envIndex, key))->load();
}

void EnvelopeDisplay::setParam (const char* key, float value)
{
    if (auto* p = state.getParameter (params::envId (envIndex, key)))
        p->setValueNotifyingHost (p->convertTo0to1 (value));
}

juce::Point<float> EnvelopeDisplay::handlePos (int handle, const Geo& g) const
{
    const float h = g.bottom - g.top;
    auto yFor = [&] (float level) { return g.bottom - level * h; };
    auto mid = [&] (float from, float to, float curve) { return from + (to - from) * envCurve (0.5f, curve); };
    switch (handle)
    {
        case 0: return { g.xA, g.top };
        case 1: return { g.xH, g.top };
        case 2: return { g.xD, yFor (g.s) };
        case 3: return { g.xS, yFor (g.s) };
        case 4: return { g.xR, g.bottom };
        case 5: return { (g.x0 + g.xA) * 0.5f, yFor (mid (0.0f, 1.0f, g.ca)) };
        case 6: return { (g.xH + g.xD) * 0.5f, yFor (mid (1.0f, g.s, g.cd)) };
        default: return { (g.xS + g.xR) * 0.5f, yFor (mid (g.s, 0.0f, g.cr)) };
    }
}

int EnvelopeDisplay::handleAt (juce::Point<float> p) const
{
    const auto geo = geometry();
    int best = -1;
    float bestDist = 11.0f;
    for (int i = 0; i < numHandles; ++i)
    {
        const float dist = handlePos (i, geo).getDistanceFrom (p);
        if (dist < bestDist) { bestDist = dist; best = i; }
    }
    return best;
}

void EnvelopeDisplay::mouseMove (const juce::MouseEvent& e)
{
    const int h = handleAt (e.position);
    if (h != hoverHandle)
    {
        hoverHandle = h;
        setMouseCursor (h < 0 ? juce::MouseCursor::NormalCursor
                              : (h >= 5 ? juce::MouseCursor::UpDownResizeCursor : juce::MouseCursor::PointingHandCursor));
        repaint();
    }
}

void EnvelopeDisplay::mouseDown (const juce::MouseEvent& e)
{
    dragHandle = handleAt (e.position);
    if (dragHandle < 0)
        return;

    dragK = geometry().k;
    for (auto* key : keysFor[dragHandle])
        if (key != nullptr)
            if (auto* p = state.getParameter (params::envId (envIndex, key)))
                p->beginChangeGesture();
}

void EnvelopeDisplay::mouseDrag (const juce::MouseEvent& e)
{
    if (dragHandle < 0)
        return;

    const auto geo = geometry();
    const float h = geo.bottom - geo.top;
    const float level = juce::jlimit (0.0f, 1.0f, (geo.bottom - e.position.y) / h);
    auto timeFrom = [&] (float xStart, float xNow)
    {
        const float w = juce::jmax (0.0f, (xNow - xStart) / dragK);
        return w * w;
    };

    switch (dragHandle)
    {
        case 0: setParam ("attack", timeFrom (geo.x0, e.position.x)); break;
        case 1: setParam ("hold", timeFrom (geo.xA, e.position.x)); break;
        case 2: setParam ("decay", timeFrom (geo.xH, e.position.x)); setParam ("sustain", level); break;
        case 3: setParam ("sustain", level); break;
        case 4: setParam ("release", timeFrom (geo.xS, e.position.x)); break;
        default:
        {
            // Midpoint of a stage sits at f = 1 / (1 + exp (-k / 2)); invert for the dragged height
            float from = 0.0f, to = 1.0f;
            const char* key = "attack_curve";
            if (dragHandle == 6) { from = 1.0f; to = geo.s; key = "decay_curve"; }
            if (dragHandle == 7) { from = geo.s; to = 0.0f; key = "release_curve"; }
            if (std::abs (to - from) < 0.02f)
                break;
            const float f = juce::jlimit (0.02f, 0.98f, (level - from) / (to - from));
            setParam (key, juce::jlimit (-1.0f, 1.0f, 2.0f * std::log (f / (1.0f - f)) / 7.0f));
            break;
        }
    }
    repaint();
}

void EnvelopeDisplay::mouseUp (const juce::MouseEvent&)
{
    if (dragHandle >= 0)
        for (auto* key : keysFor[dragHandle])
            if (key != nullptr)
                if (auto* p = state.getParameter (params::envId (envIndex, key)))
                    p->endChangeGesture();
    dragHandle = -1;
}

void EnvelopeDisplay::paint (juce::Graphics& g)
{
    auto area = getLocalBounds().toFloat();

    g.setColour (theme::grid.withAlpha (0.55f));
    g.fillRoundedRectangle (area, 12.0f);

    auto plot = area.reduced (14.0f, 18.0f);

    g.setColour (theme::panelBorder);
    for (int i = 1; i < 4; ++i)
        g.drawHorizontalLine ((int) (plot.getY() + plot.getHeight() * (float) i / 4.0f), plot.getX(), plot.getRight());

    const auto geo = geometry();
    const float x0 = geo.x0, xA = geo.xA, xH = geo.xH, xD = geo.xD, xS = geo.xS, xR = geo.xR;
    const float top = geo.top, bottom = geo.bottom;
    const float s = geo.s, ca = geo.ca, cd = geo.cd, cr = geo.cr;
    auto yFor = [&] (float level) { return bottom - level * plot.getHeight(); };
    const float yS = yFor (s);

    // Level at a curved stage: from -> to over x0..x1
    auto stageLevel = [] (float from, float to, float curve, float t) { return from + (to - from) * envCurve (t, curve); };

    juce::Path line;
    line.startNewSubPath (x0, bottom);
    auto addStage = [&] (float xStart, float xEnd, float from, float to, float curve)
    {
        const int steps = juce::jlimit (1, 64, (int) ((xEnd - xStart) / 2.0f));
        for (int i = 1; i <= steps; ++i)
        {
            const float t = (float) i / (float) steps;
            line.lineTo (xStart + (xEnd - xStart) * t, yFor (stageLevel (from, to, curve, t)));
        }
    };
    addStage (x0, xA, 0.0f, 1.0f, ca);
    line.lineTo (xH, top);
    addStage (xH, xD, 1.0f, s, cd);
    line.lineTo (xS, yS);
    addStage (xS, xR, s, 0.0f, cr);

    juce::Path fill (line);
    fill.lineTo (xR, bottom);
    fill.closeSubPath();

    g.setGradientFill (juce::ColourGradient (accent.withAlpha (0.28f), 0.0f, top,
                                             accent.withAlpha (0.02f), 0.0f, bottom, false));
    g.fillPath (fill);

    g.setColour (accent);
    g.strokePath (line, { 2.6f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded });

    // Nodes (drag) and curve handles (drag up / down)
    for (int i = 0; i < numHandles; ++i)
    {
        const auto pt = handlePos (i, geo);
        const bool active = (i == dragHandle || i == hoverHandle);
        const bool node = i < 5;
        const float size = (node ? 10.0f : 8.0f) + (active ? 3.0f : 0.0f);
        auto r = juce::Rectangle<float> (size, size).withCentre (pt);
        g.setColour (node ? theme::knobTop : juce::Colour (0xff4cd964));
        g.fillEllipse (r);
        g.setColour (node ? accent : juce::Colours::white);
        g.drawEllipse (r, node ? 2.2f : 1.4f);
    }

    // Voices: one dot per recent note at its stage position, always on the drawn line
    // (a note released before reaching sustain is shown on the drawn release curve)
    auto lineLevel = [&] (float p)
    {
        if (p < 1.0f) return stageLevel (0.0f, 1.0f, ca, p);
        if (p < 2.0f) return 1.0f;
        if (p < 3.0f) return stageLevel (1.0f, s, cd, p - 2.0f);
        if (p < 4.0f) return s;
        return stageLevel (s, 0.0f, cr, juce::jmin (1.0f, p - 4.0f));
    };

    std::array<juce::Point<float>, maxVoices> drawn;
    size_t numDrawn = 0;
    for (size_t v = 0; v < voicePos.size(); ++v)
    {
        const float p = voicePos[v];
        if (p < 0.0f)
            continue;

        float x;
        if      (p < 1.0f) x = x0 + (xA - x0) * p;
        else if (p < 2.0f) x = xA + (xH - xA) * (p - 1.0f);
        else if (p < 3.0f) x = xH + (xD - xH) * (p - 2.0f);
        else if (p < 4.0f) x = xD + (xS - xD) * 0.5f;
        else               x = xS + (xR - xS) * juce::jmin (1.0f, p - 4.0f);

        const juce::Point<float> pt (x, yFor (juce::jlimit (0.0f, 1.0f, lineLevel (p))));
        if (std::any_of (drawn.begin(), drawn.begin() + (std::ptrdiff_t) numDrawn,
                         [pt] (juce::Point<float> o) { return o.getDistanceFrom (pt) < 3.0f; }))
            continue;
        drawn[numDrawn++] = pt;

        auto dot = juce::Rectangle<float> (8.0f, 8.0f).withCentre (pt);
        g.setColour (accent);
        g.fillEllipse (dot);
        g.setColour (juce::Colours::white);
        g.drawEllipse (dot, 1.6f);
    }

    // Segment labels
    g.setFont (theme::font (10.5f, true));
    g.setColour (theme::textMuted);
    auto labelRow = area.removeFromBottom (16.0f);
    auto put = [&] (const char* txt, float from, float to)
    {
        if (to - from > 10.0f)
            g.drawText (txt, juce::Rectangle<float> (from, labelRow.getY(), to - from, labelRow.getHeight()),
                        juce::Justification::centred);
    };
    put ("A", x0, xA);
    put ("H", xA, xH);
    put ("D", xH, xD);
    put ("S", xD, xS);
    put ("R", xS, xR);
}

} // namespace moder
