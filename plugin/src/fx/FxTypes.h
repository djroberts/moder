#pragma once

#include <juce_core/juce_core.h>
#include <array>
#include <algorithm>
#include <cmath>
#include <vector>

namespace moderfx
{

/** Bus effects (moder: buses 1..3 and main, any number in series, see FxPool). Every effect has the same
    generic settings (type, on, mode, mix, p1..p11 normalised 0..1); what p1..p11 mean depends on the type. */
inline constexpr int numFxParams = 11;

/** Effect types (choice parameter order - append only, indices are saved in state). */
enum FxType : int { FxNone = 0, FxReverb, FxChorus, FxDelay, FxPhaser, FxFlanger, FxRingMod, FxTremolo, FxDisperser, FxCompressor, FxWaveshaper, FxCosmos, FxShimmer, FxSquash, NumFxTypes };

enum FxReverbMode : int { ReverbSpring = 0, ReverbPlate, ReverbRoom, ReverbVintageHall };
enum FxChorusMode : int { ChorusI = 0, ChorusII, ChorusI_II };
enum FxDelayMode  : int { DelayStereo = 0, DelayPingPong, DelayTape };
enum FxFlangerMode : int { FlangerPositive = 0, FlangerNegative };
enum FxCompMode  : int { CompPeak = 0, CompRms };
enum FxShaperMode : int { ShaperRaw = 0, ShaperDcBlock };
enum FxWaveMode   : int { FxWaveSine = 0, FxWaveTriangle, FxWaveSquare };   // ring mod carrier, tremolo shape

//==============================================================================
/** Waveshaper transfer curve: breakpoints in normalised level space (x = input, y = output, both 0..1
    spanning floor..0 dB). Sorted by x, first point at x = 0, last at x = 1. */
struct CurvePoint { float x = 0.0f, y = 0.0f; };
inline constexpr int maxCurvePoints = 12;
inline constexpr int curveTableSize = 512;

inline std::vector<CurvePoint> defaultCurve() { return { { 0.0f, 0.0f }, { 1.0f, 1.0f } }; }

/** Clamp, sort, pin the end points and limit the count. */
inline std::vector<CurvePoint> sanitiseCurve (std::vector<CurvePoint> pts)
{
    for (auto& q : pts)
        q = { juce::jlimit (0.0f, 1.0f, q.x), juce::jlimit (0.0f, 1.0f, q.y) };
    std::stable_sort (pts.begin(), pts.end(), [] (auto a, auto b) { return a.x < b.x; });
    if (pts.size() > (size_t) maxCurvePoints)
        pts.erase (pts.begin() + maxCurvePoints - 1, pts.end() - 1);
    if (pts.size() < 2)
        return defaultCurve();
    pts.front().x = 0.0f;
    pts.back().x = 1.0f;
    return pts;
}

inline juce::String curveToString (const std::vector<CurvePoint>& pts)
{
    juce::StringArray parts;
    for (auto q : pts)
        parts.add (juce::String (q.x, 4) + "," + juce::String (q.y, 4));
    return parts.joinIntoString (";");
}

inline std::vector<CurvePoint> curveFromString (const juce::String& text)
{
    std::vector<CurvePoint> pts;
    for (const auto& part : juce::StringArray::fromTokens (text, ";", {}))
        pts.push_back ({ part.upToFirstOccurrenceOf (",", false, false).getFloatValue(),
                         part.fromFirstOccurrenceOf (",", false, false).getFloatValue() });
    return sanitiseCurve (std::move (pts));
}

/** Normalised output for curveTableSize evenly spaced inputs, with `smooth` (0..1) rounding the corners. */
inline void buildCurveTable (const std::vector<CurvePoint>& pts, float smooth, std::array<float, curveTableSize>& table)
{
    std::array<float, curveTableSize> raw {};
    size_t seg = 0;
    for (int i = 0; i < curveTableSize; ++i)
    {
        const float x = (float) i / (float) (curveTableSize - 1);
        if (pts.size() < 2) { raw[(size_t) i] = x; continue; }
        while (seg + 2 < pts.size() && x > pts[seg + 1].x)
            ++seg;
        const auto a = pts[seg], b = pts[seg + 1];
        const float f = b.x > a.x ? juce::jlimit (0.0f, 1.0f, (x - a.x) / (b.x - a.x)) : 1.0f;
        raw[(size_t) i] = a.y + f * (b.y - a.y);
    }
    // Box blur; the ends are mirrored about their end points so the curve keeps its end values
    const int w = juce::roundToInt (smooth * (float) curveTableSize * 0.1f);
    if (w < 1) { table = raw; return; }
    const int last = curveTableSize - 1;
    auto at = [&raw] (int i)
    {
        if (i < 0)    return 2.0f * raw[0] - raw[(size_t) -i];
        if (i > last) return 2.0f * raw[(size_t) last] - raw[(size_t) (2 * last - i)];
        return raw[(size_t) i];
    };
    for (int i = 0; i < curveTableSize; ++i)
    {
        float sum = 0.0f;
        for (int k = -w; k <= w; ++k)
            sum += at (juce::jlimit (-last, 2 * last, i + k));
        table[(size_t) i] = juce::jlimit (0.0f, 1.0f, sum / (float) (2 * w + 1));
    }
}

struct FxSlotSettings
{
    int   type = FxNone;
    bool  on   = false;
    int   mode = 0;
    float mix  = 0.5f;
    std::array<float, numFxParams> p {};
    std::array<CurvePoint, maxCurvePoints> curve {};   // waveshaper
    int curvePoints = 0;
};

//==============================================================================
/** Value mappings shared by the DSP and the UI text. */
namespace fxmap
{
    inline float expMap (float v, float lo, float hi) { return lo * std::pow (hi / lo, juce::jlimit (0.0f, 1.0f, v)); }
    inline float expInv (float x, float lo, float hi) { return std::log (x / lo) / std::log (hi / lo); }

    inline float reverbDecaySec (float v) { return expMap (v, 0.2f, 12.0f); }
    inline float reverbToneHz (float v)   { return expMap (v, 1200.0f, 18000.0f); }
    inline float reverbPreMs (float v)    { return 250.0f * v * v; }

    inline float cosmosDecaySec (float v) { return expMap (v, 1.0f, 120.0f); }
    inline float cosmosPreMs (float v)    { return 500.0f * v * v; }
    inline float cosmosToneHz (float v)   { return expMap (v, 1000.0f, 20000.0f); }

    inline float shimmerDecaySec (float v) { return expMap (v, 0.5f, 60.0f); }
    inline int   shimmerSemis (float v)    { return juce::jlimit (-24, 24, juce::roundToInt (-24.0f + 48.0f * v)); }
    inline float shimmerSemisValue (int st) { return (float) (st + 24) / 48.0f; }
    inline float shimmerToneHz (float v)   { return expMap (v, 500.0f, 20000.0f); }

    inline float delayTimeMs (float v)    { return expMap (v, 10.0f, 2000.0f); }
    inline float delayFeedback (float v)  { return 0.98f * v; }

    inline float modRateHz (float v)      { return expMap (v, 0.02f, 10.0f); }     // phaser, flanger
    inline float flangerDelayMs (float v) { return expMap (v, 0.1f, 10.0f); }

    inline float ringFreqHz (float v)     { return expMap (v, 20.0f, 5000.0f); }
    inline float ringLfoHz (float v)      { return expMap (v, 0.05f, 20.0f); }

    inline float tremRateHz (float v)     { return expMap (v, 0.1f, 20.0f); }

    inline int   disperserPoles (float v)    { return juce::jlimit (2, 100, juce::roundToInt (2.0f + 98.0f * v)); }
    inline float disperserFeedback (float v) { return 0.9f * v; }
    /** Allpass corner of the Disperser at 48 kHz (intensity: 0 = ~3 kHz, 1 = ~75 Hz). */
    inline float disperserCoeff (float v)    { return 0.2f - 0.195f * juce::jlimit (0.0f, 1.0f, v); }

    inline float compThresholdDb (float v) { return -60.0f * (1.0f - v); }     // -60..0 dB
    inline float compRatio (float v)       { return expMap (v, 1.0f, 20.0f); }
    inline float compAttackMs (float v)    { return expMap (v, 0.1f, 100.0f); }
    inline float compReleaseMs (float v)   { return expMap (v, 5.0f, 2500.0f); }
    inline float compMakeupDb (float v)    { return 24.0f * v; }

    inline float squashTimeScale (float v) { return expMap (v, 0.1f, 10.0f); }   // 0.5 = 100 %
    inline float squashOutDb (float v)     { return -24.0f + 48.0f * v; }   // output and band levels
    inline float squashThreshDb (float v)  { return -24.0f + 48.0f * v; }   // band threshold offset

    inline float shaperFloorDb (float v)   { return -96.0f + 84.0f * v; }      // -96..-12 dB
    inline float shaperDriveDb (float v)   { return -24.0f + 48.0f * v; }      // pre / post gain

    /** Tempo divisions for the stepped "Sync" knob (index 0 = off, use the free rate / time). */
    struct Division { const char* name; double beats; };
    inline constexpr std::array<Division, 16> divisions {{
        { "Off", 0.0 }, { "1/32", 0.125 }, { "1/16T", 1.0 / 6.0 }, { "1/16", 0.25 }, { "1/8T", 1.0 / 3.0 },
        { "1/16D", 0.375 }, { "1/8", 0.5 }, { "1/4T", 2.0 / 3.0 }, { "1/8D", 0.75 }, { "1/4", 1.0 },
        { "1/2T", 4.0 / 3.0 }, { "1/4D", 1.5 }, { "1/2", 2.0 }, { "1/2D", 3.0 }, { "1 bar", 4.0 }, { "2 bars", 8.0 } }};

    inline int divisionIndex (float v) { return juce::jlimit (0, (int) divisions.size() - 1, juce::roundToInt (v * (float) (divisions.size() - 1))); }
    inline float divisionValue (int index) { return (float) index / (float) (divisions.size() - 1); }
}

//==============================================================================
struct FxTypeInfo
{
    juce::String name;
    juce::StringArray modes;
    int defaultMode = 0;
    std::array<juce::String, numFxParams> params;   // empty = unused knob
    std::array<float, numFxParams> defaults {};      // normalised
    float defaultMix = 0.5f;
    bool  averageMix = false;   // phaser / flanger: (dry + wet) / 2 at 50 %, like the classic boxes
    juce::String tooltip;
};

inline const std::array<FxTypeInfo, NumFxTypes>& fxTypes()
{
    using namespace fxmap;
    static const std::array<FxTypeInfo, NumFxTypes> types {{
        { "Empty", {}, 0, {}, {}, 0.5f, false, "Empty slot: pick an effect" },

        { "Reverb", { "Spring", "Plate", "Room", "Vintage Hall" }, ReverbPlate,
          { "Decay", "Tone", "Pre-Delay", "Width", "Diffuse" },
          { expInv (2.0f, 0.2f, 12.0f), 0.6f, 0.25f, 1.0f, 0.8f }, 0.3f, false,
          "Diffuse sets the density of the input smearing (Room only). Spring: dispersive tank with drip. Plate: vintage plate, dense and bright. Room: short with early reflections. Vintage Hall: lush, blooming modulated hall" },

        { "BBD Chorus", { "I", "II", "I+II" }, ChorusI,
          { "Width", {}, {}, {} },
          { 1.0f, 0.0f, 0.0f, 0.0f }, 0.5f, false,
          "Classic dual-BBD polysynth chorus. I: 0.513 Hz, II: 0.863 Hz, both sweeping 1.66 - 5.35 ms with the right line inverted (stereo). "
          "I+II: fast 9.75 Hz shallow sweep (3.3 - 3.7 ms), mono, a Leslie-like vibrato. "
          "Width 100 % = the original stereo image, 0 % = mono. Mix 50 % = the original dry + wet balance" },

        { "Delay", { "Stereo", "Ping-Pong", "Tape" }, DelayStereo,
          { "Time", "Feedback", "Tone", "Sync", "Width" },
          { expInv (375.0f, 10.0f, 2000.0f), 0.35f, 0.5f, divisionValue (8), 0.0f }, 0.3f, false,
          "Sync overrides Time with a tempo division (Off = free time). Tape adds wow, flutter and saturation. "
          "Width offsets the right delay time against the left (Stereo and Tape modes)" },

        { "Phaser", { "4", "6", "8", "12" }, 1,
          { "Rate", "Depth", "Feedback", "Stereo" },
          { expInv (0.3f, 0.02f, 10.0f), 0.7f, 0.4f, 0.5f }, 0.5f, true,
          "Swept all-pass stages (mode = number of stages). Stereo offsets the right channel's sweep" },

        { "Flanger", { "Positive", "Negative" }, FlangerPositive,
          { "Rate", "Depth", "Feedback", "Delay" },
          { expInv (0.15f, 0.02f, 10.0f), 0.7f, 0.5f, 0.5f }, 0.5f, true,
          "Short swept delay with feedback (positive or negative polarity)" },

        { "Ring Mod", { "Sine", "Triangle", "Square" }, FxWaveSine,
          { "Freq", "Spread", "LFO Rate", "LFO Depth" },
          { expInv (440.0f, 20.0f, 5000.0f), 0.0f, expInv (0.5f, 0.05f, 20.0f), 0.0f }, 0.5f, false,
          "Multiplies the signal with a carrier. Spread detunes left / right, the LFO sweeps the carrier" },

        { "Tremolo", { "Sine", "Triangle", "Square" }, FxWaveSine,
          { "Rate", "Depth", "Stereo", "Sync" },
          { expInv (5.0f, 0.1f, 20.0f), 0.6f, 0.0f, 0.0f }, 1.0f, false,
          "Volume modulation. Stereo = phase offset of the right side (100 % = auto-pan). Sync overrides Rate" },

        { "Disperser", {}, 0,
          { "Intensity", "Feedback", "Poles", {} },
          { 0.93f, 0.0f, (65.0f - 2.0f) / 98.0f, 0.0f }, 1.0f, false,
          "Long cascade of first-order all-passes: the low end is delayed far more than the highs, so bass harmonics smear into a hard, metallic chirp. "
          "Intensity = how far down it reaches, Feedback = ringing resonance, Poles = number of stages" },

        { "VCA Compressor", { "Peak", "RMS" }, CompPeak,
          { "Threshold", "Ratio", "Attack", "Release", "Makeup" },
          { 0.7f, expInv (3.0f, 1.0f, 20.0f), expInv (10.0f, 0.1f, 100.0f), expInv (200.0f, 5.0f, 2500.0f), 0.1f }, 1.0f, false,
          "Clean feed-forward VCA compressor with a 6 dB soft knee and stereo-linked detection. Peak or RMS detector. "
          "Mix < 100 % gives parallel compression" },

        { "Waveshaper", { "Raw", "DC Block" }, ShaperRaw,
          { "Smooth", "Floor", "Pre Gain", "Post Gain", {} },
          { 0.0f, 0.5f, 0.5f, 0.5f, 0.0f }, 1.0f, false,
          "Level-domain shaper: draw the transfer curve (input level against output level in dB). Click to add a point, drag to move, "
          "double-click or right-click a point to remove it. Floor = lowest level of the graph. DC Block removes the offset of asymmetric curves" },

        { "Cosmos", {}, 0,
          { "Decay", "Swell", "Pre-Delay", "Motion", "Tone" },
          { expInv (7.0f, 1.0f, 120.0f), 0.0f, 0.0f, 0.34f, 1.0f }, 0.3f, false,
          "Ambient reverb from Nephilim: dense, cold, deep stereo clouds from a sixteen-line modulated network. "
          "Swell fades the tail in, Motion is the depth of the tail modulation that keeps it smooth and non-metallic" },

        { "Shimmer", {}, 0,
          { "Decay", "Shimmer", "Pitch A", "Pitch B", "Tone" },
          { expInv (6.0f, 0.5f, 60.0f), 0.5f, shimmerSemisValue (12), shimmerSemisValue (7), expInv (9000.0f, 500.0f, 20000.0f) }, 0.35f, false,
          "Lush shimmer reverb: two pitch shifters in the feedback loop, so the tail climbs by Pitch A and Pitch B (semitones) on every pass. "
          "Shimmer is how much pitched signal is fed back, Tone darkens both the tail and the halo. Octave + fifth by default" },

        { "Squash", {}, 0,
          { "Depth", "Time", "Upward", "Downward", "Output", "Low", "Mid", "High", "Low Thr", "Mid Thr", "High Thr" },
          { 0.5f, 0.5f, 1.0f, 1.0f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f }, 1.0f, false,
          "Over-the-top three-band compressor: low / mid / high (88 Hz and 2.5 kHz crossovers) are each squashed down above "
          "their threshold and pulled up below it, so quiet detail and tails jump forward. Depth = amount of the whole effect, "
          "Time scales attack and release, Upward / Downward set each half, Output trims the level. Low / Mid / High = level of each band, "
          "Thr knobs shift a band's thresholds (both the squash-down and the lift-up point) by -24..+24 dB" },
    }};
    return types;
}

inline const FxTypeInfo& fxInfo (int type) { return fxTypes()[(size_t) juce::jlimit (0, NumFxTypes - 1, type)]; }

inline juce::StringArray fxTypeNames()
{
    juce::StringArray names;
    for (const auto& t : fxTypes())
        names.add (t.name);
    return names;
}

/** Display text of generic parameter `index` (0..numFxParams-1) for an effect type. */
inline juce::String fxParamText (int type, int index, float v)
{
    using namespace fxmap;
    auto pct   = [] (float x) { return juce::String (juce::roundToInt (x * 100.0f)) + " %"; };
    auto hz    = [] (float f) { return f >= 1000.0f ? juce::String (f / 1000.0f, 2) + " kHz"
                                                    : juce::String (f, f < 1.0f ? 2 : (f < 10.0f ? 2 : (f < 100.0f ? 1 : 0))) + " Hz"; };
    auto ms    = [] (float t) { return t >= 1000.0f ? juce::String (t / 1000.0f, 2) + " s"
                                                    : juce::String (t, t < 10.0f ? 2 : (t < 100.0f ? 1 : 0)) + " ms"; };
    auto div   = [] (float x) { return juce::String (divisions[(size_t) divisionIndex (x)].name); };
    auto tilt  = [] (float x)
    {
        const int t = juce::roundToInt ((x * 2.0f - 1.0f) * 100.0f);
        return t == 0 ? juce::String ("Flat") : (t < 0 ? "Dark " : "Bright ") + juce::String (std::abs (t));
    };
    auto deg   = [] (float x) { return juce::String (juce::roundToInt (x * 180.0f)) + juce::String::fromUTF8 ("\xc2\xb0"); };

    switch (type)
    {
        case FxReverb:
            switch (index) { case 0: return juce::String (reverbDecaySec (v), 2) + " s"; case 1: return hz (reverbToneHz (v));
                             case 2: return ms (reverbPreMs (v)); default: return pct (v); }
        case FxCosmos:
            switch (index) { case 0: return juce::String (cosmosDecaySec (v), 1) + " s"; case 2: return ms (cosmosPreMs (v));
                             case 4: return hz (cosmosToneHz (v)); default: return pct (v); }
        case FxShimmer:
            switch (index) { case 0: return juce::String (shimmerDecaySec (v), 1) + " s";
                             case 2: case 3: { const int st = shimmerSemis (v); return (st > 0 ? "+" : "") + juce::String (st) + " st"; }
                             case 4: return hz (shimmerToneHz (v)); default: return pct (v); }
        case FxChorus:
            return pct (v);
        case FxDelay:
            switch (index) { case 0: return ms (delayTimeMs (v)); case 1: return pct (v); case 2: return tilt (v); case 3: return div (v); default: return pct (v); }
        case FxPhaser:
            switch (index) { case 0: return hz (modRateHz (v)); case 3: return deg (v); default: return pct (v); }
        case FxFlanger:
            switch (index) { case 0: return hz (modRateHz (v)); case 3: return ms (flangerDelayMs (v)); default: return pct (v); }
        case FxRingMod:
            switch (index) { case 0: return hz (ringFreqHz (v));
                             case 1: return juce::String (juce::roundToInt (v * 1200.0f)) + " ct";
                             case 2: return hz (ringLfoHz (v)); default: return pct (v); }
        case FxTremolo:
            switch (index) { case 0: return hz (tremRateHz (v)); case 1: return pct (v); case 2: return pct (v); default: return div (v); }
        case FxCompressor:
            switch (index) { case 0: return juce::String (compThresholdDb (v), 1) + " dB";
                             case 1: return juce::String (compRatio (v), 1) + ":1";
                             case 2: return ms (compAttackMs (v)); case 3: return ms (compReleaseMs (v));
                             default: return "+" + juce::String (compMakeupDb (v), 1) + " dB"; }
        case FxWaveshaper:
            switch (index) { case 0: return pct (v); case 1: return juce::String (shaperFloorDb (v), 0) + " dB";
                             default: return juce::String (shaperDriveDb (v), 1) + " dB"; }
        case FxSquash:
            switch (index) { case 1: return pct (squashTimeScale (v));
                             case 4: case 5: case 6: case 7: { const float d = squashOutDb (v); return (d > 0 ? "+" : "") + juce::String (d, 1) + " dB"; }
                             case 8: case 9: case 10: { const float d = squashThreshDb (v); return (d > 0 ? "+" : "") + juce::String (d, 1) + " dB"; }
                             default: return pct (v); }
        case FxDisperser:
            switch (index) { case 2: return juce::String (disperserPoles (v)); default: return pct (v); }
        default:
            return pct (v);
    }
}

/** Index of the "Sync" knob for a type (overrides knob 0), or -1. */
inline int fxSyncParam (int type) { return type == FxDelay || type == FxTremolo ? 3 : -1; }

} // namespace moderfx
