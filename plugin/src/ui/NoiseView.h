#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include "../PluginProcessor.h"

#include "moder/Warp.h"

#include <array>
#include <vector>

namespace moder
{

/** What a noise slot sounds like, drawn from the engine's own generator (so it is always what you hear):
      Wave     - a few milliseconds of the signal in the time domain (stairs for Arcade, clicks for Dust, ...)
      Spectrum - the averaged power spectrum on a log frequency axis, with the tone filter and rate applied.
    Both are shown for the reference note C4 (key tracking moves the noise with the note). */
class NoiseView final : public juce::Component, private juce::Timer
{
public:
    enum class Mode { Wave, Spectrum };

    NoiseView (ModerProcessor&, int slot, Mode);
    ~NoiseView() override { stopTimer(); }

    void paint (juce::Graphics&) override;
    void resized() override { dirty = true; }

private:
    struct Key
    {
        int type = -1, octave = 0, semitones = 0;
        float tone = 0.0f, keyTrack = 0.0f;
        std::array<int, kNumWarpStages> warpMode{};
        std::array<float, kNumWarpStages> warpAmount{}, warpSecond{};
        bool operator== (const Key& o) const
        {
            if (type != o.type || octave != o.octave || semitones != o.semitones || warpMode != o.warpMode
                || ! juce::approximatelyEqual (tone, o.tone) || ! juce::approximatelyEqual (keyTrack, o.keyTrack))
                return false;
            for (size_t w = 0; w < warpAmount.size(); ++w)
                if (! juce::approximatelyEqual (warpAmount[w], o.warpAmount[w]) || ! juce::approximatelyEqual (warpSecond[w], o.warpSecond[w]))
                    return false;
            return true;
        }
    };

    void timerCallback() override;
    Key readKey() const;
    void rebuild();
    void applyWarp (float* x, int n) const;   // the slot's amplitude stages, as the engine runs them (at C4)
    void paintWave (juce::Graphics&, juce::Rectangle<float> plot);
    void paintSpectrum (juce::Graphics&, juce::Rectangle<float> plot);

    ModerProcessor& processor;
    const int slot;
    const Mode mode;
    Key shown;
    bool dirty = true;
    std::vector<float> wave;      // Wave: samples
    float topDb = 6.0f;           // Spectrum: level at the top of the plot
    std::vector<float> curveDb;   // Spectrum: one dB value per pixel column of the plot
};

} // namespace moder
