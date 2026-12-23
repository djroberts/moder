#pragma once

#include "moder/Modulation.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace moder {

// ---------------------------------------------------------------------------------------------
// Arp sequencer: never plays notes itself. Keys play their voices as usual; an arp sequencer drives the
// envelopes it is routed to (Env Gate) and the oscillators those envelopes shape:
//  - each step opens / retriggers the gated envelopes for its gate length (a rest keeps them closed), and
//    transposes those oscillators by the step's semitones (the other oscillators keep playing the key);
//  - with an arp mode, each step also picks one of the held keys (up, down, up/down, as played, random, over
//    1..4 octaves): only that key's voice opens, shifted by its octave. The step semitones still apply, so
//    the pattern and the arpeggio combine.
// The timing (length, free rate or a tempo division per step, swing, free-running or retriggered) works as
// the mod sequencer's.

constexpr int kNumArpSeqs = 3;
constexpr int kArpSeqMaxSteps = kModSeqMaxSteps;
constexpr int kArpSeqRange = 24;    // semitones either side of the key
constexpr int kArpSeqRest = -128;   // a step that plays nothing
constexpr int kArpSeqMaxOctaves = 4;

constexpr int kArpSeqMaxRepeats = 4;

// Up/Down and Down/Up turn without repeating the ends; Up & Down plays them twice. Converge: outside in
// (low, high, 2nd low, ...); Diverge: inside out. As Played: in the order the keys went down.
enum class ArpMode { Off = 0, Up, Down, UpDown, DownUp, UpAndDown, Converge, Diverge, AsPlayed, Random };

struct ArpSeqSettings {
    std::array<int, kArpSeqMaxSteps> steps{}; // semitones from the key (-kArpSeqRange..kArpSeqRange) or kArpSeqRest
    ArpMode mode = ArpMode::Off;
    int octaves = 1;        // arp range, 1..kArpSeqMaxOctaves
    int repeats = 1;        // arp: steps each note plays before the next, 1..kArpSeqMaxRepeats
    float chance = 1.0f;    // 0..1 a step plays (else it rests; a rested step does not move the arp)
    ModSeqSettings timing;  // length, rateHz, sync, division, trigger, swing (its steps / glide / amount are unused)
    float gate = 0.5f;      // 0..1 of a step the gate is open (1 = until the next step)
};

inline bool arpSeqIsRest(int v) noexcept { return v < -kArpSeqRange || v > kArpSeqRange; }

// What an arp sequencer tells the voices.
struct ArpSeqOutput {
    bool open = false;        // a step (not a rest) within its gate length, a key held
    std::uint32_t count = 0;  // steps started so far: a change = a new step (retriggers)
    int semitones = 0;        // the current step's transposition (a rest keeps the previous step's)
    int note = -1;            // arp: the key whose voice plays this step; -1 = every voice
    int octaveShift = 0;      // arp: semitones added to that voice (its octave in the arp range)
};

class ArpSeqPlayer {
public:
    void prepare(double sampleRate) noexcept {
        fs_ = sampleRate > 0.0 ? sampleRate : 48000.0;
        reset();
    }
    void reset() noexcept {
        heldCount_ = 0;
        restart_ = false;
        lockPending_ = false;
        for (auto& s : state_)
            s = {};
    }

    // Host transport at the next process call's first sample: synced free-running sequencers lock to the beat.
    void setTransport(bool playing, double ppq) noexcept {
        lockPending_ = playing;
        ppq_ = ppq;
    }

    void keyDown(int note) noexcept {
        removeHeld(note);
        if (heldCount_ == 0)
            restart_ = true;
        if (heldCount_ < static_cast<int>(held_.size()))
            held_[static_cast<size_t>(heldCount_++)] = note;
    }
    void keyUp(int note) noexcept { removeHeld(note); }
    void allKeysUp() noexcept { heldCount_ = 0; }
    bool anyKeyHeld() const noexcept { return heldCount_ > 0; }

    // The step a sequencer is playing, -1 when silent (for displays).
    int playingStep(int seq) const noexcept { return state_[static_cast<size_t>(seq)].shownStep; }
    // A sequencer's output as a modulation source: its current step, -1..1 = -kArpSeqRange..+kArpSeqRange
    // semitones (a rest keeps the previous step's value; it holds after the last key is released).
    float value(int seq) const noexcept {
        return static_cast<float>(state_[static_cast<size_t>(seq)].out.semitones) / static_cast<float>(kArpSeqRange);
    }
    // Gate, transposition and arp note for the voices.
    const ArpSeqOutput& output(int seq) const noexcept { return state_[static_cast<size_t>(seq)].out; }

    // Advances n samples. emit(offset) marks a change of the outputs (offsets 0..n-1, in order), so the
    // caller can split its rendering there and the voices follow the steps in time.
    template <class Emit>
    void process(const std::array<ArpSeqSettings, kNumArpSeqs>& settings, double bpm, int n, Emit&& emit) {
        if (lockPending_) {
            lockPending_ = false;
            for (size_t q = 0; q < state_.size(); ++q) {
                const auto& t = settings[q].timing;
                if (t.sync && t.trigger == ModSeqTrigger::Free) {
                    const double patterns = ppq_ / modSeqBeatsPerPattern(t);
                    state_[q].phase = patterns - std::floor(patterns);
                }
            }
        }
        if (restart_) {
            restart_ = false;
            for (size_t q = 0; q < state_.size(); ++q) {
                if (settings[q].timing.trigger == ModSeqTrigger::Retrigger)
                    state_[q].phase = 0.0;
                state_[q].step = -1; // the step under the clock plays at once
                state_[q].arpPos = 0;
            }
        }

        // The sequencers run while a key is held. Samples outer, sequencers inner, so the events come out in
        // time order.
        const bool keys = heldCount_ > 0;
        std::array<double, kNumArpSeqs> inc{};
        for (size_t q = 0; q < state_.size(); ++q) {
            auto& st = state_[q];
            inc[q] = modSeqStepsPerSecond(settings[q].timing, bpm) / modSeqLength(settings[q].timing) / fs_;
            if (!keys) {
                st.step = -1;
                st.shownStep = -1;
                if (st.out.open || st.out.note >= 0) {
                    st.out.open = false;
                    st.out.note = -1; // keeps semitones / octaveShift: releasing voices hold their pitch
                    emit(0);
                }
                advance(st, inc[q] * n);
            }
        }
        if (!keys)
            return;

        for (int i = 0; i < n; ++i)
            for (size_t q = 0; q < state_.size(); ++q) {
                auto& st = state_[q];
                const auto& ss = settings[q];
                const double gate = std::clamp(static_cast<double>(ss.gate), 0.0, 1.0);
                double into = 0.0;
                const int step = modSeqStepAt(ss.timing, st.phase, &into);
                if (step != st.step) {
                    st.step = step;
                    st.shownStep = step;
                    const int v = ss.steps[static_cast<size_t>(step)];
                    bool rest = arpSeqIsRest(v);
                    if (!rest && ss.chance < 1.0f) {
                        rng_ = rng_ * 1664525u + 1013904223u;
                        rest = static_cast<float>(rng_ >> 8) / 16777216.0f >= std::max(ss.chance, 0.0f);
                    }
                    ++st.out.count;
                    st.out.open = !rest && gate > 0.0;
                    if (!rest) {
                        st.out.semitones = v;
                        if (ss.mode == ArpMode::Off) {
                            st.out.note = -1;
                            st.out.octaveShift = 0;
                        } else {
                            pickArpNote(ss, st);
                        }
                    }
                    emit(i);
                } else if (st.out.open && gate < 1.0 && into >= gate) {
                    st.out.open = false;
                    emit(i);
                }
                if (advance(st, inc[q]))
                    st.step = -1; // a new pass: the first step plays again (even with a length of 1)
            }
    }

private:
    struct State {
        double phase = 0.0;  // pattern phase 0..1
        int step = -1;       // the step that last started (-1: the next sample starts one)
        int shownStep = -1;
        std::uint32_t arpPos = 0; // arp: notes played since the restart
        std::uint32_t randomIdx = 0; // Random: the note being repeated
        ArpSeqOutput out;
    };

    static bool advance(State& st, double by) noexcept {
        st.phase += by;
        if (st.phase < 1.0)
            return false;
        st.phase -= std::floor(st.phase);
        return true;
    }

    // The arp's next note: the held keys (sorted low to high, or in the order pressed) repeated over the
    // octave range, walked in the mode's order.
    void pickArpNote(const ArpSeqSettings& ss, State& st) noexcept {
        std::array<int, 128> keys{};
        const int n = heldCount_;
        std::copy_n(held_.begin(), n, keys.begin());
        if (ss.mode != ArpMode::AsPlayed)
            std::sort(keys.begin(), keys.begin() + n);
        const int octaves = std::clamp(ss.octaves, 1, kArpSeqMaxOctaves);
        const auto m = static_cast<std::uint32_t>(n * octaves);
        const auto repeats = static_cast<std::uint32_t>(std::clamp(ss.repeats, 1, kArpSeqMaxRepeats));
        const std::uint32_t at = st.arpPos++;
        const std::uint32_t pos = at / repeats;
        const bool fresh = at % repeats == 0; // the first of a note's repeats
        const auto pingPong = [m](std::uint32_t p) { // 0, 1, .. m-1, m-2, .. 1
            const std::uint32_t period = m > 1 ? 2 * m - 2 : 1;
            const std::uint32_t k = p % period;
            return k < m ? k : period - k;
        };
        const auto converge = [m](std::uint32_t k) { return k % 2 == 0 ? k / 2 : m - 1 - k / 2; }; // k < m
        std::uint32_t idx = 0;
        switch (ss.mode) {
        case ArpMode::Down: idx = m - 1 - pos % m; break;
        case ArpMode::UpDown: idx = pingPong(pos); break;
        case ArpMode::DownUp: idx = m - 1 - pingPong(pos); break;
        case ArpMode::UpAndDown: {
            const std::uint32_t k = pos % (2 * m);
            idx = k < m ? k : 2 * m - 1 - k;
            break;
        }
        case ArpMode::Converge: idx = converge(pos % m); break;
        case ArpMode::Diverge: idx = converge(m - 1 - pos % m); break;
        case ArpMode::Random:
            if (fresh) {
                rng_ = rng_ * 1664525u + 1013904223u;
                st.randomIdx = (rng_ >> 8) % m;
            }
            idx = std::min(st.randomIdx, m - 1);
            break;
        case ArpMode::Off:
        case ArpMode::Up:
        case ArpMode::AsPlayed: idx = pos % m; break;
        }
        st.out.note = keys[idx % static_cast<std::uint32_t>(n)];
        st.out.octaveShift = 12 * static_cast<int>(idx / static_cast<std::uint32_t>(n));
    }

    void removeHeld(int note) noexcept {
        int w = 0;
        for (int r = 0; r < heldCount_; ++r)
            if (held_[static_cast<size_t>(r)] != note)
                held_[static_cast<size_t>(w++)] = held_[static_cast<size_t>(r)];
        heldCount_ = w;
    }

    double fs_ = 48000.0;
    std::array<int, 128> held_{}; // newest last
    int heldCount_ = 0;
    bool restart_ = false, lockPending_ = false;
    double ppq_ = 0.0;
    std::uint32_t rng_ = 0x2545F491u;
    std::array<State, kNumArpSeqs> state_{};
};

// Step value labels: "+7" / "-12" / "0", or the note it plays from a C3 key ("G3", "C2"); "-" for a rest.
inline const char* arpSeqNoteName(int semis) noexcept {
    static constexpr const char* kNames[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    return kNames[((semis % 12) + 12) % 12];
}
inline int arpSeqNoteOctave(int semis, int rootOctave = 3) noexcept {
    return rootOctave + static_cast<int>(std::floor(static_cast<double>(semis) / 12.0));
}

} // namespace moder
