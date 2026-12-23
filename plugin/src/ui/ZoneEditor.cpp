#include "ZoneEditor.h"

#include "ModerLookAndFeel.h"
#include "Theme.h"

#include <juce_audio_formats/juce_audio_formats.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <unordered_map>
#include <tuple>

namespace moder
{

namespace
{
    using Zone = moder::MapZone;

    juce::String noteName (int n) { return juce::MidiMessage::getMidiNoteName (n, true, true, 3); }

    bool isBlackKey (int n)
    {
        const int pc = n % 12;
        return pc == 1 || pc == 3 || pc == 6 || pc == 8 || pc == 10;
    }

    juce::Colour accent()    { return theme::pitch; }
    juce::Colour ink()       { return theme::textStrong; }
    juce::Colour muted()     { return theme::textMuted; }
    juce::Colour line()      { return theme::panelBorder; }
    juce::Colour panelDark() { return theme::well; }
    juce::Colour blackKey()  { return theme::isDark ? juce::Colour (0xff11131c) : juce::Colour (0xff2a2e3d); }

    juce::String seconds (double s)
    {
        return s < 1.0 ? juce::String (juce::roundToInt (s * 1000.0)) + " ms" : juce::String (s, 2) + " s";
    }

    void drawPanel (juce::Graphics& g, juce::Rectangle<int> r, const char* number, const juce::String& heading)
    {
        auto b = r.toFloat();
        g.setColour (theme::background);
        g.fillRoundedRectangle (b, 12.0f);
        g.setColour (line());
        g.drawRoundedRectangle (b.reduced (0.5f), 12.0f, 1.0f);
        auto h = r.reduced (16, 10).removeFromTop (22);
        g.setFont (theme::font (11.0f, true));
        g.setColour (accent());
        g.drawText (number, h.removeFromLeft (25), juce::Justification::centredLeft);
        g.setColour (ink());
        g.setFont (theme::font (12.5f, true));
        g.drawText (heading, h, juce::Justification::centredLeft);
    }

    bool isAudioFile (const juce::File& f) { return f.hasFileExtension ("wav;wave;aif;aiff;flac;ogg"); }

    // A note name inside a file name ("Piano_C4", "Strings-F#3", "viola 060"), or -1.
    int noteFromName (const juce::String& name)
    {
        juce::StringArray tokens;
        juce::String current;
        for (int i = 0; i <= name.length(); ++i)
        {
            const auto c = i < name.length() ? name[i] : juce::juce_wchar (0);
            auto endsInNote = [&] {
                const auto n = current.length();
                auto isNoteLetter = [] (juce::juce_wchar x) { x = juce::CharacterFunctions::toUpperCase (x); return x >= 'A' && x <= 'G'; };
                return (n >= 1 && isNoteLetter (current[n - 1]))
                    || (n >= 2 && (current[n - 1] == '#' || current[n - 1] == 'b' || current[n - 1] == 's') && isNoteLetter (current[n - 2]));
            };
            const bool keep = juce::CharacterFunctions::isLetterOrDigit (c) || c == '#'
                           || (c == '-' && i + 1 < name.length() && juce::CharacterFunctions::isDigit (name[i + 1]) && endsInNote());
            if (keep)
                current += juce::String::charToString (c);
            else if (current.isNotEmpty())
            {
                tokens.add (current);
                current.clear();
            }
        }
        auto parse = [] (const juce::String& t) -> int {
            static const int semis[] = { 9, 11, 0, 2, 4, 5, 7 };
            const auto letter = juce::CharacterFunctions::toUpperCase (t[0]);
            if (letter < 'A' || letter > 'G')
                return -1;
            int note = semis[letter - 'A'];
            int i = 1;
            if (t[i] == '#' || t[i] == 's' || t[i] == 'S') { ++note; ++i; }
            else if (t[i] == 'b') { --note; ++i; }
            const auto octave = t.substring (i);
            const bool digits = octave.isNotEmpty()
                             && (octave.containsOnly ("0123456789")
                                 || (octave[0] == '-' && octave.length() > 1 && octave.substring (1).containsOnly ("0123456789")));
            if (! digits || octave.length() > 2)
                return -1;
            const int midi = (octave.getIntValue() + 1) * 12 + note;
            return midi >= 0 && midi <= 127 ? midi : -1;
        };
        for (int t = tokens.size(); --t >= 0;)
        {
            const auto& token = tokens[t];
            for (int start = 0; start < token.length(); ++start)
            {
                if (start > 0 && (! juce::CharacterFunctions::isUpperCase (token[start])
                                  || ! (juce::CharacterFunctions::isLowerCase (token[start - 1]) || juce::CharacterFunctions::isDigit (token[start - 1]))))
                    continue;
                if (const int n = parse (token.substring (start)); n >= 0)
                    return n;
            }
        }
        for (int t = tokens.size(); --t >= 0;)
            if (tokens[t].containsOnly ("0123456789") && tokens[t].length() == 3 && tokens[t].getIntValue() <= 127)
                return tokens[t].getIntValue();
        return -1;
    }

    // Zones for newly added samples: roots sorted, key ranges split halfway between them; several samples on one
    // root become velocity layers.
    std::vector<Zone> mapZones (const std::vector<int>& roots, int firstSample, int defaultRoot, const Zone& templ)
    {
        std::map<int, std::vector<int>> byRoot;
        for (int i = 0; i < (int) roots.size(); ++i)
            byRoot[juce::jlimit (0, 127, roots[(size_t) i] >= 0 ? roots[(size_t) i] : defaultRoot)].push_back (i);
        std::vector<Zone> zones (roots.size(), templ);
        std::vector<int> keys;
        for (const auto& [root, batch] : byRoot)
            keys.push_back (root);
        for (size_t k = 0; k < keys.size(); ++k)
        {
            const int lo = k == 0 ? 0 : (keys[k - 1] + keys[k]) / 2 + 1;
            const int hi = k + 1 == keys.size() ? 127 : (keys[k] + keys[k + 1]) / 2;
            const auto& batch = byRoot[keys[k]];
            const int layers = (int) batch.size();
            for (int j = 0; j < layers; ++j)
            {
                auto& z = zones[(size_t) batch[(size_t) j]];
                z.sample = firstSample + batch[(size_t) j];
                z.root = keys[k];
                z.keyLo = lo;
                z.keyHi = hi;
                z.velLo = std::max (1, j * 128 / layers);
                z.velHi = (j + 1) * 128 / layers - 1;
            }
        }
        return zones;
    }

    void styleChip (juce::TextButton& b, const juce::String& tip, bool toggle)
    {
        b.setTooltip (tip);
        b.setClickingTogglesState (toggle);
        b.setWantsKeyboardFocus (false);
        b.setColour (juce::TextButton::buttonColourId, theme::panel);
        b.setColour (juce::TextButton::buttonOnColourId, accent());
        b.setColour (juce::TextButton::textColourOffId, ink());
        b.setColour (juce::TextButton::textColourOnId, juce::Colours::white);
        b.setMouseCursor (juce::MouseCursor::PointingHandCursor);
    }
}

juce::Colour ZoneEditorPanel::sampleColour (int sample)
{
    if (sample < 0)
        return juce::Colour (0xff8a8f9a);
    // Golden-ratio hue walk: neighbouring samples get clearly different hues.
    const float hue = std::fmod (0.58f + 0.61803398875f * (float) sample, 1.0f);
    return juce::Colour::fromHSV (hue, theme::isDark ? 0.45f : 0.62f, theme::isDark ? 0.92f : 0.82f, 1.0f);
}

//==============================================================================
// Key x velocity map with a playable keyboard strip.
class ZoneEditorPanel::ZoneMap final : public juce::Component,
                                       public juce::DragAndDropTarget
{
public:
    explicit ZoneMap (ZoneEditorPanel& p) : page (p)
    {
        setWantsKeyboardFocus (false);
    }

    int viewLo = 36, viewHi = 96;

    void fitToZones()
    {
        int lo = 127, hi = 0;
        for (const auto& z : page.map.zones)
        {
            lo = std::min (lo, z.keyLo);
            hi = std::max (hi, z.keyHi);
        }
        if (lo > hi) { lo = 36; hi = 96; }
        lo -= 3; hi += 3;
        const int minSpan = 24;
        if (hi - lo + 1 < minSpan)
        {
            const int mid = (lo + hi) / 2;
            lo = mid - minSpan / 2;
            hi = lo + minSpan - 1;
        }
        setView (lo, hi);
    }

    void setView (int lo, int hi)
    {
        const int span = juce::jlimit (12, 128, hi - lo + 1);
        lo = juce::jlimit (0, 128 - span, lo);
        viewLo = lo;
        viewHi = lo + span - 1;
        repaint();
    }

    // --- Geometry -----------------------------------------------------------
    static constexpr int kGutter = 34, kTop = 20, kKeys = 58;

    juce::Rectangle<float> grid() const
    {
        auto r = getLocalBounds().toFloat();
        r.removeFromLeft ((float) kGutter);
        r.removeFromTop ((float) kTop);
        r.removeFromBottom ((float) kKeys + 4.0f);
        return r;
    }
    juce::Rectangle<float> keysArea() const
    {
        auto r = getLocalBounds().toFloat();
        r.removeFromLeft ((float) kGutter);
        return r.removeFromBottom ((float) kKeys);
    }
    float keyW() const { return grid().getWidth() / (float) (viewHi - viewLo + 1); }
    float velH() const { return grid().getHeight() / 128.0f; }
    float keyX (int k) const { return grid().getX() + (float) (k - viewLo) * keyW(); }
    float velY (int v) const { return grid().getBottom() - (float) v * velH(); }   // bottom edge of v
    int keyAt (float x) const { return juce::jlimit (0, 127, viewLo + (int) std::floor ((x - grid().getX()) / keyW())); }
    int velAt (float y) const { return juce::jlimit (0, 127, (int) std::floor ((grid().getBottom() - y) / velH())); }
    juce::Rectangle<float> zoneRect (const Zone& z) const
    {
        return juce::Rectangle<float>::leftTopRightBottom (keyX (z.keyLo), velY (z.velHi + 1), keyX (z.keyHi + 1), velY (z.velLo));
    }

    // Unselected first, then selected, primary on top.
    std::vector<int> drawOrder() const
    {
        std::vector<int> order;
        const int n = page.zoneCount();
        for (int i = 0; i < n; ++i)
            if (page.selected.count (i) == 0) order.push_back (i);
        for (int i : page.selected)
            if (i != page.primary && i < n) order.push_back (i);
        if (page.primary >= 0 && page.primary < n) order.push_back (page.primary);
        return order;
    }

    std::vector<int> zonesAt (juce::Point<float> p) const
    {
        std::vector<int> hits;
        auto order = drawOrder();
        for (auto it = order.rbegin(); it != order.rend(); ++it)
            if (zoneRect (page.map.zones[(size_t) *it]).contains (p))
                hits.push_back (*it);
        return hits;
    }

    // Edge flags of the topmost zone at p: 1 left, 2 right, 4 top, 8 bottom.
    int edgesAt (juce::Point<float> p, int& zoneOut) const
    {
        zoneOut = -1;
        auto order = drawOrder();
        for (auto it = order.rbegin(); it != order.rend(); ++it)
        {
            const auto r = zoneRect (page.map.zones[(size_t) *it]);
            if (! r.expanded (3.0f).contains (p))
                continue;
            const float tx = std::min (5.0f, r.getWidth() * 0.3f), ty = std::min (5.0f, r.getHeight() * 0.3f);
            int f = 0;
            if (p.x <= r.getX() + tx) f |= 1;
            else if (p.x >= r.getRight() - tx) f |= 2;
            if (p.y <= r.getY() + ty) f |= 4;
            else if (p.y >= r.getBottom() - ty) f |= 8;
            zoneOut = *it;
            return f;
        }
        return 0;
    }

    bool sounding (const Zone& z) const
    {
        for (int k = z.keyLo; k <= z.keyHi; ++k)
            if (const int v = page.shownVelocity[(size_t) (k & 127)]; v > 0 && z.covers (k, v))
                return true;
        return false;
    }

    // --- Painting -----------------------------------------------------------
    void paint (juce::Graphics& g) override
    {
        const auto gr = grid();
        const float kw = keyW();
        g.setColour (panelDark());
        g.fillRoundedRectangle (gr.expanded (1.0f), 5.0f);

        for (int k = viewLo; k <= viewHi; ++k)
        {
            const float x = keyX (k);
            if (isBlackKey (k))
            {
                g.setColour (ink().withAlpha (0.045f));
                g.fillRect (x, gr.getY(), kw, gr.getHeight());
            }
            if (k % 12 == 0)
            {
                g.setColour (line().darker (0.15f));
                g.drawVerticalLine ((int) x, gr.getY(), gr.getBottom());
                g.setColour (muted());
                g.setFont (theme::font (11.0f, true));
                g.drawText (noteName (k), juce::Rectangle<float> (x + 2.0f, 0.0f, 44.0f, (float) kTop - 2.0f), juce::Justification::centredLeft);
            }
            else if (kw >= 9.0f)
            {
                g.setColour (line().withAlpha (0.5f));
                g.drawVerticalLine ((int) x, gr.getY(), gr.getBottom());
            }
        }
        g.setFont (theme::font (11.0f));
        for (int v : { 32, 64, 96 })
        {
            const float y = velY (v);
            g.setColour (line());
            g.drawHorizontalLine ((int) y, gr.getX(), gr.getRight());
            g.setColour (muted());
            g.drawText (juce::String (v), juce::Rectangle<float> (0.0f, y - 7.0f, (float) kGutter - 5.0f, 14.0f), juce::Justification::centredRight);
        }
        g.drawText ("VEL", juce::Rectangle<float> (0.0f, gr.getY() - 2.0f, (float) kGutter - 5.0f, 14.0f), juce::Justification::centredRight);

        {
            juce::Graphics::ScopedSaveState clip (g);
            g.reduceClipRegion (gr.toNearestInt());
            for (int zi : drawOrder())
                paintZone (g, zi, page.map.zones[(size_t) zi]);
            paintLabels (g);
            if (dropKey >= 0)
            {
                const auto c = sampleColour (dropSample);
                auto r = juce::Rectangle<float> (keyX (dropKey), gr.getY(), kw, gr.getHeight());
                g.setColour (c.withAlpha (0.25f));
                g.fillRect (r);
                g.setColour (c);
                g.drawRect (r, 1.5f);
            }
            if (drag == Drag::marquee && ! marquee.isEmpty())
            {
                g.setColour (accent().withAlpha (0.10f));
                g.fillRect (marquee);
                g.setColour (accent().withAlpha (0.8f));
                g.drawRect (marquee, 1.0f);
            }
            if (hoverKey >= 0 && drag == Drag::none)
            {
                g.setColour (ink().withAlpha (0.05f));
                g.fillRect (keyX (hoverKey), gr.getY(), kw, gr.getHeight());
                g.fillRect (gr.getX(), velY (hoverVel + 1), gr.getWidth(), velH());
            }
        }
        if (page.map.zones.empty())
        {
            g.setColour (muted());
            g.setFont (theme::font (13.0f));
            g.drawText (page.map.samples.empty() ? "No samples: drop audio files here, or ADD FILES"
                                                 : "No zones: drag a sample from the list onto the keys",
                        gr, juce::Justification::centred);
        }
        paintKeyboard (g);
        page.showReadout (readout());
    }

    void paintZone (juce::Graphics& g, int zi, const Zone& z) const
    {
        auto r = zoneRect (z);
        if (r.getRight() < grid().getX() || r.getX() > grid().getRight())
            return;
        const bool sel = page.selected.count (zi) != 0;
        const bool prim = zi == page.primary;
        const bool lit = sounding (z);
        const bool dimmed = page.focusSample >= 0 && z.sample != page.focusSample && ! sel;
        const bool missing = page.buffer (z.sample) == nullptr;
        auto c = sampleColour (missing ? -1 : z.sample);
        float fill = sel ? 0.36f : 0.20f;
        if (lit) fill = 0.62f;
        if (dimmed) fill *= 0.35f;
        r = r.reduced (0.5f);
        g.setColour (c.withAlpha (fill));
        g.fillRoundedRectangle (r, 2.5f);
        g.setColour (lit || prim ? ink() : c.withAlpha (dimmed ? 0.3f : (sel ? 1.0f : 0.8f)));
        g.drawRoundedRectangle (r, 2.5f, prim ? 2.0f : (sel || lit ? 1.5f : 1.0f));

        // Root marker: a notch on the zone's top edge
        const float kw = keyW();
        g.setColour (prim ? ink() : c.withAlpha (dimmed ? 0.3f : 0.95f));
        if (z.root >= z.keyLo && z.root <= z.keyHi)
        {
            const float cx = keyX (z.root) + kw * 0.5f;
            juce::Path tri;
            const float s = std::min (5.0f, kw * 0.45f);
            tri.addTriangle (cx - s, r.getY(), cx + s, r.getY(), cx, r.getY() + s * 1.2f);
            g.fillPath (tri);
        }
    }

    // Labels in a second pass, topmost zone first: a label is skipped when it would overlap one already drawn, and
    // zones stacked on exactly the same rectangle get a single "xN" badge.
    void paintLabels (juce::Graphics& g) const
    {
        std::vector<juce::Rectangle<float>> placed;
        std::set<std::tuple<int, int, int, int>> badged;
        auto order = drawOrder();
        const auto& zones = page.map.zones;
        for (auto it = order.rbegin(); it != order.rend(); ++it)
        {
            const int zi = *it;
            const auto& z = zones[(size_t) zi];
            const auto r = zoneRect (z).reduced (4.0f, 3.0f);
            const bool dimmed = page.focusSample >= 0 && z.sample != page.focusSample && page.selected.count (zi) == 0;
            const auto key = std::make_tuple (z.keyLo, z.keyHi, z.velLo, z.velHi);
            int stacked = 0;
            for (const auto& o : zones)
                stacked += o.keyLo == z.keyLo && o.keyHi == z.keyHi && o.velLo == z.velLo && o.velHi == z.velHi;
            const bool badge = stacked > 1 && badged.insert (key).second;
            if (r.getWidth() < 22.0f || r.getHeight() < 13.0f)
                continue;
            const auto name = page.sampleName (z.sample);
            const bool twoLines = r.getHeight() >= 28.0f && r.getWidth() > 50.0f && name.isNotEmpty();
            auto labelBox = r.withHeight (twoLines ? 27.0f : 13.0f).withWidth (std::min (r.getWidth(), twoLines ? 140.0f : 40.0f));
            if (std::any_of (placed.begin(), placed.end(), [&] (const auto& p) { return p.intersects (labelBox); }))
                continue;
            placed.push_back (labelBox);
            g.setColour (ink().withAlpha (dimmed ? 0.35f : 0.95f));
            g.setFont (theme::font (11.0f, true));
            g.drawText ("Z" + juce::String (zi), labelBox.removeFromTop (13.0f), juce::Justification::topLeft, true);
            if (twoLines)
            {
                g.setFont (theme::font (11.0f));
                g.setColour (ink().withAlpha (dimmed ? 0.25f : 0.7f));
                g.drawText (name, labelBox.withTrimmedTop (1.0f), juce::Justification::topLeft, true);
            }
            if (badge && r.getWidth() > 44.0f)
            {
                auto b = juce::Rectangle<float> (r.getRight() - 26.0f, r.getY(), 26.0f, 15.0f);
                g.setColour (ink().withAlpha (0.85f));
                g.fillRoundedRectangle (b, 3.0f);
                g.setColour (theme::panel);
                g.setFont (theme::font (11.0f, true));
                g.drawText ("x" + juce::String (stacked), b, juce::Justification::centred);
            }
        }
    }

    juce::String readout() const
    {
        const auto& zones = page.map.zones;
        if ((drag == Drag::move || drag == Drag::resize) && grabbed >= 0 && grabbed < (int) zones.size())
        {
            const auto& z = zones[(size_t) grabbed];
            return noteName (z.keyLo) + (z.keyHi != z.keyLo ? " - " + noteName (z.keyHi) : juce::String())
                 + "   vel " + juce::String (z.velLo) + "-" + juce::String (z.velHi) + "   root " + noteName (z.root);
        }
        if (hoverKey >= 0)
        {
            juce::StringArray here;
            for (int i = 0; i < (int) zones.size(); ++i)
                if (zones[(size_t) i].covers (hoverKey, hoverVel)) here.add ("Z" + juce::String (i));
            return noteName (hoverKey) + "   vel " + juce::String (hoverVel) + "   "
                 + (here.isEmpty() ? juce::String ("no zone") : (here.size() > 6 ? juce::String (here.size()) + " zones" : here.joinIntoString (" + ")));
        }
        if (hoverKeyboard >= 0)
            return noteName (hoverKeyboard) + "   click to play (higher on the key = softer)";
        return {};
    }

    void paintKeyboard (juce::Graphics& g) const
    {
        const auto ka = keysArea();
        const float kw = keyW();
        const auto& zones = page.map.zones;
        const Zone* primaryZone = page.primary >= 0 && page.primary < (int) zones.size() ? &zones[(size_t) page.primary] : nullptr;
        for (int k = viewLo; k <= viewHi; ++k)
        {
            auto key = juce::Rectangle<float> (keyX (k), ka.getY(), kw, ka.getHeight()).reduced (0.5f, 0.0f);
            const bool black = isBlackKey (k);
            if (black)
            {
                // The white keys continue below a black key, like a piano.
                g.setColour (theme::keyWhite);
                g.fillRect (juce::Rectangle<float> (keyX (k) - 0.5f, ka.getY() + ka.getHeight() * 0.62f, kw + 1.0f, ka.getHeight() * 0.38f));
            }
            const bool held = page.shownVelocity[(size_t) k] > 0 || k == auditionKey;
            juce::Colour c = black ? blackKey() : theme::keyWhite;
            if (primaryZone != nullptr && k >= primaryZone->keyLo && k <= primaryZone->keyHi)
                c = c.interpolatedWith (sampleColour (primaryZone->sample), black ? 0.35f : 0.30f);
            if (held)
                c = accent();
            else if (k == hoverKeyboard)
                c = black ? c.brighter (0.3f) : c.darker (0.06f);
            if (black)
                key = key.withHeight (ka.getHeight() * 0.62f);
            g.setColour (c);
            g.fillRoundedRectangle (key, 2.0f);
            if (! black)
            {
                g.setColour (line());
                g.drawRoundedRectangle (key, 2.0f, 0.8f);
            }
            if (primaryZone != nullptr && k == primaryZone->root)
            {
                g.setColour (black || held ? juce::Colours::white : ink());
                const float d = std::min (7.0f, kw * 0.6f);
                g.fillEllipse (juce::Rectangle<float> (d, d).withCentre ({ key.getCentreX(), key.getBottom() - d - 3.0f }));
            }
            if (k % 12 == 0 && kw >= 7.0f)
            {
                g.setColour (muted());
                g.setFont (theme::font (11.0f, true));
                g.drawText (noteName (k), juce::Rectangle<float> (key.getX() - 8.0f, key.getBottom() - 15.0f, kw + 16.0f, 13.0f), juce::Justification::centred);
            }
        }
    }

    // --- Mouse --------------------------------------------------------------
    void mouseMove (const juce::MouseEvent& e) override
    {
        updateHover (e.position);
        if (grid().contains (e.position))
        {
            int z;
            const int f = edgesAt (e.position, z);
            setMouseCursor (cursorFor (f, z >= 0, e.mods.isAltDown()));
        }
        else
            setMouseCursor (keysArea().contains (e.position) ? juce::MouseCursor::PointingHandCursor : juce::MouseCursor::NormalCursor);
    }

    void mouseExit (const juce::MouseEvent&) override
    {
        hoverKey = hoverVel = hoverKeyboard = -1;
        repaint();
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        page.grabKeyboardFocus();
        downPos = e.position;
        changed = false;
        cycleOnUp = false;
        appliedDk = appliedDv = 0;
        if (keysArea().contains (e.position))
        {
            drag = Drag::keyboard;
            startAudition (keyAt (e.position.x), keyboardVelocity (e.position.y));
            return;
        }
        if (! grid().contains (e.position))
            return;
        if (e.mods.isAltDown())
        {
            drag = Drag::audition;
            startAudition (keyAt (e.position.x), std::max (1, velAt (e.position.y)));
            return;
        }
        const bool additive = e.mods.isShiftDown() || e.mods.isCommandDown();
        int edgeZone;
        const int flags = edgesAt (e.position, edgeZone);
        if (flags != 0 && ! additive)
        {
            page.setSelection (page.selected.count (edgeZone) == 0 ? std::set<int> { edgeZone } : page.selected, edgeZone);
            drag = Drag::resize;
            edgeFlags = flags;
            grabbed = edgeZone;
            before = page.map.zones;
            return;
        }
        const auto hits = zonesAt (e.position);
        if (! hits.empty())
        {
            const int top = hits.front();
            if (additive)
            {
                auto sel = page.selected;
                if (sel.count (top) != 0) sel.erase (top); else sel.insert (top);
                page.setSelection (sel, sel.count (top) ? top : (sel.empty() ? -1 : *sel.rbegin()));
                drag = Drag::none;
                return;
            }
            if (page.selected.count (top) != 0)
            {
                // Keep a multi-selection for moving; a plain click (no drag) cycles through the zones stacked here.
                page.setSelection (page.selected, top);
                cycleOnUp = hits.size() > 1 || page.selected.size() > 1;
            }
            else
                page.setSelection ({ top }, top);
            drag = Drag::move;
            grabbed = top;
            before = page.map.zones;
            return;
        }
        drag = Drag::marquee;
        marqueeBase = additive ? page.selected : std::set<int> {};
        if (! additive)
            page.setSelection ({}, -1);
        marquee = {};
    }

    void mouseDrag (const juce::MouseEvent& e) override
    {
        updateHover (e.position);
        switch (drag)
        {
            case Drag::keyboard:
            case Drag::audition:
            {
                const int k = keyAt (e.position.x);
                if (k != auditionKey)
                    startAudition (k, drag == Drag::keyboard ? keyboardVelocity (e.position.y) : std::max (1, velAt (e.position.y)));
                break;
            }
            case Drag::move:   dragMove (e); break;
            case Drag::resize: dragResize (e); break;
            case Drag::marquee:
            {
                marquee = juce::Rectangle<float> (downPos, e.position);
                auto sel = marqueeBase;
                for (int i = 0; i < page.zoneCount(); ++i)
                    if (zoneRect (page.map.zones[(size_t) i]).intersects (marquee))
                        sel.insert (i);
                page.setSelection (sel, sel.empty() ? -1 : *sel.rbegin());
                repaint();
                break;
            }
            case Drag::none: break;
        }
    }

    void mouseUp (const juce::MouseEvent& e) override
    {
        stopAudition();
        if (drag == Drag::move && ! changed && cycleOnUp && e.mouseWasClicked())
        {
            const auto hits = zonesAt (e.position);
            if (! hits.empty())
            {
                auto it = std::find (hits.begin(), hits.end(), page.primary);
                const int next = (it == hits.end() || std::next (it) == hits.end()) ? hits.front() : *std::next (it);
                page.setSelection ({ next }, next);
            }
        }
        drag = Drag::none;
        marquee = {};
        grabbed = -1;
        before.clear();
        repaint();
    }

    void mouseDoubleClick (const juce::MouseEvent& e) override
    {
        // Double-click a zone: hear it at its root and mid velocity.
        const auto hits = zonesAt (e.position);
        if (hits.empty() || ! grid().contains (e.position))
            return;
        const auto& z = page.map.zones[(size_t) hits.front()];
        const int key = juce::jlimit (z.keyLo, z.keyHi, z.root);
        page.auditionOn (key, std::max (1, (z.velLo + z.velHi) / 2));
        juce::Component::SafePointer<ZoneEditorPanel> safe (&page);
        juce::Timer::callAfterDelay (450, [safe, key] { if (safe != nullptr) safe->auditionOff (key); });
    }

    void mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& w) override
    {
        if (e.mods.isCommandDown() || e.mods.isCtrlDown())
            zoomAround (e.position.x, w.deltaY > 0 ? 0.85f : 1.18f);
        else
        {
            const float d = std::abs (w.deltaX) > std::abs (w.deltaY) ? -w.deltaX : -w.deltaY;
            scrollAccum += d * (float) (viewHi - viewLo + 1) * 0.5f;
            const int steps = (int) scrollAccum;
            if (steps != 0)
            {
                scrollAccum -= (float) steps;
                setView (viewLo + steps, viewHi + steps);
            }
        }
    }

    void mouseMagnify (const juce::MouseEvent& e, float scale) override
    {
        zoomAround (e.position.x, 1.0f / std::max (0.2f, scale));
    }

    // --- Drop a sample from the list ------------------------------------------
    bool isInterestedInDragSource (const SourceDetails& d) override { return d.description.toString().startsWith ("sample:"); }
    void itemDragMove (const SourceDetails& d) override
    {
        dropSample = d.description.toString().fromFirstOccurrenceOf (":", false, false).getIntValue();
        const auto p = d.localPosition.toFloat();
        dropKey = grid().expanded (0.0f, 60.0f).contains (p) ? keyAt (p.x) : -1;
        repaint();
    }
    void itemDragExit (const SourceDetails&) override { dropKey = -1; repaint(); }
    void itemDropped (const SourceDetails& d) override
    {
        const int sample = d.description.toString().fromFirstOccurrenceOf (":", false, false).getIntValue();
        const int key = keyAt (d.localPosition.toFloat().x);
        dropKey = -1;
        page.addZone (sample, key);
    }

    void stopAudition()
    {
        if (auditionKey >= 0)
            page.auditionOff (auditionKey);
        auditionKey = -1;
    }

private:
    enum class Drag { none, move, resize, marquee, audition, keyboard };

    juce::MouseCursor cursorFor (int flags, bool onZone, bool alt) const
    {
        if (alt) return juce::MouseCursor::PointingHandCursor;
        const bool h = (flags & 3) != 0, v = (flags & 12) != 0;
        if (h && v)
            return ((flags & 1) != 0) == ((flags & 4) != 0) ? juce::MouseCursor::TopLeftCornerResizeCursor : juce::MouseCursor::TopRightCornerResizeCursor;
        if (h) return juce::MouseCursor::LeftRightResizeCursor;
        if (v) return juce::MouseCursor::UpDownResizeCursor;
        return onZone ? juce::MouseCursor::DraggingHandCursor : juce::MouseCursor::CrosshairCursor;
    }

    void updateHover (juce::Point<float> p)
    {
        const int hk = grid().contains (p) ? keyAt (p.x) : -1;
        const int hv = grid().contains (p) ? velAt (p.y) : -1;
        const int kb = keysArea().contains (p) ? keyAt (p.x) : -1;
        if (hk != hoverKey || hv != hoverVel || kb != hoverKeyboard)
        {
            hoverKey = hk; hoverVel = hv; hoverKeyboard = kb;
            repaint();
        }
    }

    int keyboardVelocity (float y) const
    {
        const auto ka = keysArea();
        return juce::jlimit (1, 127, 20 + juce::roundToInt (107.0f * (y - ka.getY()) / ka.getHeight()));
    }

    void startAudition (int key, int velocity)
    {
        stopAudition();
        auditionKey = key;
        page.auditionOn (key, velocity);
        repaint();
    }

    void zoomAround (float x, float factor)
    {
        const int anchor = keyAt (x);
        const float t = (float) (anchor - viewLo) / (float) std::max (1, viewHi - viewLo);
        const int span = juce::jlimit (12, 128, juce::roundToInt ((float) (viewHi - viewLo + 1) * factor));
        const int lo = anchor - juce::roundToInt (t * (float) (span - 1));
        setView (lo, lo + span - 1);
    }

    void dragMove (const juce::MouseEvent& e)
    {
        int dk = juce::roundToInt ((e.position.x - downPos.x) / keyW());
        int dv = juce::roundToInt (-(e.position.y - downPos.y) / velH());
        for (int i : page.selected)   // every selected zone stays inside 0..127
        {
            if (i >= (int) before.size()) continue;
            const auto& z = before[(size_t) i];
            dk = juce::jlimit (-z.keyLo, 127 - z.keyHi, dk);
            dv = juce::jlimit (-z.velLo, 127 - z.velHi, dv);
        }
        if (std::abs (e.position.y - downPos.y) < 6.0f && ! changed) dv = 0;   // keep small moves horizontal
        if (dk == appliedDk && dv == appliedDv)
            return;
        if (! changed)
            page.checkpoint();
        changed = true;
        appliedDk = dk; appliedDv = dv;
        for (int i : page.selected)
        {
            if (i >= page.zoneCount() || i >= (int) before.size()) continue;
            auto z = before[(size_t) i];
            z.keyLo += dk; z.keyHi += dk;
            z.root = juce::jlimit (0, 127, z.root + dk);   // the zone keeps its pitch mapping
            z.velLo += dv; z.velHi += dv;
            page.map.zones[(size_t) i] = z;
        }
        page.commit();
    }

    void dragResize (const juce::MouseEvent& e)
    {
        if (grabbed < 0 || grabbed >= (int) before.size() || grabbed >= page.zoneCount())
            return;
        auto z = before[(size_t) grabbed];
        const int k = keyAt (e.position.x + ((edgeFlags & 2) != 0 ? -keyW() * 0.5f : keyW() * 0.5f));
        const int v = velAt (e.position.y + ((edgeFlags & 4) != 0 ? velH() * 0.5f : -velH() * 0.5f));
        if ((edgeFlags & 1) != 0) z.keyLo = std::min (k, z.keyHi);
        if ((edgeFlags & 2) != 0) z.keyHi = std::max (k, z.keyLo);
        if ((edgeFlags & 4) != 0) z.velHi = std::max (v, z.velLo);
        if ((edgeFlags & 8) != 0) z.velLo = std::min (v, z.velHi);
        const auto& now = page.map.zones[(size_t) grabbed];
        if (now.keyLo == z.keyLo && now.keyHi == z.keyHi && now.velLo == z.velLo && now.velHi == z.velHi)
            return;
        if (! changed)
            page.checkpoint();
        changed = true;
        page.map.zones[(size_t) grabbed] = z;
        page.commit();
    }

    ZoneEditorPanel& page;
    Drag drag = Drag::none;
    int edgeFlags = 0, grabbed = -1;
    juce::Point<float> downPos;
    std::vector<Zone> before;
    bool changed = false, cycleOnUp = false;
    int appliedDk = 0, appliedDv = 0;
    juce::Rectangle<float> marquee;
    std::set<int> marqueeBase;
    int auditionKey = -1;
    int hoverKey = -1, hoverVel = -1, hoverKeyboard = -1;
    int dropKey = -1, dropSample = 0;
    float scrollAccum = 0.0f;

    friend class ZoneEditorPanel;
};

//==============================================================================
// The map's samples. Drag a row onto the map to add a zone; click to highlight the zones using it; double-click to
// select them.
class ZoneEditorPanel::SampleList final : public juce::ListBox,
                                          private juce::ListBoxModel
{
public:
    explicit SampleList (ZoneEditorPanel& p) : juce::ListBox ({}, nullptr), page (p)
    {
        setModel (this);
        setRowHeight (34);
        setColour (juce::ListBox::backgroundColourId, juce::Colours::transparentBlack);
        setColour (juce::ListBox::outlineColourId, juce::Colours::transparentBlack);
        setMultipleSelectionEnabled (false);
        setClickingTogglesRowSelection (true);
        setWantsKeyboardFocus (false);
        getViewport()->setScrollBarThickness (8);
    }

private:
    int getNumRows() override { return (int) page.map.samples.size(); }

    void paintListBoxItem (int row, juce::Graphics& g, int w, int h, bool isSelected) override
    {
        if (row < 0 || row >= (int) page.map.samples.size())
            return;
        auto r = juce::Rectangle<int> (0, 0, w, h).reduced (2, 1);
        if (isSelected)
        {
            g.setColour (accent().withAlpha (0.12f));
            g.fillRoundedRectangle (r.toFloat(), 5.0f);
        }
        int uses = 0;
        for (const auto& z : page.map.zones)
            uses += z.sample == row;
        const auto* buf = page.buffer (row);
        const auto c = sampleColour (buf != nullptr ? row : -1);
        g.setColour (uses > 0 ? c : c.withAlpha (0.3f));
        g.fillRoundedRectangle (juce::Rectangle<float> (5.0f, (float) h * 0.5f - 7.0f, 5.0f, 14.0f), 2.0f);
        auto text = r.withTrimmedLeft (15);
        auto top = text.removeFromTop (h / 2 + 1);
        g.setFont (theme::font (11.0f));
        g.setColour (muted());
        g.drawText (uses > 0 ? "x" + juce::String (uses) : juce::String ("unused"), top, juce::Justification::bottomRight);
        g.setFont (theme::font (12.0f, true));
        g.setColour (uses > 0 ? ink() : muted());
        g.drawText (juce::String (row) + "  " + page.sampleName (row), top.withTrimmedRight (38), juce::Justification::bottomLeft, true);
        g.setFont (theme::font (11.0f));
        g.setColour (muted());
        juce::String info;
        if (buf == nullptr)
            info = "missing file";
        else
        {
            info << (buf->stereo() ? "stereo" : "mono") << "  " << juce::String (buf->sampleRate / 1000.0, 1) << " kHz  "
                 << seconds ((double) buf->frames() / buf->sampleRate);
            if (page.map.samples[(size_t) row].loops())
                info << "  loop";
        }
        g.drawText (info, text, juce::Justification::topLeft, true);
    }

    juce::var getDragSourceDescription (const juce::SparseSet<int>& rows) override
    {
        return rows.isEmpty() ? juce::var() : juce::var ("sample:" + juce::String (rows[0]));
    }

    void selectedRowsChanged (int row) override
    {
        page.focusSample = row;
        page.listPickNewer = row >= 0;
        page.zoneMap->repaint();
        page.refreshInspector();   // the sample view follows the pick
    }

    void listBoxItemDoubleClicked (int row, const juce::MouseEvent&) override
    {
        std::set<int> zones;
        for (int i = 0; i < page.zoneCount(); ++i)
            if (page.map.zones[(size_t) i].sample == row)
                zones.insert (i);
        page.setSelection (zones, zones.empty() ? -1 : *zones.begin());
    }

    juce::String getTooltipForRow (int row) override
    {
        if (row < 0 || row >= (int) page.map.samples.size())
            return {};
        return juce::String (page.map.samples[(size_t) row].path) + "\nDrag onto the keys to add a zone; double-click to select its zones.";
    }

    ZoneEditorPanel& page;
};

//==============================================================================
// The loop crossfade as a bar: drag (or wheel) to set the share of the loop, double-click clears it.
class FadeBar final : public juce::Component, public juce::SettableTooltipClient
{
public:
    std::function<void()> onValueChange;
    std::function<juce::String (double)> detail;   // e.g. the length in ms

    double getValue() const { return value; }
    void setValue (double v, juce::NotificationType n = juce::sendNotificationSync)
    {
        v = juce::jlimit (0.0, 1.0, v);
        if (std::abs (v - value) < 1.0e-9)
            return;
        value = v;
        repaint();
        if (n != juce::dontSendNotification && onValueChange)
            onValueChange();
    }

    void paint (juce::Graphics& g) override
    {
        const float alpha = isEnabled() ? 1.0f : theme::disabledAlpha;
        auto r = getLocalBounds().toFloat().reduced (1.0f);
        const float rad = r.getHeight() * 0.5f;
        g.setColour (panelDark().withMultipliedAlpha (alpha));
        g.fillRoundedRectangle (r, rad);
        if (value > 0.0)
        {
            juce::Graphics::ScopedSaveState s (g);
            g.reduceClipRegion (r.withWidth (r.getWidth() * (float) value).toNearestInt());
            g.setColour (accent().withAlpha (0.55f * alpha));
            g.fillRoundedRectangle (r, rad);
        }
        g.setColour ((isMouseOverOrDragging() && isEnabled() ? accent() : line().darker (0.15f)).withMultipliedAlpha (alpha));
        g.drawRoundedRectangle (r, rad, 1.2f);
        auto t = r.reduced (10.0f, 0.0f);
        g.setColour (ink().withMultipliedAlpha (alpha));
        g.setFont (theme::font (11.5f, true));
        g.drawText ("XFADE", t, juce::Justification::centredLeft);
        g.setFont (theme::font (11.5f));
        juce::String text = juce::String (juce::roundToInt (value * 100.0)) + " %";
        if (detail)
            text << "   " << detail (value);
        g.drawText (isEnabled() ? text : juce::String ("loop off"), t, juce::Justification::centredRight);
    }

    void mouseDown (const juce::MouseEvent& e) override { setFromX (e.position.x); }
    void mouseDrag (const juce::MouseEvent& e) override { setFromX (e.position.x); }
    void mouseDoubleClick (const juce::MouseEvent&) override { setValue (0.0); }
    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails& w) override { setValue (value + (w.deltaY > 0 ? 0.01 : -0.01)); }
    void mouseEnter (const juce::MouseEvent&) override { repaint(); }
    void mouseExit (const juce::MouseEvent&) override { repaint(); }

private:
    void setFromX (float x) { setValue ((double) (x - 1.0f) / std::max (1.0, (double) getWidth() - 2.0)); }
    double value = 0.0;
};

//==============================================================================
// Waveform of one sample with draggable start / end / loop markers and the loop crossfade. The points belong to the
// sample, so every zone playing it follows.
//
//  Drag the S / E / LS / LE flags (or their lines) to move the points, the square at the top of the fade-out to set
//  the crossfade (drawn as the waveform at its played gain). Wheel zooms around the mouse, shift+wheel / trackpad
//  sideways scrolls, drag empty space to pan, double-click fits. The overview strip below jumps the view.
class ZoneEditorPanel::SampleView final : public juce::Component
{
public:
    explicit SampleView (ZoneEditorPanel& p) : page (p)
    {
        for (auto* b : { &loopButton, &continuousButton, &snapButton, &fitButton, &loopZoomButton, &playButton })
            addAndMakeVisible (*b);
        styleChip (loopButton, "Loop the sample (while the key is held, or always with CONTINUOUS)", true);
        styleChip (continuousButton, "Keep looping after the key is released (off: loop while held, then play out)", true);
        styleChip (snapButton, "Snap dragged points to the nearest zero crossing (option-drag skips it)", true);
        styleChip (fitButton, "Show the whole sample (double-click the waveform)", false);
        styleChip (loopZoomButton, "Zoom to the loop", false);
        styleChip (playButton, "Hold to hear the sample at the zone's root key", false);
        snapButton.setToggleState (true, juce::dontSendNotification);

        loopButton.onClick = [this] {
            auto pts = page.pointsOf (sampleIndex);
            pts.loop = loopButton.getToggleState();
            if (pts.loop && ! (pts.loopEnd > pts.loopStart))
            {
                pts.loopStart = pts.playStart;
                pts.loopEnd = pts.playEnd;
            }
            edit ("loop", pts);
        };
        continuousButton.onClick = [this] {
            auto pts = page.pointsOf (sampleIndex);
            pts.continuous = continuousButton.getToggleState();
            edit ("continuous", pts);
        };
        fitButton.onClick = [this] { fit(); };
        loopZoomButton.onClick = [this] {
            const auto pts = page.pointsOf (sampleIndex);
            if (pts.loopEnd > pts.loopStart)
            {
                const double len = (double) (pts.loopEnd - pts.loopStart);
                setView ((double) pts.loopStart - len * 0.1 - (double) pts.fade, len * 1.2 + (double) pts.fade);
            }
        };
        playButton.onStateChange = [this] {
            const bool down = playButton.isDown();
            if (down == playing)
                return;
            playing = down;
            if (down)
            {
                playKey = 60;
                if (page.primary >= 0 && page.primary < page.zoneCount())
                {
                    const auto& z = page.map.zones[(size_t) page.primary];
                    playKey = juce::jlimit (z.keyLo, z.keyHi, z.root);
                }
                page.auditionOn (playKey, 100);
            }
            else
                page.auditionOff (playKey);
        };

        addAndMakeVisible (fadeSlider);
        fadeSlider.setTooltip ("Loop crossfade: the end of the loop fades into the audio before the loop start, as a share of the "
                               "loop (limited by the audio before it). Drag here or the XF flag on the waveform; double-click clears");
        fadeSlider.setMouseCursor (juce::MouseCursor::LeftRightResizeCursor);
        fadeSlider.detail = [this] (double) {
            const auto* s = sample();
            const auto pts = page.pointsOf (sampleIndex);
            return s != nullptr ? seconds ((double) effectiveFade (pts) / s->sampleRate) : juce::String();
        };
        fadeSlider.onValueChange = [this] {
            auto pts = page.pointsOf (sampleIndex);
            pts.fade = juce::roundToInt (fadeSlider.getValue() * (double) std::max<std::int64_t> (0, pts.loopEnd - pts.loopStart));
            edit ("fade", pts);
        };
    }

    ~SampleView() override
    {
        if (playing)
            page.auditionOff (playKey);
    }

    // Every display frame: where the slot's voices are in the shown sample. The audio thread reports once per block;
    // in between, each line moves on at its voice's speed, and a new report only nudges it, so it glides instead of
    // stepping. Only the strips under the old and new lines are repainted.
    void tickPlayheads()
    {
        const auto* s = sample();
        std::vector<moder::SamplePlayheads::Head> reported;
        if (s != nullptr && isShowing())
            for (const auto& h : page.processor.playheads (page.slot).heads (sampleIndex))
            {
                // chunked blocks report a voice more than once: keep one per voice
                const bool dup = std::any_of (reported.begin(), reported.end(), [&] (const auto& o) {
                    return std::abs (o.position - h.position) < std::max (64.0f, std::abs (h.speed) * 0.02f); });
                if (! dup)
                    reported.push_back (h);
            }
        std::sort (reported.begin(), reported.end(), [] (const auto& a, const auto& b) { return a.position < b.position; });

        const double now = juce::Time::getMillisecondCounterHiRes() * 0.001;
        const double dt = lastTick > 0.0 ? juce::jlimit (0.0, 0.1, now - lastTick) : 0.0;
        lastTick = now;
        const auto pts = page.pointsOf (sampleIndex);
        auto wrap = [&] (double f) {
            if (pts.loop && pts.loopEnd > pts.loopStart)
                while (f >= (double) pts.loopEnd)
                    f -= (double) (pts.loopEnd - pts.loopStart);
            return f;
        };

        std::vector<Smooth> next;
        if (reported.size() == shown.size())
        {
            next = shown;
            for (size_t i = 0; i < next.size(); ++i)
            {
                auto& h = next[i];
                h.speed = reported[i].speed;
                h.position = wrap (h.position + h.speed * dt);
                double err = reported[i].position - h.position;
                const double loopLen = (double) (pts.loopEnd - pts.loopStart);
                if (pts.loop && loopLen > 0.0 && std::abs (err) > loopLen * 0.5)   // across the loop seam
                    err -= std::copysign (loopLen, err);
                if (std::abs (err) > std::max (2048.0, std::abs (h.speed) * 0.1))
                    h.position = reported[i].position;   // jumped (a new note): follow at once
                else
                    h.position = wrap (h.position + err * 0.15);
            }
        }
        else
            for (const auto& r : reported)
                next.push_back ({ (double) r.position, (double) r.speed });

        std::vector<int> xs;
        for (const auto& h : next)
            xs.push_back (juce::roundToInt (xOf (h.position)));
        std::vector<int> oxs;
        if (s != nullptr)
            for (const auto& h : next)
                oxs.push_back (overviewX (h.position));
        if (xs == shownX && oxs == shownOverviewX)
        {
            shown = std::move (next);
            return;
        }
        for (int x : shownX) repaint (x - 2, wave.getY(), 5, wave.getHeight());
        for (int x : xs) repaint (x - 2, wave.getY(), 5, wave.getHeight());
        for (int x : shownOverviewX) repaint (x - 1, overview.getY(), 3, overview.getHeight());
        for (int x : oxs) repaint (x - 1, overview.getY(), 3, overview.getHeight());
        shown = std::move (next);
        shownX = std::move (xs);
        shownOverviewX = std::move (oxs);
    }

    // Selection or sample values changed: follow the viewed sample, re-read.
    void refresh (bool force = false)
    {
        const int idx = page.viewedSample();
        const auto* buf = page.buffer (idx);
        if (force || idx != sampleIndex || buf != peakSource)
        {
            sampleIndex = idx;
            buildPeaks();
            fit();
        }
        const bool has = buf != nullptr;
        for (auto* c : std::initializer_list<juce::Component*> { &loopButton, &snapButton, &fitButton, &playButton })
            c->setEnabled (has);
        const auto pts = page.pointsOf (sampleIndex);
        const bool loops = has && pts.loop;
        loopButton.setToggleState (loops, juce::dontSendNotification);
        continuousButton.setEnabled (loops);
        continuousButton.setToggleState (loops && pts.continuous, juce::dontSendNotification);
        loopZoomButton.setEnabled (loops);
        fadeSlider.setEnabled (loops);
        const auto len = pts.loopEnd - pts.loopStart;
        fadeSlider.setValue (len > 0 ? juce::jlimit (0.0, 1.0, (double) effectiveFade (pts) / (double) len) : 0.0, juce::dontSendNotification);
        repaint();
    }

    void resized() override
    {
        auto r = getLocalBounds();
        auto top = r.removeFromTop (28);
        for (auto* b : { &loopButton, &continuousButton })
        {
            b->setBounds (top.removeFromLeft (b == &loopButton ? 62 : 104));
            top.removeFromLeft (6);
        }
        fadeSlider.setBounds (top.removeFromLeft (juce::jlimit (180, 280, top.getWidth() / 3)));
        for (auto* b : { &fitButton, &loopZoomButton, &snapButton, &playButton })
        {
            b->setBounds (top.removeFromRight (b == &loopZoomButton ? 88 : b == &snapButton ? 66 : 52));
            top.removeFromRight (6);
        }
        r.removeFromTop (6);
        overview = r.removeFromBottom (36);
        r.removeFromBottom (6);
        wave = r;
    }

    void paint (juce::Graphics& g) override
    {
        g.setColour (panelDark());
        g.fillRoundedRectangle (wave.toFloat(), 6.0f);
        g.fillRoundedRectangle (overview.toFloat(), 5.0f);
        g.setColour (line());
        g.drawRoundedRectangle (wave.toFloat().reduced (0.5f), 6.0f, 1.0f);
        g.drawRoundedRectangle (overview.toFloat().reduced (0.5f), 5.0f, 1.0f);

        const auto* s = sample();
        if (s == nullptr)
        {
            g.setColour (muted());
            g.setFont (theme::font (13.0f));
            g.drawText (sampleIndex >= 0 ? "The sample's file can't be read: " + juce::String (page.map.samples[(size_t) sampleIndex].path)
                                         : juce::String ("Select a zone or a sample to edit its points"),
                        wave.reduced (12), juce::Justification::centred, true);
            return;
        }
        const auto pts = page.pointsOf (sampleIndex);
        const auto n = (double) s->frames();
        const auto colour = sampleColour (sampleIndex);
        const bool loops = pts.loop && pts.loopEnd > pts.loopStart;
        const auto playEnd = (double) pts.playEnd;
        const auto playStart = (double) pts.playStart;

        {
            juce::Graphics::ScopedSaveState state (g);
            g.reduceClipRegion (wave.reduced (1));
            const float mid = (float) wave.getCentreY();
            const float half = (float) wave.getHeight() * 0.42f;
            g.setColour (line());
            g.drawHorizontalLine ((int) mid, (float) wave.getX(), (float) wave.getRight());
            // The crossfade is shown on the waveform itself, at the gain it plays at: the loop tail tapers toward the
            // loop end, and the audio before the loop start is drawn in the loop colour at the share it contributes.
            const double fade = loops ? (double) effectiveFade (pts) : 0.0;
            const double outFrom = (double) pts.loopEnd - fade, inFrom = (double) pts.loopStart - fade;
            const auto loopColour = colour.darker (theme::isDark ? -0.4f : 0.25f);
            const auto clip = g.getClipBounds();   // a playhead repaint only redraws its strip
            for (int x = std::max (wave.getX(), clip.getX() - 1); x < std::min (wave.getRight(), clip.getRight() + 1); ++x)
            {
                const double a = frameAt ((float) x), b = frameAt ((float) x + 1.0f);
                if (b <= 0.0 || a >= n)
                    continue;
                const auto [lo, hi] = peakRange (a, b);
                const double f = (a + b) * 0.5;
                const bool inPlay = f >= playStart && f < playEnd;
                const bool inLoop = loops && f >= (double) pts.loopStart && f < (double) pts.loopEnd;
                const float y0 = mid - hi * half, y1 = mid - lo * half + 1.0f;
                if (fade > 0.0 && inLoop && f >= outFrom)
                {
                    const float out = std::cos ((float) ((f - outFrom) / fade) * 1.5707963f);   // equal power, as played
                    g.setColour (loopColour.withAlpha (0.18f));
                    g.drawVerticalLine (x, y0, y1);
                    g.setColour (loopColour);
                    g.drawVerticalLine (x, mid - hi * out * half, mid - lo * out * half + 1.0f);
                    continue;
                }
                g.setColour (inLoop ? loopColour : inPlay ? colour.withAlpha (0.8f) : colour.withAlpha (0.25f));
                g.drawVerticalLine (x, y0, y1);
                if (fade > 0.0 && f >= inFrom && f < (double) pts.loopStart)
                {
                    const float in = std::sin ((float) ((f - inFrom) / fade) * 1.5707963f);
                    g.setColour (loopColour.withAlpha (0.85f));
                    g.drawVerticalLine (x, mid - hi * in * half, mid - lo * in * half + 1.0f);
                }
            }

            // Dim outside the play region.
            g.setColour (panelDark().withAlpha (0.55f));
            g.fillRect (juce::Rectangle<float> ((float) wave.getX(), (float) wave.getY(), xOf (playStart) - (float) wave.getX(), (float) wave.getHeight()));
            g.fillRect (juce::Rectangle<float> (xOf (playEnd), (float) wave.getY(), (float) wave.getRight() - xOf (playEnd), (float) wave.getHeight()));

            if (loops)
            {
                const float ls = xOf ((double) pts.loopStart), le = xOf ((double) pts.loopEnd);
                g.setColour (accent().withAlpha (0.07f));
                g.fillRect (juce::Rectangle<float> (ls, (float) wave.getY(), le - ls, (float) wave.getHeight()));
                const auto xfade = effectiveFade (pts);
                const bool hot = hover == Marker::fade || drag == Marker::fade;
                if (xfade > 0)
                {
                    // The two halves of the crossxfade: the loop's tail fading out and the audio before LS fading in
                    const float xo = xOf ((double) (pts.loopEnd - xfade)), xi = xOf ((double) (pts.loopStart - xfade));
                    g.setColour (accent().withAlpha (0.16f));
                    g.fillRect (juce::Rectangle<float> (xo, (float) wave.getY(), le - xo, (float) wave.getHeight()));
                    g.fillRect (juce::Rectangle<float> (xi, (float) wave.getY(), ls - xi, (float) wave.getHeight()));
                    g.setColour (accent().withAlpha (0.8f));
                    const float dash[] = { 4.0f, 3.0f };
                    for (float x : { xo, xi })
                        g.drawDashedLine ({ x, (float) wave.getY(), x, (float) wave.getBottom() }, dash, 2, 1.2f);
                    // xfade curves over the top
                    juce::Path out, in;
                    const float top = (float) wave.getY() + 22.0f, bottom = (float) wave.getBottom() - 4.0f;
                    for (int i = 0; i <= 24; ++i)
                    {
                        const float u = (float) i / 24.0f;
                        const float yo = top + (bottom - top) * (1.0f - std::cos (u * 1.5707963f));
                        const float yi = top + (bottom - top) * (1.0f - std::sin (u * 1.5707963f));
                        const float x1 = xo + (le - xo) * u, x2 = xi + (ls - xi) * u;
                        if (i == 0) { out.startNewSubPath (x1, yo); in.startNewSubPath (x2, yi); }
                        else { out.lineTo (x1, yo); in.lineTo (x2, yi); }
                    }
                    g.setColour (accent().withAlpha (0.9f));
                    g.strokePath (out, juce::PathStrokeType (1.5f));
                    g.strokePath (in, juce::PathStrokeType (1.5f));
                }
                const auto h = fadeHandle (pts);
                g.setColour (hot ? accent().darker (0.15f) : accent());
                g.fillRoundedRectangle (h, 3.0f);
                g.setColour (juce::Colours::white);
                g.setFont (theme::font (11.0f, true));
                g.drawText ("XF", h, juce::Justification::centred);
            }

            for (auto m : { Marker::start, Marker::end, Marker::loopStart, Marker::loopEnd })
            {
                if (! loops && (m == Marker::loopStart || m == Marker::loopEnd))
                    continue;
                const float x = std::round (xOf ((double) pointOf (pts, m))) + 0.5f;
                const bool hot = hover == m || drag == m;
                const auto c = (m == Marker::loopStart || m == Marker::loopEnd) ? accent() : ink();
                g.setColour (c.withAlpha (hot ? 1.0f : 0.7f));
                g.drawVerticalLine ((int) x, (float) wave.getY(), (float) wave.getBottom());
                const auto flag = flagOf (pts, m);
                g.fillRoundedRectangle (flag, 2.0f);
                g.setColour (theme::panel);
                g.setFont (theme::font (11.0f, true));
                g.drawText (nameOf (m), flag, juce::Justification::centred);
            }
        }

        // The voices playing this sample
        g.setColour (ink().withAlpha (0.9f));
        for (int x : shownX)
            if (x >= wave.getX() && x < wave.getRight())
                g.fillRect (x - 1, wave.getY() + 1, 2, wave.getHeight() - 2);

        g.setFont (theme::font (11.5f, true));
        g.setColour (ink());
        juce::String text;
        text << "START " << (juce::int64) playStart << "   END " << (juce::int64) playEnd;
        if (loops)
            text << "   LOOP START " << (juce::int64) pts.loopStart << "   LOOP END " << (juce::int64) pts.loopEnd
                 << "   LENGTH " << seconds ((double) (pts.loopEnd - pts.loopStart) / std::max (1.0, s->sampleRate))
                 << "   FADE " << (juce::int64) effectiveFade (pts);
        g.drawText (text, wave.reduced (10, 6).removeFromTop (16), juce::Justification::centredLeft);
        g.setColour (muted());
        g.setFont (theme::font (11.0f));
        g.drawText (page.sampleName (sampleIndex) + "  (" + juce::String ((juce::int64) n) + " frames)",
                    wave.reduced (10, 6).removeFromTop (16), juce::Justification::centredRight);

        const auto ov = overview.reduced (2);
        const float omid = (float) ov.getCentreY(), ohalf = (float) ov.getHeight() * 0.45f;
        g.setColour (colour.withAlpha (0.6f));
        const auto oclip = g.getClipBounds();
        for (int x = std::max (ov.getX(), oclip.getX() - 1); x < std::min (ov.getRight(), oclip.getRight() + 1); ++x)
        {
            const double a = n * (x - ov.getX()) / ov.getWidth(), b = n * (x + 1 - ov.getX()) / ov.getWidth();
            const auto [lo, hi] = peakRange (a, b);
            g.drawVerticalLine (x, omid - hi * ohalf, omid - lo * ohalf + 1.0f);
        }
        const float vx0 = (float) ov.getX() + (float) (viewStart / n) * (float) ov.getWidth();
        const float vx1 = (float) ov.getX() + (float) ((viewStart + viewLen) / n) * (float) ov.getWidth();
        g.setColour (ink().withAlpha (0.08f));
        g.fillRect (juce::Rectangle<float> (vx0, (float) ov.getY(), std::max (2.0f, vx1 - vx0), (float) ov.getHeight()));
        g.setColour (ink().withAlpha (0.9f));
        for (int x : shownOverviewX)
            g.drawVerticalLine (x, (float) ov.getY(), (float) ov.getBottom());
        g.setColour (ink().withAlpha (0.4f));
        g.drawRect (juce::Rectangle<float> (vx0, (float) ov.getY(), std::max (2.0f, vx1 - vx0), (float) ov.getHeight()), 1.0f);
    }

    void mouseMove (const juce::MouseEvent& e) override
    {
        const auto m = hitTestMarker (e.position);
        if (m != hover)
        {
            hover = m;
            repaint();
        }
        setMouseCursor (m != Marker::none ? juce::MouseCursor::LeftRightResizeCursor
                        : overview.contains (e.getPosition()) ? juce::MouseCursor::PointingHandCursor
                                                              : juce::MouseCursor::NormalCursor);
    }

    void mouseExit (const juce::MouseEvent&) override
    {
        hover = Marker::none;
        page.showReadout ({});
        repaint();
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        page.grabKeyboardFocus();
        drag = hitTestMarker (e.position);
        panFrom = viewStart;
        inOverview = drag == Marker::none && overview.contains (e.getPosition());
        if (inOverview)
            centreOverviewAt (e.position.x);
    }

    void mouseDrag (const juce::MouseEvent& e) override
    {
        const auto* s = sample();
        if (s == nullptr)
            return;
        if (inOverview)
        {
            centreOverviewAt (e.position.x);
            return;
        }
        if (drag == Marker::none)
        {
            if (wave.contains (e.getMouseDownPosition()))
                setView (panFrom - (double) e.getDistanceFromDragStartX() * viewLen / std::max (1, wave.getWidth()), viewLen);
            return;
        }
        auto f = (std::int64_t) std::llround (frameAt (e.position.x));
        if (drag != Marker::fade && snapButton.getToggleState() && ! e.mods.isAltDown())
            f = zeroCrossingNear (*s, f);
        const auto n = (std::int64_t) s->frames();
        auto x = page.pointsOf (sampleIndex);
        switch (drag)
        {
            case Marker::start: x.playStart = std::clamp<std::int64_t> (f, 0, x.playEnd - 1); break;
            case Marker::end: x.playEnd = std::clamp<std::int64_t> (f, x.playStart + 1, n); break;
            case Marker::loopStart: x.loopStart = std::clamp<std::int64_t> (f, x.playStart, x.loopEnd - 1); break;
            case Marker::loopEnd: x.loopEnd = std::clamp<std::int64_t> (f, x.loopStart + 1, x.playEnd); break;
            case Marker::fade: x.fade = std::clamp<std::int64_t> (x.loopEnd - f, 0, fadeLimit (x)); break;
            case Marker::none: break;
        }
        if (drag == Marker::start || drag == Marker::end)
        {
            // The loop stays inside the play region
            x.loopStart = std::clamp (x.loopStart, x.playStart, x.playEnd - 1);
            x.loopEnd = std::clamp (x.loopEnd, x.loopStart + 1, x.playEnd);
        }
        if (drag != Marker::fade)
            x.fade = std::min (x.fade, fadeLimit (x));
        edit ("marker" + juce::String ((int) drag), x);
        page.showReadout (nameOf (drag) + juce::String ("  ") + juce::String ((juce::int64) pointOf (page.pointsOf (sampleIndex), drag)));
    }

    void mouseUp (const juce::MouseEvent&) override
    {
        drag = Marker::none;
        inOverview = false;
        page.showReadout ({});
        repaint();
    }

    void mouseDoubleClick (const juce::MouseEvent& e) override
    {
        if (wave.contains (e.getPosition()) && hitTestMarker (e.position) == Marker::none)
            fit();
    }

    void mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& w) override
    {
        if (sample() == nullptr)
            return;
        const bool sideways = e.mods.isShiftDown() || std::abs (w.deltaX) > std::abs (w.deltaY);
        if (sideways)
        {
            const float d = std::abs (w.deltaX) > std::abs (w.deltaY) ? w.deltaX : w.deltaY;
            setView (viewStart - (double) d * viewLen * 0.5, viewLen);
        }
        else
            zoomAround (e.position.x, w.deltaY > 0 ? 0.8 : 1.25);
    }

    void mouseMagnify (const juce::MouseEvent& e, float scale) override
    {
        if (scale > 0.0f)
            zoomAround (e.position.x, 1.0 / (double) scale);
    }

private:
    enum class Marker { none, start, end, loopStart, loopEnd, fade };

    const moder::SampleBuffer* sample() const { return page.buffer (sampleIndex); }

    void edit (const juce::String& tag, const Points& pts)
    {
        if (sample() != nullptr)
            page.setPoints (sampleIndex, pts, tag);
    }

    static const char* nameOf (Marker m)
    {
        switch (m)
        {
            case Marker::start: return "S";
            case Marker::end: return "E";
            case Marker::loopStart: return "LS";
            case Marker::loopEnd: return "LE";
            case Marker::fade: return "XFADE";
            case Marker::none: break;
        }
        return "";
    }

    // The crossfade needs audio before the loop start (inside the play region) and can't exceed the loop.
    static std::int64_t fadeLimit (const Points& p)
    {
        return std::max<std::int64_t> (0, std::min (p.loopEnd - p.loopStart, p.loopStart - p.playStart));
    }
    static std::int64_t effectiveFade (const Points& p) { return std::clamp<std::int64_t> (p.fade, 0, fadeLimit (p)); }

    static std::int64_t pointOf (const Points& p, Marker m)
    {
        switch (m)
        {
            case Marker::start: return p.playStart;
            case Marker::end: return p.playEnd;
            case Marker::loopStart: return p.loopStart;
            case Marker::loopEnd: return p.loopEnd;
            case Marker::fade: return p.loopEnd - effectiveFade (p);
            case Marker::none: break;
        }
        return 0;
    }

    // Flags: S / E on the bottom row, LS / LE one row up; start-type flags hang right of their line, end-type left.
    juce::Rectangle<float> flagOf (const Points& p, Marker m) const
    {
        const float x = std::round (xOf ((double) pointOf (p, m)));
        const bool loopFlag = m == Marker::loopStart || m == Marker::loopEnd;
        const float w = loopFlag ? 22.0f : 18.0f, h = 18.0f;
        const float y = (float) wave.getBottom() - h - 2.0f - (loopFlag ? h + 6.0f : 0.0f);
        const bool right = m == Marker::start || m == Marker::loopStart;
        return { right ? x + 1.0f : x - w, y, w, h };
    }

    juce::Rectangle<float> fadeHandle (const Points& p) const
    {
        const float x = xOf ((double) pointOf (p, Marker::fade));
        return { x - 26.0f, (float) wave.getY() + 24.0f, 26.0f, 18.0f };   // hangs left of where the fade starts
    }

    Marker hitTestMarker (juce::Point<float> p) const
    {
        if (sample() == nullptr || ! wave.toFloat().contains (p))
            return Marker::none;
        const auto pts = page.pointsOf (sampleIndex);
        const bool loops = pts.loop && pts.loopEnd > pts.loopStart;
        if (loops && fadeHandle (pts).expanded (3.0f).contains (p))
            return Marker::fade;
        std::vector<Marker> ms { Marker::start, Marker::end };
        if (loops)
            ms.insert (ms.begin(), { Marker::loopStart, Marker::loopEnd });
        for (auto m : ms)
            if (flagOf (pts, m).contains (p))
                return m;
        Marker best = Marker::none;
        float bestD = 5.0f;
        for (auto m : ms)
            if (const float d = std::abs (xOf ((double) pointOf (pts, m)) - p.x); d < bestD)
            {
                bestD = d;
                best = m;
            }
        return best;
    }

    static std::int64_t zeroCrossingNear (const moder::SampleBuffer& s, std::int64_t f)
    {
        const auto n = (std::int64_t) s.frames();
        auto crosses = [&] (std::int64_t i) { return i > 0 && i < n && (s.left[(size_t) i - 1] < 0.0f) != (s.left[(size_t) i] < 0.0f); };
        for (std::int64_t d = 0; d < 2000; ++d)
        {
            if (crosses (f - d)) return f - d;
            if (crosses (f + d)) return f + d;
        }
        return f;
    }

    // --- View ------------------------------------------------------------------
    float xOf (double frame) const { return (float) wave.getX() + (float) ((frame - viewStart) / viewLen) * (float) wave.getWidth(); }
    double frameAt (float x) const { return viewStart + (double) (x - (float) wave.getX()) / std::max (1, wave.getWidth()) * viewLen; }
    void setView (double start, double len)
    {
        const auto* s = sample();
        const double n = s != nullptr ? (double) s->frames() : 1.0;
        viewLen = juce::jlimit (std::min (n, 32.0), n, len);
        viewStart = juce::jlimit (0.0, std::max (0.0, n - viewLen), start);
        repaint();
    }
    void fit() { setView (0.0, 1e18); }
    void zoomAround (float x, double factor)
    {
        const double f = frameAt (x);
        setView (f - (f - viewStart) * factor, viewLen * factor);
    }
    void centreOverviewAt (float x)
    {
        const auto* s = sample();
        if (s == nullptr)
            return;
        const auto ov = overview.reduced (2);
        const double f = (double) (x - (float) ov.getX()) / std::max (1, ov.getWidth()) * (double) s->frames();
        setView (f - viewLen * 0.5, viewLen);
    }

    // --- Peaks: min / max per block of kBlock frames (both channels), so zoomed-out drawing doesn't read every frame.
    static constexpr int kBlock = 256;
    void buildPeaks()
    {
        blockLo.clear();
        blockHi.clear();
        const auto* s = sample();
        peakSource = s;
        if (s == nullptr)
            return;
        const auto n = (size_t) s->frames();
        const size_t blocks = (n + kBlock - 1) / kBlock;
        blockLo.assign (blocks, 0.0f);
        blockHi.assign (blocks, 0.0f);
        for (size_t b = 0; b < blocks; ++b)
        {
            float lo = 1.0f, hi = -1.0f;
            for (size_t i = b * kBlock; i < std::min (n, (b + 1) * kBlock); ++i)
            {
                lo = std::min (lo, s->left[i]);
                hi = std::max (hi, s->left[i]);
                if (s->stereo())
                {
                    lo = std::min (lo, s->right[i]);
                    hi = std::max (hi, s->right[i]);
                }
            }
            blockLo[b] = lo;
            blockHi[b] = hi;
        }
    }

    std::pair<float, float> peakRange (double a, double b) const
    {
        const auto* s = sample();
        if (s == nullptr || s->frames() == 0)
            return { 0.0f, 0.0f };
        const auto n = (std::int64_t) s->frames();
        auto i0 = std::clamp<std::int64_t> ((std::int64_t) std::floor (a), 0, n - 1);
        auto i1 = std::clamp<std::int64_t> ((std::int64_t) std::ceil (b), i0 + 1, n);
        float lo = 1.0f, hi = -1.0f;
        if (i1 - i0 >= 2 * kBlock && ! blockLo.empty())
        {
            for (auto k = i0 / kBlock; k <= (i1 - 1) / kBlock && k < (std::int64_t) blockLo.size(); ++k)
            {
                lo = std::min (lo, blockLo[(size_t) k]);
                hi = std::max (hi, blockHi[(size_t) k]);
            }
        }
        else
        {
            for (auto i = std::max<std::int64_t> (0, i0 - 1); i < i1; ++i)   // zoomed in: join the previous frame too
            {
                lo = std::min (lo, s->left[(size_t) i]);
                hi = std::max (hi, s->left[(size_t) i]);
                if (s->stereo())
                {
                    lo = std::min (lo, s->right[(size_t) i]);
                    hi = std::max (hi, s->right[(size_t) i]);
                }
            }
        }
        return { lo, hi };
    }

    ZoneEditorPanel& page;
    int sampleIndex = -1;
    const moder::SampleBuffer* peakSource = nullptr;
    std::vector<float> blockLo, blockHi;
    double viewStart = 0.0, viewLen = 1.0, panFrom = 0.0;
    juce::Rectangle<int> wave, overview;
    Marker hover = Marker::none, drag = Marker::none;
    bool inOverview = false, playing = false;
    int playKey = 60;

    juce::TextButton loopButton { "LOOP" }, continuousButton { "CONTINUOUS" }, snapButton { "SNAP 0" },
                     fitButton { "FIT" }, loopZoomButton { "ZOOM LOOP" }, playButton { "PLAY" };
    FadeBar fadeSlider;
    struct Smooth { double position, speed; };
    std::vector<Smooth> shown;          // the lines as drawn (extrapolated between reports)
    std::vector<int> shownX, shownOverviewX;
    double lastTick = 0.0;
    juce::VBlankAttachment vblank { this, [this] { tickPlayheads(); } };

    int overviewX (double frame) const
    {
        const auto* s = sample();
        const auto ov = overview.reduced (2);
        return s != nullptr && s->frames() > 0 ? ov.getX() + (int) (frame / (double) s->frames() * ov.getWidth()) : ov.getX();
    }
};

//==============================================================================
ZoneEditorPanel::ZoneEditorPanel (ModerProcessor& p, int slotKey)
    : processor (p), slot (slotKey)
{
    if (auto m = processor.zoneMap (slot))
        map = std::move (*m);
    buffers.assign (map.samples.size(), nullptr);
    tried.assign (map.samples.size(), false);

    zoneMap = std::make_unique<ZoneMap> (*this);
    sampleList = std::make_unique<SampleList> (*this);
    sampleView = std::make_unique<SampleView> (*this);
    addAndMakeVisible (*zoneMap);
    addChildComponent (*sampleView);
    addAndMakeVisible (*sampleList);
    addAndMakeVisible (closeButton);
    closeButton.onClick = [this] { close(); };

    auto styleLabel = [this] (juce::Label& l, float size, bool bold, juce::Colour c) {
        addAndMakeVisible (l);
        l.setFont (theme::font (size, bold));
        l.setColour (juce::Label::textColourId, c);
        l.setJustificationType (juce::Justification::topLeft);
        l.setInterceptsMouseClicks (false, false);
    };
    styleLabel (title, 16.0f, true, ink());
    styleLabel (subtitle, 11.5f, false, muted());
    styleLabel (sampleInfo, 11.5f, false, muted());
    styleLabel (hint, 11.5f, false, muted());
    hint.setJustificationType (juce::Justification::centredLeft);
    setupInspector();
    setWantsKeyboardFocus (true);

    selected.clear();
    primary = zoneCount() > 0 ? 0 : -1;
    if (primary >= 0)
        selected.insert (primary);
    refreshSamples();
    zoneMap->fitToZones();
    refreshInspector();
    sampleView->refresh (true);
    showReadout ({});
    startTimerHz (30);
}

ZoneEditorPanel::~ZoneEditorPanel()
{
    stopTimer();
    zoneMap->stopAudition();
    for (int k : std::set<int> (auditioning))
        auditionOff (k);
    sampleList->setModel (nullptr);
}

void ZoneEditorPanel::opened() { grabKeyboardFocus(); }

void ZoneEditorPanel::showReadout (const juce::String& text)
{
    static const char* const kMapHint = "Drag zones to move, edges to resize  /  shift-click adds, drag empty space to select  /  "
                                        "option-click or the keys to audition  /  drop samples from the list (or audio files) to add zones";
    const auto shown = text.isNotEmpty() ? text
                     : sampleMode ? juce::String ("Drag S / E / LS / LE to set the points, the XF flag (or the XFADE bar) for the loop crossfade  /  "
                                                  "wheel zooms, drag pans  /  points belong to the sample: every zone playing it follows")
                                  : juce::String (kMapHint);
    if (hint.getText() == shown)
        return;
    hint.setFont (theme::font (text.isEmpty() ? 11.5f : 12.0f, text.isNotEmpty()));
    hint.setColour (juce::Label::textColourId, text.isEmpty() ? muted() : ink());
    hint.setText (shown, juce::dontSendNotification);
}

void ZoneEditorPanel::setupInspector()
{
    addAndMakeVisible (sampleBox);
    sampleBox.setTooltip ("Sample played by the selected zones");
    sampleBox.onChange = [this] {
        const int s = sampleBox.getSelectedId() - 1;
        if (s >= 0)
            editSelection ("sample", [s] (Zone& z) { z.sample = s; });
    };

    const std::array<const char*, 5> rangeNames { "ROOT", "KEY LO", "KEY HI", "VEL LO", "VEL HI" };
    for (size_t i = 0; i < rangeSliders.size(); ++i)
    {
        auto& s = rangeSliders[i];
        addAndMakeVisible (s);
        addAndMakeVisible (rangeLabels[i]);
        s.setSliderStyle (juce::Slider::IncDecButtons);
        s.setIncDecButtonsMode (juce::Slider::incDecButtonsDraggable_Vertical);
        s.setTextBoxStyle (juce::Slider::TextBoxLeft, false, 56, 24);
        s.setRange (i < 3 ? 0.0 : 1.0, 127.0, 1.0);
        s.setColour (juce::Slider::textBoxTextColourId, ink());
        s.setColour (juce::Slider::textBoxBackgroundColourId, panelDark());
        s.setColour (juce::Slider::textBoxOutlineColourId, line());
        if (i < 3)
        {
            s.textFromValueFunction = [] (double v) { return noteName (juce::roundToInt (v)); };
            s.valueFromTextFunction = [] (const juce::String& t) {
                for (int n = 0; n < 128; ++n)
                    if (noteName (n).equalsIgnoreCase (t.trim())) return (double) n;
                return t.getDoubleValue();
            };
        }
        s.updateText();   // a value that never changes (0) would keep the plain number
        rangeLabels[i].setText (rangeNames[i], juce::dontSendNotification);
        rangeLabels[i].setFont (theme::font (11.0f, true));
        rangeLabels[i].setColour (juce::Label::textColourId, muted());
        s.onValueChange = [this, i, &s] {
            const int v = juce::roundToInt (s.getValue());
            editSelection ("range" + juce::String ((int) i), [i, v] (Zone& z) {
                switch (i)
                {
                    case 0: z.root = v; break;
                    case 1: z.keyLo = v; z.keyHi = std::max (z.keyHi, v); break;
                    case 2: z.keyHi = v; z.keyLo = std::min (z.keyLo, v); break;
                    case 3: z.velLo = v; z.velHi = std::max (z.velHi, v); break;
                    default: z.velHi = v; z.velLo = std::min (z.velLo, v); break;
                }
            });
        };
    }
    rangeSliders[0].setTooltip ("Root: the key at which the sample plays at its recorded pitch");

    const std::array<const char*, 5> outNames { "TUNE", "LEVEL", "PAN", "KEYTRK", "VEL" };
    struct Spec { double lo, hi, step, reset; const char* suffix; const char* tip; };
    const std::array<Spec, 5> spec { {
        { -1200.0, 1200.0, 1.0, 0.0, " ct", "Fine / coarse tune in cents; double-click resets" },
        { -48.0, 12.0, 0.1, 0.0, " dB", "Zone level in dB; double-click resets" },
        { -1.0, 1.0, 0.01, 0.0, "", "Zone pan (balance for stereo samples); double-click centres" },
        { 0.0, 200.0, 1.0, 100.0, " %", "Key tracking: 100 % follows the keys, 0 % plays every key at the root pitch" },
        { 0.0, 100.0, 1.0, 0.0, " %", "Velocity to level (SFZ amp_veltrack); 0 % leaves velocity to the oscillator's envelope" },
    } };
    for (size_t i = 0; i < outSliders.size(); ++i)
    {
        auto& s = outSliders[i];
        addAndMakeVisible (s);
        addAndMakeVisible (outLabels[i]);
        s.setSliderStyle (juce::Slider::LinearBar);
        s.setRange (spec[i].lo, spec[i].hi, spec[i].step);
        s.setTextValueSuffix (spec[i].suffix);
        s.setDoubleClickReturnValue (true, spec[i].reset);
        s.setTooltip (spec[i].tip);
        s.setColour (juce::Slider::trackColourId, accent().withAlpha (0.35f));
        s.setColour (juce::Slider::backgroundColourId, panelDark());
        s.setColour (juce::Slider::textBoxOutlineColourId, line());
        s.setColour (juce::Slider::textBoxTextColourId, ink());
        outLabels[i].setText (outNames[i], juce::dontSendNotification);
        outLabels[i].setFont (theme::font (11.0f, true));
        outLabels[i].setColour (juce::Label::textColourId, muted());
        s.onValueChange = [this, i, &s] {
            const auto v = (float) s.getValue();
            editSelection ("out" + juce::String ((int) i), [i, v] (Zone& z) {
                switch (i)
                {
                    case 0: z.tuneCents = v; break;
                    case 1: z.gainDb = v; break;
                    case 2: z.pan = v; break;
                    case 3: z.keyTrack = v / 100.0f; break;
                    default: z.velTrack = v / 100.0f; break;
                }
            });
        };
    }

    auto setupButton = [this] (juce::TextButton& b, const juce::String& tip, std::function<void()> action) {
        addAndMakeVisible (b);
        styleChip (b, tip, false);
        b.onClick = std::move (action);
    };
    setupButton (addButton, "Add a zone for the sample picked in the list (or drag the sample onto the keys)",
                 [this] { addZone (std::max (0, focusSample), primary >= 0 ? map.zones[(size_t) primary].root : 60); });
    setupButton (duplicateButton, "Duplicate the selection next to itself (cmd+D)", [this] { duplicateSelection(); });
    setupButton (deleteButton, "Delete the selected zones (delete)", [this] { deleteSelection(); });
    setupButton (splitVelButton, "Split each selected zone into a soft and a hard half", [this] { splitVelocity(); });
    setupButton (splitKeyButton, "Split each selected zone into a lower and an upper key half", [this] { splitKeys(); });
    setupButton (saveWavButton, "Save the sample the primary zone plays as a WAV file (with its loop and root)", [this] { saveSampleWav(); });
    setupButton (undoButton, "Undo (cmd+Z)", [this] { undo(); });
    setupButton (redoButton, "Redo (cmd+shift+Z)", [this] { redo(); });
    setupButton (viewButton, "Switch between the key / velocity map and the sample's start, end and loop points",
                 [this] { setSampleMode (! sampleMode); });
    setupButton (fitButton, "Zoom to the mapped keys", [this] { zoneMap->fitToZones(); });
    setupButton (allKeysButton, "Show all 128 keys", [this] { zoneMap->setView (0, 127); });
    setupButton (addSamplesButton, "Add audio files as samples, each with a zone (or drop them on the editor)", [this] {
        fileChooser = std::make_unique<juce::FileChooser> ("Add samples", ModerProcessor::multisampleRoot(), "*.wav;*.wave;*.aif;*.aiff;*.flac;*.ogg");
        juce::Component::SafePointer<ZoneEditorPanel> safe (this);
        fileChooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles
                                      | juce::FileBrowserComponent::canSelectMultipleItems,
                                  [safe] (const juce::FileChooser& fc) {
                                      if (safe == nullptr || fc.getResults().isEmpty())
                                          return;
                                      const auto problems = safe->importSamples (fc.getResults(), 60);
                                      if (! problems.isEmpty())
                                          safe->showReadout (problems.joinIntoString ("; "));
                                  });
    });
}

// --- Data ------------------------------------------------------------------------
const moder::SampleBuffer* ZoneEditorPanel::buffer (int sample) const
{
    if (sample < 0 || sample >= (int) map.samples.size())
        return nullptr;
    const auto i = (size_t) sample;
    if (buffers.size() != map.samples.size())
    {
        buffers.resize (map.samples.size());
        tried.resize (map.samples.size(), false);
    }
    if (! tried[i])
    {
        tried[i] = true;
        std::string error;
        buffers[i] = processor.sampleBuffer (juce::String (map.samples[i].path), error);
    }
    return buffers[i].get();
}

juce::String ZoneEditorPanel::sampleName (int sample) const
{
    if (sample < 0 || sample >= (int) map.samples.size())
        return {};
    const juce::String path (map.samples[(size_t) sample].path);
    return path.fromLastOccurrenceOf ("/", false, false).upToLastOccurrenceOf (".", false, false);
}

ZoneEditorPanel::Points ZoneEditorPanel::pointsOf (int sample) const
{
    Points p;
    const auto* buf = buffer (sample);
    if (buf == nullptr || buf->frames() == 0)
        return p;
    const auto& s = map.samples[(size_t) sample];
    const std::int64_t n = buf->frames();
    p.playStart = std::clamp<std::int64_t> (s.start, 0, n - 1);
    p.playEnd = s.end < 0 ? n : std::clamp<std::int64_t> ((std::int64_t) s.end + 1, p.playStart + 1, n);
    p.loopStart = std::clamp<std::int64_t> (s.loopStart, p.playStart, p.playEnd - 1);
    p.loopEnd = s.loopEnd < 0 ? p.playEnd : std::clamp<std::int64_t> ((std::int64_t) s.loopEnd + 1, p.loopStart + 1, p.playEnd);
    p.fade = (std::int64_t) std::llround ((double) s.crossfade * buf->sampleRate);
    p.loop = s.loops();
    p.continuous = s.loop == moder::SampleLoop::Continuous;
    return p;
}

void ZoneEditorPanel::setPoints (int sample, const Points& p, const juce::String& tag)
{
    const auto* buf = buffer (sample);
    if (buf == nullptr)
        return;
    auto s = map.samples[(size_t) sample];
    const std::int64_t n = buf->frames();
    s.start = (int) p.playStart;
    s.end = p.playEnd >= n ? -1 : (int) p.playEnd - 1;
    s.loopStart = (int) p.loopStart;
    s.loopEnd = p.loopEnd >= p.playEnd && s.end < 0 ? -1 : (int) p.loopEnd - 1;
    s.crossfade = (float) ((double) std::max<std::int64_t> (0, p.fade) / buf->sampleRate);
    s.loop = p.loop ? (p.continuous ? moder::SampleLoop::Continuous : moder::SampleLoop::Sustain)
                    : (s.loop == moder::SampleLoop::OneShot ? moder::SampleLoop::OneShot : moder::SampleLoop::None);
    if (s == map.samples[(size_t) sample])
        return;
    checkpoint ("sample" + juce::String (sample) + ":" + tag);
    map.samples[(size_t) sample] = s;
    commit();
}

void ZoneEditorPanel::refreshSamples()
{
    sampleList->updateContent();
    sampleList->repaint();
    sampleBox.clear (juce::dontSendNotification);
    for (int i = 0; i < (int) map.samples.size(); ++i)
        sampleBox.addItem (juce::String (i) + "  " + sampleName (i), i + 1);
}

// --- Selection & undo ------------------------------------------------------------
void ZoneEditorPanel::setSelection (std::set<int> zones, int primaryZone)
{
    listPickNewer = false;
    const int n = zoneCount();
    for (auto it = zones.begin(); it != zones.end();)
        it = (*it < 0 || *it >= n) ? zones.erase (it) : std::next (it);
    if (zones.count (primaryZone) == 0)
        primaryZone = zones.empty() ? -1 : *zones.begin();
    selected = std::move (zones);
    primary = primaryZone;
    zoneMap->repaint();
    refreshInspector();
}

void ZoneEditorPanel::pruneSelection()
{
    const int n = zoneCount();
    for (auto it = selected.begin(); it != selected.end();)
        it = *it >= n ? selected.erase (it) : std::next (it);
    if (primary >= n || (primary >= 0 && selected.count (primary) == 0))
        primary = selected.empty() ? -1 : *selected.begin();
}

void ZoneEditorPanel::checkpoint (const juce::String& tag)
{
    const auto now = juce::Time::getMillisecondCounter();
    if (tag.isNotEmpty() && tag == lastTag && now - lastTagTime < 1500)
    {
        lastTagTime = now;
        return;   // the same control still moving: one undo step
    }
    lastTag = tag;
    lastTagTime = now;
    undoStack.push_back ({ map, selected, primary });
    if (undoStack.size() > 200)
        undoStack.erase (undoStack.begin());
    redoStack.clear();
}

void ZoneEditorPanel::commit()
{
    if (buffers.size() != map.samples.size())
    {
        buffers.resize (map.samples.size());
        tried.resize (map.samples.size(), false);
    }
    processor.setZoneMap (slot, map);
    pruneSelection();
    zoneMap->repaint();
    sampleList->repaint();
    refreshInspector();
}

void ZoneEditorPanel::undo()
{
    if (undoStack.empty())
        return;
    redoStack.push_back ({ map, selected, primary });
    auto s = std::move (undoStack.back());
    undoStack.pop_back();
    lastTag = {};
    const bool samplesChanged = s.map.samples.size() != map.samples.size();
    map = std::move (s.map);
    commit();
    if (samplesChanged)
        refreshSamples();
    setSelection (s.selected, s.primary);
}

void ZoneEditorPanel::redo()
{
    if (redoStack.empty())
        return;
    undoStack.push_back ({ map, selected, primary });
    auto s = std::move (redoStack.back());
    redoStack.pop_back();
    lastTag = {};
    const bool samplesChanged = s.map.samples.size() != map.samples.size();
    map = std::move (s.map);
    commit();
    if (samplesChanged)
        refreshSamples();
    setSelection (s.selected, s.primary);
}

int ZoneEditorPanel::viewedSample() const
{
    const auto valid = [&] (int i) { return i >= 0 && i < (int) map.samples.size(); };
    const int zoneSample = primary >= 0 && primary < zoneCount() ? map.zones[(size_t) primary].sample : -1;
    if (listPickNewer && valid (focusSample))
        return focusSample;
    if (valid (zoneSample))
        return zoneSample;
    return valid (focusSample) ? focusSample : -1;
}

void ZoneEditorPanel::setSampleMode (bool on)
{
    sampleMode = on;
    viewButton.setButtonText (on ? "ZONES" : "SAMPLE");
    zoneMap->setVisible (! on);
    sampleView->setVisible (on);
    fitButton.setVisible (! on);
    allKeysButton.setVisible (! on);
    if (on)
        sampleView->refresh();
    showReadout ({});
    repaint();
}

// --- Editing ------------------------------------------------------------------------
void ZoneEditorPanel::editSelection (const juce::String& tag, const std::function<void (Zone&)>& change)
{
    if (selected.empty())
        return;
    checkpoint (tag);
    for (int i : selected)
        if (i < zoneCount())
            change (map.zones[(size_t) i]);
    commit();
}

Zone ZoneEditorPanel::templateZone() const
{
    // New zones take the sound of the selected zone (or the first one); mapping is set by the caller.
    if (primary >= 0 && primary < zoneCount())
        return map.zones[(size_t) primary];
    if (! map.zones.empty())
        return map.zones.front();
    return {};
}

void ZoneEditorPanel::addZone (int sample, int key)
{
    if (sample < 0 || sample >= (int) map.samples.size())
        return;
    checkpoint();
    auto z = templateZone();
    z.sample = sample;
    z.keyLo = z.keyHi = z.root = juce::jlimit (0, 127, key);
    z.velLo = 1;
    z.velHi = 127;
    z.tuneCents = 0.0f;
    map.zones.push_back (z);
    commit();
    const int index = zoneCount() - 1;
    setSelection ({ index }, index);
}

juce::StringArray ZoneEditorPanel::importSamples (const juce::Array<juce::File>& files, int defaultRoot)
{
    juce::StringArray problems;
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    std::vector<moder::MapSample> added;
    std::vector<int> roots;
    auto sorted = files;
    sorted.sort();
    for (const auto& f : sorted)
    {
        // The metadata (loop, root) comes from the reader; the audio from the processor's shared cache.
        std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (f));
        std::string error;
        const auto stored = ModerProcessor::storedPath (f);
        if (reader == nullptr || processor.sampleBuffer (stored, error) == nullptr)
        {
            problems.add (f.getFileName() + ": " + (reader == nullptr ? juce::String ("not a readable audio file") : juce::String (error)));
            continue;
        }
        moder::MapSample s;
        s.path = stored.toStdString();
        const auto& md = reader->metadataValues;
        if (md.getValue ("NumSampleLoops", "0").getIntValue() > 0)   // WAV smpl chunk: inclusive end
        {
            const int ls = md.getValue ("Loop0Start", "-1").getIntValue(), le = md.getValue ("Loop0End", "-1").getIntValue();
            if (ls >= 0 && le > ls && le < (int) reader->lengthInSamples)
            {
                s.loop = moder::SampleLoop::Continuous;
                s.loopStart = ls;
                s.loopEnd = le;
            }
        }
        const int named = noteFromName (f.getFileNameWithoutExtension());
        int unity = md.containsKey ("MidiUnityNote") ? md.getValue ("MidiUnityNote", "-1").getIntValue() : -1;
        if (unity < 0 || unity > 127 || (unity == 60 && named >= 0))
            unity = -1;
        roots.push_back (unity >= 0 ? unity : named);
        added.push_back (std::move (s));
    }
    if (added.empty())
        return problems;

    checkpoint();
    const int first = (int) map.samples.size();
    for (auto& s : added)
        map.samples.push_back (std::move (s));
    auto templ = templateZone();
    templ.tuneCents = 0.0f;
    std::set<int> newZones;
    for (const auto& z : mapZones (roots, first, defaultRoot, templ))
    {
        newZones.insert (zoneCount());
        map.zones.push_back (z);
    }
    commit();
    refreshSamples();
    setSelection (newZones, *newZones.begin());
    zoneMap->fitToZones();
    return problems;
}

bool ZoneEditorPanel::isInterestedInFileDrag (const juce::StringArray& files)
{
    return std::any_of (files.begin(), files.end(), [] (const juce::String& f) { return isAudioFile (juce::File (f)); });
}

void ZoneEditorPanel::filesDropped (const juce::StringArray& files, int x, int y)
{
    juce::Array<juce::File> audio;
    for (const auto& f : files)
        if (isAudioFile (juce::File (f)))
            audio.add (juce::File (f));
    const auto p = zoneMap->getLocalPoint (this, juce::Point<int> (x, y)).toFloat();
    const int key = ! sampleMode && zoneMap->grid().expanded (0.0f, 60.0f).contains (p) ? zoneMap->keyAt (p.x) : 60;
    const auto problems = importSamples (audio, key);
    if (! problems.isEmpty())
        showReadout (problems.joinIntoString ("; "));
}

void ZoneEditorPanel::duplicateSelection()
{
    if (selected.empty())
        return;
    checkpoint();
    // Shift the copies by the selection's key span so they land beside it.
    int lo = 127, hi = 0;
    for (int i : selected) { lo = std::min (lo, map.zones[(size_t) i].keyLo); hi = std::max (hi, map.zones[(size_t) i].keyHi); }
    int shift = hi - lo + 1;
    if (hi + shift > 127) shift = lo - shift >= 0 ? -shift : 0;
    std::set<int> copies;
    for (int i : std::set<int> (selected))
    {
        auto z = map.zones[(size_t) i];
        z.keyLo += shift; z.keyHi += shift;
        z.root = juce::jlimit (0, 127, z.root + shift);
        map.zones.push_back (z);
        copies.insert (zoneCount() - 1);
    }
    commit();
    setSelection (copies, *copies.rbegin());
}

void ZoneEditorPanel::deleteSelection()
{
    if (selected.empty())
        return;
    checkpoint();
    const auto sel = selected;
    for (auto it = sel.rbegin(); it != sel.rend(); ++it)
        if (*it < zoneCount())
            map.zones.erase (map.zones.begin() + *it);
    commit();
    const int next = std::min (*sel.begin(), zoneCount() - 1);
    setSelection (next >= 0 ? std::set<int> { next } : std::set<int> {}, next);
}

void ZoneEditorPanel::splitVelocity()
{
    if (selected.empty())
        return;
    checkpoint();
    std::set<int> result;
    for (int i : std::set<int> (selected))
    {
        auto& z = map.zones[(size_t) i];
        result.insert (i);
        if (z.velHi <= z.velLo)
            continue;
        const int mid = (z.velLo + z.velHi) / 2;
        auto upper = z;
        z.velHi = mid;
        upper.velLo = mid + 1;
        map.zones.push_back (upper);
        result.insert (zoneCount() - 1);
    }
    commit();
    setSelection (result, primary);
}

void ZoneEditorPanel::splitKeys()
{
    if (selected.empty())
        return;
    checkpoint();
    std::set<int> result;
    for (int i : std::set<int> (selected))
    {
        auto& z = map.zones[(size_t) i];
        result.insert (i);
        if (z.keyHi <= z.keyLo)
            continue;
        const int mid = (z.keyLo + z.keyHi) / 2;
        auto upper = z;
        z.keyHi = mid;
        upper.keyLo = mid + 1;
        map.zones.push_back (upper);
        result.insert (zoneCount() - 1);
    }
    commit();
    setSelection (result, primary);
}

void ZoneEditorPanel::nudge (int keys, int velocity)
{
    if (selected.empty())
        return;
    for (int i : selected)
    {
        const auto& z = map.zones[(size_t) i];
        keys = juce::jlimit (-z.keyLo, 127 - z.keyHi, keys);
        velocity = juce::jlimit (1 - z.velLo, 127 - z.velHi, velocity);
    }
    if (keys == 0 && velocity == 0)
        return;
    checkpoint ("nudge");
    for (int i : selected)
    {
        auto& z = map.zones[(size_t) i];
        z.keyLo += keys; z.keyHi += keys;
        z.root = juce::jlimit (0, 127, z.root + keys);
        z.velLo += velocity; z.velHi += velocity;
    }
    commit();
}

void ZoneEditorPanel::selectAll()
{
    std::set<int> all;
    for (int i = 0; i < zoneCount(); ++i)
        all.insert (i);
    setSelection (all, primary >= 0 ? primary : (all.empty() ? -1 : 0));
}

// Writes the sample (its play region) as a 24-bit WAV; the loop goes in the smpl chunk and the zone's root as the
// unity note, so the file re-imports with both.
void ZoneEditorPanel::saveSampleWav()
{
    if (primary < 0 || primary >= zoneCount())
        return;
    const auto& zone = map.zones[(size_t) primary];
    const auto* buf = buffer (zone.sample);
    if (buf == nullptr)
        return;
    const auto pts = pointsOf (zone.sample);
    const int root = zone.root;
    std::string error;
    auto copy = processor.sampleBuffer (juce::String (map.samples[(size_t) zone.sample].path), error);   // shared: outlives the dialog
    if (copy == nullptr || copy.get() != buf)
        return;
    const auto suggested = juce::File::createLegalFileName (juce::String (map.name) + "_Z" + juce::String (primary) + "_" + sampleName (zone.sample) + ".wav");
    fileChooser = std::make_unique<juce::FileChooser> ("Save the sample as WAV",
                                                       juce::File::getSpecialLocation (juce::File::userDocumentsDirectory).getChildFile (suggested), "*.wav");
    fileChooser->launchAsync (juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles
                                  | juce::FileBrowserComponent::warnAboutOverwriting,
                              [copy, pts, root] (const juce::FileChooser& fc) {
        auto file = fc.getResult();
        if (file == juce::File())
            return;
        if (! file.hasFileExtension ("wav"))
            file = file.withFileExtension ("wav");
        const int start = (int) pts.playStart, frames = (int) (pts.playEnd - pts.playStart);
        const int channels = copy->stereo() ? 2 : 1;
        juce::AudioBuffer<float> audio (channels, frames);
        audio.copyFrom (0, 0, copy->left.data() + start, frames);
        if (channels == 2)
            audio.copyFrom (1, 0, copy->right.data() + start, frames);
        std::unordered_map<juce::String, juce::String> meta;
        meta["MidiUnityNote"] = juce::String (root);
        if (pts.loop && pts.loopEnd > pts.loopStart)
        {
            meta["NumSampleLoops"] = "1";
            meta["Loop0Start"] = juce::String (pts.loopStart - start);
            meta["Loop0End"] = juce::String (pts.loopEnd - 1 - start);   // smpl end is inclusive
        }
        file.deleteFile();
        std::unique_ptr<juce::OutputStream> out (file.createOutputStream());
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::AudioFormatWriter> writer;
        if (out != nullptr)
            writer = wav.createWriterFor (out, juce::AudioFormatWriterOptions {}.withSampleRate (copy->sampleRate)
                                                   .withNumChannels (channels).withBitsPerSample (24).withMetadataValues (meta));
        if (writer == nullptr)
        {
            juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon, "Save sample", "Could not write " + file.getFullPathName());
            return;
        }
        writer->writeFromAudioSampleBuffer (audio, 0, frames);
    });
}

void ZoneEditorPanel::auditionOn (int key, int velocity)
{
    auditioning.insert (key);
    processor.keyboardState().noteOn (1, key, (float) juce::jlimit (1, 127, velocity) / 127.0f);
}

void ZoneEditorPanel::auditionOff (int key)
{
    if (auditioning.erase (key) != 0)
        processor.keyboardState().noteOff (1, key, 0.0f);
}

bool ZoneEditorPanel::keyPressed (const juce::KeyPress& key)
{
    const auto mods = key.getModifiers();
    const bool cmd = mods.isCommandDown();
    const int code = key.getKeyCode();
    if (cmd && (code == 'Z' || code == 'z'))
    {
        mods.isShiftDown() ? redo() : undo();
        return true;
    }
    if (cmd && (code == 'Y' || code == 'y')) { redo(); return true; }
    if (cmd && (code == 'D' || code == 'd')) { duplicateSelection(); return true; }
    if (cmd && (code == 'A' || code == 'a')) { selectAll(); return true; }
    if (code == juce::KeyPress::deleteKey || code == juce::KeyPress::backspaceKey) { deleteSelection(); return true; }
    if (code == juce::KeyPress::escapeKey)
    {
        if (selected.empty())
            close();
        else
            setSelection ({}, -1);
        return true;
    }
    const bool big = mods.isShiftDown();
    if (code == juce::KeyPress::leftKey)  { nudge (big ? -12 : -1, 0); return true; }
    if (code == juce::KeyPress::rightKey) { nudge (big ? 12 : 1, 0); return true; }
    if (code == juce::KeyPress::upKey)    { nudge (0, big ? 8 : 1); return true; }
    if (code == juce::KeyPress::downKey)  { nudge (0, big ? -8 : -1); return true; }
    return false;
}

// --- Inspector ------------------------------------------------------------------------
void ZoneEditorPanel::refreshInspector()
{
    sampleView->refresh();
    const bool has = primary >= 0 && primary < zoneCount();
    const bool multi = selected.size() > 1;
    for (auto* c : std::initializer_list<juce::Component*> { &sampleBox, &rangeSliders[3], &rangeSliders[4],
                                                           &duplicateButton, &deleteButton, &splitVelButton, &splitKeyButton })
        c->setEnabled (has);
    for (auto& s : outSliders)
        s.setEnabled (has);
    for (size_t i = 0; i < 3; ++i)   // root and key range are per zone; drag the map to move several
        rangeSliders[i].setEnabled (has && ! multi);
    addButton.setEnabled (! map.samples.empty());
    undoButton.setEnabled (! undoStack.empty());
    redoButton.setEnabled (! redoStack.empty());

    if (! has)
    {
        title.setText ("NO SELECTION", juce::dontSendNotification);
        subtitle.setText (juce::String (map.zones.size()) + " zones, " + juce::String (map.samples.size()) + " samples", juce::dontSendNotification);
        sampleInfo.setText ({}, juce::dontSendNotification);
        saveWavButton.setEnabled (false);
        sampleBox.setSelectedId (0, juce::dontSendNotification);
        return;
    }
    const auto& z = map.zones[(size_t) primary];
    title.setText (multi ? juce::String ((int) selected.size()) + " ZONES" : "ZONE " + juce::String (primary), juce::dontSendNotification);
    subtitle.setText (multi ? "Edits apply to all selected; primary Z" + juce::String (primary)
                            : noteName (z.keyLo) + " - " + noteName (z.keyHi) + "   vel " + juce::String (z.velLo) + "-" + juce::String (z.velHi),
                      juce::dontSendNotification);

    sampleBox.setSelectedId (z.sample + 1, juce::dontSendNotification);
    if (const auto* buf = buffer (z.sample))
    {
        juce::String info = juce::String (buf->stereo() ? "Stereo" : "Mono") + ", " + juce::String (buf->sampleRate / 1000.0, 2)
                          + " kHz, " + seconds ((double) buf->frames() / buf->sampleRate);
        const auto pts = pointsOf (z.sample);
        if (pts.loop)
            info << "\nLoop " << (juce::int64) pts.loopStart << " - " << (juce::int64) pts.loopEnd << (pts.continuous ? " (continuous)" : " (while held)");
        else
            info << "\nNo loop (plays through)";
        sampleInfo.setText (info, juce::dontSendNotification);
        saveWavButton.setEnabled (true);
    }
    else
    {
        sampleInfo.setText (z.sample >= 0 && z.sample < (int) map.samples.size() ? "Missing file:\n" + juce::String (map.samples[(size_t) z.sample].path)
                                                                                   : juce::String ("No sample"),
                            juce::dontSendNotification);
        saveWavButton.setEnabled (false);
    }

    const std::array<int, 5> range { z.root, z.keyLo, z.keyHi, z.velLo, z.velHi };
    for (size_t i = 0; i < range.size(); ++i)
        rangeSliders[i].setValue (range[i], juce::dontSendNotification);
    outSliders[0].setValue (z.tuneCents, juce::dontSendNotification);
    outSliders[1].setValue (z.gainDb, juce::dontSendNotification);
    outSliders[2].setValue (z.pan, juce::dontSendNotification);
    outSliders[3].setValue (z.keyTrack * 100.0f, juce::dontSendNotification);
    outSliders[4].setValue (z.velTrack * 100.0f, juce::dontSendNotification);
}

// --- Activity lights --------------------------------------------------------------------
void ZoneEditorPanel::timerCallback()
{
    std::array<int, 128> now {};
    for (int k = 0; k < 128; ++k)
        now[(size_t) k] = processor.heldVelocity (k);
    if (now != shownVelocity)
    {
        shownVelocity = now;
        zoneMap->repaint();
    }
}

// --- Layout -------------------------------------------------------------------------------
void ZoneEditorPanel::paint (juce::Graphics& g)
{
    ModerLookAndFeel::drawCard (g, getLocalBounds().toFloat());
    auto top = getLocalBounds().reduced (24, 0).removeFromTop (60);
    g.setColour (ink());
    g.setFont (theme::font (20.0f, true));
    g.drawText ("Zones", top.removeFromLeft (90), juce::Justification::centredLeft);
    g.setColour (muted());
    g.setFont (theme::font (13.0f));
    juce::String what = juce::String (map.name).isNotEmpty() ? juce::String (map.name) : juce::String ("Multisample");
    what << "   " << (int) map.zones.size() << " zones, " << (int) map.samples.size() << " samples";
    g.drawText (what, top.withTrimmedRight (60), juce::Justification::centredLeft);

    const auto listPanel = sampleList->getBounds().expanded (12, 0).withTop (panelTop).withBottom (getHeight() - 20);
    drawPanel (g, listPanel, "01", "SAMPLES");
    const auto inspector = juce::Rectangle<int> (title.getX() - 16, panelTop, getWidth() - 20 - title.getX() + 16, getHeight() - 20 - panelTop);
    const auto mapPanel = juce::Rectangle<int> (listPanel.getRight() + 12, panelTop, inspector.getX() - 12 - listPanel.getRight() - 12, getHeight() - 20 - panelTop);
    drawPanel (g, mapPanel, "02", sampleMode ? "SAMPLE" : "KEY / VELOCITY MAP");
    drawPanel (g, inspector, "03", "INSPECTOR");

    g.setFont (theme::font (11.0f));
    g.setColour (muted());
    g.drawText (juce::String (map.samples.size()), listPanel.reduced (16, 10).removeFromTop (22), juce::Justification::centredRight);
    g.setColour (line());
    for (int y : { sampleBox.getY() - 28, outLabels[0].getY() - 12, addButton.getY() - 12 })
        g.drawHorizontalLine (y, (float) inspector.getX() + 16.0f, (float) inspector.getRight() - 16.0f);
    g.setFont (theme::font (11.0f, true));
    g.setColour (muted());
    g.drawText ("SAMPLE", sampleBox.getX(), sampleBox.getY() - 20, 100, 16, juce::Justification::centredLeft);
}

void ZoneEditorPanel::resized()
{
    const int gap = 12;
    auto r = getLocalBounds().reduced (20, 0).withTrimmedBottom (20);
    auto top = r.removeFromTop (60);
    closeButton.setBounds (top.removeFromRight (36).withSizeKeepingCentre (32, 32));
    panelTop = r.getY();

    auto list = r.removeFromLeft (juce::jlimit (210, 300, r.getWidth() / 6));
    r.removeFromLeft (gap);
    auto inspector = r.removeFromRight (juce::jlimit (270, 330, r.getWidth() / 4));
    r.removeFromRight (gap);
    auto mapArea = r;

    auto listBody = list.reduced (12, 0).withTrimmedTop (42).withTrimmedBottom (10);
    addSamplesButton.setBounds (listBody.removeFromBottom (28));
    listBody.removeFromBottom (8);
    sampleList->setBounds (listBody);

    auto header = mapArea.reduced (16, 10).removeFromTop (24);
    for (auto* b : { &viewButton, &allKeysButton, &fitButton, &redoButton, &undoButton })
    {
        b->setBounds (header.removeFromRight (b == &allKeysButton ? 80 : 70));
        header.removeFromRight (6);
    }
    auto body = mapArea.reduced (12, 0).withTrimmedTop (44).withTrimmedBottom (8);
    hint.setBounds (body.removeFromBottom (20));
    body.removeFromBottom (4);
    zoneMap->setBounds (body);
    sampleView->setBounds (body);

    auto in = inspector.reduced (16, 0).withTrimmedTop (44).withTrimmedBottom (10);
    title.setBounds (in.removeFromTop (22));
    subtitle.setBounds (in.removeFromTop (20));
    in.removeFromTop (28);
    sampleBox.setBounds (in.removeFromTop (28));
    in.removeFromTop (4);
    auto infoRow = in.removeFromTop (48);
    saveWavButton.setBounds (infoRow.removeFromRight (86).removeFromBottom (26));
    infoRow.removeFromRight (8);
    sampleInfo.setBounds (infoRow);
    in.removeFromTop (6);
    auto rangeRow = [&] (int a, int b) {
        auto row = in.removeFromTop (28);
        auto left = row.removeFromLeft (row.getWidth() / 2 - 4);
        row.removeFromLeft (8);
        rangeLabels[(size_t) a].setBounds (left.removeFromLeft (50));
        rangeSliders[(size_t) a].setBounds (left);
        if (b >= 0)
        {
            rangeLabels[(size_t) b].setBounds (row.removeFromLeft (50));
            rangeSliders[(size_t) b].setBounds (row);
        }
        in.removeFromTop (6);
    };
    rangeRow (0, -1);
    rangeRow (1, 2);
    rangeRow (3, 4);
    in.removeFromTop (18);
    for (size_t i = 0; i < outSliders.size(); ++i)
    {
        auto row = in.removeFromTop (24);
        outLabels[i].setBounds (row.removeFromLeft (58));
        outSliders[i].setBounds (row);
        in.removeFromTop (6);
    }
    in.removeFromTop (18);
    auto row = in.removeFromTop (28);
    const int third = (row.getWidth() - 12) / 3;
    addButton.setBounds (row.removeFromLeft (third));
    row.removeFromLeft (6);
    duplicateButton.setBounds (row.removeFromLeft (third));
    row.removeFromLeft (6);
    deleteButton.setBounds (row);
    in.removeFromTop (6);
    row = in.removeFromTop (28);
    const int half = (row.getWidth() - 6) / 2;
    splitVelButton.setBounds (row.removeFromLeft (half));
    row.removeFromLeft (6);
    splitKeyButton.setBounds (row);
}

//==============================================================================
void showZoneEditor (juce::Component& from, ModerProcessor& processor, int slotKey)
{
    // A view: a card over all the other cards (the header stays usable)
    if (auto* host = from.findParentComponentOfClass<OverlayHost>())
        host->showView (std::make_unique<ZoneEditorPanel> (processor, slotKey));
}

} // namespace moder
