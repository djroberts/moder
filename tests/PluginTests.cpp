// Headless test of the real plugin processor: source loading, MIDI -> audio, state round trip, editor.

#include "../plugin/src/Parameters.h"
#include "../plugin/src/PluginProcessor.h"
#include "../plugin/src/ui/SculptEditor.h"
#include "../plugin/src/ui/TabBar.h"

#include <juce_events/juce_events.h>

#include <cstdio>
#include <thread>

namespace {

int failures = 0;

#define CHECK(cond, ...)                                                                                     \
    do {                                                                                                     \
        if (!(cond)) {                                                                                       \
            ++failures;                                                                                      \
            std::printf("  FAIL %s:%d: %s  ", __FILE__, __LINE__, #cond);                                   \
            std::printf(__VA_ARGS__);                                                                        \
            std::printf("\n");                                                                               \
        }                                                                                                    \
    } while (0)

constexpr int kBlock = 256;

void setParam(ModerProcessor& p, const juce::String& id, float plainValue) {
    auto* param = p.state().getParameter(id);
    param->setValueNotifyingHost(param->convertTo0to1(plainValue));
}

// Runs `blocks` blocks with a note held; returns the output peak.
float play(ModerProcessor& p, int blocks, int note = 60) {
    juce::AudioBuffer<float> buffer(2, kBlock);
    float peak = 0.0f;
    for (int b = 0; b < blocks; ++b) {
        juce::MidiBuffer midi;
        if (b == 0)
            midi.addEvent(juce::MidiMessage::noteOn(1, note, 1.0f), 10);
        if (b == blocks - 1)
            midi.addEvent(juce::MidiMessage::noteOff(1, note), 0);
        p.processBlock(buffer, midi);
        peak = std::max(peak, buffer.getMagnitude(0, kBlock));
        for (int i = 0; i < kBlock; ++i)
            if (!std::isfinite(buffer.getSample(0, i)))
                return -1.0f;
    }
    // Let the release finish.
    for (int b = 0; b < 200; ++b) {
        juce::MidiBuffer none;
        p.processBlock(buffer, none);
    }
    return peak;
}

bool waitFor(ModerProcessor& p, int slot, ModerProcessor::SourceKind kind) {
    for (int i = 0; i < 400; ++i) { // up to ~4 s
        const auto st = p.slotStatus(slot, kind);
        if (!st.loading && (!st.name.empty() || !st.error.empty()))
            return st.error.empty();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        juce::AudioBuffer<float> buffer(2, kBlock); // keep blocks flowing so retired tables get freed
        juce::MidiBuffer none;
        p.processBlock(buffer, none);
    }
    return false;
}

} // namespace

int main() {
    juce::ScopedJuceInitialiser_GUI juce;

    const auto akwf = juce::File(MODER_TEST_PRESETS_DIR).getChildFile("wavetables/AKWF");

    ModerProcessor p;
    p.setRateAndBufferSizeDetails(48000.0, kBlock);
    p.prepareToPlay(48000.0, kBlock);

    std::puts("default patch (slot 1 basic saw) makes sound");
    float peak = play(p, 50);
    CHECK(peak > 0.05f, "peak %g", double(peak));

    std::puts("slot 1 off -> silence");
    setParam(p, params::slotId(1, 0, "type"), params::TypeOff);
    peak = play(p, 50);
    CHECK(peak == 0.0f, "peak %g", double(peak));

    std::puts("slot 3 waveform from AKWF");
    setParam(p, params::slotId(1, 2, "type"), params::TypeWaveform);
    p.setSlotSource(2, ModerProcessor::SourceKind::Waveform, akwf.getChildFile("AKWF_cello/AKWF_cello_0001.wav"));
    CHECK(waitFor(p, 2, ModerProcessor::SourceKind::Waveform), "%s", p.slotStatus(2, ModerProcessor::SourceKind::Waveform).error.c_str());
    peak = play(p, 50);
    CHECK(peak > 0.05f, "peak %g", double(peak));

    std::puts("slot 8 wavetable = AKWF folder, index sweeps frames");
    setParam(p, params::slotId(1, 2, "type"), params::TypeOff);
    setParam(p, params::slotId(1, 7, "type"), params::TypeWavetable);
    p.setSlotSource(7, ModerProcessor::SourceKind::Wavetable, akwf.getChildFile("AKWF_0001"));
    CHECK(waitFor(p, 7, ModerProcessor::SourceKind::Wavetable), "%s", p.slotStatus(7, ModerProcessor::SourceKind::Wavetable).error.c_str());
    CHECK(p.slotStatus(7, ModerProcessor::SourceKind::Wavetable).numFrames == 100, "frames %d",
          p.slotStatus(7, ModerProcessor::SourceKind::Wavetable).numFrames);
    for (float index : {0.0f, 0.5f, 1.0f}) {
        setParam(p, params::slotId(1, 7, "index"), index);
        peak = play(p, 30);
        CHECK(peak > 0.01f, "index %g peak %g", double(index), double(peak));
    }

    std::puts("single-cycle file picked as a wavetable -> its folder, Index at that file, Index changes the sound");
    {
        ModerProcessor w;
        w.setRateAndBufferSizeDetails(48000.0, kBlock);
        w.prepareToPlay(48000.0, kBlock);
        setParam(w, params::slotId(1, 0, "type"), params::TypeWavetable);
        w.setSlotSource(0, ModerProcessor::SourceKind::Wavetable, akwf.getChildFile("AKWF_0001/AKWF_0051.wav"));
        CHECK(w.slotSource(0, ModerProcessor::SourceKind::Wavetable) == akwf.getChildFile("AKWF_0001"), "source %s",
              w.slotSource(0, ModerProcessor::SourceKind::Wavetable).getFullPathName().toRawUTF8());
        CHECK(waitFor(w, 0, ModerProcessor::SourceKind::Wavetable), "load");
        CHECK(w.slotStatus(0, ModerProcessor::SourceKind::Wavetable).numFrames == 100, "frames %d",
              w.slotStatus(0, ModerProcessor::SourceKind::Wavetable).numFrames);
        const float index = w.state().getRawParameterValue(params::slotId(1, 0, "index"))->load();
        CHECK(std::abs(index - 50.0f / 99.0f) < 1e-3f, "index %g, expected frame 51 of 100", double(index));

        // Same note at two index settings must sound different.
        auto render = [&](float idx) {
            setParam(w, params::slotId(1, 0, "index"), idx);
            juce::AudioBuffer<float> buffer(1, kBlock);
            juce::MidiBuffer on;
            on.addEvent(juce::MidiMessage::noteOn(1, 48, 1.0f), 0);
            w.processBlock(buffer, on);
            for (int b = 0; b < 20; ++b) { // let the index smoothing settle
                juce::MidiBuffer none;
                w.processBlock(buffer, none);
            }
            std::vector<float> out(buffer.getReadPointer(0), buffer.getReadPointer(0) + kBlock);
            juce::MidiBuffer off;
            off.addEvent(juce::MidiMessage::allNotesOff(1), 0);
            w.processBlock(buffer, off);
            for (int b = 0; b < 200; ++b) {
                juce::MidiBuffer none;
                w.processBlock(buffer, none);
            }
            return out;
        };
        const auto a = render(0.0f), b = render(1.0f);
        float diff = 0.0f;
        for (size_t i = 0; i < a.size(); ++i)
            diff = std::max(diff, std::abs(a[i] - b[i]));
        CHECK(diff > 0.05f, "index 0 vs 1 max difference %g", double(diff));
    }

    std::puts("swapping sources while playing (lock-free handoff)");
    {
        juce::AudioBuffer<float> buffer(2, kBlock);
        juce::MidiBuffer on;
        on.addEvent(juce::MidiMessage::noteOn(1, 64, 1.0f), 0);
        p.processBlock(buffer, on);
        const char* folders[] = {"AKWF_0002", "AKWF_0003", "AKWF_cello", "AKWF_0001"};
        for (int round = 0; round < 8; ++round) {
            p.setSlotSource(7, ModerProcessor::SourceKind::Wavetable, akwf.getChildFile(folders[round % 4]));
            for (int b = 0; b < 40; ++b) {
                juce::MidiBuffer none;
                p.processBlock(buffer, none);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }
        CHECK(waitFor(p, 7, ModerProcessor::SourceKind::Wavetable), "final load");
        CHECK(p.slotStatus(7, ModerProcessor::SourceKind::Wavetable).name == "AKWF_0001", "final %s",
              p.slotStatus(7, ModerProcessor::SourceKind::Wavetable).name.c_str());
    }

    std::puts("state round trip restores params and sources");
    setParam(p, params::oscId(1, "octave"), -2.0f);
    setParam(p, params::envId(1, "hold"), 250.0f); // ms
    juce::MemoryBlock state;
    p.getStateInformation(state);

    ModerProcessor q;
    q.setRateAndBufferSizeDetails(48000.0, kBlock);
    q.prepareToPlay(48000.0, kBlock);
    q.setStateInformation(state.getData(), static_cast<int>(state.getSize()));
    CHECK(std::abs(q.state().getRawParameterValue(params::oscId(1, "octave"))->load() + 2.0f) < 1e-3f, "octave not restored");
    CHECK(std::abs(q.state().getRawParameterValue(params::envId(1, "hold"))->load() - 250.0f) < 0.5f, "hold not restored");
    CHECK(q.slotSource(7, ModerProcessor::SourceKind::Wavetable) == akwf.getChildFile("AKWF_0001"), "path %s",
          q.slotSource(7, ModerProcessor::SourceKind::Wavetable).getFullPathName().toRawUTF8());
    CHECK(waitFor(q, 7, ModerProcessor::SourceKind::Wavetable), "restored source did not load");
    peak = play(q, 30);
    CHECK(peak > 0.01f, "restored patch peak %g", double(peak));

    std::puts("slot octave / pulse width / unison parameters reach the engine");
    {
        ModerProcessor u;
        u.setRateAndBufferSizeDetails(48000.0, kBlock);
        u.prepareToPlay(48000.0, kBlock);
        auto render = [&](int blocks) {
            juce::AudioBuffer<float> buffer(2, kBlock);
            juce::MidiBuffer on;
            on.addEvent(juce::MidiMessage::noteOn(1, 57, 1.0f), 0);
            u.processBlock(buffer, on);
            for (int b = 1; b < blocks; ++b) {
                juce::MidiBuffer none;
                u.processBlock(buffer, none);
            }
            juce::AudioBuffer<float> out(buffer);
            juce::MidiBuffer off;
            off.addEvent(juce::MidiMessage::allNotesOff(1), 0);
            u.processBlock(buffer, off);
            for (int b = 0; b < 200; ++b) {
                juce::MidiBuffer none;
                u.processBlock(buffer, none);
            }
            return out;
        };
        auto diff = [](const juce::AudioBuffer<float>& a, int ca, const juce::AudioBuffer<float>& b, int cb) {
            float d = 0.0f;
            for (int i = 0; i < a.getNumSamples(); ++i)
                d = std::max(d, std::abs(a.getSample(ca, i) - b.getSample(cb, i)));
            return d;
        };

        const auto saw = render(20);
        CHECK(diff(saw, 0, saw, 1) == 0.0f, "no unison but L != R");
        setParam(u, params::slotId(1, 0, "model"), 1.0f); // Mini D
        const auto miniD = render(20);
        CHECK(diff(saw, 0, miniD, 0) > 0.02f, "analog model had no effect");
        setParam(u, params::slotId(1, 0, "model"), 0.0f);
        setParam(u, params::slotId(1, 0, "shape"), params::ShapePulse);
        setParam(u, params::slotId(1, 0, "width"), 0.2f);
        const auto pulse20 = render(20);
        setParam(u, params::slotId(1, 0, "width"), 0.5f);
        const auto pulse50 = render(20);
        CHECK(diff(saw, 0, pulse20, 0) > 0.05f, "pulse sounds like saw");
        CHECK(diff(pulse20, 0, pulse50, 0) > 0.05f, "pulse width had no effect");
        setParam(u, params::slotId(1, 0, "octave"), 1.0f);
        const auto up = render(20);
        CHECK(diff(up, 0, pulse50, 0) > 0.05f, "slot octave had no effect");
        setParam(u, params::slotId(1, 0, "unison"), 5.0f);
        setParam(u, params::slotId(1, 0, "spread"), 1.0f);
        const auto wide = render(20);
        CHECK(diff(wide, 0, wide, 1) > 0.05f, "unison spread but L == R");
        setParam(u, params::slotId(1, 0, "unison_phase"), 0.0f); // deterministic starts for the comparison
        const auto plain = render(20);
        setParam(u, params::slotId(1, 0, "stack_on"), 1.0f);
        setParam(u, params::slotId(1, 0, "stack"), 2.0f);
        const auto stacked = render(20);
        CHECK(diff(plain, 0, stacked, 0) > 0.05f, "unison stack had no effect");
    }

    std::puts("every unison / stack control changes the sound, starting from the default patch");
    {
        ModerProcessor u;
        u.setRateAndBufferSizeDetails(48000.0, kBlock);
        u.prepareToPlay(48000.0, kBlock);
        setParam(u, params::slotId(1, 0, "unison_phase"), 0.0f); // identical note starts: only the change differs
        auto render = [&] {
            juce::AudioBuffer<float> buffer(2, kBlock);
            juce::MidiBuffer on;
            on.addEvent(juce::MidiMessage::noteOn(1, 57, 1.0f), 0);
            u.processBlock(buffer, on);
            for (int b = 1; b < 20; ++b) {
                juce::MidiBuffer none;
                u.processBlock(buffer, none);
            }
            juce::AudioBuffer<float> out(buffer);
            juce::MidiBuffer off;
            off.addEvent(juce::MidiMessage::allNotesOff(1), 0);
            u.processBlock(buffer, off);
            for (int b = 0; b < 200; ++b) {
                juce::MidiBuffer none;
                u.processBlock(buffer, none);
            }
            return out;
        };
        auto changes = [&](const char* name, float value) {
            const auto before = render();
            setParam(u, params::slotId(1, 0, name), value);
            const auto after = render();
            float d = 0.0f;
            for (int c = 0; c < 2; ++c)
                for (int i = 0; i < kBlock; ++i)
                    d = std::max(d, std::abs(before.getSample(c, i) - after.getSample(c, i)));
            CHECK(d > 0.02f, "%s -> %g changed nothing (max diff %g)", name, double(value), double(d));
        };
        // Unison still 1 (default): the stack alone must work
        changes("stack_on", 1.0f); // default 1 pitch: + an octave
        changes("stack", 2.0f);
        changes("stack_interval", 1.0f);  // Oct + 5th
        changes("stack_interval", 2.0f);  // Major
        changes("stack_direction", 1.0f); // Down
        changes("stack_direction", 2.0f); // Centered
        changes("spread", 0.0f);
        // With real unison voices
        changes("unison", 7.0f);
        changes("stack_assign", 1.0f); // Alternate
        changes("stack_assign", 2.0f); // Low > High
        changes("stack_assign", 3.0f); // Scatter
        changes("detune_curve", 1.0f); // Super
        changes("detune_curve", 2.0f); // Inverse
        changes("detune_curve", 3.0f); // Random
    }

    std::puts("ui voice positions follow the amp envelope");
    {
        ModerProcessor r;
        r.setRateAndBufferSizeDetails(48000.0, kBlock);
        r.prepareToPlay(48000.0, kBlock);
        juce::AudioBuffer<float> buffer(2, kBlock);
        juce::MidiBuffer on;
        on.addEvent(juce::MidiMessage::noteOn(1, 60, 1.0f), 0);
        on.addEvent(juce::MidiMessage::noteOn(1, 64, 1.0f), 0);
        r.processBlock(buffer, on);
        std::array<float, ModerProcessor::UiVoices::kVoices> pos{};
        r.uiVoices().newest(pos, 3);
        const auto sounding = std::count_if(pos.begin(), pos.end(), [](float v) { return v >= 0.0f; });
        CHECK(sounding == 2, "%d voices drawn", static_cast<int>(sounding));
        for (int b = 0; b < 200; ++b) { // well past attack + decay (4 + 350 ms)
            juce::MidiBuffer none;
            r.processBlock(buffer, none);
        }
        r.uiVoices().newest(pos, 3);
        CHECK(std::any_of(pos.begin(), pos.end(), [](float v) { return std::abs(v - 3.0f) < 1e-6f; }), "not in sustain");
    }

    std::puts("editor builds (and renders to PNG if MODER_SNAPSHOT_DIR is set)");
    {
        const auto snapshotDir = juce::SystemStats::getEnvironmentVariable("MODER_SNAPSHOT_DIR", {});
        auto snapshot = [&](ModerProcessor& proc, const juce::String& name, const std::function<void(juce::Component&)>& prepare = {}) {
            std::unique_ptr<juce::AudioProcessorEditor> editor(proc.createEditor());
            CHECK(editor != nullptr && editor->getWidth() > 0, "no editor");
            if (editor != nullptr && prepare)
                prepare(*editor);
            if (editor == nullptr || snapshotDir.isEmpty())
                return;
            const auto image = editor->createComponentSnapshot(editor->getLocalBounds(), true, 2.0f);
            juce::File file = juce::File(snapshotDir).getChildFile(name + ".png");
            file.deleteFile();
            juce::FileOutputStream out(file);
            juce::PNGImageFormat().writeImageToStream(image, out);
            std::printf("  wrote %s\n", file.getFullPathName().toRawUTF8());
        };

        ModerProcessor fresh;
        snapshot(fresh, "editor_default");

        // Slot 1 as a wavetable mid-morph with unison, slot 2 a basic pulse, slot 3 a loaded waveform; envelope with hold and curves.
        setParam(fresh, params::slotId(1, 0, "type"), params::TypeWavetable);
        setParam(fresh, params::slotId(1, 0, "index"), 0.4f);
        setParam(fresh, params::slotId(1, 0, "unison"), 5.0f);
        setParam(fresh, params::slotId(1, 0, "detune"), 18.0f);
        setParam(fresh, params::slotId(1, 0, "stack_on"), 1.0f);
        setParam(fresh, params::slotId(1, 0, "stack_direction"), 2.0f); // centred: -12 0 +12
        setParam(fresh, params::slotId(1, 0, "detune_curve"), 1.0f);    // super
        fresh.setSlotSource(0, ModerProcessor::SourceKind::Wavetable, akwf.getChildFile("AKWF_0001"));
        setParam(fresh, params::slotId(1, 1, "type"), params::TypeBasic);
        setParam(fresh, params::slotId(1, 1, "shape"), 2.0f);
        setParam(fresh, params::slotId(1, 1, "level"), 0.4f);
        setParam(fresh, params::slotId(1, 2, "type"), params::TypeWaveform);
        setParam(fresh, params::slotId(1, 2, "level"), 0.5f);
        fresh.setSlotSource(2, ModerProcessor::SourceKind::Waveform, akwf.getChildFile("AKWF_cello/AKWF_cello_0001.wav"));
        setParam(fresh, params::oscId(1, "octave"), -1.0f);
        setParam(fresh, params::oscId(1, "fine"), 7.0f);
        setParam(fresh, params::envId(1, "attack"), 120.0f);
        setParam(fresh, params::envId(1, "hold"), 200.0f);
        setParam(fresh, params::envId(1, "decay_curve"), 0.6f);
        setParam(fresh, params::envId(1, "release"), 1200.0f);
        CHECK(waitFor(fresh, 0, ModerProcessor::SourceKind::Wavetable), "wavetable load");
        CHECK(waitFor(fresh, 2, ModerProcessor::SourceKind::Waveform), "waveform load");
        snapshot(fresh, "editor_patch");

        // Slot 1 as a narrow pulse an octave down, 90 degrees in, 3-voice unison; slot 2 a sine an octave up.
        ModerProcessor pulse;
        setParam(pulse, params::slotId(1, 0, "shape"), params::ShapePulse);
        setParam(pulse, params::slotId(1, 0, "width"), 0.25f);
        setParam(pulse, params::slotId(1, 0, "octave"), -1.0f);
        setParam(pulse, params::slotId(1, 0, "phase"), 0.25f);
        setParam(pulse, params::slotId(1, 0, "unison"), 3.0f);
        setParam(pulse, params::slotId(1, 0, "stack_on"), 1.0f);
        setParam(pulse, params::slotId(1, 0, "stack"), 2.0f); // +12 +24, dealt outward
        setParam(pulse, params::slotId(1, 1, "type"), params::TypeBasic);
        setParam(pulse, params::slotId(1, 1, "shape"), params::ShapeSine);
        setParam(pulse, params::slotId(1, 1, "octave"), 1.0f);
        setParam(pulse, params::slotId(1, 1, "level"), 0.5f);
        setParam(pulse, params::slotId(1, 0, "pan"), -0.3f);
        setParam(pulse, params::slotId(1, 0, "model"), 1.0f); // Mini D
        snapshot(pulse, "editor_pulse");

        // Noise slots: each type draws its own wave / spectrum views, and plays
        for (int t = 0; t < params::noiseTypes.size(); ++t) {
            ModerProcessor noise;
            setParam(noise, params::slotId(1, 0, "type"), params::TypeNoise);
            setParam(noise, params::slotId(1, 0, "noise_type"), static_cast<float>(t));
            setParam(noise, params::slotId(1, 0, "noise_tone"), t == 1 ? -0.4f : 0.0f);
            setParam(noise, params::slotId(1, 0, "noise_keytrack"), t == 6 ? 1.0f : 0.0f);
            if (t == 0) { // fold + ring mod on the white one
                setParam(noise, params::warpModeId(1, 0, 0), static_cast<float>(moder::WarpMode::Fold));
                setParam(noise, params::warpAmountId(1, 0, 0), 0.6f);
                setParam(noise, params::warpModeId(1, 0, 1), static_cast<float>(moder::WarpMode::RM));
                setParam(noise, params::warpAmountId(1, 0, 1), 0.7f);
            }
            snapshot(noise, "editor_noise_" + params::noiseTypes[t].toLowerCase());
            if (t == 0) { // the WARP page of a noise slot: flip its (narrow, visible) tab strip
                snapshot(noise, "editor_noise_warp", [](juce::Component& root) {
                    std::function<void(juce::Component&)> visit = [&](juce::Component& c) {
                        for (auto* child : c.getChildren()) {
                            if (auto* tabs = dynamic_cast<moder::TabBar*>(child); tabs != nullptr && tabs->isVisible() && tabs->getWidth() < 300)
                                tabs->setSelected(1);
                            visit(*child);
                        }
                    };
                    visit(root);
                });
            }
            noise.setRateAndBufferSizeDetails(48000.0, kBlock);
            noise.prepareToPlay(48000.0, kBlock);
            const float noisePeak = play(noise, 30);
            CHECK(noisePeak > 0.01f && noisePeak < 4.0f, "noise type %d: peak %g", t, double(noisePeak));
        }
    }

    std::puts("custom (sculpted) wave: sculpt from source, moods, state round trip");
    {
        auto pump = [](ModerProcessor& m) { m.pollBakes(); };
        ModerProcessor c;
        c.setRateAndBufferSizeDetails(48000.0, kBlock);
        c.prepareToPlay(48000.0, kBlock);
        c.sculptFromSource(0); // slot 1 is a Basic saw
        CHECK(static_cast<int>(c.state().getRawParameterValue(params::slotId(1, 0, "type"))->load()) == params::TypeCustom,
              "sculpt did not switch the slot to Custom");
        const auto cycle = c.customFrames(0);
        CHECK(cycle.size() == 1 && cycle[0].size() == 2048, "stored wave has %zu frames", cycle.size());
        pump(c); // the poller hands the table to the worker
        CHECK(waitFor(c, 0, ModerProcessor::SourceKind::Custom), "custom table did not build");
        peak = play(c, 30);
        CHECK(peak > 0.05f, "custom slot is silent (peak %g)", double(peak));

        setParam(c, params::moodId(1, 0, 3), 1.0f); // warm
        pump(c);
        peak = play(c, 30);
        CHECK(peak > 0.05f, "custom slot with a mood is silent (peak %g)", double(peak));

        juce::MemoryBlock st;
        c.getStateInformation(st);
        ModerProcessor d;
        d.setRateAndBufferSizeDetails(48000.0, kBlock);
        d.prepareToPlay(48000.0, kBlock);
        d.setStateInformation(st.getData(), static_cast<int>(st.getSize()));
        CHECK(d.customFrames(0) == cycle, "custom frames not restored from state");
        CHECK(std::abs(d.state().getRawParameterValue(params::moodId(1, 0, 3))->load() - 1.0f) < 1e-3f, "mood not restored");
        pump(d);
        CHECK(waitFor(d, 0, ModerProcessor::SourceKind::Custom), "restored custom table did not build");
        peak = play(d, 30);
        CHECK(peak > 0.05f, "restored custom slot is silent (peak %g)", double(peak));
    }

    std::puts("sculpt editor: DONE applies the moods, SCULPT again starts clean");
    {
        ModerProcessor c;
        c.setRateAndBufferSizeDetails(48000.0, kBlock);
        c.prepareToPlay(48000.0, kBlock);
        c.sculptFromSource(0);
        moder::SculptEditor ed(c, 0, juce::Colours::red);
        ed.setBounds(0, 0, 640, 220);
        ed.open();
        ed.setVisible(true);
        const auto before = c.customFrames(0);
        setParam(c, params::moodId(1, 0, 0), -0.5f); // bright down
        setParam(c, params::moodId(1, 0, 3), 0.8f);  // warm up
        ed.finish();
        const auto after = c.customFrames(0);
        CHECK(after != before, "DONE did not apply the moods to the stored wave");
        for (int i = 0; i < moder::kNumMoods; ++i)
            CHECK(std::abs(c.state().getRawParameterValue(params::moodId(1, 0, i))->load()) < 1e-6f, "mood %d not reset by DONE", i);
        ed.setVisible(false);
        ed.open();
        ed.setVisible(true);
        for (int i = 0; i < moder::kNumMoods; ++i)
            CHECK(std::abs(c.state().getRawParameterValue(params::moodId(1, 0, i))->load()) < 1e-6f, "mood %d not clean after reopening", i);
        CHECK(c.customFrames(0) == after, "reopening changed the wave");
    }

    std::puts("custom table: sculpting a wavetable keeps its frames");
    {
        ModerProcessor c;
        c.setRateAndBufferSizeDetails(48000.0, kBlock);
        c.prepareToPlay(48000.0, kBlock);
        setParam(c, params::slotId(1, 1, "type"), static_cast<float>(params::TypeWavetable));
        c.setSlotSource(1, ModerProcessor::SourceKind::Wavetable, akwf.getChildFile("AKWF_0001"));
        CHECK(waitFor(c, 1, ModerProcessor::SourceKind::Wavetable), "wavetable did not load");
        c.sculptFromSource(1);
        const auto frames = c.customFrames(1);
        CHECK(frames.size() == 32, "a 100-frame table is kept as %zu frames (expected the cap, 32)", frames.size());
        c.pollBakes();
        CHECK(waitFor(c, 1, ModerProcessor::SourceKind::Custom), "custom table did not build");
        const auto table = c.slotTableForDisplay(1);
        CHECK(table && table->numFrames() == 32, "custom table has %d frames", table ? table->numFrames() : -1);
        CHECK(c.customFrameCount(1) == 32, "frame count %d", c.customFrameCount(1));
        setParam(c, params::moodId(1, 1, 0), 0.5f);
        c.setCustomMoodScope(1, 3); // moods on frame 3 only
        c.pollBakes();
        setParam(c, params::slotId(1, 1, "level"), 1.0f);
        const float peak = play(c, 30);
        CHECK(peak > 0.0f, "custom table plays non-finite audio");
    }

    std::puts("sculpt editor on a table: moods reach every frame (scope ALL)");
    {
        ModerProcessor c;
        c.setRateAndBufferSizeDetails(48000.0, kBlock);
        c.prepareToPlay(48000.0, kBlock);
        setParam(c, params::slotId(1, 1, "type"), static_cast<float>(params::TypeWavetable));
        c.setSlotSource(1, ModerProcessor::SourceKind::Wavetable, akwf.getChildFile("AKWF_0001"));
        CHECK(waitFor(c, 1, ModerProcessor::SourceKind::Wavetable), "wavetable did not load");
        c.sculptFromSource(1);
        moder::SculptEditor ed(c, 1, juce::Colours::red);
        ed.setBounds(0, 0, 640, 220);
        ed.open();
        ed.setVisible(true);
        const auto before = c.customFrames(1);
        setParam(c, params::moodId(1, 1, 0), 0.8f);   // bright
        ed.finish();
        const auto after = c.customFrames(1);
        CHECK(after.size() == before.size(), "frame count changed: %zu -> %zu", before.size(), after.size());
        int changed = 0;
        for (size_t f = 0; f < after.size() && f < before.size(); ++f)
            if (after[f] != before[f]) ++changed;
        CHECK(changed == static_cast<int>(before.size()), "moods reached %d of %zu frames", changed, before.size());
        CHECK(std::abs(c.state().getRawParameterValue(params::moodId(1, 1, 0))->load()) < 1e-6f, "mood not reset");
    }

    if (failures == 0)
        std::puts("\nALL PLUGIN TESTS PASSED");
    else
        std::printf("\n%d FAILURE(S)\n", failures);
    return failures == 0 ? 0 : 1;
}
