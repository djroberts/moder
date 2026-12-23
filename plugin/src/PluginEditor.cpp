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
constexpr int kSeqHeight = 200;   // full-width bottom band
constexpr int kHeight = 910 + kSeqHeight + kGap;
constexpr int kMatrixHeight = 300;
constexpr int kModTabsHeight = 26;
constexpr int kOscTabsX = 88;    // from the OSC card's left edge, after the title
constexpr int kOscTabsWidth = 300;
constexpr int kAmpEnvWidth = 96;  // the amp envelope selector, right of the OSC title row
constexpr int kVoiceTabsWidth = 190; // the voice card's Voice lanes | Buses tabs, in its title row
constexpr int kSeqTabsWidth = 240;
constexpr int kSeqHandleWidth = 96;
constexpr int kSeqPatternsWidth = 340; // pattern + CC selectors, right of the SEQ title row

const juce::StringArray kEnvNames{"ENV 1", "ENV 2", "ENV 3", "ENV 4", "ENV 5", "ENV 6", "ENV 7", "ENV 8"};
const juce::StringArray kLfoNames{"LFO 1", "LFO 2", "LFO 3", "LFO 4", "LFO 5", "LFO 6", "LFO 7", "LFO 8"};
const juce::StringArray kSeqNames{"SEQ 1", "SEQ 2", "SEQ 3"};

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

} // namespace

ModerEditor::ModerEditor(ModerProcessor& p)
    : AudioProcessorEditor(&p), processor_(p) {
    setLookAndFeel(&lookAndFeel_);
    tooltips_.setOpaque(false); // the bubble is rounded with a shadow margin: let the editor show through

    oscTabs_ = std::make_unique<moder::TabBar>(
        [] { juce::StringArray l; for (int o = 1; o <= params::kNumOscs; ++o) l.add(juce::String(o)); return l; }(),
        std::vector<juce::Colour>{moder::theme::saw});
    oscTabs_->onChange = [this](int i) { showOsc(i + 1); };
    oscTabs_->setTooltip("Oscillators: each has 8 slots on one shared phase, then lanes");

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
    for (auto& l : lfos_)
        addChildComponent(*l);
    addAndMakeVisible(*matrix_);
    addAndMakeVisible(*envTabs_);
    addAndMakeVisible(*lfoTabs_);
    envTabs_->onChange = [this](int i) { showEnv(i); };
    lfoTabs_->onChange = [this](int i) { showLfo(i); };

    voiceLanes_ = std::make_unique<moder::LanePanel>(p, params::kVoicePath, moder::theme::filter2);
    addAndMakeVisible(*voiceLanes_);
    buses_ = std::make_unique<moder::BusPanel>(p);
    addChildComponent(*buses_);
    voiceTabs_ = std::make_unique<moder::TabBar>(juce::StringArray{"VOICE LANES", "BUSES"},
                                                 std::vector<juce::Colour>{moder::theme::filter2, moder::busColour(0)});
    voiceTabs_->setTooltip("Voice lanes: all oscillators summed, per voice. Buses: global effects after all voices");
    voiceTabs_->onChange = [this](int i) { applyVoiceTab(i); };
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
    // Step sequencer card: tabs, and a title handle that drags the shown sequencer onto a knob
    const auto seqColour = moder::modSourceColour(static_cast<int>(moder::ModSource::Seq1));
    for (int q = 0; q < params::kNumSeqs; ++q) {
        seqs_[static_cast<size_t>(q)] = std::make_unique<moder::SeqPanel>(p, q, seqColour);
        addChildComponent(*seqs_[static_cast<size_t>(q)]);
        seqPatterns_[static_cast<size_t>(q)] = std::make_unique<moder::SeqPatternBar>(p, q, seqColour);
        addChildComponent(*seqPatterns_[static_cast<size_t>(q)]);
    }
    seqTabs_ = std::make_unique<moder::TabBar>(kSeqNames, std::vector<juce::Colour>{seqColour});
    seqTabs_->onChange = [this](int i) { showSeq(i); };
    addAndMakeVisible(*seqTabs_);
    seqHandle_ = std::make_unique<moder::ModSourceHandle>();
    seqHandle_->onDrag = [this](int s, const juce::MouseEvent& e) { sourceDragged(s, e); };
    seqHandle_->onDrop = [this](int s, const juce::MouseEvent& e) { sourceDropped(s, e); };
    addAndMakeVisible(*seqHandle_);
    showSeq(0);
    showOsc(1);
    showEnv(0);
    showLfo(0);
    addAndMakeVisible(wires_);
    // Children were built before they had a parent (default look-and-feel): let them pick ours up,
    // e.g. sliders recreate their value boxes (as aptum does by re-setting its look-and-feel).
    sendLookAndFeelChange();
    setSize(kWidth, kHeight);
    timerCallback();
    startTimerHz(15);
}

ModerEditor::~ModerEditor() {
    stopTimer();
    ampEnv_.reset();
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
    seqTabs_.reset();
    seqHandle_.reset();
    for (auto& q : seqs_)
        q.reset();
    for (auto& q : seqPatterns_)
        q.reset();
    setLookAndFeel(nullptr);
}

juce::Rectangle<int> ModerEditor::ampEnvBounds() const {
    return {oscArea_.getRight() - 18 - kAmpEnvWidth, oscArea_.getY() + (kTitleHeight - 24) / 2 + 2, kAmpEnvWidth, 24};
}

void ModerEditor::layoutAmpEnv() {
    if (ampEnv_ != nullptr) {
        ampEnv_->setBounds(ampEnvBounds());
        ampEnv_->toFront(false);
        wires_.toFront(false);
    }
}

void ModerEditor::showOsc(int osc) {
    if (osc_ != nullptr && osc == shownOsc_)
        return;
    shownOsc_ = osc;
    osc_ = std::make_unique<moder::OscPanel>(processor_, osc);
    addAndMakeVisible(*osc_);
    osc_->sendLookAndFeelChange();
    addAndMakeVisible(*oscTabs_); // above the panel (it sits in the panel's title row)
    oscTabs_->toFront(false);
    wires_.toFront(false);
    ampEnv_ = std::make_unique<moder::Selector>(processor_.state(), params::oscAmpEnvId(osc), moder::theme::env,
                                                "Amp envelope: the envelope shaping this oscillator's volume. Its amount is the "
                                                "volume; route velocity to it for velocity response. None: full volume while the "
                                                "voice plays");
    addAndMakeVisible(*ampEnv_);
    ampEnv_->sendLookAndFeelChange();
    osc_->setBounds(oscArea_);
    layoutAmpEnv();
    repaint(oscArea_);
}

void ModerEditor::showEnv(int index) {
    for (int e = 0; e < params::kNumEnvs; ++e)
        envs_[static_cast<size_t>(e)]->setVisible(e == index);
    envHandle_->setSource(pageSource(kPageEnv1 + index), kEnvNames[index], true);
    repaint(envArea_);
}

void ModerEditor::showLfo(int index) {
    for (int l = 0; l < params::kNumLfos; ++l)
        lfos_[static_cast<size_t>(l)]->setVisible(l == index);
    lfoHandle_->setSource(pageSource(kPageLfo1 + index), kLfoNames[index], true);
    repaint(lfoArea_);
}

void ModerEditor::showSeq(int index) {
    for (int q = 0; q < params::kNumSeqs; ++q) {
        seqs_[static_cast<size_t>(q)]->setVisible(q == index);
        seqPatterns_[static_cast<size_t>(q)]->setVisible(q == index);
    }
    seqHandle_->setSource(static_cast<int>(moder::seqModSource(index)), kSeqNames[index], true);
    repaint(seqArea_);
}

void ModerEditor::applyVoiceTab(int tab) {
    voiceLanes_->setVisible(tab == 0);
    buses_->setVisible(tab == 1);
    repaint(voiceArea_);
}

void ModerEditor::timerCallback() {
    // Dot on the oscillators that play something (the shown one has no dot: it is selected)
    for (int o = 1; o <= params::kNumOscs; ++o)
        oscTabs_->setBadge(o - 1, moder::OscPanel::anySlotOn(processor_, o), moder::theme::saw);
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
    };
    std::vector<Route> routes;
    auto& s = processor_.state();
    for (int m = 0; m < params::kNumModSlots; ++m) {
        const int src = juce::roundToInt(s.getRawParameterValue(params::modId(m, "src"))->load());
        const bool on = s.getRawParameterValue(params::modId(m, "on"))->load() > 0.5f;
        const auto dest = processor_.modDest(m);
        if (on && src != 0 && dest.isNotEmpty())
            routes.push_back({m, src, s.getRawParameterValue(params::modId(m, "amt"))->load(),
                              s.getRawParameterValue(params::modId(m, "bipolar"))->load() > 0.5f, dest});
    }

    // Tab dots: the sources in use
    for (int page = 0; page < kPageMatrix; ++page) {
        const int src = pageSource(page);
        const bool used = std::any_of(routes.begin(), routes.end(), [src](const Route& r) { return r.source == src; });
        if (page < kPageLfo1)
            envTabs_->setBadge(page, used, moder::modSourceColour(src));
        else
            lfoTabs_->setBadge(page - kPageLfo1, used, moder::modSourceColour(src));
    }

    for (int q = 0; q < params::kNumSeqs; ++q) {
        const int src = static_cast<int>(moder::seqModSource(q));
        seqTabs_->setBadge(q, std::any_of(routes.begin(), routes.end(), [src](const Route& r) { return r.source == src; }),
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
                rings.push_back({moder::modSourceColour(r.source), r.amount, r.bipolar});
                live = ui.modOffset[static_cast<size_t>(r.slot)].load(std::memory_order_relaxed); // the destination's sum
            }
        k->setModulation(std::move(rings), live, d->id == k->paramID);
    }
}

void ModerEditor::showModMenu(moder::Knob& knob) {
    // Bus effect settings are not modulation destinations, nor host parameters: offer an automation slot
    int busPool = 0, busKey = 0;
    if (params::parseBusFxId(knob.paramID, busPool, busKey)) {
        const auto destId = knob.paramID;
        juce::PopupMenu menu;
        menu.addSectionHeader(processor_.modDestName(destId));
        const int a = processor_.automationSlotOf(destId);
        if (a >= 0)
            menu.addItem(2000 + a, "Remove host automation (A" + juce::String(a + 1) + ")");
        else
            menu.addItem(998, "Automate in host");
        juce::Component::SafePointer<ModerEditor> safe(this);
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&knob), [safe, destId](int id) {
            if (safe == nullptr || id <= 0)
                return;
            if (id >= 2000)
                safe->processor_.clearAutomation(id - 2000);
            else if (safe->processor_.assignAutomation(destId) < 0)
                juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::InfoIcon, "Automation",
                                                       "All " + juce::String(params::kNumAutomationSlots) +
                                                           " automation slots are in use.");
        });
        return;
    }
    const auto* d = params::findModDest(knob.paramID);
    if (d == nullptr)
        return;
    const auto destId = d->id;

    juce::PopupMenu menu;
    menu.addSectionHeader("Modulate " + processor_.modDestName(destId));
    juce::PopupMenu with;
    for (int src = 1; src < params::modSources.size(); ++src)
        with.addItem(src, params::modSources[src]);
    menu.addSubMenu("Add source", with);

    // Routes already on this destination: jump to them or remove them
    juce::PopupMenu remove;
    bool any = false;
    for (int m = 0; m < params::kNumModSlots; ++m)
        if (processor_.modDest(m) == destId) {
            const int src = juce::roundToInt(processor_.state().getRawParameterValue(params::modId(m, "src"))->load());
            remove.addItem(1000 + m, "Slot " + juce::String(m + 1) + ": " + params::modSources[src]);
            any = true;
        }
    if (any) {
        menu.addSubMenu("Remove", remove);
        menu.addItem(999, "Show in matrix");
    }
    // Inserts are not host parameters: offer an automation slot instead
    int fxPath = 0, fxSlot = 0, fxField = 0;
    if (params::parseFxId(destId, fxPath, fxSlot, fxField)) {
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
            self.matrix_->showSlot(self.processor_.addModRoute(id, destId));
        }
        self.refreshModulation();
    });
}

moder::Knob* ModerEditor::knobAt(juce::Point<float> pos) {
    for (auto* c = getComponentAt(pos.toInt()); c != nullptr && c != this; c = c->getParentComponent())
        if (auto* k = dynamic_cast<moder::Knob*>(c))
            return params::findModDest(k->paramID) != nullptr ? k : nullptr;
    return nullptr;
}

void ModerEditor::sourceDragged(int source, const juce::MouseEvent& e) {
    auto* handle = e.eventComponent;
    const auto start = getLocalPoint(handle, juce::Point<float>(11.0f, static_cast<float>(handle->getHeight()) * 0.5f));
    const auto end = e.getEventRelativeTo(this).position;

    juce::Rectangle<float> target;
    juce::String name;
    wires_.setVisible(false); // not in the way of the hit test
    if (auto* k = knobAt(end)) {
        target = getLocalArea(k, k->getDialBounds());
        name = processor_.modDestName(params::findModDest(k->paramID)->id);
    }
    wires_.setVisible(true);
    wires_.toFront(false);
    wires_.show(start, end, moder::modSourceColour(source), target, name);
}

void ModerEditor::sourceDropped(int source, const juce::MouseEvent& e) {
    wires_.hide();
    wires_.setVisible(false);
    auto* k = knobAt(e.getEventRelativeTo(this).position);
    wires_.setVisible(true);
    if (k != nullptr) {
        matrix_->showSlot(processor_.addModRoute(source, params::findModDest(k->paramID)->id));
        refreshModulation();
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
    g.drawText(subtitle, row, juce::Justification::centredLeft);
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

    // Header
    auto header = headerArea_.toFloat();
    g.setColour(theme::textStrong);
    g.setFont(theme::font(30.0f, true).withExtraKerningFactor(0.12f));
    g.drawText("MODER", header.removeFromLeft(150.0f), juce::Justification::centredLeft);

    auto brand = header.removeFromLeft(260.0f);
    g.setColour(theme::textMuted);
    g.setFont(theme::font(11.0f, true).withExtraKerningFactor(0.25f));
    g.drawText("GARGOYLE", brand.removeFromTop(brand.getHeight() * 0.5f), juce::Justification::bottomLeft);
    g.setFont(theme::font(11.0f));
    g.drawText("wavetable synthesizer", brand, juce::Justification::topLeft);

    for (auto r : {oscArea_, matrixArea_, voiceArea_, envArea_, lfoArea_, seqArea_})
        ModerLookAndFeel::drawCard(g, r.toFloat());
    drawSectionTitle(g, oscArea_, "OSC", {}, theme::saw,
                     static_cast<float>(kOscTabsX + kOscTabsWidth - 64));
    drawSectionTitle(g, matrixArea_, "MATRIX", "32 routes  -  drag an ENV / LFO title onto a knob, or right-click it",
                     theme::textStrong);
    drawSectionTitle(g, voiceArea_, {}, voiceTabs_->getSelected() == 0 ? "all oscillators summed"
                                                                       : "global: after all voices, into main",
                     voiceTabs_->getSelected() == 0 ? theme::filter2 : busColour(0), static_cast<float>(kVoiceTabsWidth - 4));

    g.setColour(theme::textMuted);
    g.setFont(theme::font(11.5f));
    g.drawText("drag onto a knob  -  draw the steps, double-click one to reset it",
               seqTabs_->getBounds().withX(seqTabs_->getRight() + 14).withRight(seqPatterns_[0]->getX() - 14),
               juce::Justification::centredLeft);

    // Amp envelope selector label
    g.setColour(theme::textMuted);
    g.setFont(theme::font(11.5f, true));
    g.drawText("AMP", ampEnvBounds().translated(-44, 0).withWidth(38), juce::Justification::centredRight);

    // Envelope / LFO titles: the handle draws the source name; the hint follows it
    g.setColour(theme::textMuted);
    g.setFont(theme::font(11.5f));
    const juce::String envHint = "drag onto a knob";
    g.drawText(envHint, envHandle_->getBounds().withX(envHandle_->getRight() + 4).withRight(envArea_.getRight() - 18),
               juce::Justification::centredLeft);
    g.drawText("per voice  -  drag onto a knob",
               lfoHandle_->getBounds().withX(lfoHandle_->getRight() + 4).withRight(lfoArea_.getRight() - 18),
               juce::Justification::centredLeft);
}

void ModerEditor::resized() {
    auto bounds = getLocalBounds().reduced(kMargin);
    bounds.removeFromTop(4);
    headerArea_ = bounds.removeFromTop(52);
    bounds.removeFromTop(10);
    {
        auto knobs = headerArea_.removeFromRight(2 * 70).withTrimmedTop(-4).withTrimmedBottom(-6);
        mainPan_->setBounds(knobs.removeFromRight(70));
        mainVolume_->setBounds(knobs);
        // Voicing strip: centred in the header, between the brand and the main knobs
        auto strip = headerArea_.withTrimmedLeft(150 + 260);
        voicing_->setBounds(strip.withSizeKeepingCentre(std::min(strip.getWidth(), moder::VoicingPanel::preferredWidth), 40));
    }

    seqArea_ = bounds.removeFromBottom(kSeqHeight); // full-width band; keeps OSC at its designed height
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
    layoutAmpEnv();

    auto layoutSource = [](juce::Rectangle<int> card, moder::ModSourceHandle& handle, moder::TabBar& tabs) {
        auto r = card.reduced(18, 0);
        handle.setBounds(r.removeFromTop(kTitleHeight).withWidth(96).translated(-6, 0));
        tabs.setBounds(r.removeFromTop(kModTabsHeight));
        r.removeFromTop(10);
        r.removeFromBottom(14);
        return r;
    };
    const auto envPage = layoutSource(envArea_, *envHandle_, *envTabs_);
    for (auto& e : envs_)
        e->setBounds(envPage);
    const auto lfoPage = layoutSource(lfoArea_, *lfoHandle_, *lfoTabs_);
    for (auto& l : lfos_)
        l->setBounds(lfoPage);
    matrix_->setBounds(matrixArea_.reduced(18, 0).withTrimmedTop(kTitleHeight).withTrimmedBottom(14));

    voiceLanes_->setBounds(voiceArea_.reduced(18, 0).withTrimmedTop(kTitleHeight).withTrimmedBottom(14));
    buses_->setBounds(voiceLanes_->getBounds());
    voiceTabs_->setBounds(voiceArea_.getX() + 18 + 20, voiceArea_.getY() + (kTitleHeight - 24) / 2 + 2, kVoiceTabsWidth, 24);
    for (auto& q : seqs_)
        q->setBounds(seqArea_.reduced(18, 0).withTrimmedTop(kTitleHeight).withTrimmedBottom(14));
    seqHandle_->setBounds(seqArea_.reduced(18, 0).removeFromTop(kTitleHeight).withWidth(kSeqHandleWidth).translated(-6, 0));
    seqTabs_->setBounds(seqHandle_->getRight() + 8, seqArea_.getY() + (kTitleHeight - 24) / 2 + 2, kSeqTabsWidth, 24);
    for (auto& q : seqPatterns_)
        q->setBounds(seqTabs_->getBounds().withX(seqArea_.getRight() - 18 - kSeqPatternsWidth).withWidth(kSeqPatternsWidth));
    wires_.setBounds(getLocalBounds());
}
