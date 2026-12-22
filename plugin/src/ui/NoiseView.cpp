#include "NoiseView.h"
#include "Theme.h"
#include "Widgets.h"
#include "../Parameters.h"

#include "moder/Fft.h"
#include "moder/Noise.h"

#include <cmath>
#include <complex>

namespace moder
{

namespace
{
    constexpr int kOsc = 1;
    constexpr double kDisplayRate = 48000.0;
    constexpr int kFft = 4096;
    constexpr float kSpanDb = 78.0f;   // visible level range; the top follows the loudest part of the curve (at least +6 dB re 1.0)
    constexpr double kMinHz = 20.0, kMaxHz = 20000.0;

    float raw (ModerProcessor& p, const juce::String& id) { return p.state().getRawParameterValue (id)->load(); }
}

NoiseView::NoiseView (ModerProcessor& p, int s, Mode m) : processor (p), slot (s), mode (m)
{
    setInterceptsMouseClicks (false, false);
    startTimerHz (20);
}

NoiseView::Key NoiseView::readKey() const
{
    Key k;
    k.type = juce::roundToInt (raw (processor, params::slotId (kOsc, slot, "noise_type")));
    k.tone = raw (processor, params::slotId (kOsc, slot, "noise_tone"));
    k.keyTrack = raw (processor, params::slotId (kOsc, slot, "noise_keytrack"));
    k.octave = juce::roundToInt (raw (processor, params::slotId (kOsc, slot, "octave")));
    k.semitones = juce::roundToInt (raw (processor, params::slotId (kOsc, slot, "semitones")));
    for (int w = 0; w < kNumWarpStages; ++w)
    {
        k.warpMode[(size_t) w] = juce::roundToInt (raw (processor, params::warpModeId (kOsc, slot, w)));
        k.warpAmount[(size_t) w] = raw (processor, params::warpAmountId (kOsc, slot, w));
        k.warpSecond[(size_t) w] = raw (processor, params::warpSecondId (kOsc, slot, w));
    }
    return k;
}

void NoiseView::timerCallback()
{
    if (! isShowing())
        return;
    const auto k = readKey();
    if (dirty || ! (k == shown))
    {
        shown = k;
        dirty = false;
        rebuild();
        repaint();
    }
}

void NoiseView::applyWarp (float* x, int n) const
{
    std::array<WarpMode, kNumWarpStages> modes{};
    for (size_t w = 0; w < modes.size(); ++w)
    {
        const auto m = (WarpMode) juce::jlimit (0, kNumWarpModes - 1, shown.warpMode[w]);
        // (stages that read another slot can't be shown here: they are left out)
        modes[w] = warpWorksOnNoise (m) && ! warpUsesSource (m) ? m : WarpMode::Off;
    }
    StageSet set;
    set.prepare (modes, shown.warpAmount, shown.warpSecond, {});
    if (set.nAmp == 0)
        return;

    std::array<double, kNumWarpStages> adaa{};
    juce::Random rng (99);
    for (int i = 0; i < n; ++i)
    {
        AmpCoeffs::Ctx ctx;
        ctx.xu = (double) i * 261.6255653 / kDisplayRate;
        ctx.ph = ctx.xu - std::floor (ctx.xu);
        ctx.noise = rng.nextFloat() * 2.0f - 1.0f;
        float v = x[i];
        for (int k = 0; k < set.nAmp; ++k)
        {
            const auto& st = set.amp[(size_t) k];
            v = st.isShaper() ? (float) st.shape ((double) v, adaa[(size_t) k]) : st.apply (v, ctx);
        }
        x[i] = v;
    }
}

void NoiseView::rebuild()
{
    NoiseSettings s;
    s.type = (NoiseType) juce::jlimit (0, kNumNoiseTypes - 1, shown.type);
    s.tone = shown.tone;
    s.keyTrack = shown.keyTrack;
    s.rateSemis = (double) (shown.octave * 12 + shown.semitones);

    NoiseGen gen;
    gen.prepare (kDisplayRate, 12345u);

    if (mode == Mode::Wave)
    {
        // ~20 ms, after a short run-in so the tone filter has settled
        std::vector<float> lead (2048);
        gen.render (s, 0.0, lead.data(), (int) lead.size());
        wave.assign (960, 0.0f);
        gen.render (s, 0.0, wave.data(), (int) wave.size());
        applyWarp (wave.data(), (int) wave.size());
        return;
    }

    // Welch average: Hann windows, 50 % overlap
    constexpr int kBlocks = 24;
    std::vector<float> x ((size_t) (kFft / 2 * (kBlocks + 1)));
    std::vector<float> lead (4096);
    gen.render (s, 0.0, lead.data(), (int) lead.size());
    gen.render (s, 0.0, x.data(), (int) x.size());
    applyWarp (x.data(), (int) x.size());

    std::vector<double> window ((size_t) kFft);
    double windowPower = 0.0;
    for (int i = 0; i < kFft; ++i)
    {
        window[(size_t) i] = 0.5 - 0.5 * std::cos (2.0 * juce::MathConstants<double>::pi * i / kFft);
        windowPower += window[(size_t) i] * window[(size_t) i];
    }
    std::vector<double> power ((size_t) kFft / 2 + 1, 0.0);
    Fft fft (kFft);
    std::vector<std::complex<double>> buf ((size_t) kFft);
    for (int b = 0; b < kBlocks; ++b)
    {
        for (int i = 0; i < kFft; ++i)
            buf[(size_t) i] = (double) x[(size_t) (b * kFft / 2 + i)] * window[(size_t) i];
        fft.forward (buf.data());
        for (size_t k = 0; k < power.size(); ++k)
            power[k] += std::norm (buf[k]) / windowPower / kBlocks;
    }

    // One value per pixel column: the mean power in that column's slice of the log frequency axis
    const int cols = juce::jmax (8, getWidth() - 24);
    curveDb.assign ((size_t) cols, -200.0f);
    const double binHz = kDisplayRate / kFft;
    for (int c = 0; c < cols; ++c)
    {
        const double f0 = kMinHz * std::pow (kMaxHz / kMinHz, (double) c / cols);
        const double f1 = kMinHz * std::pow (kMaxHz / kMinHz, (double) (c + 1) / cols);
        const double b0 = f0 / binHz, b1 = f1 / binHz;
        double sum = 0.0;
        if (b1 - b0 < 1.0)   // narrower than a bin: interpolate between the neighbours
        {
            const double bc = 0.5 * (b0 + b1);
            const int lo = juce::jlimit (0, kFft / 2 - 1, (int) bc);
            const double fr = bc - lo;
            sum = power[(size_t) lo] * (1.0 - fr) + power[(size_t) lo + 1] * fr;
        }
        else
        {
            int n = 0;
            for (int k = juce::jmax (0, (int) std::ceil (b0)); k <= juce::jmin (kFft / 2, (int) std::floor (b1)); ++k, ++n)
                sum += power[(size_t) k];
            sum = n > 0 ? sum / n : 0.0;
        }
        curveDb[(size_t) c] = (float) (10.0 * std::log10 (sum + 1.0e-12));
    }
    float peakDb = -200.0f;
    for (float v : curveDb)
        peakDb = juce::jmax (peakDb, v);
    topDb = juce::jmax (6.0f, std::ceil ((peakDb + 2.0f) / 6.0f) * 6.0f);
}

void NoiseView::paint (juce::Graphics& g)
{
    const auto accent = ui::slotAccent (slot);
    auto area = getLocalBounds().toFloat();
    g.setColour (theme::grid.withAlpha (0.55f));
    g.fillRoundedRectangle (area, 12.0f);

    if (dirty)   // first paint (or a resize) before the timer ran
    {
        shown = readKey();
        dirty = false;
        rebuild();
    }

    auto plot = area.reduced (mode == Mode::Wave ? 12.0f : 14.0f, 12.0f);
    if (mode == Mode::Wave)
        plot = plot.withTrimmedTop (16.0f);
    else
        plot = plot.withTrimmedLeft (22.0f).withTrimmedBottom (14.0f).withTrimmedTop (10.0f);

    g.saveState();
    g.setColour (accent);
    if (mode == Mode::Wave)
        paintWave (g, plot);
    else
        paintSpectrum (g, plot);
    g.restoreState();

    g.setColour (theme::textMuted);
    g.setFont (theme::font (10.0f, true));
    g.drawText (juce::String (params::noiseTypes[juce::jlimit (0, params::noiseTypes.size() - 1, shown.type)]).toUpperCase()
                    + (mode == Mode::Wave ? "  20 ms" : "  spectrum at C4"),
                area.reduced (14.0f, 8.0f).removeFromTop (14.0f), juce::Justification::topLeft);
}

void NoiseView::paintWave (juce::Graphics& g, juce::Rectangle<float> plot)
{
    const auto accent = ui::slotAccent (slot);
    const float mid = plot.getCentreY(), half = plot.getHeight() * 0.5f;
    g.setColour (theme::textMuted.withAlpha (0.35f));
    g.drawHorizontalLine ((int) mid, plot.getX(), plot.getRight());
    if (wave.empty())
        return;

    // Peak-normalised to the plot, but never boosted past 4x, so quiet types still read as quiet
    float peak = 0.0f;
    for (float v : wave)
        peak = juce::jmax (peak, std::abs (v));
    const float scale = 1.0f / juce::jlimit (0.25f, 1.0f, peak);

    juce::Path p;
    const int n = (int) wave.size();
    const int cols = juce::jmax (1, (int) plot.getWidth());
    for (int c = 0; c < cols; ++c)
    {
        // min / max over the samples that land on this column, so clicks and spikes are never lost
        const int i0 = c * n / cols, i1 = juce::jmax (i0 + 1, (c + 1) * n / cols);
        float lo = wave[(size_t) i0], hi = lo;
        for (int i = i0; i < i1; ++i)
        {
            lo = juce::jmin (lo, wave[(size_t) i]);
            hi = juce::jmax (hi, wave[(size_t) i]);
        }
        const float x = plot.getX() + (float) c;
        const float yHi = mid - juce::jlimit (-1.0f, 1.0f, hi * scale) * half * 0.92f;
        const float yLo = mid - juce::jlimit (-1.0f, 1.0f, lo * scale) * half * 0.92f;
        p.addLineSegment ({ x, yHi, x, juce::jmax (yLo, yHi + 1.0f) }, 0.6f);
    }
    g.setColour (accent.withAlpha (0.75f));
    g.fillPath (p);
}

void NoiseView::paintSpectrum (juce::Graphics& g, juce::Rectangle<float> plot)
{
    const auto accent = ui::slotAccent (slot);
    const float minDb = topDb - kSpanDb;
    auto yOf = [&] (float db) { return plot.getBottom() - plot.getHeight() * (juce::jlimit (minDb, topDb, db) - minDb) / kSpanDb; };
    auto xOf = [&] (double hz) { return plot.getX() + plot.getWidth() * (float) (std::log (hz / kMinHz) / std::log (kMaxHz / kMinHz)); };

    // Grid: decades on the frequency axis, 24 dB steps on the level axis
    g.setFont (theme::font (9.5f));
    for (double hz : { 100.0, 1000.0, 10000.0 })
    {
        g.setColour (theme::panelBorder);
        g.drawVerticalLine ((int) xOf (hz), plot.getY(), plot.getBottom());
        g.setColour (theme::textMuted);
        g.drawText (hz >= 1000.0 ? juce::String ((int) (hz / 1000.0)) + "k" : juce::String ((int) hz),
                    juce::Rectangle<float> (xOf (hz) - 20.0f, plot.getBottom() + 1.0f, 40.0f, 12.0f), juce::Justification::centred);
    }
    for (float db = std::ceil (minDb / 24.0f) * 24.0f; db <= topDb - 3.0f; db += 24.0f)
    {
        g.setColour (theme::panelBorder);
        g.drawHorizontalLine ((int) yOf (db), plot.getX(), plot.getRight());
        g.setColour (theme::textMuted);
        g.drawText (juce::String ((int) db), juce::Rectangle<float> (plot.getX() - 24.0f, yOf (db) - 6.0f, 21.0f, 12.0f),
                    juce::Justification::centredRight);
    }
    if (curveDb.empty())
        return;

    const int cols = (int) curveDb.size();
    juce::Path line, fill;
    for (int c = 0; c < cols; ++c)
    {
        const float x = plot.getX() + plot.getWidth() * (float) c / (float) (cols - 1);
        const float y = yOf (curveDb[(size_t) c]);
        if (c == 0)
        {
            line.startNewSubPath (x, y);
            fill.startNewSubPath (x, plot.getBottom());
            fill.lineTo (x, y);
        }
        else
        {
            line.lineTo (x, y);
            fill.lineTo (x, y);
        }
    }
    fill.lineTo (plot.getRight(), plot.getBottom());
    fill.closeSubPath();
    g.setColour (accent.withAlpha (0.18f));
    g.fillPath (fill);
    g.setColour (accent);
    g.strokePath (line, juce::PathStrokeType (1.6f, juce::PathStrokeType::curved));
}

} // namespace moder
