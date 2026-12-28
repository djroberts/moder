#pragma once

#include "../PluginProcessor.h"
#include "Knob.h"
#include "LanePanel.h"

namespace moder
{

/** Accent colour of a bus effect type (aptum's FX colours). */
juce::Colour fxColour (int type);

/** One bus effect (a slot of a bus): type, on / off, mode, its knobs (named per type) and mix. A compressor
    also shows its gain reduction. Rebuilt by its owner when the slot's type changes. */
class BusFxEditor final : public juce::Component, private juce::Timer
{
public:
    BusFxEditor (ModerProcessor&, int bus, int slot);
    ~BusFxEditor() override;

    void paint (juce::Graphics&) override;
    void resized() override;

    const int bus, slot, pool, type;

private:
    void timerCallback() override;

    ModerProcessor& processor;
    juce::ComboBox typeBox, modeBox;
    juce::ToggleButton onButton;
    std::vector<std::unique_ptr<class BusFxBinding>> bindings;   // on, mode
    std::vector<std::unique_ptr<Knob>> knobs;   // the type's own, then Mix
    juce::Rectangle<int> meterArea, infoArea, modeLabel;
    float shownReduction = 0.0f;
};

/** The global buses, after all voices: Bus 1..3 (fed by the voice lanes routed to them; their effects, then
    volume and pan, then into main) and Main (the main lanes and the buses; its effects run last). Each
    column lists its effects in order: + adds one, drag to reorder, click to edit, right-click for type /
    bypass / remove. The selected effect's editor sits below. */
class BusPanel final : public juce::Component, private juce::Timer
{
public:
    explicit BusPanel (ModerProcessor&);
    ~BusPanel() override;

    void paint (juce::Graphics&) override;
    void resized() override;

    /** True when any bus has an effect switched on (for the tab badge). */
    static bool anyActive (ModerProcessor&);

    /** Selects a bus effect (bus * params::kBusFxPool + place in its chain); -1 closes the editor. */
    void select (int index);

    class Column;
    class OutTag;

private:
    friend class Column;
    void timerCallback() override;
    void refresh();
    void showAddMenu (int bus, juce::Component& target);
    void showFxMenu (int bus, int slot, juce::Component& target);

    ModerProcessor& processor;
    std::array<std::unique_ptr<Column>, params::kNumFxBuses> columns;
    std::array<std::unique_ptr<OutTag>, params::kNumBuses> outTags;   // where bus 1..3 goes
    int shownRouting = -1;
    std::unique_ptr<BusFxEditor> editor;
    juce::TextButton closeButton;
    int selected = -1;
    juce::String shownStructure;
    juce::Rectangle<int> hintArea, gridArea, editorWell, editorTitle, editorArea;
};

} // namespace moder
