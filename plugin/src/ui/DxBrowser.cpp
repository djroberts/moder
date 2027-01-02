#include "DxBrowser.h"
#include "../PdLibrary.h"
#include "TabBar.h"
#include "Theme.h"

#include <map>
#include <unordered_map>

namespace moder
{

namespace dx = moder::dx7;

namespace
{
    juce::Font monoFont (float h, bool bold = false)
    {
        auto o = juce::FontOptions (juce::Font::getDefaultMonospacedFontName(), juce::jmax (11.0f, h), bold ? juce::Font::bold : juce::Font::plain);
        return juce::Font (o);
    }

    juce::Colour lcdBack()  { return juce::Colour (0xff0f2b2a); }
    juce::Colour lcdText()  { return juce::Colour (0xffb6f7d6); }
    const juce::Colour dxAccent { 0xff19b39a };   // DX7 teal-green (the membrane buttons' colour family)

    int opValue (const dx::VoiceData& v, int op, int offset) { return v[(size_t) (dx::opBase (op) + offset)]; }

    std::array<std::uint8_t, 4> fourOf (const dx::VoiceData& v, int at)
    {
        return { v[(size_t) at], v[(size_t) at + 1], v[(size_t) at + 2], v[(size_t) at + 3] };
    }

    void drawChip (juce::Graphics& g, juce::Rectangle<float> r, const juce::String& text, juce::Colour c, bool filled = false)
    {
        g.setColour (filled ? c : c.withAlpha (0.14f));
        g.fillRoundedRectangle (r, r.getHeight() * 0.5f);
        g.setColour (filled ? juce::Colours::white : c.darker (theme::isDark ? -0.4f : 0.25f));
        g.setFont (theme::font (10.5f, true));
        g.drawText (text, r, juce::Justification::centred);
    }

    float chipWidth (const juce::String& text) { return juce::GlyphArrangement::getStringWidth (theme::font (10.5f, true), text) + 16.0f; }

    void drawStar (juce::Graphics& g, juce::Rectangle<float> r, bool on, juce::Colour c)
    {
        juce::Path star;
        star.addStar (r.getCentre(), 5, r.getWidth() * 0.22f, r.getWidth() * 0.5f, 0.0f);
        if (on)
        {
            g.setColour (c);
            g.fillPath (star);
        }
        else
        {
            g.setColour (theme::textMuted.withAlpha (0.45f));
            g.strokePath (star, juce::PathStrokeType (1.1f, juce::PathStrokeType::curved));
        }
    }

    // Single-line search box that hands the browsing keys to its owner.
    struct SearchBox final : public juce::TextEditor
    {
        std::function<bool (const juce::KeyPress&)> onNavigate;
        bool keyPressed (const juce::KeyPress& k) override
        {
            if (onNavigate != nullptr
                && (k.isKeyCode (juce::KeyPress::upKey) || k.isKeyCode (juce::KeyPress::downKey) || k.isKeyCode (juce::KeyPress::returnKey)
                    || k.isKeyCode (juce::KeyPress::escapeKey) || k.isKeyCode (juce::KeyPress::pageUpKey) || k.isKeyCode (juce::KeyPress::pageDownKey)))
                return onNavigate (k);
            return juce::TextEditor::keyPressed (k);
        }
        juce::String hint;   // shown while empty, focused or not
        void paintOverChildren (juce::Graphics& g) override
        {
            if (getTotalNumChars() == 0 && hint.isNotEmpty())
            {
                g.setColour (theme::textMuted.withAlpha (0.8f));
                g.setFont (theme::font (14.0f));
                g.drawText (hint, getLocalBounds().withTrimmedLeft (36), juce::Justification::centredLeft);
            }
            // magnifier
            auto r = getLocalBounds().toFloat().removeFromLeft ((float) getHeight()).reduced ((float) getHeight() * 0.3f);
            g.setColour (theme::textMuted);
            g.drawEllipse (r.withTrimmedRight (r.getWidth() * 0.3f).withTrimmedBottom (r.getHeight() * 0.3f), 1.5f);
            g.drawLine (r.getX() + r.getWidth() * 0.62f, r.getY() + r.getHeight() * 0.62f, r.getRight(), r.getBottom(), 1.8f);
        }
    };

    void styleSearch (SearchBox& t, const juce::String& placeholder)
    {
        t.setFont (theme::font (14.0f));
        t.setIndents ((int) 34, 0);
        t.setJustification (juce::Justification::centredLeft);
        t.hint = placeholder;
        t.setColour (juce::TextEditor::backgroundColourId, theme::well);
        t.setColour (juce::TextEditor::outlineColourId, theme::panelBorder);
        t.setColour (juce::TextEditor::focusedOutlineColourId, dxAccent);
        t.setColour (juce::TextEditor::textColourId, theme::textStrong);
        t.setSelectAllWhenFocused (true);
    }
}

//==============================================================================
void OverlayContent::close()
{
    if (auto* host = findParentComponentOfClass<OverlayHost>())
        host->closeOverlay();
}

Overlay::Overlay (std::unique_ptr<OverlayContent> c, int w, int h)
    : body (std::move (c)), preferredW (w), preferredH (h)
{
    addAndMakeVisible (*body);
    setWantsKeyboardFocus (true);
}

juce::Rectangle<int> Overlay::card() const
{
    const int w = juce::jmin (preferredW, getWidth() - 48), h = juce::jmin (preferredH, getHeight() - 48);
    return getLocalBounds().withSizeKeepingCentre (w, h);
}

void Overlay::paint (juce::Graphics& g)
{
    g.fillAll ((theme::isDark ? juce::Colours::black : theme::shadow).withAlpha (theme::isDark ? 0.55f : 0.32f));
    const auto c = card().toFloat();
    juce::Path p;
    p.addRoundedRectangle (c, 18.0f);
    juce::DropShadow (juce::Colours::black.withAlpha (0.35f), 40, { 0, 12 }).drawForPath (g, p);
    g.setColour (theme::panel);
    g.fillPath (p);
    g.setColour (theme::panelBorder);
    g.strokePath (p, juce::PathStrokeType (1.0f));
}

void Overlay::resized()
{
    body->setBounds (card());
}

void Overlay::mouseDown (const juce::MouseEvent& e)
{
    if (! card().contains (e.getPosition()))
        body->dismiss();
}

bool Overlay::keyPressed (const juce::KeyPress& k)
{
    if (k.isKeyCode (juce::KeyPress::escapeKey))
    {
        body->dismiss();
        return true;
    }
    return false;
}

//==============================================================================
PillButton::PillButton (const juce::String& text, juce::Colour c, bool p)
    : juce::Button (text), accent (c), primary (p)
{
    setMouseCursor (juce::MouseCursor::PointingHandCursor);
}

void PillButton::paintButton (juce::Graphics& g, bool highlighted, bool down)
{
    auto r = getLocalBounds().toFloat().reduced (1.0f);
    const float rad = r.getHeight() * 0.5f;
    const float alpha = isEnabled() ? 1.0f : theme::disabledAlpha;
    if (primary)
    {
        juce::Path p;
        p.addRoundedRectangle (r, rad);
        if (isEnabled())
            juce::DropShadow (accent.withAlpha (0.35f), 8, { 0, 2 }).drawForPath (g, p);
        g.setColour (accent.brighter (highlighted ? 0.12f : 0.0f).darker (down ? 0.15f : 0.0f).withMultipliedAlpha (alpha));
        g.fillPath (p);
        g.setColour (juce::Colours::white.withAlpha (alpha));
    }
    else
    {
        g.setColour ((highlighted ? accent.withAlpha (0.10f) : theme::panel).withMultipliedAlpha (alpha));
        g.fillRoundedRectangle (r, rad);
        g.setColour ((highlighted ? accent.withAlpha (0.7f) : theme::panelBorder.darker (0.08f)).withMultipliedAlpha (alpha));
        g.drawRoundedRectangle (r, rad, 1.2f);
        g.setColour (theme::textStrong.withMultipliedAlpha (alpha));
    }
    g.setFont (theme::font (12.5f, true));
    g.drawText (getButtonText(), r, juce::Justification::centred);
}

IconButton::IconButton (Icon i, const juce::String& tip) : juce::Button (tip), icon (i)
{
    setTooltip (tip);
    setMouseCursor (juce::MouseCursor::PointingHandCursor);
}

void IconButton::paintButton (juce::Graphics& g, bool highlighted, bool down)
{
    auto r = getLocalBounds().toFloat().reduced (1.0f);
    const auto s = juce::jmin (r.getWidth(), r.getHeight());
    r = r.withSizeKeepingCentre (s, s);
    g.setColour (highlighted ? theme::textStrong.withAlpha (down ? 0.14f : 0.08f) : juce::Colours::transparentBlack);
    g.fillEllipse (r);
    g.setColour (highlighted ? theme::textStrong : theme::textMuted);
    const auto c = r.getCentre();
    if (icon == Icon::Close)
    {
        const float d = s * 0.18f;
        g.drawLine (c.x - d, c.y - d, c.x + d, c.y + d, 1.8f);
        g.drawLine (c.x - d, c.y + d, c.x + d, c.y - d, 1.8f);
        return;
    }
    if (icon == Icon::Routing)
    {
        // three nodes: two sources joining into one output
        const float d = s * 0.2f, rr = s * 0.07f;
        const juce::Point<float> a (c.x - d, c.y - d), b (c.x - d, c.y + d), o (c.x + d, c.y);
        juce::Path wires;
        wires.startNewSubPath (a);
        wires.cubicTo (c.x, a.y, c.x, o.y, o.x, o.y);
        wires.startNewSubPath (b);
        wires.cubicTo (c.x, b.y, c.x, o.y, o.x, o.y);
        g.strokePath (wires, juce::PathStrokeType (1.5f));
        for (auto p : { a, b, o })
            g.fillEllipse (p.x - rr, p.y - rr, 2.0f * rr, 2.0f * rr);
        return;
    }
    // gear: a toothed ring with a hole
    juce::Path gear;
    const float outer = s * 0.36f, inner = s * 0.27f;
    constexpr int teeth = 8;
    for (int i = 0; i < teeth * 4; ++i)
    {
        const float a = juce::MathConstants<float>::twoPi * ((float) i - 0.5f) / (float) (teeth * 4);
        const float rr = (i % 4 < 2) ? outer : inner;
        const juce::Point<float> pt (c.x + rr * std::sin (a), c.y - rr * std::cos (a));
        i == 0 ? gear.startNewSubPath (pt) : gear.lineTo (pt);
    }
    gear.closeSubPath();
    gear.addEllipse (c.x - s * 0.11f, c.y - s * 0.11f, s * 0.22f, s * 0.22f);
    gear.setUsingNonZeroWinding (false);
    g.fillPath (gear);
}

//==============================================================================
namespace dxui
{
    namespace
    {
        // Grid positions of the six operators (x in columns, y in rows from the bottom).
        std::array<juce::Point<float>, 6> layoutAlgorithm (int algorithm)
        {
            const auto& a = moder::fmAlgorithm (algorithm);
            std::array<int, 6> depth {};
            std::array<std::vector<int>, 6> targets;
            for (int j = 0; j < 6; ++j)
                for (int i = 0; i < 6; ++i)
                    if (((a.mods[(size_t) i] >> j) & 1u) != 0)
                        targets[(size_t) j].push_back (i);
            int maxDepth = 0;
            for (int j = 0; j < 6; ++j)   // targets are always lower numbered
            {
                int d = 0;
                for (int t : targets[(size_t) j])
                    d = juce::jmax (d, depth[(size_t) t] + 1);
                depth[(size_t) j] = targets[(size_t) j].empty() ? 0 : d;
                maxDepth = juce::jmax (maxDepth, depth[(size_t) j]);
            }
            std::array<juce::Point<float>, 6> pos {};
            float x = 0.0f;
            for (int j = 0; j < 6; ++j)
                if (depth[(size_t) j] == 0)
                    pos[(size_t) j] = { x++, 0.0f };
            for (int d = 1; d <= maxDepth; ++d)
            {
                std::vector<std::pair<float, int>> row;
                for (int j = 0; j < 6; ++j)
                    if (depth[(size_t) j] == d)
                    {
                        float sum = 0.0f;
                        for (int t : targets[(size_t) j])
                            sum += pos[(size_t) t].x;
                        row.push_back ({ sum / (float) targets[(size_t) j].size(), j });
                    }
                std::stable_sort (row.begin(), row.end(), [] (const auto& l, const auto& r) { return l.first < r.first; });
                std::vector<float> xs;
                float wanted = 0.0f;
                for (size_t i = 0; i < row.size(); ++i)
                {
                    xs.push_back (i == 0 ? row[i].first : juce::jmax (row[i].first, xs.back() + 1.0f));
                    wanted += row[i].first;
                }
                float mean = 0.0f;
                for (float v : xs)
                    mean += v;
                const float shift = (wanted - mean) / (float) juce::jmax ((size_t) 1, row.size());
                for (size_t i = 0; i < row.size(); ++i)
                    pos[(size_t) row[i].second] = { xs[i] + shift, (float) d };
            }
            return pos;
        }
    }

    void drawAlgorithm (juce::Graphics& g, juce::Rectangle<float> area, int algorithm, bool feedback,
                        const std::array<float, 6>& level, juce::Colour accent, int highlight)
    {
        const auto& a = moder::fmAlgorithm (algorithm);
        const auto grid = layoutAlgorithm (algorithm);
        float minX = 1e9f, maxX = -1e9f, maxY = 0.0f;
        for (const auto& p : grid)
        {
            minX = juce::jmin (minX, p.x);
            maxX = juce::jmax (maxX, p.x);
            maxY = juce::jmax (maxY, p.y);
        }
        const float cols = maxX - minX + 1.0f, rows = maxY + 1.0f;
        auto inner = area.reduced (10.0f, 8.0f);
        inner.removeFromBottom (10.0f);   // the output bus
        const float cell = juce::jmin (inner.getWidth() / (cols + 0.6f), inner.getHeight() / rows, 46.0f);
        const float box = cell * 0.62f;
        const float originX = inner.getCentreX() - (cols - 1.0f) * cell * 0.5f;
        const float originY = inner.getCentreY() + (rows - 1.0f) * cell * 0.5f;
        auto centre = [&] (int op) { return juce::Point<float> (originX + (grid[(size_t) op].x - minX) * cell, originY - grid[(size_t) op].y * cell); };
        auto boxOf = [&] (int op) { return juce::Rectangle<float> (box, box).withCentre (centre (op)); };

        // connections
        const auto lineColour = theme::textMuted.withAlpha (0.7f);
        g.setColour (lineColour);
        for (int to = 0; to < 6; ++to)
            for (int from = 0; from < 6; ++from)
                if (((a.mods[(size_t) to] >> from) & 1u) != 0)
                {
                    const auto s = boxOf (from), t = boxOf (to);
                    juce::Path p;
                    p.startNewSubPath (s.getCentreX(), s.getBottom());
                    const float midY = (s.getBottom() + t.getY()) * 0.5f;
                    p.lineTo (s.getCentreX(), midY);
                    p.lineTo (t.getCentreX(), midY);
                    p.lineTo (t.getCentreX(), t.getY());
                    g.strokePath (p, juce::PathStrokeType (1.4f, juce::PathStrokeType::mitered, juce::PathStrokeType::rounded));
                }
        // output bus
        float busL = 1e9f, busR = -1e9f, busY = 0.0f;
        for (int op = 0; op < 6; ++op)
            if (((a.carriers >> op) & 1u) != 0)
            {
                const auto b = boxOf (op);
                busL = juce::jmin (busL, b.getCentreX());
                busR = juce::jmax (busR, b.getCentreX());
                busY = b.getBottom() + cell * 0.22f;
                g.drawLine (b.getCentreX(), b.getBottom(), b.getCentreX(), busY, 1.4f);
            }
        g.setColour (accent.withAlpha (0.8f));
        g.drawLine (busL - 4.0f, busY, busR + 4.0f, busY, 2.2f);

        // feedback loop: out of fbFrom's top right, back into fbTo's top
        if (feedback)
        {
            const auto s = boxOf (a.fbFrom), t = boxOf (a.fbTo);
            const float right = juce::jmax (s.getRight(), t.getRight()) + box * 0.45f;
            const float top = t.getY() - box * 0.45f;
            juce::Path p;
            p.startNewSubPath (s.getCentreX(), s.getY());
            if (a.fbFrom == a.fbTo)
            {
                p.lineTo (s.getCentreX(), top);
                p.lineTo (right, top);
                p.lineTo (right, s.getCentreY());
                p.lineTo (s.getRight(), s.getCentreY());
            }
            else
            {   // from a lower operator up to the top of the stack
                p.startNewSubPath (s.getRight(), s.getCentreY());
                p.lineTo (right, s.getCentreY());
                p.lineTo (right, top);
                p.lineTo (t.getCentreX(), top);
                p.lineTo (t.getCentreX(), t.getY());
            }
            g.setColour (theme::env.withAlpha (0.85f));
            g.strokePath (p, juce::PathStrokeType (1.4f, juce::PathStrokeType::mitered, juce::PathStrokeType::rounded));
        }

        // operators
        for (int op = 0; op < 6; ++op)
        {
            const auto b = boxOf (op);
            const bool carrier = ((a.carriers >> op) & 1u) != 0;
            const float lv = juce::jlimit (0.0f, 1.0f, level[(size_t) op]);
            const float alpha = 0.35f + 0.65f * lv;
            if (carrier)
            {
                g.setColour (accent.withMultipliedAlpha (alpha));
                g.fillRoundedRectangle (b, 4.0f);
                g.setColour (juce::Colours::white);
            }
            else
            {
                g.setColour (theme::panel);
                g.fillRoundedRectangle (b, 4.0f);
                g.setColour (accent.withMultipliedAlpha (alpha));
                g.drawRoundedRectangle (b, 4.0f, 1.6f);
                g.setColour (theme::textStrong.withMultipliedAlpha (alpha));
            }
            g.setFont (theme::font (juce::jlimit (11.0f, 15.0f, box * 0.5f), true));
            g.drawText (juce::String (op + 1), b, juce::Justification::centred);
            if (op == highlight)
            {
                g.setColour (theme::textStrong);
                g.drawRoundedRectangle (b.expanded (3.0f), 6.0f, 1.4f);
            }
        }
    }

    juce::Path envelopePath (juce::Rectangle<float> r, const std::array<std::uint8_t, 4>& rates,
                             const std::array<std::uint8_t, 4>& levels, std::array<juce::Point<float>, 5>* points)
    {
        auto timeOf = [] (int rate) { const float t = 1.0f - (float) juce::jlimit (0, 99, rate) / 99.0f; return 0.2f + 1.4f * t * t; };
        auto yOf = [&r] (int level) { return r.getBottom() - r.getHeight() * (float) dx::scaleOutLevel (level) / 127.0f; };
        const float hold = 0.55f;
        const float total = timeOf (rates[0]) + timeOf (rates[1]) + timeOf (rates[2]) + hold + timeOf (rates[3]);
        const float scale = r.getWidth() / total;
        std::array<juce::Point<float>, 5> pt;
        float x = r.getX();
        pt[0] = { x, yOf (levels[3]) };
        for (int i = 0; i < 3; ++i)
        {
            x += timeOf (rates[(size_t) i]) * scale;
            pt[(size_t) i + 1] = { x, yOf (levels[(size_t) i]) };
        }
        const float holdEnd = x + hold * scale;
        pt[4] = { r.getRight(), yOf (levels[3]) };
        juce::Path p;
        p.startNewSubPath (pt[0]);
        p.lineTo (pt[1]);
        p.lineTo (pt[2]);
        p.lineTo (pt[3]);
        p.lineTo (holdEnd, pt[3].y);
        p.lineTo (pt[4]);
        if (points != nullptr)
            *points = pt;
        return p;
    }

    juce::String frequencyText (const dx::VoiceData& v, int op)
    {
        const int coarse = opValue (v, op, dx::OpCoarse), fine = opValue (v, op, dx::OpFine);
        if (opValue (v, op, dx::OpMode) != 0)
        {
            const double hz = dx::fixedHz (coarse, fine);
            return hz >= 1000.0 ? juce::String (hz / 1000.0, 2) + " kHz" : juce::String (hz, hz < 10.0 ? 3 : hz < 100.0 ? 2 : 1) + " Hz";
        }
        return juce::String (dx::ratio (coarse, fine), 2);
    }
}

//==============================================================================
// Settings
namespace
{
class SettingsPanel final : public OverlayContent, private juce::ChangeListener, private juce::Timer
{
public:
    SettingsPanel()
    {
        lib->addChangeListener (this);
        addAndMakeVisible (closeButton);
        closeButton.onClick = [this] { dismiss(); };
        addAndMakeVisible (choose);
        choose.onClick = [this] { chooseFolder(); };
        addAndMakeVisible (rescan);
        rescan.onClick = [this] { lib->rescanAll(); };
        addAndMakeVisible (fit);
        fit.setToggleState (lib->fitAmpEnvelope(), juce::dontSendNotification);
        fit.onClick = [this] { lib->setFitAmpEnvelope (fit.getToggleState()); };
        fit.setColour (juce::ToggleButton::tickColourId, dxAccent);
        addAndMakeVisible (audition);
        audition.setToggleState (lib->auditionOnSelect(), juce::dontSendNotification);
        audition.onClick = [this] { lib->setAuditionOnSelect (audition.getToggleState()); };
        audition.setColour (juce::ToggleButton::tickColourId, dxAccent);
        addAndMakeVisible (chooseSamples);
        chooseSamples.onClick = [this] { chooseSampleFolder(); };
        addAndMakeVisible (clearSamples);
        clearSamples.onClick = [this] { lib->setSampleFolder ({}); };
        clearSamples.setEnabled (lib->sampleFolder() != juce::File {});
        pdLib->addChangeListener (this);
        addAndMakeVisible (choosePd);
        choosePd.onClick = [this] { choosePdFolder(); };
        addAndMakeVisible (rescanPd);
        rescanPd.onClick = [this] { pdLib->rescan(); };
        updateCounts();
        startTimerHz (10);
    }
    ~SettingsPanel() override
    {
        lib->removeChangeListener (this);
        pdLib->removeChangeListener (this);
    }

    void paint (juce::Graphics& g) override
    {
        auto b = getLocalBounds().reduced (28, 22);
        auto title = b.removeFromTop (34);
        g.setColour (theme::textStrong);
        g.setFont (theme::font (20.0f, true));
        g.drawText ("Settings", title, juce::Justification::centredLeft);
        b.removeFromTop (14);

        // DX7 library section
        auto section = sectionArea.toFloat();
        g.setColour (theme::well);
        g.fillRoundedRectangle (section, 12.0f);
        g.setColour (theme::panelBorder);
        g.drawRoundedRectangle (section, 12.0f, 1.0f);
        auto s = sectionArea.reduced (18, 14);
        auto head = s.removeFromTop (22);
        drawChip (g, head.removeFromLeft (44).toFloat().withSizeKeepingCentre (40.0f, 18.0f), "FM", dxAccent, true);
        head.removeFromLeft (8);
        g.setColour (theme::textStrong);
        g.setFont (theme::font (14.0f, true));
        g.drawText ("FM library", head, juce::Justification::centredLeft);
        s.removeFromTop (4);
        g.setColour (theme::textMuted);
        g.setFont (theme::font (12.0f));
        g.drawFittedText ("Pick a folder of FM patches (6-op .syx / .dx7 banks, 4-op .opm / .tfi / .vgi). Every file in it and its sub-folders is indexed and cached, "
                          "so any FM slot can browse, search and load its voices.",
                          s.removeFromTop (34), juce::Justification::topLeft, 2, 1.0f);

        // folder field
        const auto field = folderArea.toFloat();
        g.setColour (theme::panel);
        g.fillRoundedRectangle (field, field.getHeight() * 0.5f);
        g.setColour (theme::panelBorder.darker (0.05f));
        g.drawRoundedRectangle (field, field.getHeight() * 0.5f, 1.0f);
        const auto dir = lib->folder();
        g.setColour (dir.getFullPathName().isEmpty() ? theme::textMuted : theme::textStrong);
        g.setFont (theme::font (12.5f, dir.getFullPathName().isNotEmpty()));
        g.drawFittedText (dir.getFullPathName().isEmpty() ? juce::String ("No folder chosen") : dir.getFullPathName(),
                          folderArea.reduced (16, 0), juce::Justification::centredLeft, 1, 0.7f);

        // status + progress
        auto st = statusArea;
        g.setColour (lib->hasFolder() || dir.getFullPathName().isEmpty() ? theme::textMuted : juce::Colour (0xffe5484d));
        g.setFont (theme::font (12.0f));
        g.drawText (lib->status(), st.removeFromTop (18), juce::Justification::centredLeft);
        if (lib->isScanning())
        {
            auto bar = st.removeFromTop (8).withTrimmedTop (2).toFloat();
            g.setColour (theme::track);
            g.fillRoundedRectangle (bar, 3.0f);
            g.setColour (dxAccent);
            g.fillRoundedRectangle (bar.withWidth (bar.getWidth() * juce::jlimit (0.02f, 1.0f, lib->progress())), 3.0f);
        }

        // category chips
        float x = (float) chipsArea.getX(), y = (float) chipsArea.getY();
        for (int c = 0; c < DxLibrary::kNumCategories; ++c)
        {
            if (counts[(size_t) c] == 0)
                continue;
            const auto text = DxLibrary::categoryName (c) + "  " + juce::String (counts[(size_t) c]);
            const float w = chipWidth (text);
            if (x + w > (float) chipsArea.getRight())
            {
                x = (float) chipsArea.getX();
                y += 24.0f;
            }
            if (y + 20.0f > (float) chipsArea.getBottom())
                break;
            drawChip (g, { x, y, w, 20.0f }, text, DxLibrary::categoryColour (c));
            x += w + 6.0f;
        }

        // option hints
        g.setColour (theme::textMuted);
        g.setFont (theme::font (11.5f));
        g.drawFittedText ("Opens the oscillator's amp envelope (instant attack, full sustain, the voice's own release) so the voice's "
                          "own envelopes shape the sound. Changes that envelope for every oscillator using it.",
                          fitHint, juce::Justification::topLeft, 2, 1.0f);
        g.drawFittedText ("Each voice you select in the browser plays right away; Cancel puts the slot back.",
                          auditionHint, juce::Justification::topLeft, 1, 1.0f);

        // sample folder section
        auto samplesSection = samplesArea.toFloat();
        g.setColour (theme::well);
        g.fillRoundedRectangle (samplesSection, 12.0f);
        g.setColour (theme::panelBorder);
        g.drawRoundedRectangle (samplesSection, 12.0f, 1.0f);
        auto ss = samplesArea.reduced (18, 14);
        auto sh = ss.removeFromTop (22);
        drawChip (g, sh.removeFromLeft (44).toFloat().withSizeKeepingCentre (40.0f, 18.0f), "WAV", sampleAccent, true);
        sh.removeFromLeft (8);
        g.setColour (theme::textStrong);
        g.setFont (theme::font (14.0f, true));
        g.drawText ("Sample folder", sh, juce::Justification::centredLeft);
        ss.removeFromTop (4);
        g.setColour (theme::textMuted);
        g.setFont (theme::font (12.0f));
        g.drawFittedText ("An extra folder of samples (.wav / .aif / .flac / .ogg, and .sfz) listed in the Granular and Spectral load menus, "
                          "next to the built-in samples. Sub-folders become sub-menus.",
                          ss.removeFromTop (34), juce::Justification::topLeft, 2, 1.0f);
        const auto sField = sampleFolderArea.toFloat();
        g.setColour (theme::panel);
        g.fillRoundedRectangle (sField, sField.getHeight() * 0.5f);
        g.setColour (theme::panelBorder.darker (0.05f));
        g.drawRoundedRectangle (sField, sField.getHeight() * 0.5f, 1.0f);
        const auto sDir = lib->sampleFolder();
        const bool none = sDir == juce::File {};
        g.setColour (none ? theme::textMuted : sDir.isDirectory() ? theme::textStrong : juce::Colour (0xffe5484d));
        g.setFont (theme::font (12.5f, ! none));
        g.drawFittedText (none ? juce::String ("No folder chosen") : sDir.isDirectory() ? sDir.getFullPathName() : sDir.getFullPathName() + "  (not found)",
                          sampleFolderArea.reduced (16, 0), juce::Justification::centredLeft, 1, 0.7f);

        // phase distortion library section
        g.setColour (theme::well);
        g.fillRoundedRectangle (pdArea.toFloat(), 12.0f);
        g.setColour (theme::panelBorder);
        g.drawRoundedRectangle (pdArea.toFloat(), 12.0f, 1.0f);
        auto ps = pdArea.reduced (18, 14);
        auto ph = ps.removeFromTop (22);
        drawChip (g, ph.removeFromLeft (44).toFloat().withSizeKeepingCentre (40.0f, 18.0f), "PD", pdAccent, true);
        ph.removeFromLeft (8);
        g.setColour (theme::textStrong);
        g.setFont (theme::font (14.0f, true));
        g.drawText ("Phase distortion library", ph, juce::Justification::centredLeft);
        ps.removeFromTop (4);
        g.setColour (theme::textMuted);
        g.setFont (theme::font (12.0f));
        g.drawFittedText ("A folder of phase distortion sysex files (.syx: single tone dumps and banks). Every file in it and its sub-folders "
                          "is indexed, so a Phase Dist slot's LOAD can browse, search and load its voices.",
                          ps.removeFromTop (34), juce::Justification::topLeft, 2, 1.0f);
        const auto pField = pdFolderArea.toFloat();
        g.setColour (theme::panel);
        g.fillRoundedRectangle (pField, pField.getHeight() * 0.5f);
        g.setColour (theme::panelBorder.darker (0.05f));
        g.drawRoundedRectangle (pField, pField.getHeight() * 0.5f, 1.0f);
        const auto pDir = pdLib->folder();
        const bool noPd = pDir == juce::File {};
        g.setColour (noPd ? theme::textMuted : pDir.isDirectory() ? theme::textStrong : juce::Colour (0xffe5484d));
        g.setFont (theme::font (12.5f, ! noPd));
        g.drawFittedText (noPd ? juce::String ("No folder chosen") : pDir.getFullPathName(), pdFolderArea.reduced (16, 0),
                          juce::Justification::centredLeft, 1, 0.7f);
        g.setColour (pdLib->hasFolder() || noPd ? theme::textMuted : juce::Colour (0xffe5484d));
        g.setFont (theme::font (12.0f));
        g.drawText (pdLib->status(), pdStatusArea, juce::Justification::centredLeft);
    }

    void resized() override
    {
        auto b = getLocalBounds().reduced (28, 22);
        auto title = b.removeFromTop (34);
        closeButton.setBounds (title.removeFromRight (34));
        b.removeFromTop (14);
        sectionArea = b.removeFromTop (330);
        auto s = sectionArea.reduced (18, 14);
        s.removeFromTop (22 + 4 + 34 + 8);
        auto row = s.removeFromTop (34);
        rescan.setBounds (row.removeFromRight (96));
        row.removeFromRight (8);
        choose.setBounds (row.removeFromRight (120));
        row.removeFromRight (10);
        folderArea = row;
        s.removeFromTop (10);
        statusArea = s.removeFromTop (28);
        s.removeFromTop (4);
        chipsArea = s.removeFromTop (48);
        s.removeFromTop (10);
        fit.setBounds (s.removeFromTop (24));
        fitHint = s.removeFromTop (32).withTrimmedLeft (28);
        s.removeFromTop (4);
        audition.setBounds (s.removeFromTop (24));
        auditionHint = s.removeFromTop (18).withTrimmedLeft (28);

        b.removeFromTop (14);
        samplesArea = b.removeFromTop (118);
        auto ss = samplesArea.reduced (18, 14);
        ss.removeFromTop (22 + 4 + 34 + 4);
        auto sRow = ss.removeFromTop (34);
        clearSamples.setBounds (sRow.removeFromRight (96));
        sRow.removeFromRight (8);
        chooseSamples.setBounds (sRow.removeFromRight (120));
        sRow.removeFromRight (10);
        sampleFolderArea = sRow;

        b.removeFromTop (14);
        pdArea = b.removeFromTop (140);
        auto ps = pdArea.reduced (18, 14);
        ps.removeFromTop (22 + 4 + 34 + 4);
        auto pRow = ps.removeFromTop (34);
        rescanPd.setBounds (pRow.removeFromRight (96));
        pRow.removeFromRight (8);
        choosePd.setBounds (pRow.removeFromRight (120));
        pRow.removeFromRight (10);
        pdFolderArea = pRow;
        pdStatusArea = ps.removeFromTop (20);
    }

private:
    void changeListenerCallback (juce::ChangeBroadcaster*) override
    {
        updateCounts();
        clearSamples.setEnabled (lib->sampleFolder() != juce::File {});
        repaint();
    }
    void chooseSampleFolder()
    {
        const auto current = lib->sampleFolder();
        chooser = std::make_unique<juce::FileChooser> ("Choose a folder of samples", current.isDirectory() ? current
                                                                                                          : juce::File::getSpecialLocation (juce::File::userMusicDirectory));
        juce::Component::SafePointer<SettingsPanel> safe (this);
        chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories, [safe] (const juce::FileChooser& fc)
        {
            if (safe == nullptr)
                return;
            if (const auto f = fc.getResult(); f.isDirectory())
                safe->lib->setSampleFolder (f);
        });
    }
    void timerCallback() override
    {
        if (lib->isScanning())
            repaint (statusArea);
        if (pdLib->isScanning())
            repaint (pdStatusArea);
    }
    void choosePdFolder()
    {
        const auto current = pdLib->folder();
        chooser = std::make_unique<juce::FileChooser> ("Choose your phase distortion library folder",
                                                       current.isDirectory() ? current : juce::File::getSpecialLocation (juce::File::userDocumentsDirectory));
        juce::Component::SafePointer<SettingsPanel> safe (this);
        chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories, [safe] (const juce::FileChooser& fc)
        {
            if (safe == nullptr)
                return;
            if (const auto f = fc.getResult(); f.isDirectory())
                safe->pdLib->setFolder (f);
            safe->repaint();
        });
    }
    void updateCounts()
    {
        counts.fill (0);
        for (const auto& v : *lib->voices())
            ++counts[(size_t) v.category];
    }
    void chooseFolder()
    {
        chooser = std::make_unique<juce::FileChooser> ("Choose your FM library folder", lib->hasFolder() ? lib->folder()
                                                                                                         : juce::File::getSpecialLocation (juce::File::userDocumentsDirectory));
        juce::Component::SafePointer<SettingsPanel> safe (this);
        chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories, [safe] (const juce::FileChooser& fc)
        {
            if (safe == nullptr)
                return;
            const auto f = fc.getResult();
            if (f.isDirectory())
                safe->lib->setFolder (f);
            safe->repaint();
        });
    }

    juce::SharedResourcePointer<DxLibrary> lib;
    IconButton closeButton { IconButton::Icon::Close, "Close" };
    PillButton choose { "Choose...", dxAccent, true }, rescan { "Rescan", dxAccent, false };
    const juce::Colour sampleAccent { 0xff2bb5a0 };
    PillButton chooseSamples { "Choose...", sampleAccent, true }, clearSamples { "Clear", sampleAccent, false };
    juce::SharedResourcePointer<PdLibrary> pdLib;
    const juce::Colour pdAccent { 0xffd9752b };
    PillButton choosePd { "Choose...", pdAccent, true }, rescanPd { "Rescan", pdAccent, false };
    juce::Rectangle<int> pdArea, pdFolderArea, pdStatusArea;
    juce::ToggleButton fit { "Fit the amp envelope when loading a voice" }, audition { "Audition voices as you browse" };
    std::unique_ptr<juce::FileChooser> chooser;
    std::array<int, DxLibrary::kNumCategories> counts {};
    juce::Rectangle<int> sectionArea, folderArea, statusArea, chipsArea, fitHint, auditionHint, samplesArea, sampleFolderArea;
};

//==============================================================================
// The DX7 voice browser
class DxBrowserPanel final : public OverlayContent, private juce::ChangeListener, private juce::Timer
{
public:
    DxBrowserPanel (ModerProcessor& p, int slotKey)
        : processor (p), slot (slotKey), snapshot (p.captureFm (slotKey))
    {
        lib->addChangeListener (this);
        addAndMakeVisible (closeButton);
        closeButton.onClick = [this] { dismiss(); };
        addAndMakeVisible (settingsButton);
        settingsButton.onClick = [this]
        {
            auto* host = dynamic_cast<juce::Component*> (findParentComponentOfClass<OverlayHost>());
            dismiss();
            if (host != nullptr)
                showSettings (*host);
        };
        addAndMakeVisible (search);
        styleSearch (search, "Search name, bank or category");
        search.onTextChange = [this] { refilter (true); search.repaint(); };
        search.onNavigate = [this] (const juce::KeyPress& k) { return navigate (k); };

        sidebar.setModel (&sideModel);
        voices.setModel (&voiceModel);
        for (auto* lb : { &sidebar, &voices })
        {
            lb->setColour (juce::ListBox::backgroundColourId, juce::Colours::transparentBlack);
            lb->setColour (juce::ListBox::outlineColourId, juce::Colours::transparentBlack);
            lb->getViewport()->setScrollBarThickness (8);
            addAndMakeVisible (*lb);
        }
        sidebar.setRowHeight (26);
        voices.setRowHeight (30);
        voices.setWantsKeyboardFocus (false);
        sidebar.setWantsKeyboardFocus (false);

        addAndMakeVisible (sortTabs);
        sortTabs.onChange = [this] (int) { refilter (true); };
        sortTabs.setTooltip ("Order: as the banks store them, or alphabetical");
        addAndMakeVisible (audition);
        audition.setToggleState (lib->auditionOnSelect(), juce::dontSendNotification);
        audition.setColour (juce::ToggleButton::tickColourId, dxAccent);
        audition.onClick = [this] { lib->setAuditionOnSelect (audition.getToggleState()); if (audition.getToggleState()) auditionSelected(); };
        addAndMakeVisible (fit);
        fit.setToggleState (lib->fitAmpEnvelope(), juce::dontSendNotification);
        fit.setColour (juce::ToggleButton::tickColourId, dxAccent);
        fit.setTooltip ("Open the oscillator's amp envelope (instant attack, full sustain, the voice's release) so it doesn't cut the voice's envelopes short");
        fit.onClick = [this] { lib->setFitAmpEnvelope (fit.getToggleState()); auditioned = 0; auditionSelected(); };
        addAndMakeVisible (cancel);
        cancel.onClick = [this] { dismiss(); };
        addAndMakeVisible (load);
        load.onClick = [this] { commit(); };
        addAndMakeVisible (favourite);
        favourite.onClick = [this] { toggleFavourite (selectedHash); };
        addAndMakeVisible (random);
        random.onClick = [this] { pickRandom(); };
        random.setTooltip ("A random voice from the list");
        addAndMakeVisible (typeButton);
        typeButton.setTooltip ("Only voices from one kind of file (6-op banks, 4-op patches, ...)");
        typeButton.onClick = [this] { showTypeMenu(); };

        rebuild();
        // Start on the slot's current voice, when it came from the library (without reloading it)
        for (size_t i = 0; i < shown.size(); ++i)
            if (sourceOf ((*all)[(size_t) shown[i]]) == snapshot.source && snapshot.voice[params::FmvDx] > 0.5f)
            {
                const juce::ScopedValueSetter<bool> quiet (suppressAudition, true);
                voices.selectRow ((int) i);
                voices.scrollToEnsureRowIsOnscreen ((int) i);
                break;
            }
        load.setEnabled (selectedVoice() != nullptr);
        favourite.setVisible (selectedVoice() != nullptr);
        startTimerHz (8);
    }

    ~DxBrowserPanel() override
    {
        lib->removeChangeListener (this);
        sidebar.setModel (nullptr);
        voices.setModel (nullptr);
    }

    void opened() override { search.grabKeyboardFocus(); }

    void dismissed() override
    {
        if (auditioned != 0)
            processor.restoreFm (slot, snapshot);
    }

    void paint (juce::Graphics& g) override
    {
        // header
        auto h = headerArea;
        auto badge = h.removeFromLeft (52).toFloat().withSizeKeepingCentre (46.0f, 22.0f);
        drawChip (g, badge, "FM", dxAccent, true);
        h.removeFromLeft (10);
        g.setColour (theme::textStrong);
        g.setFont (theme::font (19.0f, true));
        g.drawText ("Voices", h.removeFromLeft (80), juce::Justification::centredLeft);
        g.setColour (theme::textMuted);
        g.setFont (theme::font (12.0f));
        g.drawText ("into OSC " + juce::String (params::keyOsc (slot)) + "  /  SLOT " + juce::String (params::keySlot (slot) + 1),
                    h.removeFromLeft (170), juce::Justification::centredLeft);

        // panes
        auto pane = [&g] (juce::Rectangle<int> r)
        {
            g.setColour (theme::well);
            g.fillRoundedRectangle (r.toFloat(), 12.0f);
            g.setColour (theme::panelBorder);
            g.drawRoundedRectangle (r.toFloat().reduced (0.5f), 12.0f, 1.0f);
        };
        pane (sideArea);
        pane (listArea);

        // list header: count
        g.setColour (theme::textMuted);
        g.setFont (theme::font (11.5f, true));
        juce::String count = juce::String ((int) shown.size()) + (shown.size() == 1 ? " voice" : " voices");
        if (lib->isScanning())
            count << "  -  scanning " << juce::roundToInt (lib->progress() * 100.0f) << " %";
        g.drawText (count.toUpperCase(), listTitle, juce::Justification::centredLeft);

        if (shown.empty())
        {
            g.setColour (theme::textMuted);
            g.setFont (theme::font (14.0f));
            const auto msg = ! lib->hasFolder()  ? juce::String ("No FM library yet: choose a folder in Settings (gear, top right).")
                             : lib->isScanning() ? juce::String ("Reading your library...")
                             : all->empty()      ? juce::String ("No FM voices found in " + lib->folder().getFileName() + ".")
                                                 : juce::String ("Nothing matches. Try fewer words, or All voices.");
            g.drawFittedText (msg, voices.getBounds().reduced (30), juce::Justification::centred, 3);
        }

        paintPreview (g);

        g.setColour (theme::textMuted);
        g.setFont (theme::font (11.0f));
        g.drawText (juce::String::fromUTF8 ("\xe2\x86\x91\xe2\x86\x93 browse   \xe2\x8f\x8e load   esc cancel   double-click loads"),
                    hintArea, juce::Justification::centredLeft);
    }

    void resized() override
    {
        auto b = getLocalBounds().reduced (22, 18);
        headerArea = b.removeFromTop (36);
        auto hdr = headerArea;
        closeButton.setBounds (hdr.removeFromRight (34));
        hdr.removeFromRight (4);
        settingsButton.setBounds (hdr.removeFromRight (34));
        hdr.removeFromRight (16);
        hdr.removeFromLeft (52 + 10 + 80 + 170);
        search.setBounds (hdr.withSizeKeepingCentre (hdr.getWidth(), 34));
        b.removeFromTop (14);

        auto footer = b.removeFromBottom (40);
        b.removeFromBottom (12);
        load.setBounds (footer.removeFromRight (118).withSizeKeepingCentre (118, 34));
        footer.removeFromRight (8);
        cancel.setBounds (footer.removeFromRight (96).withSizeKeepingCentre (96, 34));
        footer.removeFromRight (16);
        audition.setBounds (footer.removeFromLeft (190));
        fit.setBounds (footer.removeFromLeft (190));
        footer.removeFromLeft (12);
        hintArea = footer;

        sideArea = b.removeFromLeft (210);
        b.removeFromLeft (12);
        previewArea = b.removeFromRight (juce::jmin (380, b.getWidth() * 2 / 5));
        b.removeFromRight (12);
        listArea = b;
        sidebar.setBounds (sideArea.reduced (6, 8));
        auto l = listArea.reduced (6, 6);
        auto top = l.removeFromTop (28);
        listTitle = top.withTrimmedLeft (10);
        random.setBounds (top.removeFromRight (76).withSizeKeepingCentre (76, 24));
        top.removeFromRight (6);
        sortTabs.setBounds (top.removeFromRight (196).withSizeKeepingCentre (196, 24));
        top.removeFromRight (6);
        typeButton.setBounds (top.removeFromRight (112).withSizeKeepingCentre (112, 24));
        listTitle = listTitle.withRight (typeButton.getX() - 6);
        l.removeFromTop (4);
        voices.setBounds (l);

        auto pv = previewArea;
        lcdArea = pv.removeFromTop (88);
        pv.removeFromTop (8);
        auto metaRow = pv.removeFromTop (26);
        favourite.setBounds (metaRow.removeFromRight (28));
        metaArea = metaRow;
        pv.removeFromTop (8);
        algoArea = pv.removeFromTop (juce::jmin (180, pv.getHeight() / 3));
        pv.removeFromTop (8);
        lfoArea = pv.removeFromBottom (54);
        pv.removeFromBottom (8);
        opsArea = pv;
    }

private:
    // ---- data ------------------------------------------------------------------
    enum class FilterKind { All, Favourites, Recent, Category, Bank };
    struct Filter
    {
        FilterKind kind = FilterKind::All;
        int category = 0;
        juce::String path;   // a bank's file
        bool operator== (const Filter& o) const { return kind == o.kind && category == o.category && path == o.path; }
    };
    struct SideRow
    {
        bool header = false;
        juce::String label, detail;
        int count = 0;
        juce::Colour colour;
        Filter filter;
    };

    void rebuild()
    {
        all = lib->voices();
        std::array<int, DxLibrary::kNumCategories> counts {};
        int favs = 0;
        struct BankInfo { juce::String path, name, folder; int count = 0; };
        std::vector<BankInfo> banks;
        std::unordered_map<juce::String, size_t> bankIndex;
        for (const auto& v : *all)
        {
            ++counts[(size_t) v.category];
            favs += lib->isFavourite (v.hash) ? 1 : 0;
            auto it = bankIndex.find (v.path);
            if (it == bankIndex.end())
            {
                bankIndex.emplace (v.path, banks.size());
                banks.push_back ({ v.path, v.bank, v.folder, 1 });
            }
            else
                ++banks[it->second].count;
        }
        side.clear();
        side.push_back ({ true, "LIBRARY", {}, 0, {}, {} });
        side.push_back ({ false, "All voices", {}, (int) all->size(), dxAccent, { FilterKind::All, 0, {} } });
        side.push_back ({ false, "Favourites", {}, favs, juce::Colour (0xfff5b301), { FilterKind::Favourites, 0, {} } });
        side.push_back ({ false, "Recently loaded", {}, (int) lib->recent().size(), theme::textMuted, { FilterKind::Recent, 0, {} } });
        side.push_back ({ true, "CATEGORIES", {}, 0, {}, {} });
        for (int c = 0; c < DxLibrary::kNumCategories; ++c)
            if (counts[(size_t) c] > 0)
                side.push_back ({ false, DxLibrary::categoryName (c), {}, counts[(size_t) c], DxLibrary::categoryColour (c), { FilterKind::Category, c, {} } });
        if (! banks.empty())
        {
            side.push_back ({ true, "BANKS", {}, 0, {}, {} });
            for (const auto& bk : banks)
                side.push_back ({ false, bk.name, bk.folder, bk.count, theme::textMuted, { FilterKind::Bank, 0, bk.path } });
        }
        sidebar.updateContent();
        sidebar.repaint();
        refilter (false);
    }

    // The kind of file a voice came from, by extension: "syx" (6-op banks, .dx7 too), "opm", "tfi", "vgi", ...
    static juce::String formatOf (const DxLibrary::Voice& v)
    {
        const auto ext = v.path.fromLastOccurrenceOf (".", false, false).toLowerCase();
        return ext == "dx7" ? juce::String ("syx") : ext;
    }
    static juce::String formatLabel (const juce::String& f)
    {
        if (f == "syx") return "6-op banks (.syx)";
        if (f == "opm") return "4-op arcade banks (.opm)";
        if (f == "sbi") return "2-op PC patches (.sbi)";
        if (f == "op2") return "2-op PC banks (.op2)";
        if (f == "vgz") return "Register logs (.vgz)";
        if (f == "vgm") return "Register logs (.vgm)";
        if (f == "dmp") return "Tracker instruments (.dmp)";
        return "4-op console patches (." + f + ")";
    }

    void showTypeMenu()
    {
        std::map<juce::String, int> counts;
        for (const auto& v : *all)
            ++counts[formatOf (v)];
        juce::PopupMenu m;
        m.addItem (1, "All types  (" + juce::String ((int) all->size()) + ")", true, typeFilter.isEmpty());
        std::vector<juce::String> ids;
        for (const auto& [f, n] : counts)
        {
            ids.push_back (f);
            m.addItem ((int) ids.size() + 1, formatLabel (f) + "  (" + juce::String (n) + ")", true, typeFilter == f);
        }
        juce::Component::SafePointer<DxBrowserPanel> safe (this);
        m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&typeButton), [safe, ids] (int r)
        {
            if (safe == nullptr || r <= 0)
                return;
            safe->typeFilter = r == 1 ? juce::String() : ids[(size_t) (r - 2)];
            safe->typeButton.setButtonText (r == 1 ? juce::String ("All types") : ("." + safe->typeFilter).toUpperCase());
            safe->refilter (true);
        });
    }

    void refilter (bool keepSelection)
    {
        const auto keep = selectedHash;
        // Rebuilding the rows must not audition whatever voice lands on the old selected row index (the list
        // box keeps that index across updateContent): selection is settled below, then synced once.
        const juce::ScopedValueSetter<bool> quiet (suppressAudition, true);
        voices.deselectAllRows();
        const bool scopeChanged = ! (filter == shownFilter) || typeFilter != shownType;
        shownFilter = filter;
        shownType = typeFilter;
        shown.clear();
        const auto terms = juce::StringArray::fromTokens (search.getText().toLowerCase(), " ", "\"");
        std::vector<std::uint64_t> recentList;
        if (filter.kind == FilterKind::Recent)
            recentList = lib->recent();
        for (int i = 0; i < (int) all->size(); ++i)
        {
            const auto& v = (*all)[(size_t) i];
            switch (filter.kind)
            {
                case FilterKind::All: break;
                case FilterKind::Favourites: if (! lib->isFavourite (v.hash)) continue; break;
                case FilterKind::Recent: if (std::find (recentList.begin(), recentList.end(), v.hash) == recentList.end()) continue; break;
                case FilterKind::Category: if (v.category != filter.category) continue; break;
                case FilterKind::Bank: if (v.path != filter.path) continue; break;
            }
            if (typeFilter.isNotEmpty() && formatOf (v) != typeFilter)
                continue;
            bool match = true;
            for (const auto& t : terms)
                if (t.isNotEmpty() && ! v.searchText.contains (t))
                {
                    match = false;
                    break;
                }
            if (match)
                shown.push_back (i);
        }
        if (filter.kind == FilterKind::Recent)
            std::stable_sort (shown.begin(), shown.end(), [this, &recentList] (int a, int b)
            {
                auto pos = [&recentList] (std::uint64_t h) { return std::find (recentList.begin(), recentList.end(), h) - recentList.begin(); };
                return pos ((*all)[(size_t) a].hash) < pos ((*all)[(size_t) b].hash);
            });
        else if (sortTabs.getSelected() == 1)
            std::stable_sort (shown.begin(), shown.end(), [this] (int a, int b)
            {
                return (*all)[(size_t) a].name.compareNatural ((*all)[(size_t) b].name) < 0;
            });
        voices.updateContent();
        int row = -1;
        if (keepSelection || keep != 0)
            for (size_t i = 0; i < shown.size(); ++i)
                if ((*all)[(size_t) shown[i]].hash == keep)
                    row = (int) i;
        if (scopeChanged || row < 0)
            voices.getViewport()->setViewPosition (0, 0); // a new list starts at its top, not at the old scroll offset
        if (row >= 0)
            voices.selectRow (row, false, true);
        else
            voices.deselectAllRows();
        selectionChanged(); // (quietly: the kept voice is the one already auditioned)
        if (row < 0)
            selectedHash = keep; // still remembered, so flipping back to a list that has it selects it again
        voices.repaint();
        repaint();
    }

    const DxLibrary::Voice* voiceAt (int row) const
    {
        return row >= 0 && row < (int) shown.size() ? &(*all)[(size_t) shown[(size_t) row]] : nullptr;
    }
    const DxLibrary::Voice* selectedVoice() const { return voiceAt (voices.getSelectedRow()); }

    void selectionChanged()
    {
        const auto* v = selectedVoice();
        selectedHash = v != nullptr ? v->hash : 0;
        favourite.setVisible (v != nullptr);
        if (v != nullptr)
            favourite.setToggleState (lib->isFavourite (v->hash), juce::dontSendNotification);
        if (lib->auditionOnSelect() && ! suppressAudition)
            auditionSelected();
        repaint (previewArea);
        load.setEnabled (v != nullptr);
    }

    void auditionSelected()
    {
        const auto* v = selectedVoice();
        if (v == nullptr || v->hash == auditioned)
            return;
        loadVoice (*v);
        auditioned = v->hash;
    }

    void loadVoice (const DxLibrary::Voice& v)
    {
        if (v.isChip)
            processor.loadChipVoice (slot, v.chip, sourceOf (v), lib->fitAmpEnvelope());
        else
            processor.loadDxVoice (slot, v.data, sourceOf (v), lib->fitAmpEnvelope());
    }

    static juce::String sourceOf (const DxLibrary::Voice& v) { return v.path + " #" + juce::String (v.index + 1); }

    void commit()
    {
        const auto* v = selectedVoice();
        if (v == nullptr)
            return;
        if (v->hash != auditioned)
            loadVoice (*v);
        lib->addRecent (v->hash);
        close();
    }

    void toggleFavourite (std::uint64_t hash)
    {
        if (hash == 0)
            return;
        lib->setFavourite (hash, ! lib->isFavourite (hash));   // (sends a change: counts are rebuilt)
    }

    void pickRandom()
    {
        if (shown.empty())
            return;
        const int row = juce::Random::getSystemRandom().nextInt ((int) shown.size());
        voices.selectRow (row);
        voices.scrollToEnsureRowIsOnscreen (row);
    }

    bool navigate (const juce::KeyPress& k)
    {
        if (k.isKeyCode (juce::KeyPress::escapeKey))
        {
            dismiss();
            return true;
        }
        if (k.isKeyCode (juce::KeyPress::returnKey))
        {
            if (selectedVoice() == nullptr && ! shown.empty())
                voices.selectRow (0);
            else
                commit();
            return true;
        }
        if (shown.empty())
            return true;
        const int page = juce::jmax (1, voices.getHeight() / voices.getRowHeight() - 1);
        int row = voices.getSelectedRow();
        if (k.isKeyCode (juce::KeyPress::upKey)) row = row < 0 ? 0 : row - 1;
        else if (k.isKeyCode (juce::KeyPress::downKey)) row = row < 0 ? 0 : row + 1;
        else if (k.isKeyCode (juce::KeyPress::pageUpKey)) row -= page;
        else if (k.isKeyCode (juce::KeyPress::pageDownKey)) row += page;
        row = juce::jlimit (0, (int) shown.size() - 1, row);
        voices.selectRow (row);
        voices.scrollToEnsureRowIsOnscreen (row);
        return true;
    }

    void changeListenerCallback (juce::ChangeBroadcaster*) override { rebuild(); }

    void timerCallback() override
    {
        if (lib->isScanning())
            repaint (listTitle);
    }

    // ---- preview ---------------------------------------------------------------
    void paintPreview (juce::Graphics& g)
    {
        const auto* v = selectedVoice();
        // LCD: the voice name as on the DX7's display
        {
            auto r = lcdArea.toFloat();
            juce::Path p;
            p.addRoundedRectangle (r, 12.0f);
            g.setGradientFill (juce::ColourGradient (lcdBack().brighter (0.15f), r.getX(), r.getY(), lcdBack().darker (0.3f), r.getX(), r.getBottom(), false));
            g.fillPath (p);
            g.setColour (juce::Colours::black.withAlpha (0.35f));
            g.strokePath (p, juce::PathStrokeType (1.0f));
            auto in = r.reduced (18.0f, 12.0f);
            // faint cell grid, like the LCD's character cells
            g.setColour (lcdText().withAlpha (0.05f));
            const float cw = in.getWidth() / 16.0f;
            for (int i = 0; i < 16; ++i)
                g.fillRoundedRectangle (juce::Rectangle<float> (in.getX() + (float) i * cw + 1.0f, in.getY(), cw - 2.0f, in.getHeight() * 0.55f), 1.5f);
            g.setColour (lcdText());
            g.setFont (monoFont (in.getHeight() * 0.48f, true));
            const auto name = v != nullptr ? v->name : juce::String ("-- no voice --");
            g.drawText (name, in.removeFromTop (in.getHeight() * 0.58f), juce::Justification::centredLeft);
            g.setColour (lcdText().withAlpha (0.65f));
            g.setFont (monoFont (12.0f));
            if (v != nullptr)
            {
                const auto& d = v->data;
                g.drawText ("ALG " + juce::String (d[dx::Algorithm] + 1).paddedLeft ('0', 2) + "   FB " + juce::String (d[dx::Feedback])
                                + "   KEY " + transposeText (d[dx::Transpose]),
                            in, juce::Justification::centredLeft);
            }
            else
                g.drawText ("select a voice", in, juce::Justification::centredLeft);
        }
        if (v == nullptr)
            return;
        const auto& d = v->data;

        // category, bank, copies
        {
            auto r = metaArea.toFloat();
            const auto cat = DxLibrary::categoryName (v->category);
            const float w = chipWidth (cat);
            drawChip (g, r.removeFromLeft (w).withSizeKeepingCentre (w, 20.0f), cat, DxLibrary::categoryColour (v->category));
            r.removeFromLeft (6.0f);
            {
                const auto m = params::fmModelShort[v->isChip ? (int) v->chip.model : 0];
                const float mw = chipWidth (m);
                drawChip (g, r.removeFromLeft (mw).withSizeKeepingCentre (mw, 20.0f), m, dxAccent, v->isChip);
                r.removeFromLeft (8.0f);
            }
            if (v->copies > 1)
            {
                const auto t = juce::String::fromUTF8 ("\xc3\x97") + juce::String (v->copies);
                const float cw = chipWidth (t);
                drawChip (g, r.removeFromRight (cw).withSizeKeepingCentre (cw, 20.0f), t, theme::textMuted);
                r.removeFromRight (6.0f);
            }
            g.setColour (theme::textMuted);
            g.setFont (theme::font (11.5f));
            g.drawFittedText (v->bank + "  #" + juce::String (v->index + 1) + (v->folder.isNotEmpty() ? "   " + v->folder : juce::String()),
                              r.toNearestInt(), juce::Justification::centredLeft, 1, 0.8f);
        }

        // algorithm
        std::array<float, 6> lv {};
        for (int op = 0; op < 6; ++op)
            lv[(size_t) op] = (float) opValue (d, op, dx::OpOutputLevel) / 99.0f;
        {
            const auto r = algoArea.toFloat();
            g.setColour (theme::well);
            g.fillRoundedRectangle (r, 12.0f);
            g.setColour (theme::panelBorder);
            g.drawRoundedRectangle (r.reduced (0.5f), 12.0f, 1.0f);
            g.setColour (theme::textMuted);
            g.setFont (theme::font (10.5f, true));
            g.drawText ("ALGORITHM " + juce::String (d[dx::Algorithm] + 1), r.reduced (12.0f, 8.0f), juce::Justification::topLeft);
            dxui::drawAlgorithm (g, r.reduced (8.0f).withTrimmedTop (12.0f), d[dx::Algorithm], d[dx::Feedback] > 0, lv, dxAccent);
        }

        // operators: number, frequency, level bar, envelope
        {
            auto r = opsArea;
            const int rowH = juce::jmin (36, r.getHeight() / 6);
            const auto& alg = moder::fmAlgorithm (d[dx::Algorithm]);
            for (int op = 0; op < 6; ++op)
            {
                auto row = r.removeFromTop (rowH).reduced (0, 2);
                const bool carrier = ((alg.carriers >> op) & 1u) != 0;
                const bool silent = opValue (d, op, dx::OpOutputLevel) == 0;
                const float a = silent ? 0.4f : 1.0f;
                auto num = row.removeFromLeft (26).toFloat().withSizeKeepingCentre (24.0f, 20.0f);
                g.setColour ((carrier ? dxAccent : theme::track).withMultipliedAlpha (a));
                g.fillRoundedRectangle (num, 5.0f);
                g.setColour (carrier ? juce::Colours::white : theme::textStrong.withMultipliedAlpha (a));
                g.setFont (theme::font (11.5f, true));
                g.drawText (juce::String (op + 1), num, juce::Justification::centred);
                row.removeFromLeft (8);
                const bool fixed = opValue (d, op, dx::OpMode) != 0;
                g.setColour (theme::textStrong.withMultipliedAlpha (a));
                g.setFont (monoFont (12.5f, true));
                g.drawText (dxui::frequencyText (d, op), row.removeFromLeft (74), juce::Justification::centredLeft);
                g.setColour (theme::textMuted.withMultipliedAlpha (a));
                g.setFont (theme::font (10.0f, true));
                g.drawText (fixed ? "FIXED" : "RATIO", row.removeFromLeft (40), juce::Justification::centredLeft);
                // level bar
                auto bar = row.removeFromLeft (64).toFloat().withSizeKeepingCentre (56.0f, 6.0f);
                g.setColour (theme::track);
                g.fillRoundedRectangle (bar, 3.0f);
                g.setColour ((carrier ? dxAccent : theme::env).withMultipliedAlpha (a));
                g.fillRoundedRectangle (bar.withWidth (bar.getWidth() * lv[(size_t) op]), 3.0f);
                g.setColour (theme::textMuted.withMultipliedAlpha (a));
                g.setFont (monoFont (11.0f));
                g.drawText (juce::String (opValue (d, op, dx::OpOutputLevel)), row.removeFromLeft (26), juce::Justification::centredLeft);
                row.removeFromLeft (4);
                // envelope
                auto env = row.toFloat().reduced (2.0f, 3.0f);
                const auto path = dxui::envelopePath (env, fourOf (d, dx::opBase (op) + dx::OpR1), fourOf (d, dx::opBase (op) + dx::OpL1));
                juce::Path fill (path);
                fill.lineTo (env.getRight(), env.getBottom());
                fill.lineTo (env.getX(), env.getBottom());
                fill.closeSubPath();
                const auto ec = carrier ? dxAccent : theme::env;
                g.setColour (ec.withAlpha (0.12f * a));
                g.fillPath (fill);
                g.setColour (ec.withMultipliedAlpha (a));
                g.strokePath (path, juce::PathStrokeType (1.4f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
            }
        }

        // LFO and pitch envelope
        {
            auto r = lfoArea.toFloat();
            g.setColour (theme::well);
            g.fillRoundedRectangle (r, 10.0f);
            auto in = r.reduced (12.0f, 6.0f);
            auto pitch = in.removeFromRight (96.0f);
            g.setColour (theme::textMuted);
            g.setFont (theme::font (10.0f, true));
            g.drawText ("LFO", in.removeFromTop (16.0f), juce::Justification::centredLeft);
            g.setColour (theme::textStrong);
            g.setFont (theme::font (11.5f));
            g.drawFittedText (params::dxLfoWaves[d[dx::LfoWave]] + "  speed " + juce::String (d[dx::LfoSpeed]) + "  delay " + juce::String (d[dx::LfoDelay])
                                  + "\nPMD " + juce::String (d[dx::LfoPmd]) + "  AMD " + juce::String (d[dx::LfoAmd]) + "  PMS " + juce::String (d[dx::PitchModSens])
                                  + (d[dx::LfoSync] != 0 ? "  sync" : ""),
                              in.toNearestInt(), juce::Justification::topLeft, 2, 0.9f);
            g.setColour (theme::textMuted);
            g.setFont (theme::font (10.0f, true));
            g.drawText ("PITCH EG", pitch.removeFromTop (16.0f), juce::Justification::centredLeft);
            auto pr = pitch.reduced (0.0f, 2.0f);
            g.setColour (theme::textMuted.withAlpha (0.3f));
            g.drawHorizontalLine ((int) pr.getCentreY(), pr.getX(), pr.getRight());
            // pitch levels: 50 = centre
            std::array<std::uint8_t, 4> pl = fourOf (d, dx::PitchL1), prt = fourOf (d, dx::PitchR1);
            juce::Path pp;
            auto yOf = [&pr] (int l) { return pr.getCentreY() - (float) dx::PitchEnvelope::tab (l) / (float) dx::PitchEnvelope::tab (99) * pr.getHeight() * 0.5f; };
            const float step = pr.getWidth() / 5.0f;
            pp.startNewSubPath (pr.getX(), yOf (pl[3]));
            for (int i = 0; i < 3; ++i)
                pp.lineTo (pr.getX() + step * (float) (i + 1) * (0.4f + 0.6f * (1.0f - (float) prt[(size_t) i] / 99.0f)) , yOf (pl[(size_t) i]));
            pp.lineTo (pr.getX() + step * 4.0f, yOf (pl[2]));
            pp.lineTo (pr.getRight(), yOf (pl[3]));
            g.setColour (theme::pitch);
            g.strokePath (pp, juce::PathStrokeType (1.4f));
        }
    }

    static juce::String transposeText (int t)
    {
        static const char* const names[] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
        return juce::String (names[t % 12]) + juce::String (t / 12 + 1);   // 24 = C3
    }

    // ---- list models -----------------------------------------------------------
    struct SideModel final : public juce::ListBoxModel
    {
        explicit SideModel (DxBrowserPanel& o) : owner (o) {}
        int getNumRows() override { return (int) owner.side.size(); }
        void paintListBoxItem (int row, juce::Graphics& g, int w, int h, bool) override
        {
            if (row < 0 || row >= (int) owner.side.size())
                return;
            const auto& s = owner.side[(size_t) row];
            auto r = juce::Rectangle<int> (0, 0, w, h).reduced (4, 1);
            if (s.header)
            {
                g.setColour (theme::textMuted);
                g.setFont (theme::font (10.0f, true));
                g.drawText (s.label, r.withTrimmedLeft (6), juce::Justification::bottomLeft);
                return;
            }
            const bool sel = s.filter == owner.filter;
            if (sel)
            {
                g.setColour (s.colour.withAlpha (0.16f));
                g.fillRoundedRectangle (r.toFloat(), 7.0f);
            }
            auto dot = r.removeFromLeft (18).toFloat().withSizeKeepingCentre (7.0f, 7.0f);
            if (s.filter.kind == FilterKind::Favourites)
                drawStar (g, dot.expanded (3.0f), true, s.colour);
            else
            {
                g.setColour (s.colour);
                g.fillEllipse (dot);
            }
            g.setColour (theme::textMuted);
            g.setFont (theme::font (11.0f));
            const auto count = juce::String (s.count);
            g.drawText (count, r.removeFromRight (40).withTrimmedRight (6), juce::Justification::centredRight);
            g.setColour (sel ? theme::textStrong : theme::text);
            g.setFont (theme::font (12.5f, sel));
            g.drawFittedText (s.label, r, juce::Justification::centredLeft, 1, 0.8f);
        }
        void listBoxItemClicked (int row, const juce::MouseEvent&) override
        {
            if (row < 0 || row >= (int) owner.side.size() || owner.side[(size_t) row].header)
                return;
            owner.filter = owner.side[(size_t) row].filter;
            owner.sidebar.repaint();
            owner.refilter (true);
        }
        juce::String getTooltipForRow (int row) override
        {
            if (row < 0 || row >= (int) owner.side.size())
                return {};
            const auto& s = owner.side[(size_t) row];
            return s.filter.kind == FilterKind::Bank ? s.filter.path : juce::String();
        }
        DxBrowserPanel& owner;
    };

    struct VoiceModel final : public juce::ListBoxModel
    {
        explicit VoiceModel (DxBrowserPanel& o) : owner (o) {}
        int getNumRows() override { return (int) owner.shown.size(); }
        void paintListBoxItem (int row, juce::Graphics& g, int w, int h, bool selected) override
        {
            const auto* v = owner.voiceAt (row);
            if (v == nullptr)
                return;
            auto r = juce::Rectangle<int> (0, 0, w, h).reduced (4, 1);
            const bool loaded = v->hash == owner.auditioned;
            if (selected)
            {
                g.setColour (dxAccent.withAlpha (0.18f));
                g.fillRoundedRectangle (r.toFloat(), 7.0f);
                g.setColour (dxAccent.withAlpha (0.6f));
                g.drawRoundedRectangle (r.toFloat().reduced (0.5f), 7.0f, 1.0f);
            }
            else if (row % 2 == 1)
            {
                g.setColour (theme::textStrong.withAlpha (0.025f));
                g.fillRoundedRectangle (r.toFloat(), 7.0f);
            }
            drawStar (g, r.removeFromLeft (26).toFloat().withSizeKeepingCentre (13.0f, 13.0f), owner.lib->isFavourite (v->hash), juce::Colour (0xfff5b301));
            // category chip at the right, bank before it
            const auto cat = DxLibrary::categoryName (v->category);
            const float cw = chipWidth (cat);
            auto chip = r.removeFromRight ((int) cw + 8).toFloat().withSizeKeepingCentre (cw, 18.0f);
            drawChip (g, chip, cat, DxLibrary::categoryColour (v->category));
            if (loaded)
            {
                const float lw = chipWidth ("IN SLOT");
                drawChip (g, r.removeFromRight ((int) lw + 6).toFloat().withSizeKeepingCentre (lw, 18.0f), "IN SLOT", dxAccent, true);
            }
            if (v->copies > 1)
            {
                g.setColour (theme::textMuted.withAlpha (0.8f));
                g.setFont (theme::font (10.5f));
                g.drawText (juce::String::fromUTF8 ("\xc3\x97") + juce::String (v->copies), r.removeFromRight (30), juce::Justification::centredRight);
            }
            auto nameArea = r.removeFromLeft (juce::jmin (150, r.getWidth() / 2));
            g.setColour (theme::textStrong);
            g.setFont (monoFont (13.5f, true));
            g.drawText (v->name, nameArea, juce::Justification::centredLeft);
            g.setColour (theme::textMuted);
            g.setFont (theme::font (11.5f));
            g.drawFittedText (v->bank, r.withTrimmedLeft (8), juce::Justification::centredLeft, 1, 0.8f);
        }
        void selectedRowsChanged (int) override { owner.selectionChanged(); }
        void listBoxItemClicked (int row, const juce::MouseEvent& e) override
        {
            if (e.x < 30)
                if (const auto* v = owner.voiceAt (row))
                    owner.toggleFavourite (v->hash);
        }
        void listBoxItemDoubleClicked (int, const juce::MouseEvent&) override { owner.commit(); }
        DxBrowserPanel& owner;
    };

    ModerProcessor& processor;
    const int slot;
    const ModerProcessor::FmSnapshot snapshot;
    juce::SharedResourcePointer<DxLibrary> lib;
    std::shared_ptr<const DxLibrary::VoiceList> all;
    std::vector<SideRow> side;
    std::vector<int> shown;   // indices into *all
    Filter filter, shownFilter;
    juce::String typeFilter, shownType;   // formatOf() of the voices shown ("" = all types)
    std::uint64_t selectedHash = 0, auditioned = 0;   // auditioned: what this browser last loaded into the slot (0 = nothing yet)
    bool suppressAudition = false;

    SideModel sideModel { *this };
    VoiceModel voiceModel { *this };
    juce::ListBox sidebar, voices;
    SearchBox search;
    IconButton closeButton { IconButton::Icon::Close, "Cancel (Esc)" }, settingsButton { IconButton::Icon::Gear, "Settings: the FM library folder" };
    TabBar sortTabs { juce::StringArray { "BANK ORDER", "A - Z" }, { dxAccent, dxAccent } };
    juce::ToggleButton audition { "Audition on select" }, fit { "Fit amp envelope" };
    PillButton cancel { "Cancel", dxAccent, false }, load { "Load", dxAccent, true }, random { "Random", dxAccent, false },
        typeButton { "All types", dxAccent, false };
    struct StarButton final : public juce::Button
    {
        StarButton() : juce::Button ("favourite") { setClickingTogglesState (false); setTooltip ("Favourite"); setMouseCursor (juce::MouseCursor::PointingHandCursor); }
        void paintButton (juce::Graphics& g, bool hl, bool) override
        {
            drawStar (g, getLocalBounds().toFloat().reduced (5.0f), getToggleState(), juce::Colour (0xfff5b301).withMultipliedAlpha (hl ? 1.0f : 0.9f));
        }
    } favourite;

    juce::Rectangle<int> headerArea, sideArea, listArea, listTitle, previewArea, lcdArea, metaArea, algoArea, opsArea, lfoArea, hintArea;
};
} // namespace

//==============================================================================
void showSettings (juce::Component& from)
{
    auto* host = dynamic_cast<OverlayHost*> (&from);
    if (host == nullptr)
        host = from.findParentComponentOfClass<OverlayHost>();
    if (host != nullptr)
        host->showOverlay (std::make_unique<Overlay> (std::make_unique<SettingsPanel>(), 640, 716));
}

void showDxBrowser (juce::Component& from, ModerProcessor& p, int slotKey)
{
    auto* host = dynamic_cast<OverlayHost*> (&from);
    if (host == nullptr)
        host = from.findParentComponentOfClass<OverlayHost>();
    if (host != nullptr)
        host->showOverlay (std::make_unique<Overlay> (std::make_unique<DxBrowserPanel> (p, slotKey), 1240, 760));
}

} // namespace moder
