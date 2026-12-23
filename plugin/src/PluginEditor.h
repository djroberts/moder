#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include "PluginProcessor.h"
#include "ui/BusPanel.h"
#include "ui/EnvPanel.h"
#include "ui/LanePanel.h"
#include "ui/LfoPanel.h"
#include "ui/ModUI.h"
#include "ui/ModerLookAndFeel.h"
#include "ui/OscPanel.h"
#include "ui/SeqPanel.h"
#include "ui/TabBar.h"
#include "ui/VoicingPanel.h"

/** aptum's look: soft gradient background, rainbow stripe, header, white cards with section titles.
    Left: the oscillators (tabs 1..8, one shown at a time). Middle: the mod matrix, then the voice lanes.
    Right: the envelopes, then the LFOs; each card's title is a handle that drags its shown source onto
    any knob. */
class ModerEditor final : public juce::AudioProcessorEditor, public moder::ModMenuHost, private juce::Timer {
public:
    explicit ModerEditor(ModerProcessor&);
    ~ModerEditor() override;

    void paint(juce::Graphics&) override;
    void resized() override;

    void showModMenu(moder::Knob&) override;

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

private:
    void applyVoiceTab(int tab);
    enum { kPageEnv1 = 0, kPageLfo1 = params::kNumEnvs, kPageMatrix = kPageLfo1 + params::kNumLfos, kNumModPages = kPageMatrix + 1 };

    void timerCallback() override;
    void showOsc(int osc);
    juce::Rectangle<int> ampEnvBounds() const;
    void layoutAmpEnv();
    void showEnv(int index);
    void showLfo(int index);
    void refreshModulation();
    moder::Knob* knobAt(juce::Point<float> posInEditor);
    void sourceDragged(int source, const juce::MouseEvent&);
    void sourceDropped(int source, const juce::MouseEvent&);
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
    std::array<std::unique_ptr<moder::SeqPanel>, params::kNumSeqs> seqs_; // step sequencers (mod sources Seq 1..3)
    std::array<std::unique_ptr<moder::SeqPatternBar>, params::kNumSeqs> seqPatterns_; // in the title row
    std::unique_ptr<moder::TabBar> seqTabs_;
    std::unique_ptr<moder::ModSourceHandle> seqHandle_;
    void showSeq(int index);
    moder::WireOverlay wires_;
    int shownOsc_ = 1;

    juce::Rectangle<int> headerArea_, oscArea_, matrixArea_, voiceArea_, envArea_, lfoArea_, seqArea_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ModerEditor)
};
