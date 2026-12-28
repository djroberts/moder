#pragma once

#include <array>
#include <atomic>
#include <functional>

#include <juce_gui_basics/juce_gui_basics.h>

#include "Theme.h"

namespace moder
{

/** A small vertical stereo output meter (left / right bars, -54 .. +6 dB) with a peak-hold tick per side.
    It polls its two held-peak atomics (written by the audio thread) on its own timer and only repaints
    when what it shows changed. Above -6 dB the bar turns amber, above 0 dB red. */
class LevelMeter final : public juce::Component, public juce::SettableTooltipClient, private juce::Timer
{
public:
    LevelMeter (const std::atomic<float>& left, const std::atomic<float>& right, juce::Colour c)
        : sources { &left, &right }, colour (c)
    {
        startTimerHz (30);
    }
    ~LevelMeter() override { stopTimer(); }

    void paint (juce::Graphics& g) override
    {
        auto b = getLocalBounds().toFloat();
        const float barW = juce::jmax (2.0f, (b.getWidth() - 1.0f) * 0.5f);
        for (int ch = 0; ch < 2; ++ch)
        {
            auto bar = juce::Rectangle<float> (b.getX() + (float) ch * (barW + 1.0f), b.getY(), barW, b.getHeight());
            g.setColour (theme::textMuted.withAlpha (0.14f));
            g.fillRoundedRectangle (bar, 1.5f);

            const float lit = position (levels[(size_t) ch]);
            if (lit > 0.0f)
            {
                const float h = bar.getHeight();
                auto fill = bar.withTop (bar.getBottom() - h * lit);
                // Colour zones: the lane / bus colour, amber from -6 dB, red from 0 dB
                const float yWarn = bar.getBottom() - h * position (juce::Decibels::decibelsToGain (-6.0f));
                const float yClip = bar.getBottom() - h * position (1.0f);
                g.setColour (colour);
                g.fillRect (fill.withTop (juce::jmax (fill.getY(), yWarn)));
                if (fill.getY() < yWarn)
                {
                    g.setColour (kWarn);
                    g.fillRect (fill.withTop (juce::jmax (fill.getY(), yClip)).withBottom (yWarn));
                }
                if (fill.getY() < yClip)
                {
                    g.setColour (kClip);
                    g.fillRect (fill.withBottom (yClip));
                }
            }
            const float held = position (holds[(size_t) ch]);
            if (held > 0.0f)
            {
                const float y = bar.getBottom() - bar.getHeight() * held;
                g.setColour (holds[(size_t) ch] >= 1.0f ? kClip : colour.darker (0.3f));
                g.fillRect (bar.getX(), juce::jmax (bar.getY(), y - 1.0f), bar.getWidth(), 1.5f);
            }
        }
        // 0 dB mark
        const float y0 = b.getBottom() - b.getHeight() * position (1.0f);
        g.setColour (theme::textMuted.withAlpha (0.35f));
        g.fillRect (b.getX(), y0, b.getWidth(), 1.0f);
    }

private:
    static constexpr float kFloorDb = -54.0f, kTopDb = 6.0f;
    inline static const juce::Colour kWarn { 0xffe0a030 }, kClip { 0xffe04848 };

    /** Where a level sits on the meter, 0 (floor) .. 1 (+6 dB). */
    static float position (float gain)
    {
        const float db = juce::Decibels::gainToDecibels (gain, -100.0f);
        return juce::jlimit (0.0f, 1.0f, (db - kFloorDb) / (kTopDb - kFloorDb));
    }

    void timerCallback() override
    {
        bool changed = false;
        const double now = juce::Time::getMillisecondCounterHiRes();
        for (size_t ch = 0; ch < 2; ++ch)
        {
            const float v = sources[ch]->load (std::memory_order_relaxed);
            if (std::abs (position (v) - position (levels[ch])) * (float) getHeight() >= 0.5f)
                changed = true;
            levels[ch] = v;
            if (v >= holds[ch])
            {
                holds[ch] = v;
                holdUntil[ch] = now + 1200.0;
            }
            else if (now > holdUntil[ch] && holds[ch] > 0.0f)
            {
                holds[ch] = juce::jmax (v, holds[ch] * 0.85f);   // falls once its hold time is over
                if (holds[ch] < 1.0e-4f)
                    holds[ch] = 0.0f;
                changed = true;
            }
        }
        if (changed)
        {
            const float peak = juce::jmax (holds[0], holds[1]);
            setTooltip (peak > 0.0f ? "Output peak " + juce::String (juce::Decibels::gainToDecibels (peak), 1) + " dB" : "No output");
            repaint();
        }
    }

    std::array<const std::atomic<float>*, 2> sources;
    juce::Colour colour;
    std::array<float, 2> levels {}, holds {};
    std::array<double, 2> holdUntil {};
};

} // namespace moder
