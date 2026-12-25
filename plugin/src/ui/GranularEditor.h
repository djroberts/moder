#pragma once

#include "DxBrowser.h"
#include "Knob.h"
#include "../Parameters.h"
#include "../PluginProcessor.h"

#include "moder/Granular.h"

#include <juce_gui_extra/juce_gui_extra.h>

#include <array>
#include <memory>
#include <vector>

namespace moder
{

/** Min / max outlines of a granular source's zone, cached per source and zone. Message thread. */
class GrainPeaks
{
public:
    static constexpr int kColumns = 1024;
    struct Column { float lo, hi; };
    /** The outline of `region` of `src` (empty if it has no audio). */
    const std::vector<Column>& get (const GranularSource* src, int region);

private:
    const GranularSource* of = nullptr;
    int ofRegion = -1;
    std::vector<Column> cols;
};

/** Draws a granular slot: the zone's waveform, the loop from Position, the spray around the scan heads, the heads and the
    live grains (dots: size and brightness follow each grain's window). `region`: which zone (multisamples). */
void drawGranular (juce::Graphics&, ModerProcessor&, int slot, const GranularSource*, GrainPeaks&, juce::Rectangle<float> area,
                   juce::Colour accent, int region, bool detailed);

/** The editor of a Granular slot, a card over the whole editor (opened from the slot preview).

    The slot plays a cloud of short windowed grains from a sample (or the zone of an .sfz a note picks):

     Canvas:  the zone's waveform. Click / drag to set Position, drag the loop's end handle (or shift-drag) to set its
              length. Grains show live as dots, the scan heads as lines, the spray as a band around them.
     Scan:    Loop / Once / Ping-Pong over the loop from Position, or Freeze (Position scrubs). Speed, Loop, Start Rand.
     Grains:  emission by Density (grains overlapping), Sync (one per note value) or Pitch (one per cycle of the played
              note: pulsar / formant tones); Jitter, Max grains.
     Shape:   window (Hann, Gauss, Triangle, Tukey, Perc, Swell, Rect) and Skew, Size (ms or synced), Pitch, Glide,
              Key Track, Root.
     Random:  per grain Spray, Pitch (quantised: semitones, octaves, fifths, major, minor), Pan, Level, Size, Reverse.
     Macros:  the slot's four warp amounts are Size, Density, Spray and Chaos (scales every random amount), all mod
              destinations.

    SURPRISE rolls a new cloud from a set of recipes. Files dropped on the editor become the source. */
class GranularEditorPanel final : public OverlayContent,
                                  public juce::FileDragAndDropTarget,
                                  private juce::Timer
{
public:
    GranularEditorPanel (ModerProcessor&, int slotKey);
    ~GranularEditorPanel() override;

    void paint (juce::Graphics&) override;
    void resized() override;
    bool keyPressed (const juce::KeyPress&) override;
    void opened() override;

    bool isInterestedInFileDrag (const juce::StringArray&) override;
    void filesDropped (const juce::StringArray&, int x, int y) override;

    class Canvas;
    class Dial;
    class Chips;
    class WindowView;

private:
    friend class Canvas;
    void timerCallback() override;
    void refresh();
    void surprise();
    void loadMenu();
    void browse();
    float value (int field) const { return processor.granularValue (slot, field); }
    void set (int field, float v) { processor.setGranularValue (slot, field, v); }
    void setPosition (float v);
    void beginPositionGesture();
    void endPositionGesture();

    ModerProcessor& processor;
    const int slot;
    const juce::Colour accent;
    std::shared_ptr<const GranularSource> source;
    int viewRegion = 0;
    juce::String recipe;
    double recipeShown = 0.0;

    std::unique_ptr<Canvas> canvas;
    std::unique_ptr<WindowView> windowView;
    std::unique_ptr<Chips> scanMode, emitMode, quantMode, windowsA, windowsB, sizeMode;
    std::vector<std::unique_ptr<Dial>> dials;   // each bound to a params::GranularField (see the "field" property)
    std::unique_ptr<Knob> position;
    std::array<std::unique_ptr<Knob>, kNumGranularMacros> macros;
    juce::TextButton loadButton { "LOAD" }, surpriseButton { "SURPRISE" }, resetButton { "RESET" }, regionButton;
    IconButton closeButton { IconButton::Icon::Close, "Close (Esc)" };
    std::unique_ptr<juce::FileChooser> chooser;
    juce::Rectangle<int> headerArea, canvasPanel, shapePanel, scanPanel, grainsPanel, randomPanel, macroPanel;
    juce::Random random;
};

void showGranularEditor (juce::Component& from, ModerProcessor&, int slotKey);

} // namespace moder
