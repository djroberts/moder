#pragma once

#include "Parameters.h"
#include "fx/Effects.h"

#include <juce_audio_processors/juce_audio_processors.h>

#include "SourceManager.h"
#include "moder/Dx7.h"
#include "moder/FmImport.h"
#include "moder/Sculpt.h"
#include "moder/ArpSeq.h"
#include "moder/Synth.h"

#include <optional>
#include <vector>

class ModerProcessor final : public juce::AudioProcessor {
public:
    using SourceKind = SourceManager::Kind;

    ModerProcessor();
    ~ModerProcessor() override;

    void prepareToPlay(double sampleRate, int samplesPerBlock) override;
    void releaseResources() override {}
    bool isBusesLayoutSupported(const BusesLayout& layouts) const override;
    void processBlock(juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    using AudioProcessor::processBlock;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override { return JucePlugin_Name; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override;

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return {}; }
    void changeProgramName(int, const juce::String&) override {}

    void getStateInformation(juce::MemoryBlock& destData) override;
    void setStateInformation(const void* data, int sizeInBytes) override;

    // Patches: presetRoot()/Patches/<Category>/<Name>.moderpatch, the sound as it differs from Init (no editor
    // view). See docs/PATCHES.md. Message thread.
    static constexpr const char* kPatchExtension = ".moderpatch";
    static juce::File patchRoot();
    struct PatchEntry { juce::String category, name; juce::File file; };
    static std::vector<PatchEntry> scanPatches(const juce::File& root = patchRoot()); // by category, then name
    bool loadPatch(const juce::File&);
    bool loadPatchXml(const juce::XmlElement&);
    std::unique_ptr<juce::XmlElement> createPatchXml(const juce::String& name, const juce::String& category,
                                                     const juce::String& description = {});
    bool savePatch(const juce::File&, const juce::String& name, const juce::String& category, const juce::String& description = {});
    void loadInitPatch();
    juce::String patchName() const;     // of the last loaded / saved patch ("Init" if none); kept in the session
    juce::String patchCategory() const;

    juce::AudioProcessorValueTreeState& state() { return apvts_; }
    // Editor view state (size, selected tabs): kept while the plugin lives, not saved in the state or presets.
    // Keys are the editor's; absent = its default.
    juce::NamedValueSet& viewState() { return viewState_; }

    // Generator sources (message thread). `slot` is a slot key across all oscillators (params::slotKey).
    static juce::File presetRoot();
    // presetRoot()/Wavetables, where the waveform / wavetable menus and file browser start.
    static juce::File wavetableRoot();
    // presetRoot()/Multisamples, where the multisample (.sfz) menu and file browser start.
    static juce::File multisampleRoot();
    // presetRoot()/OneShots: single-sound .sfz one-shots (WaveChain steps, ideas); offered beside the multisamples.
    static juce::File oneShotRoot();
    // The state property holding a slot's file for `kind`.
    static juce::Identifier pathProperty(int slot, SourceKind kind);
    void setSlotSource(int slot, SourceKind kind, const juce::File& file);
    juce::File slotSource(int slot, SourceKind kind) const;
    SourceManager::Status slotStatus(int slot, SourceKind kind) const { return sources_.status(slot, kind); }

    // The spectrally baked copy of a slot's source, when it has spectral stages and the bake is ready. Message thread.
    std::shared_ptr<const moder::Wavetable> slotBakedForDisplay(int slot) const;
    // Starts any pending background bakes now (normally a 30 Hz message-thread timer does this).
    void pollBakes() { updateWarpBakes(); }

    // Custom (sculpted) waves. The stored cycle is the "base"; mood sliders are applied on top of it when
    // the table is built. All message thread.
    // The stored frames: one 2048-sample cycle each (peak 1), empty if none stored.
    std::vector<std::vector<float>> customFrames(int slot) const;
    void setCustomFrames(int slot, const std::vector<std::vector<float>>& frames);
    int customFrameCount(int slot) const { return static_cast<int>(custom_[static_cast<size_t>(slot)].base.size()); }
    // Which frame the mood sliders apply to: -1 = every frame, otherwise just that one.
    void setCustomMoodScope(int slot, int frame) { custom_[static_cast<size_t>(slot)].moodScope = frame; }
    moder::Moods customMoods(int slot) const;
    void resetCustomMoods(int slot);
    // Temporarily plays `h` instead of the slot's wave (hovering a candidate); nullptr goes back.
    void setCustomPreview(int slot, const std::vector<moder::Harmonics>* frames);
    // Turns what the slot plays now into an editable Custom wave and switches the slot to Custom.
    void sculptFromSource(int slot);

    // The table a slot currently plays (per its type parameter), for displays. Message thread.
    std::shared_ptr<const moder::Wavetable> slotTableForDisplay(int slot) const;
    // The slot's loaded multisample (null unless it's a Multisample slot with one loaded).
    std::shared_ptr<const moder::Multisample> slotMultisampleForDisplay(int slot) const;
    // The slot's analysed spectral source (null unless it's a Spectral slot with one loaded).
    std::shared_ptr<const moder::SpectralSource> slotSpectralForDisplay(int slot) const;

    // Spectral slots: scan and lens settings (params::SpectralField / LensField, plain values in the fields' ranges).
    // Not host parameters; saved in the state. Reads from any thread, writes from the message thread.
    float spectralValue(int slot, int field) const;
    void setSpectralValue(int slot, int field, float value);
    float lensValue(int slot, int lens, int field) const;
    void setLensValue(int slot, int lens, int field, float value);
    moder::SpectralSettings spectralSettings(int slot) const;
    // Painted effects (message thread): the slot's paint, made on first use when `create` (else null if none yet).
    // Stays allocated while the processor lives, so the audio thread may keep its pointer.
    moder::SpectralPaint* spectralPaint(int slot, bool create);
    void resetSpectral(int slot); // every setting back to its default, lenses off

    // WaveChain slots: the sources (stored paths, see storedPath), play settings (params::ChainField) and steps
    // (params::StepField, plain values in the fields' ranges). Not host parameters; saved in the state.
    // Values: reads from any thread, writes from the message thread. Sources and step edits: message thread.
    float chainValue(int slot, int field) const;
    void setChainValue(int slot, int field, float value);
    float stepValue(int slot, int step, int field) const;
    void setStepValue(int slot, int step, int field, float value);
    moder::WaveChainSettings waveChainSettings(int slot) const;
    juce::StringArray waveChainSources(int slot) const;
    int addWaveChainSource(int slot, const juce::File& file);  // its index, or -1 if the chain has kMaxWaveChainSources
    void replaceWaveChainSource(int slot, int index, const juce::File& file);
    void removeWaveChainSource(int slot, int index);           // its steps become rests, later sources move down one
    void insertWaveChainStep(int slot, int at);                // a copy of the step before it (or the first), if not full
    void removeWaveChainStep(int slot, int at);                // keeps at least one step
    void moveWaveChainStep(int slot, int from, int to);
    void resetWaveChain(int slot);                             // no sources, one step, default settings
    // Plays step `step` on its own, dry (key-tracked: as C4; fixed: its own note); step -1 stops. Message thread.
    void auditionWaveChainStep(int slot, int step);
    // Whether a chain source file plays as an oscillator (a wavetable folder, or a single cycle / wavetable .wav under
    // wavetableRoot()) rather than as a sample.
    static bool isWaveChainOscillator(const juce::File& file);
    // The slot's loaded chain (null unless it's a WaveChain slot with sources loaded).
    std::shared_ptr<const moder::WaveChain> slotWaveChainForDisplay(int slot) const;

    // Granular slots: the cloud settings (params::GranularField, plain values in the fields' ranges). Not host
    // parameters; saved in the state. Reads from any thread, writes from the message thread.
    float granularValue(int slot, int field) const;
    void setGranularValue(int slot, int field, float value);
    moder::GranularSettings granularSettings(int slot) const;
    void resetGranular(int slot); // every setting back to its default
    // The slot's loaded source (null unless it's a Granular slot with one loaded).
    std::shared_ptr<const moder::GranularSource> slotGranularForDisplay(int slot) const;

    // VCO64 slots: the table (params::Vco64TableField, plain values). Not host parameters; saved in the state.
    // Reads from any thread, writes from the message thread.
    float vco64TableValue(int slot, int field) const;
    void setVco64TableValue(int slot, int field, float value);
    void readVco64Table(int slot, moder::Vco64Settings& into) const;
    void resetVco64Table(int slot);

    // Phase distortion slots: the voice (params::PdField, in the voice's own units). Not host parameters (Warp is);
    // saved in the state. Reads from any thread, writes from the message thread.
    float pdValue(int slot, int field) const;
    void setPdValue(int slot, int field, float value);
    moder::PdSettings pdSettings(int slot) const;
    void setPdSettings(int slot, const moder::PdSettings&); // every field (the name stays)
    void resetPd(int slot);                                 // the init voice, no name
    // Loads an imported voice (message thread): its settings and name; with `fitAmpEnvelope` the oscillator's amp
    // envelope is opened up (no attack, full sustain, a release as long as the voice's DCA release) so the voice's own
    // DCA shapes the sound.
    void loadPdVoice(int slot, const moder::PdSettings&, const juce::String& name, bool fitAmpEnvelope);
    juce::String pdVoiceName(int slot) const { return pdNames_[static_cast<size_t>(slot)]; }
    void setPdVoiceName(int slot, const juce::String& name) { pdNames_[static_cast<size_t>(slot)] = name; }

    // Multisample slots: the zone map the slot plays, saved in the state (an .sfz is only read into one). Sample paths
    // are as stored ("@presets/..." or absolute; see storedPath / resolveStoredPath). nullopt: the slot has none.
    std::optional<moder::SampleMap> zoneMap(int slot) const;
    // Message thread. Replaces the slot's map and rebuilds what it plays (playing notes carry on if the zone count stays).
    void setZoneMap(int slot, const moder::SampleMap& map);
    // A file as the state stores it: "@presets/<relative>" inside presetRoot(), else its full path.
    static juce::String storedPath(const juce::File& file);
    static juce::File resolveStoredPath(const juce::String& stored);

    // A map sample's audio (stored path), decoded once and shared with the slots. Message thread; null if unreadable.
    std::shared_ptr<const moder::SampleBuffer> sampleBuffer(const juce::String& stored, std::string& error);
    // The velocity a key is held at (MIDI input and the editor's audition), 0 when it's up. Any thread.
    int heldVelocity(int key) const noexcept { return heldVelocity_[static_cast<size_t>(key & 127)].load(std::memory_order_relaxed); }

    // Where a Multisample slot's voices are in their samples (see moder::SamplePlayheads::positions). Any thread.
    const moder::SamplePlayheads& playheads(int slot) const noexcept { return playheads_[static_cast<size_t>(slot)]; }

    // Notes played from the editor (zone editor audition) join the MIDI input; it also tracks held keys.
    juce::MidiKeyboardState& keyboardState() noexcept { return keyboardState_; }
    // The analog model table a Basic slot plays (nullptr = ideal / not a Basic slot). Message thread.
    const moder::AnalogTable* slotAnalogForDisplay(int slot) const;

    // FM slots: the algorithm and operator settings (not host parameters; saved in the state). `slot` is a slot
    // key, op 0..params::kNumFmOps-1, field a params::FmField. Values are plain (ratio steps, ms, 0..1 ...), as
    // the field templates' ranges. Reads from any thread, writes from the message thread.
    float fmValue(int slot, int op, int field) const;
    void setFmValue(int slot, int op, int field, float value);
    // Routing: how much operator `from` modulates operator `to` (0..1; to == from: self-feedback), and with
    // from == params::kFmOut how much of `to` is heard.
    float fmRoute(int slot, int to, int from) const;
    void setFmRoute(int slot, int to, int from, float amount);
    // Fills the routing from a classic algorithm (0..params::kNumFmAlgorithms-1), or clears it to operator 1 alone (-1).
    void applyFmPreset(int slot, int algorithm);
    // Range, default, value text of an operator setting (an unregistered parameter used as a template).
    juce::RangedAudioParameter& fmField(int field) const { return *fmTemplates_[static_cast<size_t>(field)]; }
    // A new FM slot's value (the template default).
    float fmDefault(int op, int field) const;
    // Everything the engine gets for an FM slot (store and host parameters), for displays.
    moder::FmSettings fmSettings(int slot) const;
    // Voice-wide FM settings (params::FmVoiceField): DX7 mode, its pitch envelope, LFO and transpose. Threads as fmValue.
    float fmVoiceValue(int slot, int field) const;
    void setFmVoiceValue(int slot, int field, float value);
    juce::RangedAudioParameter& fmVoiceField(int field) const { return *fmVoiceTemplates_[static_cast<size_t>(field)]; }
    float fmVoiceDefault(int field) const;
    bool fmIsDx(int slot) const { return fmVoiceValue(slot, params::FmvDx) > 0.5f; }

    // DX7 voices (message thread). Loading replaces the slot's operators, routing and voice settings with the
    // voice (DX7 mode on, Amount / Feedback at 100 %); with `fitAmpEnvelope` the oscillator's amp envelope is
    // opened up (instant attack, full sustain, a release as long as the voice's) so it doesn't cut the voice short.
    void loadDxVoice(int slot, const moder::dx7::VoiceData& voice, const juce::String& source, bool fitAmpEnvelope);
    // Chip patches (4-op / 2-op): voice mode on the patch's own engine model, its registers in the chip fields; the
    // classic fields get the patch's 6-op approximation, so switching the model to 6-op Classic plays that.
    void loadChipVoice(int slot, const moder::fmimport::ChipPatch& patch, const juce::String& source, bool fitAmpEnvelope);
    // The voice mode engine model (params::fmModels order). Classic <-> chip keeps each side's own fields (a classic
    // voice's chip fields are filled at load); chip <-> chip converts the registers between the models' scales.
    moder::FmChipModel fmModel(int slot) const {
        return static_cast<moder::FmChipModel>(juce::jlimit(0, 3, juce::roundToInt(fmVoiceValue(slot, params::FmvModel))));
    }
    void setFmModel(int slot, moder::FmChipModel model);
    void setChipFields(int slot, int op, const moder::FmOperator::Chip&);
    moder::FmOperator::Chip chipFields(int slot, int op) const;
    // Leaves DX7 mode (the routing and ratios stay; levels and envelopes go back to moder's own).
    void leaveDxMode(int slot);
    // The loaded DX7 voice's name and where it came from (empty when none / edited away from DX7 mode).
    juce::String fmVoiceName(int slot) const { return fmNames_[static_cast<size_t>(slot)].name; }
    juce::String fmVoiceSource(int slot) const { return fmNames_[static_cast<size_t>(slot)].source; }
    // Everything a DX7 load touches, to put back (auditioning in the browser, then Cancel).
    struct FmSnapshot {
        std::array<std::array<float, params::kNumFmOps + 1>, params::kNumFmOps> route{};
        std::array<std::array<float, params::kNumFmFields>, params::kNumFmOps> v{};
        std::array<float, params::kNumFmVoiceFields> voice{};
        float amount = 1.0f, feedback = 1.0f;
        juce::String name, source;
        int ampEnv = -1;                          // the envelope that was fitted (-1 = none)
        std::array<float, 5> envValues{};         // its attack, hold, decay, sustain, release
    };
    FmSnapshot captureFm(int slot) const;
    void restoreFm(int slot, const FmSnapshot&);

    // Inserts (message thread). Path params::kVoicePath (the only one) = voice. A path's inserts sit in
    // a pool of params::kInsertsPerPath slots; a slot keeps its identity (ids, mod routes, automation) while
    // the insert is moved. Values are plain (Hz, dB, choice index), as the field templates' ranges.
    std::vector<int> laneInserts(int path, int lane) const;     // pool slots, in order
    int insertLane(int path, int slot) const;                    // -1 = slot unused
    int insertKind(int path, int slot) const;
    int addInsert(int path, int lane, int kind, int index = -1); // the new slot, -1 when the pool is full
    void removeInsert(int path, int slot);                       // (also drops its mod routes and automation)
    void moveInsert(int path, int slot, int lane, int index);    // index in the target lane, -1 = the end
    float insertValue(int path, int slot, int field) const;
    void setInsertValue(int path, int slot, int field, float value);
    void insertGesture(int path, int slot, int field, bool starting); // wraps host gestures when automated
    // Range, default, value text and choices of a field (an unregistered parameter used as a template).
    juce::RangedAudioParameter& insertField(int field) const { return *fieldTemplates_[static_cast<size_t>(field)]; }
    juce::String insertLabel(int path, int slot) const;         // "LP 24 (1)": its type, then its place in the lane
    // A destination's display name (inserts by their current label), e.g. "Osc 1 Lane 1 LP 24 (1) Cutoff".
    juce::String modDestName(const juce::String& destId) const;
    // A shaper insert's curve. Message thread.
    std::vector<moder::CurvePoint> insertCurve(int path, int slot) const;

    // Bus effects (message thread). Bus 0..2 = bus 1..3, params::kMainBus = main. A bus's chain is a list of
    // pool slots (params::kBusFxPool, shared by all buses); `slot` here is the place in the chain.
    std::vector<int> busFxChain(int bus) const;      // pool slots, in order
    int busFxCount(int bus) const { return static_cast<int>(busFxChain(bus).size()); }
    int busFxPoolSlot(int bus, int slot) const;      // -1 = no such effect
    int busFxType(int bus, int slot) const;
    bool busFxOn(int bus, int slot) const;
    void setBusFxOn(int bus, int slot, bool on);
    int addBusFx(int bus, int type);                 // the new place in the chain, -1 when the pool is full
    void setBusFxType(int bus, int slot, int type);  // starts the effect from its defaults, switched on
    void removeBusFx(int bus, int slot);             // (also drops its automation)
    void moveBusFx(int bus, int from, int to);       // within the chain (the others shift)
    int moveBusFxToBus(int fromBus, int from, int toBus, int index); // index -1 = the end; the new place, -1 if none
    float busFxReductionDb(int bus, int slot) const noexcept;
    // A pool slot's settings (params::BusFxKey; plain values: mode index, mix and p1..p5 0..1, on 0/1).
    float busFxValue(int pool, int key) const;
    void setBusFxValue(int pool, int key, float value);
    void busFxGesture(int pool, int key, bool starting); // wraps host gestures when automated
    // Lanes of the voice path that end in a bus (0..2) or main (params::kMainBus): bit per lane.
    int lanesIntoBus(int bus) const;
    // Plugin output pair 0..3 (out 1/2 .. 7/8): whether the host has it enabled (pair 0 always).
    bool outputPairActive(int pair) const;
    void setInsertCurve(int path, int slot, const std::vector<moder::CurvePoint>& points);

    // Host automation slots (auto1..auto16): each drives one insert setting and takes its name in the host.
    int automationSlotOf(const juce::String& fxDestId) const;  // -1 = not automated
    int assignAutomation(const juce::String& fxDestId);        // the slot, -1 when all are taken
    void clearAutomation(int slot);

    // Modulation matrix destinations (message thread): the destination id of slot 0..kNumModSlots-1
    // (a knob's parameter id, see params::modDestinations()), empty = none.
    juce::String modDest(int slot) const;
    void setModDest(int slot, const juce::String& id);

    // Global modulation (message thread; see moder::sourceIsGlobal): whether a source (params::modSources index)
    // has one value for the whole synth now, whether it can be switched to that (an LFO to Global, a mod / envelope
    // sequencer to Free), and the switch (a host gesture). A destination id is global when it sits after the voices
    // (bus volume / pan / effects) or is a global LFO's rate / amount; such a route needs a global source.
    bool modSourceIsGlobal(int source) const;
    bool modSourceCanBeGlobal(int source) const;
    void makeModSourceGlobal(int source);
    bool modDestIsGlobal(const juce::String& destId) const;
    bool modRouteWorks(int slot) const;                    // false: a per-voice source on a global destination
    juce::String modSourceGlobalAction(int source) const;  // what makeModSourceGlobal does, for menus / hints

    // Macro names (macro 0..kNumMacros-1, message thread): a state property per macro ("macro1_name"; absent =
    // "Macro N"), saved with the patch. Host parameter names stay "Macro N".
    juce::String macroName(int macro) const;
    bool macroHasName(int macro) const;
    void setMacroName(int macro, const juce::String& name); // empty: back to "Macro N"
    // A source's display name (params::modSources index): params::modSources, with the macros' own names.
    juce::String modSourceName(int source) const;

    // An LFO's pull curve (moder::LfoSettings::pull), saved in the state; lfo 0..
    using LfoPull = std::array<float, moder::kLfoPullPoints>;
    LfoPull lfoPull(int lfo) const;
    void setLfoPull(int lfo, const LfoPull& pull);

    // Mod sequencer patterns (modSeq 0.., pattern 0..params::kModSeqPatterns-1), saved in the state. Reads are
    // safe from any thread; writes and selectModSeqPattern belong to the message thread. A MIDI CC
    // (the modSeqN_cc parameter) also selects the pattern, see params::modSeqPatternFromCc.
    using ModSeqPattern = moder::ModSeqPattern; // levels, shapes, widths, curves
    static ModSeqPattern defaultModSeqPattern();
    ModSeqPattern modSeqPattern(int modSeq, int pattern) const;
    void setModSeqPattern(int modSeq, int pattern, const ModSeqPattern& steps);
    void setModSeqStep(int modSeq, int pattern, int step, float value);
    int modSeqPatternIndex(int modSeq) const; // the playing (and edited) pattern
    void selectModSeqPattern(int modSeq, int pattern);

    // Arp sequencer patterns (arpSeq 0.., pattern 0..params::kArpSeqPatterns-1): semitones from the root or
    // moder::kArpSeqRest per step, saved in the state. Threading as the mod sequencer patterns.
    using ArpSeqPattern = std::array<int, moder::kArpSeqMaxSteps>;
    static ArpSeqPattern defaultArpSeqPattern();
    ArpSeqPattern arpSeqPattern(int arpSeq, int pattern) const;
    void setArpSeqPattern(int arpSeq, int pattern, const ArpSeqPattern& steps);
    void setArpSeqStep(int arpSeq, int pattern, int step, int value);
    int arpSeqPatternIndex(int arpSeq) const; // the playing (and edited) pattern
    void selectArpSeqPattern(int arpSeq, int pattern);

    // Envelope sequencer patterns (envSeq 0.., pattern 0..params::kEnvSeqPatterns-1): a drawing, saved in the
    // state. Threading as the mod sequencer patterns.
    using EnvSeqPattern = moder::EnvSeqShape;
    static EnvSeqPattern defaultEnvSeqPattern();
    static EnvSeqPattern sanitisedEnvSeq(const EnvSeqPattern&); // sorted, clamped, at least 2 points, first at 0
    EnvSeqPattern envSeqPattern(int envSeq, int pattern) const;
    void setEnvSeqPattern(int envSeq, int pattern, const EnvSeqPattern& shape);
    int envSeqPatternIndex(int envSeq) const; // the playing (and edited) pattern
    void selectEnvSeqPattern(int envSeq, int pattern);
    // Routes `source` (params::modSources index) to a destination: an existing route is kept, otherwise the
    // first free slot gets it (amount 50 %, the source's natural polarity). Returns the slot, -1 if full.
    int addModRoute(int source, const juce::String& destId);
    void clearModSlot(int slot);

    // Per-voice envelope / LFO positions and live modulation for displays (written by the audio thread).
    struct UiVoices {
        static constexpr int kVoices = moder::Synth::kMaxVoices;
        std::array<std::array<std::atomic<float>, kVoices>, moder::kNumEnvelopes> envPos{}; // -1 idle (Voice::envelopePosition)
        std::array<std::array<std::atomic<float>, kVoices>, moder::kNumLfos> lfoPhase{};   // -1 idle
        std::array<std::atomic<std::uint64_t>, kVoices> age{};                              // note-on order
        // The phase distortion slot an editor watches (-1 none; see watchPd) and its running envelopes per voice:
        // [line * 3 + dco / dcw / dca] the step (+100 once released; -1 idle), [6 + same] the level (0..99)
        std::atomic<int> pdWatch{-1};
        std::array<std::array<std::atomic<float>, 12>, kVoices> pdLive{};
        std::array<std::atomic<float>, moder::kNumLfos> lfoValue{};     // the newest voice's LFO output
        std::array<std::atomic<float>, moder::kNumLfos> newestLfoPhase{}; // -1 no voice
        std::array<std::atomic<float>, moder::kNumModSeqs> modSeqPhase{};       // pattern phase for the playhead, -1 none
        std::array<std::atomic<int>, moder::kNumArpSeqs> arpSeqStep{};          // the step a sequencer plays, -1 none
        std::array<std::atomic<float>, moder::kNumEnvSeqs> envSeqPos{};        // position in the drawing (units), -1 none
        std::array<std::atomic<float>, moder::kMaxModRoutes> modOffset{}; // per matrix slot: its destination's
                                                                          // offset in the newest voice
        std::array<std::array<std::atomic<float>, moder::kNumLanes>, moder::kNumPaths> lanePeak{}; // held peak over all voices
        // Output meters (held peaks, decaying): each voice lane's left / right (loudest voice, after its volume
        // and pan) and each bus's (bus 1..3 after their volume and pan; main = the plugin's main output)
        std::array<std::array<std::array<std::atomic<float>, 2>, moder::kNumLanes>, moder::kNumPaths> laneLevel{};
        std::array<std::array<std::atomic<float>, 2>, params::kNumFxBuses> busLevel{};

        // Positions of the `count` most recently started sounding voices, -1 for the rest.
        void newest(std::array<float, kVoices>& pos, int count, int env = 0) const;
        void newestLfo(std::array<float, kVoices>& phases, int count, int lfo) const;
    };
    const UiVoices& uiVoices() const noexcept { return uiVoices_; }
    void watchPd(int slot) noexcept { uiVoices_.pdWatch.store(slot, std::memory_order_relaxed); } // -1: none

private:
    struct SlotParams {
        std::atomic<float>* type = nullptr;
        std::atomic<float>* lanes = nullptr; // voice lanes fed (bit mask)
        std::array<std::atomic<float>*, moder::kNumLanes> sends{}; // send level per lane
        std::atomic<float>* shape = nullptr;
        std::atomic<float>* index = nullptr;
        std::atomic<float>* level = nullptr;
        std::atomic<float>* model = nullptr;
        std::atomic<float>* pan = nullptr;
        std::atomic<float>* octave = nullptr;
        std::atomic<float>* semitones = nullptr;
        std::atomic<float>* phase = nullptr;
        std::atomic<float>* width = nullptr;
        std::atomic<float>* unison = nullptr;
        std::atomic<float>* detune = nullptr;
        std::atomic<float>* blend = nullptr;
        std::atomic<float>* spread = nullptr;
        std::atomic<float>* stackOn = nullptr;
        std::atomic<float>* stack = nullptr;
        std::atomic<float>* stackInterval = nullptr;
        std::atomic<float>* stackDirection = nullptr;
        std::atomic<float>* stackAssign = nullptr;
        std::atomic<float>* detuneCurve = nullptr;
        std::atomic<float>* phaseRand = nullptr;
        std::array<std::atomic<float>*, moder::kNumWarpStages> warpMode{}, warpAmount{}, warpSecond{}, warpSource{};
        std::atomic<float>* oversample = nullptr;
        std::atomic<float>* noiseType = nullptr;
        std::atomic<float>* noiseTone = nullptr;
        std::atomic<float>* noiseKeyTrack = nullptr;
        std::atomic<float>* fmAmount = nullptr;
        std::atomic<float>* fmFeedback = nullptr;
        std::atomic<float>* vcoWave = nullptr;      // VCO64: params::vco64Waves index
        std::atomic<float>* vcoRing = nullptr;      // VCO64: ring modulation on
        std::atomic<float>* vcoRingSemis = nullptr; // VCO64: ring accumulator interval
        std::atomic<float>* vcoRingMode = nullptr;  // VCO64: params::vco64RingModes index
        std::atomic<float>* vcoRingHz = nullptr;    // VCO64: Fixed ring frequency
        std::atomic<float>* vcoVoices = nullptr;    // VCO64: unison voices 1..3
        std::atomic<float>* vcoDetune = nullptr;    // VCO64: unison detune 0..1 semitone
        std::atomic<float>* vcoArp = nullptr;       // VCO64: params::vco64ArpModes index
        std::atomic<float>* vcoArpSpeed = nullptr;  // VCO64: arp speed 0..1
        std::atomic<float>* physExciter = nullptr;  // Physical: params::physExciters index
        std::atomic<float>* physResonator = nullptr; // Physical: params::physResonators index
        std::atomic<float>* physDecay = nullptr;    // Physical macros, 0..1
        std::atomic<float>* physTone = nullptr;
        std::atomic<float>* physPosition = nullptr;
        std::atomic<float>* physMaterial = nullptr;
        std::atomic<float>* physForce = nullptr;
        std::atomic<float>* physBody = nullptr;
        std::atomic<float>* physTension = nullptr;
        std::atomic<float>* physSpread = nullptr;
        std::atomic<float>* physBridge = nullptr;  // params::physBridges index
        std::atomic<float>* physCourses = nullptr; // 1..3
        std::atomic<float>* pdWarp = nullptr;      // Phase distortion: DCW offset -1..1
    };

    // The FM slots' own store (see fmValue), by slot key.
    struct FmStore {
        std::array<std::array<std::atomic<float>, params::kNumFmOps + 1>, params::kNumFmOps> route{}; // [to][from | kFmOut]
        std::array<std::array<std::atomic<float>, params::kNumFmFields>, params::kNumFmOps> v{};
        std::array<std::atomic<float>, params::kNumFmVoiceFields> voice{};
    };
    std::array<FmStore, SourceManager::kNumSlots> fm_{};
    struct FmNames {
        juce::String name, source;
    };
    std::array<FmNames, SourceManager::kNumSlots> fmNames_{}; // message thread
    std::vector<std::unique_ptr<juce::RangedAudioParameter>> fmTemplates_, fmVoiceTemplates_;
    static std::vector<std::unique_ptr<juce::RangedAudioParameter>> makeFmFieldTemplates();
    static std::vector<std::unique_ptr<juce::RangedAudioParameter>> makeFmVoiceTemplates();
    static constexpr const char* kEnvStages[5] = {"attack", "hold", "decay", "sustain", "release"};
    void clearFm();
    void saveFmToState();
    void loadFmFromState();
    void readFm(int slot, moder::FmSettings& out) const;

    // The spectral slots' own store (see spectralValue), by slot key.
    struct SpectralStore {
        std::array<std::atomic<float>, params::kNumSpectralFields> v{};
        std::array<std::array<std::atomic<float>, params::kNumLensFields>, moder::kNumSpectralLenses> lens{};
    };
    std::array<SpectralStore, SourceManager::kNumSlots> spectral_{};
    std::array<moder::SpectralSettings, SourceManager::kNumSlots> spectralLive_{}; // audio thread: what the slots play
    std::array<std::unique_ptr<moder::SpectralPaint>, SourceManager::kNumSlots> paintStore_{};    // message thread
    std::array<std::atomic<const moder::SpectralPaint*>, SourceManager::kNumSlots> paint_{};      // what the audio thread reads
    void clearSpectral();
    void saveSpectralToState();
    void loadSpectralFromState();
    void requestSpectralSource(int slot);

    // The granular slots' own store (see granularValue), by slot key.
    // (on the heap, as the chain store: the processor is already large, and hosts / tests may keep it on the stack)
    using GranularStore = std::array<std::array<std::atomic<float>, params::kNumGranularFields>, SourceManager::kNumSlots>;
    std::unique_ptr<GranularStore> granular_ = std::make_unique<GranularStore>();
    std::unique_ptr<std::array<moder::GranularSettings, SourceManager::kNumSlots>> granularLive_ =
        std::make_unique<std::array<moder::GranularSettings, SourceManager::kNumSlots>>(); // audio thread: what the slots play
    using Vco64TableStore = std::array<std::array<std::atomic<float>, params::kNumVco64TableFields>, SourceManager::kNumSlots>;
    std::unique_ptr<Vco64TableStore> vco64Table_ = std::make_unique<Vco64TableStore>();
    void clearVco64Tables();
    void saveVco64TablesToState();
    void loadVco64TablesFromState();
    using PdStore = std::array<std::array<std::atomic<float>, params::kNumPdFields>, SourceManager::kNumSlots>;
    std::unique_ptr<PdStore> pd_ = std::make_unique<PdStore>();
    std::array<juce::String, SourceManager::kNumSlots> pdNames_{}; // message thread
    void clearPd();
    void savePdToState();
    void loadPdFromState();
    void clearGranular();
    void saveGranularToState();
    void loadGranularFromState();
    void requestGranularSource(int slot);

    // The WaveChain slots' own store (see chainValue), by slot key.
    struct ChainStore {
        std::array<std::atomic<float>, params::kNumChainFields> v{};
        std::array<std::array<std::atomic<float>, params::kNumStepFields>, moder::kMaxWaveChainSteps> step{};
        juce::StringArray sources; // message thread
    };
    // On the heap (~200 KB): the processor is already large, and hosts / tests may keep it on the stack
    std::unique_ptr<std::array<ChainStore, SourceManager::kNumSlots>> chain_ = std::make_unique<std::array<ChainStore, SourceManager::kNumSlots>>();
    std::unique_ptr<std::array<moder::WaveChainSettings, SourceManager::kNumSlots>> chainLive_ =
        std::make_unique<std::array<moder::WaveChainSettings, SourceManager::kNumSlots>>(); // audio thread: what the slots play
    // The editor's step audition: one step, dry, straight to the output (audio thread state on the heap)
    struct ChainAudition {
        moder::WaveChainVoice voice;
        moder::WaveChainSettings set;
        std::vector<float> left, right;
        std::uint32_t seen = 0;
        int slot = -1;
        bool active = false;
        double elapsed = 0.0, limit = 0.0; // seconds
        float gain = 1.0f;                 // the stop fade
    };
    std::unique_ptr<ChainAudition> audition_ = std::make_unique<ChainAudition>();
    std::atomic<std::uint32_t> auditionGen_{0};
    std::atomic<int> auditionSlot_{-1}, auditionStep_{-1};
    void renderAudition(int numSamples); // adds into mainBuffer_
    void clearWaveChain();
    void saveWaveChainToState();
    void loadWaveChainFromState();
    void requestWaveChainSources(int slot);
    void copyStep(int slot, int from, int to);

    // Spectral stages (Hollow, Tilt, ...) are baked into a copy of the slot's source on SourceManager's
    // worker thread. This message-thread timer watches the parameters and asks for a re-bake on change.
    struct WarpPoller final : juce::Timer {
        explicit WarpPoller(ModerProcessor& p) : owner(p) {}
        void timerCallback() override { owner.updateWarpBakes(); }
        ModerProcessor& owner;
    };
    struct WarpKey {
        const moder::Wavetable* source = nullptr; // nullptr = no bake wanted
        float index = 0.0f, width = 0.0f;
        moder::WarpStack stack; // spectral stages only
        bool operator==(const WarpKey& o) const {
            // exact match on purpose: this is a cache key, any change must trigger a rebake
            const std::equal_to<float> same;
            return source == o.source && same(index, o.index) && same(width, o.width) && stack.mode == o.stack.mode
                   && stack.amount == o.stack.amount && stack.second == o.stack.second;
        }
    };
    struct CustomState {
        juce::String text;                 // the stored cycle as last read from the state
        std::vector<moder::Harmonics> base;                // one per frame, as stored
        std::optional<std::vector<moder::Harmonics>> preview;
        int moodScope = -1, sentScope = -2;
        std::uint32_t cycleVersion = 0, previewVersion = 0;
        // what was last handed to the SourceManager
        std::uint32_t sentCycle = ~0u, sentPreview = ~0u;
        moder::Moods sentMoods{};
        bool sentValid = false;
    };
    std::array<CustomState, SourceManager::kNumSlots> custom_{};
    void updateCustomBakes();
    moder::WarpStack readWarpStack(int slot) const;
    void updateWarpBakes();
    std::array<WarpKey, SourceManager::kNumSlots> warpKeys_{};
    WarpPoller warpPoller_{*this};

public:
    // Mute / solo (monitoring state, not saved with presets or sessions). Oscillator solo spans the
    // oscillators; slot solo is scoped to its oscillator. osc / slot are 0-based.
    enum class Monitor { Mute, Solo };
    bool monitor(Monitor m, int osc, int slot = -1) const noexcept {
        return (m == Monitor::Mute ? mute_ : solo_)[idx(osc, slot)].load(std::memory_order_relaxed);
    }
    void setMonitor(Monitor m, int osc, int slot, bool on) noexcept {
        (m == Monitor::Mute ? mute_ : solo_)[idx(osc, slot)].store(on, std::memory_order_relaxed);
    }
    void clearMonitor() noexcept { for (auto& a : mute_) a = false; for (auto& a : solo_) a = false; }
    /** True when the oscillator (slot < 0) or slot is silenced by mute / solo. */
    bool monitorSilenced(int osc, int slot = -1) const noexcept;
private:
    static constexpr size_t idx(int osc, int slot) noexcept {
        return static_cast<size_t>(osc * (moder::kNumGeneratorSlots + 1) + slot + 1);
    }
    std::array<std::atomic<bool>, moder::kNumOscillators * (moder::kNumGeneratorSlots + 1)> mute_{}, solo_{};

    std::unique_ptr<juce::XmlElement> createStateXml(); // the whole state (without the view)
    void applyStateXml(const juce::XmlElement&);
    std::unique_ptr<juce::XmlElement> initState_;

    static juce::AudioProcessorValueTreeState::ParameterLayout createLayout();
    static std::vector<std::unique_ptr<juce::RangedAudioParameter>> makeInsertFieldTemplates();
    void pullParameters();
    void handleMidi(const juce::MidiMessage& msg);
    void reloadAllSources();
    juce::ValueTree zoneMapTree(int slot) const;
    void requestZoneMap(int slot);
    // Reads an .sfz into the slot's zone map (nullopt + error if it can't be read).
    std::optional<moder::SampleMap> importSfz(const juce::File& sfz, std::string& error) const;
    juce::MidiKeyboardState keyboardState_;
    std::array<std::atomic<int>, 128> heldVelocity_{};
    std::array<moder::SamplePlayheads, SourceManager::kNumSlots> playheads_{};

    juce::AudioProcessorValueTreeState apvts_;
    juce::NamedValueSet viewState_; // message thread only
    SourceManager sources_;
    moder::Synth synth_;
    UiVoices uiVoices_;

    struct OscParams {
        std::atomic<float>* octave = nullptr;
        std::atomic<float>* semitones = nullptr;
        std::atomic<float>* fine = nullptr;
        std::atomic<float>* ampEnv = nullptr; // params::ampEnvChoices index
    };
    std::array<OscParams, moder::kNumOscillators> osc_{};
    std::array<SlotParams, SourceManager::kNumSlots> slots_{}; // by slot key

    struct InsertParams {
        std::atomic<float>* kind = nullptr;
        std::atomic<float>* filterType = nullptr;
        std::atomic<float>* cutoff = nullptr;
        std::atomic<float>* res = nullptr;
        std::atomic<float>* drive = nullptr;
        std::atomic<float>* keyTrack = nullptr;
        std::atomic<float>* shaperMode = nullptr;
        std::atomic<float>* smooth = nullptr;
        std::atomic<float>* floor = nullptr;
        std::atomic<float>* pre = nullptr;
        std::atomic<float>* post = nullptr;
        std::atomic<float>* mix = nullptr;
        std::atomic<float>* distMode = nullptr;
        std::atomic<float>* distDrive = nullptr;
        std::atomic<float>* distShape = nullptr;
        std::atomic<float>* distOut = nullptr;
        std::atomic<float>* ringMode = nullptr;
        std::atomic<float>* ringTrack = nullptr;
        std::atomic<float>* ringRatio = nullptr;
        std::atomic<float>* ringHz = nullptr;
        std::atomic<float>* resMode = nullptr;
        std::atomic<float>* resTune = nullptr;
        std::atomic<float>* resDecay = nullptr;
        std::atomic<float>* resBright = nullptr;
        std::atomic<float>* flRate = nullptr;
        std::atomic<float>* flDepth = nullptr;
        std::atomic<float>* flDelay = nullptr;
        std::atomic<float>* flFeedback = nullptr;
        std::atomic<float>* fmVowel = nullptr;
        std::atomic<float>* fmShift = nullptr;
        std::atomic<float>* fmSharp = nullptr;
    };
    struct LaneParams {
        std::atomic<float>* volume = nullptr;
        std::atomic<float>* pan = nullptr;
        std::atomic<float>* output = nullptr;
    };
    struct PathParams {
        std::array<LaneParams, moder::kNumLanes> lanes{};
        std::array<InsertParams, moder::kInsertsPerPath> inserts{}; // by pool slot (point into fx_)
    };
    // The inserts' own store (not host parameters): per path and pool slot its values, lane and order.
    struct InsertStore {
        std::array<std::atomic<float>, params::kNumInsertFields> v{};
        std::atomic<int> lane{-1}; // -1 = unused
        std::atomic<int> order{0};
    };
    std::array<std::array<InsertStore, moder::kInsertsPerPath>, moder::kNumPaths> fx_{};
    std::vector<std::unique_ptr<juce::RangedAudioParameter>> fieldTemplates_;
    void renumberLane(int path, int lane, int skipSlot, int insertSlot, int insertAt);
    void clearInserts();
    void saveInsertsToState();
    void loadInsertsFromState();

    // Automation slots: the parameters, and what each drives (packed path * 1024 + slot * 32 + field, -1 none)
    class AutomationParameter;
    std::array<AutomationParameter*, params::kNumAutomationSlots> autoParams_{};
    std::array<std::atomic<int>, params::kNumAutomationSlots> autoTarget_{};
    void applyAutomation() noexcept; // audio thread: host values into the store
    void refreshAutomationNames();
    void loadAutomationFromState();
    std::array<PathParams, moder::kNumPaths> paths_{};

    struct BusParams {
        std::atomic<float>* volume = nullptr;
        std::atomic<float>* pan = nullptr;
        std::atomic<float>* output = nullptr; // buses 1..3: params::busOutputs index
    };
    std::array<BusParams, params::kNumFxBuses> buses_{};
    // The bus effects' own store (not host parameters): per pool slot its values, bus and place in the chain.
    struct BusFxStore {
        std::array<std::atomic<float>, params::kNumBusFxKeys> v{};
        std::atomic<int> bus{-1}; // -1 = unused
        std::atomic<int> order{0};
    };
    std::array<BusFxStore, params::kBusFxPool> busFx_{};
    moderfx::FxPool busFxPool_{params::kBusFxPool};
    std::array<moderfx::FxSlotSettings, params::kBusFxPool> busFxSettings_{}; // audio thread
    juce::AudioBuffer<float> busBuffer_{2 * params::kNumBuses, 1}, mainBuffer_{2, 1};
    std::array<float, 2 * params::kNumBuses> busGain_{};
    bool busGainPrimed_ = false;
    std::array<float, 2> mainGain_{};
    bool mainGainPrimed_ = false;
    std::array<std::array<float, 2>, params::kNumFxBuses> busPeak_{}; // this block's bus output peaks (meters)
    void processBusFx(int bus, juce::AudioBuffer<float>& audio); // audio thread
    // Global mod routes on the buses this block (audio thread, from the synth's plan): per effect pool slot and
    // setting the synth's global target (-1 none), per bus its volume / pan target.
    struct BusFxModulator final : moderfx::FxModulator {
        const moder::Synth* synth = nullptr;
        std::array<std::array<std::int8_t, params::kNumBusFxKeys>, params::kBusFxPool> target{};
        std::array<bool, params::kBusFxPool> any{};
        bool modulates(int slot) const noexcept override { return any[static_cast<size_t>(slot)]; }
        void apply(int slot, int sample, moderfx::FxSlotSettings& settings) const noexcept override;
    };
    BusFxModulator busFxMod_;
    std::array<std::array<int, 2>, params::kNumFxBuses> busModTarget_{}; // volume, pan
    void collectGlobalTargets() noexcept;
    std::array<float, 2> busGains(int bus, int sample) const noexcept; // left / right gain (volume, pan, modulation)
    void applyModulatedGain(juce::AudioBuffer<float>& audio, int bus, float& left, float& right) const noexcept;
    void resetBusFxSlot(int pool, int type);   // defaults of `type`, switched on (type None: off)
    void renumberBus(int bus, int skipPool, int insertPool, int insertAt);
    void clearBusFxAutomation(int pool);
    void clearBusFx();
    void saveBusFxToState();
    void loadBusFxFromState();

    void readPath(int path, moder::PathParameters& out) const;

    // Shaper curves for the audio thread: the message thread writes the points here (and to the state);
    // a block that reads them mid-update gets a mix of old and new points for one block at most.
    struct CurveMirror {
        std::array<std::atomic<float>, 2 * moder::kMaxCurvePoints> xy{};
        std::atomic<int> count{0};
    };
    std::array<CurveMirror, moder::kNumPaths * moder::kInsertsPerPath> curves_{};
    void loadCurvesFromState();

    // Matrix destinations for the audio thread (packed moder::ModTarget, 0 = none), set with the property.
    std::array<std::atomic<std::int32_t>, moder::kMaxModRoutes> modTargets_{};
    void loadModFromState();
    struct ModSlotParams {
        std::atomic<float>* source = nullptr;
        std::atomic<float>* amount = nullptr;
        std::atomic<float>* bipolar = nullptr;
        std::atomic<float>* on = nullptr;
    };
    std::array<ModSlotParams, moder::kMaxModRoutes> modSlots_{};
    struct LfoParams {
        std::atomic<float>* shape = nullptr;
        std::atomic<float>* rate = nullptr;
        std::atomic<float>* sync = nullptr;
        std::atomic<float>* division = nullptr;
        std::atomic<float>* trigger = nullptr;
        std::atomic<float>* phase = nullptr;
        std::atomic<float>* delay = nullptr;
        std::atomic<float>* fade = nullptr;
        std::atomic<float>* smooth = nullptr;
        std::atomic<float>* amount = nullptr;
        std::atomic<float>* global = nullptr;
    };
    std::array<LfoParams, moder::kNumLfos> lfos_{};
    struct ModSeqParams {
        std::atomic<float>* pattern = nullptr; // 1..kModSeqPatterns
        std::atomic<float>* cc = nullptr;      // 0 = off
        std::atomic<float>* length = nullptr;
        std::atomic<float>* rate = nullptr;
        std::atomic<float>* sync = nullptr;
        std::atomic<float>* division = nullptr;
        std::atomic<float>* trigger = nullptr;
        std::atomic<float>* swing = nullptr;
        std::atomic<float>* glide = nullptr;
        std::atomic<float>* amount = nullptr;
        std::atomic<float>* gate = nullptr;
    };
    std::array<ModSeqParams, moder::kNumModSeqs> modSeqs_{};
    std::array<juce::RangedAudioParameter*, moder::kNumModSeqs> modSeqPatternParams_{};
    struct ModSeqStepAtomics {
        std::atomic<float> level{0.0f}, width{1.0f}, curve{0.0f};
        std::atomic<int> shape{0};
    };
    std::array<std::array<std::array<ModSeqStepAtomics, moder::kModSeqMaxSteps>, params::kModSeqPatterns>, moder::kNumModSeqs>
        modSeqPatterns_{}; // audio-thread copy of the state properties
    ModSeqPattern modSeqPatternFromState(int modSeq, int pattern) const;
    ModSeqPattern playingModSeqSteps(int modSeq) const;            // the steps of the selected pattern
    void selectModSeqPatternFromMidi(int modSeq, int pattern); // audio thread
    void loadModSeqPatternsFromState();

    struct EnvSeqParams {
        std::atomic<float>* pattern = nullptr; // 1..kEnvSeqPatterns
        std::atomic<float>* cc = nullptr;      // 0 = off
        std::atomic<float>* mode = nullptr;
        std::atomic<float>* rate = nullptr;
        std::atomic<float>* sync = nullptr;
        std::atomic<float>* division = nullptr;
        std::atomic<float>* trigger = nullptr;
        std::atomic<float>* amount = nullptr;
        std::atomic<float>* bipolar = nullptr;
    };
    std::array<EnvSeqParams, moder::kNumEnvSeqs> envSeqs_{};
    std::array<juce::RangedAudioParameter*, moder::kNumEnvSeqs> envSeqPatternParams_{};
    // audio-thread copy of the state properties: per pattern the point count, then x, y, curve per point
    static constexpr size_t kEnvSeqFloats = 1 + 3 * static_cast<size_t>(moder::kEnvSeqMaxPoints);
    std::array<std::array<std::array<std::atomic<float>, kEnvSeqFloats>, params::kEnvSeqPatterns>, moder::kNumEnvSeqs>
        envSeqPatterns_{};
    EnvSeqPattern envSeqPatternFromState(int envSeq, int pattern) const;
    void storeEnvSeqPattern(int envSeq, int pattern, const EnvSeqPattern& shape); // into the atomics
    void selectEnvSeqPatternFromMidi(int envSeq, int pattern); // audio thread
    void loadEnvSeqPatternsFromState();

    struct ArpSeqParams {
        std::atomic<float>* arp = nullptr;     // moder::ArpMode
        std::atomic<float>* octaves = nullptr; // 1..kArpSeqMaxOctaves
        std::atomic<float>* repeats = nullptr; // 1..kArpSeqMaxRepeats
        std::atomic<float>* chance = nullptr;  // 0..1
        std::atomic<float>* pattern = nullptr; // 1..kArpSeqPatterns
        std::atomic<float>* cc = nullptr;      // 0 = off
        std::atomic<float>* length = nullptr;
        std::atomic<float>* rate = nullptr;
        std::atomic<float>* sync = nullptr;
        std::atomic<float>* division = nullptr;
        std::atomic<float>* trigger = nullptr;
        std::atomic<float>* swing = nullptr;
        std::atomic<float>* gate = nullptr;
    };
    std::array<ArpSeqParams, moder::kNumArpSeqs> arpSeqs_{};
    std::array<juce::RangedAudioParameter*, moder::kNumArpSeqs> arpSeqPatternParams_{};
    std::array<std::array<std::array<std::atomic<int>, moder::kArpSeqMaxSteps>, params::kArpSeqPatterns>, moder::kNumArpSeqs>
        arpSeqPatterns_{}; // audio-thread copy of the state properties
    ArpSeqPattern arpSeqPatternFromState(int arpSeq, int pattern) const;
    void selectArpSeqPatternFromMidi(int arpSeq, int pattern); // audio thread
    void loadArpSeqPatternsFromState();
    void pullArpSeqParameters();
    std::array<moder::ArpSeqSettings, moder::kNumArpSeqs> arpSeqSettings_{};
    moder::ArpSeqPlayer arpSeqPlayer_;
    void renderSequenced(float* const* channels, float* const* buses, int& pos, int to); // audio thread
    void pushArpSeqState(); // the arp sequencers' values and gates into the synth
    std::array<std::array<std::atomic<float>, moder::kLfoPullPoints>, moder::kNumLfos> lfoPull_{}; // audio-thread copy
    void loadLfoPullsFromState();

    moder::SynthParameters synthParams_; // filled by pullParameters (a member: it is large)

    struct EnvParams {
        std::atomic<float>* attack = nullptr;
        std::atomic<float>* hold = nullptr;
        std::atomic<float>* decay = nullptr;
        std::atomic<float>* sustain = nullptr;
        std::atomic<float>* release = nullptr;
        std::atomic<float>* attackCurve = nullptr;
        std::atomic<float>* decayCurve = nullptr;
        std::atomic<float>* releaseCurve = nullptr;
        std::atomic<float>* amount = nullptr;
        moder::AhdsrEnvelope::Parameters read() const;
    };
    std::array<EnvParams, moder::kNumEnvelopes> envs_{};
    std::array<std::atomic<float>*, moder::kNumMacros> macros_{};
    std::atomic<float>* voiceMode_ = nullptr;
    std::atomic<float>* glideTime_ = nullptr;
    std::atomic<float>* glideAlways_ = nullptr;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ModerProcessor)
};
