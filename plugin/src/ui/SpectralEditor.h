#pragma once

#include "DxBrowser.h"
#include "Knob.h"

#include "moder/Spectral.h"

#include <juce_gui_extra/juce_gui_extra.h>

#include <array>
#include <functional>
#include <memory>

namespace moder
{

/** The editor of a Spectral slot, a card over the whole editor (opened from the slot preview's spectrogram).

    The slot resynthesises an analysed sample (or each zone of an .sfz): a scan head moves through its spectrogram and
    up to six lenses reshape what passes under them.

     Canvas: LENS tool: drag on empty space draws a lens of the type picked above, drag a lens to move it, its edges or
             corners to resize; click selects, double-click / delete removes, right-click offers types and actions,
             the wheel over a lens sets its amount, shift+wheel its param.
             PAINT tool (B toggles): paints that same effect type straight onto the spectrogram with a brush (Round,
             Spray, Harmonics: the stroke and its overtones, Band: the whole length at that height); alt or ERASE rubs
             out, [ ] or the wheel size the brush. Click the time ruler to set Position (both tools).
     Keys:   delete removes the selected lens, cmd+D duplicates it, esc deselects (again: closes), 1..9 pick the brush.
     Files:  audio files or an .sfz dropped on the editor become the slot's source.

    SURPRISE rolls a new lens constellation (and scan settings) from a set of recipes. Every change is live. */
class SpectralEditorPanel final : public OverlayContent,
                                  public juce::FileDragAndDropTarget,
                                  private juce::Timer
{
public:
    SpectralEditorPanel (ModerProcessor&, int slotKey);
    ~SpectralEditorPanel() override;

    void paint (juce::Graphics&) override;
    void resized() override;
    bool keyPressed (const juce::KeyPress&) override;
    void opened() override;

    bool isInterestedInFileDrag (const juce::StringArray&) override;
    void filesDropped (const juce::StringArray&, int x, int y) override;

    static juce::Colour lensColour (int type);

    class Canvas;
    class Dial;
    class Chips;

private:
    friend class Canvas;
    void timerCallback() override;
    void selectLens (int lens);
    void refreshInspector();
    void refreshGlobals();
    void setTool (bool paint);
    void surprise();
    void loadMenu();
    void browse();
    int freeLens() const;
    int addLens (int type, float t0, float t1, float f0, float f1);
    void removeLens (int lens);
    void duplicateLens (int lens);
    float lens (int l, int field) const;
    void setLens (int l, int field, float v);

    ModerProcessor& processor;
    const int slot;
    const juce::Colour accent;
    std::shared_ptr<const SpectralSource> source;
    int viewRegion = 0;   // which zone's spectrogram the canvas shows (multisamples)
    int selected = -1;    // lens
    int brush = 1;        // LensType of new lenses
    juce::String recipe;  // the last SURPRISE
    // Paint tool: the brush type is `brush`; its shape, size (px), hardness, strength and whether it erases
    bool painting = false;
    int brushShape = 0;   // Round, Spray, Harmonics, Band
    float brushSize = 22.0f, brushHardness = 0.4f, brushStrength = 1.0f;
    bool erasing = false;
    std::uint32_t paintVersion = 1; // bumped by every stroke (the canvas redraws its paint)
    double recipeShown = 0.0;

    std::unique_ptr<Canvas> canvas;
    std::unique_ptr<Chips> brushes, playMode, macroPick, toolPick, shapePick, erasePick;
    std::vector<std::unique_ptr<Dial>> paintDials; // size, hardness, strength, param
    juce::TextButton clearPaintType { "CLEAR THIS PAINT" }, clearPaintAll { "CLEAR ALL PAINT" };
    std::vector<std::unique_ptr<Dial>> globals;   // params::SpectralField order (minus Play)
    std::vector<std::unique_ptr<Dial>> lensDials; // amount, param, feather, drift, rate
    std::array<std::unique_ptr<Knob>, kNumSpectralMacros> macros;
    std::unique_ptr<Knob> position;
    juce::TextButton loadButton { "LOAD" }, surpriseButton { "SURPRISE" }, clearButton { "CLEAR LENSES" },
                     deleteButton { "DELETE" }, regionButton;
    IconButton closeButton { IconButton::Icon::Close, "Close (Esc)" };
    std::unique_ptr<juce::FileChooser> chooser;
    juce::Rectangle<int> canvasPanel, inspectorPanel, scanPanel, macroPanel, headerArea;
    juce::Random random;
};

void showSpectralEditor (juce::Component& from, ModerProcessor&, int slotKey);

/** A spectrogram of `frames` as an image (time across, log frequency up, 20 Hz .. 20 kHz), coloured from a deep
    background through `accent` to white. At most `width` columns (one per analysis frame when there are fewer). */
juce::Image spectrogramImage (const SpectralFrames& frames, int width, int height, juce::Colour accent);

} // namespace moder
