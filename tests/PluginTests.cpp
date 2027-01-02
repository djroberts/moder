// Headless test of the real plugin processor: source loading, MIDI -> audio, state round trip, editor.

#include "../plugin/src/DxLibrary.h"
#include "../plugin/src/ModDestinations.h"
#include "../plugin/src/Parameters.h"
#include "../plugin/src/PluginEditor.h"
#include "../plugin/src/PluginProcessor.h"
#include "../plugin/src/ui/FmEditor.h"
#include "../plugin/src/ui/FmPanel.h"
#include "../plugin/src/ui/GranularEditor.h"
#include "../plugin/src/ui/PdEditor.h"
#include "../plugin/src/PdLibrary.h"
#include "../plugin/src/ui/SculptEditor.h"
#include "../plugin/src/ui/SpectralEditor.h"
#include "../plugin/src/ui/TabBar.h"
#include "../plugin/src/ui/WaveChainEditor.h"
#include "../plugin/src/ui/ZoneEditor.h"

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

// Every lane level (slot sends, lane volumes) to 100 %: the defaults are 50 %, which these
// level-threshold tests predate.
void unityLanes(ModerProcessor& p) {
    for (int l = 0; l < params::kNumLanes; ++l) {
        for (int o = 1; o <= params::kNumOscs; ++o) {
            for (int s = 0; s < moder::kNumGeneratorSlots; ++s)
                setParam(p, params::slotSendId(o, s, l), 1.0f);
        }
        for (int path = 0; path < params::kNumPaths; ++path)
            setParam(p, params::laneId(path, l, "volume"), 1.0f);
    }
}

// Inserts (not host parameters): the k-th insert of a lane (or its last one, if it has fewer)
int fxSlot(const ModerProcessor& p, int path, int lane, int k) {
    const auto list = p.laneInserts(path, lane);
    return list.empty() ? -1 : list[static_cast<size_t>(std::min<int>(k, static_cast<int>(list.size()) - 1))];
}
// Makes the k-th insert of a lane this kind (appending one if the lane has no k-th)
void ensureFx(ModerProcessor& p, int path, int lane, int k, float kind) {
    if (static_cast<int>(p.laneInserts(path, lane).size()) > k)
        p.setInsertValue(path, fxSlot(p, path, lane, k), params::FieldKind, kind);
    else
        p.addInsert(path, lane, static_cast<int>(kind));
}
void setFx(ModerProcessor& p, int path, int lane, int k, const char* field, float value) {
    p.setInsertValue(path, fxSlot(p, path, lane, k), params::insertFieldIndex(field), value);
}
void removeFx(ModerProcessor& p, int path, int lane, int k) { p.removeInsert(path, fxSlot(p, path, lane, k)); }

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

// (its own frame: main() is at the stack limit)
[[gnu::noinline]] static void testPhysicalSlot() {
    std::puts("physical slot: every exciter / resonator / bridge plays, the display reads it");
    {
        auto mp = std::make_unique<ModerProcessor>();
        auto& m = *mp;
        m.setRateAndBufferSizeDetails(48000.0, kBlock);
        m.prepareToPlay(48000.0, kBlock);
        unityLanes(m);
        setParam(m, params::slotId(1, 0, "type"), params::TypePhysical);
        for (int e = 0; e < params::physExciters.size(); ++e)
            for (int r = 0; r < params::physResonators.size(); ++r)
                for (int b = 0; b < params::physBridges.size(); ++b) {
                    setParam(m, params::slotId(1, 0, "phys_exciter"), (float) e);
                    setParam(m, params::slotId(1, 0, "phys_resonator"), (float) r);
                    setParam(m, params::slotId(1, 0, "phys_bridge"), (float) b);
                    setParam(m, params::slotId(1, 0, "phys_courses"), (float) (1 + b));   // 1..3 along the way
                    setParam(m, params::slotId(1, 0, "phys_body"), 0.4f * (float) b);
                    setParam(m, params::slotId(1, 0, "phys_tension"), 0.5f * (float) b);
                    const float level = play(m, 24, 57);
                    CHECK(level > 0.005f && level < 4.0f, "%s > %s, %s bridge plays (%.4f)", params::physExciters[e].toRawUTF8(),
                          params::physResonators[r].toRawUTF8(), params::physBridges[b].toRawUTF8(), level);
                }
        {
            moder::SlotView v = moder::readSlot(m, 0);
            CHECK(v.physical && v.physSet.resonator == moder::PhysResonator::Modal && v.physSet.bridge == moder::PhysBridge::Rattle
                      && v.physSet.courses == 3,
                  "the display sees the slot");
        }
    }
}

// A folder wavetable fixture: 100 single cycles (600-sample 16-bit .wav each), frame f has 1 + f/4 saw partials.
juce::File makeCycleFolder() {
    const auto dir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("moder_test_cycles");
    dir.deleteRecursively();
    dir.createDirectory();
    constexpr int n = 600;
    for (int f = 0; f < 100; ++f) {
        juce::MemoryOutputStream pcm;
        for (int i = 0; i < n; ++i) {
            double v = 0.0;
            for (int h = 1; h <= 1 + f / 4; ++h)
                v += std::sin(juce::MathConstants<double>::twoPi * h * i / n) / h;
            pcm.writeShort(static_cast<short>(juce::jlimit(-32767.0, 32767.0, 16000.0 * v)));
        }
        const auto bytes = static_cast<int>(pcm.getDataSize());
        juce::MemoryOutputStream wav;
        wav.write("RIFF", 4); wav.writeInt(36 + bytes); wav.write("WAVE", 4);
        wav.write("fmt ", 4); wav.writeInt(16); wav.writeShort(1); wav.writeShort(1);
        wav.writeInt(44100); wav.writeInt(88200); wav.writeShort(2); wav.writeShort(16);
        wav.write("data", 4); wav.writeInt(bytes); wav.write(pcm.getData(), pcm.getDataSize());
        dir.getChildFile(juce::String::formatted("cycle_%04d.wav", f + 1)).replaceWithData(wav.getData(), wav.getDataSize());
    }
    return dir;
}

[[gnu::noinline]] static void testPdSlot() {
    std::puts("phase distortion slot: plays in every line mode, the store travels with the patch, voice import fits the envelope");
    auto mp = std::make_unique<ModerProcessor>();
    auto& m = *mp;
    m.setRateAndBufferSizeDetails(48000.0, kBlock);
    m.prepareToPlay(48000.0, kBlock);
    unityLanes(m);
    const int key = params::slotKey(1, 0);
    setParam(m, params::slotId(1, 0, "type"), params::TypePhaseDist);
    for (int mode = 0; mode < moder::kNumPdLineModes; ++mode)
        for (int wave : {0, 3, 5, 7}) {
            auto v = moder::PdSettings::init();
            v.lineMode = mode;
            v.lines[0].wave1 = v.lines[1].wave1 = wave;
            v.ring = mode == moder::kPdLine12;
            v.noise = mode == moder::kPdLine11;
            v.detuneNote = 7;
            v.vibDepth = 30;
            m.setPdSettings(key, v);
            const float level = play(m, 24, 57);
            CHECK(level > 0.01f && level < 4.0f, "line mode %s, %s plays (%.4f)", params::pdLineModes[mode].toRawUTF8(),
                  params::pdWaves[wave].toRawUTF8(), level);
        }
    {
        const moder::SlotView v = moder::readSlot(m, 0);
        CHECK(v.pd && v.pdSet.lineMode == moder::kPdLine12 && v.sounding(), "the display sees the slot");
    }
    CHECK(params::findModDest(params::slotId(1, 0, "pd_warp")) != nullptr, "PD Warp is a mod destination");

    // The store and the voice name travel with the patch; Init clears them
    auto voice = moder::PdSettings::init();
    voice.lineMode = moder::kPdLine12;
    voice.detuneFine = 13;
    voice.lines[1].wave2 = 6;
    voice.lines[1].dca.rate = {80, 30, 20, 0, 0, 0, 0, 0};
    voice.lines[1].dca.level = {99, 60, 0, 0, 0, 0, 0, 0};
    voice.lines[1].dca.sustain = 1;
    voice.lines[1].dca.end = 2;
    m.loadPdVoice(key, voice, "Glass Reed", true);
    CHECK(m.pdSettings(key) == voice, "settings round-trip through the store");
    const int env = juce::roundToInt(m.state().getRawParameterValue(params::oscAmpEnvId(1))->load());
    if (env >= 0 && env < params::kAmpEnvNone) {
        const float release = m.state().getRawParameterValue(params::envId(env + 1, "release"))->load();
        const double expected = 60.0 / moder::pd::segmentPerSecond(20) * 1000.0 * 1.1;
        CHECK(std::abs(release - expected) < 0.05 * expected + 1.0, "amp release fitted to the DCA release (%.1f ms, expected %.1f)",
              double(release), expected);
        CHECK(m.state().getRawParameterValue(params::envId(env + 1, "sustain"))->load() > 0.99f, "amp sustain opened");
    }
    const auto patch = m.createPatchXml("PD", {});
    m.loadInitPatch();
    CHECK(m.pdSettings(key) == moder::PdSettings::init() && m.pdVoiceName(key).isEmpty(), "Init resets the voice");
    CHECK(patch != nullptr && m.loadPatchXml(*patch), "patch loads");
    CHECK(m.pdSettings(key) == voice && m.pdVoiceName(key) == "Glass Reed", "voice restored from the patch (%s)",
          m.pdVoiceName(key).toRawUTF8());

    // The library: a folder of .syx files (a bank of two in a sub-folder, a copy of one, junk) is indexed and deduplicated
    {
        auto dump = [](int wave, const char* name) {
            std::array<std::uint8_t, 144> b{};
            b[14] = static_cast<std::uint8_t>(wave << 5);
            b[20] = 1;
            b[21] = 119;
            b[22] = 99 + 28;
            for (int i = 0; i < 16 && name[i] != 0; ++i)
                b[static_cast<size_t>(128 + i)] = static_cast<std::uint8_t>(name[i]);
            juce::MemoryOutputStream m;
            for (std::uint8_t x : {0xF0, 0x44, 0x00, 0x00, 0x70, 0x20, 0x60})
                m.writeByte(static_cast<char>(x));
            for (auto x : b) {
                m.writeByte(static_cast<char>(x & 0x0F));
                m.writeByte(static_cast<char>(x >> 4));
            }
            m.writeByte(static_cast<char>(0xF7));
            return m.getMemoryBlock();
        };
        const auto root = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("moder_pd_library");
        root.deleteRecursively();
        root.getChildFile("Banks").createDirectory();
        auto bank = dump(1, "SQUARE ONE");
        bank.append(dump(2, "PULSE TWO").getData(), dump(2, "PULSE TWO").getSize());
        root.getChildFile("Banks/Two.syx").replaceWithData(bank.getData(), bank.getSize());
        const auto one = dump(1, "SQUARE ONE");
        root.getChildFile("Copy.syx").replaceWithData(one.getData(), one.getSize());
        root.getChildFile("Junk.syx").replaceWithText("not sysex");
        const auto read = PdLibrary::readFile(root.getChildFile("Banks/Two.syx"), root);
        CHECK(read.size() == 2 && read[0].name == "SQUARE ONE" && read[1].settings.lines[0].wave1 == 2 && read[1].folder == "Banks",
              "library: a bank file reads (%d voices)", (int) read.size());
        juce::SharedResourcePointer<PdLibrary> lib;
        lib->setFolder(root);
        for (int i = 0; i < 200 && lib->isScanning(); ++i)
            juce::Thread::sleep(10);
        juce::Thread::sleep(20);
        const auto all = lib->voices();
        CHECK(all->size() == 2 && lib->numDuplicates() == 1 && lib->numFiles() == 2, "library: %d voices, %d duplicates, %d files",
              (int) all->size(), lib->numDuplicates(), lib->numFiles());
        lib->setFolder({});
        root.deleteRecursively();
    }

    // The editor and the slot card paint (PNGs with MODER_PD_SNAPSHOT / MODER_PD_CARD_SNAPSHOT)
    auto write = [](const juce::Image& img, const char* env) {
        if (const char* snap = std::getenv(env)) {
            juce::File(snap).deleteFile();
            juce::FileOutputStream os{juce::File(snap)};
            juce::PNGImageFormat().writeImageToStream(img, os);
        }
    };
    {
        moder::PdEditorPanel panel(m, key);
        panel.setSize(1700, 1040);
        juce::Image img(juce::Image::RGB, 1700, 1040, true);
        {
            juce::Graphics g(img);
            panel.paintEntireComponent(g, true);
        }
        write(img, "MODER_PD_SNAPSHOT");
    }
    {
        std::unique_ptr<juce::AudioProcessorEditor> editor(m.createEditor());
        CHECK(editor != nullptr, "editor with a PD slot");
        if (editor != nullptr)
            write(editor->createComponentSnapshot(editor->getLocalBounds(), true, 1.0f), "MODER_PD_CARD_SNAPSHOT");
    }
}

int main() {
    juce::ScopedJuceInitialiser_GUI juce;

    // Never touch the user's own settings / FM library (editors create the shared DxLibrary, which would
    // otherwise scan the user's library folder and rewrite its cache): start from empty settings.
    const auto testSettings = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("moder-test-settings");
    testSettings.deleteRecursively();
    testSettings.createDirectory();
    setenv("MODER_SETTINGS_DIR", testSettings.getFullPathName().toRawUTF8(), 1);


    const auto moderWt = juce::File(MODER_TEST_PRESETS_DIR).getChildFile("Wavetables/Moder");
    const auto cello = moderWt.getChildFile("Cycles/Cello.wav");
    const auto cycles = makeCycleFolder();

    ModerProcessor p;
    p.setRateAndBufferSizeDetails(48000.0, kBlock);
    p.prepareToPlay(48000.0, kBlock);
    unityLanes(p);

    std::puts("default patch (slot 1 basic saw) makes sound");
    float peak = play(p, 50);
    CHECK(peak > 0.05f, "peak %g", double(peak));

    std::puts("bus 1 to plugin output 3/4 (main when that output is off)");
    {
        ModerProcessor r;
        auto layout = r.getBusesLayout();
        layout.outputBuses.getReference(1) = juce::AudioChannelSet::stereo();
        CHECK(r.setBusesLayout(layout), "%s", "aux output 3/4 refused");
        r.setRateAndBufferSizeDetails(48000.0, kBlock);
        r.prepareToPlay(48000.0, kBlock);
        unityLanes(r);
        setParam(r, params::laneId(params::kVoicePath, 0, "out"), (float) params::kLaneOutBus1); // voice lane 1 -> bus 1
        setParam(r, params::busId(0, "out"), 2.0f);                                                // bus 1 -> out 3/4
        juce::AudioBuffer<float> buffer(r.getTotalNumOutputChannels(), kBlock);
        float mainPeak = 0.0f, auxPeak = 0.0f;
        for (int b = 0; b < 40; ++b) {
            juce::MidiBuffer midi;
            if (b == 0)
                midi.addEvent(juce::MidiMessage::noteOn(1, 60, 1.0f), 0);
            r.processBlock(buffer, midi);
            mainPeak = std::max({mainPeak, buffer.getMagnitude(0, 0, kBlock), buffer.getMagnitude(1, 0, kBlock)});
            auxPeak = std::max({auxPeak, buffer.getMagnitude(2, 0, kBlock), buffer.getMagnitude(3, 0, kBlock)});
        }
        CHECK(buffer.getNumChannels() == 4 && auxPeak > 0.05f && mainPeak < 1.0e-6f, "main %g aux %g",
              double(mainPeak), double(auxPeak));
        setParam(r, params::busId(0, "out"), 3.0f); // out 5/6: not enabled -> silent, never into main
        mainPeak = auxPeak = 0.0f;
        for (int b = 0; b < 20; ++b) {
            juce::MidiBuffer none;
            r.processBlock(buffer, none);
            mainPeak = std::max(mainPeak, buffer.getMagnitude(0, 0, kBlock));
            if (b > 0)
                auxPeak = std::max(auxPeak, buffer.getMagnitude(2, 0, kBlock));
        }
        CHECK(auxPeak == 0.0f && mainPeak < 1.0e-6f, "output off: main %g aux %g", double(mainPeak), double(auxPeak));
    }

    std::puts("slot 1 off -> silence");
    setParam(p, params::slotId(1, 0, "type"), params::TypeOff);
    peak = play(p, 50);
    CHECK(peak == 0.0f, "peak %g", double(peak));

    std::puts("slot 3 waveform from a single-cycle file");
    setParam(p, params::slotId(1, 2, "type"), params::TypeWaveform);
    p.setSlotSource(2, ModerProcessor::SourceKind::Waveform, cello);
    CHECK(waitFor(p, 2, ModerProcessor::SourceKind::Waveform), "%s", p.slotStatus(2, ModerProcessor::SourceKind::Waveform).error.c_str());
    peak = play(p, 50);
    CHECK(peak > 0.05f, "peak %g", double(peak));

    std::puts("slot 8 wavetable = folder of single cycles, index sweeps frames");
    setParam(p, params::slotId(1, 2, "type"), params::TypeOff);
    setParam(p, params::slotId(1, 7, "type"), params::TypeWavetable);
    p.setSlotSource(7, ModerProcessor::SourceKind::Wavetable, cycles);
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
        unityLanes(w);
        setParam(w, params::slotId(1, 0, "type"), params::TypeWavetable);
        w.setSlotSource(0, ModerProcessor::SourceKind::Wavetable, cycles.getChildFile("cycle_0051.wav"));
        CHECK(w.slotSource(0, ModerProcessor::SourceKind::Wavetable) == cycles, "source %s",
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

    std::puts("multisample slot plays an .sfz from the presets, only on mapped keys; restored from state");
    {
        const auto strings = juce::File(MODER_TEST_PRESETS_DIR).getChildFile("Multisamples/Strings");
        using K = ModerProcessor::SourceKind;
        ModerProcessor m;
        m.setRateAndBufferSizeDetails(48000.0, kBlock);
        m.prepareToPlay(48000.0, kBlock);
        setParam(m, params::slotId(1, 0, "type"), params::TypeMultisample);
        CHECK(play(m, 10) == 0.0f, "silent before a multisample is loaded");
        m.setSlotSource(0, K::Multisample, strings.getChildFile("MarcatoHigh.sfz"));
        CHECK(waitFor(m, 0, K::Multisample), "%s", m.slotStatus(0, K::Multisample).error.c_str());
        const auto st = m.slotStatus(0, K::Multisample);
        CHECK(st.name == "MarcatoHigh" && st.regions == 7 && st.layers == 2, "status %s: %d regions, %d layers", st.name.c_str(), st.regions, st.layers);
        peak = play(m, 40, 40); // key 40: both layers
        CHECK(peak > 0.01f, "multisample peak %g", double(peak));

        m.setSlotSource(0, K::Multisample, strings.getChildFile("humana.sfz")); // keys 24..107
        CHECK(waitFor(m, 0, K::Multisample), "%s", m.slotStatus(0, K::Multisample).error.c_str());
        CHECK(play(m, 20, 60) > 0.01f, "mapped key sounds");
        CHECK(play(m, 20, 12) == 0.0f, "unmapped key is silent");

        // A held note reports where it is in its sample (humana: key 60 plays sample 3), moving forward
        {
            juce::AudioBuffer<float> buffer(2, kBlock);
            juce::MidiBuffer on;
            on.addEvent(juce::MidiMessage::noteOn(1, 60, 1.0f), 0);
            m.processBlock(buffer, on);
            const auto first = m.playheads(0).positions(3);
            juce::MidiBuffer none;
            m.processBlock(buffer, none);
            const auto second = m.playheads(0).positions(3);
            CHECK(!first.empty() && !second.empty() && second[0] > first[0] && m.playheads(0).positions(0).empty(),
                  "playheads %zu -> %zu", first.size(), second.size());
            juce::MidiBuffer off;
            off.addEvent(juce::MidiMessage::allNotesOff(1), 0);
            m.processBlock(buffer, off);
            for (int b = 0; b < 400; ++b)
                m.processBlock(buffer, none);
        }

        // Zone map edits: the SFZ was read into a map; moving its zones up an octave moves what sounds
        {
            auto map = m.zoneMap(0);
            CHECK(map && map->zones.size() == 7 && map->samples.size() == 7, "zone map from the sfz");
            if (map) {
                for (auto& z : map->zones) {
                    z.keyLo += 12;
                    z.keyHi = std::min(127, z.keyHi + 12);
                    z.root += 12;
                }
                m.setZoneMap(0, *map);
                CHECK(waitFor(m, 0, K::Multisample), "%s", m.slotStatus(0, K::Multisample).error.c_str());
                for (int i = 0; i < 50 && m.zoneMap(0)->zones[0].keyLo != 36; ++i)
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                CHECK(m.zoneMap(0)->zones[0].keyLo == 36, "edit stored");
                // the rebuild is asynchronous: wait until key 24 (now unmapped) goes silent
                float low = 1.0f;
                for (int i = 0; i < 100 && low > 0.0f; ++i)
                    low = play(m, 5, 24);
                CHECK(low == 0.0f && play(m, 20, 40) > 0.01f, "moved zones: key 24 %g", double(low));

                // A missing sample leaves its zone silent but the rest plays
                auto broken = *m.zoneMap(0);
                broken.samples[3].path = "/nonexistent/x.flac";
                m.setZoneMap(0, broken);
                CHECK(waitFor(m, 0, K::Multisample), "missing sample is not an error: %s", m.slotStatus(0, K::Multisample).error.c_str());
                const auto st2 = m.slotStatus(0, K::Multisample);
                CHECK(std::any_of(st2.warnings.begin(), st2.warnings.end(), [](const std::string& w) { return w.find("x.flac") != std::string::npos; }),
                      "missing sample warned");
                m.setZoneMap(0, *map);
                CHECK(waitFor(m, 0, K::Multisample), "restored map");
            }
        }

        // The zone editor opens on the slot and draws (map and sample view)
        {
            moder::ZoneEditorPanel panel(m, 0);
            panel.setSize(1700, 1040);
            juce::Image img(juce::Image::RGB, 1700, 1040, true);
            {
                juce::Graphics g(img);
                panel.paintEntireComponent(g, true);
            }
            if (const char* snap = std::getenv("MODER_ZONE_SNAPSHOT")) {
                juce::File(snap).deleteFile();
                juce::FileOutputStream os{juce::File(snap)};
                juce::PNGImageFormat().writeImageToStream(img, os);
            }
        }

        juce::MemoryBlock ms;
        m.getStateInformation(ms);
        ModerProcessor r;
        r.setRateAndBufferSizeDetails(48000.0, kBlock);
        r.prepareToPlay(48000.0, kBlock);
        r.setStateInformation(ms.getData(), static_cast<int>(ms.getSize()));
        CHECK(r.slotSource(0, K::Multisample) == strings.getChildFile("humana.sfz"), "path %s",
              r.slotSource(0, K::Multisample).getFullPathName().toRawUTF8());
        CHECK(waitFor(r, 0, K::Multisample), "restored: %s", r.slotStatus(0, K::Multisample).error.c_str());
        CHECK(r.zoneMap(0).has_value() && r.zoneMap(0)->zones.size() == 7 && r.zoneMap(0)->zones[0].keyLo == 36, "restored zone map with the edit");
        CHECK(play(r, 20, 60) > 0.01f, "restored multisample plays");

        // Every converted instrument in the presets loads
        for (const auto& f : strings.findChildFiles(juce::File::findFiles, false, "*.sfz")) {
            m.setSlotSource(0, K::Multisample, f);
            CHECK(waitFor(m, 0, K::Multisample), "%s: %s", f.getFileName().toRawUTF8(), m.slotStatus(0, K::Multisample).error.c_str());
        }
    }

    std::puts("spectral slot: an .sfz and a plain sample resynthesise, lenses and settings survive the state, the editor draws");
    {
        const auto strings = juce::File(MODER_TEST_PRESETS_DIR).getChildFile("Multisamples/Strings");
        using K = ModerProcessor::SourceKind;
        auto mp = std::make_unique<ModerProcessor>();
        auto& m = *mp;
        m.setRateAndBufferSizeDetails(48000.0, kBlock);
        m.prepareToPlay(48000.0, kBlock);
        setParam(m, params::slotId(1, 0, "type"), params::TypeSpectral);
        CHECK(play(m, 10) == 0.0f, "silent before a source is loaded");
        m.setSlotSource(0, K::Spectral, strings.getChildFile("humana.sfz"));
        CHECK(waitFor(m, 0, K::Spectral), "%s", m.slotStatus(0, K::Spectral).error.c_str());
        CHECK(m.slotStatus(0, K::Spectral).regions == 7, "zones %d", m.slotStatus(0, K::Spectral).regions);
        CHECK(play(m, 60, 60) > 0.01f, "spectral .sfz plays");

        // A plain sample (one of the strings' files) with a lens constellation
        const auto map = moder::readSfz(strings.getChildFile("humana.sfz").getFullPathName().toStdString());
        const auto wav = map ? juce::File(juce::String(map->samples[3].path)) : juce::File{};
        m.setSlotSource(0, K::Spectral, wav);
        CHECK(waitFor(m, 0, K::Spectral), "%s", m.slotStatus(0, K::Spectral).error.c_str());
        auto src = m.slotSpectralForDisplay(0);
        CHECK(src != nullptr && src->single && src->regions.size() == 1, "single sample source");
        m.setLensValue(0, 0, params::LnType, (float) moder::LensType::Harmonize);
        m.setLensValue(0, 1, params::LnType, (float) moder::LensType::Smear);
        m.setLensValue(0, 1, params::LnT0, 0.0f);
        m.setLensValue(0, 1, params::LnT1, 1.0f);
        m.setSpectralValue(0, params::SpDiffuse, 0.7f);
        m.setSpectralValue(0, params::SpPlay, (float) moder::SpectralPlay::PingPong);
        CHECK(play(m, 60, 48) > 0.01f, "lensed spectral plays");
        {
            // Paint: a Harmonics-style column of Shift and a band of Scatter
            auto* paint = m.spectralPaint(0, true);
            for (int n = 1; n < 12; ++n)
                paint->dab((int) moder::LensType::Shift, 0.7f, moder::spectralHzToY(220.0f * (float) n), 0.05f, 0.02f, 1.0f / std::sqrt((float) n), 0.3f, false);
            paint->dab((int) moder::LensType::Scatter, 0.5f, 0.8f, 50.0f, 0.06f, 1.0f, 0.5f, false);
            m.setSpectralValue(0, params::SpPaintParam + (int) moder::LensType::Shift, -0.5f);
            CHECK(play(m, 60, 48) > 0.01f, "painted spectral plays");
        }

        {
            moder::SpectralEditorPanel panel(m, 0);
            panel.setSize(1700, 1040);
            juce::Image img(juce::Image::RGB, 1700, 1040, true);
            {
                juce::Graphics g(img);
                panel.paintEntireComponent(g, true);
            }
            if (const char* snap = std::getenv("MODER_SPECTRAL_SNAPSHOT")) {
                juce::File(snap).deleteFile();
                juce::FileOutputStream os{juce::File(snap)};
                juce::PNGImageFormat().writeImageToStream(img, os);
            }
        }

        juce::MemoryBlock ms;
        m.getStateInformation(ms);
        auto rp = std::make_unique<ModerProcessor>();
        auto& r = *rp;
        r.setRateAndBufferSizeDetails(48000.0, kBlock);
        r.prepareToPlay(48000.0, kBlock);
        r.setStateInformation(ms.getData(), static_cast<int>(ms.getSize()));
        CHECK(r.slotSource(0, K::Spectral) == wav, "restored source");
        CHECK(juce::roundToInt(r.lensValue(0, 0, params::LnType)) == (int) moder::LensType::Harmonize
                  && juce::roundToInt(r.lensValue(0, 1, params::LnType)) == (int) moder::LensType::Smear
                  && std::abs(r.spectralValue(0, params::SpDiffuse) - 0.7f) < 1e-5f
                  && juce::roundToInt(r.spectralValue(0, params::SpPlay)) == (int) moder::SpectralPlay::PingPong,
              "restored lenses and settings");
        CHECK(r.spectralPaint(0, false) != nullptr && r.spectralPaint(0, false)->used.load() == m.spectralPaint(0, false)->used.load()
                  && r.spectralPaint(0, false)->cell((int) moder::LensType::Scatter, 128, 76) == m.spectralPaint(0, false)->cell((int) moder::LensType::Scatter, 128, 76)
                  && std::abs(r.spectralValue(0, params::SpPaintParam + (int) moder::LensType::Shift) + 0.5f) < 1e-5f,
              "restored paint");
        CHECK(waitFor(r, 0, K::Spectral), "restored: %s", r.slotStatus(0, K::Spectral).error.c_str());
        CHECK(play(r, 60, 48) > 0.01f, "restored spectral plays");
    }

    testPhysicalSlot();
    testPdSlot();

    std::puts("granular slot: an .sfz and a plain sample play as grains, settings survive the state, the editor draws");
    {
        const auto strings = juce::File(MODER_TEST_PRESETS_DIR).getChildFile("Multisamples/Strings");
        using K = ModerProcessor::SourceKind;
        auto mp = std::make_unique<ModerProcessor>();
        auto& m = *mp;
        m.setRateAndBufferSizeDetails(48000.0, kBlock);
        m.prepareToPlay(48000.0, kBlock);
        unityLanes(m);
        setParam(m, params::slotId(1, 0, "type"), params::TypeGranular);
        CHECK(play(m, 10) == 0.0f, "silent before a source is loaded");
        m.setSlotSource(0, K::Granular, strings.getChildFile("humana.sfz"));
        CHECK(waitFor(m, 0, K::Granular), "%s", m.slotStatus(0, K::Granular).error.c_str());
        CHECK(m.slotStatus(0, K::Granular).regions == 7, "zones %d", m.slotStatus(0, K::Granular).regions);
        CHECK(play(m, 60, 60) > 0.01f, "granular .sfz plays");

        const auto map = moder::readSfz(strings.getChildFile("humana.sfz").getFullPathName().toStdString());
        const auto wav = map ? juce::File(juce::String(map->samples[3].path)) : juce::File{};
        m.setSlotSource(0, K::Granular, wav);
        CHECK(waitFor(m, 0, K::Granular), "%s", m.slotStatus(0, K::Granular).error.c_str());
        auto src = m.slotGranularForDisplay(0);
        CHECK(src != nullptr && src->single && src->ms != nullptr && src->ms->regions.size() == 1, "single sample source");
        m.setGranularValue(0, params::GrScan, (float) moder::GrainScan::PingPong);
        m.setGranularValue(0, params::GrEmit, (float) moder::GrainEmit::Sync);
        m.setGranularValue(0, params::GrPitchRand, 12.0f);
        m.setGranularValue(0, params::GrQuant, (float) moder::GrainQuant::Octaves);
        m.setGranularValue(0, params::GrWindow, (float) moder::GrainWindow::Perc);
        m.setGranularValue(0, params::GrSize, 3000.0f); // clamped to the field's range
        CHECK(std::abs(m.granularValue(0, params::GrSize) - 2000.0f) < 1e-3f, "values clamp to their field");
        m.setGranularValue(0, params::GrSize, 60.0f);
        const auto set = m.granularSettings(0);
        CHECK(set.scan == moder::GrainScan::PingPong && set.emit == moder::GrainEmit::Sync && set.quant == moder::GrainQuant::Octaves
                  && set.window == moder::GrainWindow::Perc && std::abs(set.sizeMs - 60.0f) < 1e-4f,
              "settings read back");
        setParam(m, params::warpAmountId(1, 0, 3), 1.0f); // Chaos macro up
        CHECK(play(m, 60, 48) > 0.01f, "synced, randomised granular plays");

        {
            moder::GranularEditorPanel panel(m, 0);
            panel.setSize(1700, 1040);
            juce::Image img(juce::Image::RGB, 1700, 1040, true);
            {
                juce::Graphics g(img);
                panel.paintEntireComponent(g, true);
            }
            if (const char* snap = std::getenv("MODER_GRANULAR_SNAPSHOT")) {
                juce::File(snap).deleteFile();
                juce::FileOutputStream os{juce::File(snap)};
                juce::PNGImageFormat().writeImageToStream(img, os);
            }
        }

        juce::MemoryBlock ms;
        m.getStateInformation(ms);
        auto rp = std::make_unique<ModerProcessor>();
        auto& r = *rp;
        r.setRateAndBufferSizeDetails(48000.0, kBlock);
        r.prepareToPlay(48000.0, kBlock);
        r.setStateInformation(ms.getData(), static_cast<int>(ms.getSize()));
        CHECK(r.slotSource(0, K::Granular) == wav, "restored source");
        CHECK(juce::roundToInt(r.granularValue(0, params::GrScan)) == (int) moder::GrainScan::PingPong
                  && juce::roundToInt(r.granularValue(0, params::GrEmit)) == (int) moder::GrainEmit::Sync
                  && std::abs(r.granularValue(0, params::GrPitchRand) - 12.0f) < 1e-4f
                  && std::abs(r.granularValue(0, params::GrSize) - 60.0f) < 1e-4f
                  && std::abs(r.granularValue(1, params::GrDensity) - params::granularFields[params::GrDensity].def) < 1e-6f,
              "restored settings (and defaults elsewhere)");
        CHECK(waitFor(r, 0, K::Granular), "restored: %s", r.slotStatus(0, K::Granular).error.c_str());
        CHECK(play(r, 60, 48) > 0.01f, "restored granular plays");
        r.resetGranular(0);
        CHECK(juce::roundToInt(r.granularValue(0, params::GrScan)) == 0, "reset");
    }

    std::puts("stored paths: the one-shots moved from Multisamples/OneShots to OneShots, old states still resolve");
    {
        const auto old = ModerProcessor::resolveStoredPath("@presets/Multisamples/OneShots/Fixed/Kick.sfz");
        CHECK(old == ModerProcessor::oneShotRoot().getChildFile("Fixed/Kick.sfz"), "old one-shot path maps to %s",
              old.getFullPathName().toRawUTF8());
        const auto file = ModerProcessor::oneShotRoot().getChildFile("Pitched/Piano.sfz");
        CHECK(ModerProcessor::resolveStoredPath(ModerProcessor::storedPath(file)) == file, "one-shot path round-trips");
        const auto ms = ModerProcessor::multisampleRoot().getChildFile("Pads/SlowTide.sfz");
        CHECK(ModerProcessor::resolveStoredPath(ModerProcessor::storedPath(ms)) == ms, "multisample paths unchanged");
    }

    std::puts("wavechain slot: sounds load, steps play, edits and the chain survive the state, the editor draws");
    {
        using K = ModerProcessor::SourceKind;
        const auto shots = juce::File(MODER_TEST_PRESETS_DIR).getChildFile("OneShots");
        auto mp = std::make_unique<ModerProcessor>();
        auto& m = *mp;
        m.setRateAndBufferSizeDetails(48000.0, kBlock);
        m.prepareToPlay(48000.0, kBlock);
        setParam(m, params::slotId(1, 0, "type"), params::TypeWaveChain);
        CHECK(play(m, 10) == 0.0f, "silent before any sound is loaded");

        const int pluck = m.addWaveChainSource(0, shots.getChildFile("Pitched/PluckBright.sfz"));
        const int click = m.addWaveChainSource(0, shots.getChildFile("Fixed/Click.sfz"));
        CHECK(pluck == 0 && click == 1, "source indexes %d %d", pluck, click);
        CHECK(m.addWaveChainSource(0, shots.getChildFile("Pitched/PluckBright.sfz")) == 0, "the same file is one source");
        CHECK(waitFor(m, 0, K::WaveChain), "%s", m.slotStatus(0, K::WaveChain).error.c_str());
        CHECK(m.slotStatus(0, K::WaveChain).regions == 2, "sources %d", m.slotStatus(0, K::WaveChain).regions);

        // Four steps: pluck, click (fixed), pluck +7, rest
        m.setStepValue(0, 0, params::StSource, 0.0f);
        m.setStepValue(0, 0, params::StSeconds, 0.12f);
        m.insertWaveChainStep(0, 1);
        m.setStepValue(0, 1, params::StSource, 1.0f);
        m.setStepValue(0, 1, params::StKeyTrack, 0.0f);
        m.setStepValue(0, 1, params::StSeconds, 0.06f);
        m.insertWaveChainStep(0, 2);
        m.setStepValue(0, 2, params::StSource, 0.0f);
        m.setStepValue(0, 2, params::StSemis, 7.0f);
        m.setStepValue(0, 2, params::StFade, 0.3f);
        m.insertWaveChainStep(0, 3);
        m.setStepValue(0, 3, params::StSource, -1.0f);
        CHECK(juce::roundToInt(m.chainValue(0, params::ChSteps)) == 4, "steps %d", juce::roundToInt(m.chainValue(0, params::ChSteps)));
        CHECK(juce::roundToInt(m.stepValue(0, 2, params::StSemis)) == 7 && juce::roundToInt(m.stepValue(0, 1, params::StKeyTrack)) == 0,
              "step fields");
        CHECK(play(m, 80, 48) > 0.01f, "the chain plays");

        // Step edits: move the click to the end and back, delete and restore
        m.moveWaveChainStep(0, 1, 3);
        CHECK(juce::roundToInt(m.stepValue(0, 3, params::StSource)) == 1 && juce::roundToInt(m.stepValue(0, 2, params::StSource)) == -1,
              "moved the click to the end");
        m.moveWaveChainStep(0, 3, 1);
        CHECK(juce::roundToInt(m.stepValue(0, 1, params::StSource)) == 1 && juce::roundToInt(m.stepValue(0, 2, params::StSemis)) == 7, "and back");
        m.removeWaveChainStep(0, 3);
        CHECK(juce::roundToInt(m.chainValue(0, params::ChSteps)) == 3, "removed a step");

        // Removing a sound turns its steps into rests and renumbers the rest
        const int bell = m.addWaveChainSource(0, shots.getChildFile("Pitched/FmBell.sfz"));
        m.setStepValue(0, 2, params::StSource, (float) bell);
        m.removeWaveChainSource(0, click);
        CHECK(juce::roundToInt(m.stepValue(0, 1, params::StSource)) == -1 && juce::roundToInt(m.stepValue(0, 2, params::StSource)) == bell - 1,
              "removed source: %d %d", juce::roundToInt(m.stepValue(0, 1, params::StSource)), juce::roundToInt(m.stepValue(0, 2, params::StSource)));
        m.setStepValue(0, 1, params::StSource, (float) m.addWaveChainSource(0, shots.getChildFile("Fixed/Click.sfz")));
        m.setChainValue(0, params::ChPlay, (float) moder::WaveChainPlay::PingPong);
        m.setChainValue(0, params::ChSync, 1.0f);
        m.setStepValue(0, 0, params::StSixteenths, 3.0f);        // 1/8 dotted
        m.setStepValue(0, 1, params::StSixteenths, 4.0f / 3.0f); // 1/8 triplet
        CHECK(params::nearestChainDivision(4.0f / 3.0f) == 3 && juce::String(params::chainDivisions[7].name) == "1/8d", "note values");
        CHECK(std::abs(m.waveChainSettings(0).stepSeconds(1) - (4.0 / 3.0) * 15.0 / 120.0) < 1.0e-6, "a 1/8t step at 120 BPM: %f",
              m.waveChainSettings(0).stepSeconds(1));
        CHECK(waitFor(m, 0, K::WaveChain), "%s", m.slotStatus(0, K::WaveChain).error.c_str());
        CHECK(play(m, 80, 55) > 0.01f, "the edited chain plays");

        // Oscillator sources: a wavetable folder and a single cycle play by phase accumulator
        const auto wt = ModerProcessor::wavetableRoot().getChildFile("Moder");
        const int table = m.addWaveChainSource(0, wt.getChildFile("Evolving/OvertoneScan.wav"));
        const int cycle = m.addWaveChainSource(0, wt.getChildFile("Cycles/PerfectSaw.wav"));
        CHECK(ModerProcessor::isWaveChainOscillator(wt.getChildFile("Evolving/OvertoneScan.wav"))
                  && ModerProcessor::isWaveChainOscillator(cycles)
                  && !ModerProcessor::isWaveChainOscillator(shots.getChildFile("Fixed/Click.sfz")), "oscillator files");
        m.setStepValue(0, 2, params::StSource, (float) table);
        m.setStepValue(0, 2, params::StStart, 0.5f);
        m.insertWaveChainStep(0, 3);
        m.setStepValue(0, 3, params::StSource, (float) cycle);
        CHECK(waitFor(m, 0, K::WaveChain), "%s", m.slotStatus(0, K::WaveChain).error.c_str());
        {
            const auto chain = m.slotWaveChainForDisplay(0);
            CHECK(chain != nullptr && chain->table(table) != nullptr && chain->table(table)->numFrames() > 1
                      && chain->table(cycle) != nullptr && chain->table(cycle)->numFrames() == 1 && chain->sampled(table) == nullptr,
                  "tables loaded as oscillators");
        }
        CHECK(play(m, 80, 48) > 0.01f, "the chain with oscillator steps plays");
        {
            // The step audition sounds with no note held, then stops by itself
            auto peakOf = [&m](int count) {
                juce::AudioBuffer<float> out(2, kBlock);
                float top = 0.0f;
                for (int i = 0; i < count; ++i) {
                    juce::MidiBuffer none;
                    m.processBlock(out, none);
                    top = std::max(top, out.getMagnitude(0, kBlock));
                }
                return top;
            };
            peakOf(400); // let the played note's release finish
            m.auditionWaveChainStep(0, 3); // the saw single cycle
            CHECK(peakOf(20) > 0.01f, "audition plays");
            CHECK(peakOf(800) > 0.0f && peakOf(20) == 0.0f, "audition ends");
        }
        {
            const auto problems = moder::waveChainIdeaProblems();
            CHECK(problems.isEmpty(), "ideas: %s", problems.joinIntoString("; ").toRawUTF8());
        }

        {
            // The editor, with a note sounding so the playheads show
            juce::AudioBuffer<float> buffer(2, kBlock);
            juce::MidiBuffer on;
            on.addEvent(juce::MidiMessage::noteOn(1, 60, 1.0f), 0);
            m.processBlock(buffer, on);
            for (int b = 0; b < 30; ++b) {
                juce::MidiBuffer none;
                m.processBlock(buffer, none);
            }
            moder::WaveChainEditorPanel panel(m, 0);
            panel.setSize(1700, 1040);
            juce::Image img(juce::Image::RGB, 1700, 1040, true);
            {
                juce::Graphics g(img);
                panel.paintEntireComponent(g, true);
            }
            if (const char* snap = std::getenv("MODER_WAVECHAIN_SNAPSHOT")) {
                juce::File(snap).deleteFile();
                juce::FileOutputStream os{juce::File(snap)};
                juce::PNGImageFormat().writeImageToStream(img, os);
            }
            juce::MidiBuffer off;
            off.addEvent(juce::MidiMessage::noteOff(1, 60), 0);
            m.processBlock(buffer, off);
        }

        juce::MemoryBlock ms;
        m.getStateInformation(ms);
        auto rp = std::make_unique<ModerProcessor>();
        auto& r = *rp;
        r.setRateAndBufferSizeDetails(48000.0, kBlock);
        r.prepareToPlay(48000.0, kBlock);
        r.setStateInformation(ms.getData(), static_cast<int>(ms.getSize()));
        CHECK(r.waveChainSources(0) == m.waveChainSources(0), "restored sources (%d)", r.waveChainSources(0).size());
        bool same = juce::roundToInt(r.chainValue(0, params::ChSteps)) == 4;
        for (int k = 0; k < 4; ++k)
            for (int f = 0; f < params::kNumStepFields; ++f)
                same = same && juce::approximatelyEqual(r.stepValue(0, k, f), m.stepValue(0, k, f));
        CHECK(same && juce::roundToInt(r.chainValue(0, params::ChPlay)) == (int) moder::WaveChainPlay::PingPong
                  && r.chainValue(0, params::ChSync) > 0.5f,
              "restored steps and play settings");
        CHECK(waitFor(r, 0, K::WaveChain), "restored: %s", r.slotStatus(0, K::WaveChain).error.c_str());
        CHECK(play(r, 80, 48) > 0.01f, "restored chain plays");
    }

    std::puts("swapping sources while playing (lock-free handoff)");
    {
        juce::AudioBuffer<float> buffer(2, kBlock);
        juce::MidiBuffer on;
        on.addEvent(juce::MidiMessage::noteOn(1, 64, 1.0f), 0);
        p.processBlock(buffer, on);
        const juce::File sources[] = {moderWt.getChildFile("Growl/Fuzz.wav"), moderWt.getChildFile("Digital/BitReduced.wav"),
                                      moderWt.getChildFile("Cycles"), cycles};
        for (int round = 0; round < 8; ++round) {
            p.setSlotSource(7, ModerProcessor::SourceKind::Wavetable, sources[round % 4]);
            for (int b = 0; b < 40; ++b) {
                juce::MidiBuffer none;
                p.processBlock(buffer, none);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }
        CHECK(waitFor(p, 7, ModerProcessor::SourceKind::Wavetable), "final load");
        CHECK(p.slotStatus(7, ModerProcessor::SourceKind::Wavetable).name == "moder_test_cycles", "final %s",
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
    CHECK(q.slotSource(7, ModerProcessor::SourceKind::Wavetable) == cycles, "path %s",
          q.slotSource(7, ModerProcessor::SourceKind::Wavetable).getFullPathName().toRawUTF8());
    CHECK(waitFor(q, 7, ModerProcessor::SourceKind::Wavetable), "restored source did not load");
    peak = play(q, 30);
    CHECK(peak > 0.01f, "restored patch peak %g", double(peak));

    std::puts("slot octave / pulse width / unison parameters reach the engine");
    {
        ModerProcessor u;
        u.setRateAndBufferSizeDetails(48000.0, kBlock);
        u.prepareToPlay(48000.0, kBlock);
        unityLanes(u);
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
        unityLanes(u);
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
        fresh.setSlotSource(0, ModerProcessor::SourceKind::Wavetable, cycles);
        setParam(fresh, params::slotId(1, 1, "type"), params::TypeBasic);
        setParam(fresh, params::slotId(1, 1, "shape"), 2.0f);
        setParam(fresh, params::slotId(1, 1, "level"), 0.4f);
        setParam(fresh, params::slotId(1, 2, "type"), params::TypeWaveform);
        setParam(fresh, params::slotId(1, 2, "level"), 0.5f);
        fresh.setSlotSource(2, ModerProcessor::SourceKind::Waveform, cello);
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

        // Lanes: osc 1 with a filter and a shaper (its LANES tab shown), voice lanes in parallel with a shaper curve
        ModerProcessor lanes;
        ensureFx(lanes, 0, 0, 0, params::KindFilter);
        setFx(lanes, 0, 0, 0, "filter", 23.0f); // MG LP 24
        setFx(lanes, 0, 0, 0, "res", 0.6f);
        ensureFx(lanes, 0, 0, 1, params::KindShaper);
        ensureFx(lanes, 0, 1, 0, params::KindFilter);
        setFx(lanes, 0, 1, 0, "filter", 8.0f); // HP 12
        setParam(lanes, params::slotLanesId(1, 0), 3.0f);                  // slot 1 feeds lanes 1 and 2
        setParam(lanes, params::laneId(0, 0, "out"), 3.0f);                // lane 1 -> lane 3
        setParam(lanes, params::laneId(0, 1, "pan"), 0.5f);
        ensureFx(lanes, params::kVoicePath, 0, 0, params::KindShaper);
        lanes.setInsertCurve(params::kVoicePath, fxSlot(lanes, params::kVoicePath, 0, 0), {{0.0f, 0.0f}, {0.4f, 0.55f}, {0.75f, 0.8f}, {1.0f, 0.85f}});
        ensureFx(lanes, params::kVoicePath, 1, 1, params::KindFilter);
        setParam(lanes, params::slotId(3, 0, "type"), params::TypeBasic); // a badge on osc tab 3
        // Distortion and ring inserts on the voice lanes, A1 (distortion) selected
        ModerProcessor fx;
        ensureFx(fx, params::kVoicePath, 0, 0, params::KindDistortion);
        setFx(fx, params::kVoicePath, 0, 0, "dist_mode", 2.0f); // Fold
        setFx(fx, params::kVoicePath, 0, 0, "dist_drive", 9.0f);
        ensureFx(fx, params::kVoicePath, 0, 1, params::KindRing);
        setFx(fx, params::kVoicePath, 0, 1, "ring_mode", 2.0f); // Shift Up
        snapshot(fx, "editor_fx");
        // Editing: every lane panel with its first insert selected (the compact grid + the editor)
        snapshot(fx, "editor_fx_editing", [](juce::Component& root) {
            std::function<void(juce::Component&)> visit = [&](juce::Component& c) {
                if (auto* lp = dynamic_cast<moder::LanePanel*>(&c))
                    lp->select(0);
                for (auto* child : c.getChildren())
                    visit(*child);
            };
            visit(root);
        });
        // The resonator's, flanger's and formant's editors (each selected on the voice lanes)
        for (const auto& [kind, name] : {std::pair{params::KindResonator, "editor_fx_resonator"},
                                         std::pair{params::KindFlanger, "editor_fx_flanger"},
                                         std::pair{params::KindFormant, "editor_fx_formant"}}) {
            ModerProcessor one;
            ensureFx(one, params::kVoicePath, 0, 0, kind);
            if (kind == params::KindFormant)
                setFx(one, params::kVoicePath, 0, 0, "fm_vowel", 1.4f);
            snapshot(one, name, [](juce::Component& root) {
                std::function<void(juce::Component&)> visit = [&](juce::Component& c) {
                    if (auto* lp = dynamic_cast<moder::LanePanel*>(&c))
                        lp->select(0);
                    for (auto* child : c.getChildren())
                        visit(*child);
                };
                visit(root);
            });
        }
        ModerProcessor ring;
        ensureFx(ring, params::kVoicePath, 0, 0, params::KindRing);
        snapshot(ring, "editor_ring");

        // Buses: lanes 1 and 2 into buses 1 and 2, effects on bus 1 and main, the bus 1 reverb open
        ModerProcessor bus;
        setParam(bus, params::laneId(params::kVoicePath, 0, "out"), static_cast<float>(params::kLaneOutBus1));
        setParam(bus, params::laneId(params::kVoicePath, 1, "out"), static_cast<float>(params::kLaneOutBus1 + 1));
        bus.addBusFx(0, moderfx::FxReverb);
        bus.addBusFx(0, moderfx::FxDelay);
        bus.addBusFx(1, moderfx::FxChorus);
        bus.addBusFx(params::kMainBus, moderfx::FxCompressor);
        bus.setBusFxOn(0, 1, false);
        snapshot(bus, "editor_lanes_to_buses");
        snapshot(bus, "editor_buses", [](juce::Component& root) {
            if (auto* e = dynamic_cast<ModerEditor*>(&root))
                e->showVoiceTab(1);
            std::function<void(juce::Component&)> visit = [&](juce::Component& c) {
                if (auto* bp = dynamic_cast<moder::BusPanel*>(&c))
                    bp->select(0);
                for (auto* child : c.getChildren())
                    visit(*child);
            };
            visit(root);
        });

        // Modulation: routes draw rings on their knobs; the LFO page and the matrix page
        ModerProcessor mod;
        CHECK(mod.addModRoute(static_cast<int>(moder::ModSource::Lfo1), params::slotId(1, 0, "level")) == 0, "route not in slot 1");
        CHECK(mod.addModRoute(static_cast<int>(moder::ModSource::Env2), params::oscPitchId(1)) == 1, "route not in slot 2");
        CHECK(mod.addModRoute(static_cast<int>(moder::ModSource::Velocity), params::slotId(1, 0, "pan")) == 2, "route not in slot 3");
        setParam(mod, params::modId(1, "amt"), -0.3f);
        snapshot(mod, "editor_mod_lfo", [](juce::Component& root) {
            if (auto* e = dynamic_cast<ModerEditor*>(&root))
                e->showModPage(8);
        });
        snapshot(mod, "editor_mod_matrix", [](juce::Component& root) {
            if (auto* e = dynamic_cast<ModerEditor*>(&root))
                e->showModPage(16); // the matrix (8 envelopes, 8 LFOs)
        });
        // A global LFO (ring on its tab, GLOBAL lit) on main volume, and a route that can't work (env 2 there)
        setParam(mod, params::lfoId(2, "global"), 1.0f);
        mod.addModRoute(static_cast<int>(moder::ModSource::Lfo2), params::busId(params::kMainBus, "volume"));
        mod.addModRoute(static_cast<int>(moder::ModSource::Lfo3), params::busId(params::kMainBus, "pan"));
        snapshot(mod, "editor_mod_lfo_global", [](juce::Component& root) {
            if (auto* e = dynamic_cast<ModerEditor*>(&root))
                e->showModPage(9);
        });

        // Routing view: only what exists. Init: slot 1 (in osc 1's frame) -> voice lane 1 -> main
        {
            using Kind = moder::RoutingNode::Kind;
            ModerProcessor init;
            const auto g = moder::buildRoutingGraph(init);
            CHECK(g.nodes.size() == 4, "routing init: 4 nodes (got %d)", static_cast<int>(g.nodes.size()));
            CHECK(g.find(Kind::Slot, 0, 0) >= 0 && g.find(Kind::Osc, 0, 0) >= 0
                      && g.find(Kind::VoiceLane, -1, 0) >= 0 && g.find(Kind::Main, -1, params::kMainBus) >= 0,
                  "routing init: the chain");
            CHECK(g.edges.size() == 2, "routing init: 2 edges (slot -> lane -> main; the osc is a frame)");
            CHECK(g.find(Kind::VoiceLane, -1, 1) < 0 && g.find(Kind::Bus, -1, 0) < 0, "routing init: unused lanes / buses hidden");

            ModerProcessor r;
            setParam(r, params::slotId(1, 1, "type"), static_cast<float>(params::TypeBasic));
            setParam(r, params::slotLanesId(1, 1), 2.0f);                                  // slot 2 -> voice lane 2
            setParam(r, params::laneId(params::kVoicePath, 1, "out"), 3.0f);               // voice lane 2 -> lane 3
            setParam(r, params::laneId(params::kVoicePath, 2, "out"), static_cast<float>(params::kLaneOutBus1 + 1)); // -> bus 2
            setParam(r, params::slotId(2, 0, "type"), static_cast<float>(params::TypeNoise));
            setParam(r, params::slotLanesId(2, 0), 0.0f);                                  // osc 2 slot 1: no lane
            r.addBusFx(1, moderfx::FxDelay);
            ensureFx(r, params::kVoicePath, 2, 0, params::KindFilter);
            r.addModRoute(static_cast<int>(moder::ModSource::Lfo1), params::slotId(1, 1, "level"));
            r.addModRoute(static_cast<int>(moder::ModSource::Env2), params::lfoId(1, "rate"));
            const auto h = moder::buildRoutingGraph(r);
            CHECK(h.find(Kind::VoiceLane, -1, 2) >= 0 && h.find(Kind::VoiceLane, -1, 3) < 0, "routing: lane 2 -> lane 3 reached, lane 4 not");
            const int lane3 = h.find(Kind::VoiceLane, -1, 2);
            CHECK(lane3 >= 0 && h.nodes[static_cast<size_t>(lane3)].items.size() == 1, "routing: lane 3's insert listed");
            {
                const int s2 = h.find(Kind::Slot, 0, 1), vl2 = h.find(Kind::VoiceLane, -1, 1);
                bool direct = false;
                for (const auto& e : h.edges)
                    direct |= e.from == s2 && e.to == vl2;
                CHECK(direct, "routing: a slot wires straight into its voice lane");
            }
            const int noise = h.find(Kind::Slot, 1, 0);
            CHECK(noise >= 0 && h.nodes[static_cast<size_t>(noise)].warnings.joinIntoString(",").contains("no lane"),
                  "routing: a slot on no lane warns");
            const int bus2 = h.find(Kind::Bus, -1, 1);
            CHECK(bus2 >= 0 && h.nodes[static_cast<size_t>(bus2)].items.size() == 1 && h.find(Kind::Bus, -1, 0) < 0,
                  "routing: bus 2 shown with its delay, bus 1 hidden");
            const int slot2 = h.find(Kind::Slot, 0, 1);
            CHECK(slot2 >= 0 && h.nodes[static_cast<size_t>(slot2)].mods.size() == 1, "routing: mod route on its slot");
            const int lfo1 = h.find(Kind::ModSource, -1, static_cast<int>(moder::ModSource::Lfo1));
            const int env2 = h.find(Kind::ModSource, -1, static_cast<int>(moder::ModSource::Env2));
            CHECK(lfo1 >= 0 && env2 >= 0 && h.modEdges.size() == 2, "routing: mod sources and their wires");
            CHECK(h.otherMods.isEmpty(), "routing: the LFO rate route wires source to source");
            bool lfoToSlot = false, envToLfo = false;
            for (const auto& e : h.modEdges) {
                lfoToSlot |= e.from == lfo1 && e.to == slot2;
                envToLfo |= e.from == env2 && e.to == lfo1;
            }
            CHECK(lfoToSlot && envToLfo, "routing: LFO 1 -> slot 2, Env 2 -> LFO 1");

            // Mute / solo: a muted slot stays in view, badged; a solo silences (and marks) the others
            r.setMonitor(ModerProcessor::Monitor::Mute, 0, 1, true);
            r.setMonitor(ModerProcessor::Monitor::Solo, 1, -1, true);
            const auto mg = moder::buildRoutingGraph(r);
            const int ms = mg.find(Kind::Slot, 0, 1);
            CHECK(ms >= 0 && mg.nodes[static_cast<size_t>(ms)].badges.contains("MUTED") && mg.nodes[static_cast<size_t>(ms)].silenced,
                  "routing: muted slot badged");
            const int o2 = mg.find(Kind::Osc, 1, 1), o1 = mg.find(Kind::Osc, 0, 0);
            CHECK(o2 >= 0 && mg.nodes[static_cast<size_t>(o2)].badges.contains("SOLO"), "routing: soloed osc badged");
            CHECK(o1 >= 0 && mg.nodes[static_cast<size_t>(o1)].silenced, "routing: the other osc silenced by the solo");
            r.clearMonitor();
            r.setMonitor(ModerProcessor::Monitor::Mute, 0, 0, true); // for the snapshot

            snapshot(r, "editor_routing", [](juce::Component& root) {
                if (auto* e = dynamic_cast<ModerEditor*>(&root)) {
                    e->toggleRouting();
                    CHECK(dynamic_cast<moder::RoutingView*>(e->view()) != nullptr, "routing view open");
                }
            });
            std::unique_ptr<juce::AudioProcessorEditor> ed(r.createEditor());
            if (auto* e = dynamic_cast<ModerEditor*>(ed.get())) {
                e->toggleRouting();
                if (auto* v = dynamic_cast<moder::RoutingView*>(e->view()))
                    e->navigateTo(v->graph().nodes[static_cast<size_t>(h.find(Kind::VoiceLane, -1, 2))]);
                CHECK(e->view() == nullptr, "routing: a click on a node closes the view");
            }
        }

        snapshot(lanes, "editor_lanes", [](juce::Component& root) {
            std::function<void(juce::Component&)> visit = [&](juce::Component& c) {
                for (auto* child : c.getChildren()) {
                    if (auto* tabs = dynamic_cast<moder::TabBar*>(child); tabs != nullptr && tabs->getWidth() > 500)
                        tabs->setSelected(moder::kNumGeneratorSlots); // the LANES tab
                    visit(*child);
                }
            };
            visit(root);
        });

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

        // FM slot: routing matrix, operator editor (operator 2 selected), FM routes on its knobs
        ModerProcessor fm;
        setParam(fm, params::slotId(1, 0, "type"), params::TypeFm);
        setParam(fm, params::slotId(1, 0, "fm_feedback"), 0.3f);
        fm.applyFmPreset(0, 4); // algorithm 5: three pairs
        fm.setFmRoute(0, 2, 2, 0.5f);      // 3 feeds back on itself
        fm.setFmRoute(0, 0, 3, 0.4f);      // 4 -> 1 as well
        for (int k = 1; k < params::kNumFmOps; ++k)
            fm.setFmValue(0, k, params::FmLevel, 0.15f * static_cast<float>(k));
        fm.setFmValue(0, 1, params::FmCoarse, 3.0f);
        fm.setFmValue(0, 1, params::FmDecay, 800.0f);
        fm.setFmValue(0, 1, params::FmSustain, 0.2f);
        CHECK(fm.addModRoute(static_cast<int>(moder::ModSource::Velocity), params::slotId(1, 0, "fm_amount")) == 0, "FM amount route");
        CHECK(fm.addModRoute(static_cast<int>(moder::ModSource::Env2), params::fmOpId(0, 1, "level")) == 1, "FM op level route");
        snapshot(fm, "editor_fm", [](juce::Component& root) {
            std::function<void(juce::Component&)> visit = [&](juce::Component& c) {
                if (auto* ops = dynamic_cast<moder::FmOperatorPanel*>(&c))
                    ops->setOperator(1);
                for (auto* child : c.getChildren())
                    visit(*child);
            };
            visit(root);
        });
        fm.setRateAndBufferSizeDetails(48000.0, kBlock);
        fm.prepareToPlay(48000.0, kBlock);
        const float fmPeak = play(fm, 30);
        CHECK(fmPeak > 0.05f && fmPeak < 4.0f, "FM slot: peak %g", double(fmPeak));
    }

    std::puts("FM slot: operator store, state round trip, sound follows it");
    {
        ModerProcessor a;
        setParam(a, params::slotId(2, 3, "type"), params::TypeFm);
        setParam(a, params::slotId(1, 0, "type"), params::TypeOff);
        const int key = params::slotKey(2, 3);
        a.applyFmPreset(key, 17);
        a.setFmRoute(key, 1, 4, 0.33f);
        a.setFmValue(key, 2, params::FmCoarse, 7.0f);
        a.setFmValue(key, 2, params::FmFine, 0.25f);
        a.setFmValue(key, 5, params::FmFixed, 1.0f);
        a.setFmValue(key, 5, params::FmFixedHz, 1234.0f);
        a.setFmValue(key, 0, params::FmLevel, 0.5f);
        a.setFmValue(key, 1, params::FmCoarse, 99.0f); // clamped to the range
        CHECK(a.fmValue(key, 1, params::FmCoarse) == 32.0f, "coarse not clamped: %g", double(a.fmValue(key, 1, params::FmCoarse)));
        CHECK(a.fmRoute(key + 1, 0, params::kFmOut) == 1.0f && a.fmRoute(key + 1, 1, params::kFmOut) == 0.0f
                  && a.fmRoute(key + 1, 0, 1) == 0.0f,
              "defaults: operator 1 heard alone");
        CHECK(std::abs(params::fmRatio(7.0f, 0.25f) - 8.75f) < 1e-6f && params::fmRatio(0.0f, 0.0f) == 0.5f, "ratio");
        int pk = 0, po = 0, pf = 0;
        CHECK(params::parseFmOpId(params::fmOpId(key, 4, "level"), pk, po, pf) && pk == key && po == 4 && pf == params::FmLevel,
              "fm op id round trip");
        CHECK(!params::parseFmOpId(params::slotId(2, 3, "level"), pk, po, pf), "a slot id parsed as an FM op id");

        juce::MemoryBlock st;
        a.getStateInformation(st);
        ModerProcessor b;
        b.setStateInformation(st.getData(), static_cast<int>(st.getSize()));
        for (int t = 0; t < params::kNumFmOps; ++t)
            for (int f = 0; f <= params::kFmOut; ++f)
                CHECK(std::abs(a.fmRoute(key, t, f) - b.fmRoute(key, t, f)) < 1e-6f, "route %d<-%d after the round trip", t + 1, f + 1);
        CHECK(b.fmRoute(key, 1, 4) > 0.3f && b.fmRoute(0, 0, 1) == 0.0f, "routing after the round trip");
        for (int k = 0; k < params::kNumFmOps; ++k)
            for (int f = 0; f < params::kNumFmFields; ++f)
                CHECK(std::abs(a.fmValue(key, k, f) - b.fmValue(key, k, f)) <= 1e-3f * std::max(1.0f, std::abs(a.fmValue(key, k, f))),
                      "op %d %s: %g -> %g", k + 1, params::fmFieldNames[f], double(a.fmValue(key, k, f)), double(b.fmValue(key, k, f)));

        // a state without FM data resets the store
        ModerProcessor plain;
        juce::MemoryBlock ps;
        plain.getStateInformation(ps);
        b.setStateInformation(ps.getData(), static_cast<int>(ps.getSize()));
        CHECK(b.fmRoute(key, 1, 4) == 0.0f && b.fmValue(key, 2, params::FmCoarse) == 1.0f, "loading a patch kept old FM settings");

        // the restored patch sounds like the original (loaded before prepare: no smoothing from the plain patch)
        b.setStateInformation(st.getData(), static_cast<int>(st.getSize()));
        for (auto* m : {&a, &b}) {
            m->setRateAndBufferSizeDetails(48000.0, kBlock);
            m->prepareToPlay(48000.0, kBlock);
        }
        const float pa = play(a, 20, 57), pb = play(b, 20, 57);
        CHECK(pa > 0.01f && std::abs(pa - pb) < 1e-4f, "FM patch peak %g, restored %g", double(pa), double(pb));
    }

    std::puts("DX7: load a voice, state round trip, snapshot restore, library scan, browser and settings");
    {
        namespace dx = moder::dx7;
        // A small bank on disk: a few named voices (one twice, to fold) in a temp library folder
        const auto root = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("moder-dx7-test");
        root.deleteRecursively();
        root.getChildFile("settings").createDirectory();
        root.getChildFile("library/Factory").createDirectory();
        const char* const names[] = {"E.PIANO 1 ", "BASS    1 ", "BRASS   1 ", "STRINGS 1 ", "MARIMBA   ", "E.PIANO 1 ", "TUB BELLS ", "INIT VOICE"};
        std::vector<std::uint8_t> sx = {0xF0, 0x43, 0x00, 0x09, 0x20, 0x00};
        for (int v = 0; v < 32; ++v) {
            std::array<std::uint8_t, 128> vp{};
            for (int op = 0; op < 6; ++op) {
                std::uint8_t* o = vp.data() + op * 17;
                o[0] = o[1] = o[2] = 99; o[3] = 60;          // rates
                o[4] = o[5] = o[6] = 99; o[7] = 0;           // levels
                o[8] = 39;
                o[12] = 7 << 3;                               // detune centre
                o[14] = op == 5 ? 99 : static_cast<std::uint8_t>(60 + v % 30); // OP1 full, the rest as modulators
                o[15] = static_cast<std::uint8_t>((1 + op % 3) << 1);
            }
            for (int i = 0; i < 4; ++i) { vp[static_cast<size_t>(102 + i)] = 99; vp[static_cast<size_t>(106 + i)] = 50; }
            vp[110] = static_cast<std::uint8_t>(v % 32);
            vp[111] = 5 | (1 << 3);
            vp[112] = 35; vp[116] = 1 | (4 << 1) | (3 << 4); vp[117] = 24;
            const char* n = names[v % 8];
            for (int i = 0; i < 10; ++i)
                vp[static_cast<size_t>(118 + i)] = static_cast<std::uint8_t>(n[i]);
            if (v >= 8)
                vp[127] = static_cast<std::uint8_t>('0' + v / 8); // a numbered name
            sx.insert(sx.end(), vp.begin(), vp.end());
        }
        std::copy_n(sx.begin() + 6 + 5 * 128, 128, sx.begin() + 6 + 13 * 128); // voice 14 repeats voice 6 exactly
        sx.push_back(0);
        sx.push_back(0xF7);
        const auto bankFile = root.getChildFile("library/Factory/ROM1A.syx");
        bankFile.replaceWithData(sx.data(), sx.size());
        const auto voices = dx::parseSysex(sx.data(), sx.size());
        CHECK(voices.size() == 32, "test bank: %zu voices", voices.size());

        ModerProcessor a;
        unityLanes(a);
        setParam(a, params::slotId(1, 0, "type"), params::TypeFm);
        const int key = 0;
        const auto before = a.captureFm(key);
        a.loadDxVoice(key, voices[0], "Factory/ROM1A.syx #1", true);
        CHECK(a.fmIsDx(key) && a.fmVoiceName(key) == "E.PIANO 1", "loaded: dx %d, name '%s'", a.fmIsDx(key) ? 1 : 0, a.fmVoiceName(key).toRawUTF8());
        const auto set = a.fmSettings(key);
        CHECK(set.dx.on && set.ops[0].dx.outputLevel == 99 && set.ops[1].dx.outputLevel == 60, "engine settings: OL %d / %d",
              set.ops[0].dx.outputLevel, set.ops[1].dx.outputLevel);
        CHECK(std::abs(set.mod[5][5] - dx::feedbackCell(5)) < 1e-6f, "feedback 5 cell %g", double(set.mod[5][5]));
        CHECK(a.state().getRawParameterValue(params::envId(1, "sustain"))->load() > 0.99f, "amp envelope fitted");

        juce::MemoryBlock st;
        a.getStateInformation(st);
        ModerProcessor b;
        b.setStateInformation(st.getData(), static_cast<int>(st.getSize()));
        CHECK(b.fmIsDx(key) && b.fmVoiceName(key) == "E.PIANO 1" && b.fmVoiceSource(key) == "Factory/ROM1A.syx #1", "dx voice after the round trip");
        for (int f = 0; f < params::kNumFmVoiceFields; ++f)
            CHECK(std::abs(a.fmVoiceValue(key, f) - b.fmVoiceValue(key, f)) < 1e-4f, "voice field %s", params::fmVoiceFieldNames[f]);
        for (int k = 0; k < params::kNumFmOps; ++k)
            for (int f = 0; f < params::kNumFmFields; ++f)
                CHECK(std::abs(a.fmValue(key, k, f) - b.fmValue(key, k, f)) < 1e-3f, "op %d %s after the round trip", k + 1, params::fmFieldNames[f]);
        for (auto* m : {&a, &b}) {
            m->setRateAndBufferSizeDetails(48000.0, kBlock);
            m->prepareToPlay(48000.0, kBlock);
        }
        const float pa = play(a, 20), pb = play(b, 20);
        CHECK(pa > 0.05f && pa < 6.0f && std::abs(pa - pb) < 1e-4f, "DX voice peak %g, restored %g", double(pa), double(pb));

        a.restoreFm(key, before);
        CHECK(!a.fmIsDx(key) && a.fmVoiceName(key).isEmpty() && a.fmRoute(key, 0, params::kFmOut) == 1.0f, "snapshot restored");
        a.loadDxVoice(key, voices[2], {}, false);
        a.leaveDxMode(key);
        CHECK(!a.fmIsDx(key) && a.fmValue(key, 0, params::FmLevel) > 0.9f, "left dx mode: level %g", double(a.fmValue(key, 0, params::FmLevel)));

        { // chip voices: native load, model switching (classic <-> chip keeps each side, chip <-> chip converts), state, sound
            const std::string opm = "@:0 Arc Bass\nLFO: 0 0 0 2 0\nCH: 64 6 4 0 0 127 0\n"
                                    "M1: 31 10 0 6 2 20 1 1 1 0 0\nC1: 31 14 4 8 3 0 1 1 0 0 0\n"
                                    "M2: 31 10 0 6 2 30 1 2 0 1 0\nC2: 31 14 4 8 3 4 1 1 0 0 0\n";
            const auto patches = moder::fmimport::parseOpm(opm);
            CHECK(patches.size() == 1, "chip patch parsed");
            ModerProcessor c;
            unityLanes(c);
            setParam(c, params::slotId(1, 0, "type"), params::TypeFm);
            c.loadChipVoice(key, patches[0], "Arcade/bank.opm #1", true);
            CHECK(c.fmIsDx(key) && c.fmModel(key) == moder::FmChipModel::Arcade4 && c.fmVoiceName(key) == "Arc Bass", "chip voice loaded");
            auto s = c.fmSettings(key);
            CHECK(s.dx.model == moder::FmChipModel::Arcade4 && s.ops[5].chip.tl == 20 && s.ops[5].chip.dt1 == 1 && s.ops[3].chip.dt2 == 1
                      && s.ops[0].level == 0.0f && s.ops[5].level == 1.0f && s.out[4] > 0.0f && s.out[2] > 0.0f && s.out[5] == 0.0f,
                  "chip voice in the engine settings");
            c.setFmModel(key, moder::FmChipModel::Classic6);
            CHECK(c.fmModel(key) == moder::FmChipModel::Classic6 && c.fmSettings(key).ops[5].dx.outputLevel == 79, "classic approximation kept");
            c.setFmModel(key, moder::FmChipModel::Arcade4);
            CHECK(c.fmSettings(key).ops[5].chip.tl == 20, "back on the chip model: registers untouched");
            c.setFmModel(key, moder::FmChipModel::Pc);
            CHECK(c.fmSettings(key).ops[5].chip.ar == 15 && c.fmSettings(key).ops[4].chip.d1r == 7, "to the PC model: rates converted");
            c.setFmModel(key, moder::FmChipModel::Console4);
            c.setFmVoiceValue(key, params::FmvChCharacter, 1.0f);
            juce::MemoryBlock cs;
            c.getStateInformation(cs);
            ModerProcessor d;
            d.setStateInformation(cs.getData(), static_cast<int>(cs.getSize()));
            CHECK(d.fmModel(key) == moder::FmChipModel::Console4 && d.fmSettings(key).dx.chip.character && d.fmVoiceName(key) == "Arc Bass",
                  "chip model and character after the round trip");
            for (auto* m : {&c, &d}) {
                m->setRateAndBufferSizeDetails(48000.0, kBlock);
                m->prepareToPlay(48000.0, kBlock);
            }
            const float pc = play(c, 20), pd = play(d, 20);
            CHECK(pc > 0.02f && pc < 6.0f && std::abs(pc - pd) < 1e-4f, "chip voice peak %g, restored %g", double(pc), double(pd));
            // a classic voice gets chip registers too, so it can be switched to a chip model and still sound
            c.loadDxVoice(key, voices[0], {}, false);
            CHECK(c.fmModel(key) == moder::FmChipModel::Classic6 && c.fmSettings(key).ops[0].chip.tl == 0 && c.fmSettings(key).ops[1].chip.tl == 39,
                  "classic voice: chip registers filled (TL %d)", c.fmSettings(key).ops[1].chip.tl);
            c.setFmModel(key, moder::FmChipModel::Console4);
            CHECK(play(c, 20) > 0.02f, "classic voice on the console model sounds");
            // picking a model on a plain FM slot turns voice mode on (also when it is the current model)
            ModerProcessor e;
            setParam(e, params::slotId(1, 0, "type"), params::TypeFm);
            e.setFmModel(key, moder::FmChipModel::Classic6);
            CHECK(e.fmIsDx(key) && e.fmModel(key) == moder::FmChipModel::Classic6, "model pick enters voice mode");

            { // the FM editor card: every engine, its algorithms, operator columns; paints
                using P = moder::FmEditorPanel;
                ModerProcessor f;
                unityLanes(f);
                setParam(f, params::slotId(1, 0, "type"), params::TypeFm);
                f.loadChipVoice(key, patches[0], "Arcade/bank.opm #1", true);
                P panel(f, key, 5);
                panel.setSize(1700, 1040);
                auto paintTo = [&panel](const char* name) {
                    juce::Image img(juce::Image::RGB, 1700, 1040, true);
                    {
                        juce::Graphics g(img);
                        panel.paintEntireComponent(g, true);
                    }
                    if (const char* dir = std::getenv("MODER_FM_SNAPSHOT_DIR")) {
                        juce::File out = juce::File(dir).getChildFile(juce::String("fm_editor_") + name + ".png");
                        out.deleteFile();
                        juce::FileOutputStream os{out};
                        juce::PNGImageFormat().writeImageToStream(img, os);
                    }
                };
                CHECK(panel.engine() == P::Arcade && panel.numShownOps() == 4 && panel.currentAlgorithm() == 4,
                      "editor: arcade voice, 4 operators, algorithm %d", panel.currentAlgorithm());
                CHECK(panel.opOfColumn(0) == 5 && panel.opLabel(5) == "1" && panel.selectedOp() == 5, "editor: chip operator order");
                paintTo("arcade");
                const float fb = f.fmRoute(key, 5, 5);
                panel.applyAlgorithm(0);
                CHECK(panel.currentAlgorithm() == 0 && std::abs(f.fmRoute(key, 5, 5) - fb) < 1e-6f && fb > 0.0f,
                      "editor: algorithm stepped, feedback kept");
                panel.setEngine(P::Pc);
                CHECK(f.fmModel(key) == moder::FmChipModel::Pc && panel.numAlgorithms() == 6, "editor: PC engine");
                panel.applyAlgorithm(1);
                CHECK(panel.numShownOps() == 2 && panel.currentAlgorithm() == 1, "editor: PC 2-op algorithm");
                panel.applyAlgorithm(2);
                CHECK(panel.numShownOps() == 4 && f.fmValue(key, 2, params::FmLevel) > 0.5f, "editor: PC 4-op algorithm plays all four");
                paintTo("pc");
                panel.setEngine(P::Console);
                paintTo("console");
                panel.setEngine(P::Classic);
                CHECK(f.fmModel(key) == moder::FmChipModel::Classic6 && panel.numShownOps() == 6 && panel.numAlgorithms() == 32,
                      "editor: classic engine");
                panel.applyAlgorithm(1);
                CHECK(panel.currentAlgorithm() == 1, "editor: classic algorithm 2 (told apart from 1 by its feedback)");
                panel.applyAlgorithm(0);
                CHECK(panel.currentAlgorithm() == 0, "editor: classic algorithm 1");
                paintTo("classic");
                panel.setEngine(P::Moder);
                CHECK(!f.fmIsDx(key) && panel.engine() == P::Moder, "editor: back to moder's own engine");
                paintTo("moder");
                f.setRateAndBufferSizeDetails(48000.0, kBlock);
                f.prepareToPlay(48000.0, kBlock);
                panel.setEngine(P::Arcade);
                CHECK(panel.currentAlgorithm() >= 0, "editor: a foreign routing snaps to a chip algorithm");
                CHECK(play(f, 20) > 0.02f, "editor: arcade engine sounds after the edits");
            }
        }

        // categories
        CHECK(DxLibrary::guessCategory("E.PIANO 1", "", "") == DxLibrary::EPiano, "category: e.piano");
        CHECK(DxLibrary::guessCategory("BASS    1", "", "") == DxLibrary::Bass, "category: bass");
        CHECK(DxLibrary::guessCategory("BASSOON", "", "") == DxLibrary::Wind, "category: bassoon");
        CHECK(DxLibrary::guessCategory("STEEL DRUM", "", "") == DxLibrary::Mallets, "category: steel drum");
        CHECK(DxLibrary::guessCategory("COWBELL", "", "") == DxLibrary::Percussion, "category: cowbell");
        CHECK(DxLibrary::guessCategory("JUPITER", "PADS 2", "") == DxLibrary::Pad, "category: from the bank");
        CHECK(DxLibrary::guessCategory("INIT VOICE", "", "") == DxLibrary::Other, "category: init");

        // The library: scan the folder (settings kept in the temp folder), then the browser and settings overlays
        setenv("MODER_SETTINGS_DIR", root.getChildFile("settings").getFullPathName().toRawUTF8(), 1);
        {
            juce::SharedResourcePointer<DxLibrary> lib;
            lib->setFolder(root.getChildFile("library"));
            for (int i = 0; i < 500 && (lib->isScanning() || lib->voices()->empty()); ++i)
                juce::Thread::sleep(10);
            const auto list = lib->voices();
            CHECK(list->size() == 31 && lib->numDuplicates() == 1, "library: %zu voices, %d duplicates", list->size(), lib->numDuplicates());
            CHECK(!list->empty() && (*list)[0].bank == "ROM1A" && (*list)[0].folder == "Factory" && (*list)[0].category == DxLibrary::EPiano,
                  "library: first voice bank / folder / category");
            CHECK(root.getChildFile("settings/dx7-library.cache").existsAsFile(), "library: cache written");
            lib->setFavourite((*list)[1].hash, true);
            CHECK(lib->isFavourite((*list)[1].hash), "favourite");

            setParam(a, params::slotId(1, 0, "type"), params::TypeFm);
            std::unique_ptr<juce::AudioProcessorEditor> editor(a.createEditor());
            auto* ed = dynamic_cast<ModerEditor*>(editor.get());
            CHECK(ed != nullptr, "editor");
            if (ed != nullptr) {
                const auto snapshotDir = juce::SystemStats::getEnvironmentVariable("MODER_SNAPSHOT_DIR", {});
                auto shot = [&](const juce::String& name) {
                    if (snapshotDir.isEmpty())
                        return;
                    const auto image = ed->createComponentSnapshot(ed->getLocalBounds(), true, 1.0f);
                    juce::File file = juce::File(snapshotDir).getChildFile(name + ".png");
                    file.deleteFile();
                    juce::FileOutputStream out(file);
                    juce::PNGImageFormat().writeImageToStream(image, out);
                    std::printf("  wrote %s\n", file.getFullPathName().toRawUTF8());
                };
                moder::showSettings(*ed);
                CHECK(ed->overlay() != nullptr, "settings overlay");
                shot("editor_settings");
                ed->closeOverlay();
                const auto beforeBrowse = a.captureFm(key);
                moder::showDxBrowser(*ed, a, key);
                CHECK(ed->overlay() != nullptr, "browser overlay");
                // select the third voice: auditions it into the slot
                std::function<juce::ListBox*(juce::Component&)> findVoices = [&](juce::Component& c) -> juce::ListBox* {
                    for (auto* child : c.getChildren()) {
                        if (auto* lb = dynamic_cast<juce::ListBox*>(child); lb != nullptr && lb->getRowHeight() == 30)
                            return lb;
                        if (auto* found = findVoices(*child))
                            return found;
                    }
                    return nullptr;
                };
                auto* list2 = ed->overlay() != nullptr ? findVoices(*ed->overlay()) : nullptr;
                CHECK(list2 != nullptr && list2->getListBoxModel()->getNumRows() == 31, "browser lists the library");
                if (list2 != nullptr)
                    list2->selectRow(2);
                CHECK(a.fmIsDx(key) && a.fmVoiceName(key) == "BRASS   1", "audition: '%s'", a.fmVoiceName(key).toRawUTF8());
                shot("editor_dx_browser");
                ed->overlay()->content().dismiss(); // cancel: back to what was there
                CHECK(a.fmIsDx(key) == (beforeBrowse.voice[params::FmvDx] > 0.5f) && a.fmVoiceName(key) == beforeBrowse.name, "browser cancel restores");
                a.loadDxVoice(key, (*list)[0].data, {}, true);
                std::function<void(juce::Component&)> refreshCards = [&](juce::Component& c) { // (the editor's timer does this)
                    if (auto* card = dynamic_cast<moder::SlotCard*>(&c))
                        card->refresh();
                    for (auto* child : c.getChildren())
                        refreshCards(*child);
                };
                refreshCards(*ed);
                shot("editor_dx_slot");
            }
        }
        root.deleteRecursively();
    }

    std::puts("custom (sculpted) wave: sculpt from source, moods, state round trip");
    {
        auto pump = [](ModerProcessor& m) { m.pollBakes(); };
        ModerProcessor c;
        c.setRateAndBufferSizeDetails(48000.0, kBlock);
        c.prepareToPlay(48000.0, kBlock);
        unityLanes(c);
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
        unityLanes(c);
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
        c.setSlotSource(1, ModerProcessor::SourceKind::Wavetable, cycles);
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
        const float customPeak = play(c, 30);
        CHECK(customPeak > 0.0f, "custom table plays non-finite audio");
    }

    std::puts("sculpt editor on a table: moods reach every frame (scope ALL)");
    {
        ModerProcessor c;
        c.setRateAndBufferSizeDetails(48000.0, kBlock);
        c.prepareToPlay(48000.0, kBlock);
        setParam(c, params::slotId(1, 1, "type"), static_cast<float>(params::TypeWavetable));
        c.setSlotSource(1, ModerProcessor::SourceKind::Wavetable, cycles);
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

    std::puts("oscillators 2..8: own slots, sources and level");
    {
        ModerProcessor m;
        m.setRateAndBufferSizeDetails(48000.0, kBlock);
        m.prepareToPlay(48000.0, kBlock);
        const float one = play(m, 30);
        setParam(m, params::slotId(1, 0, "type"), params::TypeOff);
        CHECK(play(m, 30) == 0.0f, "all oscillators off but not silent");
        setParam(m, params::slotId(5, 0, "type"), params::TypeBasic);
        play(m, 30); // (the slot level fades in over the first note)
        const float five = play(m, 30);
        CHECK(std::abs(five - one) < 1e-3f, "osc 5 slot 1 (%g) should match osc 1 slot 1 (%g)", double(five), double(one));
        setParam(m, params::slotId(5, 0, "level"), 0.0f);
        play(m, 30); // (the level fades out)
        CHECK(play(m, 30) == 0.0f, "osc 5 slot level 0 not silent");
        setParam(m, params::slotId(5, 0, "level"), 1.0f);

        // A file source on osc 3 slot 8 is kept apart from osc 1 slot 8
        const int key = params::slotKey(3, 7);
        setParam(m, params::slotId(3, 7, "type"), params::TypeWaveform);
        m.setSlotSource(key, ModerProcessor::SourceKind::Waveform, cello);
        CHECK(waitFor(m, key, ModerProcessor::SourceKind::Waveform), "osc 3 source did not load");
        CHECK(m.slotSource(7, ModerProcessor::SourceKind::Waveform) == juce::File{}, "osc 1 slot 8 got osc 3's source");
    }

    std::puts("lanes: parameters reach the engine, curves survive the state");
    {
        ModerProcessor l;
        l.setRateAndBufferSizeDetails(48000.0, kBlock);
        l.prepareToPlay(48000.0, kBlock);
        const float dry = play(l, 30, 57);
        // Voice lane A1: a low-pass far below the note
        ensureFx(l, params::kVoicePath, 0, 0, params::KindFilter);
        setFx(l, params::kVoicePath, 0, 0, "cutoff", 20.0f);
        CHECK(play(l, 30, 57) < 0.1f * dry, "voice lane filter had no effect");
        // ... at mix 0 it is dry again
        setFx(l, params::kVoicePath, 0, 0, "mix", 0.0f);
        CHECK(std::abs(play(l, 30, 57) - dry) < 0.02f * dry, "mix 0 is not dry");
        removeFx(l, params::kVoicePath, 0, 0);

        // Osc 1 lane 1 insert 3: a shaper with a squashing curve
        ensureFx(l, 0, 0, 2, params::KindShaper);
        const std::vector<moder::CurvePoint> squash{{0.0f, 0.0f}, {0.5f, 0.5f}, {1.0f, 0.55f}};
        l.setInsertCurve(0, fxSlot(l, 0, 0, 2), squash);
        const float squashed = play(l, 30, 57);
        CHECK(squashed < 0.7f * dry, "shaper curve had no effect: %g vs %g", double(squashed), double(dry));

        juce::MemoryBlock saved;
        l.getStateInformation(saved);
        ModerProcessor r;
        r.setRateAndBufferSizeDetails(48000.0, kBlock);
        r.prepareToPlay(48000.0, kBlock);
        r.setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
        const auto back = r.insertCurve(0, fxSlot(r, 0, 0, 2));
        { // LFO pull curves survive the round trip too
            ModerProcessor::LfoPull pull{};
            moder::lfoPullBump(pull, 0.3, 0.7f, 0.08);
            ModerProcessor a;
            a.setLfoPull(5, pull);
            juce::MemoryBlock st;
            a.getStateInformation(st);
            ModerProcessor b;
            b.setStateInformation(st.getData(), static_cast<int>(st.getSize()));
            const auto got = b.lfoPull(5);
            for (size_t k = 0; k < pull.size(); ++k)
                CHECK(std::abs(got[k] - pull[k]) < 1e-3f, "LFO 6 pull point %zu differs after the round trip", k);
            CHECK(b.lfoPull(0) == ModerProcessor::LfoPull{}, "LFO 1 picked up a pull");
        }
        CHECK(back.size() == squash.size(), "curve has %zu points after the round trip", back.size());
        for (size_t i = 0; i < std::min(back.size(), squash.size()); ++i)
            CHECK(std::abs(back[i].x - squash[i].x) < 1e-3f && std::abs(back[i].y - squash[i].y) < 1e-3f, "point %zu differs", i);
        CHECK(std::abs(play(r, 30, 57) - squashed) < 1e-3f, "restored lanes sound different");
    }

    std::puts("modulation: global LFO -> bus volume / effects; route rules; effect removal clears its routes");
    {
        ModerProcessor m;
        m.prepareToPlay(48000.0, kBlock);
        const int lfo1 = static_cast<int>(moder::ModSource::Lfo1), env2 = static_cast<int>(moder::ModSource::Env2);
        const auto mainVol = params::busId(params::kMainBus, "volume");
        CHECK(m.modDestIsGlobal(mainVol) && !m.modDestIsGlobal(params::slotId(1, 0, "level")), "global destinations");
        CHECK(!m.modSourceIsGlobal(lfo1) && m.modSourceCanBeGlobal(lfo1) && !m.modSourceCanBeGlobal(env2)
                  && m.modSourceIsGlobal(static_cast<int>(moder::ModSource::Macro1)),
              "global sources");
        const int slot = m.addModRoute(lfo1, mainVol);
        CHECK(slot == 0 && !m.modRouteWorks(slot), "a voice LFO on main volume should not work");
        m.makeModSourceGlobal(lfo1);
        CHECK(m.modSourceIsGlobal(lfo1) && m.modRouteWorks(slot), "making LFO 1 global did not fix the route");
        setParam(m, params::modId(slot, "amt"), -1.0f);
        setParam(m, params::lfoId(1, "rate"), 6.0f);

        // A held note through main: the LFO swings main's volume (block peaks vary a lot), with no notes too
        juce::AudioBuffer<float> buffer(2, kBlock);
        juce::MidiBuffer on;
        on.addEvent(juce::MidiMessage::noteOn(1, 60, 1.0f), 0);
        m.processBlock(buffer, on);
        float lo = 1e9f, hi = 0.0f;
        for (int b = 0; b < 60; ++b) {
            juce::MidiBuffer none;
            m.processBlock(buffer, none);
            const float blockPeak = buffer.getMagnitude(0, 0, kBlock);
            CHECK(std::isfinite(blockPeak), "non-finite output");
            lo = std::min(lo, blockPeak);
            hi = std::max(hi, blockPeak);
        }
        CHECK(hi > 0.01f && lo < 0.5f * hi, "global LFO did not move main volume (%f..%f)", double(lo), double(hi));
        CHECK(std::abs(m.uiVoices().modOffset[0].load()) > 0.0f, "no display offset for the global route");

        // Bus effects: a route to an effect setting, gone with the effect
        const int place = m.addBusFx(params::kMainBus, moderfx::FxChorus);
        const int pool = m.busFxPoolSlot(params::kMainBus, place);
        const auto mixId = params::busFxDestId(pool, params::BusFxMix);
        CHECK(params::modDestById(mixId) != nullptr && m.modDestIsGlobal(mixId), "bus effect mix is not a global destination");
        const int fxSlot = m.addModRoute(lfo1, mixId);
        CHECK(fxSlot == 1 && m.modRouteWorks(fxSlot), "global LFO -> effect mix");
        for (int b = 0; b < 8; ++b) {
            juce::MidiBuffer none;
            m.processBlock(buffer, none);
            CHECK(std::isfinite(buffer.getMagnitude(0, 0, kBlock)), "non-finite with a modulated effect");
        }
        CHECK(m.modDestName(mixId).contains("Chorus"), "effect destination name: %s", m.modDestName(mixId).toRawUTF8());
        m.removeBusFx(params::kMainBus, place);
        CHECK(m.modDest(fxSlot).isEmpty(), "removing the effect left its route");

        // Per-voice sources never become global; switching back to Voice breaks the route again
        CHECK(m.addModRoute(env2, mainVol) == 1 && !m.modRouteWorks(1), "env 2 on main volume should not work");
        setParam(m, params::lfoId(1, "global"), 0.0f);
        CHECK(!m.modRouteWorks(slot), "voice LFO route still works");

        // State round trip keeps the switch
        setParam(m, params::lfoId(1, "global"), 1.0f);
        juce::MemoryBlock data;
        m.getStateInformation(data);
        ModerProcessor r;
        r.setStateInformation(data.getData(), static_cast<int>(data.getSize()));
        CHECK(r.modSourceIsGlobal(lfo1) && r.modRouteWorks(slot), "global LFO not restored");
    }

    std::puts("modulation: destinations match their knobs");
    {
        ModerProcessor m;
        int checked = 0;
        for (const auto& d : params::modDestinations()) {
            CHECK(params::modDestById(d.id) == &d, "%s: id not unique", d.id.toRawUTF8());
            if (d.isVirtual)
                continue;
            auto* param = dynamic_cast<juce::RangedAudioParameter*>(m.state().getParameter(d.id));
            int fxPath = 0, fxSlot = 0, fxField = 0;   // insert settings: their field template
            if (param == nullptr && params::parseFxId(d.id, fxPath, fxSlot, fxField))
                param = &m.insertField(fxField);
            int fmKey = 0, fmOp = 0, fmField = 0; // FM operator settings: theirs
            if (param == nullptr && params::parseFmOpId(d.id, fmKey, fmOp, fmField))
                param = &m.fmField(fmField);
            int busPool = 0, busKey = 0; // bus effect settings: plain 0..1
            const bool busFx = param == nullptr && params::parseBusFxId(d.id, busPool, busKey);
            CHECK(param != nullptr || busFx, "%s: no such parameter", d.id.toRawUTF8());
            if (param == nullptr && !busFx)
                continue;
            const juce::NormalisableRange<float> busFxRange{0.0f, 1.0f};
            const auto& range = busFx ? busFxRange : param->getNormalisableRange();
            const auto scale = moder::modScale(d.target.param);
            for (float u : {0.0f, 0.25f, 0.5f, 0.75f, 1.0f}) {
                const float knob = range.convertFrom0to1(u), engine = scale.fromNorm(u);
                CHECK(std::abs(knob - engine) <= 1e-3f * std::max(1.0f, std::abs(knob)), "%s at %.2f: knob %g, engine %g",
                      d.id.toRawUTF8(), double(u), double(knob), double(engine));
            }
            ++checked;
        }
        CHECK(checked > 1500, "only %d destinations", checked);
        CHECK(params::findModDest(params::oscId(2, "semi")) == params::modDestById(params::oscPitchId(2)), "Step knob is not osc pitch");
    }

    std::puts("inserts: add, move, remove; mod routes and automation follow them; state round trip");
    {
        ModerProcessor m;
        const int a = m.addInsert(0, 0, params::KindFilter), b = m.addInsert(0, 0, params::KindShaper);
        const int c = m.addInsert(0, 1, params::KindRing);
        CHECK(a >= 0 && b >= 0 && c >= 0, "add failed");
        CHECK((m.laneInserts(0, 0) == std::vector<int>{a, b}), "lane 1 order");
        m.moveInsert(0, b, 0, 0);
        CHECK((m.laneInserts(0, 0) == std::vector<int>{b, a}), "reorder within a lane");
        m.moveInsert(0, a, 1, 0);
        CHECK((m.laneInserts(0, 1) == std::vector<int>{a, c}) && (m.laneInserts(0, 0) == std::vector<int>{b}), "move to another lane");
        CHECK(m.insertLabel(0, a).startsWith("LP 24 (1)"), "label: %s", m.insertLabel(0, a).toRawUTF8());
        const auto cutoffId = params::fxId(0, a, "cutoff");
        CHECK(m.addModRoute(static_cast<int>(moder::ModSource::Lfo1), cutoffId) >= 0, "route to an insert");
        const int autoSlot = m.assignAutomation(cutoffId);
        CHECK(autoSlot == 0, "automation slot %d", autoSlot);
        CHECK(m.state().getParameter(params::autoId(0))->getName(64).contains("LP 24"), "automation slot not renamed: %s",
              m.state().getParameter(params::autoId(0))->getName(64).toRawUTF8());
        m.setInsertValue(0, a, params::FieldCutoff, 500.0f);
        juce::MemoryBlock blob;
        m.getStateInformation(blob);
        ModerProcessor r;
        r.setStateInformation(blob.getData(), static_cast<int>(blob.getSize()));
        CHECK((r.laneInserts(0, 1) == std::vector<int>{a, c}), "lanes not restored");
        CHECK(std::abs(r.insertValue(0, a, params::FieldCutoff) - 500.0f) < 1.0f, "insert value not restored");
        CHECK(r.automationSlotOf(cutoffId) == 0, "automation not restored");
        m.removeInsert(0, a);
        CHECK(m.automationSlotOf(cutoffId) < 0, "automation outlived its insert");
        bool routed = false;
        for (int s = 0; s < params::kNumModSlots; ++s)
            routed = routed || m.modDest(s) == cutoffId;
        CHECK(!routed, "mod route outlived its insert");
    }

    std::puts("modulation: routes reach the engine, survive the state; distortion / ring reach the engine");
    {
        ModerProcessor m;
        m.setRateAndBufferSizeDetails(48000.0, kBlock);
        m.prepareToPlay(48000.0, kBlock);
        const float full = play(m, 30, 57);
        setParam(m, params::slotId(1, 0, "level"), 0.0f);
        play(m, 30, 57); // (the level fades out)
        CHECK(play(m, 30, 57) == 0.0f, "slot level 0 not silent");
        // velocity -> osc 1 slot 1 level: back to full at velocity 1
        const int slot = m.addModRoute(static_cast<int>(moder::ModSource::Velocity), params::slotId(1, 0, "level"));
        CHECK(slot == 0, "first route went to slot %d", slot);
        CHECK(m.addModRoute(static_cast<int>(moder::ModSource::Velocity), params::slotId(1, 0, "level")) == 0, "duplicate route added");
        setParam(m, params::modId(0, "amt"), 1.0f);
        setParam(m, params::modId(0, "bipolar"), 0.0f);
        const float routed = play(m, 30, 57);
        CHECK(std::abs(routed - full) < 0.02f * full, "velocity -> level: %g, expected %g", double(routed), double(full));
        setParam(m, params::modId(0, "on"), 0.0f);
        CHECK(play(m, 30, 57) == 0.0f, "switched-off route still plays");
        setParam(m, params::modId(0, "on"), 1.0f);

        juce::MemoryBlock saved;
        m.getStateInformation(saved);
        ModerProcessor r;
        r.setRateAndBufferSizeDetails(48000.0, kBlock);
        r.prepareToPlay(48000.0, kBlock);
        r.setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
        CHECK(r.modDest(0) == params::slotId(1, 0, "level"), "destination not restored: '%s'", r.modDest(0).toRawUTF8());
        CHECK(std::abs(play(r, 30, 57) - routed) < 1e-3f, "restored route sounds different");
        r.clearModSlot(0);
        play(r, 30, 57);
        CHECK(play(r, 30, 57) == 0.0f, "cleared route still plays");

        ModerProcessor d;
        d.setRateAndBufferSizeDetails(48000.0, kBlock);
        d.prepareToPlay(48000.0, kBlock);
        unityLanes(d);
        const float clean = play(d, 30, 57);
        ensureFx(d, params::kVoicePath, 0, 0, params::KindDistortion);
        setFx(d, params::kVoicePath, 0, 0, "dist_mode", 1.0f); // Hard clip
        setFx(d, params::kVoicePath, 0, 0, "dist_drive", 36.0f);
        setFx(d, params::kVoicePath, 0, 0, "dist_out", -12.0f);
        const float clipped = play(d, 30, 57);
        CHECK(clipped > 0.05f && std::abs(clipped - clean) > 0.05f * clean, "distortion had no effect (%g vs %g)", double(clipped), double(clean));
        ensureFx(d, params::kVoicePath, 0, 0, params::KindRing);
        setFx(d, params::kVoicePath, 0, 0, "ring_mode", 2.0f);
        const float shifted = play(d, 30, 57);
        CHECK(shifted > 0.05f, "frequency shifter silent (%g)", double(shifted));
    }

    std::puts("buses: voice lanes into buses, bus effects, chain editing");
    {
        auto fresh = [] {
            auto proc = std::make_unique<ModerProcessor>();
            proc->setRateAndBufferSizeDetails(48000.0, kBlock);
            proc->prepareToPlay(48000.0, kBlock);
            return proc;
        };
        auto mainOnly = fresh();
        const float dry = play(*mainOnly, 30, 57);

        // Lane 1 into bus 1 (no effects, unity): the same as main; bus volume 0: silent
        auto routed = fresh();
        setParam(*routed, params::laneId(params::kVoicePath, 0, "out"), static_cast<float>(params::kLaneOutBus1));
        CHECK(routed->lanesIntoBus(0) == 1 && routed->lanesIntoBus(params::kMainBus) == 0b1110, "lane masks per bus wrong");
        const float viaBus = play(*routed, 30, 57);
        CHECK(std::abs(viaBus - dry) < 1e-3f, "bus at unity differs from main (%g vs %g)", double(viaBus), double(dry));
        setParam(*routed, params::busId(0, "volume"), 0.0f);
        play(*routed, 4, 57); // the gain ramps down over a block
        CHECK(play(*routed, 30, 57) < 1e-6f, "bus volume 0 still sounds");

        // Chain editing: packed, with moves and removal
        auto chain = fresh();
        CHECK(chain->addBusFx(1, moderfx::FxDelay) == 0 && chain->addBusFx(1, moderfx::FxChorus) == 1
                  && chain->addBusFx(1, moderfx::FxReverb) == 2, "bus effects not appended");
        chain->moveBusFx(1, 2, 0);
        CHECK(chain->busFxType(1, 0) == moderfx::FxReverb && chain->busFxType(1, 1) == moderfx::FxDelay
                  && chain->busFxType(1, 2) == moderfx::FxChorus, "move did not reorder");
        chain->removeBusFx(1, 1);
        CHECK(chain->busFxCount(1) == 2 && chain->busFxType(1, 1) == moderfx::FxChorus, "remove did not close the gap");
        CHECK(chain->busFxOn(1, 0), "added effect not on");
        // No per-bus limit: one bus takes more than four, until the shared pool is full
        CHECK(chain->addBusFx(1, moderfx::FxPhaser) == 2 && chain->addBusFx(1, moderfx::FxFlanger) == 3
                  && chain->addBusFx(1, moderfx::FxTremolo) == 4 && chain->busFxCount(1) == 5, "bus chain limited");
        int added = 5;
        while (chain->addBusFx(added % 2 == 0 ? 0 : params::kMainBus, moderfx::FxChorus) >= 0)
            ++added;
        CHECK(added == params::kBusFxPool && chain->addBusFx(2, moderfx::FxDelay) == -1, "pool size wrong (%d)", added);
        // Moving to another bus keeps the effect (and its settings)
        auto mover = fresh();
        mover->addBusFx(0, moderfx::FxDelay);
        mover->addBusFx(0, moderfx::FxReverb);
        mover->setBusFxValue(mover->busFxPoolSlot(0, 1), params::BusFxMix, 0.25f);
        CHECK(mover->moveBusFxToBus(0, 1, params::kMainBus, 0) == 0 && mover->busFxCount(0) == 1
                  && mover->busFxType(params::kMainBus, 0) == moderfx::FxReverb
                  && std::abs(mover->busFxValue(mover->busFxPoolSlot(params::kMainBus, 0), params::BusFxMix) - 0.25f) < 1e-6f,
              "move between buses lost the effect");
        // Host automation of a bus effect setting
        const auto dest = params::busFxDestId(mover->busFxPoolSlot(params::kMainBus, 0), params::BusFxP1);
        const int autoSlot = mover->assignAutomation(dest);
        CHECK(autoSlot >= 0 && mover->automationSlotOf(dest) == autoSlot, "bus effect not automatable");
        mover->removeBusFx(params::kMainBus, 0);
        CHECK(mover->automationSlotOf(dest) < 0, "removed bus effect kept its automation");

        // Main volume 0: silent
        auto quiet = fresh();
        setParam(*quiet, params::busId(params::kMainBus, "volume"), 0.0f);
        play(*quiet, 4, 57);
        CHECK(play(*quiet, 30, 57) < 1e-6f, "main volume 0 still sounds");

        // A reverb on bus 1 leaves a tail after the note; on main too (main runs last)
        auto tail = [&](ModerProcessor& proc) {
            juce::AudioBuffer<float> buffer(2, kBlock);
            for (int b = 0; b < 40; ++b) {
                juce::MidiBuffer midi;
                if (b == 0)
                    midi.addEvent(juce::MidiMessage::noteOn(1, 57, 1.0f), 0);
                if (b == 20)
                    midi.addEvent(juce::MidiMessage::noteOff(1, 57), 0);
                proc.processBlock(buffer, midi);
            }
            float late = 0.0f; // well after the amp release (the default release is short)
            for (int b = 0; b < 200; ++b) {
                juce::MidiBuffer none;
                proc.processBlock(buffer, none);
                if (b >= 150)
                    late = std::max(late, buffer.getMagnitude(0, kBlock));
            }
            return late;
        };
        auto plain = fresh();
        CHECK(tail(*plain) < 1e-5f, "no effects but a tail");
        auto verb = fresh();
        setParam(*verb, params::laneId(params::kVoicePath, 0, "out"), static_cast<float>(params::kLaneOutBus1 + 2)); // bus 3
        verb->addBusFx(2, moderfx::FxCosmos);
        CHECK(tail(*verb) > 1e-4f, "bus 3 reverb left no tail");
        CHECK(verb->getTailLengthSeconds() > 0.0, "tail length not reported");
        auto mainVerb = fresh();
        mainVerb->addBusFx(params::kMainBus, moderfx::FxCosmos);
        CHECK(tail(*mainVerb) > 1e-4f, "main reverb left no tail");
        auto shimmer = fresh();
        shimmer->addBusFx(params::kMainBus, moderfx::FxShimmer);
        CHECK(tail(*shimmer) > 1e-4f, "shimmer reverb left no tail");

        // State round trip keeps the routing and the chain
        juce::MemoryBlock saved;
        verb->getStateInformation(saved);
        auto back = fresh();
        back->setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
        CHECK(back->busFxType(2, 0) == moderfx::FxCosmos && back->lanesIntoBus(2) == 1, "buses not restored");

        // An older state (bus effects as host parameters) loads into the pool
        {
            auto legacy = fresh();
            juce::MemoryBlock blob;
            legacy->getStateInformation(blob);
            auto xml = juce::AudioProcessor::getXmlFromBinary(blob.getData(), static_cast<int>(blob.getSize()));
            auto tree = juce::ValueTree::fromXml(*xml);
            tree.removeChild(tree.getChildWithName("BUSFX"), nullptr);
            auto addParam = [&](const juce::String& id, float v) {
                juce::ValueTree node{"PARAM"};
                node.setProperty("id", id, nullptr);
                node.setProperty("value", v, nullptr);
                tree.appendChild(node, nullptr);
            };
            addParam(params::legacyBusFxId(1, 0, "type"), static_cast<float>(moderfx::FxDelay));
            addParam(params::legacyBusFxId(1, 0, "on"), 1.0f);
            addParam(params::legacyBusFxId(1, 0, "mix"), 0.3f);
            addParam(params::legacyBusFxId(1, 1, "type"), static_cast<float>(moderfx::FxChorus));
            juce::MemoryBlock old;
            juce::AudioProcessor::copyXmlToBinary(*tree.createXml(), old);
            auto loaded = fresh();
            loaded->setStateInformation(old.getData(), static_cast<int>(old.getSize()));
            CHECK(loaded->busFxCount(1) == 2 && loaded->busFxType(1, 0) == moderfx::FxDelay && loaded->busFxOn(1, 0)
                      && !loaded->busFxOn(1, 1) && loaded->busFxType(1, 1) == moderfx::FxChorus
                      && std::abs(loaded->busFxValue(loaded->busFxPoolSlot(1, 0), params::BusFxMix) - 0.3f) < 1e-6f,
                  "older bus effects not migrated");
        }
    }

    std::puts("mod sequencer patterns: edit, select by parameter and MIDI CC, state round trip");
    {
        ModerProcessor s;
        s.setRateAndBufferSizeDetails(48000.0, kBlock);
        s.prepareToPlay(48000.0, kBlock);
        CHECK(s.modSeqPattern(0, 5) == ModerProcessor::defaultModSeqPattern() && s.modSeqPatternIndex(0) == 0, "defaults");
        auto steps = ModerProcessor::defaultModSeqPattern();
        steps[3] = 0.25f;
        s.setModSeqPattern(0, 5, steps);
        s.setModSeqStep(2, 15, 0, 0.0f);
        CHECK(s.modSeqPattern(0, 5)[3] == 0.25f && s.modSeqPattern(0, 4) == ModerProcessor::defaultModSeqPattern(), "edit one pattern");
        steps.shapes[2] = moder::ModSeqShape::RampDown;
        steps.widths[2] = 0.5f;
        steps.curves[2] = 0.25f;
        s.setModSeqPattern(0, 5, steps);
        CHECK(s.modSeqPattern(0, 5) == steps, "shape, width, curve");

        s.selectModSeqPattern(1, 7);
        CHECK(s.modSeqPatternIndex(1) == 7, "select by parameter: %d", s.modSeqPatternIndex(1));

        // Mod Seq 1 listens on CC 20 by default; value 40 -> pattern 6 (index 5); other CCs leave it alone
        juce::AudioBuffer<float> buffer(2, kBlock);
        juce::MidiBuffer midi;
        midi.addEvent(juce::MidiMessage::controllerEvent(1, 20, 40), 0);
        midi.addEvent(juce::MidiMessage::controllerEvent(1, 30, 127), 1);
        s.processBlock(buffer, midi);
        CHECK(s.modSeqPatternIndex(0) == 5 && s.modSeqPatternIndex(2) == 0, "CC select: mod1 %d mod3 %d", s.modSeqPatternIndex(0),
              s.modSeqPatternIndex(2));
        CHECK(params::modSeqPatternFromCc(0) == 0 && params::modSeqPatternFromCc(7) == 0 && params::modSeqPatternFromCc(8) == 1
                  && params::modSeqPatternFromCc(127) == 15,
              "CC value mapping");
        setParam(s, params::modSeqId(3, "cc"), 0.0f); // off
        juce::MidiBuffer cc;
        cc.addEvent(juce::MidiMessage::controllerEvent(1, 22, 127), 0);
        s.processBlock(buffer, cc);
        CHECK(s.modSeqPatternIndex(2) == 0, "CC off is ignored");

        juce::MemoryBlock saved;
        s.getStateInformation(saved);
        ModerProcessor r;
        r.setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
        CHECK(r.modSeqPattern(0, 5) == s.modSeqPattern(0, 5) && r.modSeqPattern(2, 15)[0] == 0.0f
                  && r.modSeqPattern(1, 3) == ModerProcessor::defaultModSeqPattern() && r.modSeqPatternIndex(0) == 5,
              "patterns not restored");
    }

    std::puts("envelope sequencer: drawn patterns, sanitising, state round trip");
    {
        ModerProcessor s;
        s.setRateAndBufferSizeDetails(48000.0, kBlock);
        s.prepareToPlay(48000.0, kBlock);
        CHECK(s.envSeqPattern(2, 5) == ModerProcessor::defaultEnvSeqPattern() && s.envSeqPatternIndex(2) == 0, "env seq defaults");
        ModerProcessor::EnvSeqPattern shape{};
        shape.count = 4; // unsorted, first not at 0, values out of range: cleaned up
        shape.points[0] = {3.5f, 0.25f, 0.5f};
        shape.points[1] = {0.2f, 2.0f, -0.25f};
        shape.points[2] = {1.0f, 0.5f, 0.0f};
        shape.points[3] = {40.0f, 0.0f, 0.0f};
        s.setEnvSeqPattern(2, 5, shape);
        const auto got = s.envSeqPattern(2, 5);
        CHECK(got.count == 4 && got.points[0].x == 0.0f && got.points[0].y == 1.0f && got.points[2].x == 3.5f
                  && std::abs(moder::envSeqLength(got) - 40.0) < 1e-6,
              "env seq sanitised");

        juce::MemoryBlock saved;
        s.getStateInformation(saved);
        ModerProcessor r;
        r.setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
        CHECK(r.envSeqPattern(2, 5) == got && r.envSeqPattern(0, 0) == ModerProcessor::defaultEnvSeqPattern(),
              "env seq patterns not restored");
        CHECK(params::modSources.size() == static_cast<int>(moder::ModSource::Count), "source names");
    }

    std::puts("arp sequencer: patterns with rests, state round trip, keys pick the root, CC select");
    {
        ModerProcessor s;
        s.setRateAndBufferSizeDetails(48000.0, kBlock);
        s.prepareToPlay(48000.0, kBlock);
        CHECK(s.arpSeqPattern(1, 3) == ModerProcessor::defaultArpSeqPattern() && s.arpSeqPatternIndex(1) == 0, "seq defaults");
        auto steps = ModerProcessor::defaultArpSeqPattern();
        steps[0] = 7;
        steps[1] = moder::kArpSeqRest;
        steps[2] = -12;
        s.setArpSeqPattern(1, 3, steps);
        s.setArpSeqStep(0, 0, 4, 99); // out of range: a rest
        CHECK(s.arpSeqPattern(1, 3) == steps && moder::arpSeqIsRest(s.arpSeqPattern(0, 0)[4]), "seq edit");

        juce::MemoryBlock saved;
        s.getStateInformation(saved);
        ModerProcessor r;
        r.setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
        CHECK(r.arpSeqPattern(1, 3) == steps && r.arpSeqPattern(2, 0) == ModerProcessor::defaultArpSeqPattern(),
              "seq patterns not restored");

        // Off: a key plays as usual. On: the held key only sets the root, the sequencer plays (sound either way),
        // and nothing hangs after the key is released.
        juce::AudioBuffer<float> buffer(2, kBlock);
        auto run = [&](ModerProcessor& proc, juce::MidiBuffer events, int blocks) {
            float loudest = 0.0f;
            for (int b = 0; b < blocks; ++b) {
                buffer.clear();
                proc.processBlock(buffer, events);
                events.clear();
                loudest = std::max(loudest, buffer.getMagnitude(0, kBlock));
            }
            return loudest;
        };
        juce::MidiBuffer on;
        on.addEvent(juce::MidiMessage::noteOn(1, 60, 0.8f), 0);
        CHECK(run(s, on, 40) > 0.01f, "keys play while the sequencer runs");
        CHECK(s.uiVoices().arpSeqStep[0].load() >= 0, "playing step shown");
        juce::MidiBuffer off;
        off.addEvent(juce::MidiMessage::noteOff(1, 60), 0);
        run(s, off, 1);
        CHECK(s.uiVoices().arpSeqStep[0].load() == -1, "stops when the key is released");
        run(s, {}, 400); // the release tail
        CHECK(run(s, {}, 1) < 1e-4f, "no hanging notes after release");

        // Arp Seq 2 listens on CC 24 by default
        juce::MidiBuffer cc;
        cc.addEvent(juce::MidiMessage::controllerEvent(1, 24, 127), 0);
        s.processBlock(buffer, cc);
        CHECK(s.arpSeqPatternIndex(1) == 15 && s.arpSeqPatternIndex(0) == 0, "seq CC select: %d", s.arpSeqPatternIndex(1));
    }

    std::puts("factory patches: load, play, save -> load round trip, Init");
    {
        const auto patches = ModerProcessor::scanPatches(juce::File(MODER_TEST_PRESETS_DIR).getChildFile("Patches"));
        CHECK(patches.size() >= 50, "%d patches", static_cast<int>(patches.size()));
        auto s = std::make_unique<ModerProcessor>();
        s->setRateAndBufferSizeDetails(48000.0, kBlock);
        s->prepareToPlay(48000.0, kBlock);
        for (const auto& e : patches) {
            const auto label = (e.category + "/" + e.name).toStdString();
            CHECK(s->loadPatch(e.file), "%s does not load", label.c_str());
            CHECK(s->patchName() == e.name && s->patchCategory() == e.category, "%s: name / category %s / %s", label.c_str(),
                  s->patchCategory().toRawUTF8(), s->patchName().toRawUTF8());
            for (int i = 0; i < 300 && [&] {
                     for (int k = 0; k < params::kNumSlotKeys; ++k)
                         for (int kind = 0; kind < SourceManager::kNumKinds; ++kind)
                             if (s->slotStatus(k, static_cast<ModerProcessor::SourceKind>(kind)).loading)
                                 return true;
                     return false;
                 }(); ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                juce::AudioBuffer<float> b(2, kBlock);
                juce::MidiBuffer none;
                s->processBlock(b, none);
            }
            const float patchPeak = play(*s, 300, 60);
            CHECK(patchPeak > 1.0e-3f && patchPeak < 4.0f, "%s: peak %g", label.c_str(), double(patchPeak));
            const auto saved = s->createPatchXml(e.name, e.category);
            const auto original = juce::XmlDocument::parse(e.file);
            CHECK(saved != nullptr && original != nullptr &&
                      saved->getChildByName("MODER")->isEquivalentTo(original->getChildByName("MODER"), false),
                  "%s: saving again changes the patch", label.c_str());
        }
        s->loadInitPatch();
        CHECK(s->patchName() == "Init", "init name %s", s->patchName().toRawUTF8());
        const auto init = s->createPatchXml("Init", {});
        CHECK(init->getChildByName("MODER")->getNumChildElements() == 0, "Init patch stores %d children",
              init->getChildByName("MODER")->getNumChildElements());

        // Macro names: default "Macro N", travel with the patch, gone again on Init
        const int macroSrc = static_cast<int>(moder::macroModSource(2));
        CHECK(s->macroName(2) == "Macro 3" && !s->macroHasName(2) && s->modSourceName(macroSrc) == "Macro 3",
              "default macro name %s", s->macroName(2).toRawUTF8());
        s->setMacroName(2, "  Brightness ");
        CHECK(s->macroName(2) == "Brightness" && s->modSourceName(macroSrc) == "Brightness" && s->macroHasName(2),
              "renamed macro %s", s->modSourceName(macroSrc).toRawUTF8());
        CHECK(s->modSourceName(1) == "Env 1", "other sources keep their names");
        const auto named = s->createPatchXml("Named", {});
        s->loadInitPatch();
        CHECK(!s->macroHasName(2), "Init keeps a macro name");
        CHECK(s->loadPatchXml(*named) && s->macroName(2) == "Brightness", "macro name not restored from the patch (%s)",
              s->macroName(2).toRawUTF8());
        s->setMacroName(2, "Macro 3");
        CHECK(!s->macroHasName(2), "the default name is stored");
        s->setMacroName(2, juce::String::repeatedString("x", 60));
        CHECK(s->macroName(2).length() == params::kMacroNameMaxLength, "name not capped");
        s->setMacroName(2, {});
        CHECK(!s->macroHasName(2), "empty name kept");
    }

    if (failures == 0)
        std::puts("\nALL PLUGIN TESTS PASSED");
    else
        std::printf("\n%d FAILURE(S)\n", failures);
    return failures == 0 ? 0 : 1;
}
