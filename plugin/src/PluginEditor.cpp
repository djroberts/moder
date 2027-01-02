#include "PluginEditor.h"

#include "ModDestinations.h"
#include "Parameters.h"
#include "ui/Theme.h"

namespace {

constexpr int kMargin = 16;
constexpr int kTitleHeight = 40;
constexpr int kOscWidth = 700;
constexpr int kMiddleWidth = 560;
constexpr int kRightWidth = 440;
constexpr int kGap = 14;
constexpr int kWidth = 2 * kMargin + kOscWidth + kMiddleWidth + kRightWidth + 2 * kGap;
constexpr int kModSeqHeight = 200;   // full-width bottom band
constexpr int kHeight = 910 + kModSeqHeight + kGap;
constexpr int kMatrixHeight = 300;
constexpr int kModTabsHeight = 26;
constexpr int kOscTabsX = 88;    // from the OSC card's left edge, after the title
constexpr int kOscTabsWidth = kOscWidth - kOscTabsX - 18; // the rest of the title row (amp env sits in the pitch column)
constexpr int kVoiceTabsWidth = 190; // the voice card's Voice lanes | Buses tabs, in its title row
constexpr int kModSeqTabsWidth = 780; // MOD 1..4, ARP 1..4, MS ENV 1..4
constexpr int kModSeqHandleWidth = 96;
constexpr int kModSeqPatternsWidth = 460; // copy / paste, pattern + CC selectors, right of the MOD title row

const juce::StringArray kEnvNames{"ENV 1", "ENV 2", "ENV 3", "ENV 4", "ENV 5", "ENV 6", "ENV 7", "ENV 8"};
const juce::StringArray kLfoNames{"LFO 1", "LFO 2", "LFO 3", "LFO 4", "LFO 5", "LFO 6", "LFO 7", "LFO 8"};
const juce::StringArray kStepPageNames{"MOD 1", "MOD 2", "MOD 3", "MOD 4", "ARP 1", "ARP 2", "ARP 3", "ARP 4",
                                       "MS ENV 1", "MS ENV 2", "MS ENV 3", "MS ENV 4"}; // mod seqs, arp seqs, envelope seqs

// The matrix source a MOD card page drags (params::modSources index), 0 for the matrix page.
int pageSource(int page) {
    if (page < params::kNumEnvs)
        return static_cast<int>(moder::envelopeModSource(page));
    if (page < params::kNumEnvs + params::kNumLfos)
        return static_cast<int>(moder::lfoModSource(page - params::kNumEnvs));
    return 0;
}

void collectKnobs(juce::Component& c, std::vector<moder::Knob*>& out) {
    for (auto* child : c.getChildren()) {
        if (auto* k = dynamic_cast<moder::Knob*>(child))
            out.push_back(k);
        collectKnobs(*child, out);
    }
}

// Editor view state, kept on the processor (not in the plugin state, so not in presets)
const juce::Identifier kUiWidth{"ui_width"}, kUiOsc{"ui_osc"}, kUiEnv{"ui_env"}, kUiLfo{"ui_lfo"},
    kUiVoice{"ui_voice"}, kUiStep{"ui_step"};

} // namespace

int ModerEditor::uiProp(const juce::Identifier& id, int fallback, int lo, int hi) const {
    const auto& v = processor_.viewState()[id];
    return v.isVoid() ? fallback : juce::jlimit(lo, hi, static_cast<int>(v));
}

void ModerEditor::setUiProp(const juce::Identifier& id, int value) {
    processor_.viewState().set(id, value);
}

ModerEditor::ModerEditor(ModerProcessor& p)
    : AudioProcessorEditor(&p), processor_(p) {
    setLookAndFeel(&lookAndFeel_);
    tooltips_.setOpaque(false); // the bubble is rounded with a shadow margin: let the editor show through

    oscTabs_ = std::make_unique<moder::TabBar>(
        [] { juce::StringArray l; for (int o = 1; o <= params::kNumOscs; ++o) l.add(juce::String(o)); return l; }(),
        std::vector<juce::Colour>{moder::theme::saw});
    oscTabs_->onChange = [this](int i) { showOsc(i + 1); setUiProp(kUiOsc, i); };
    oscTabs_->setTooltip("Oscillators: each has 8 slots on one shared phase, then lanes. "
                         "M / S: mute / solo (also right-click, Alt-click, Alt+Shift-click)");
    oscTabs_->monitorCount = params::kNumOscs;
    oscTabs_->onMonitor = [this](int o, int action) {
        using M = ModerProcessor::Monitor;
        if (action == 2)
            for (int i = 0; i < params::kNumOscs; ++i) { processor_.setMonitor(M::Mute, i, -1, false); processor_.setMonitor(M::Solo, i, -1, false); }
        else {
            const M m = action == 0 ? M::Mute : M::Solo;
            processor_.setMonitor(m, o, -1, !processor_.monitor(m, o));
        }
        timerCallback();
    };

    // Envelope and LFO cards: tabs, and a title handle that drags the shown source onto a knob
    envTabs_ = std::make_unique<moder::TabBar>(kEnvNames, std::vector<juce::Colour>{moder::theme::env});
    lfoTabs_ = std::make_unique<moder::TabBar>(kLfoNames, std::vector<juce::Colour>{moder::theme::lfo});
    envHandle_ = std::make_unique<moder::ModSourceHandle>();
    lfoHandle_ = std::make_unique<moder::ModSourceHandle>();
    for (auto* h : {envHandle_.get(), lfoHandle_.get()}) {
        h->onDrag = [this](int s, const juce::MouseEvent& e) { sourceDragged(s, e); };
        h->onDrop = [this](int s, const juce::MouseEvent& e) { sourceDropped(s, e); };
        addAndMakeVisible(*h);
    }
    for (int e = 0; e < params::kNumEnvs; ++e)
        envs_[static_cast<size_t>(e)] = std::make_unique<moder::EnvPanel>(
            p.state(), e + 1, moder::theme::env, [&p, e](std::array<float, moder::EnvelopeDisplay::maxVoices>& pos) {
                p.uiVoices().newest(pos, moder::EnvelopeDisplay::maxDrawnVoices, e);
            });
    for (int l = 0; l < params::kNumLfos; ++l)
        lfos_[static_cast<size_t>(l)] = std::make_unique<moder::LfoPanel>(p, l, moder::theme::lfo);
    matrix_ = std::make_unique<moder::ModMatrixPanel>(p);
    for (auto& e : envs_)
        addChildComponent(*e);
    for (auto& e : envs_)
    {
        e->gate.onMenu = [this](moder::GateSocket& s) { showGateMenu(s); };
        addChildComponent(e->gate); // lives in the ENV card's title row, beside the handle
    }
    for (auto& l : lfos_) {
        addChildComponent(*l);
        addChildComponent(l->scope); // lives in the LFO card's title row, where the ENV card has its gate
    }
    addAndMakeVisible(*matrix_);
    addAndMakeVisible(*envTabs_);
    addAndMakeVisible(*lfoTabs_);
    envTabs_->onChange = [this](int i) { showEnv(i); setUiProp(kUiEnv, i); };
    lfoTabs_->onChange = [this](int i) { showLfo(i); setUiProp(kUiLfo, i); };
    lfoTabs_->setTooltip("LFOs. A ring marks a global one: one LFO for the whole synth, which can also move the buses and their effects");

    voiceLanes_ = std::make_unique<moder::LanePanel>(p, params::kVoicePath, moder::theme::filter2);
    addAndMakeVisible(*voiceLanes_);
    buses_ = std::make_unique<moder::BusPanel>(p);
    addChildComponent(*buses_);
    voiceTabs_ = std::make_unique<moder::TabBar>(juce::StringArray{"VOICE LANES", "BUSES"},
                                                 std::vector<juce::Colour>{moder::theme::filter2, moder::busColour(0)});
    voiceTabs_->setTooltip("Voice lanes: all oscillators summed, per voice. Buses: global effects after all voices");
    voiceTabs_->onChange = [this](int i) { applyVoiceTab(i); setUiProp(kUiVoice, i); };
    addAndMakeVisible(*voiceTabs_);
    // Main output volume and pan, mirrored in the header (same parameters as the Main bus column)
    mainVolume_ = std::make_unique<moder::Knob>(p.state(), params::busId(params::kMainBus, "volume"), "Main Vol",
                                                moder::busColour(params::kMainBus));
    mainPan_ = std::make_unique<moder::Knob>(p.state(), params::busId(params::kMainBus, "pan"), "Main Pan",
                                             moder::busColour(params::kMainBus));
    mainVolume_->slider.setTooltip("Main output level (after its effects)");
    mainPan_->slider.setTooltip("Main stereo balance");
    addAndMakeVisible(*mainVolume_);
    addAndMakeVisible(*mainPan_);
    voicing_ = std::make_unique<moder::VoicingPanel>(p.state(), moder::theme::pitch);
    addAndMakeVisible(*voicing_);
    // Step card: MOD tabs (mod sequencers, the title handle drags the shown one onto a knob), then ARP tabs
    // (arp sequencers, which gate and transpose the envelopes routed to them)
    const auto modSeqColour = moder::modSourceColour(static_cast<int>(moder::ModSource::ModSeq1));
    const auto arpSeqColour = moder::theme::pitch;
    for (int q = 0; q < params::kNumModSeqs; ++q) {
        modSeqs_[static_cast<size_t>(q)] = std::make_unique<moder::ModSeqPanel>(p, q, modSeqColour);
        addChildComponent(*modSeqs_[static_cast<size_t>(q)]);
        modSeqPatterns_[static_cast<size_t>(q)] = moder::makeModSeqPatternBar(p, q, modSeqColour);
        addChildComponent(*modSeqPatterns_[static_cast<size_t>(q)]);
    }
    for (int q = 0; q < params::kNumArpSeqs; ++q) {
        arpSeqs_[static_cast<size_t>(q)] = std::make_unique<moder::ArpSeqPanel>(p, q, arpSeqColour);
        addChildComponent(*arpSeqs_[static_cast<size_t>(q)]);
        arpSeqPatterns_[static_cast<size_t>(q)] = moder::makeArpSeqPatternBar(p, q, arpSeqColour);
        addChildComponent(*arpSeqPatterns_[static_cast<size_t>(q)]);
    }
    const auto envSeqColour = moder::modSourceColour(static_cast<int>(moder::ModSource::EnvSeq1));
    for (int q = 0; q < params::kNumEnvSeqs; ++q) {
        envSeqs_[static_cast<size_t>(q)] = std::make_unique<moder::EnvSeqPanel>(p, q, envSeqColour);
        addChildComponent(*envSeqs_[static_cast<size_t>(q)]);
        envSeqPatterns_[static_cast<size_t>(q)] = moder::makeEnvSeqPatternBar(p, q, envSeqColour);
        addChildComponent(*envSeqPatterns_[static_cast<size_t>(q)]);
    }
    modSeqTabs_ = std::make_unique<moder::TabBar>(kStepPageNames, std::vector<juce::Colour>{modSeqColour, modSeqColour, modSeqColour, modSeqColour,
                                                                                             arpSeqColour, arpSeqColour, arpSeqColour, arpSeqColour,
                                                                                             envSeqColour, envSeqColour, envSeqColour, envSeqColour});
    modSeqTabs_->onChange = [this](int i) { showStepPage(i); setUiProp(kUiStep, i); };
    addAndMakeVisible(*modSeqTabs_);
    modSeqHandle_ = std::make_unique<moder::ModSourceHandle>();
    modSeqHandle_->onDrag = [this](int s, const juce::MouseEvent& e) { sourceDragged(s, e); };
    modSeqHandle_->onDrop = [this](int s, const juce::MouseEvent& e) { sourceDropped(s, e); };
    addAndMakeVisible(*modSeqHandle_);
    // Restore the tabs last selected (TabBar::setSelected calls onChange, which shows the page)
    modSeqTabs_->setSelected(uiProp(kUiStep, 0, 0, kStepPageNames.size() - 1));
    showStepPage(modSeqTabs_->getSelected());
    oscTabs_->setSelected(uiProp(kUiOsc, 0, 0, params::kNumOscs - 1));
    showOsc(oscTabs_->getSelected() + 1);
    envTabs_->setSelected(uiProp(kUiEnv, 0, 0, params::kNumEnvs - 1));
    showEnv(envTabs_->getSelected());
    lfoTabs_->setSelected(uiProp(kUiLfo, 0, 0, params::kNumLfos - 1));
    showLfo(lfoTabs_->getSelected());
    voiceTabs_->setSelected(uiProp(kUiVoice, 0, 0, 1));
    applyVoiceTab(voiceTabs_->getSelected());
    addAndMakeVisible(wires_);
    settings_ = std::make_unique<moder::IconButton>(moder::IconButton::Icon::Gear, "Settings: FM library, sample folder, phase distortion library");
    settings_->onClick = [this] { moder::showSettings(*this); };
    addAndMakeVisible(*settings_);
    routing_ = std::make_unique<moder::IconButton>(moder::IconButton::Icon::Routing,
                                                   "Routing: what the patch uses, from slots to the output (click a node to open it)");
    routing_->onClick = [this] { toggleRouting(); };
    addAndMakeVisible(*routing_);
    patchBar_ = std::make_unique<moder::PatchBar>(processor_);
    patchBar_->onPatchLoaded = [this] {
        closeOverlay();
        showOsc(shownOsc_);
        refreshModulation();
        repaint();
    };
    addAndMakeVisible(*patchBar_);
    // Children were built before they had a parent (default look-and-feel): let them pick ours up,
    // e.g. sliders recreate their value boxes (as aptum does by re-setting its look-and-feel).
    sendLookAndFeelChange();
    // Resizable at a fixed aspect ratio: the layout stays at its designed size and is scaled to fit
    // Read the saved width first: setResizable/setResizeLimits call resized() with provisional
    // sizes, which must not overwrite it
    const int w = uiProp(kUiWidth, kWidth, kWidth / 2, kWidth * 2);
    setResizable(true, true);
    setResizeLimits(kWidth / 2, kHeight / 2, kWidth * 2, kHeight * 2);
    if (auto* c = getConstrainer())
        c->setFixedAspectRatio(static_cast<double>(kWidth) / kHeight);
    setSize(w, juce::roundToInt(w * static_cast<double>(kHeight) / kWidth));
    sizeRestored_ = true;
    timerCallback();
    startTimerHz(15);
}

ModerEditor::~ModerEditor() {
    stopTimer();
    overlay_.reset();
    view_.reset();
    closing_.reset();
    settings_.reset();
    routing_.reset();
    patchBar_.reset();
    osc_.reset();
    oscTabs_.reset();
    envTabs_.reset();
    lfoTabs_.reset();
    envHandle_.reset();
    lfoHandle_.reset();
    for (auto& e : envs_)
        e.reset();
    for (auto& l : lfos_)
        l.reset();
    matrix_.reset();
    voiceLanes_.reset();
    buses_.reset();
    voiceTabs_.reset();
    modSeqTabs_.reset();
    modSeqHandle_.reset();
    for (auto& q : modSeqs_)
        q.reset();
    for (auto& q : modSeqPatterns_)
        q.reset();
    for (auto& q : arpSeqs_)
        q.reset();
    for (auto& q : arpSeqPatterns_)
        q.reset();
    for (auto& q : envSeqs_)
        q.reset();
    for (auto& q : envSeqPatterns_)
        q.reset();
    setLookAndFeel(nullptr);
}

void ModerEditor::showOverlay(std::unique_ptr<moder::Overlay> o) {
    closeOverlay();
    if (o == nullptr)
        return;
    overlay_ = std::move(o);
    addAndMakeVisible(*overlay_);
    overlay_->sendLookAndFeelChange();
    overlay_->setBounds(designBounds());
    overlay_->setTransform(designTransform());
    overlay_->toFront(true);
    overlay_->content().opened();
}

void ModerEditor::showView(std::unique_ptr<moder::OverlayContent> v) {
    closeOverlay();
    if (v == nullptr)
        return;
    view_ = std::move(v);
    addAndMakeVisible(*view_);
    view_->sendLookAndFeelChange();
    view_->setBounds(cardsArea_);
    view_->setTransform(designTransform());
    view_->toFront(true);
    view_->opened();
}

void ModerEditor::toggleRouting() {
    if (dynamic_cast<moder::RoutingView*>(view_.get()) != nullptr) {
        closeOverlay();
        return;
    }
    showView(std::make_unique<moder::RoutingView>(processor_, [this](const moder::RoutingNode& n) { navigateTo(n); }));
}

void ModerEditor::navigateTo(const moder::RoutingNode& n) {
    using Kind = moder::RoutingNode::Kind;
    closeOverlay();
    switch (n.kind) {
    case Kind::Slot:
    case Kind::Osc:
        oscTabs_->setSelected(n.osc); // shows the oscillator (onChange)
        showOsc(n.osc + 1);
        if (osc_ != nullptr && n.kind == Kind::Slot)
            osc_->selectTab(n.index);
        break;
    case Kind::VoiceLane:
        showVoiceTab(0);
        setUiProp(kUiVoice, 0);
        break;
    case Kind::Bus:
    case Kind::Main:
    case Kind::Output:
        showVoiceTab(1);
        setUiProp(kUiVoice, 1);
        break;
    case Kind::ModSource: { // its card's page (performance sources such as velocity have none)
        const int num = n.title.getTrailingIntValue() - 1;
        if (n.title.startsWith("Env "))
            envTabs_->setSelected(num);
        else if (n.title.startsWith("LFO "))
            lfoTabs_->setSelected(num);
        else if (n.title.startsWith("Mod Seq "))
            modSeqTabs_->setSelected(num);
        else if (n.title.startsWith("Arp Seq "))
            modSeqTabs_->setSelected(params::kNumModSeqs + num);
        else if (n.title.startsWith("MS Env "))
            modSeqTabs_->setSelected(params::kNumModSeqs + params::kNumArpSeqs + num);
        break;
    }
    }
}

void ModerEditor::closeOverlay() {
    if (view_ != nullptr) {
        removeChildComponent(view_.get());
        closingView_ = std::move(view_);
        juce::Component::SafePointer<ModerEditor> safe(this);
        juce::MessageManager::callAsync([safe] {
            if (safe != nullptr)
                safe->closingView_.reset();
        });
    }
    if (overlay_ == nullptr)
        return;
    removeChildComponent(overlay_.get());
    closing_ = std::move(overlay_); // its own callback may be running: delete it afterwards
    juce::Component::SafePointer<ModerEditor> safe(this);
    juce::MessageManager::callAsync([safe] {
        if (safe != nullptr)
            safe->closing_.reset();
    });
}

void ModerEditor::showOsc(int osc) {
    if (osc_ != nullptr && osc == shownOsc_)
        return;
    shownOsc_ = osc;
    osc_ = std::make_unique<moder::OscPanel>(processor_, osc);
    osc_->setSourceDragHandlers([this](int s, const juce::MouseEvent& e) { sourceDragged(s, e); },
                                [this](int s, const juce::MouseEvent& e) { sourceDropped(s, e); });
    addAndMakeVisible(*osc_);
    osc_->sendLookAndFeelChange();
    addAndMakeVisible(*oscTabs_); // above the panel (it sits in the panel's title row)
    oscTabs_->toFront(false);
    wires_.toFront(false);
    osc_->setBounds(oscArea_);
    osc_->setTransform(designTransform());
    repaint();
}

void ModerEditor::showEnv(int index) {
    for (int e = 0; e < params::kNumEnvs; ++e)
    {
        envs_[static_cast<size_t>(e)]->setVisible(e == index);
        envs_[static_cast<size_t>(e)]->gate.setVisible(e == index);
    }
    envHandle_->setSource(pageSource(kPageEnv1 + index), kEnvNames[index], true);
    repaint(envArea_);
}

void ModerEditor::showLfo(int index) {
    for (int l = 0; l < params::kNumLfos; ++l) {
        lfos_[static_cast<size_t>(l)]->setVisible(l == index);
        lfos_[static_cast<size_t>(l)]->scope.setVisible(l == index);
    }
    lfoHandle_->setSource(pageSource(kPageLfo1 + index), kLfoNames[index], true);
    repaint(lfoArea_);
}

void ModerEditor::showStepPage(int page) {
    for (int q = 0; q < params::kNumModSeqs; ++q) {
        modSeqs_[static_cast<size_t>(q)]->setVisible(q == page);
        modSeqPatterns_[static_cast<size_t>(q)]->setVisible(q == page);
    }
    const int seq = page - params::kNumModSeqs;
    for (int q = 0; q < params::kNumArpSeqs; ++q) {
        arpSeqs_[static_cast<size_t>(q)]->setVisible(q == seq);
        arpSeqPatterns_[static_cast<size_t>(q)]->setVisible(q == seq);
    }
    const int envSeq = seq - params::kNumArpSeqs;
    for (int q = 0; q < params::kNumEnvSeqs; ++q) {
        envSeqs_[static_cast<size_t>(q)]->setVisible(q == envSeq);
        envSeqPatterns_[static_cast<size_t>(q)]->setVisible(q == envSeq);
    }
    const auto source = seq < 0 ? moder::modSeqSource(page) : envSeq < 0 ? moder::arpSeqModSource(seq) : moder::envSeqModSource(envSeq);
    modSeqHandle_->setSource(static_cast<int>(source), kStepPageNames[page], true);
    repaint(modSeqArea_);
}

void ModerEditor::applyVoiceTab(int tab) {
    voiceLanes_->setVisible(tab == 0);
    buses_->setVisible(tab == 1);
    repaint(voiceArea_);
}

void ModerEditor::timerCallback() {
    // Dot on the oscillators that play something (the shown one has no dot: it is selected)
    for (int o = 1; o <= params::kNumOscs; ++o)
    {
        oscTabs_->setBadge(o - 1, moder::OscPanel::anySlotOn(processor_, o), moder::theme::saw);
        oscTabs_->setMonitorState(o - 1, processor_.monitor(ModerProcessor::Monitor::Mute, o - 1),
                                  processor_.monitor(ModerProcessor::Monitor::Solo, o - 1), processor_.monitorSilenced(o - 1));
    }
    voiceTabs_->setBadge(0, moder::LanePanel::anyActive(processor_, params::kVoicePath), moder::theme::filter2);
    voiceTabs_->setBadge(1, moder::BusPanel::anyActive(processor_), moder::busColour(0));
    refreshModulation();
}

void ModerEditor::refreshModulation() {
    // Live routes: on, with a source and a destination
    struct Route {
        int slot, source;
        float amount;
        bool bipolar;
        juce::String dest;
        bool works; // false: a per-voice source on a global destination
    };
    std::vector<Route> routes;
    auto& s = processor_.state();
    for (int m = 0; m < params::kNumModSlots; ++m) {
        const int src = juce::roundToInt(s.getRawParameterValue(params::modId(m, "src"))->load());
        const bool on = s.getRawParameterValue(params::modId(m, "on"))->load() > 0.5f;
        const auto dest = processor_.modDest(m);
        if (on && src != 0 && dest.isNotEmpty())
            routes.push_back({m, src, s.getRawParameterValue(params::modId(m, "amt"))->load(),
                              s.getRawParameterValue(params::modId(m, "bipolar"))->load() > 0.5f, dest, processor_.modRouteWorks(m)});
    }
    // A ring on the global LFOs' tabs
    for (int l = 0; l < params::kNumLfos; ++l)
        lfoTabs_->setRing(l, processor_.modSourceIsGlobal(static_cast<int>(moder::lfoModSource(l))));

    // Tab dots: the sources in use
    for (int page = 0; page < kPageMatrix; ++page) {
        const int src = pageSource(page);
        const bool used = std::any_of(routes.begin(), routes.end(), [src](const Route& r) { return r.source == src; });
        if (page < kPageLfo1)
            envTabs_->setBadge(page, used, moder::modSourceColour(src));
        else
            lfoTabs_->setBadge(page - kPageLfo1, used, moder::modSourceColour(src));
    }

    for (int q = 0; q < params::kNumModSeqs; ++q) {
        const int src = static_cast<int>(moder::modSeqSource(q));
        modSeqTabs_->setBadge(q, std::any_of(routes.begin(), routes.end(), [src](const Route& r) { return r.source == src; }),
                           moder::modSourceColour(src));
    }
    for (int q = 0; q < params::kNumArpSeqs; ++q) { // ARP dots: the sequencer is routed
        const int src = static_cast<int>(moder::arpSeqModSource(q));
        const bool routed = std::any_of(routes.begin(), routes.end(), [src](const Route& r) { return r.source == src; });
        modSeqTabs_->setBadge(params::kNumModSeqs + q, routed, moder::theme::pitch);
    }
    for (int q = 0; q < params::kNumEnvSeqs; ++q) {
        const int src = static_cast<int>(moder::envSeqModSource(q));
        modSeqTabs_->setBadge(params::kNumModSeqs + params::kNumArpSeqs + q,
                              std::any_of(routes.begin(), routes.end(), [src](const Route& r) { return r.source == src; }),
                              moder::modSourceColour(src));
    }

    std::vector<moder::Knob*> knobs;
    collectKnobs(*this, knobs);
    const auto& ui = processor_.uiVoices();
    for (auto* k : knobs) {
        const auto* d = params::findModDest(k->paramID);
        if (d == nullptr)
            continue;
        std::vector<moder::Knob::ModRing> rings;
        float live = 0.0f;
        for (const auto& r : routes)
            if (r.dest == d->id) {
                // a route that can't work (per-voice source, global destination) shows as a faint ring
                rings.push_back({moder::modSourceColour(r.source).withMultipliedAlpha(r.works ? 1.0f : 0.3f), r.amount, r.bipolar});
                if (r.works)
                    live = ui.modOffset[static_cast<size_t>(r.slot)].load(std::memory_order_relaxed); // the destination's sum
            }
        k->setModulation(std::move(rings), live, d->id == k->paramID);
    }
    for (auto& env : envs_) { // GATE sockets: the sources routed there
        std::vector<int> sources;
        juce::StringArray names;
        for (const auto& r : routes)
            if (r.dest == env->gate.destId) {
                sources.push_back(r.source);
                names.add(processor_.modSourceName(r.source));
            }
        env->gate.setSources(std::move(sources), std::move(names));
    }
}

void ModerEditor::showModMenu(moder::Knob& knob) {
    const auto* d = params::findModDest(knob.paramID);
    if (d == nullptr)
        return;
    const auto destId = d->id;

    juce::PopupMenu menu;
    menu.addSectionHeader("Modulate " + processor_.modDestName(destId));
    juce::PopupMenu with;
    // A global destination (after the voices) takes global sources; an LFO / sequencer is switched on the way
    const bool globalDest = processor_.modDestIsGlobal(destId);
    if (globalDest)
        with.addSectionHeader("Global destination: one value for all voices");
    for (int src = 1; src < params::modSources.size(); ++src) {
        if (!globalDest || processor_.modSourceIsGlobal(src))
            with.addItem(src, processor_.modSourceName(src));
        else if (processor_.modSourceCanBeGlobal(src))
            with.addItem(src, processor_.modSourceName(src) + "  (" + processor_.modSourceGlobalAction(src) + ")");
    }
    if (globalDest)
        with.addItem(-1, "(envelopes, velocity, note and random are per voice)", false);
    menu.addSubMenu("Add source", with);

    // Routes already on this destination: jump to them or remove them
    juce::PopupMenu remove;
    bool any = false;
    for (int m = 0; m < params::kNumModSlots; ++m)
        if (processor_.modDest(m) == destId) {
            const int src = juce::roundToInt(processor_.state().getRawParameterValue(params::modId(m, "src"))->load());
            remove.addItem(1000 + m, "Slot " + juce::String(m + 1) + ": " + processor_.modSourceName(src));
            any = true;
        }
    if (any) {
        menu.addSubMenu("Remove", remove);
        menu.addItem(999, "Show in matrix");
    }
    // Inserts and bus effects are not host parameters: offer an automation slot instead
    int fxPath = 0, fxSlot = 0, fxField = 0, busPool = 0, busKey = 0;
    if (params::parseFxId(destId, fxPath, fxSlot, fxField) || params::parseBusFxId(destId, busPool, busKey)) {
        menu.addSeparator();
        const int a = processor_.automationSlotOf(destId);
        if (a >= 0)
            menu.addItem(2000 + a, "Remove host automation (A" + juce::String(a + 1) + ")");
        else
            menu.addItem(998, "Automate in host");
    }

    juce::Component::SafePointer<ModerEditor> safe(this);
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&knob), [safe, destId](int id) {
        if (safe == nullptr || id <= 0)
            return;
        auto& self = *safe;
        if (id == 998) {
            if (self.processor_.assignAutomation(destId) < 0)
                juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::InfoIcon, "Automation",
                                                       "All " + juce::String(params::kNumAutomationSlots) +
                                                           " automation slots are in use.");
            return;
        }
        if (id >= 2000) {
            self.processor_.clearAutomation(id - 2000);
            return;
        }
        if (id == 999) {
            for (int m = 0; m < params::kNumModSlots; ++m)
                if (self.processor_.modDest(m) == destId) {
                    self.matrix_->showSlot(m);
                    break;
                }
        } else if (id >= 1000) {
            self.processor_.clearModSlot(id - 1000);
        } else {
            self.addRoute(id, destId);
        }
        self.refreshModulation();
    });
}

// A new route from the knob menu or a drop. A global destination needs a global source: an LFO is made global,
// a sequencer free-running; other per-voice sources aren't routed there (false).
bool ModerEditor::addRoute(int source, const juce::String& destId) {
    if (processor_.modDestIsGlobal(destId) && !processor_.modSourceIsGlobal(source)) {
        if (!processor_.modSourceCanBeGlobal(source))
            return false;
        processor_.makeModSourceGlobal(source);
    }
    matrix_->showSlot(processor_.addModRoute(source, destId));
    return true;
}

// What dropping `source` on a destination does beyond routing it (the wire's label), empty = nothing more.
juce::String ModerEditor::dropNote(int source, const juce::String& destId) const {
    if (!processor_.modDestIsGlobal(destId) || processor_.modSourceIsGlobal(source))
        return {};
    if (!processor_.modSourceCanBeGlobal(source))
        return "needs a global source";
    return processor_.modSourceGlobalAction(source);
}

// A GATE socket's routes: remove one, or show it in the matrix.
void ModerEditor::showGateMenu(moder::GateSocket& socket) {
    const auto destId = socket.destId;
    juce::PopupMenu menu;
    menu.addSectionHeader(processor_.modDestName(destId));
    bool any = false;
    for (int m = 0; m < params::kNumModSlots; ++m)
        if (processor_.modDest(m) == destId) {
            const int src = juce::roundToInt(processor_.state().getRawParameterValue(params::modId(m, "src"))->load());
            menu.addItem(1000 + m, "Remove " + processor_.modSourceName(src) + " (slot " + juce::String(m + 1) + ")");
            any = true;
        }
    if (any)
        menu.addItem(999, "Show in matrix");
    juce::PopupMenu add;
    for (int src = 1; src < params::modSources.size(); ++src)
        add.addItem(2000 + src, processor_.modSourceName(src));
    menu.addSubMenu(any ? "Add gate source" : "Gate from", add);
    if (!any)
        menu.addItem(-1, "(or drag a MOD / ARP title here)", false);
    juce::Component::SafePointer<ModerEditor> safe(this);
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&socket), [safe, destId](int id) {
        if (safe == nullptr || id <= 0)
            return;
        auto& self = *safe;
        if (id == 999) {
            for (int m = 0; m < params::kNumModSlots; ++m)
                if (self.processor_.modDest(m) == destId) {
                    self.matrix_->showSlot(m);
                    break;
                }
        } else if (id >= 1000) {
            self.processor_.clearModSlot(id - 1000);
        }
        self.refreshModulation();
    });
}

// A knob with a destination or a GATE socket under pos: its destination id and target area (editor coordinates).
bool ModerEditor::dropTargetAt(juce::Point<float> pos, juce::String& destId, juce::Rectangle<float>& area) {
    for (auto* c = getComponentAt(pos.toInt()); c != nullptr && c != this; c = c->getParentComponent()) {
        if (auto* s = dynamic_cast<moder::GateSocket*>(c)) {
            destId = s->destId;
            area = getLocalArea(s, s->getDialBounds());
            return true;
        }
        if (auto* k = dynamic_cast<moder::Knob*>(c)) {
            const auto* d = params::findModDest(k->paramID);
            if (d == nullptr)
                return false;
            destId = d->id;
            area = getLocalArea(k, k->getDialBounds());
            return true;
        }
    }
    return false;
}

moder::Knob* ModerEditor::knobAt(juce::Point<float> pos) {
    for (auto* c = getComponentAt(pos.toInt()); c != nullptr && c != this; c = c->getParentComponent())
        if (auto* k = dynamic_cast<moder::Knob*>(c))
            return params::findModDest(k->paramID) != nullptr ? k : nullptr;
    return nullptr;
}

void ModerEditor::sourceDragged(int source, const juce::MouseEvent& e) {
    auto* handle = e.eventComponent;
    const auto* socket = dynamic_cast<const moder::ModSourceHandle*>(handle);
    const auto start = getLocalPoint(handle, socket != nullptr ? socket->socketCentre()
                                                               : juce::Point<float>(11.0f, static_cast<float>(handle->getHeight()) * 0.5f));
    const auto end = e.getEventRelativeTo(this).position;

    juce::Rectangle<float> target;
    juce::String name, destId;
    wires_.setVisible(false); // not in the way of the hit test
    if (dropTargetAt(end, destId, target)) {
        name = processor_.modDestName(destId);
        if (const auto note = dropNote(source, destId); note.isNotEmpty())
            name += juce::String::fromUTF8("  \xe2\x80\x94  ") + note;
    }
    wires_.setVisible(true);
    wires_.toFront(false);
    wires_.show(start, end, moder::modSourceColour(source), target, name);
}

void ModerEditor::sourceDropped(int source, const juce::MouseEvent& e) {
    wires_.hide();
    wires_.setVisible(false);
    juce::String destId;
    juce::Rectangle<float> area;
    const bool hit = dropTargetAt(e.getEventRelativeTo(this).position, destId, area);
    wires_.setVisible(true);
    if (hit && addRoute(source, destId))
        refreshModulation();
}

// Draws the first (longest) variant that fits the area in the current font; nothing if none fit.
// Hints are never truncated with an ellipsis.
static void drawFittingHint(juce::Graphics& g, std::initializer_list<juce::String> variants, juce::Rectangle<float> area) {
    for (const auto& text : variants)
        if (juce::GlyphArrangement::getStringWidth(g.getCurrentFont(), text) <= area.getWidth()) {
            g.drawText(text, area, juce::Justification::centredLeft, false);
            return;
        }
}

void ModerEditor::drawSectionTitle(juce::Graphics& g, juce::Rectangle<int> panel, const juce::String& title,
                                   const juce::String& subtitle, juce::Colour accent, float subtitleIndent) const {
    using namespace moder;
    auto row = panel.reduced(18, 0).removeFromTop(kTitleHeight).toFloat();
    auto dot = row.removeFromLeft(10.0f).withSizeKeepingCentre(10.0f, 10.0f);
    g.setColour(accent);
    g.fillEllipse(dot);

    row.removeFromLeft(10.0f);
    g.setColour(theme::textStrong);
    g.setFont(theme::font(15.0f, true));
    const float titleW = juce::GlyphArrangement::getStringWidth(theme::font(15.0f, true), title) + 12.0f;
    g.drawText(title, row.removeFromLeft(titleW), juce::Justification::centredLeft);

    row.removeFromLeft(subtitleIndent);
    g.setColour(theme::textMuted);
    g.setFont(theme::font(11.5f));
    drawFittingHint(g, {subtitle}, row);
}

void ModerEditor::paint(juce::Graphics& g) {
    using namespace moder;

    // Background: soft white gradient
    g.setGradientFill(juce::ColourGradient(theme::backgroundTop, 0.0f, 0.0f, theme::background, 0.0f,
                                           static_cast<float>(getHeight()), false));
    g.fillAll();

    // Rainbow accent stripe
    juce::ColourGradient stripe(theme::saw, 0.0f, 0.0f, theme::tri, static_cast<float>(getWidth()), 0.0f, false);
    stripe.addColour(0.33, theme::pulse);
    stripe.addColour(0.66, theme::sine);
    g.setGradientFill(stripe);
    g.fillRect(0, 0, getWidth(), 4);

    // Everything else is laid out at the designed size, scaled to the editor
    g.addTransform(designTransform());

    // Header
    auto header = headerArea_.toFloat();
    g.setColour(theme::textStrong);
    g.setFont(theme::font(30.0f, true).withExtraKerningFactor(0.12f));
    g.drawText("MODER", header.removeFromLeft(150.0f), juce::Justification::centredLeft);

    auto brand = header.removeFromLeft(130.0f);
    g.setColour(theme::textMuted);
    g.setFont(theme::font(11.0f, true).withExtraKerningFactor(0.25f));
    g.drawText("GARGOYLE", brand.removeFromTop(brand.getHeight() * 0.5f), juce::Justification::bottomLeft);
    g.setFont(theme::font(11.0f));
    g.drawText("hybrid synthesizer", brand, juce::Justification::topLeft);

    for (auto r : {oscArea_, matrixArea_, voiceArea_, envArea_, lfoArea_, modSeqArea_})
        ModerLookAndFeel::drawCard(g, r.toFloat());
    drawSectionTitle(g, oscArea_, "OSC", {}, theme::saw,
                     static_cast<float>(kOscTabsX + kOscTabsWidth - 64));
    drawSectionTitle(g, matrixArea_, "MATRIX", "32 routes  -  drag an ENV / LFO title onto a knob, or right-click it",
                     theme::textStrong);
    drawSectionTitle(g, voiceArea_, {}, voiceTabs_->getSelected() == 0 ? "all oscillators summed"
                                                                       : "global: after all voices",
                     voiceTabs_->getSelected() == 0 ? theme::filter2 : busColour(0), static_cast<float>(kVoiceTabsWidth - 4));

    g.setColour(theme::textMuted);
    g.setFont(theme::font(11.5f));
    const int stepPage = modSeqTabs_->getSelected();
    const bool seqPage = stepPage >= params::kNumModSeqs && stepPage < params::kNumModSeqs + params::kNumArpSeqs;
    const bool envPage = stepPage >= params::kNumModSeqs + params::kNumArpSeqs;
    const auto stepHintArea =
        modSeqTabs_->getBounds().withX(modSeqTabs_->getRight() + 14).withRight(modSeqPatterns_[0]->getX() - 14).toFloat();
    if (envPage)
        drawFittingHint(g, {"draw, drag points / curve handles  -  right-click for shapes",
                            "drag points / handles  -  right-click for shapes", "right-click for shapes"},
                        stepHintArea);
    else if (seqPage)
        drawFittingHint(g, {"drag onto an envelope gate to play  -  wheel nudges, right-click rests",
                            "drag onto a gate to play  -  right-click rests", "drag onto a gate to play"},
                        stepHintArea);
    else
        drawFittingHint(g, {"drag onto a knob  -  draw levels, drag a step's edge for width, its dot to bend, a shape onto steps",
                            "drag onto a knob  -  draw levels, drag edges for width, dots to bend",
                            "drag onto a knob  -  draw levels, edges, dots", "drag onto a knob"},
                        stepHintArea);

    // Envelope / LFO titles: the handle draws the source name; the hint follows it
    g.setColour(theme::textMuted);
    g.setFont(theme::font(11.5f));
    drawFittingHint(g, {"drag onto a knob"},
                    envHandle_->getBounds().withX(envHandle_->getRight() + 4).withRight(envArea_.getRight() - 18).toFloat());
    drawFittingHint(g, {"drag onto a knob"},
                    lfoHandle_->getBounds()
                        .withX(lfoHandle_->getRight() + 4)
                        .withRight(lfoArea_.getRight() - 18 - 124 - 6)
                        .toFloat()); // (the VOICE / GLOBAL switch sits at the right)
}

float ModerEditor::designScale() const {
    return getWidth() > 0 ? static_cast<float>(getWidth()) / static_cast<float>(kWidth) : 1.0f;
}

juce::AffineTransform ModerEditor::designTransform() const {
    return juce::AffineTransform::scale(designScale());
}

juce::Rectangle<int> ModerEditor::designBounds() const {
    return {0, 0, kWidth, kHeight};
}

void ModerEditor::resized() {
    if (sizeRestored_ && getWidth() > 0 && uiProp(kUiWidth, kWidth, 0, kWidth * 4) != getWidth())
        setUiProp(kUiWidth, getWidth());
    auto bounds = designBounds().reduced(kMargin);
    bounds.removeFromTop(4);
    headerArea_ = bounds.removeFromTop(52);
    bounds.removeFromTop(10);
    {
        settings_->setBounds(headerArea_.removeFromRight(36).withSizeKeepingCentre(34, 34));
        headerArea_.removeFromRight(4);
        routing_->setBounds(headerArea_.removeFromRight(36).withSizeKeepingCentre(34, 34));
        headerArea_.removeFromRight(10);
        auto knobs = headerArea_.removeFromRight(2 * 70).withTrimmedTop(-4).withTrimmedBottom(-6);
        mainPan_->setBounds(knobs.removeFromRight(70));
        mainVolume_->setBounds(knobs);
        // Voicing strip: centred in the header, between the brand and the main knobs
        auto brandless = headerArea_.withTrimmedLeft(150 + 130);
        patchBar_->setBounds(brandless.removeFromLeft(360).withSizeKeepingCentre(360, 36));
        auto strip = brandless.withTrimmedLeft(10);
        voicing_->setBounds(strip.withSizeKeepingCentre(std::min(strip.getWidth(), moder::VoicingPanel::preferredWidth), 40));
    }

    modSeqArea_ = bounds.removeFromBottom(kModSeqHeight); // full-width band; keeps OSC at its designed height
    bounds.removeFromBottom(kGap);
    oscArea_ = bounds.removeFromLeft(kOscWidth);
    bounds.removeFromLeft(kGap);
    auto middle = bounds.removeFromLeft(kMiddleWidth);
    bounds.removeFromLeft(kGap);
    auto right = bounds;
    matrixArea_ = middle.removeFromTop(kMatrixHeight);
    middle.removeFromTop(kGap);
    voiceArea_ = middle;
    envArea_ = right.removeFromTop((right.getHeight() - kGap) / 2);
    right.removeFromTop(kGap);
    lfoArea_ = right;

    if (osc_ != nullptr)
        osc_->setBounds(oscArea_);
    oscTabs_->setBounds(oscArea_.getX() + kOscTabsX, oscArea_.getY() + (kTitleHeight - 24) / 2 + 2, kOscTabsWidth, 24);

    auto layoutSource = [](juce::Rectangle<int> card, moder::ModSourceHandle& handle, moder::TabBar& tabs) {
        auto r = card.reduced(18, 0);
        handle.setBounds(r.removeFromTop(kTitleHeight).withWidth(96).translated(-6, 0));
        tabs.setBounds(r.removeFromTop(kModTabsHeight));
        r.removeFromTop(10);
        r.removeFromBottom(14);
        return r;
    };
    const auto envPage = layoutSource(envArea_, *envHandle_, *envTabs_);
    const auto gateArea = envArea_.reduced(18, 0).removeFromTop(kTitleHeight).removeFromRight(110).withSizeKeepingCentre(110, 22);
    for (auto& e : envs_) {
        e->setBounds(envPage);
        e->gate.setBounds(gateArea);
    }
    const auto lfoPage = layoutSource(lfoArea_, *lfoHandle_, *lfoTabs_);
    const auto scopeArea = lfoArea_.reduced(18, 0).removeFromTop(kTitleHeight).removeFromRight(124).withSizeKeepingCentre(124, 22);
    for (auto& l : lfos_) {
        l->setBounds(lfoPage);
        l->scope.setBounds(scopeArea);
    }
    matrix_->setBounds(matrixArea_.reduced(18, 0).withTrimmedTop(kTitleHeight).withTrimmedBottom(14));

    voiceLanes_->setBounds(voiceArea_.reduced(18, 0).withTrimmedTop(kTitleHeight).withTrimmedBottom(14));
    buses_->setBounds(voiceLanes_->getBounds());
    voiceTabs_->setBounds(voiceArea_.getX() + 18 + 20, voiceArea_.getY() + (kTitleHeight - 24) / 2 + 2, kVoiceTabsWidth, 24);
    for (auto& q : modSeqs_)
        q->setBounds(modSeqArea_.reduced(18, 0).withTrimmedTop(kTitleHeight).withTrimmedBottom(14));
    modSeqHandle_->setBounds(modSeqArea_.reduced(18, 0).removeFromTop(kTitleHeight).withWidth(kModSeqHandleWidth).translated(-6, 0));
    modSeqTabs_->setBounds(modSeqHandle_->getRight() + 8, modSeqArea_.getY() + (kTitleHeight - 24) / 2 + 2, kModSeqTabsWidth, 24);
    for (auto& q : arpSeqs_)
        q->setBounds(modSeqs_[0]->getBounds());
    for (auto& q : modSeqPatterns_)
        q->setBounds(modSeqTabs_->getBounds().withX(modSeqArea_.getRight() - 18 - kModSeqPatternsWidth).withWidth(kModSeqPatternsWidth));
    for (auto& q : arpSeqPatterns_)
        q->setBounds(modSeqPatterns_[0]->getBounds());
    for (auto& q : envSeqs_)
        q->setBounds(modSeqs_[0]->getBounds());
    for (auto& q : envSeqPatterns_)
        q->setBounds(modSeqPatterns_[0]->getBounds());
    cardsArea_ = oscArea_.getUnion(modSeqArea_).getUnion(lfoArea_);
    if (view_ != nullptr) {
        view_->setBounds(cardsArea_);
        view_->setTransform(designTransform());
    }
    if (overlay_ != nullptr)
        overlay_->setBounds(designBounds());
    // Children are laid out in design coordinates and scaled; the wire overlay works in editor coordinates
    const auto t = designTransform();
    for (auto* c : getChildren())
        if (c != &wires_ && c != &tooltips_ && c != resizableCorner.get()) // JUCE places the corner in editor coordinates
            c->setTransform(t);
    wires_.setBounds(getLocalBounds());
}
