#pragma once

#include <cmath>

namespace moder {

// Curve shaping (same as aptum's envCurve). t: progress through a stage 0..1. curve: -1..1, 0 = straight.
// Positive curves move fast at the start of a stage and slow down towards its end
// (snappy attack, analog-style decay / release); negative curves do the opposite.
inline float envCurve(float t, float curve) noexcept {
    constexpr float maxSteepness = 7.0f;
    const float k = curve * maxSteepness;
    if (std::abs(k) < 1.0e-3f)
        return t;
    return (1.0f - std::exp(-k * t)) / (1.0f - std::exp(-k));
}

// AHDSR: aptum's ADSR (time-based stages, a curve per timed stage, attack starts from the current
// level, release starts from the current level) plus a Hold stage at full level after the attack.
class AhdsrEnvelope {
public:
    enum class Stage { Idle, Attack, Hold, Decay, Sustain, Release };

    struct Parameters {
        float attack = 0.004f;     // seconds
        float hold = 0.0f;         // seconds
        float decay = 0.35f;       // seconds
        float sustain = 0.75f;     // 0..1
        float release = 0.28f;     // seconds
        float attackCurve = 0.0f;  // -1..1, 0 = straight (see envCurve)
        float decayCurve = 0.0f;
        float releaseCurve = 0.0f;
    };

    void prepare(double sampleRate) noexcept {
        sampleRate_ = sampleRate;
        recalculate();
    }

    void setParameters(const Parameters& p) noexcept { // cheap: fine to call every block
        params_ = p;
        recalculate();
    }

    void reset() noexcept {
        stage_ = Stage::Idle;
        level_ = 0.0f;
        t_ = 0.0f;
    }

    void noteOn() noexcept {
        attackFrom_ = level_;
        stage_ = Stage::Attack;
        t_ = 0.0f;
    }

    void noteOff() noexcept {
        if (stage_ == Stage::Idle)
            return;
        releaseFrom_ = level_;
        stage_ = Stage::Release;
        t_ = 0.0f;
    }

    float process() noexcept {
        switch (stage_) {
        case Stage::Attack:
            t_ += attackInc_;
            if (t_ >= 1.0f) {
                level_ = 1.0f;
                stage_ = Stage::Hold;
                t_ = 0.0f;
                break;
            }
            level_ = attackFrom_ + (1.0f - attackFrom_) * envCurve(t_, params_.attackCurve);
            break;

        case Stage::Hold:
            t_ += holdInc_;
            level_ = 1.0f;
            if (t_ >= 1.0f) {
                stage_ = Stage::Decay;
                t_ = 0.0f;
            }
            break;

        case Stage::Decay:
            t_ += decayInc_;
            if (t_ >= 1.0f) {
                level_ = params_.sustain;
                stage_ = Stage::Sustain;
                t_ = 0.0f;
                break;
            }
            level_ = 1.0f - (1.0f - params_.sustain) * envCurve(t_, params_.decayCurve);
            break;

        case Stage::Sustain:
            level_ = params_.sustain;
            break;

        case Stage::Release:
            t_ += releaseInc_;
            if (t_ >= 1.0f) {
                reset();
                break;
            }
            level_ = releaseFrom_ * (1.0f - envCurve(t_, params_.releaseCurve));
            break;

        case Stage::Idle:
            break;
        }
        return level_;
    }

    bool isActive() const noexcept { return stage_ != Stage::Idle; }
    Stage stage() const noexcept { return stage_; }
    float level() const noexcept { return level_; }
    float stageProgress() const noexcept { return t_; }

private:
    void recalculate() noexcept {
        auto inc = [this](float seconds) {
            return seconds * sampleRate_ > 1.0 ? static_cast<float>(1.0 / (seconds * sampleRate_)) : 1.0f;
        };
        attackInc_ = inc(params_.attack);
        holdInc_ = inc(params_.hold);
        decayInc_ = inc(params_.decay);
        releaseInc_ = inc(params_.release);
    }

    Parameters params_;
    double sampleRate_ = 44100.0;
    float attackInc_ = 1.0f, holdInc_ = 1.0f, decayInc_ = 1.0f, releaseInc_ = 1.0f;
    Stage stage_ = Stage::Idle;
    float level_ = 0.0f, t_ = 0.0f;
    float attackFrom_ = 0.0f, releaseFrom_ = 0.0f;
};

} // namespace moder
