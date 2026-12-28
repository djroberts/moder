#include "WaveChainEditor.h"

#include "../LibraryIndex.h"
#include "ModerLookAndFeel.h"

#include <limits>
#include "Theme.h"
#include "Widgets.h"

#include <cmath>

namespace moder
{

namespace
{
    juce::Colour ink()   { return theme::textStrong; }
    juce::Colour muted() { return theme::textMuted; }
    juce::Colour line()  { return theme::panelBorder; }
    // The chain canvas is a deep "darkroom" in both themes, as the spectral editor's: waveforms read best on black
    const juce::Colour kDeep { 0xff0b0e16 };
    const juce::Colour kDeepEdge { 0xff252b3d };

    // A sample, an .sfz, or a wavetable folder (plays as an oscillator)
    bool isSoundFile (const juce::File& f)
    {
        return f.hasFileExtension ("wav;wave;aif;aiff;flac;ogg;sfz") || (f.isDirectory() && f.getNumberOfChildFiles (juce::File::findFiles, "*.wav") > 0);
    }

    juce::String noteName (int note)
    {
        static const char* const names[] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
        return juce::String (names[((note % 12) + 12) % 12]) + juce::String (note / 12 - 1);
    }
    juce::String percent (float v) { return juce::String (juce::roundToInt (v * 100.0f)) + "%"; }
    juce::String signedText (int v, const char* unit) { return (v > 0 ? "+" : "") + juce::String (v) + unit; }
    juce::String secondsText (float s) { return s < 1.0f ? juce::String (juce::roundToInt (s * 1000.0f)) + " ms" : juce::String (s, 2) + " s"; }
    // A synced length as its note value ("1/8d", "1/4t"); off the list (an older state): in sixteenths
    juce::String sixteenthsText (float v)
    {
        const auto& d = params::chainDivisions[params::nearestChainDivision (v)];
        return std::abs (d.sixteenths - v) < 0.01f ? juce::String (d.name) : juce::String (v, 2) + "/16";
    }
    juce::String panText (float v)
    {
        const int p = juce::roundToInt (v * 100.0f);
        return p == 0 ? juce::String ("C") : p < 0 ? "L" + juce::String (-p) : "R" + juce::String (p);
    }

    void drawPanel (juce::Graphics& g, juce::Rectangle<int> r, juce::Colour accent, const char* number, const juce::String& heading)
    {
        auto b = r.toFloat();
        g.setColour (theme::background);
        g.fillRoundedRectangle (b, 12.0f);
        g.setColour (line());
        g.drawRoundedRectangle (b.reduced (0.5f), 12.0f, 1.0f);
        auto h = r.reduced (16, 10).removeFromTop (22);
        g.setFont (theme::font (11.0f, true));
        g.setColour (accent);
        g.drawText (number, h.removeFromLeft (25), juce::Justification::centredLeft);
        g.setColour (ink());
        g.setFont (theme::font (12.5f, true));
        g.drawText (heading, h, juce::Justification::centredLeft);
    }

    // The region the editor shows for a source: the one C4 plays at full velocity, else the first that has audio
    const SampleRegion* displayRegion (const Multisample& ms)
    {
        const SampleRegion* first = nullptr;
        for (const auto& r : ms.regions)
        {
            if (r.sample < 0 || ms.samples[(size_t) r.sample] == nullptr)
                continue;
            if (r.matches (60, 100))
                return &r;
            if (first == nullptr)
                first = &r;
        }
        return first;
    }

    // What a step's thumbnail shows: the stretch of the zone it plays (fractions of the zone, the second may be past 1)
    struct Stretch
    {
        double from = 0.0, span = 1.0;
    };
    Stretch stepStretch (const WaveChainSettings& set, int k, const ChainThumbnails::Thumb& th)
    {
        const auto& st = set.steps[(size_t) k];
        const double transpose = st.semitones + st.cents / 100.0;
        const double note = st.keyTrack ? 60.0 + transpose : st.fixedKey + transpose;   // key-tracked steps drawn as C4 plays them
        const double rate = std::exp2 ((note - th.root) * th.keyTrack / 12.0);
        return { juce::jlimit (0.0, 1.0, (double) st.start), set.stepSeconds (k) * rate / juce::jmax (th.seconds, 1.0e-6) };
    }

    void drawPin (juce::Graphics& g, juce::Point<float> at, juce::Colour c)
    {
        g.setColour (c);
        g.fillEllipse (juce::Rectangle<float> (7.0f, 7.0f).withCentre (at.translated (0.0f, -3.0f)));
        g.drawLine (at.x, at.y, at.x, at.y + 5.0f, 1.6f);
    }

    // The block area inside a canvas area: detailed views keep a lane on top for the loop bracket (18 px) and the
    // bar / beat ruler under it
    constexpr float kTopLane = 34.0f;

    // A step's audition button: right after its number, top left (steps too narrow have none)
    bool hasPlayButton (juce::Rectangle<float> block) { return block.getWidth() >= 46.0f; }
    juce::Rectangle<float> playButtonArea (juce::Rectangle<float> block)
    {
        return { block.getX() + 24.0f, block.getY() + 3.0f, 15.0f, 15.0f };
    }
    juce::Rectangle<float> blocksArea (juce::Rectangle<float> area, bool detailed)
    {
        return detailed ? area.withTrimmedTop (kTopLane) : area;
    }

    // The editor's starter chains, built from the presets' OneShots
    struct IdeaStep
    {
        const char* sound;   // OneShots/<sound>.sfz; "WT:<path>" a wavetable (folder or .wav) under Wavetables; null = a rest
        float len;           // seconds, or sixteenths when the idea syncs
        int semis;
        bool fixed;
        float fade, level;
        float start = 0.0f;  // sample start; an oscillator's wavetable position
    };
    struct Idea
    {
        const char* name;
        int play;   // WaveChainPlay
        bool sync;
        std::vector<IdeaStep> steps;
    };
    // Lengths in sixteenths: 2 = 1/8, 3 = 1/8 dotted, 4/3 = 1/8 triplet, 8/3 = 1/4 triplet. Every idea fills whole bars.
    constexpr float k8t = 4.0f / 3.0f, k4t = 8.0f / 3.0f, k16t = 2.0f / 3.0f;
    const std::vector<Idea>& ideas()
    {
        static const std::vector<Idea> all = {
            { "Pluck & Tick  (1/8, 1 bar)", 1, true, {
                { "Pitched/PluckBright", 2, 0, false, 0, 1 },     { "Fixed/Click", 2, 0, true, 0, 0.7f },
                { "Pitched/PluckSoft", 2, 7, false, 0, 0.9f },    { "Fixed/WoodTick", 2, 0, true, 0, 0.8f },
                { "Pitched/PluckBright", 2, 12, false, 0, 0.9f }, { "Fixed/Click", 2, 0, true, 0, 0.6f },
                { "Pitched/PluckSoft", 2, 3, false, 0, 0.9f },    { "Fixed/HatClosed", 2, 0, true, 0, 0.5f } } },
            { "Dotted Echo  (1/8d 1/8d 1/8, 1 bar)", 1, true, {
                { "Pitched/PluckBright", 3, 0, false, 0, 1 },     { "Pitched/PluckSoft", 3, 7, false, 0, 0.8f },
                { "Fixed/WoodTick", 2, 0, true, 0, 0.7f },        { "Pitched/PluckBright", 3, 12, false, 0, 0.9f },
                { "Pitched/PluckSoft", 3, 10, false, 0, 0.8f },   { "Fixed/Click", 2, 0, true, 0, 0.6f } } },
            { "Drum Walk  (1/8 + 1/16, 1 bar)", 1, true, {
                { "Fixed/Kick", 2, 0, true, 0, 1 },          { "Pitched/Marimba", 2, 0, false, 0, 0.8f },
                { "Fixed/HatClosed", 2, 0, true, 0, 0.6f },  { "Pitched/Marimba", 2, 7, false, 0, 0.8f },
                { "Fixed/Snare", 2, 0, true, 0, 0.9f },      { "Pitched/Marimba", 2, 12, false, 0, 0.7f },
                { "Fixed/HatClosed", 1, 0, true, 0, 0.5f },  { "Fixed/HatClosed", 1, 0, true, 0, 0.4f },
                { "Fixed/Kick", 2, 0, true, 0, 0.8f } } },
            { "Triplet Hats  (1/4 + 1/8t, 1 bar)", 1, true, {
                { "Fixed/Kick", 4, 0, true, 0, 1 },
                { "Fixed/HatClosed", k8t, 0, true, 0, 0.6f }, { "Pitched/Marimba", k8t, 7, false, 0, 0.7f }, { "Fixed/HatClosed", k8t, 0, true, 0, 0.5f },
                { "Fixed/Snare", 4, 0, true, 0, 0.9f },
                { "Pitched/Marimba", k8t, 12, false, 0, 0.7f }, { "Fixed/HatClosed", k8t, 0, true, 0, 0.5f }, { "Fixed/HatOpen", k8t, 0, true, 0, 0.4f } } },
            { "Glass Triplets  (1/8t arp + 1/2, 1 bar)", 1, true, {
                { "Pitched/Glass", k8t, 0, false, 0.3f, 1 },   { "Pitched/Glass", k8t, 7, false, 0.3f, 0.9f },
                { "Pitched/Glass", k8t, 12, false, 0.3f, 0.9f }, { "Pitched/Glass", k8t, 19, false, 0.3f, 0.8f },
                { "Pitched/Glass", k8t, 12, false, 0.3f, 0.8f }, { "Pitched/Glass", k8t, 7, false, 0.3f, 0.8f },
                { "Fixed/MetalHit", 8, 0, true, 0.0f, 0.4f } } },
            { "Swung Bells  (1/4t pairs, 1 bar)", 1, true, {
                { "Pitched/FmBell", k4t, 0, false, 0, 1 },     { "Fixed/Click", k4t / 2.0f, 0, true, 0, 0.5f },
                { "Pitched/FmBell", k4t, 7, false, 0, 0.8f },  { "Fixed/Click", k4t / 2.0f, 0, true, 0, 0.4f },
                { "Pitched/FmEpiano", k4t, 12, false, 0.2f, 0.8f }, { "Fixed/MetalHit", k4t / 2.0f, 0, true, 0, 0.3f },
                { "Pitched/FmBell", k4t, 5, false, 0, 0.8f },  { "Fixed/Click", k4t / 2.0f, 0, true, 0, 0.4f } } },
            { "Breath Pad  (1/4d 1/4d 1/4, 1 bar)", 1, true, {
                { "Pitched/FormantAh", 6, 0, false, 0.8f, 1 },  { "Pitched/FormantAh", 6, 7, false, 0.8f, 0.9f },
                { "Fixed/NoiseBreath", 4, 0, true, 0.6f, 0.6f } } },
            { "Glitch Rolls  (1/16t + 1/32, 1 bar)", 1, true, {
                { "Fixed/Kick", 4, 0, true, 0, 1 },
                { "Fixed/Click", k16t, 0, true, 0, 0.6f }, { "Fixed/Click", k16t, 0, true, 0, 0.5f }, { "Fixed/Click", k16t, 0, true, 0, 0.4f },
                { "Pitched/PluckBright", 2, 12, false, 0, 0.8f },
                { "Fixed/Zap", 0.5f, 0, true, 0, 0.5f }, { "Fixed/Zap", 0.5f, 0, true, 0, 0.4f }, { "Fixed/Zap", 0.5f, 0, true, 0, 0.3f }, { "Fixed/Zap", 0.5f, 0, true, 0, 0.2f },
                { "Fixed/Snare", 4, 0, true, 0, 0.9f },
                { "Pitched/PluckSoft", 2, 7, false, 0, 0.8f } } },

            // ---- Drums: fixed-pitch kits (a "Group/Name" goes in that submenu)
            { "Drums/Four on the Floor  (1/8)", 1, true, {
                { "Fixed/KickTight", 2, 0, true, 0, 1 }, { "Fixed/HatClosed", 2, 0, true, 0, 0.5f },
                { "Fixed/Clap", 2, 0, true, 0, 0.85f },  { "Fixed/HatClosed", 2, 0, true, 0, 0.5f },
                { "Fixed/KickTight", 2, 0, true, 0, 1 }, { "Fixed/HatOpen", 2, 0, true, 0, 0.45f },
                { "Fixed/Clap", 2, 0, true, 0, 0.85f },  { "Fixed/Shaker", 2, 0, true, 0, 0.5f } } },
            { "Drums/Broken Beat  (1/8d + 1/16)", 1, true, {
                { "Fixed/KickDrive", 3, 0, true, 0, 1 },    { "Fixed/Rim", 1, 0, true, 0, 0.6f },
                { "Fixed/SnareTight", 2, 0, true, 0, 0.9f }, { "Fixed/KickDrive", 3, 0, true, 0, 0.9f },
                { "Fixed/HatPedal", 1, 0, true, 0, 0.5f },  { "Fixed/Clap", 2, 0, true, 0, 0.8f },
                { "Fixed/TickHi", 2, 0, true, 0, 0.5f },    { "Fixed/SnareTight", 2, 0, true, 0, 0.7f } } },
            { "Drums/Latin Hands  (1/8 + 1/16)", 1, true, {
                { "Fixed/Conga", 2, 0, true, 0, 1 },    { "Fixed/Bongo", 1, 0, true, 0, 0.7f }, { "Fixed/Bongo", 1, 0, true, 0, 0.5f },
                { "Fixed/Clave", 2, 0, true, 0, 0.7f }, { "Fixed/Conga", 2, 0, true, 0, 0.8f }, { "Fixed/Cowbell", 2, 0, true, 0, 0.6f },
                { "Fixed/Bongo", 1, 0, true, 0, 0.7f }, { "Fixed/Bongo", 1, 0, true, 0, 0.5f }, { "Fixed/Conga", 2, 0, true, 0, 0.9f },
                { "Fixed/Shaker", 2, 0, true, 0, 0.5f } } },
            { "Drums/Trap Rolls  (1/16t + 1/32)", 1, true, {
                { "Fixed/KickBoom", 4, 0, true, 0, 1 },
                { "Fixed/HatClosed", k16t, 0, true, 0, 0.6f }, { "Fixed/HatClosed", k16t, 0, true, 0, 0.45f }, { "Fixed/HatClosed", k16t, 0, true, 0, 0.35f },
                { "Fixed/SnareTight", 4, 0, true, 0, 0.9f },
                { "Fixed/HatClosed", 0.5f, 0, true, 0, 0.6f }, { "Fixed/HatClosed", 0.5f, 0, true, 0, 0.5f },
                { "Fixed/HatClosed", 0.5f, 0, true, 0, 0.4f }, { "Fixed/HatClosed", 0.5f, 0, true, 0, 0.3f },
                { "Fixed/HatPedal", k16t, 0, true, 0, 0.5f }, { "Fixed/HatPedal", k16t, 0, true, 0, 0.4f }, { "Fixed/HatPedal", k16t, 0, true, 0, 0.3f },
                { "Fixed/Clap", 2, 0, true, 0, 0.8f } } },
            { "Drums/Industrial  (1/16 glitches)", 1, true, {
                { "Fixed/KickDrive", 2, 0, true, 0, 1 },   { "Fixed/BitGlitch", 1, 0, true, 0, 0.6f }, { "Fixed/BitGlitch", 1, 0, true, 0, 0.4f },
                { "Fixed/MetalHit", 2, 0, true, 0, 0.5f }, { "Fixed/Laser", 2, 0, true, 0, 0.5f },     { "Fixed/KickDrive", 2, 0, true, 0, 0.9f },
                { "Fixed/SnareFat", 2, 0, true, 0, 0.9f }, { "Fixed/BitGlitch", 1, 0, true, 0, 0.5f }, { "Fixed/TickHi", 1, 0, true, 0, 0.5f },
                { "Fixed/Clap", 2, 0, true, 0, 0.8f } } },

            // ---- Melodic: pitched one-shots, key-tracked
            { "Melodic/Kalimba Pentatonic  (1/8)", 1, true, {
                { "Pitched/Kalimba", 2, 0, false, 0, 1 },     { "Pitched/Kalimba", 2, 3, false, 0, 0.8f },
                { "Pitched/Kalimba", 2, 5, false, 0, 0.85f }, { "Pitched/Kalimba", 2, 7, false, 0, 0.8f },
                { "Pitched/Kalimba", 2, 10, false, 0, 0.85f }, { "Pitched/Kalimba", 2, 12, false, 0, 0.9f },
                { "Pitched/Kalimba", 2, 10, false, 0, 0.75f }, { "Pitched/Kalimba", 2, 7, false, 0, 0.7f } } },
            { "Melodic/Steel Pan Calypso  (1/8d 1/8d 1/8)", 1, true, {
                { "Pitched/SteelPan", 3, 0, false, 0, 1 },     { "Pitched/SteelPan", 3, 7, false, 0, 0.85f },
                { "Pitched/SteelPan", 2, 12, false, 0, 0.8f }, { "Pitched/SteelPan", 3, 4, false, 0, 0.9f },
                { "Pitched/SteelPan", 3, 7, false, 0, 0.85f }, { "Pitched/SteelPan", 2, 0, false, 0, 0.8f } } },
            { "Melodic/Acid Line  (1/16)", 1, true, {
                { "Pitched/AcidBlip", 1, 0, false, 0, 1 },    { "Pitched/AcidBlip", 1, 0, false, 0, 0.6f },
                { "Pitched/AcidBlip", 1, 12, false, 0, 0.9f }, { "Pitched/AcidBlip", 1, 0, false, 0, 0.6f },
                { "Pitched/AcidBlip", 1, 3, false, 0, 0.8f },  { nullptr, 1, 0, false, 0, 0 },
                { "Pitched/AcidBlip", 1, 15, false, 0, 0.9f }, { "Pitched/AcidBlip", 1, 0, false, 0, 0.6f },
                { "Pitched/AcidBlip", 1, 0, false, 0, 1 },     { "Pitched/AcidBlip", 1, 10, false, 0, 0.8f },
                { nullptr, 1, 0, false, 0, 0 },                { "Pitched/AcidBlip", 1, 12, false, 0, 0.9f },
                { "Pitched/AcidBlip", 1, 7, false, 0, 0.8f },  { "Pitched/AcidBlip", 1, 0, false, 0, 0.6f },
                { "Pitched/AcidBlip", 1, 3, false, 0, 0.8f },  { "Pitched/AcidBlip", 1, -2, false, 0, 0.7f } } },
            { "Melodic/Bass & Hats  (1/8 + 1/16)", 1, true, {
                { "Pitched/PluckBass", 2, -12, false, 0, 1 }, { "Fixed/HatClosed", 2, 0, true, 0, 0.5f },
                { "Pitched/PluckBass", 2, 0, false, 0, 0.8f }, { "Fixed/HatClosed", 2, 0, true, 0, 0.5f },
                { "Pitched/PluckBass", 2, -12, false, 0, 1 }, { "Fixed/HatClosed", 1, 0, true, 0, 0.45f },
                { "Fixed/HatClosed", 1, 0, true, 0, 0.35f },   { "Pitched/PluckBass", 2, -5, false, 0, 0.9f },
                { "Fixed/HatOpen", 2, 0, true, 0, 0.4f } } },
            { "Melodic/Music Box Waltz  (1/4t)", 1, true, {
                { "Pitched/MusicBox", k4t, 0, false, 0, 1 },    { "Pitched/MusicBox", k4t, 4, false, 0, 0.8f },
                { "Pitched/MusicBox", k4t, 7, false, 0, 0.8f }, { "Pitched/MusicBox", k4t, 12, false, 0, 0.9f },
                { "Pitched/MusicBox", k4t, 7, false, 0, 0.75f }, { "Pitched/MusicBox", k4t, 4, false, 0, 0.75f } } },
            { "Melodic/Gamelan  (1/8t)", 1, true, {
                { "Pitched/Celesta", k8t, 0, false, 0, 1 },    { "Pitched/Celesta", k8t, 7, false, 0, 0.8f },
                { "Pitched/Xylo", k8t, 12, false, 0, 0.8f },   { "Pitched/Celesta", k8t, 7, false, 0, 0.7f },
                { "Pitched/Celesta", k8t, 2, false, 0, 0.9f }, { "Pitched/Xylo", k8t, 9, false, 0, 0.8f },
                { "Pitched/Celesta", k8t, 14, false, 0, 0.8f }, { "Pitched/Xylo", k8t, 9, false, 0, 0.7f },
                { "Pitched/Celesta", k8t, 0, false, 0, 0.9f }, { "Pitched/Xylo", k8t, 5, false, 0, 0.8f },
                { "Pitched/Celesta", k8t, 12, false, 0, 0.8f }, { "Fixed/Gong", k8t, 0, true, 0, 0.35f } } },
            { "Melodic/Harp Cascade  (1/16)", 1, true, {
                { "Pitched/Harp", 1, 0, false, 0, 1 },     { "Pitched/Harp", 1, 4, false, 0, 0.8f },  { "Pitched/Harp", 1, 7, false, 0, 0.8f },
                { "Pitched/Harp", 1, 12, false, 0, 0.85f }, { "Pitched/Harp", 1, 16, false, 0, 0.8f }, { "Pitched/Harp", 1, 19, false, 0, 0.8f },
                { "Pitched/Harp", 1, 24, false, 0, 0.9f }, { "Pitched/Harp", 1, 19, false, 0, 0.75f }, { "Pitched/Harp", 1, 16, false, 0, 0.75f },
                { "Pitched/Harp", 1, 12, false, 0, 0.8f }, { "Pitched/Harp", 1, 7, false, 0, 0.75f },  { "Pitched/Harp", 1, 4, false, 0, 0.75f },
                { "Pitched/Harp", 1, 0, false, 0, 0.9f },  { "Pitched/Harp", 1, 4, false, 0, 0.7f },   { "Pitched/Harp", 1, 7, false, 0, 0.7f },
                { "Pitched/Harp", 1, 12, false, 0, 0.8f } } },
            { "Melodic/Clav Funk  (1/16 with rests)", 1, true, {
                { "Pitched/Clavi", 1, 0, false, 0, 1 },     { nullptr, 1, 0, false, 0, 0 },
                { "Pitched/Clavi", 1, 0, false, 0, 0.7f },  { "Pitched/Clavi", 1, 12, false, 0, 0.9f },
                { nullptr, 2, 0, false, 0, 0 },             { "Pitched/Clavi", 1, 7, false, 0, 0.8f },
                { "Pitched/Clavi", 1, 10, false, 0, 0.8f }, { "Fixed/Snap", 2, 0, true, 0, 0.8f },
                { "Pitched/Clavi", 1, 0, false, 0, 0.9f },  { nullptr, 1, 0, false, 0, 0 },
                { "Pitched/Clavi", 2, 5, false, 0, 0.8f },  { "Fixed/Snap", 2, 0, true, 0, 0.8f } } },
            { "Melodic/Pizzicato Run  (1/16)", 1, true, {
                { "Pitched/Pizz", 1, 0, false, 0, 1 },     { "Pitched/Pizz", 1, 2, false, 0, 0.7f },  { "Pitched/Pizz", 1, 3, false, 0, 0.75f },
                { "Pitched/Pizz", 1, 5, false, 0, 0.75f }, { "Pitched/Pizz", 1, 7, false, 0, 0.9f },  { "Pitched/Pizz", 1, 8, false, 0, 0.75f },
                { "Pitched/Pizz", 1, 10, false, 0, 0.75f }, { "Pitched/Pizz", 1, 12, false, 0, 0.9f }, { "Pitched/Pizz", 1, 10, false, 0, 0.7f },
                { "Pitched/Pizz", 1, 8, false, 0, 0.7f },  { "Pitched/Pizz", 1, 7, false, 0, 0.8f },  { "Pitched/Pizz", 1, 5, false, 0, 0.7f },
                { "Pitched/Pizz", 1, 3, false, 0, 0.75f }, { "Pitched/Pizz", 1, 2, false, 0, 0.7f },  { "Pitched/Pizz", 1, 0, false, 0, 0.9f },
                { "Pitched/Pizz", 1, -5, false, 0, 0.8f } } },
            { "Melodic/Organ Chops  (1/8 + 1/16)", 1, true, {
                { "Pitched/OrganFull", 2, 0, false, 0, 1 },    { nullptr, 1, 0, false, 0, 0 },
                { "Pitched/OrganFull", 1, 0, false, 0, 0.7f }, { "Pitched/OrganFull", 2, 5, false, 0, 0.9f },
                { nullptr, 2, 0, false, 0, 0 },                { "Pitched/OrganFull", 2, 7, false, 0, 0.9f },
                { "Pitched/OrganFull", 1, 5, false, 0, 0.7f }, { "Pitched/OrganFull", 1, 3, false, 0, 0.7f },
                { "Pitched/OrganFull", 4, 0, false, 0.1f, 0.9f } } },
            { "Melodic/Sync Stabs  (1/8d 1/8d 1/8)", 1, true, {
                { "Pitched/SyncStab", 3, 0, false, 0, 1 },    { "Pitched/SyncStab", 3, 0, false, 0, 0.8f },
                { "Pitched/SyncStab", 2, 7, false, 0, 0.9f }, { "Pitched/SyncStab", 3, -2, false, 0, 0.9f },
                { "Pitched/SyncStab", 3, 3, false, 0, 0.85f }, { "Pitched/SyncStab", 2, 5, false, 0, 0.85f } } },
            { "Melodic/Water Garden  (1/16t + 1/8)", 1, true, {
                { "Fixed/WaterDrop", k16t, 0, true, 0, 0.7f }, { "Fixed/WaterDrop", k16t, 0, true, 0, 0.5f }, { "Fixed/WaterDrop", k16t, 0, true, 0, 0.4f },
                { "Pitched/Kalimba", 2, 12, false, 0, 0.9f },
                { "Fixed/WaterDrop", k16t, 0, true, 0, 0.6f }, { "Fixed/WaterDrop", k16t, 0, true, 0, 0.45f }, { "Fixed/WaterDrop", k16t, 0, true, 0, 0.35f },
                { "Pitched/Kalimba", 2, 7, false, 0, 0.85f },
                { "Fixed/Shaker", 4, 0, true, 0, 0.4f },
                { "Pitched/Kalimba", 4, 0, false, 0, 0.9f } } },

            // ---- Textures: crossfaded, slower
            { "Texture/Vowel Morph  (1/4, crossfaded)", 1, true, {
                { "Pitched/ChoirOo", 4, 0, false, 0.5f, 1 },   { "Pitched/FormantEe", 4, 0, false, 0.5f, 0.9f },
                { "Pitched/FormantAh", 4, 7, false, 0.5f, 0.9f }, { "Pitched/ChoirOo", 4, 5, false, 0.5f, 0.9f } } },
            { "Texture/Bell Tower  (1/2, 2 bars)", 1, true, {
                { "Pitched/Tubular", 8, 0, false, 0.2f, 1 },  { "Pitched/Tubular", 8, -5, false, 0.2f, 0.9f },
                { "Pitched/Tubular", 8, 3, false, 0.2f, 0.9f }, { "Fixed/Gong", 8, 0, true, 0.2f, 0.6f } } },
            { "Texture/Singing Bowls  (1/2d 1/4, crossfaded)", 1, true, {
                { "Pitched/Bowl", 6, 0, false, 0.6f, 1 },  { "Pitched/Bowl", 2, 7, false, 0.6f, 0.8f },
                { "Pitched/Bowl", 6, 5, false, 0.6f, 0.9f }, { "Pitched/ChimeCluster", 2, 12, false, 0.4f, 0.6f } } },
            { "Texture/Swell & Impact  (2 bars)", 1, true, {
                { "Pitched/PadSwell", 8, 0, false, 0.5f, 1 },  { "Pitched/PadSwell", 8, 5, false, 0.5f, 0.9f },
                { "Fixed/ReverseSwell", 8, 0, true, 0.3f, 0.6f }, { "Fixed/Impact", 8, 0, true, 0, 0.9f } } },

            // ---- Oscillator: wavetable and single-cycle steps (phase-accumulator playback; Start scans the table)
            { "Oscillator/Wave Scan Pad  (1/4, 2 bars)", 1, true, {
                { "WT:Moder/Evolving/OvertoneScan.wav", 4, 0, false, 0.6f, 0.7f, 0.0f },  { "WT:Moder/Evolving/OvertoneScan.wav", 4, 0, false, 0.6f, 0.7f, 0.14f },
                { "WT:Moder/Evolving/OvertoneScan.wav", 4, 7, false, 0.6f, 0.7f, 0.29f }, { "WT:Moder/Evolving/OvertoneScan.wav", 4, 7, false, 0.6f, 0.7f, 0.43f },
                { "WT:Moder/Evolving/OvertoneScan.wav", 4, 5, false, 0.6f, 0.7f, 0.57f }, { "WT:Moder/Evolving/OvertoneScan.wav", 4, 5, false, 0.6f, 0.7f, 0.71f },
                { "WT:Moder/Evolving/OvertoneScan.wav", 4, 3, false, 0.6f, 0.7f, 0.86f }, { "WT:Moder/Evolving/OvertoneScan.wav", 4, 0, false, 0.6f, 0.7f, 1.0f } } },
            { "Oscillator/Chip Arp  (1/16)", 1, true, {
                { "WT:Moder/Digital/ChipOsc.wav", 1, 0, false, 0, 0.6f, 0.0f },  { "WT:Moder/Digital/ChipOsc.wav", 1, 12, false, 0, 0.5f, 0.1f },
                { "WT:Moder/Digital/ChipOsc.wav", 1, 7, false, 0, 0.5f, 0.2f },  { "WT:Moder/Digital/ChipOsc.wav", 1, 12, false, 0, 0.5f, 0.3f },
                { "WT:Moder/Digital/ChipOsc.wav", 1, 3, false, 0, 0.6f, 0.4f },  { "WT:Moder/Digital/ChipOsc.wav", 1, 12, false, 0, 0.5f, 0.5f },
                { "WT:Moder/Digital/ChipOsc.wav", 1, 7, false, 0, 0.5f, 0.6f },  { "WT:Moder/Digital/ChipOsc.wav", 1, 15, false, 0, 0.5f, 0.7f },
                { "WT:Moder/Digital/ChipOsc.wav", 1, 0, false, 0, 0.6f, 0.8f },  { "WT:Moder/Digital/ChipOsc.wav", 1, 12, false, 0, 0.5f, 0.9f },
                { "WT:Moder/Digital/ChipOsc.wav", 1, 5, false, 0, 0.5f, 1.0f },  { "WT:Moder/Digital/ChipOsc.wav", 1, 12, false, 0, 0.5f, 0.9f },
                { "WT:Moder/Digital/ChipOsc.wav", 1, 3, false, 0, 0.6f, 0.8f },  { "WT:Moder/Digital/ChipOsc.wav", 1, 10, false, 0, 0.5f, 0.7f },
                { "WT:Moder/Digital/ChipOsc.wav", 1, 7, false, 0, 0.5f, 0.6f },  { "WT:Moder/Digital/ChipOsc.wav", 1, 2, false, 0, 0.5f, 0.5f } } },
            { "Oscillator/Saw-Square Bass & Kit  (1/8)", 1, true, {
                { "WT:Moder/Cycles/PerfectSaw.wav", 2, -12, false, 0, 0.6f }, { "Fixed/KickTight", 2, 0, true, 0, 1 },
                { "WT:Moder/Cycles/PerfectSquare.wav", 2, -12, false, 0, 0.5f }, { "Fixed/HatClosed", 2, 0, true, 0, 0.5f },
                { "WT:Moder/Cycles/PerfectSaw.wav", 2, -10, false, 0, 0.6f }, { "Fixed/KickTight", 2, 0, true, 0, 0.9f },
                { "WT:Moder/Cycles/PerfectSquare.wav", 2, -7, false, 0, 0.5f },  { "Fixed/Clap", 2, 0, true, 0, 0.8f } } },
            { "Oscillator/Vocal Table Sweep  (1/4t)", 1, true, {
                { "WT:Moder/Acoustic/HumanVoice.wav", k4t, 0, false, 0.4f, 0.7f, 0.0f }, { "WT:Moder/Acoustic/HumanVoice.wav", k4t, 0, false, 0.4f, 0.7f, 0.2f },
                { "WT:Moder/Acoustic/HumanVoice.wav", k4t, 3, false, 0.4f, 0.7f, 0.4f }, { "WT:Moder/Acoustic/HumanVoice.wav", k4t, 3, false, 0.4f, 0.7f, 0.6f },
                { "WT:Moder/Acoustic/HumanVoice.wav", k4t, 5, false, 0.4f, 0.7f, 0.8f }, { "WT:Moder/Acoustic/HumanVoice.wav", k4t, 7, false, 0.4f, 0.7f, 1.0f } } },
            { "Oscillator/FM Table Stutter  (1/32 + 1/4)", 1, true, {
                { "WT:Moder/Synthesis/FMSynth.wav", 0.5f, 0, false, 0, 0.6f, 0.0f }, { "WT:Moder/Synthesis/FMSynth.wav", 0.5f, 0, false, 0, 0.5f, 0.3f },
                { "WT:Moder/Synthesis/FMSynth.wav", 0.5f, 0, false, 0, 0.5f, 0.6f }, { "WT:Moder/Synthesis/FMSynth.wav", 0.5f, 0, false, 0, 0.4f, 0.9f },
                { "Pitched/FmBell", 2, 12, false, 0, 0.8f },
                { "WT:Moder/Synthesis/FMSynth.wav", 0.5f, 7, false, 0, 0.6f, 0.9f }, { "WT:Moder/Synthesis/FMSynth.wav", 0.5f, 7, false, 0, 0.5f, 0.6f },
                { "WT:Moder/Synthesis/FMSynth.wav", 0.5f, 7, false, 0, 0.5f, 0.3f }, { "WT:Moder/Synthesis/FMSynth.wav", 0.5f, 7, false, 0, 0.4f, 0.0f },
                { "Fixed/KickTight", 2, 0, true, 0, 1 },
                { "WT:Moder/Synthesis/FMSynth.wav", 4, 0, false, 0.3f, 0.6f, 0.5f }, { "Fixed/Clap", 4, 0, true, 0, 0.8f } } },
            { "Oscillator/Drawbar Walk  (1/8)", 1, true, {
                { "WT:Moder/Acoustic/ElectricOrgan.wav", 2, 0, false, 0.1f, 0.6f, 0.0f }, { "WT:Moder/Acoustic/ElectricOrgan.wav", 2, 0, false, 0.1f, 0.6f, 0.15f },
                { "WT:Moder/Acoustic/ElectricOrgan.wav", 2, 5, false, 0.1f, 0.6f, 0.3f }, { "WT:Moder/Acoustic/ElectricOrgan.wav", 2, 5, false, 0.1f, 0.6f, 0.45f },
                { "WT:Moder/Acoustic/ElectricOrgan.wav", 2, 7, false, 0.1f, 0.6f, 0.6f }, { "WT:Moder/Acoustic/ElectricOrgan.wav", 2, 7, false, 0.1f, 0.6f, 0.75f },
                { "WT:Moder/Acoustic/ElectricOrgan.wav", 2, 5, false, 0.1f, 0.6f, 0.9f }, { "WT:Moder/Acoustic/ElectricOrgan.wav", 2, 3, false, 0.1f, 0.6f, 1.0f } } },
            { "Oscillator/Sub & Snap  (1/8d + 1/16)", 1, true, {
                { "WT:Moder/Cycles/Sine.wav", 3, -12, false, 0, 0.9f }, { "Fixed/Snap", 1, 0, true, 0, 0.7f },
                { "WT:Moder/Cycles/Sine.wav", 2, -12, false, 0, 0.8f }, { "Fixed/Snap", 2, 0, true, 0, 0.8f },
                { "WT:Moder/Cycles/Sine.wav", 3, -5, false, 0, 0.9f },  { "Fixed/Rim", 1, 0, true, 0, 0.6f },
                { "WT:Moder/Cycles/Sine.wav", 2, -7, false, 0, 0.8f },  { "Fixed/Clap", 2, 0, true, 0, 0.8f } } },
            { "Oscillator/Bit Crush Hook  (1/8 + 1/16)", 1, true, {
                { "WT:Moder/Digital/BitReduced.wav", 2, 0, false, 0, 0.6f, 0.0f },  { "Fixed/BitGlitch", 1, 0, true, 0, 0.5f },
                { "WT:Moder/Digital/BitReduced.wav", 1, 12, false, 0, 0.5f, 0.3f }, { "WT:Moder/Digital/BitReduced.wav", 2, 7, false, 0, 0.6f, 0.5f },
                { "Fixed/KickDrive", 2, 0, true, 0, 1 },                    { "WT:Moder/Digital/BitReduced.wav", 2, 3, false, 0, 0.6f, 0.7f },
                { "Fixed/Laser", 2, 0, true, 0, 0.5f },                     { "WT:Moder/Digital/BitReduced.wav", 4, -2, false, 0.2f, 0.6f, 1.0f } } },
        };
        return all;
    }
    // An idea step's sound file: a OneShots .sfz, or a wavetable folder / .wav ("WT:" prefix)
    juce::File ideaSound (const char* sound)
    {
        const juce::String s (sound);
        if (s.startsWith ("WT:"))
            return ModerProcessor::wavetableRoot().getChildFile (s.substring (3));
        return ModerProcessor::oneShotRoot().getChildFile (s + ".sfz");
    }
    juce::File oneShotsRoot() { return ModerProcessor::oneShotRoot(); }
} // namespace

juce::StringArray waveChainIdeaProblems()
{
    juce::StringArray out;
    for (const auto& d : ideas())
    {
        double total = 0.0;
        juce::StringArray sounds;
        for (const auto& st : d.steps)
        {
            total += st.len;
            if (st.sound != nullptr && ! sounds.contains (st.sound))
            {
                sounds.add (st.sound);
                if (! ideaSound (st.sound).exists())
                    out.add (juce::String (d.name) + ": missing " + st.sound);
            }
        }
        if (d.sync && std::abs (total / 16.0 - std::round (total / 16.0)) > 1.0e-3)
            out.add (juce::String (d.name) + ": " + juce::String (total, 3) + " sixteenths, not whole bars");
        if ((int) d.steps.size() > kMaxWaveChainSteps || sounds.size() > kMaxWaveChainSources)
            out.add (juce::String (d.name) + ": too many steps or sounds");
    }
    return out;
}

//==============================================================================
juce::Colour chainSourceColour (int source)
{
    static const juce::uint32 colours[] = { 0xff2f9bff, 0xffff4f6d, 0xff22e3a0, 0xffffa41b, 0xffb18cff, 0xff5ad8ff,
                                            0xffff5cc8, 0xfffff06a, 0xff00c2a8, 0xffff7a2f, 0xff7b5cff, 0xff65d30d };
    return source < 0 ? juce::Colour (0xff8a90a6) : juce::Colour (colours[(size_t) source % std::size (colours)]);
}

const ChainThumbnails::Thumb* ChainThumbnails::get (const WaveChain* chain, int source)
{
    if (chain != of)
    {
        of = chain;
        cache.clear();
        made.clear();
    }
    if (chain == nullptr || source < 0 || (size_t) source >= chain->sources.size())
        return nullptr;
    if (cache.size() < chain->sources.size())
    {
        cache.resize (chain->sources.size());
        made.resize (chain->sources.size(), false);
    }
    if (! made[(size_t) source])
    {
        made[(size_t) source] = true;
        if (const auto* table = chain->table (source); table != nullptr && table->numFrames() > 0)
        {
            auto th = std::make_unique<Thumb>();
            float top = 1.0e-6f;
            for (const auto& fr : table->frames)
            {
                std::vector<float> cyc ((size_t) Thumb::kCycle, 0.0f);
                if (fr.numLevels() > 0)
                    for (int i = 0; i < Thumb::kCycle; ++i)
                        top = juce::jmax (top, std::abs (cyc[(size_t) i] = fr.level (0).read ((double) i / Thumb::kCycle)));
                th->cycles.push_back (std::move (cyc));
            }
            for (auto& cyc : th->cycles)
                for (auto& v : cyc)
                    v /= top;
            cache[(size_t) source] = std::move (th);
        }
        else if (const auto& ms = chain->sources[(size_t) source]; ms != nullptr)
            if (const auto* r = displayRegion (*ms))
            {
                const auto& b = *ms->samples[(size_t) r->sample];
                auto th = std::make_unique<Thumb>();
                th->root = r->keyCenter;
                th->keyTrack = r->keyTrack;
                const int frames = juce::jmax (1, r->end - r->start + 1);
                th->seconds = frames / juce::jmax (1.0, b.sampleRate);
                th->peaks.assign ((size_t) kColumns, 0.0f);
                float top = 1.0e-6f;
                for (int c = 0; c < kColumns; ++c)
                {
                    const int a = r->start + (int) ((long long) frames * c / kColumns);
                    const int z = juce::jmax (a + 1, r->start + (int) ((long long) frames * (c + 1) / kColumns));
                    float peak = 0.0f;
                    for (int i = a; i < z && i < b.frames(); ++i)
                    {
                        peak = juce::jmax (peak, std::abs (b.left[(size_t) i]));
                        if (b.stereo())
                            peak = juce::jmax (peak, std::abs (b.right[(size_t) i]));
                    }
                    th->peaks[(size_t) c] = peak;
                    top = juce::jmax (top, peak);
                }
                for (auto& p : th->peaks)
                    p = std::sqrt (p / top);   // a gentle curve: quiet tails stay visible
                cache[(size_t) source] = std::move (th);
            }
    }
    return cache[(size_t) source].get();
}

std::vector<juce::Rectangle<float>> layoutChain (ModerProcessor& processor, int slot, juce::Rectangle<float> area, float minWidth, float gap)
{
    const auto set = processor.waveChainSettings (slot);
    const int n = set.numSteps;
    std::vector<double> len ((size_t) n);
    double total = 0.0;
    for (int k = 0; k < n; ++k)
        total += len[(size_t) k] = set.stepSeconds (k);
    if (set.sync)
    {
        // Tempo sync: a true time scale (no minimum widths), so the steps sit on the beat grid behind them
        std::vector<juce::Rectangle<float>> out;
        const double perSecond = area.getWidth() / juce::jmax (total, 1.0e-9);
        double t = 0.0;
        for (int k = 0; k < n; ++k)
        {
            const float x0 = area.getX() + (float) (t * perSecond);
            t += len[(size_t) k];
            const float x1 = area.getX() + (float) (t * perSecond);
            out.push_back ({ x0, area.getY(), juce::jmax (2.0f, x1 - x0 - gap), area.getHeight() });
        }
        return out;
    }
    const float free = juce::jmax (0.0f, area.getWidth() - gap * (float) (n - 1) - minWidth * (float) n);
    std::vector<juce::Rectangle<float>> out;
    float x = area.getX();
    for (int k = 0; k < n; ++k)
    {
        const float w = minWidth + free * (float) (len[(size_t) k] / juce::jmax (total, 1.0e-9));
        out.push_back ({ x, area.getY(), w, area.getHeight() });
        x += w + gap;
    }
    return out;
}

void drawChain (juce::Graphics& g, ModerProcessor& processor, int slot, const WaveChain* chain, ChainThumbnails& thumbs,
                juce::Rectangle<float> area, juce::Colour accent, int selected, bool detailed)
{
    const auto set = processor.waveChainSettings (slot);
    const auto blocks = layoutChain (processor, slot, blocksArea (area, detailed), detailed ? 22.0f : 6.0f, detailed ? 5.0f : 2.0f);
    const int n = (int) blocks.size();
    const int ls = juce::jlimit (0, n - 1, set.loopStart), le = juce::jlimit (ls, n - 1, set.loopEnd);
    const bool loops = set.play != WaveChainPlay::Once;
    const float corner = detailed ? 6.0f : 3.0f;
    const auto& heads = processor.playheads (slot);

    // Tempo sync: the beat grid behind the steps (sixteenths faint, beats, bars strong and numbered)
    if (detailed && set.sync && n > 0)
    {
        double sixteenths = 0.0;
        for (int k = 0; k < n; ++k)
            sixteenths += set.steps[(size_t) k].sixteenths;
        const auto grid = blocksArea (area, true);
        const float perSixteenth = grid.getWidth() / (float) juce::jmax (sixteenths, 1.0e-6);
        const bool fine = perSixteenth >= 7.0f;   // sixteenth lines only when they don't crowd
        g.setFont (theme::font (9.5f, true));
        for (int s = 0; s <= (int) std::ceil (sixteenths); ++s)
        {
            const float x = grid.getX() + perSixteenth * (float) s;
            if (x > grid.getRight() + 0.5f)
                break;
            const bool bar = s % 16 == 0, beat = s % 4 == 0;
            if (! bar && ! beat && ! fine)
                continue;
            g.setColour (juce::Colours::white.withAlpha (bar ? 0.32f : beat ? 0.16f : 0.06f));
            g.fillRect (juce::Rectangle<float> (x - (bar ? 0.75f : 0.5f), grid.getY(), bar ? 1.5f : 1.0f, grid.getHeight()));
            if (bar || (beat && perSixteenth * 4.0f >= 28.0f))
            {
                const juce::String label = bar ? juce::String (s / 16 + 1) : juce::String (s / 16 + 1) + "." + juce::String (s % 16 / 4 + 1);
                g.setColour (juce::Colours::white.withAlpha (bar ? 0.6f : 0.35f));
                g.drawText (label, juce::Rectangle<float> (x + 3.0f, grid.getY() - 13.0f, 40.0f, 12.0f), juce::Justification::centredLeft);
            }
        }
    }

    for (int k = 0; k < n; ++k)
    {
        const auto& st = set.steps[(size_t) k];
        const auto b = blocks[(size_t) k];
        const bool rest = chain == nullptr || st.source < 0 || (size_t) st.source >= chain->sources.size();
        const auto c = chainSourceColour (rest ? -1 : st.source);
        const auto playing = heads.heads (k);
        const bool inLoop = loops && k >= ls && k <= le;

        // Body: key-tracked steps solid, fixed-pitch ones hatched; rests an empty outline
        if (rest)
        {
            g.setColour (juce::Colours::white.withAlpha (0.04f));
            g.fillRoundedRectangle (b, corner);
        }
        else
        {
            g.setColour (c.withAlpha (st.keyTrack ? 0.16f : 0.07f));
            g.fillRoundedRectangle (b, corner);
            if (! st.keyTrack)
            {
                juce::Graphics::ScopedSaveState save (g);
                juce::Path clip;
                clip.addRoundedRectangle (b, corner);
                g.reduceClipRegion (clip);
                g.setColour (c.withAlpha (0.22f));
                const float step = detailed ? 8.0f : 5.0f;
                for (float x = b.getX() - b.getHeight(); x < b.getRight(); x += step)
                    g.drawLine (x, b.getBottom(), x + b.getHeight(), b.getY(), 1.0f);
            }
        }
        if (! playing.empty())
        {
            g.setColour (c.withAlpha (0.18f));
            g.fillRoundedRectangle (b, corner);
        }

        // The waveform: exactly the stretch the step plays, at its level
        auto wave = detailed ? b.withTrimmedTop (18.0f).withTrimmedBottom (18.0f).reduced (3.0f, 0.0f) : b.reduced (1.5f, 2.0f);
        if (const auto* th = rest ? nullptr : thumbs.get (chain, st.source); th != nullptr && ! th->cycles.empty())
            {
                // An oscillator: its frame (Start picks it) as a signed trace, as many cycles as fit legibly
                const auto& cyc = th->cycles[(size_t) juce::jlimit (0, (int) th->cycles.size() - 1,
                                                                    juce::roundToInt (st.start * (float) (th->cycles.size() - 1)))];
                const double note = (st.keyTrack ? 60.0 : (double) st.fixedKey) + st.semitones + st.cents / 100.0;
                const double actual = 261.63 * std::exp2 ((note - 60.0) / 12.0) * set.stepSeconds (k);
                const double shown = juce::jlimit (1.0, juce::jmax (1.0, wave.getWidth() / 14.0), actual);
                const float mid = wave.getCentreY(), half = wave.getHeight() * 0.45f * juce::jlimit (0.0f, 1.0f, st.level);
                juce::Path p;
                const int cols = juce::jmax (2, (int) wave.getWidth());
                for (int x = 0; x <= cols; ++x)
                {
                    const double ph = shown * x / cols;
                    const auto i = (size_t) ((int) ((ph - std::floor (ph)) * ChainThumbnails::Thumb::kCycle) % ChainThumbnails::Thumb::kCycle);
                    const float y = mid - cyc[i] * half;
                    if (x == 0)
                        p.startNewSubPath (wave.getX(), y);
                    else
                        p.lineTo (wave.getX() + (float) x, y);
                }
                g.setColour (c.withAlpha (0.9f));
                g.strokePath (p, juce::PathStrokeType (detailed ? 1.6f : 1.0f));
            }
            else if (th != nullptr)
            {
                const auto s = stepStretch (set, k, *th);
                const float visible = (float) juce::jlimit (0.0, 1.0, (1.0 - s.from) / juce::jmax (s.span, 1.0e-9));
                const int cols = juce::jmax (1, (int) (wave.getWidth() * visible));
                const float mid = wave.getCentreY(), half = wave.getHeight() * 0.5f * juce::jlimit (0.0f, 1.0f, st.level);
                juce::Path p;
                p.startNewSubPath (wave.getX(), mid);
                std::vector<float> h ((size_t) cols + 1);
                for (int x = 0; x <= cols; ++x)
                {
                    const double frac = s.from + s.span * x / juce::jmax (1.0f, wave.getWidth());
                    const int idx = juce::jlimit (0, ChainThumbnails::kColumns - 1, (int) (frac * ChainThumbnails::kColumns));
                    h[(size_t) x] = th->peaks[(size_t) idx] * half;
                    p.lineTo (wave.getX() + (float) x, mid - h[(size_t) x]);
                }
                for (int x = cols; x >= 0; --x)
                    p.lineTo (wave.getX() + (float) x, mid + h[(size_t) x]);
                p.closeSubPath();
                g.setColour (c.withAlpha (0.85f));
                g.fillPath (p);
                if (detailed && visible < 0.999f)   // the sound ends before the step does
                {
                    const float endX = wave.getX() + (float) cols;
                    g.setColour (juce::Colours::white.withAlpha (0.25f));
                    g.drawLine (endX, mid - 4.0f, endX, mid + 4.0f, 1.0f);
                }
            }

        // Crossfade in: the ramp the step fades up along (the previous one fades out under it)
        if (st.fade > 0.0f)   // step 1 too: it fades in from the last step when the loop wraps
        {
            const float fw = b.getWidth() * st.fade;
            juce::Path ramp;
            ramp.startNewSubPath (b.getX(), b.getBottom());
            ramp.lineTo (b.getX() + fw, b.getY());
            ramp.lineTo (b.getX(), b.getY());
            ramp.closeSubPath();
            g.setColour (kDeep.withAlpha (0.45f));
            g.fillPath (ramp);
            g.setColour (juce::Colours::white.withAlpha (0.65f));
            g.drawLine (b.getX(), b.getBottom(), b.getX() + fw, b.getY(), 1.2f);
        }

        // Outline: selected bright, else the sound's colour
        g.setColour (k == selected ? accent : rest ? juce::Colours::white.withAlpha (0.25f) : c.withAlpha (0.55f));
        g.drawRoundedRectangle (b.reduced (0.5f), corner, k == selected ? 2.2f : 1.0f);
        if (! detailed && inLoop)
        {
            g.setColour (accent);
            g.fillRect (b.withHeight (2.0f));
        }

        for (const auto& hd : playing)
        {
            const float x = b.getX() + b.getWidth() * juce::jlimit (0.0f, 1.0f, hd.position);
            g.setColour (juce::Colours::white.withAlpha (0.9f));
            g.fillRect (juce::Rectangle<float> (x - 0.75f, b.getY() + 1.0f, 1.5f, b.getHeight() - 2.0f));
        }

        if (! detailed)
            continue;

        // Labels: number, pitch (fixed: a pin and its note), sound name
        auto top = b.reduced (6.0f, 2.0f).removeFromTop (16.0f);
        g.setFont (theme::font (10.0f, true));
        g.setColour (juce::Colours::white.withAlpha (k == selected ? 0.95f : 0.6f));
        g.drawText (juce::String (k + 1).paddedLeft ('0', 2), top, juce::Justification::centredLeft);
        if (! rest && b.getWidth() > 44.0f)
        {
            juce::String tag;
            if (st.keyTrack)
                tag = st.semitones == 0 && std::abs (st.cents) < 0.5f ? juce::String ("KEY") : signedText (st.semitones, "");
            else
            {
                tag = noteName (st.fixedKey + st.semitones);
                drawPin (g, { top.getRight() - juce::GlyphArrangement::getStringWidth (g.getCurrentFont(), tag) - 9.0f, top.getCentreY() }, c);
            }
            g.setColour (st.keyTrack ? juce::Colours::white.withAlpha (0.8f) : c);
            g.drawText (tag, top, juce::Justification::centredRight);
        }
        auto bottom = b.reduced (6.0f, 2.0f).removeFromBottom (16.0f);
        if (b.getWidth() > 64.0f)   // its length: a note value when synced
        {
            g.setFont (theme::font (10.0f, true));
            g.setColour (juce::Colours::white.withAlpha (0.55f));
            g.drawText (set.sync ? sixteenthsText (st.sixteenths) : secondsText (st.seconds), bottom.removeFromRight (40.0f),
                        juce::Justification::centredRight);
        }
        g.setFont (theme::font (10.0f));
        g.setColour (juce::Colours::white.withAlpha (rest ? 0.4f : 0.75f));
        juce::String name = rest ? juce::String ("REST")
                                 : (size_t) st.source < chain->names.size() ? juce::String (chain->names[(size_t) st.source]) : juce::String();
        if (const auto* tb = rest ? nullptr : chain->table (st.source); tb != nullptr && tb->numFrames() > 1)
            name = "F" + juce::String (juce::roundToInt (st.start * (float) (tb->numFrames() - 1)) + 1) + "  " + name; // its frame
        g.drawFittedText (name, bottom.toNearestInt(), juce::Justification::centredLeft, 1, 0.7f);
        // The crossfade handle (also where a fade starts from)
        {
            const auto h =juce::Point<float> (b.getX() + b.getWidth() * st.fade, b.getY() + 9.0f);
            g.setColour (k == selected ? accent : juce::Colours::white.withAlpha (0.35f));
            g.fillEllipse (juce::Rectangle<float> (7.0f, 7.0f).withCentre (h));
        }
    }

    if (! detailed || n == 0)
        return;
    // The loop bracket
    auto lane = area.withHeight (18.0f);
    if (! loops)
    {
        g.setColour (juce::Colours::white.withAlpha (0.4f));
        g.setFont (theme::font (10.0f, true));
        g.drawText ("PLAYS ONCE, THE LAST STEP RINGS OUT", lane.withTrimmedLeft (4.0f), juce::Justification::centredLeft);
        return;
    }
    const float x0 = blocks[(size_t) ls].getX(), x1 = blocks[(size_t) le].getRight(), y = lane.getCentreY() + 2.0f;
    g.setColour (accent);
    g.fillRect (juce::Rectangle<float> (x0, y - 1.0f, x1 - x0, 2.0f));
    for (const float x : { x0, x1 })
        g.fillRoundedRectangle (juce::Rectangle<float> (7.0f, 14.0f).withCentre ({ x, y }), 2.0f);
    g.setFont (theme::font (10.0f, true));
    const juce::String label = set.play == WaveChainPlay::PingPong ? "PING-PONG" : "LOOP";
    const float tw = juce::GlyphArrangement::getStringWidth (g.getCurrentFont(), label) + 12.0f;
    const auto tag = juce::Rectangle<float> (tw, 14.0f).withCentre ({ (x0 + x1) * 0.5f, y });
    g.setColour (kDeep);
    g.fillRect (tag);
    g.setColour (accent);
    g.drawText (label, tag, juce::Justification::centred);
}

//==============================================================================
/** A small rotary value: label above, value below. Drag up / down (shift: fine), double-click resets, wheel nudges. */
class WaveChainEditorPanel::Dial final : public juce::Component, public juce::SettableTooltipClient
{
public:
    Dial (juce::String n, const params::StoreField& f, juce::Colour c, std::function<juce::String (float)> fmt, bool integer = false)
        : name (std::move (n)), minV (f.min), maxV (f.max), def (f.def), value (f.def), colour (c), format (std::move (fmt)), snap (integer ? 1.0f : 0.0f) {}

    std::function<void (float)> onChange;

    void setValue (float v)
    {
        v = juce::jlimit (minV, maxV, v);
        if (! juce::exactlyEqual (v, value))
        {
            value = v;
            repaint();
        }
    }

    void paint (juce::Graphics& g) override
    {
        const float alpha = isEnabled() ? 1.0f : theme::disabledAlpha * 0.6f;
        auto b = getLocalBounds().toFloat();
        g.setFont (theme::font (10.0f, true));
        g.setColour (muted().withMultipliedAlpha (alpha));
        g.drawText (name.toUpperCase(), b.removeFromTop (14.0f), juce::Justification::centred);
        auto text = b.removeFromBottom (15.0f);
        const float size = juce::jmin (b.getWidth(), b.getHeight()) - 4.0f;
        const auto dial = b.withSizeKeepingCentre (size, size);
        const auto centre = dial.getCentre();
        const float r = size * 0.5f, lw = juce::jmax (3.0f, size * 0.11f);
        constexpr float a0 = -2.4f, a1 = 2.4f;
        const float norm = (value - minV) / (maxV - minV);
        const float from = minV < 0.0f && maxV > 0.0f ? a0 + (a1 - a0) * (-minV / (maxV - minV)) : a0;
        const float to = a0 + (a1 - a0) * norm;
        juce::Path track, arc;
        track.addCentredArc (centre.x, centre.y, r - lw, r - lw, 0.0f, a0, a1, true);
        arc.addCentredArc (centre.x, centre.y, r - lw, r - lw, 0.0f, juce::jmin (from, to), juce::jmax (from, to), true);
        g.setColour (theme::track.withMultipliedAlpha (alpha));
        g.strokePath (track, juce::PathStrokeType (lw, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        g.setColour (colour.withMultipliedAlpha (alpha));
        g.strokePath (arc, juce::PathStrokeType (lw, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        g.setColour (ink().withMultipliedAlpha (alpha));
        g.drawLine ({ centre.getPointOnCircumference (r * 0.18f, to), centre.getPointOnCircumference (r - lw * 2.4f, to) }, 2.0f);
        g.setFont (theme::font (11.0f, true));
        g.drawText (format (value), text, juce::Justification::centred);
    }

    void mouseDown (const juce::MouseEvent&) override { startValue = value; }
    void mouseDrag (const juce::MouseEvent& e) override
    {
        const float scale = e.mods.isShiftDown() ? 1500.0f : 160.0f;
        set (startValue - (float) e.getDistanceFromDragStartY() / scale * (maxV - minV));
    }
    void mouseDoubleClick (const juce::MouseEvent&) override { set (def); }
    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails& w) override
    {
        set (snap > 0.0f ? value + (w.deltaY > 0.0f ? snap : w.deltaY < 0.0f ? -snap : 0.0f) : value + w.deltaY * (maxV - minV) * 0.05f);
    }

    // Snap values to multiples of this (0: continuous; integer dials snap to 1)
    void setSnap (float s) { snap = s; }
    void setLabel (const juce::String& n)
    {
        if (n != name)
        {
            name = n;
            repaint();
        }
    }

private:
    void set (float v)
    {
        if (snap > 0.0f)
            v = (float) juce::roundToInt (v / snap) * snap;
        v = juce::jlimit (minV, maxV, v);
        if (juce::exactlyEqual (v, value))
            return;
        value = v;
        repaint();
        if (onChange)
            onChange (value);
    }

    juce::String name;
    const float minV, maxV, def;
    float value, startValue = 0.0f;
    juce::Colour colour;
    std::function<juce::String (float)> format;
    float snap;
};

//==============================================================================
/** A row of pill chips, one selected. */
class WaveChainEditorPanel::Chips final : public juce::Component, public juce::SettableTooltipClient
{
public:
    Chips (juce::StringArray i, juce::Colour c) : items (std::move (i)), colour (c) {}

    std::function<void (int)> onSelect;
    void setSelected (int s) { if (s != selected) { selected = s; repaint(); } }

    void paint (juce::Graphics& g) override
    {
        const int n = juce::jmax (1, items.size());
        const float w = (float) getWidth() / (float) n;
        for (int i = 0; i < items.size(); ++i)
        {
            const auto r = juce::Rectangle<float> (w * (float) i, 0.0f, w, (float) getHeight()).reduced (2.0f, 1.0f);
            const bool on = i == selected;
            g.setColour (on ? colour.withAlpha (0.22f) : theme::panel);
            g.fillRoundedRectangle (r, r.getHeight() * 0.5f);
            g.setColour (on ? colour : line());
            g.drawRoundedRectangle (r.reduced (0.5f), r.getHeight() * 0.5f, on ? 1.6f : 1.0f);
            g.setColour (on ? ink() : theme::text);
            g.setFont (theme::font (11.0f, on));
            g.drawFittedText (items[i], r.toNearestInt(), juce::Justification::centred, 1, 0.8f);
        }
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        const int i = juce::jlimit (0, items.size() - 1, (int) ((float) e.x / juce::jmax (1.0f, (float) getWidth() / (float) items.size())));
        selected = i;
        repaint();
        if (onSelect)
            onSelect (i);
    }

private:
    juce::StringArray items;
    juce::Colour colour;
    int selected = 0;
};

//==============================================================================
/** The chain's sounds: one row each, with how many steps use it. Click for replace / remove. */
class WaveChainEditorPanel::SoundList final : public juce::Component
{
public:
    explicit SoundList (WaveChainEditorPanel& o) : owner (o) {}
    static constexpr int kRow = 22;

    void paint (juce::Graphics& g) override
    {
        const auto paths = owner.processor.waveChainSources (owner.slot);
        if (paths.isEmpty())
        {
            g.setColour (theme::text);
            g.setFont (theme::font (11.5f));
            g.drawFittedText ("No sounds yet. ADD SOUND, drop files on the chain, or try IDEAS for a starter chain.",
                              getLocalBounds(), juce::Justification::topLeft, 3, 0.9f);
            return;
        }
        const int n = owner.numSteps();
        for (int s = 0; s < paths.size(); ++s)
        {
            auto r = juce::Rectangle<int> (0, s * kRow, getWidth(), kRow);
            if (r.getBottom() > getHeight())
            {
                g.setColour (muted());
                g.drawText ("+ " + juce::String (paths.size() - s) + " more", r, juce::Justification::centredLeft);
                break;
            }
            int uses = 0;
            for (int k = 0; k < n; ++k)
                uses += juce::roundToInt (owner.step (k, params::StSource)) == s ? 1 : 0;
            const bool missing = owner.chain != nullptr && (size_t) s < owner.chain->sources.size()
                                 && owner.chain->sampled (s) == nullptr && owner.chain->table (s) == nullptr;
            g.setColour (chainSourceColour (s));
            g.fillEllipse (r.removeFromLeft (14).toFloat().withSizeKeepingCentre (9.0f, 9.0f));
            r.removeFromLeft (4);
            g.setColour (muted());
            g.setFont (theme::font (10.5f));
            g.drawText ("x", r.removeFromRight (16), juce::Justification::centred);
            g.drawText (juce::String (uses) + (uses == 1 ? " step" : " steps"), r.removeFromRight (56), juce::Justification::centredRight);
            g.setColour (missing ? juce::Colour (0xffff4f6d) : ink());
            g.setFont (theme::font (11.5f, true));
            g.drawFittedText (juce::File (ModerProcessor::resolveStoredPath (paths[s])).getFileNameWithoutExtension() + (missing ? "  (missing)" : ""),
                              r, juce::Justification::centredLeft, 1, 0.8f);
        }
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        const int s = e.y / kRow;
        if (s < 0 || s >= owner.processor.waveChainSources (owner.slot).size())
            return;
        if (e.x >= getWidth() - 16)
        {
            owner.processor.removeWaveChainSource (owner.slot, s);
            owner.refreshInspector();
            repaint();
            return;
        }
        juce::PopupMenu menu;
        menu.addItem (1, "Use for the selected step");
        menu.addItem (2, "Replace...");
        menu.addItem (3, "Remove (its steps become rests)");
        juce::Component::SafePointer<WaveChainEditorPanel> safe (&owner);
        menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (this), [safe, s] (int r)
        {
            if (safe == nullptr)
                return;
            if (r == 1)
                safe->setStep (safe->selected, params::StSource, (float) s);
            else if (r == 2)
                safe->browseSound ([safe, s] (const juce::File& f)
                {
                    if (safe != nullptr)
                        safe->processor.replaceWaveChainSource (safe->slot, s, f);
                });
            else if (r == 3)
                safe->processor.removeWaveChainSource (safe->slot, s);
            if (safe != nullptr)
            {
                safe->refreshInspector();
                safe->sounds->repaint();
            }
        });
    }

private:
    WaveChainEditorPanel& owner;
};

//==============================================================================
/** The chain (steps as blocks, loop bracket) and the pitch contour under it. */
class WaveChainEditorPanel::Canvas final : public juce::Component
{
public:
    explicit Canvas (WaveChainEditorPanel& o) : owner (o) { setWantsKeyboardFocus (false); }

    juce::Rectangle<float> chainArea() const
    {
        auto b = getLocalBounds().toFloat().reduced (10.0f);
        return b.withTrimmedRight (46.0f).removeFromTop (b.getHeight() * 0.68f);
    }
    juce::Rectangle<float> plusArea() const
    {
        const auto c = chainArea();
        return { c.getRight() + 8.0f, c.getY() + kTopLane, 38.0f, c.getHeight() - kTopLane };
    }
    juce::Rectangle<float> contourArea() const
    {
        const auto c = chainArea();
        auto b = getLocalBounds().toFloat().reduced (10.0f);
        return b.withTop (c.getBottom() + 12.0f).withRight (c.getRight());
    }
    std::vector<juce::Rectangle<float>> blocks() const
    {
        return layoutChain (owner.processor, owner.slot, blocksArea (chainArea(), true), 22.0f, 5.0f);
    }
    int blockAt (juce::Point<float> p, bool anyHeight = false) const
    {
        const auto bs = blocks();
        for (int k = 0; k < (int) bs.size(); ++k)
            if (anyHeight ? (p.x >= bs[(size_t) k].getX() - 2.5f && p.x <= bs[(size_t) k].getRight() + 2.5f) : bs[(size_t) k].contains (p))
                return k;
        return -1;
    }

    // The value a step's contour dot shows (semitones; fixed steps relative to C4)
    float pitchOf (int k) const
    {
        const bool tracked = owner.step (k, params::StKeyTrack) > 0.5f;
        const float semis = owner.step (k, params::StSemis) + owner.step (k, params::StCents) / 100.0f;
        return tracked ? semis : owner.step (k, params::StKey) - 60.0f + semis;
    }
    float contourY (float v) const
    {
        const auto a = contourArea().reduced (0.0f, 8.0f);
        return a.getCentreY() - juce::jlimit (-24.0f, 24.0f, v) / 24.0f * a.getHeight() * 0.5f;
    }

    void paint (juce::Graphics& g) override
    {
        auto b = getLocalBounds().toFloat();
        g.setColour (kDeep);
        g.fillRoundedRectangle (b, 10.0f);
        g.setColour (kDeepEdge);
        g.drawRoundedRectangle (b.reduced (0.5f), 10.0f, 1.0f);

        if (owner.processor.waveChainSources (owner.slot).isEmpty())
        {
            g.setColour (juce::Colours::white.withAlpha (0.75f));
            g.setFont (theme::font (14.0f, true));
            g.drawText ("DROP SAMPLES HERE, ADD A SOUND, OR PICK AN IDEA", chainArea(), juce::Justification::centred);
        }
        drawChain (g, owner.processor, owner.slot, owner.chain.get(), owner.thumbs, chainArea(), owner.accent, owner.selected, true);

        // Audition buttons: play the step alone (tracked steps as C4, fixed ones at their note)
        if (playing >= 0 && juce::Time::getMillisecondCounterHiRes() > playUntil)
            playing = -1;
        {
            const auto bs = blocks();
            for (int k = 0; k < (int) bs.size(); ++k)
            {
                if (! hasPlayButton (bs[(size_t) k]) || owner.step (k, params::StSource) < 0.0f)
                    continue;
                const auto r = playButtonArea (bs[(size_t) k]);
                const bool lit = k == playing;
                g.setColour (lit ? owner.accent : juce::Colours::black.withAlpha (0.45f));
                g.fillEllipse (r);
                g.setColour (juce::Colours::white.withAlpha (lit ? 1.0f : 0.8f));
                juce::Path tri;
                const auto c = r.getCentre().translated (0.8f, 0.0f);
                tri.addTriangle (c.x - 3.0f, c.y - 4.0f, c.x - 3.0f, c.y + 4.0f, c.x + 4.0f, c.y);
                g.fillPath (tri);
            }
        }

        // Moving a step: where it lands
        if (drag == Drag::Move && moveTo >= 0)
        {
            const auto bs = blocks();
            const auto t = bs[(size_t) juce::jlimit (0, (int) bs.size() - 1, moveTo)];
            const float x = moveTo > dragStep ? t.getRight() + 2.5f : t.getX() - 2.5f;
            g.setColour (owner.accent);
            g.fillRect (juce::Rectangle<float> (x - 1.5f, t.getY() - 4.0f, 3.0f, t.getHeight() + 8.0f));
        }

        // Add a step
        const auto plus = plusArea();
        g.setColour (juce::Colours::white.withAlpha (hoverPlus ? 0.14f : 0.06f));
        g.fillRoundedRectangle (plus, 6.0f);
        g.setColour (juce::Colours::white.withAlpha (owner.numSteps() < kMaxWaveChainSteps ? 0.7f : 0.25f));
        g.setFont (theme::font (22.0f, true));
        g.drawText ("+", plus, juce::Justification::centred);

        paintContour (g);
    }

    void paintContour (juce::Graphics& g)
    {
        const auto area = contourArea();
        const auto bs = blocks();
        g.setColour (juce::Colours::white.withAlpha (0.08f));
        for (const float v : { -24.0f, -12.0f, 12.0f, 24.0f })
            g.drawHorizontalLine (juce::roundToInt (contourY (v)), area.getX(), area.getRight());
        g.setColour (juce::Colours::white.withAlpha (0.22f));
        g.drawHorizontalLine (juce::roundToInt (contourY (0.0f)), area.getX(), area.getRight());
        g.setFont (theme::font (9.5f, true));
        g.setColour (juce::Colours::white.withAlpha (0.45f));
        g.drawText ("PITCH", area.withHeight (12.0f), juce::Justification::topLeft);
        g.drawText ("+12", juce::Rectangle<float> (area.getRight() - 30.0f, contourY (12.0f) - 7.0f, 30.0f, 14.0f), juce::Justification::centredRight);
        g.drawText ("-12", juce::Rectangle<float> (area.getRight() - 30.0f, contourY (-12.0f) - 7.0f, 30.0f, 14.0f), juce::Justification::centredRight);

        // Key-tracked steps make the melody line (relative to the played note); fixed ones stand apart as pins
        juce::Path melody;
        bool started = false;
        for (int k = 0; k < (int) bs.size(); ++k)
        {
            const bool rest = owner.step (k, params::StSource) < 0.0f;
            if (rest || owner.step (k, params::StKeyTrack) < 0.5f)
                continue;
            const juce::Point<float> p { bs[(size_t) k].getCentreX(), contourY (pitchOf (k)) };
            if (! started)
                melody.startNewSubPath (p);
            else
                melody.lineTo (p);
            started = true;
        }
        g.setColour (owner.accent.withAlpha (0.6f));
        g.strokePath (melody, juce::PathStrokeType (1.6f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        for (int k = 0; k < (int) bs.size(); ++k)
        {
            const int src = juce::roundToInt (owner.step (k, params::StSource));
            if (src < 0)
                continue;
            const bool tracked = owner.step (k, params::StKeyTrack) > 0.5f;
            const juce::Point<float> p { bs[(size_t) k].getCentreX(), contourY (pitchOf (k)) };
            const auto c = chainSourceColour (src);
            const float r = k == owner.selected ? 6.5f : 5.0f;
            if (tracked)
            {
                g.setColour (c);
                g.fillEllipse (juce::Rectangle<float> (r * 2.0f, r * 2.0f).withCentre (p));
            }
            else
            {
                const auto sq = juce::Rectangle<float> (r * 2.0f, r * 2.0f).withCentre (p);
                g.setColour (kDeep);
                g.fillRect (sq);
                g.setColour (c);
                g.drawRect (sq, 1.8f);
            }
            if (k == owner.selected)
            {
                g.setColour (juce::Colours::white);
                g.drawEllipse (juce::Rectangle<float> (r * 2.0f + 5.0f, r * 2.0f + 5.0f).withCentre (p), 1.2f);
                const int semis = juce::roundToInt (owner.step (k, params::StSemis));
                const juce::String txt = tracked ? signedText (semis, " st") : noteName (juce::roundToInt (owner.step (k, params::StKey)) + semis);
                g.setFont (theme::font (10.5f, true));
                g.drawText (txt, juce::Rectangle<float> (70.0f, 14.0f).withCentre (p.translated (0.0f, p.y > area.getCentreY() ? -15.0f : 15.0f)),
                            juce::Justification::centred);
            }
        }
    }

    void mouseMove (const juce::MouseEvent& e) override
    {
        const bool over = plusArea().contains (e.position);
        if (over != hoverPlus)
        {
            hoverPlus = over;
            repaint();
        }
        const auto what = hit (e.position);
        setMouseCursor (what.drag == Drag::Length || what.drag == Drag::LoopStart || what.drag == Drag::LoopEnd || what.drag == Drag::Fade
                            ? juce::MouseCursor::LeftRightResizeCursor
                        : what.drag == Drag::Pitch ? juce::MouseCursor::UpDownResizeCursor
                        : what.step >= 0 || over   ? juce::MouseCursor::PointingHandCursor
                                                   : juce::MouseCursor::NormalCursor);
    }
    void mouseExit (const juce::MouseEvent&) override
    {
        hoverPlus = false;
        repaint();
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        if (plusArea().contains (e.position))
        {
            owner.addStep (owner.numSteps() - 1);
            return;
        }
        const auto what = hit (e.position);
        drag = what.drag;
        dragStep = what.step;
        moveTo = -1;
        if (what.step >= 0 && what.drag != Drag::LoopStart && what.drag != Drag::LoopEnd)
            owner.select (what.step);
        if (e.mods.isPopupMenu() && what.step >= 0)
        {
            drag = Drag::None;
            owner.stepMenu (what.step);
            return;
        }
        const int k = what.step;
        switch (drag)
        {
            case Drag::Play:
                owner.processor.auditionWaveChainStep (owner.slot, k);
                playing = k;
                playUntil = juce::Time::getMillisecondCounterHiRes() + 1000.0 * juce::jmax (0.25, owner.processor.waveChainSettings (owner.slot).stepSeconds (k));
                drag = Drag::None;
                repaint();
                break;
            case Drag::Length:
                startValue = owner.step (k, owner.processor.chainValue (owner.slot, params::ChSync) > 0.5f ? params::StSixteenths : params::StSeconds);
                break;
            case Drag::Level: startValue = owner.step (k, params::StLevel); break;
            case Drag::Pitch:
                startValue = owner.step (k, owner.step (k, params::StKeyTrack) > 0.5f ? params::StSemis : params::StKey);
                break;
            default: break;
        }
    }

    void mouseDrag (const juce::MouseEvent& e) override
    {
        const int k = dragStep;
        const float dx = (float) e.getDistanceFromDragStartX(), dy = (float) e.getDistanceFromDragStartY();
        const auto bs = blocks();
        switch (drag)
        {
            case Drag::Length:
                if (owner.processor.chainValue (owner.slot, params::ChSync) > 0.5f)
                {
                    // Snaps through the note values (straight, dotted, triplet), one per 22 px
                    const int d = juce::jlimit (0, params::kNumChainDivisions - 1,
                                                params::nearestChainDivision (startValue) + juce::roundToInt (dx / 22.0f));
                    owner.setStep (k, params::StSixteenths, params::chainDivisions[d].sixteenths);
                }
                else
                    owner.setStep (k, params::StSeconds, startValue * std::exp2 (dx / (e.mods.isShiftDown() ? 600.0f : 150.0f)));
                break;
            case Drag::Fade:
            {
                const auto b = bs[(size_t) k];
                owner.setStep (k, params::StFade, juce::jlimit (0.0f, 1.0f, (e.position.x - b.getX()) / b.getWidth()));
                break;
            }
            case Drag::Body:
                if (std::abs (dx) > 8.0f && std::abs (dx) > std::abs (dy))
                    drag = Drag::Move;
                else if (std::abs (dy) > 6.0f)
                {
                    drag = Drag::Level;
                    startValue = owner.step (k, params::StLevel);
                }
                break;
            case Drag::Level:
                owner.setStep (k, params::StLevel, startValue - dy / (e.mods.isShiftDown() ? 600.0f : 150.0f));
                break;
            case Drag::Move:
                moveTo = blockAt (e.position.withY (bs.front().getCentreY()), true);
                if (moveTo < 0)
                    moveTo = e.position.x < bs.front().getX() ? 0 : (int) bs.size() - 1;
                break;
            case Drag::LoopStart:
            case Drag::LoopEnd:
            {
                int at = blockAt (e.position.withY (bs.front().getCentreY()), true);
                if (at < 0)
                    at = e.position.x < bs.front().getX() ? 0 : (int) bs.size() - 1;
                const int ls = juce::roundToInt (owner.processor.chainValue (owner.slot, params::ChLoopStart));
                const int le = juce::jmin (juce::roundToInt (owner.processor.chainValue (owner.slot, params::ChLoopEnd)), (int) bs.size() - 1);
                if (drag == Drag::LoopStart)
                    owner.processor.setChainValue (owner.slot, params::ChLoopStart, (float) juce::jmin (at, le));
                else
                    owner.processor.setChainValue (owner.slot, params::ChLoopEnd, (float) juce::jmax (at, ls));
                break;
            }
            case Drag::Pitch:
            {
                const float perSemi = contourArea().reduced (0.0f, 8.0f).getHeight() * 0.5f / 24.0f;
                const bool tracked = owner.step (k, params::StKeyTrack) > 0.5f;
                owner.setStep (k, tracked ? params::StSemis : params::StKey, (float) juce::roundToInt (startValue - dy / perSemi));
                break;
            }
            case Drag::None:
            case Drag::Play:
                break;
        }
        owner.refreshInspector();
        repaint();
    }

    void mouseUp (const juce::MouseEvent&) override
    {
        if (drag == Drag::Move && moveTo >= 0 && moveTo != dragStep)
        {
            owner.processor.moveWaveChainStep (owner.slot, dragStep, moveTo);
            owner.select (moveTo);
        }
        drag = Drag::None;
        moveTo = -1;
        repaint();
    }

    void mouseDoubleClick (const juce::MouseEvent& e) override
    {
        const auto what = hit (e.position);
        if (what.step >= 0 && (what.drag == Drag::Body || what.drag == Drag::Pitch))
            owner.toggleFixed (what.step);
    }

    void mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& w) override
    {
        const int k = hit (e.position).step;
        if (k < 0 || juce::exactlyEqual (w.deltaY, 0.0f))
            return;
        const bool tracked = owner.step (k, params::StKeyTrack) > 0.5f;
        const int field = tracked ? params::StSemis : params::StKey;
        owner.setStep (k, field, owner.step (k, field) + (w.deltaY > 0.0f ? 1.0f : -1.0f));
        owner.select (k);
    }

private:
    enum class Drag { None, Length, Fade, Body, Level, Move, LoopStart, LoopEnd, Pitch, Play };
    struct Hit
    {
        Drag drag = Drag::None;
        int step = -1;
    };

    Hit hit (juce::Point<float> p) const
    {
        const auto bs = blocks();
        if (bs.empty())
            return {};
        // The loop bracket's ends
        if (p.y < chainArea().getY() + kTopLane && owner.processor.chainValue (owner.slot, params::ChPlay) > 0.5f)
        {
            const int n = (int) bs.size();
            const int ls = juce::jlimit (0, n - 1, juce::roundToInt (owner.processor.chainValue (owner.slot, params::ChLoopStart)));
            const int le = juce::jlimit (ls, n - 1, juce::roundToInt (owner.processor.chainValue (owner.slot, params::ChLoopEnd)));
            if (std::abs (p.x - bs[(size_t) le].getRight()) < 9.0f)
                return { Drag::LoopEnd, le };
            if (std::abs (p.x - bs[(size_t) ls].getX()) < 9.0f)
                return { Drag::LoopStart, ls };
            return {};
        }
        // A contour dot
        if (contourArea().contains (p))
        {
            const int k = blockAt (p.withY (bs.front().getCentreY()), true);
            if (k >= 0 && owner.step (k, params::StSource) >= 0.0f && std::abs (p.y - contourY (pitchOf (k))) < 12.0f)
                return { Drag::Pitch, k };
            return { Drag::None, k };
        }
        for (int k = 0; k < (int) bs.size(); ++k)
        {
            const auto b = bs[(size_t) k];
            if (! b.expanded (4.0f, 0.0f).contains (p))
                continue;
            if (hasPlayButton (b) && owner.step (k, params::StSource) >= 0.0f && playButtonArea (b).expanded (3.0f).contains (p))
                return { Drag::Play, k };
            if (juce::Point<float> (b.getX() + b.getWidth() * owner.step (k, params::StFade), b.getY() + 9.0f).getDistanceFrom (p) < 9.0f)
                return { Drag::Fade, k };
            if (std::abs (p.x - b.getRight()) < 6.0f)
                return { Drag::Length, k };
            if (b.contains (p))
                return { Drag::Body, k };
        }
        return {};
    }

    WaveChainEditorPanel& owner;
    Drag drag = Drag::None;
    int dragStep = -1, moveTo = -1;
    float startValue = 0.0f;
    bool hoverPlus = false;
    int playing = -1;        // the step being auditioned (its button lit), until playUntil (ms)
    double playUntil = 0.0;
};

//==============================================================================
WaveChainEditorPanel::WaveChainEditorPanel (ModerProcessor& p, int slotKey)
    : processor (p), slot (slotKey), accent (ui::slotAccent (slotKey))
{
    setWantsKeyboardFocus (true);
    canvas = std::make_unique<Canvas> (*this);
    addAndMakeVisible (*canvas);
    sounds = std::make_unique<SoundList> (*this);
    addAndMakeVisible (*sounds);

    trackMode = std::make_unique<Chips> (juce::StringArray { "KEY TRACK", "FIXED PITCH" }, accent);
    trackMode->setTooltip ("Key track: the step follows the keyboard. Fixed pitch: it plays at Key whatever note is held (double-click a step, or F)");
    trackMode->onSelect = [this] (int i) { setStep (selected, params::StKeyTrack, i == 0 ? 1.0f : 0.0f); refreshInspector(); };
    addAndMakeVisible (*trackMode);

    struct D { int field; const char* name; std::function<juce::String (float)> fmt; const char* tip; bool whole; };
    const std::vector<D> ds = {
        { params::StSeconds, "Length", secondsText, "How long the step lasts (drag a step's right edge too)", false },
        { params::StSixteenths, "Length", sixteenthsText, "How long the step lasts as a note value at the host tempo: straight, dotted (d) or triplet (t). Drag a step's right edge too", true },
        { params::StFade, "X-Fade", percent, "Crossfade from the previous step, as a part of this step's length (the ramp handle on the step). Step 1 fades in from the last step when the loop wraps, and from silence on a new note", false },
        { params::StLevel, "Level", percent, "The step's level (drag a step up / down)", false },
        { params::StPan, "Pan", panText, "The step's stereo position", false },
        { params::StSemis, "Semi", [] (float v) { return signedText (juce::roundToInt (v), " st"); }, "Transposition (the wheel over a step)", true },
        { params::StCents, "Fine", [] (float v) { return signedText (juce::roundToInt (v), " ct"); }, "Fine tuning", false },
        { params::StKey, "Key", [] (float v) { return noteName (juce::roundToInt (v)); }, "Fixed pitch: the note the step always plays as (C4 = the sample's own pitch)", true },
        { params::StStart, "Start",
          [this] (float v)
          {
              // A wavetable step: its frame (the dial is renamed Index)
              return indexFrames > 1 ? "frame " + juce::String (juce::roundToInt (v * (float) (indexFrames - 1)) + 1) + " / " + juce::String (indexFrames)
                                     : percent (v);
          },
          "Where in the sound the step starts: chain slices of one long sample. On a wavetable step: Index, the frame it plays", false },
    };
    // The synced length dial moves through the note values (its value is an index into params::chainDivisions)
    static const params::StoreField kDivisionDial { "division", 0.0f, (float) (params::kNumChainDivisions - 1),
                                                         (float) params::nearestChainDivision (4.0f) };
    for (const auto& d : ds)
    {
        const bool division = d.field == params::StSixteenths;
        auto dial = division ? std::make_unique<Dial> (d.name, kDivisionDial, accent,
                                                       [] (float i) { return juce::String (params::chainDivisions[juce::roundToInt (i)].name); }, true)
                             : std::make_unique<Dial> (d.name, params::stepFields[d.field], accent, d.fmt, d.whole);
        dial->setTooltip (d.tip);
        const int field = d.field;
        dial->onChange = division ? std::function<void (float)> ([this] (float i)
                                    {
                                        setStep (selected, params::StSixteenths, params::chainDivisions[juce::roundToInt (i)].sixteenths);
                                        canvas->repaint();
                                    })
                                  : std::function<void (float)> ([this, field] (float v) { setStep (selected, field, v); canvas->repaint(); });
        dial->getProperties().set ("field", field);
        addAndMakeVisible (*dial);
        stepDials.push_back (std::move (dial));
    }

    playMode = std::make_unique<Chips> (params::chainPlayModes, accent);
    playMode->setTooltip ("Once: plays through, the last step rings out. Loop: cycles the loop range while the key is held, then plays on "
                          "to the end. Ping-Pong: back and forth inside the range");
    playMode->onSelect = [this] (int i) { processor.setChainValue (slot, params::ChPlay, (float) i); canvas->repaint(); };
    addAndMakeVisible (*playMode);
    syncMode = std::make_unique<Chips> (juce::StringArray { "FREE", "TEMPO SYNC" }, accent);
    syncMode->setTooltip ("Free: lengths in seconds. Tempo sync: lengths in sixteenths of the host tempo (each step keeps both)");
    syncMode->onSelect = [this] (int i) { processor.setChainValue (slot, params::ChSync, (float) i); refreshInspector(); canvas->repaint(); };
    addAndMakeVisible (*syncMode);
    rate = std::make_unique<Dial> ("Rate", params::chainFields[params::ChRate], accent, [] (float v) { return juce::String (v, 1) + "x"; });
    rate->setSnap (0.1f);   // 0.3x .. 4.0x in tenths, so 1.0x is easy to hit
    rate->setTooltip ("Speeds every step up or slows it down (the sounds keep their pitch)");
    rate->onChange = [this] (float v) { processor.setChainValue (slot, params::ChRate, v); canvas->repaint(); };
    addAndMakeVisible (*rate);
    startStep = std::make_unique<Knob> (processor.state(), params::keyId (slot, "index"), "Start", accent);
    startStep->slider.setTooltip ("Start step: which step a note starts on (the slot's Index). A mod destination: velocity or random here varies every note");
    addAndMakeVisible (*startStep);
    for (int m = 0; m < kNumChainMacros; ++m)
    {
        macros[(size_t) m] = std::make_unique<Knob> (processor.state(), params::warpAmountId (slot, m), params::chainMacroNames[m],
                                                     accent.withRotatedHue (0.08f * (float) (m + 1)));
        static const char* const tips[] = {
            "Rate macro: speeds every step up or down (x 1/4 .. x 4, 50 % = as set)",
            "Wave macro: shifts every wavetable step's index together (-100 % .. +100 %, 50 % = as set). Moves live: an LFO here scans the tables",
            "Start macro: shifts every sample step's start point (-100 % .. +100 %, 50 % = as set), read as each step starts",
            "X-Fade macro: 0 % = no crossfades, 50 % = as each step sets, 100 % = every step fully crossfaded" };
        macros[(size_t) m]->slider.setTooltip (juce::String (tips[m]) + ". Automatable; Warp " + juce::String (m + 1)
                                               + " in the mod matrix (right-click to modulate)");
        addAndMakeVisible (*macros[(size_t) m]);
    }

    for (auto* b : { &soundButton, &addSoundButton, &ideasButton, &addStepButton, &deleteButton })
        addAndMakeVisible (*b);
    soundButton.setTooltip ("The sound this step plays");
    soundButton.onClick = [this] { soundMenu (selected, &soundButton); };
    addSoundButton.setTooltip ("Add a sample or .sfz to the chain (or drop files on it)");
    addSoundButton.onClick = [this]
    {
        auto targets = std::make_shared<std::vector<juce::File>>();
        juce::PopupMenu menu;
        addSoundsMenu (menu, *targets, 0);
        menu.addSeparator();
        menu.addItem (100000, "Browse...");
        juce::Component::SafePointer<WaveChainEditorPanel> safe (this);
        menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&addSoundButton), [safe, targets] (int r)
        {
            if (safe == nullptr || r == 0)
                return;
            auto add = [safe] (const juce::File& f)
            {
                if (safe != nullptr && safe->soundFor (f) >= 0)
                    safe->sounds->repaint();
            };
            if (r == 100000)
                safe->browseSound (add);
            else if (r > 0 && r <= (int) targets->size())
                add ((*targets)[(size_t) r - 1]);
        });
    };
    ideasButton.setTooltip ("Start from a ready chain built from the OneShots sounds (replaces this chain)");
    ideasButton.setColour (juce::TextButton::buttonColourId, accent);
    ideasButton.setColour (juce::TextButton::textColourOffId, juce::Colours::white);
    ideasButton.onClick = [this] { ideasMenu(); };
    addStepButton.setTooltip ("Add a step after the selected one (a copy of it)");
    addStepButton.onClick = [this] { addStep (selected); };
    deleteButton.setTooltip ("Remove the selected step (delete)");
    deleteButton.onClick = [this] { removeStep (selected); };
    addAndMakeVisible (closeButton);
    closeButton.onClick = [this] { close(); };

    refreshGlobals();
    refreshInspector();
    timerCallback();
    startTimerHz (30);
}

WaveChainEditorPanel::~WaveChainEditorPanel() { stopTimer(); }

void WaveChainEditorPanel::opened() { grabKeyboardFocus(); }

int WaveChainEditorPanel::numSteps() const { return juce::jlimit (1, kMaxWaveChainSteps, juce::roundToInt (processor.chainValue (slot, params::ChSteps))); }
float WaveChainEditorPanel::step (int k, int field) const { return processor.stepValue (slot, k, field); }
void WaveChainEditorPanel::setStep (int k, int field, float v)
{
    processor.setStepValue (slot, k, field, v);
    canvas->repaint();
    sounds->repaint();
}

void WaveChainEditorPanel::select (int k)
{
    k = juce::jlimit (0, numSteps() - 1, k);
    if (k == selected)
        return;
    selected = k;
    refreshInspector();
    canvas->repaint();
    repaint (inspectorPanel);
}

void WaveChainEditorPanel::addStep (int after)
{
    if (numSteps() >= kMaxWaveChainSteps)
        return;
    processor.insertWaveChainStep (slot, after + 1);
    selected = -1;
    select (after + 1);
}

void WaveChainEditorPanel::removeStep (int k)
{
    processor.removeWaveChainStep (slot, k);
    selected = -1;
    select (juce::jmin (k, numSteps() - 1));
}

void WaveChainEditorPanel::toggleFixed (int k)
{
    const bool tracked = step (k, params::StKeyTrack) > 0.5f;
    setStep (k, params::StKeyTrack, tracked ? 0.0f : 1.0f);
    refreshInspector();
}

void WaveChainEditorPanel::refreshInspector()
{
    selected = juce::jlimit (0, numSteps() - 1, selected);
    const bool sync = processor.chainValue (slot, params::ChSync) > 0.5f;
    const bool tracked = step (selected, params::StKeyTrack) > 0.5f;
    {
        const auto* table = chain != nullptr ? chain->table (juce::roundToInt (step (selected, params::StSource))) : nullptr;
        indexFrames = table != nullptr ? table->numFrames() : 0;
    }
    for (auto& d : stepDials)
    {
        const int field = d->getProperties()["field"];
        if (field == params::StStart)
            d->setLabel (indexFrames > 1 ? "Index" : "Start");
        d->setValue (field == params::StSixteenths ? (float) params::nearestChainDivision (step (selected, field)) : step (selected, field));
        if (field == params::StSeconds)
            d->setVisible (! sync);
        else if (field == params::StSixteenths)
            d->setVisible (sync);
        else if (field == params::StKey)
            d->setEnabled (! tracked);
    }
    trackMode->setSelected (tracked ? 0 : 1);
    const int src = juce::roundToInt (step (selected, params::StSource));
    const auto paths = processor.waveChainSources (slot);
    soundButton.setButtonText (src < 0 || src >= paths.size() ? juce::String ("Rest  v")
                                                              : juce::File (ModerProcessor::resolveStoredPath (paths[src])).getFileNameWithoutExtension() + "  v");
    soundButton.setColour (juce::TextButton::buttonColourId, chainSourceColour (src).withAlpha (0.25f));
    soundButton.setColour (juce::TextButton::textColourOffId, ink());
    deleteButton.setEnabled (numSteps() > 1);
    addStepButton.setEnabled (numSteps() < kMaxWaveChainSteps);
    repaint (inspectorPanel);
}

void WaveChainEditorPanel::refreshGlobals()
{
    playMode->setSelected (juce::roundToInt (processor.chainValue (slot, params::ChPlay)));
    syncMode->setSelected (processor.chainValue (slot, params::ChSync) > 0.5f ? 1 : 0);
    rate->setValue (processor.chainValue (slot, params::ChRate));
}

void WaveChainEditorPanel::timerCallback()
{
    if (juce::roundToInt (processor.state().getRawParameterValue (params::keyId (slot, "type"))->load()) != params::TypeWaveChain)
    {
        close();   // switched to another type from under the editor
        return;
    }
    if (auto now = processor.slotWaveChainForDisplay (slot); now != chain)
    {
        chain = std::move (now);
        refreshInspector();
        sounds->repaint();
        repaint (headerArea);
    }
    canvas->repaint();   // playheads
}

void WaveChainEditorPanel::addSoundsMenu (juce::PopupMenu& menu, std::vector<juce::File>& targets, int baseId) const
{
    // From the library snapshots (scanned off the message thread: the folders may be on a cloud drive)
    juce::SharedResourcePointer<LibraryIndex> library;
    bool scanning = false;
    auto addTree = [&] (juce::PopupMenu& m, const juce::File& root, const juce::String& pattern)
    {
        if (const auto tree = library->get (root))
            addLibraryTree (m, *tree, pattern, targets, baseId, 5, std::numeric_limits<size_t>::max());
        else
            scanning = true;
    };
    juce::PopupMenu shots, ms, samples;
    addTree (shots, ModerProcessor::oneShotRoot(), "*.sfz");
    addTree (ms, ModerProcessor::multisampleRoot(), "*.sfz");
    addTree (samples, ModerProcessor::presetRoot().getChildFile ("Samples"), "*.wav;*.aif;*.aiff;*.flac;*.ogg");
    // Oscillators: a folder plays as a whole wavetable (the step's Start scans its frames), a file as one cycle
    std::function<void (juce::PopupMenu&, const LibraryIndex::Node&, int)> addTables;
    addTables = [&addTables, &targets, baseId] (juce::PopupMenu& m, const LibraryIndex::Node& node, int depth)
    {
        std::vector<juce::File> files;
        for (const auto& e : node.files)
            if (e.file.hasFileExtension ("wav"))
                files.push_back (e.file);
        if (depth > 0 && files.size() > 1)
        {
            targets.push_back (node.dir);
            m.addItem (baseId + (int) targets.size(), "Whole table  (" + juce::String ((int) files.size()) + " frames)");
            m.addSeparator();
        }
        if (depth < 4)
            for (const auto& sub : node.subs)
            {
                juce::PopupMenu subMenu;
                addTables (subMenu, sub, depth + 1);
                if (subMenu.getNumItems() > 0)
                    m.addSubMenu (sub.dir.getFileName(), subMenu);
            }
        for (const auto& f : files)
        {
            targets.push_back (f);
            m.addItem (baseId + (int) targets.size(), f.getFileNameWithoutExtension());
        }
    };
    juce::PopupMenu tables;
    if (const auto tree = library->get (ModerProcessor::wavetableRoot()))
        addTables (tables, *tree, 0);
    else
        scanning = true;
    if (scanning)
        menu.addItem (-1, "Scanning the library...", false);
    if (shots.getNumItems() > 0)
        menu.addSubMenu ("OneShots", shots);
    if (ms.getNumItems() > 0)
        menu.addSubMenu ("Multisamples", ms);
    if (samples.getNumItems() > 0)
        menu.addSubMenu ("Samples", samples);
    if (tables.getNumItems() > 0)
        menu.addSubMenu ("Wavetables (oscillator)", tables);
}

void WaveChainEditorPanel::browseSound (std::function<void (const juce::File&)> then)
{
    chooser = std::make_unique<juce::FileChooser> ("Choose a sample or a multisample", ModerProcessor::multisampleRoot(),
                                                   "*.wav;*.aif;*.aiff;*.flac;*.ogg;*.sfz");
    chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                          [then] (const juce::FileChooser& fc)
                          {
                              if (const auto file = fc.getResult(); file != juce::File {})
                                  then (file);
                          });
}

int WaveChainEditorPanel::soundFor (const juce::File& file)
{
    const int index = processor.addWaveChainSource (slot, file);
    sounds->repaint();
    return index;
}

void WaveChainEditorPanel::soundMenu (int k, juce::Component* target)
{
    const auto paths = processor.waveChainSources (slot);
    const int current = juce::roundToInt (step (k, params::StSource));
    juce::PopupMenu menu;
    for (int s = 0; s < paths.size(); ++s)
        menu.addColouredItem (s + 1, juce::File (ModerProcessor::resolveStoredPath (paths[s])).getFileNameWithoutExtension(),
                              chainSourceColour (s), true, s == current);
    menu.addItem (500, "Rest (silence)", true, current < 0);
    menu.addSeparator();
    auto targets = std::make_shared<std::vector<juce::File>>();
    juce::PopupMenu add;
    constexpr int kAddBase = 1000; // the add-a-sound tree's ids: kAddBase + 1 ..
    addSoundsMenu (add, *targets, kAddBase);
    add.addSeparator();
    add.addItem (100000, "Browse...");
    menu.addSubMenu ("Add a sound", add);
    juce::Component::SafePointer<WaveChainEditorPanel> safe (this);
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (target), [safe, targets, k] (int r)
    {
        if (safe == nullptr || r == 0)
            return;
        auto use = [safe, k] (const juce::File& f)
        {
            if (safe == nullptr)
                return;
            if (const int s = safe->soundFor (f); s >= 0)
                safe->setStep (k, params::StSource, (float) s);
            safe->refreshInspector();
        };
        if (r == 500)
            safe->setStep (k, params::StSource, -1.0f);
        else if (r == 100000)
            safe->browseSound (use);
        else if (r >= 1 && r <= kMaxWaveChainSources)
            safe->setStep (k, params::StSource, (float) (r - 1));
        else if (r > kAddBase && r <= kAddBase + (int) targets->size())
            use ((*targets)[(size_t) (r - kAddBase - 1)]);
        safe->refreshInspector();
    });
}

void WaveChainEditorPanel::stepMenu (int k)
{
    const bool tracked = step (k, params::StKeyTrack) > 0.5f;
    const int n = numSteps();
    juce::PopupMenu menu;
    menu.addItem (1, "Sound...");
    menu.addItem (2, tracked ? "Fixed pitch (F)" : "Key track (F)");
    menu.addSeparator();
    menu.addItem (3, "Duplicate (cmd+D)", n < kMaxWaveChainSteps);
    menu.addItem (4, "Insert a rest after", n < kMaxWaveChainSteps);
    menu.addItem (5, "Delete (delete)", n > 1);
    menu.addSeparator();
    menu.addItem (6, "Loop from here");
    menu.addItem (7, "Loop up to here");
    menu.addItem (8, "Loop just this step");
    juce::Component::SafePointer<WaveChainEditorPanel> safe (this);
    menu.showMenuAsync (juce::PopupMenu::Options(), [safe, k] (int r)
    {
        if (safe == nullptr || r == 0)
            return;
        auto& p = safe->processor;
        const int s = safe->slot;
        switch (r)
        {
            case 1: safe->soundMenu (k, safe->canvas.get()); break;
            case 2: safe->toggleFixed (k); break;
            case 3: safe->addStep (k); break;
            case 4: safe->addStep (k); safe->setStep (k + 1, params::StSource, -1.0f); break;
            case 5: safe->removeStep (k); break;
            case 6: p.setChainValue (s, params::ChLoopStart, (float) k);
                    p.setChainValue (s, params::ChLoopEnd, (float) juce::jmax (k, juce::roundToInt (p.chainValue (s, params::ChLoopEnd)))); break;
            case 7: p.setChainValue (s, params::ChLoopEnd, (float) k);
                    p.setChainValue (s, params::ChLoopStart, (float) juce::jmin (k, juce::roundToInt (p.chainValue (s, params::ChLoopStart)))); break;
            case 8: p.setChainValue (s, params::ChLoopStart, (float) k); p.setChainValue (s, params::ChLoopEnd, (float) k); break;
            default: break;
        }
        if (r >= 6 && p.chainValue (s, params::ChPlay) < 0.5f)
            p.setChainValue (s, params::ChPlay, 1.0f);   // a loop point means: loop
        safe->refreshGlobals();
        safe->refreshInspector();
        safe->canvas->repaint();
    });
}

void WaveChainEditorPanel::ideasMenu()
{
    const bool have = oneShotsRoot().isDirectory();
    juce::PopupMenu menu;
    if (! have)
        menu.addItem (-1, "Needs presets/OneShots (see tools/gen_oneshots.py)", false);
    // "Group/Name" ideas go in a submenu per group (in the order the groups first appear)
    juce::StringArray groups;
    std::vector<juce::PopupMenu> subs;
    for (int i = 0; i < (int) ideas().size(); ++i)
    {
        const juce::String name (ideas()[(size_t) i].name);
        if (! name.contains ("/"))
        {
            menu.addItem (i + 1, name, have);
            continue;
        }
        const auto group = name.upToFirstOccurrenceOf ("/", false, false);
        if (! groups.contains (group))
        {
            groups.add (group);
            subs.emplace_back();
        }
        subs[(size_t) groups.indexOf (group)].addItem (i + 1, name.fromFirstOccurrenceOf ("/", false, false), have);
    }
    if (! groups.isEmpty())
        menu.addSeparator();
    for (int g = 0; g < groups.size(); ++g)
        menu.addSubMenu (groups[g], subs[(size_t) g], have);
    menu.addSeparator();
    menu.addItem (10000, "Clear the chain");
    juce::Component::SafePointer<WaveChainEditorPanel> safe (this);
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&ideasButton), [safe] (int r)
    {
        if (safe == nullptr || r == 0)
            return;
        safe->buildIdea (r == 10000 ? -1 : r - 1);   // -1: clear
    });
}

void WaveChainEditorPanel::buildIdea (int idea)
{
    processor.resetWaveChain (slot);
    if (idea >= 0 && idea < (int) ideas().size())
    {
        const auto& d = ideas()[(size_t) idea];
        processor.setChainValue (slot, params::ChPlay, (float) d.play);
        processor.setChainValue (slot, params::ChSync, d.sync ? 1.0f : 0.0f);
        processor.setChainValue (slot, params::ChSteps, (float) d.steps.size());
        processor.setChainValue (slot, params::ChLoopEnd, (float) d.steps.size() - 1.0f);
        for (int k = 0; k < (int) d.steps.size(); ++k)
        {
            const auto& st = d.steps[(size_t) k];
            int src = -1;
            if (st.sound != nullptr)
                if (const auto f = ideaSound (st.sound); f.exists())
                    src = processor.addWaveChainSource (slot, f);
            processor.setStepValue (slot, k, params::StStart, st.start);
            processor.setStepValue (slot, k, params::StSource, (float) src);
            processor.setStepValue (slot, k, d.sync ? params::StSixteenths : params::StSeconds, st.len);
            processor.setStepValue (slot, k, params::StSemis, st.fixed ? 0.0f : (float) st.semis);
            processor.setStepValue (slot, k, params::StKeyTrack, st.fixed ? 0.0f : 1.0f);
            processor.setStepValue (slot, k, params::StFade, st.fade);
            processor.setStepValue (slot, k, params::StLevel, st.level);
        }
    }
    selected = -1;
    select (0);
    refreshGlobals();
    refreshInspector();
    sounds->repaint();
    canvas->repaint();
}

bool WaveChainEditorPanel::isInterestedInFileDrag (const juce::StringArray& files)
{
    for (const auto& f : files)
        if (isSoundFile (juce::File (f)))
            return true;
    return false;
}

void WaveChainEditorPanel::filesDropped (const juce::StringArray& files, int x, int y)
{
    const auto at = canvas->getLocalPoint (this, juce::Point<int> (x, y)).toFloat();
    int k = canvas->getLocalBounds().contains (at.toInt()) ? canvas->blockAt (at) : -1;
    bool first = true;
    const bool empty = processor.waveChainSources (slot).isEmpty();
    for (const auto& path : files)
    {
        const juce::File f (path);
        if (! isSoundFile (f))
            continue;
        const int src = soundFor (f);
        if (src < 0)
            break;   // the chain has all the sounds it can take
        if (first && (k >= 0 || empty))
        {
            k = juce::jmax (k, 0);   // onto a step (an empty chain: its first step)
            setStep (k, params::StSource, (float) src);
        }
        else
        {
            if (numSteps() >= kMaxWaveChainSteps)
                break;
            k = k < 0 ? numSteps() - 1 : k;
            addStep (k);
            k = selected;
            setStep (k, params::StSource, (float) src);
        }
        first = false;
    }
    select (juce::jmax (0, k));
    refreshInspector();
}

bool WaveChainEditorPanel::keyPressed (const juce::KeyPress& key)
{
    if (key == juce::KeyPress::escapeKey)
    {
        close();
        return true;
    }
    if (key == juce::KeyPress::leftKey || key == juce::KeyPress::rightKey)
    {
        select (selected + (key == juce::KeyPress::leftKey ? -1 : 1));
        return true;
    }
    if (key == juce::KeyPress::deleteKey || key == juce::KeyPress::backspaceKey)
    {
        removeStep (selected);
        return true;
    }
    if (key.getModifiers().isCommandDown() && key.getKeyCode() == 'D')
    {
        addStep (selected);
        return true;
    }
    const auto c = key.getTextCharacter();
    if ((c == 'f' || c == 'F') && ! key.getModifiers().isCommandDown())
    {
        toggleFixed (selected);
        return true;
    }
    return false;
}

void WaveChainEditorPanel::paint (juce::Graphics& g)
{
    ModerLookAndFeel::drawCard (g, getLocalBounds().toFloat());
    auto top = headerArea;
    g.setColour (ink());
    g.setFont (theme::font (20.0f, true));
    g.drawText ("WaveChain", top.removeFromLeft (120), juce::Justification::centredLeft);
    g.setColour (muted());
    g.setFont (theme::font (13.0f));
    const auto status = processor.slotStatus (slot, ModerProcessor::SourceKind::WaveChain);
    juce::String what;
    if (status.loading)
        what = "Loading...";
    else if (! status.error.empty())
        what = juce::String (status.error);
    else
    {
        const int n = numSteps();
        int fixed = 0;
        for (int k = 0; k < n; ++k)
            fixed += step (k, params::StKeyTrack) < 0.5f && step (k, params::StSource) >= 0.0f ? 1 : 0;
        what << n << (n == 1 ? " step" : " steps") << ", " << processor.waveChainSources (slot).size() << " sounds";
        if (fixed > 0)
            what << ", " << fixed << " at fixed pitch";
    }
    g.drawText (what, top.withTrimmedRight (200), juce::Justification::centredLeft);

    drawPanel (g, canvasPanel, accent, "01", "CHAIN");
    drawPanel (g, inspectorPanel, accent, "02", "STEP " + juce::String (selected + 1).paddedLeft ('0', 2));
    drawPanel (g, playPanel, accent, "03", "PLAY");
    drawPanel (g, soundsPanel, accent, "04", "SOUNDS");

    g.setFont (theme::font (10.0f, true));
    g.setColour (muted());
    g.drawText ("SOUND", soundButton.getBounds().translated (0, -16).withHeight (14), juce::Justification::centredLeft);
    g.drawText ("PITCH", trackMode->getBounds().translated (0, -16).withHeight (14), juce::Justification::centredLeft);
    g.drawText ("MODE", playMode->getBounds().translated (0, -16).withHeight (14), juce::Justification::centredLeft);
    g.drawText ("TIME", syncMode->getBounds().translated (0, -16).withHeight (14), juce::Justification::centredLeft);
}

void WaveChainEditorPanel::resized()
{
    const int gap = 12;
    auto r = getLocalBounds().reduced (20, 0).withTrimmedBottom (20);
    headerArea = r.removeFromTop (60).withTrimmedLeft (4);
    {
        auto h = headerArea;
        closeButton.setBounds (h.removeFromRight (36).withSizeKeepingCentre (32, 32));
        h.removeFromRight (8);
        ideasButton.setBounds (h.removeFromRight (100).withSizeKeepingCentre (100, 30));
    }

    auto bottom = r.removeFromBottom (juce::jlimit (130, 160, r.getHeight() / 4));
    r.removeFromBottom (gap);
    inspectorPanel = r.removeFromRight (juce::jlimit (260, 310, r.getWidth() / 4));
    r.removeFromRight (gap);
    canvasPanel = r;
    canvas->setBounds (canvasPanel.reduced (16, 0).withTrimmedTop (40).withTrimmedBottom (14));

    {
        auto ins = inspectorPanel.reduced (16, 0).withTrimmedTop (40).withTrimmedBottom (14);
        auto bar = ins.removeFromBottom (28);
        deleteButton.setBounds (bar.removeFromRight (bar.getWidth() / 2 - 4));
        bar.removeFromRight (8);
        addStepButton.setBounds (bar);
        ins.removeFromBottom (10);
        ins.removeFromTop (16);
        soundButton.setBounds (ins.removeFromTop (28));
        ins.removeFromTop (22);
        trackMode->setBounds (ins.removeFromTop (26));
        ins.removeFromTop (8);
        // Dials: 3 x 3 (the two lengths share a cell)
        const int rows = 3, cols = 3;
        const int rowH = juce::jmin (88, ins.getHeight() / rows), colW = ins.getWidth() / cols;
        int cell = 0;
        for (auto& d : stepDials)
        {
            const int field = d->getProperties()["field"];
            const int at = field == params::StSixteenths ? 0 : cell++;
            d->setBounds (juce::Rectangle<int> (ins.getX() + (at % cols) * colW, ins.getY() + (at / cols) * rowH, colW, rowH).reduced (2));
        }
    }

    soundsPanel = bottom.removeFromRight (juce::jlimit (300, 420, bottom.getWidth() / 3));
    bottom.removeFromRight (gap);
    playPanel = bottom;
    {
        auto s = playPanel.reduced (16, 0).withTrimmedTop (40).withTrimmedBottom (10);
        startStep->setBounds (s.removeFromLeft (76));
        s.removeFromLeft (10);
        rate->setBounds (s.removeFromLeft (76).reduced (3, 0));
        s.removeFromLeft (16);
        // The macros on the right (from the right edge)
        for (int m = kNumChainMacros; --m >= 0;)
        {
            macros[(size_t) m]->setBounds (s.removeFromRight (72));
            s.removeFromRight (4);
        }
        s.removeFromRight (12);
        auto chips = s.withSizeKeepingCentre (s.getWidth(), 26 + 24 + 26).withWidth (juce::jmin (380, s.getWidth()));
        playMode->setBounds (chips.removeFromTop (26).withTrimmedTop (0));
        chips.removeFromTop (24);
        syncMode->setBounds (chips.removeFromTop (26).withWidth (juce::jmin (260, chips.getWidth())));
    }
    {
        auto s = soundsPanel.reduced (16, 0).withTrimmedTop (40).withTrimmedBottom (10);
        addSoundButton.setBounds (soundsPanel.getRight() - 16 - 110, soundsPanel.getY() + 8, 110, 26);
        sounds->setBounds (s);
    }
}

void showWaveChainEditor (juce::Component& from, ModerProcessor& processor, int slotKey)
{
    if (auto* host = from.findParentComponentOfClass<OverlayHost>())
        host->showView (std::make_unique<WaveChainEditorPanel> (processor, slotKey));
}

} // namespace moder
