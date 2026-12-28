#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include "PluginProcessor.h"
#include "ui/BusPanel.h"
#include "ui/DxBrowser.h"
#include "ui/EnvPanel.h"
#include "ui/LanePanel.h"
#include "ui/LfoPanel.h"
#include "ui/ModUI.h"
#include "ui/ModerLookAndFeel.h"
#include "ui/OscPanel.h"
#include "ui/PatchBar.h"
#include "ui/RoutingView.h"
#include "ui/ModSeqPanel.h"
#include "ui/ArpSeqPanel.h"
#include "ui/EnvSeqPanel.h"
#include "ui/TabBar.h"
#include "ui/VoicingPanel.h"

/** aptum's look: soft gradient background, rainbow stripe, header, white cards with section titles.
    Left: the oscillators (tabs 1..8, one shown at a time). Middle: the mod matrix, then the voice lanes.
    Right: the envelopes, then the LFOs; each card's title is a handle that drags its shown source onto
    any knob. */
class ModerEditor final : public juce::AudioProcessorEditor, public moder::ModMenuHost, public moder::OverlayHost,
                          private juce::Timer {
public:
    explicit ModerEditor(ModerProcessor&);
    ~ModerEditor() override;

    void paint(juce::Graphics&) override;
    void resized() override;

    void showModMenu(moder::Knob&) override;

    // Settings, the DX7 browser: one modal overlay at a time (see moder::OverlayHost).
    void showOverlay(std::unique_ptr<moder::Overlay>) override;
    void closeOverlay() override;
    void showView(std::unique_ptr<moder::OverlayContent>) override;
    moder::OverlayContent* view() const { return view_.get(); } // for tests
    moder::Overlay* overlay() const { return overlay_.get(); } // for tests

    // For tests: show a modulation page (0..7 envelopes, 8..15 LFOs; 16, the matrix, is always shown).
    void showModPage(int page) {
        if (page < kPageLfo1)
            envTabs_->setSelected(page);
        else if (page < kPageMatrix)
            lfoTabs_->setSelected(page - kPageLfo1);
    }

    // The voice card's tab: 0 = voice lanes, 1 = buses.
    void showVoiceTab(int tab) {
        voiceTabs_->setSelected(tab);
        applyVoiceTab(tab);
    }

    // The routing view (header button): the patch's signal flow over the cards; toggles.
    void toggleRouting();
    // Opens the card of a routing view node (closing the view).
    void navigateTo(const moder::RoutingNode&);

private:
    void applyVoiceTab(int tab);
    enum { kPageEnv1 = 0, kPageLfo1 = params::kNumEnvs, kPageMatrix = kPageLfo1 + params::kNumLfos, kNumModPages = kPageMatrix + 1 };

    void timerCallback() override;
    // The layout's designed size, scaled to the editor's size (fixed aspect ratio)
    float designScale() const;
    juce::AffineTransform designTransform() const;
    juce::Rectangle<int> designBounds() const;
    int uiProp(const juce::Identifier&, int fallback, int lo, int hi) const;
    void setUiProp(const juce::Identifier&, int value);
    void showOsc(int osc);
    juce::Rectangle<int> ampEnvBounds() const;
    void layoutAmpEnv();
    void showEnv(int index);
    void showLfo(int index);
    void refreshModulation();
    moder::Knob* knobAt(juce::Point<float> posInEditor);
    bool dropTargetAt(juce::Point<float> posInEditor, juce::String& destId, juce::Rectangle<float>& area);
    void showGateMenu(moder::GateSocket&);
    void sourceDragged(int source, const juce::MouseEvent&);
    void sourceDropped(int source, const juce::MouseEvent&);
    bool addRoute(int source, const juce::String& destId);
    juce::String dropNote(int source, const juce::String& destId) const;
    void drawSectionTitle(juce::Graphics&, juce::Rectangle<int> panel, const juce::String& title,
                          const juce::String& subtitle, juce::Colour accent, float subtitleIndent = 0.0f) const;

    ModerProcessor& processor_;
    moder::ModerLookAndFeel lookAndFeel_;
    juce::TooltipWindow tooltips_{this, 600};

    // Created after the look-and-feel is set, so sliders build their value boxes with it.
    std::unique_ptr<moder::OscPanel> osc_; // the shown oscillator (rebuilt when another is picked)
    std::unique_ptr<moder::TabBar> oscTabs_;
    std::unique_ptr<moder::Selector> ampEnv_; // the shown oscillator's amp envelope (title row, right)
    std::unique_ptr<moder::TabBar> envTabs_, lfoTabs_;
    std::unique_ptr<moder::ModSourceHandle> envHandle_, lfoHandle_;
    std::array<std::unique_ptr<moder::EnvPanel>, params::kNumEnvs> envs_;
    std::array<std::unique_ptr<moder::LfoPanel>, params::kNumLfos> lfos_;
    std::unique_ptr<moder::ModMatrixPanel> matrix_;
    std::unique_ptr<moder::LanePanel> voiceLanes_;
    std::unique_ptr<moder::BusPanel> buses_;
    std::unique_ptr<moder::TabBar> voiceTabs_; // Voice lanes | Buses
    std::unique_ptr<moder::VoicingPanel> voicing_;  // header: Poly / Mono / Legato, glide
    std::unique_ptr<moder::Knob> mainVolume_, mainPan_; // header, top right: mirrors of the Main bus knobs
    std::array<std::unique_ptr<moder::ModSeqPanel>, params::kNumModSeqs> modSeqs_; // mod sequencers (mod sources Mod Seq 1..4)
    std::array<std::unique_ptr<moder::PatternBar>, params::kNumModSeqs> modSeqPatterns_; // in the title row
    std::array<std::unique_ptr<moder::ArpSeqPanel>, params::kNumArpSeqs> arpSeqs_; // arp sequencers
    std::array<std::unique_ptr<moder::PatternBar>, params::kNumArpSeqs> arpSeqPatterns_;
    std::array<std::unique_ptr<moder::EnvSeqPanel>, params::kNumEnvSeqs> envSeqs_; // envelope sequencers
    std::array<std::unique_ptr<moder::PatternBar>, params::kNumEnvSeqs> envSeqPatterns_;
    // The bottom band's tabs: MOD 1..4 (mod sequencers), then ARP 1..4 (arp sequencers)
    std::unique_ptr<moder::TabBar> modSeqTabs_;
    std::unique_ptr<moder::ModSourceHandle> modSeqHandle_;
    void showStepPage(int page);
    moder::WireOverlay wires_;
    std::unique_ptr<moder::IconButton> settings_; // header, top right
    std::unique_ptr<moder::IconButton> routing_;  // header, left of settings: the routing view
    std::unique_ptr<moder::PatchBar> patchBar_;   // header, after the brand
    std::unique_ptr<moder::OverlayContent> view_, closingView_; // a card covering the other cards (zone editor)
    juce::Rectangle<int> cardsArea_;
    std::unique_ptr<moder::Overlay> overlay_, closing_; // closing_: removed, deleted after the callback that closed it
    int shownOsc_ = 1;
    bool sizeRestored_ = false; // resized() records the width only after the saved one is applied

    juce::Rectangle<int> headerArea_, oscArea_, matrixArea_, voiceArea_, envArea_, lfoArea_, modSeqArea_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ModerEditor)
};
