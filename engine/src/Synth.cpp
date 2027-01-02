#include "moder/Synth.h"

#include <algorithm>
#include <cmath>

namespace moder {

namespace {

double noteToHz(double note) { return 440.0 * std::exp2((note - 69.0) / 12.0); }

bool slotSounds(const SlotRamp& r) noexcept {
    return !r.muted && r.table != nullptr && !r.table->frames.empty() && (r.levelStart > 0.0f || r.levelEnd > 0.0f);
}

} // namespace

// ---------------------------------------------------------------------------------------------
// Voice

void Voice::prepare(double sampleRate, int maxBlockSize) {
    sampleRate_ = sampleRate;
    const int block = maxBlockSize > 0 ? maxBlockSize : 1;
    combs_.prepare(sampleRate);
    spectral_.prepare();
    for (size_t o = 0; o < osc_.size(); ++o) {
        osc_[o].prepare(sampleRate, block);
        osc_[o].setSpectralPool(&spectral_);
        osc_[o].setWaveChainPool(&chains_);
        osc_[o].setGranularPool(&grains_);
        osc_[o].setPhysicalPool(&phys_);
    }
    voicePath_.prepare(sampleRate, block, combs_);
    env_.prepare(sampleRate);
    for (auto& e : modEnv_)
        e.prepare(sampleRate);
    for (auto* b : {&bufferL_, &bufferR_})
        b->assign(static_cast<size_t>(block), 0.0f);
    for (auto& b : envBuf_)
        b.assign(static_cast<size_t>(block), 0.0f);
    for (size_t b = 0; b < static_cast<size_t>(kNumBuses); ++b) {
        busL_[b].assign(static_cast<size_t>(block), 0.0f);
        busR_[b].assign(static_cast<size_t>(block), 0.0f);
        busLp_[b] = busL_[b].data();
        busRp_[b] = busR_[b].data();
    }
    for (size_t l = 0; l < static_cast<size_t>(kNumLanes); ++l) {
        for (auto* b : {&oscLaneL_[l], &oscLaneR_[l], &voiceLaneL_[l], &voiceLaneR_[l]})
            b->assign(static_cast<size_t>(block), 0.0f);
        oscLaneLp_[l] = oscLaneL_[l].data();
        oscLaneRp_[l] = oscLaneR_[l].data();
        voiceLaneLp_[l] = voiceLaneL_[l].data();
        voiceLaneRp_[l] = voiceLaneR_[l].data();
    }
}

void Voice::start(int note, float velocity, std::uint64_t age, bool resetPhase, const SynthParameters& p,
                  const StartOptions& options) noexcept {
    const bool wasActive = isActive(); // before the note fields change (a gated voice counts its held key)
    pitch_ = note;
    glideSamples_ = 0;
    if (options.glideFrom >= 0.0f && p.glideSeconds > 0.0f && std::abs(options.glideFrom - static_cast<float>(note)) > 1.0e-3f) {
        pitch_ = options.glideFrom;
        glideSamples_ = std::max(1, static_cast<int>(p.glideSeconds * sampleRate_));
        glideStep_ = (static_cast<double>(note) - pitch_) / glideSamples_;
    }
    if (!options.retrigger && wasActive) { // mono legato: the voice keeps sounding, only the pitch moves
        note_ = note;
        age_ = age;
        released_ = false;
        return;
    }
    note_ = note;
    velocity_ = velocity;
    age_ = age;
    released_ = false;
    const bool fresh = !wasActive;
    gatedMask_ = gatedEnvelopes(p.mod);
    resetGates();
    arpPitch_.fill(0.0f);
    if (resetPhase) {
        for (auto& o : osc_)
            o.resetPhase();
        if (fresh) { // a fresh voice: no ringing left over from the previous note
            voicePath_.reset();
        }
    } else {
        for (auto& o : osc_) // a retrigger keeping its phase (mono, not overlapping): the VCO64 table starts over
            o.restartTables();
    }
    if (fresh) {
        modPrimed_ = false; // modulated ramps start where the modulation is, not where the last note left it
        ampPrimed_ = false;
        ampMask_ = ampMaskOf(p, nullptr);
        env_.reset();
        ampParams_ = p.env1;
        modEnvParams_ = p.modEnv;
        envAmount_ = p.envAmount;
        lfoParams_ = p.lfo;
        lfoRateMul_.fill(1.0f);
        for (size_t e = 0; e < modEnv_.size(); ++e) {
            modEnv_[e].reset();
            modEnv_[e].setParameters(modEnvParams_[e]);
        }
    }
    rng_ = rng_ * 1664525u + 1013904223u;
    random_ = static_cast<float>(rng_ >> 8) / 16777216.0f;
    for (size_t l = 0; l < lfo_.size(); ++l) {
        if (p.lfo[l].trigger == LfoTrigger::Free)
            lfo_[l].restartDelay();
        else
            lfo_[l].trigger(0.0);
    }
    for (size_t q = 0; q < modSeqPhase_.size(); ++q)
        if (p.modSeq[q].trigger == ModSeqTrigger::Retrigger)
            modSeqPhase_[q] = 0.0;
    for (size_t q = 0; q < envSeqPos_.size(); ++q)
        if (p.envSeq[q].trigger == ModSeqTrigger::Retrigger)
            envSeqPos_[q] = 0.0;
    // Gated envelopes wait for their sources (the first block opens them if a gate is open)
    for (int e = 0; e < kNumEnvelopes; ++e)
        if ((gatedMask_ >> e & 1u) == 0)
            envelope(e).noteOn();
    for (auto& o : osc_) {
        if (fresh)
            o.resetEnvelopes(); // FM operators: nothing left over from the previous note's release
        o.noteOn(velocity);
    }
    if (options.join != nullptr && options.join != this) { // legato: continue where the held voice is
        const Voice& j = *options.join;
        env_ = j.env_;
        modEnv_ = j.modEnv_;
        lfo_ = j.lfo_;
        modSeqPhase_ = j.modSeqPhase_;
        envSeqPos_ = j.envSeqPos_;
    }
}

unsigned Voice::ampMaskOf(const SynthParameters& p, const std::array<bool, kNumOscillators>* active) noexcept {
    unsigned mask = 0;
    for (size_t o = 0; o < static_cast<size_t>(kNumOscillators); ++o) {
        const int e = p.osc[o].ampEnv;
        if ((active == nullptr || (*active)[o]) && e >= 0 && e < kNumEnvelopes)
            mask |= 1u << e;
    }
    return mask != 0 ? mask : 1u; // nothing enveloped: envelope 1 gates the voice
}

float Voice::modOffset(int route) const noexcept {
    if (plan_ == nullptr || route < 0 || route >= kMaxModRoutes || note_ < 0)
        return 0.0f;
    const int r = plan_->routeOfInput[static_cast<size_t>(route)];
    return r < 0 ? 0.0f : targetSum_[static_cast<size_t>(plan_->routes[static_cast<size_t>(r)].target)];
}

InsertParameters& Voice::insertCopy(int path, int insert, const SynthParameters& p) noexcept {
    auto& copy = insertCopy_[static_cast<size_t>(path)][static_cast<size_t>(insert)];
    auto& copied = insertCopied_[static_cast<size_t>(path)];
    if ((copied >> insert & 1u) == 0) {
        copy = p.voicePath.inserts[static_cast<size_t>(insert)];
        copied |= 1u << insert;
        pathOv_[static_cast<size_t>(path)].inserts[static_cast<size_t>(insert)] = &copy;
    }
    return copy;
}

void Voice::applyTarget(int t, const ModTarget& target, float offset, const VoiceChunk& chunk) noexcept {
    const auto& params = *chunk.params;
    const ModScale scale = modScale(target.param);
    auto mod = [&](float base) { return scale.fromNorm(scale.toNorm(base) + offset); };
    const auto ts = static_cast<size_t>(t);
    // Ramped values: from last block's modulated value to this one's
    auto ramp = [&](float base, float& start, float& end) {
        const float v = mod(base);
        start = modPrimed_ ? targetPrev_[ts] : v;
        end = targetPrev_[ts] = v;
    };
    const auto a = static_cast<size_t>(target.a), b = static_cast<size_t>(target.b);

    switch (target.param) {
    case ModParam::OscPitch: // virtual (no knob): a plain offset, travel = the range's span, not clamped to it
        pitchMod_[a] += std::clamp(offset * (scale.max - scale.min), -96.0f, 96.0f);
        return;
    case ModParam::OscFine: pitchMod_[a] += (mod(params.osc[a].fineCents) - params.osc[a].fineCents) / 100.0f; return;
    default: break;
    }

    if (isSlotParam(target.param)) {
        auto& r = slotRamps_[a][b];
        switch (target.param) {
        case ModParam::SlotLevel: ramp(r.levelEnd, r.levelStart, r.levelEnd); break;
        case ModParam::SlotPan: ramp(r.panEnd, r.panStart, r.panEnd); break;
        case ModParam::SlotIndex: ramp(r.indexEnd, r.indexStart, r.indexEnd); break;
        case ModParam::SlotPhase: ramp(r.phaseEnd, r.phaseStart, r.phaseEnd); break;
        case ModParam::SlotWidth:
            if (r.widthEnd > 0.0f) // pulses only
                ramp(r.widthEnd, r.widthStart, r.widthEnd);
            break;
        case ModParam::SlotDetune: r.detuneCents = mod(r.detuneCents); break;
        case ModParam::SlotBlend: r.blend = mod(r.blend); break;
        case ModParam::SlotSpread: r.spread = mod(r.spread); break;
        case ModParam::SlotWarp1:
        case ModParam::SlotWarp2:
        case ModParam::SlotWarp3:
        case ModParam::SlotWarp4: {
            const auto w = static_cast<size_t>(static_cast<int>(target.param) - static_cast<int>(ModParam::SlotWarp1));
            ramp(r.warpEnd[w], r.warpStart[w], r.warpEnd[w]);
            break;
        }
        case ModParam::SlotNoiseTone: r.noiseTone = mod(r.noiseTone); break;
        // (FM values are ramped by the oscillator, per voice)
        case ModParam::SlotFmAmount: r.fmAmount = mod(r.fmAmount); break;
        case ModParam::SlotFmFeedback: r.fmFeedback = mod(r.fmFeedback); break;
        // (the ring accumulator's rate: a step per chunk, no click (it only moves a phase increment))
        case ModParam::SlotVcoRing: r.vcoRingSemis = mod(r.vcoRingSemis); break;
        case ModParam::SlotVcoRingHz: r.vcoRingHz = mod(r.vcoRingHz); break;
        case ModParam::SlotPhysDecay: r.phys.decay = mod(r.phys.decay); break;
        case ModParam::SlotPhysTone: r.phys.tone = mod(r.phys.tone); break;
        case ModParam::SlotPhysPosition: r.phys.position = mod(r.phys.position); break;
        case ModParam::SlotPhysMaterial: r.phys.material = mod(r.phys.material); break;
        case ModParam::SlotPhysForce: r.phys.force = mod(r.phys.force); break;
        case ModParam::SlotPhysBody: r.phys.body = mod(r.phys.body); break;
        case ModParam::SlotPhysTension: r.phys.tension = mod(r.phys.tension); break;
        case ModParam::SlotPhysSpread: r.phys.spread = mod(r.phys.spread); break;
        case ModParam::SlotPdWarp: r.pdWarp = mod(r.pdWarp); break;
        case ModParam::SlotFmLevel1:
        case ModParam::SlotFmLevel2:
        case ModParam::SlotFmLevel3:
        case ModParam::SlotFmLevel4:
        case ModParam::SlotFmLevel5:
        case ModParam::SlotFmLevel6: {
            const auto k = static_cast<size_t>(static_cast<int>(target.param) - static_cast<int>(ModParam::SlotFmLevel1));
            r.fmLevel[k] = mod(r.fmLevel[k]);
            break;
        }
        default: break;
        }
        return;
    }

    if (isPathParam(target.param)) {
        const auto& pp = params.voicePath;
        auto& ov = pathOv_[a];
        if (target.param == ModParam::LaneVolume) { // (the path ramps lane gains per block)
            ov.volume[b] = mod(pp.lanes[b].volume);
            ov.volumeSet |= 1u << b;
            return;
        }
        if (target.param == ModParam::LanePan) {
            ov.pan[b] = mod(pp.lanes[b].pan);
            ov.panSet |= 1u << b;
            return;
        }
        auto& ins = insertCopy(target.a, target.b, params);
        switch (target.param) {
        case ModParam::InsCutoff: { // as an octave offset: the filter glides knob moves, not modulation
            const float base = std::max(ins.filter.cutoff, 10.0f);
            ins.filter.cutoffModOct = std::log2(mod(base) / base);
            break;
        }
        case ModParam::InsRes: ins.filter.res = mod(ins.filter.res); break;
        case ModParam::InsDrive: ins.filter.drive = mod(ins.filter.drive); break;
        case ModParam::InsKeyTrack: ins.filter.keyTrack = mod(ins.filter.keyTrack); break;
        case ModParam::InsMix: ins.mix = mod(ins.mix); break;
        case ModParam::InsPre: ins.shaper.preDb = mod(ins.shaper.preDb); break;
        case ModParam::InsPost: ins.shaper.postDb = mod(ins.shaper.postDb); break;
        case ModParam::InsFloor: ins.shaper.floorDb = mod(ins.shaper.floorDb); break;
        case ModParam::DistDrive: ins.dist.driveDb = mod(ins.dist.driveDb); break;
        case ModParam::DistShape: ins.dist.shape = mod(ins.dist.shape); break;
        case ModParam::DistOut: ins.dist.outDb = mod(ins.dist.outDb); break;
        case ModParam::RingRatio: ins.ring.ratio = mod(ins.ring.ratio); break;
        case ModParam::RingHz: ins.ring.hz = mod(ins.ring.hz); break;
        case ModParam::ResTune: ins.resonator.tune = mod(ins.resonator.tune); break;
        case ModParam::ResDecay: ins.resonator.decayMs = mod(ins.resonator.decayMs); break;
        case ModParam::ResBright: ins.resonator.bright = mod(ins.resonator.bright); break;
        case ModParam::FlRate: ins.flanger.rateHz = mod(ins.flanger.rateHz); break;
        case ModParam::FlDepth: ins.flanger.depth = mod(ins.flanger.depth); break;
        case ModParam::FlDelay: ins.flanger.delayMs = mod(ins.flanger.delayMs); break;
        case ModParam::FlFeedback: ins.flanger.feedback = mod(ins.flanger.feedback); break;
        case ModParam::FmVowel: ins.formant.vowel = mod(ins.formant.vowel); break;
        case ModParam::FmShift: ins.formant.shift = mod(ins.formant.shift); break;
        case ModParam::FmSharp: ins.formant.sharp = mod(ins.formant.sharp); break;
        default: break;
        }
        return;
    }

    if (isEnvParam(target.param)) {
        auto& e = a == 0 ? ampParams_ : modEnvParams_[a - 1];
        auto time = [&](float& seconds) { seconds = mod(seconds * 1000.0f) * 0.001f; };
        switch (target.param) {
        case ModParam::EnvAttack: time(e.attack); break;
        case ModParam::EnvHold: time(e.hold); break;
        case ModParam::EnvDecay: time(e.decay); break;
        case ModParam::EnvRelease: time(e.release); break;
        case ModParam::EnvSustain: e.sustain = mod(e.sustain); break;
        case ModParam::EnvAmount: envAmount_[a] = mod(envAmount_[a]); break;
        default: break;
        }
        return;
    }

    if (target.param == ModParam::LfoRate) {
        // a multiplier, so synced rates follow the same log distance as free ones
        lfoRateMul_[a] = std::exp(offset * std::log(scale.max / scale.min));
        return;
    }
    if (target.param == ModParam::LfoAmount)
        lfoParams_[a].amount = mod(lfoParams_[a].amount);
}

// Env Gate: gated envelopes open / retrigger / close with their sources while the key is held (key-up releases
// everything as usual). An envelope that loses its last gate route goes back to the key.
void Voice::applyGates(unsigned gated, const std::array<bool, kNumEnvelopes>& open, const std::array<bool, kNumEnvelopes>& trig) noexcept {
    const unsigned was = gatedMask_;
    gatedMask_ = gated;
    if (released_ || note_ < 0)
        return;
    for (int e = 0; e < kNumEnvelopes; ++e) {
        const auto es = static_cast<size_t>(e);
        if ((gated >> e & 1u) == 0) {
            if ((was >> e & 1u) != 0)
                envelope(e).noteOn();
            envGateOpen_[es] = false;
            continue;
        }
        if (trig[es])
            envelope(e).noteOn(); // the attack starts from the current level: no click
        else if (!open[es] && envGateOpen_[es])
            envelope(e).noteOff();
        envGateOpen_[es] = open[es];
    }
}

void Voice::modulate(int n, const VoiceChunk& chunk) noexcept {
    const auto& params = *chunk.params;
    const auto& plan = *chunk.mod;
    plan_ = &plan;

    // Sources. Envelope / LFO settings carry the modulation applied last block.
    std::array<float, static_cast<size_t>(ModSource::Count)> src{};
    src[static_cast<size_t>(ModSource::Env1)] = env_.level() * std::clamp(envAmount_[0], 0.0f, 1.0f);
    for (size_t e = 0; e < modEnv_.size(); ++e)
        src[static_cast<size_t>(envelopeModSource(static_cast<int>(e) + 1))] =
            modEnv_[e].level() * std::clamp(envAmount_[e + 1], 0.0f, 1.0f);
    for (size_t l = 0; l < lfo_.size(); ++l) {
        if (params.lfo[l].global) { // one for the whole synth: the synth ran it for this block
            src[static_cast<size_t>(lfoModSource(static_cast<int>(l)))] = chunk.globalLfo[l];
            continue;
        }
        const auto& ls = lfoParams_[l];
        if (ls.trigger == LfoTrigger::Free)
            lfo_[l].setPhase(chunk.freePhase[l]);
        const double rate = lfoRateHz(ls, params.bpm) * static_cast<double>(lfoRateMul_[l]);
        src[static_cast<size_t>(lfoModSource(static_cast<int>(l)))] = lfo_[l].process(ls, rate, n);
    }
    // Gates for Env Gate routes: open now, and whether this block (re)triggers
    std::array<bool, static_cast<size_t>(ModSource::Count)> gateOpen{}, gateTrig{};
    for (size_t q = 0; q < modSeqPhase_.size(); ++q) {
        const auto& ss = params.modSeq[q];
        const double ph = ss.trigger == ModSeqTrigger::Free ? chunk.modSeqFreePhase[q] : modSeqPhase_[q];
        modSeqShown_[q] = ph;
        modSeqValue_[q] = modSeqValueAt(ss, ph);
        const auto s = static_cast<size_t>(modSeqSource(static_cast<int>(q)));
        src[s] = modSeqValue_[q];
        { // a step's gate: open for its gate length when the step is above 0; every new step retriggers
            double into = 0.0;
            const int step = modSeqStepAt(ss, ph, &into);
            const bool newStep = step != gateModSeqStep_[q] || ph < gateModSeqPhase_[q];
            gateModSeqStep_[q] = step;
            gateModSeqPhase_[q] = ph;
            gateOpen[s] = ss.steps[static_cast<size_t>(step)] * std::clamp(ss.amount, 0.0f, 1.0f) > 1.0e-3f
                          && into < std::clamp(static_cast<double>(ss.gate), 0.0, 1.0);
            gateTrig[s] = gateOpen[s] && newStep;
        }
        if (ss.trigger != ModSeqTrigger::Free) {
            modSeqPhase_[q] += modSeqStepsPerSecond(ss, params.bpm) / modSeqLength(ss) * static_cast<double>(n) / sampleRate_;
            modSeqPhase_[q] -= std::floor(modSeqPhase_[q]);
        }
    }
    for (size_t q = 0; q < envSeqPos_.size(); ++q) {
        const auto& es = params.envSeq[q];
        const double x = envSeqWrap(es, es.trigger == ModSeqTrigger::Free ? chunk.envSeqFreePos[q] : envSeqPos_[q]);
        envSeqShown_[q] = x;
        envSeqValue_[q] = envSeqValueAt(es, x);
        src[static_cast<size_t>(envSeqModSource(static_cast<int>(q)))] = envSeqValue_[q];
        if (es.trigger != ModSeqTrigger::Free) {
            envSeqPos_[q] += envSeqUnitsPerSecond(es, params.bpm) * static_cast<double>(n) / sampleRate_;
            if (es.mode == EnvSeqMode::Loop) // keep it small (precision)
                envSeqPos_[q] = envSeqWrap(es, envSeqPos_[q]);
            else
                envSeqPos_[q] = std::min(envSeqPos_[q], static_cast<double>(kEnvSeqMaxLength) + 1.0);
        }
    }
    src[static_cast<size_t>(ModSource::Velocity)] = velocity_;
    src[static_cast<size_t>(ModSource::Note)] = static_cast<float>(note_) / 127.0f;
    src[static_cast<size_t>(ModSource::ModWheel)] = chunk.modWheel;
    src[static_cast<size_t>(ModSource::Aftertouch)] = chunk.aftertouch;
    src[static_cast<size_t>(ModSource::Random)] = random_;
    for (int m = 0; m < kNumMacros; ++m)
        src[static_cast<size_t>(macroModSource(m))] = std::clamp(params.macros[static_cast<size_t>(m)], 0.0f, 1.0f);
    // Arp sequencers: a step opens this voice unless the arp picked another key; while it does, the voice takes
    // the step's transposition (plus its arp octave)
    for (int q = 0; q < kNumArpSeqs; ++q) {
        const auto s = static_cast<size_t>(arpSeqModSource(q));
        const auto qs = static_cast<size_t>(q);
        const auto& as = chunk.arpSeq[qs];
        const bool mine = as.note < 0 || as.note == note_;
        src[s] = static_cast<float>(as.semitones) / static_cast<float>(kArpSeqRange);
        gateOpen[s] = as.open && mine;
        gateTrig[s] = gateOpen[s] && as.count != gateArpSeqCount_[qs];
        gateArpSeqCount_[qs] = as.count;
        if (mine && !released_ && (as.open || as.note < 0))
            arpPitch_[qs] = static_cast<float>(as.semitones + (as.note >= 0 ? as.octaveShift : 0));
    }
    // Every other source: open above the middle of its range, triggers when it rises past it (a square LFO gates)
    for (size_t s = 1; s < gateOpen.size(); ++s) {
        const auto source = static_cast<ModSource>(s);
        if (modSourceModSeq(source) < 0 && modSourceArpSeq(source) < 0)
            gateOpen[s] = (sourceIsBipolar(source, params) ? src[s] : 2.0f * src[s] - 1.0f) > 0.0f;
        gateTrig[s] = gateTrig[s] || (gateOpen[s] && (!srcGateOpen_[s] || gateFresh_));
        srcGateOpen_[s] = gateOpen[s];
    }
    gateFresh_ = false;

    // Start from the unmodulated values
    pitchMod_.fill(0.0f);
    insertCopied_.fill(0);
    for (auto& ov : pathOv_)
        ov = {};
    ampParams_ = params.env1;
    modEnvParams_ = params.modEnv;
    envAmount_ = params.envAmount;
    lfoParams_ = params.lfo;
    lfoRateMul_.fill(1.0f);
    for (size_t o = 0; o < kNumOscillators; ++o)
        if (plan.oscSlots[o])
            slotRamps_[o] = *chunk.slots[o];

    // Sum the routes per destination, then apply each destination once
    std::fill_n(targetSum_.begin(), plan.numTargets, 0.0f);
    std::array<bool, kNumEnvelopes> envOpen{}, envTrig{};
    for (int r = 0; r < plan.numRoutes; ++r) {
        const auto& route = plan.routes[static_cast<size_t>(r)];
        const auto& target = plan.targets[static_cast<size_t>(route.target)];
        if (target.param == ModParam::EnvGate) { // several sources on one gate: any of them opens / retriggers it
            envOpen[target.a] = envOpen[target.a] || gateOpen[static_cast<size_t>(route.source)];
            envTrig[target.a] = envTrig[target.a] || gateTrig[static_cast<size_t>(route.source)];
            continue;
        }
        const float v = routeSourceValue(src[static_cast<size_t>(route.source)], route.source, route.bipolar, params);
        targetSum_[static_cast<size_t>(route.target)] += v * route.amount;
    }
    for (int t = 0; t < plan.numTargets; ++t)
        applyTarget(t, plan.targets[static_cast<size_t>(t)], targetSum_[static_cast<size_t>(t)], chunk);
    // An arp sequencer gating an envelope transposes the oscillators that envelope shapes (once per oscillator:
    // the first such route wins); oscillators on other envelopes keep playing the key
    unsigned arpPitched = 0;
    for (int r = 0; r < plan.numRoutes; ++r) {
        const auto& route = plan.routes[static_cast<size_t>(r)];
        const auto& target = plan.targets[static_cast<size_t>(route.target)];
        const int q = modSourceArpSeq(route.source);
        if (target.param != ModParam::EnvGate || q < 0)
            continue;
        for (size_t o = 0; o < static_cast<size_t>(kNumOscillators); ++o)
            if (params.osc[o].ampEnv == target.a && (arpPitched >> o & 1u) == 0) {
                pitchMod_[o] += arpPitch_[static_cast<size_t>(q)];
                arpPitched |= 1u << o;
            }
    }
    applyGates(plan.gatedEnvs, envOpen, envTrig);
    modPrimed_ = true;
    env_.setParameters(ampParams_);
    for (size_t e = 0; e < modEnv_.size(); ++e)
        modEnv_[e].setParameters(modEnvParams_[e]);
}

void Voice::render(float* left, float* right, int n, const VoiceChunk& chunk, float* const* busL, float* const* busR) noexcept {
    const auto& params = *chunk.params;
    std::fill_n(bufferL_.begin(), n, 0.0f);
    std::fill_n(bufferR_.begin(), n, 0.0f);
    // Buses this block: only the ones a voice lane goes to (the rest stay untouched)
    unsigned buses = 0;
    for (int l = 0; l < kNumLanes; ++l) {
        const auto& lp = params.voicePath.lanes[static_cast<size_t>(l)];
        if (lp.target(l) < 0 && lp.bus() > 0)
            buses |= 1u << (lp.bus() - 1);
    }
    for (int b = 0; b < kNumBuses; ++b)
        if ((buses >> b & 1u) != 0) {
            std::fill_n(busLp_[static_cast<size_t>(b)], n, 0.0f);
            std::fill_n(busRp_[static_cast<size_t>(b)], n, 0.0f);
        }

    const bool modulated = chunk.mod != nullptr && chunk.mod->numRoutes > 0;
    if (modulated) {
        modulate(n, chunk);
    } else {
        plan_ = chunk.mod;
        pitchMod_.fill(0.0f);
        env_.setParameters(params.env1);
        envAmount_ = params.envAmount;
        modPrimed_ = false;
        for (size_t e = 0; e < modEnv_.size(); ++e)
            modEnv_[e].setParameters(params.modEnv[e]);
        applyGates(0, {}, {});
    }

    // Envelopes at audio rate (they run even when unused, so a route added mid-note finds them where they
    // should be): level times amount, the amount ramped from last block's
    ampMask_ = ampMaskOf(params, &chunk.oscActive);
    for (int e = 0; e < kNumEnvelopes; ++e) {
        const auto es = static_cast<size_t>(e);
        const float a1 = std::clamp(envAmount_[es], 0.0f, 1.0f);
        const float a0 = ampPrimed_ ? ampPrev_[es] : a1;
        const float da = (a1 - a0) / static_cast<float>(n);
        ampPrev_[es] = a1;
        auto& env = envelope(e);
        float* out = envBuf_[es].data();
        for (int i = 0; i < n; ++i)
            out[i] = env.process() * (a0 + da * static_cast<float>(i));
    }
    ampPrimed_ = true;

    // Slots -> (their oscillator's amp envelope) -> voice lanes -> voice path
    for (int l = 0; l < kNumLanes; ++l) {
        std::fill_n(voiceLaneLp_[static_cast<size_t>(l)], n, 0.0f);
        std::fill_n(voiceLaneRp_[static_cast<size_t>(l)], n, 0.0f);
    }
    unsigned voiceFed = 0;
    if (chunk.chordCount > 0) { // VCO64 arps: the held chord, relative to this voice's own key
        std::array<float, kMaxArpNotes> offsets{};
        for (int k = 0; k < chunk.chordCount; ++k)
            offsets[static_cast<size_t>(k)] = static_cast<float>(chunk.chord[static_cast<size_t>(k)] - note_);
        for (auto& osc : osc_)
            osc.setArpChord(offsets.data(), chunk.chordCount, chunk.chordVoice == this);
    }
    for (size_t o = 0; o < osc_.size(); ++o) {
        if (!chunk.oscActive[o])
            continue;
        const auto& op = params.osc[o];
        const bool slotsModulated = modulated && chunk.mod->oscSlots[o];
        const double pitch = pitch_ + op.pitchOffsetSemitones() + static_cast<double>(pitchMod_[o]);
        osc_[o].setFrequency(noteToHz(pitch));
        const float* amp = op.ampEnv >= 0 && op.ampEnv < kNumEnvelopes ? envBuf_[static_cast<size_t>(op.ampEnv)].data() : nullptr;
        if (amp == nullptr) { // no envelope: the slots go straight into the voice lanes
            voiceFed |= osc_[o].renderLanes(voiceLaneLp_.data(), voiceLaneRp_.data(), n, slotsModulated ? slotRamps_[o] : *chunk.slots[o]);
            continue;
        }
        for (int l = 0; l < kNumLanes; ++l) {
            std::fill_n(oscLaneLp_[static_cast<size_t>(l)], n, 0.0f);
            std::fill_n(oscLaneRp_[static_cast<size_t>(l)], n, 0.0f);
        }
        const unsigned fed = osc_[o].renderLanes(oscLaneLp_.data(), oscLaneRp_.data(), n, slotsModulated ? slotRamps_[o] : *chunk.slots[o]);
        voiceFed |= fed;
        for (int l = 0; l < kNumLanes; ++l) {
            if ((fed >> l & 1u) == 0)
                continue;
            const auto ls = static_cast<size_t>(l);
            float* laneL = voiceLaneLp_[ls];
            float* laneR = voiceLaneRp_[ls];
            const float* srcL = oscLaneLp_[ls];
            const float* srcR = oscLaneRp_[ls];
            for (int i = 0; i < n; ++i) {
                laneL[i] += srcL[i] * amp[i];
                laneR[i] += srcR[i] * amp[i];
            }
        }
    }

    voicePath_.process(params.voicePath, (*chunk.curves)[kVoicePath], voiceLaneLp_.data(), voiceLaneRp_.data(), voiceFed,
                       bufferL_.data(), bufferR_.data(), n, static_cast<float>(pitch_),
                       modulated && chunk.mod->paths[kVoicePath] ? &pathOv_[kVoicePath] : nullptr,
                       busLp_.data(), busRp_.data());

    for (int i = 0; i < n; ++i) {
        const auto is = static_cast<size_t>(i);
        left[i] += bufferL_[is];
        right[i] += bufferR_[is];
    }
    for (int b = 0; b < kNumBuses; ++b) {
        if ((buses >> b & 1u) == 0)
            continue;
        const auto bs = static_cast<size_t>(b);
        float* dl = busL != nullptr ? busL[b] : left;
        float* dr = busR != nullptr ? busR[b] : right;
        for (int i = 0; i < n; ++i) {
            dl[i] += busL_[bs][static_cast<size_t>(i)];
            dr[i] += busR_[bs][static_cast<size_t>(i)];
        }
    }
    if (glideSamples_ > 0) {
        const int g = std::min(n, glideSamples_);
        pitch_ += glideStep_ * g;
        glideSamples_ -= g;
        if (glideSamples_ <= 0)
            pitch_ = note_;
    }
    if (!isActive())
        note_ = -1;
}

// ---------------------------------------------------------------------------------------------
// Synth

Synth::Synth() : voices_(kMaxVoices) {
    for (int w = 0; w < static_cast<int>(Waveform::Count); ++w)
        builtinWavetable(static_cast<Waveform>(w)); // build the built-in tables now, not on the audio thread
    warmAnalogTables();
    scratchL_.resize(kMaxChunk);
    scratchR_.resize(kMaxChunk);
    for (size_t b = 0; b < static_cast<size_t>(kNumBuses); ++b) {
        busScratchL_[b].resize(kMaxChunk);
        busScratchR_[b].resize(kMaxChunk);
        busScratchLp_[b] = busScratchL_[b].data();
        busScratchRp_[b] = busScratchR_[b].data();
    }
    updateCurveTables();
}

void Synth::snapSmoothing() noexcept {
    for (size_t o = 0; o < slotSmooth_.size(); ++o) {
        for (size_t s = 0; s < slotSmooth_[o].size(); ++s) {
            const auto& slot = params_.osc[o].slots[s];
            auto& sm = slotSmooth_[o][s];
            sm.table = slot.table;
            sm.level = slot.table != nullptr ? slot.level : 0.0f;
            sm.index = slot.index;
            sm.phase = slot.phase;
            sm.pan = slot.pan;
            sm.width = slot.pulseWidth;
            sm.warp = slot.warp.amount;
        }
    }
}

void Synth::prepare(double sampleRate, int maxBlockSize) {
    sampleRate_ = sampleRate;
    const int chunk = std::clamp(maxBlockSize, 1, kMaxChunk);
    scratchL_.assign(static_cast<size_t>(chunk), 0.0f);
    scratchR_.assign(static_cast<size_t>(chunk), 0.0f);
    for (size_t b = 0; b < static_cast<size_t>(kNumBuses); ++b) {
        busScratchL_[b].assign(static_cast<size_t>(chunk), 0.0f);
        busScratchR_[b].assign(static_cast<size_t>(chunk), 0.0f);
        busScratchLp_[b] = busScratchL_[b].data();
        busScratchRp_[b] = busScratchR_[b].data();
    }
    gainSmoothCoef_ = static_cast<float>(std::exp(-1.0 / (0.02 * sampleRate))); // ~20 ms
    slotSmoothCoef_ = static_cast<float>(std::exp(-1.0 / (0.01 * sampleRate))); // ~10 ms
    currentGain_ = params_.gain;
    snapSmoothing();

    std::uint32_t voiceIndex = 0;
    for (auto& v : voices_) {
        v.prepare(sampleRate, chunk);
        v.setNoiseSeed(voiceIndex++); // each voice its own noise (and LFO randoms)
        v.setEnvelope(params_.env1);
    }
    freePhase_.fill(0.0);
    modSeqFreePhase_.fill(0.0);
    envSeqFreePos_.fill(0.0);
    for (size_t l = 0; l < globalLfo_.size(); ++l)
        globalLfo_[l].prepare(sampleRate, 0x9e3779b9u + static_cast<std::uint32_t>(l) * 7919u);
    globalLfoParams_ = params_.lfo;
    globalLfoRateMul_.fill(1.0f);
    globalSum_.fill(0.0f);
    // A frame per control block: a block's own chunks, plus one more per MIDI event splitting it (up to 128)
    maxFrames_ = std::max(1, maxBlockSize) / kControlBlock + 2 + 128;
    frameSums_.assign(static_cast<size_t>(maxFrames_) * kMaxModRoutes, 0.0f);
    frameStart_.assign(static_cast<size_t>(maxFrames_), 0);
    frames_ = 0;
    reset();
}

float Synth::globalOffsetAt(int target, int sample) const noexcept {
    if (target < 0 || target >= kMaxModRoutes)
        return 0.0f;
    if (frames_ == 0)
        return globalSum_[static_cast<size_t>(target)];
    // The last frame starting at or before the sample
    const auto end = frameStart_.begin() + frames_;
    auto it = std::upper_bound(frameStart_.begin(), end, sample);
    const auto f = static_cast<size_t>(std::max<std::ptrdiff_t>(0, (it - frameStart_.begin()) - 1));
    return frameSums_[f * kMaxModRoutes + static_cast<size_t>(target)];
}

float Synth::globalModOffset(int route) const noexcept {
    if (!routeIsGlobal(route))
        return 0.0f;
    const auto& r = plan_.globalRoutes[static_cast<size_t>(plan_.globalRouteOfInput[static_cast<size_t>(route)])];
    return globalSum_[static_cast<size_t>(r.target)];
}

void Synth::triggerGlobalLfos(bool keyWasDown) noexcept {
    // Legato (Mono / Legato with a key already down) carries on, as those voices do
    const bool legato = keyWasDown && params_.voiceMode != VoiceMode::Poly;
    for (size_t l = 0; l < globalLfo_.size(); ++l) {
        const auto& ls = params_.lfo[l];
        if (!ls.global)
            continue;
        if (ls.trigger == LfoTrigger::Free) {
            if (!keyWasDown)
                globalLfo_[l].restartDelay();
        } else if (!legato) {
            globalLfo_[l].trigger(0.0);
        }
    }
}

void Synth::modulateGlobal(int n, int startSample, VoiceChunk& chunk) noexcept {
    const auto& p = params_;
    std::array<float, static_cast<size_t>(ModSource::Count)> src{};
    for (size_t l = 0; l < globalLfo_.size(); ++l) {
        if (!p.lfo[l].global) {
            chunk.globalLfo[l] = 0.0f;
            continue;
        }
        auto ls = globalLfoParams_[l];
        if (ls.trigger == LfoTrigger::Free)
            globalLfo_[l].setPhase(chunk.freePhase[l]);
        const double rate = lfoRateHz(ls, p.bpm) * static_cast<double>(globalLfoRateMul_[l]);
        chunk.globalLfo[l] = globalLfo_[l].process(ls, rate, n);
        src[static_cast<size_t>(lfoModSource(static_cast<int>(l)))] = chunk.globalLfo[l];
    }
    globalLfoParams_ = p.lfo;
    globalLfoRateMul_.fill(1.0f);

    const auto& plan = plan_;
    if (plan.numGlobalRoutes == 0) {
        globalSum_.fill(0.0f);
    } else {
        for (size_t q = 0; q < p.modSeq.size(); ++q)
            if (p.modSeq[q].trigger == ModSeqTrigger::Free)
                src[static_cast<size_t>(modSeqSource(static_cast<int>(q)))] = modSeqValueAt(p.modSeq[q], chunk.modSeqFreePhase[q]);
        for (size_t q = 0; q < p.envSeq.size(); ++q)
            if (p.envSeq[q].trigger == ModSeqTrigger::Free)
                src[static_cast<size_t>(envSeqModSource(static_cast<int>(q)))] =
                    envSeqValueAt(p.envSeq[q], envSeqWrap(p.envSeq[q], chunk.envSeqFreePos[q]));
        for (int q = 0; q < kNumArpSeqs; ++q)
            src[static_cast<size_t>(arpSeqModSource(q))] =
                static_cast<float>(chunk.arpSeq[static_cast<size_t>(q)].semitones) / static_cast<float>(kArpSeqRange);
        src[static_cast<size_t>(ModSource::ModWheel)] = chunk.modWheel;
        src[static_cast<size_t>(ModSource::Aftertouch)] = chunk.aftertouch;
        for (int m = 0; m < kNumMacros; ++m)
            src[static_cast<size_t>(macroModSource(m))] = std::clamp(p.macros[static_cast<size_t>(m)], 0.0f, 1.0f);

        std::fill_n(globalSum_.begin(), plan.numGlobalTargets, 0.0f);
        for (int r = 0; r < plan.numGlobalRoutes; ++r) {
            const auto& route = plan.globalRoutes[static_cast<size_t>(r)];
            globalSum_[static_cast<size_t>(route.target)] +=
                routeSourceValue(src[static_cast<size_t>(route.source)], route.source, route.bipolar, p) * route.amount;
        }
        // A global LFO's rate / amount: read by the next block (as the voices' own LFOs)
        for (int t = 0; t < plan.numGlobalTargets; ++t) {
            const auto& target = plan.globalTargets[static_cast<size_t>(t)];
            const float offset = globalSum_[static_cast<size_t>(t)];
            const ModScale scale = modScale(target.param);
            if (target.param == ModParam::LfoRate)
                globalLfoRateMul_[target.a] = std::exp(offset * std::log(scale.max / scale.min));
            else if (target.param == ModParam::LfoAmount)
                globalLfoParams_[target.a].amount = scale.fromNorm(scale.toNorm(globalLfoParams_[target.a].amount) + offset);
        }
    }

    // This block's frame (when full, the last frame takes the newest values)
    if (maxFrames_ > 0) {
        const int f = std::min(frames_, maxFrames_ - 1);
        frameStart_[static_cast<size_t>(f)] = f == frames_ ? startSample : frameStart_[static_cast<size_t>(f)];
        std::copy_n(globalSum_.begin(), kMaxModRoutes, frameSums_.begin() + static_cast<std::ptrdiff_t>(f) * kMaxModRoutes);
        frames_ = f + 1;
    }
}

void Synth::reset() noexcept {
    for (auto& v : voices_)
        v.kill();
    heldCount_ = 0;
    monoVoice_ = nullptr;
    pressed_.fill(false);
    pressedCount_ = 0;
    latchCount_ = 0;
    arpVoice_ = nullptr;
}

void Synth::updateCurveTables() noexcept {
    for (int path = 0; path < kNumPaths; ++path) {
        const auto& pp = params_.voicePath;
        for (int k = 0; k < kInsertsPerPath; ++k) {
                const auto idx = static_cast<size_t>(k);
                const auto& curve = pp.inserts[idx].curve;
                auto& built = builtCurves_[static_cast<size_t>(path)][idx];
                if (curvesBuilt_ && built == curve)
                    continue;
                built = curve;
                buildCurveTable(curve, (*curveTables_)[static_cast<size_t>(path)][idx]);
            }
    }
    curvesBuilt_ = true;
}

void Synth::setParameters(const SynthParameters& p) noexcept {
    params_ = p;
    updateCurveTables();
    buildModPlan();
}

void Synth::buildModPlan() noexcept {
    auto& plan = plan_;
    plan = ModPlan{};
    plan.routeOfInput.fill(-1);
    plan.globalRouteOfInput.fill(-1);
    const int count = std::clamp(params_.mod.count, 0, kMaxModRoutes);
    for (int i = 0; i < count; ++i) {
        const auto& in = params_.mod.routes[static_cast<size_t>(i)];
        const auto& t = in.target;
        if (in.source <= ModSource::None || in.source >= ModSource::Count || !t.valid())
            continue;
        // the address must exist (the host checks its own global ones)
        const bool ok = isOscParam(t.param) ? t.a < kNumOscillators
                        : isSlotParam(t.param) ? t.a < kNumOscillators && t.b < kNumGeneratorSlots
                        : isInsertParam(t.param) ? t.a < kNumPaths && t.b < kInsertsPerPath
                        : isLaneParam(t.param) ? t.a < kNumPaths && t.b < kNumLanes
                        : isEnvParam(t.param) ? t.a < kNumEnvelopes
                        : isLfoParam(t.param) ? t.a < kNumLfos
                                              : isGlobalParam(t.param);
        if (!ok || !modRouteWorks(in.source, t, params_))
            continue;
        if (isGlobalParam(t.param) || (isLfoParam(t.param) && params_.lfo[t.a].global)) {
            int target = 0;
            while (target < plan.numGlobalTargets && !(plan.globalTargets[static_cast<size_t>(target)] == t))
                ++target;
            if (target == plan.numGlobalTargets)
                plan.globalTargets[static_cast<size_t>(plan.numGlobalTargets++)] = t;
            plan.globalRouteOfInput[static_cast<size_t>(i)] = plan.numGlobalRoutes;
            plan.globalRoutes[static_cast<size_t>(plan.numGlobalRoutes++)] = {in.source, std::clamp(in.amount, -1.0f, 1.0f), in.bipolar, target};
            continue;
        }
        int target = 0;
        while (target < plan.numTargets && !(plan.targets[static_cast<size_t>(target)] == t))
            ++target;
        if (target == plan.numTargets)
            plan.targets[static_cast<size_t>(plan.numTargets++)] = t;
        plan.routeOfInput[static_cast<size_t>(i)] = plan.numRoutes;
        plan.routes[static_cast<size_t>(plan.numRoutes++)] = {in.source, std::clamp(in.amount, -1.0f, 1.0f), in.bipolar, target};

        if (isSlotParam(t.param)) {
            plan.oscSlots[t.a] = true;
            if (t.param == ModParam::SlotLevel)
                plan.slotLevels[t.a] = static_cast<std::uint8_t>(plan.slotLevels[t.a] | (1 << t.b));
        } else if (isPathParam(t.param)) {
            plan.paths[t.a] = true;
        } else if (t.param == ModParam::EnvGate) {
            plan.gatedEnvs |= 1u << t.a;
        }
    }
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

void Synth::removeHeld(int note) noexcept {
    int out = 0;
    for (int i = 0; i < heldCount_; ++i)
        if (held_[static_cast<size_t>(i)].note != note)
            held_[static_cast<size_t>(out++)] = held_[static_cast<size_t>(i)];
    heldCount_ = out;
}

void Synth::latchNote(int note) noexcept {
    if (pressedCount_ == 0) {
        latchCount_ = 0;      // nothing held: a new chord,
        arpVoice_ = nullptr;  // started afresh by its own voice (not taken over from the one ringing out)
    } else {
        int out = 0; // keys already up leave the chord
        for (int k = 0; k < latchCount_; ++k)
            if (pressed_[static_cast<size_t>(latch_[static_cast<size_t>(k)])])
                latch_[static_cast<size_t>(out++)] = latch_[static_cast<size_t>(k)];
        latchCount_ = out;
    }
    for (int k = 0; k < latchCount_; ++k)
        if (latch_[static_cast<size_t>(k)] == note)
            return;
    if (latchCount_ < kMaxArpNotes) {
        latch_[static_cast<size_t>(latchCount_++)] = note;
        std::sort(latch_.begin(), latch_.begin() + latchCount_);
    }
}

void Synth::updateArpVoice(VoiceChunk& chunk) noexcept {
    chunk.chordCount = latchCount_;
    std::copy_n(latch_.begin(), latchCount_, chunk.chord.begin());
    // The oldest voice whose key is held and in the chord; none held: the last one rings out
    Voice* owner = nullptr;
    for (auto& v : voices_) {
        if (!v.isActive() || v.isReleased() || v.note() < 0)
            continue;
        bool inChord = false;
        for (int k = 0; k < latchCount_; ++k)
            inChord = inChord || latch_[static_cast<size_t>(k)] == v.note();
        if (inChord && (owner == nullptr || v.age() < owner->age()))
            owner = &v;
    }
    if (owner == nullptr)
        owner = arpVoice_ != nullptr && arpVoice_->isActive() ? arpVoice_ : nullptr;
    else if (arpVoice_ != nullptr && arpVoice_ != owner && arpVoice_->isActive())
        owner->adoptArp(*arpVoice_); // its key went up: the arps carry on in a held voice
    arpVoice_ = owner;
    chunk.chordVoice = owner;
}

void Synth::noteOn(int note, float velocity) noexcept {
    note = std::clamp(note, 0, 127);
    triggerGlobalLfos(pressedCount_ > 0);
    latchNote(note);
    if (!pressed_[static_cast<size_t>(note)]) {
        pressed_[static_cast<size_t>(note)] = true;
        ++pressedCount_;
    }
    if (params_.voiceMode != VoiceMode::Mono) {
        heldCount_ = 0;
        monoVoice_ = nullptr;
        // Legato: join the most recently started voice whose key is still down
        const Voice* held = nullptr;
        if (params_.voiceMode == VoiceMode::Legato)
            for (const auto& v : voices_)
                if (v.isActive() && !v.isReleased() && (held == nullptr || v.age() > held->age()))
                    held = &v;
        Voice* v = findVoiceForNote(note);
        const bool retrigger = v->isActive() && v->note() == note && !v->isReleased();
        Voice::StartOptions o;
        o.glideFrom = (params_.glideAlways || held != nullptr) ? lastNote_ : -1.0f;
        o.join = held != v ? held : nullptr;
        v->start(note, velocity, ++noteCounter_, !retrigger, params_, o);
        lastNote_ = static_cast<float>(note);
        return;
    }

    const bool overlap = heldCount_ > 0;
    removeHeld(note);
    held_[static_cast<size_t>(heldCount_++)] = {note, velocity};

    Voice* v = monoVoice_ != nullptr && monoVoice_->isActive() ? monoVoice_ : nullptr;
    Voice::StartOptions o;
    if (v != nullptr) {
        // Sounding voice: glide on overlap (or always). Overlapping notes only change the pitch; a note after
        // the previous was released retriggers the envelopes (from their current level).
        o.retrigger = !overlap;
        o.glideFrom = (overlap || params_.glideAlways) ? v->pitchNote() : -1.0f;
        v->start(note, velocity, ++noteCounter_, false, params_, o);
    } else {
        v = findVoiceForNote(note);
        o.glideFrom = params_.glideAlways ? lastNote_ : -1.0f;
        v->start(note, velocity, ++noteCounter_, true, params_, o);
    }
    monoVoice_ = v;
    lastNote_ = static_cast<float>(note);
}

void Synth::noteOff(int note) noexcept {
    if (note >= 0 && note < 128 && pressed_[static_cast<size_t>(note)]) {
        pressed_[static_cast<size_t>(note)] = false; // (the arp chord keeps it: see latchNote)
        --pressedCount_;
    }
    if (params_.voiceMode != VoiceMode::Mono || monoVoice_ == nullptr) {
        for (auto& v : voices_)
            if (v.isActive() && !v.isReleased() && v.note() == note)
                v.release();
        return;
    }
    const int before = heldCount_;
    const bool wasTop = heldCount_ > 0 && held_[static_cast<size_t>(heldCount_ - 1)].note == note;
    removeHeld(note);
    if (heldCount_ == before)
        return; // not a note the mono voice is holding
    if (heldCount_ == 0) {
        if (monoVoice_->isActive() && !monoVoice_->isReleased())
            monoVoice_->release();
    } else if (wasTop && monoVoice_->isActive()) {
        // Back to the previously held note, gliding to it
        const auto back = held_[static_cast<size_t>(heldCount_ - 1)];
        Voice::StartOptions o;
        o.retrigger = false;
        o.glideFrom = monoVoice_->pitchNote();
        monoVoice_->start(back.note, back.velocity, ++noteCounter_, false, params_, o);
        lastNote_ = static_cast<float>(back.note);
    }
}

void Synth::allNotesOff() noexcept {
    heldCount_ = 0;
    pressed_.fill(false);
    pressedCount_ = 0;
    for (auto& v : voices_)
        if (v.isActive())
            v.release();
}

void Synth::render(float* const* channels, int numChannels, int startSample, int numSamples, float* const* buses) noexcept {
    while (numSamples > 0) {
        const int n = std::min(numSamples, static_cast<int>(scratchL_.size()));
        std::fill_n(scratchL_.begin(), n, 0.0f);
        std::fill_n(scratchR_.begin(), n, 0.0f);
        if (buses != nullptr)
            for (size_t b = 0; b < static_cast<size_t>(kNumBuses); ++b) {
                std::fill_n(busScratchL_[b].begin(), n, 0.0f);
                std::fill_n(busScratchR_[b].begin(), n, 0.0f);
            }

        // Slot level / pan / index / phase / width / warp exponential smoothing
        // evaluated per chunk, applied as a linear ramp.
        VoiceChunk chunk;
        chunk.params = &params_;
        chunk.curves = curveTables_.get();
        chunk.mod = &plan_;
        chunk.modWheel = modWheel_;
        chunk.aftertouch = aftertouch_;
        chunk.arpSeq = arpSeq_;
        updateArpVoice(chunk);

        // Free-running LFOs share one clock; synced ones follow the host beat while it plays
        for (size_t l = 0; l < freePhase_.size(); ++l) {
            const auto& ls = params_.lfo[l];
            if (ls.sync && playing_) {
                const double cycles = ppq_ / lfoBeatsPerCycle(ls.division);
                freePhase_[l] = cycles - std::floor(cycles);
            }
            chunk.freePhase[l] = freePhase_[l];
            freePhase_[l] += lfoRateHz(ls, params_.bpm) * static_cast<double>(n) / sampleRate_;
            freePhase_[l] -= std::floor(freePhase_[l]);
        }
        for (size_t q = 0; q < modSeqFreePhase_.size(); ++q) {
            const auto& ss = params_.modSeq[q];
            if (ss.sync && playing_) {
                const double patterns = ppq_ / modSeqBeatsPerPattern(ss);
                modSeqFreePhase_[q] = patterns - std::floor(patterns);
            }
            chunk.modSeqFreePhase[q] = modSeqFreePhase_[q];
            modSeqFreePhase_[q] += modSeqStepsPerSecond(ss, params_.bpm) / modSeqLength(ss) * static_cast<double>(n) / sampleRate_;
            modSeqFreePhase_[q] -= std::floor(modSeqFreePhase_[q]);
        }
        for (size_t q = 0; q < envSeqFreePos_.size(); ++q) {
            const auto& es = params_.envSeq[q];
            const double len = envSeqLength(es.shape);
            if (es.sync && playing_)
                envSeqFreePos_[q] = ppq_ / lfoBeatsPerCycle(es.division);
            envSeqFreePos_[q] -= len * std::floor(envSeqFreePos_[q] / len);
            chunk.envSeqFreePos[q] = envSeqFreePos_[q];
            envSeqFreePos_[q] += envSeqUnitsPerSecond(es, params_.bpm) * static_cast<double>(n) / sampleRate_;
        }
        modulateGlobal(n, startSample, chunk); // global LFOs and routes (the voices read the LFOs)
        if (playing_)
            ppq_ += static_cast<double>(n) / sampleRate_ * params_.bpm / 60.0;
        const float k = std::pow(slotSmoothCoef_, static_cast<float>(n));
        for (size_t o = 0; o < ramps_.size(); ++o) {
            const auto& op = params_.osc[o];
            auto& ramps = ramps_[o];
            bool sounding = false;
            for (size_t s = 0; s < ramps.size(); ++s) {
                const auto& slot = op.slots[s];
                auto& sm = slotSmooth_[o][s];
                if (slot.table != sm.table) {
                    sm.table = slot.table;
                    sm.index = slot.index; // new source: don't sweep the index across it
                }
                const float targetLevel = slot.table != nullptr ? slot.level : 0.0f;
                auto& r = ramps[s];
                r.table = slot.table;
                r.analog = slot.table != nullptr ? slot.analog : nullptr;
                r.muted = slot.muted;
                r.levelStart = sm.level;
                r.levelEnd = sm.level = targetLevel + (sm.level - targetLevel) * k;
                if (r.levelEnd < 1.0e-6f && targetLevel <= 0.0f)
                    r.levelEnd = sm.level = 0.0f; // settle, so a switched-off slot stops costing anything
                r.indexStart = sm.index;
                r.indexEnd = sm.index = slot.index + (sm.index - slot.index) * k;
                r.panStart = sm.pan;
                r.panEnd = sm.pan = slot.pan + (sm.pan - slot.pan) * k;
                r.phaseStart = sm.phase;
                r.phaseEnd = sm.phase = slot.phase + (sm.phase - slot.phase) * k;
                if ((slot.pulseWidth > 0.0f) != (sm.width > 0.0f))
                    sm.width = slot.pulseWidth; // pulse switched on/off: no sweep from/to 0
                r.widthStart = sm.width;
                r.widthEnd = sm.width = slot.pulseWidth + (sm.width - slot.pulseWidth) * k;
                r.warpMode = slot.warp.mode;
                r.warpSecond = slot.warp.second;
                r.warpSrc = slot.warp.src;
                r.oversample = slot.oversample;
                for (size_t w = 0; w < slot.warp.amount.size(); ++w) {
                    r.warpStart[w] = sm.warp[w];
                    r.warpEnd[w] = sm.warp[w] = slot.warp.amount[w] + (sm.warp[w] - slot.warp.amount[w]) * k;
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
                r.fm = slot.fm ? &slot.fmSettings : nullptr;
                r.vco64 = slot.vco64 ? &slot.vco64Settings : nullptr;
                r.vcoRingSemis = slot.vco64Settings.ringSemis;
                r.vcoRingHz = slot.vco64Settings.ringHz;
                r.physical = slot.physical ? &slot.physicalSettings : nullptr;
                r.phys = slot.physicalSettings.macros();
                r.pd = slot.pd ? &slot.pdSettings : nullptr;
                r.pdWarp = slot.pdWarp;
                r.multisample = slot.multisample;
                r.playheads = slot.playheads;
                r.spectral = slot.spectral;
                r.spectralSettings = slot.spectral != nullptr ? slot.spectralSettings : nullptr;
                r.waveChain = slot.waveChain;
                r.waveChainSettings = slot.waveChain != nullptr ? slot.waveChainSettings : nullptr;
                r.granular = slot.granular;
                r.granularSettings = slot.granular != nullptr ? slot.granularSettings : nullptr;
                r.fmAmount = slot.fmSettings.amount;
                r.fmFeedback = slot.fmSettings.feedback;
                for (size_t op_i = 0; op_i < r.fmLevel.size(); ++op_i)
                    r.fmLevel[op_i] = slot.fmSettings.ops[op_i].level;
                r.lanes = slot.lanes;
                r.laneGain = slot.laneGain;
                // a slot whose level is modulated may sound from a level of 0
                const bool levelModulated = !slot.muted && (plan_.slotLevels[o] >> s & 1) != 0 && r.table != nullptr && !r.table->frames.empty();
                sounding = sounding || slotSounds(r) || levelModulated;
            }
            chunk.slots[o] = &ramps;
            chunk.oscActive[o] = !op.muted && sounding;
        }

        for (auto& v : voices_)
            if (v.isActive())
                v.render(scratchL_.data(), scratchR_.data(), n, chunk, buses != nullptr ? busScratchLp_.data() : nullptr,
                         buses != nullptr ? busScratchRp_.data() : nullptr);

        const float target = params_.gain;
        for (int i = 0; i < n; ++i) {
            currentGain_ = target + (currentGain_ - target) * gainSmoothCoef_;
            const auto is = static_cast<size_t>(i);
            if (buses != nullptr)
                for (size_t b = 0; b < static_cast<size_t>(kNumBuses); ++b) {
                    buses[2 * b][startSample + i] = busScratchL_[b][is] * currentGain_;
                    buses[2 * b + 1][startSample + i] = busScratchR_[b][is] * currentGain_;
                }
            const float l = scratchL_[is] * currentGain_;
            const float r = scratchR_[is] * currentGain_;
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
