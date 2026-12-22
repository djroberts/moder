#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include "PluginProcessor.h"
#include "ui/EnvPanel.h"
#include "ui/ModerLookAndFeel.h"
#include "ui/OscPanel.h"

/** aptum's look: soft gradient background, rainbow stripe, header, white cards with section titles. */
class ModerEditor final : public juce::AudioProcessorEditor {
public:
    explicit ModerEditor(ModerProcessor&);
    ~ModerEditor() override;

    void paint(juce::Graphics&) override;
    void resized() override;

private:
    void drawSectionTitle(juce::Graphics&, juce::Rectangle<int> panel, const juce::String& title,
                          const juce::String& subtitle, juce::Colour accent) const;

    moder::ModerLookAndFeel lookAndFeel_;
    juce::TooltipWindow tooltips_{this, 600};

    // Created after the look-and-feel is set, so sliders build their value boxes with it.
    std::unique_ptr<moder::OscPanel> osc_;
    std::unique_ptr<moder::EnvPanel> env_;

    juce::Rectangle<int> headerArea_, oscArea_, envArea_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ModerEditor)
};
