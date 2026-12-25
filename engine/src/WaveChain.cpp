#include "moder/WaveChain.h"

#include <algorithm>
#include <cmath>

namespace moder {

double WaveChainSettings::stepSeconds(int k) const noexcept {
    const auto& s = steps[static_cast<size_t>(std::clamp(k, 0, kMaxWaveChainSteps - 1))];
    const double len = sync ? static_cast<double>(s.sixteenths) * 15.0 / std::max(bpm, 1.0) : static_cast<double>(s.seconds);
    return std::max(len / std::max(static_cast<double>(rate), 0.01), 0.001);
}

namespace {
constexpr int kSub = 64;                // render sub-chunk (step boundaries split it further)
constexpr double kDeclickSeconds = 0.002; // a step cut without a crossfade still fades out this fast
constexpr double kAttackDeclickSeconds = 0.0005; // the shortest fade in of a sample step
} // namespace

int WaveChainVoice::nextStep(const WaveChainSettings& set) noexcept {
    const int n = std::clamp(set.numSteps, 1, kMaxWaveChainSteps);
    const int ls = std::clamp(set.loopStart, 0, n - 1);
    const int le = std::clamp(set.loopEnd, ls, n - 1);
    const int next = step_ + 1;
    switch (set.play) {
    case WaveChainPlay::Loop:
        if (released_)
            return next < n ? next : -1; // after release: on to the end, then the last step plays out
        if (step_ == le)
            return ls;
        return next < n ? next : ls;
    case WaveChainPlay::PingPong: {
        if (released_)
            return next < n ? next : -1;
        if (step_ < ls || step_ > le)
            return next < n && next <= le ? next : ls; // (started outside the range) walk into it
        if (ls == le)
            return ls;
        int k = step_ + direction_;
        if (k > le) {
            direction_ = -1;
            k = le - 1;
        } else if (k < ls) {
            direction_ = 1;
            k = ls + 1;
        }
        return std::clamp(k, ls, le);
    }
    case WaveChainPlay::Once:
    case WaveChainPlay::Count:
        break;
    }
    return next < n ? next : -1;
}

void WaveChainVoice::begin(const WaveChain& chain, const WaveChainSettings& set, const WaveChainChunk& c, int step) noexcept {
    const auto& st = set.steps[static_cast<size_t>(step)];
    step_ = step;
    stepTime_ = 0.0;
    stepLength_ = std::max(set.stepSeconds(step) / chainMacroRate(c.macros[ChainMacroRate]), 1.0e-3);
    const double fadeSeconds = static_cast<double>(chainMacroFade(st.fade, c.macros[ChainMacroFade])) * stepLength_;

    // The step that was playing fades out over this step's crossfade (or a quick declick)
    if (current_ >= 0) {
        auto& old = players_[static_cast<size_t>(current_)];
        if (old.active)
            old.fadeStep = -static_cast<float>(1.0 / (std::max(fadeSeconds, kDeclickSeconds) * c.sampleRate));
    }
    current_ = -1;

    const Wavetable* table = chain.table(st.source);
    if (table != nullptr && table->frames.empty())
        table = nullptr;
    if (table == nullptr && chain.sampled(st.source) == nullptr)
        return; // a rest (or a sound that didn't load)

    // A free player, else the quietest of the fading ones is cut
    int pick = -1;
    for (int k = 0; k < kPlayers; ++k)
        if (!players_[static_cast<size_t>(k)].active) {
            pick = k;
            break;
        }
    if (pick < 0) {
        pick = 0;
        for (int k = 1; k < kPlayers; ++k)
            if (players_[static_cast<size_t>(k)].fade < players_[static_cast<size_t>(pick)].fade)
                pick = k;
    }

    auto& p = players_[static_cast<size_t>(pick)];
    p = Player{};
    p.source = st.source;
    p.keyTrack = st.keyTrack;
    const double transpose = static_cast<double>(st.semitones) + static_cast<double>(st.cents) / 100.0;
    p.offset = st.keyTrack ? transpose : static_cast<double>(st.fixedKey) + transpose;
    const float pan = std::clamp(st.pan, -1.0f, 1.0f);
    p.level = std::max(st.level, 0.0f);
    p.panL = std::sqrt(1.0f - pan);
    p.panR = std::sqrt(1.0f + pan);
    // Always a short fade in, so a step never starts with a jump: oscillators 2 ms, samples 0.5 ms (keeps attacks sharp)
    {
        const double fadeIn = std::max(fadeSeconds, table != nullptr ? kDeclickSeconds : kAttackDeclickSeconds);
        p.fade = 0.0f;
        p.fadeStep = static_cast<float>(1.0 / (fadeIn * c.sampleRate));
    }
    p.voices = c.voices;
    if (table != nullptr) {
        // An oscillator: every unison voice starts at phase 0 (a step is an attack, so it starts the same each time)
        p.table = table;
        p.frame = std::clamp(st.start, 0.0f, 1.0f);
        p.active = true;
        current_ = pick;
        return;
    }
    const Multisample& ms = *chain.sampled(st.source);
    p.set = &ms;
    const double note = st.keyTrack ? c.playedNote + transpose : p.offset;
    const int key = std::clamp(static_cast<int>(std::lround(note)), 0, 127);
    const int vel = std::clamp(static_cast<int>(std::lround(c.velocity * 127.0f)), 1, 127);
    const float v = static_cast<float>(vel) / 127.0f;
    for (size_t ri = 0; ri < ms.regions.size() && p.count < kLayers; ++ri) {
        const auto& r = ms.regions[ri];
        if (r.sample < 0 || !r.matches(key, vel))
            continue;
        auto& l = p.layers[static_cast<size_t>(p.count++)];
        l.region = static_cast<int>(ri);
        const double from = static_cast<double>(r.start)
                            + std::clamp(static_cast<double>(st.start + chainMacroOffset(c.macros[ChainMacroStart])), 0.0, 1.0)
                                  * static_cast<double>(r.end - r.start);
        l.pos.fill(from);
        l.done.fill(false);
        const float g = r.gain * (1.0f - r.velTrack + r.velTrack * v * v);
        l.gainL = g * std::sqrt(1.0f - r.pan);
        l.gainR = g * std::sqrt(1.0f + r.pan);
    }
    if (p.count == 0)
        return; // nothing mapped to this key: a rest
    p.active = true;
    current_ = pick;
}

void WaveChainVoice::render(const WaveChain& chain, const WaveChainSettings& set, const WaveChainChunk& c, float* left,
                            float* right, float* mono, int n) noexcept {
    const int steps = std::clamp(set.numSteps, 1, kMaxWaveChainSteps);
    if (&chain != chain_) {
        // A new chain (a sound added or removed): the old one is freed soon, so the playing steps move over to the
        // new chain's copy of their sound (by index), or stop if it has none
        chain_ = &chain;
        for (auto& p : players_) {
            if (!p.active)
                continue;
            if (p.table != nullptr) {
                p.table = chain.table(p.source);
                p.active = p.table != nullptr && !p.table->frames.empty();
                continue;
            }
            const Multisample* ms = chain.sampled(p.source);
            p.set = ms;
            p.active = ms != nullptr;
            if (ms != nullptr)
                for (auto& l : p.layers)
                    if (l.region >= static_cast<int>(ms->regions.size()))
                        l.region = -1;
        }
    }
    if (start_) {
        start_ = false;
        ended_ = false;
        direction_ = 1;
        // A new note: what still sounds fades out quickly instead of being cut
        for (auto& p : players_)
            if (p.active)
                p.fadeStep = -static_cast<float>(1.0 / (kDeclickSeconds * c.sampleRate));
        current_ = -1;
        const int first = std::clamp(static_cast<int>(std::lround(std::clamp(c.position, 0.0f, 1.0f) * static_cast<float>(steps - 1))), 0, steps - 1);
        begin(chain, set, c, first);
    }
    if (step_ >= steps) { // the chain was shortened under a playing note
        step_ = steps - 1;
        stepTime_ = stepLength_;
    }

    const float invN = 1.0f / static_cast<float>(std::max(n, 1));
    int done = 0;
    while (done < n) {
        int len = std::min(n - done, kSub);
        if (!ended_) {
            // lengths, rate (and the Rate macro) and tempo may move under a playing step
            stepLength_ = std::max(set.stepSeconds(step_) / chainMacroRate(c.macros[ChainMacroRate]), 1.0e-3);
            const double remaining = (stepLength_ - stepTime_) * c.sampleRate;
            if (remaining < static_cast<double>(len))
                len = std::clamp(static_cast<int>(std::ceil(remaining)), 1, len);
        }
        for (int i = 0; i < len; ++i) {
            const float t = static_cast<float>(done + i) * invN;
            const float gain = c.levelStart + (c.levelEnd - c.levelStart) * t;
            const float pan = std::clamp(c.panStart + (c.panEnd - c.panStart) * t, -1.0f, 1.0f);
            panL_[static_cast<size_t>(i)] = gain * std::sqrt(1.0f - pan);
            panR_[static_cast<size_t>(i)] = gain * std::sqrt(1.0f + pan);
        }
        for (auto& p : players_)
            if (p.active)
                renderPlayer(p, c, left, right, mono, done, done + len, panL_.data(), panR_.data());
        done += len;
        stepTime_ += static_cast<double>(len) / c.sampleRate;
        if (!ended_ && stepTime_ >= stepLength_ - 0.5 / c.sampleRate) {
            const int next = nextStep(set);
            if (next < 0)
                ended_ = true; // the last step plays out
            else
                begin(chain, set, c, next);
        }
    }
}

void WaveChainVoice::renderPlayer(Player& p, const WaveChainChunk& c, float* left, float* right, float* mono, int from,
                                  int to, const float* panL, const float* panR) noexcept {
    const int voices = std::clamp(c.voices, 1, kMaxUnison);
    if (voices != p.voices) { // unison changed mid-step: new voices start where the first one is
        for (int k = 0; k < p.count; ++k) {
            auto& l = p.layers[static_cast<size_t>(k)];
            for (int v = p.voices; v < voices; ++v) {
                l.pos[static_cast<size_t>(v)] = l.pos[0];
                l.done[static_cast<size_t>(v)] = l.done[0];
            }
        }
        for (int v = p.voices; v < voices; ++v)
            p.phase[static_cast<size_t>(v)] = p.phase[0];
        p.voices = voices;
    }

    // The step's fade envelope over this span (shared by its layers and voices)
    std::array<float, kSub> env;
    const int len = to - from;
    float f = p.fade;
    for (int i = 0; i < len; ++i) {
        f = std::clamp(f + p.fadeStep, 0.0f, 1.0f);
        env[static_cast<size_t>(i)] = f * f * (3.0f - 2.0f * f) * p.level; // smoothstep: no corners at either end
    }
    p.fade = f;

    if (p.table != nullptr) {
        // Oscillator: a phase accumulator through the band-limited table, morphing between the two frames around
        // `frame`; it sounds for as long as the step (and its fade out) lasts
        const Wavetable& t = *p.table;
        const int frames = t.numFrames();
        const float fpos = std::clamp(p.frame + chainMacroOffset(c.macros[ChainMacroWave]), 0.0f, 1.0f) * static_cast<float>(frames - 1);
        const int f0 = std::clamp(static_cast<int>(fpos), 0, frames - 1), f1 = std::min(f0 + 1, frames - 1);
        const float morph = fpos - static_cast<float>(f0);
        const double note = p.keyTrack ? c.playedNote + p.offset : p.offset;
        const double hz = 440.0 * std::exp2((note - 69.0) / 12.0);
        const double maxRatio = BandlimitedTable::aliasFreeRatio(c.sampleRate);
        for (int vi = 0; vi < voices; ++vi) {
            const UnisonVoice* uv = c.layout != nullptr ? &c.layout[vi] : nullptr;
            const double inc = hz * (uv != nullptr ? uv->rate : 1.0) / c.sampleRate;
            if (inc >= 0.5)
                continue; // above Nyquist: nothing to play
            const float vgL = uv != nullptr ? uv->gainL : 1.0f, vgR = uv != nullptr ? uv->gainR : 1.0f;
            const auto& a = t.frames[static_cast<size_t>(f0)];
            const auto& b = t.frames[static_cast<size_t>(f1)];
            const auto& la = a.level(a.levelFor(inc, maxRatio));
            const auto& lb = b.level(b.levelFor(inc, maxRatio));
            double& ph = p.phase[static_cast<size_t>(vi)];
            for (int i = 0; i < len; ++i) {
                float v = la.read(ph);
                if (f1 != f0)
                    v += (lb.read(ph) - v) * morph;
                const float e = env[static_cast<size_t>(i)];
                const float ol = v * vgL * p.panL * e, orr = v * vgR * p.panR * e;
                const int o = from + i;
                left[o] += ol * panL[i];
                right[o] += orr * panR[i];
                if (mono != nullptr)
                    mono[o] += 0.5f * (ol + orr);
                ph += inc;
                if (ph >= 1.0)
                    ph -= 1.0;
            }
        }
        if (p.fade <= 0.0f && p.fadeStep < 0.0f)
            p.active = false;
        return;
    }

    const Multisample& ms = *p.set;
    bool anyPlaying = false;
    for (int k = 0; k < p.count; ++k) {
        auto& l = p.layers[static_cast<size_t>(k)];
        if (l.region < 0 || static_cast<size_t>(l.region) >= ms.regions.size())
            continue;
        const auto& r = ms.regions[static_cast<size_t>(l.region)];
        if (r.sample < 0)
            continue;
        const auto& b = *ms.samples[static_cast<size_t>(r.sample)];
        const double note = p.keyTrack ? c.playedNote + p.offset : p.offset;
        const double semis = (note - static_cast<double>(r.keyCenter)) * static_cast<double>(r.keyTrack) + static_cast<double>(r.tuneCents) / 100.0;
        const double base = std::exp2(semis / 12.0) * b.sampleRate / c.sampleRate;
        const bool looping = r.loops() && !(r.loop == SampleLoop::Sustain && released_);
        const double loopLen = static_cast<double>(r.loopEnd - r.loopStart + 1);
        const double xfLen = static_cast<double>(r.crossfade);
        const double xfStart = r.crossfade > 0 ? static_cast<double>(r.loopEnd) + 1.0 - xfLen : 1.0e300;
        const float* dl = b.left.data();
        const float* dr = b.stereo() ? b.right.data() : dl;
        auto at = [&](const float* d, int idx) {
            if (looping && idx > r.loopEnd)
                idx -= r.loopEnd - r.loopStart + 1;
            return d[std::clamp(idx, r.start, r.end)];
        };
        auto hermite = [&](const float* d, int i0, float t) {
            const float xm = at(d, i0 - 1), x0 = at(d, i0), x1 = at(d, i0 + 1), x2 = at(d, i0 + 2);
            const float c1 = 0.5f * (x1 - xm);
            const float c2 = xm - 2.5f * x0 + 2.0f * x1 - 0.5f * x2;
            const float c3 = 0.5f * (x2 - xm) + 1.5f * (x0 - x1);
            return ((c3 * t + c2) * t + c1) * t + x0;
        };
        for (int vi = 0; vi < voices; ++vi) {
            if (l.done[static_cast<size_t>(vi)])
                continue;
            const UnisonVoice* uv = c.layout != nullptr ? &c.layout[vi] : nullptr;
            const double rate = base * (uv != nullptr ? uv->rate : 1.0);
            const float vgL = uv != nullptr ? uv->gainL : 1.0f, vgR = uv != nullptr ? uv->gainR : 1.0f;
            auto& pos = l.pos[static_cast<size_t>(vi)];
            for (int i = 0; i < len; ++i) {
                if (looping) {
                    while (pos >= static_cast<double>(r.loopEnd) + 1.0)
                        pos -= loopLen;
                } else if (pos > static_cast<double>(r.end)) {
                    l.done[static_cast<size_t>(vi)] = true;
                    break;
                }
                const int i0 = static_cast<int>(pos);
                const float t = static_cast<float>(pos - static_cast<double>(i0));
                float vl = hermite(dl, i0, t);
                float vr = dr != dl ? hermite(dr, i0, t) : vl;
                if (looping && pos >= xfStart) {
                    const double back = pos - loopLen;
                    const int j0 = static_cast<int>(back);
                    const float u = static_cast<float>(back - static_cast<double>(j0));
                    const float x = static_cast<float>((pos - xfStart) / xfLen);
                    const float out = std::cos(x * 1.5707963f), in = std::sin(x * 1.5707963f);
                    vl = vl * out + hermite(dl, j0, u) * in;
                    vr = dr != dl ? vr * out + hermite(dr, j0, u) * in : vl;
                }
                const float e = env[static_cast<size_t>(i)];
                const float ol = vl * l.gainL * vgL * p.panL * e;
                const float orr = vr * l.gainR * vgR * p.panR * e;
                const int o = from + i;
                left[o] += ol * panL[i];
                right[o] += orr * panR[i];
                if (mono != nullptr)
                    mono[o] += 0.5f * (ol + orr);
                pos += rate;
            }
            if (!l.done[static_cast<size_t>(vi)])
                anyPlaying = true;
        }
    }
    if (!anyPlaying || (p.fade <= 0.0f && p.fadeStep < 0.0f))
        p.active = false;
}

} // namespace moder
