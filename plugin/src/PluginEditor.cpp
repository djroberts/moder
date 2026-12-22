#include "PluginEditor.h"

#include "ui/Theme.h"

namespace {

constexpr int kMargin = 16;
constexpr int kTitleHeight = 40;
constexpr int kWidth = 1190;
constexpr int kHeight = 814;

} // namespace

ModerEditor::ModerEditor(ModerProcessor& p)
    : AudioProcessorEditor(&p) {
    setLookAndFeel(&lookAndFeel_);

    osc_ = std::make_unique<moder::OscPanel>(p);
    env_ = std::make_unique<moder::EnvPanel>(p.state(), 1, moder::theme::env,
                                             [&p](std::array<float, moder::EnvelopeDisplay::maxVoices>& pos) {
                                                 p.uiVoices().newest(pos, moder::EnvelopeDisplay::maxDrawnVoices);
                                             });
    addAndMakeVisible(*osc_);
    addAndMakeVisible(*env_);
    // Children were built before they had a parent (default look-and-feel): let them pick ours up,
    // e.g. sliders recreate their value boxes (as aptum does by re-setting its look-and-feel).
    sendLookAndFeelChange();
    setSize(kWidth, kHeight);
}

ModerEditor::~ModerEditor() {
    osc_.reset();
    env_.reset();
    setLookAndFeel(nullptr);
}

void ModerEditor::drawSectionTitle(juce::Graphics& g, juce::Rectangle<int> panel, const juce::String& title,
                                   const juce::String& subtitle, juce::Colour accent) const {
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

    for (auto r : {oscArea_, envArea_})
        ModerLookAndFeel::drawCard(g, r.toFloat());
    drawSectionTitle(g, oscArea_, "OSC 1", "8 generator slots on one shared phase", theme::saw);
    drawSectionTitle(g, envArea_, "ENV 1", "amp  -  drag the nodes, right-drag A / D / R knobs to bend", theme::env);
}

void ModerEditor::resized() {
    auto bounds = getLocalBounds().reduced(kMargin);
    bounds.removeFromTop(4);
    headerArea_ = bounds.removeFromTop(52);
    bounds.removeFromTop(10);

    oscArea_ = bounds.removeFromLeft(700);
    bounds.removeFromLeft(14);
    envArea_ = bounds;

    osc_->setBounds(oscArea_);
    env_->setBounds(envArea_);
}
