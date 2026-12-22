#include "moder/Synth.h"

#include <algorithm>
#include <cmath>

namespace moder {

namespace {

double noteToHz(double note) { return 440.0 * std::exp2((note - 69.0) / 12.0); }

} // namespace

// ---------------------------------------------------------------------------------------------
// Voice

void Voice::start(int note, float velocity, std::uint64_t age, bool resetPhase) noexcept {
    note_ = note;
    velocity_ = velocity;
    age_ = age;
    released_ = false;
    if (resetPhase)
        osc_.resetPhase();
    env_.noteOn();
}

void Voice::render(float* left, float* right, int n, const SlotRamps& slots, double pitchOffsetSemitones) noexcept {
    osc_.setFrequency(noteToHz(note_ + pitchOffsetSemitones));

    std::fill_n(bufferL_.begin(), n, 0.0f);
    std::fill_n(bufferR_.begin(), n, 0.0f);
    osc_.render(bufferL_.data(), bufferR_.data(), n, slots);

    for (int i = 0; i < n; ++i) {
        const float g = env_.process() * velocity_;
        left[i] += bufferL_[static_cast<size_t>(i)] * g;
        right[i] += bufferR_[static_cast<size_t>(i)] * g;
        if (!env_.isActive()) {
            note_ = -1;
            break;
        }
    }
}

// ---------------------------------------------------------------------------------------------
// Synth

Synth::Synth() {
    for (int w = 0; w < static_cast<int>(Waveform::Count); ++w)
        builtinWavetable(static_cast<Waveform>(w)); // build the built-in tables now, not on the audio thread
    warmAnalogTables();
    scratchL_.resize(512);
    scratchR_.resize(512);
}

void Synth::prepare(double sampleRate, int maxBlockSize) {
    sampleRate_ = sampleRate;
    const int block = std::max(1, maxBlockSize);
    scratchL_.assign(static_cast<size_t>(block), 0.0f);
    scratchR_.assign(static_cast<size_t>(block), 0.0f);
    gainSmoothCoef_ = static_cast<float>(std::exp(-1.0 / (0.02 * sampleRate)));  // ~20 ms
    slotSmoothCoef_ = static_cast<float>(std::exp(-1.0 / (0.01 * sampleRate)));  // ~10 ms
    currentGain_ = params_.gain;

    for (size_t s = 0; s < slotLevel_.size(); ++s) {
        const auto& slot = params_.osc1.slots[s];
        slotTable_[s] = slot.table;
        slotLevel_[s] = slot.table != nullptr ? slot.level : 0.0f;
        slotIndex_[s] = slot.index;
        slotPhase_[s] = slot.phase;
        slotPan_[s] = slot.pan;
        slotWidth_[s] = slot.pulseWidth;
        slotWarp_[s] = slot.warp.amount;
    }

    std::uint32_t voiceIndex = 0;
    for (auto& v : voices_) {
        v.prepare(sampleRate, block);
        v.setNoiseSeed(voiceIndex++); // each voice its own noise
        v.setEnvelope(params_.env1);
    }
    reset();
}

void Synth::reset() noexcept {
    for (auto& v : voices_)
        v.kill();
}

void Synth::setParameters(const SynthParameters& p) noexcept {
    params_ = p;
    for (auto& v : voices_)
        v.setEnvelope(p.env1);
}

Voice* Synth::findVoiceForNote(int note) noexcept {
    // 1. Same key still held: retrigger it in place (keeps phase -> no click).
    for (auto& v : voices_)
        if (v.isActive() && !v.isReleased() && v.note() == note)
            return &v;

    // 2. A free voice.
    for (auto& v : voices_)
        if (!v.isActive())
            return &v;

    // 3. Steal: quietest released voice, otherwise the oldest held one.
    Voice* best = nullptr;
    for (auto& v : voices_)
        if (v.isReleased() && (best == nullptr || v.envelopeLevel() < best->envelopeLevel()))
            best = &v;
    if (best != nullptr)
        return best;

    for (auto& v : voices_)
        if (best == nullptr || v.age() < best->age())
            best = &v;
    return best;
}

void Synth::noteOn(int note, float velocity) noexcept {
    Voice* v = findVoiceForNote(note);
    const bool retrigger = v->isActive() && v->note() == note && !v->isReleased();
    v->start(note, velocity, ++noteCounter_, !retrigger);
}

void Synth::noteOff(int note) noexcept {
    for (auto& v : voices_)
        if (v.isActive() && !v.isReleased() && v.note() == note)
            v.release();
}

void Synth::allNotesOff() noexcept {
    for (auto& v : voices_)
        if (v.isActive())
            v.release();
}

void Synth::render(float* const* channels, int numChannels, int startSample, int numSamples) noexcept {
    const double pitchOffset = params_.osc1.pitchOffsetSemitones();

    while (numSamples > 0) {
        const int n = std::min(numSamples, static_cast<int>(scratchL_.size()));
        std::fill_n(scratchL_.begin(), n, 0.0f);
        std::fill_n(scratchR_.begin(), n, 0.0f);

        // Slot level / pan / index / phase / width: exponential smoothing evaluated per chunk, applied as a linear ramp.
        SlotRamps ramps;
        const float k = std::pow(slotSmoothCoef_, static_cast<float>(n));
        for (size_t s = 0; s < ramps.size(); ++s) {
            const auto& slot = params_.osc1.slots[s];
            if (slot.table != slotTable_[s]) {
                slotTable_[s] = slot.table;
                slotIndex_[s] = slot.index; // new source: don't sweep the index across it
            }
            const float targetLevel = slot.table != nullptr ? slot.level : 0.0f;
            auto& r = ramps[s];
            r.table = slot.table;
            r.analog = slot.table != nullptr ? slot.analog : nullptr;
            r.levelStart = slotLevel_[s];
            r.levelEnd = slotLevel_[s] = targetLevel + (slotLevel_[s] - targetLevel) * k;
            r.indexStart = slotIndex_[s];
            r.indexEnd = slotIndex_[s] = slot.index + (slotIndex_[s] - slot.index) * k;
            r.panStart = slotPan_[s];
            r.panEnd = slotPan_[s] = slot.pan + (slotPan_[s] - slot.pan) * k;
            r.phaseStart = slotPhase_[s];
            r.phaseEnd = slotPhase_[s] = slot.phase + (slotPhase_[s] - slot.phase) * k;
            if ((slot.pulseWidth > 0.0f) != (slotWidth_[s] > 0.0f))
                slotWidth_[s] = slot.pulseWidth; // pulse switched on/off: no sweep from/to 0
            r.widthStart = slotWidth_[s];
            r.widthEnd = slotWidth_[s] = slot.pulseWidth + (slotWidth_[s] - slot.pulseWidth) * k;
            r.warpMode = slot.warp.mode;
            r.warpSecond = slot.warp.second;
            r.warpSrc = slot.warp.src;
            r.oversample = slot.oversample;
            for (size_t w = 0; w < slot.warp.amount.size(); ++w) {
                r.warpStart[w] = slotWarp_[s][w];
                r.warpEnd[w] = slotWarp_[s][w] = slot.warp.amount[w] + (slotWarp_[s][w] - slot.warp.amount[w]) * k;
            }
            r.octave = slot.octave;
            r.semitones = slot.semitones;
            r.unison = slot.unison;
            r.detuneCents = slot.detuneCents;
            r.blend = slot.blend;
            r.spread = slot.spread;
            r.stack = slot.stack;
            r.stackInterval = slot.stackInterval;
            r.stackDirection = slot.stackDirection;
            r.stackAssign = slot.stackAssign;
            r.detuneCurve = slot.detuneCurve;
            r.phaseRand = slot.phaseRand;
            r.noise = slot.noise;
            r.noiseType = slot.noiseType;
            r.noiseTone = slot.noiseTone;
            r.noiseKeyTrack = slot.noiseKeyTrack;
        }

        for (auto& v : voices_)
            if (v.isActive())
                v.render(scratchL_.data(), scratchR_.data(), n, ramps, pitchOffset);

        const float target = params_.gain;
        for (int i = 0; i < n; ++i) {
            currentGain_ = target + (currentGain_ - target) * gainSmoothCoef_;
            const float l = scratchL_[static_cast<size_t>(i)] * currentGain_;
            const float r = scratchR_[static_cast<size_t>(i)] * currentGain_;
            if (numChannels == 1) {
                channels[0][startSample + i] = 0.5f * (l + r);
                continue;
            }
            for (int c = 0; c < numChannels; ++c)
                channels[c][startSample + i] = c % 2 == 0 ? l : r;
        }

        startSample += n;
        numSamples -= n;
    }
}

int Synth::activeVoiceCount() const noexcept {
    return static_cast<int>(std::count_if(voices_.begin(), voices_.end(), [](const Voice& v) { return v.isActive(); }));
}

} // namespace moder
