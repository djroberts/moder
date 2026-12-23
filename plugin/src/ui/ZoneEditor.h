#pragma once

#include "DxBrowser.h"

#include <juce_gui_extra/juce_gui_extra.h>

#include <array>
#include <functional>
#include <memory>
#include <set>
#include <vector>

namespace moder
{

/** The zone editor of a Multisample slot, over the whole editor (opened from the slot preview's key map).

    It edits the slot's zone map (ModerProcessor::zoneMap): an .sfz is only read into one, edits are kept in the
    preset and reference the sample files. Three panels: the map's samples (drag one onto the keys to add a zone),
    the key x velocity map (SAMPLE swaps it for the viewed sample's waveform, to set its start, end, loop points and
    loop crossfade) and an inspector for the selected zones.

     Map:  click selects (click again to cycle through overlapping zones), shift/cmd-click adds, drag on empty space
           selects by rectangle, drag a zone to move it (its root moves along), drag its edges to resize,
           option-click auditions at that key and velocity, the keyboard strip plays (higher on the key = softer),
           wheel scrolls, cmd+wheel / pinch zooms. Held keys and the zones they sound light up.
     Keys: cmd+Z / cmd+shift+Z undo/redo, delete, cmd+D duplicate, cmd+A select all, arrows nudge
           (shift: octave / 8 velocity steps), esc deselects (again: closes).
     Files: audio files dropped on the editor become samples with a zone each (the root from the file's metadata or
           name, else the key under the drop; several files on one root become velocity layers).

    Every change is written to the processor at once (the slot rebuilds in the background; held notes carry on). */
class ZoneEditorPanel final : public OverlayContent,
                              public juce::DragAndDropContainer,
                              public juce::FileDragAndDropTarget,
                              private juce::Timer
{
public:
    ZoneEditorPanel (ModerProcessor&, int slotKey);
    ~ZoneEditorPanel() override;

    void paint (juce::Graphics&) override;
    void resized() override;
    bool keyPressed (const juce::KeyPress&) override;
    void opened() override;

    bool isInterestedInFileDrag (const juce::StringArray&) override;
    void filesDropped (const juce::StringArray&, int x, int y) override;

    static juce::Colour sampleColour (int sample);

private:
    class ZoneMap;
    class SampleList;
    class SampleView;

    // A sample's play region and loop as the editor shows them: frames, ends exclusive (resolved against its audio).
    struct Points
    {
        std::int64_t playStart = 0, playEnd = 0, loopStart = 0, loopEnd = 0, fade = 0;
        bool loop = false, continuous = false;
    };
    Points pointsOf (int sample) const;
    void setPoints (int sample, const Points&, const juce::String& tag);

    const moder::SampleBuffer* buffer (int sample) const;   // null: not readable
    juce::String sampleName (int sample) const;
    int zoneCount() const { return (int) map.zones.size(); }

    void setSelection (std::set<int> zones, int primaryZone);
    void pruneSelection();
    // Records the map before a change. A tag coalesces repeated changes of one control (a slider being dragged).
    void checkpoint (const juce::String& tag = {});
    void commit();                       // sends the map to the processor, refreshes the views
    void editSelection (const juce::String& tag, const std::function<void (moder::MapZone&)>& change);
    moder::MapZone templateZone() const;
    int viewedSample() const;            // the primary zone's sample, or the list's pick if newer; -1 = none

    void addZone (int sample, int key);
    juce::StringArray importSamples (const juce::Array<juce::File>&, int defaultRoot);
    void duplicateSelection();
    void deleteSelection();
    void splitVelocity();
    void splitKeys();
    void nudge (int keys, int velocity);
    void selectAll();
    void undo();
    void redo();
    void saveSampleWav();
    void setSampleMode (bool);

    void auditionOn (int key, int velocity);
    void auditionOff (int key);

    void showReadout (const juce::String&);
    void refreshSamples();
    void refreshInspector();
    void timerCallback() override;
    void setupInspector();

    ModerProcessor& processor;
    const int slot;
    moder::SampleMap map;
    mutable std::vector<std::shared_ptr<const moder::SampleBuffer>> buffers;   // per map sample, loaded on demand
    mutable std::vector<bool> tried;
    std::set<int> selected;
    int primary = -1;
    int focusSample = -1;        // picked in the list (dims other zones)
    bool listPickNewer = false;  // the list pick is newer than the zone selection (sample view)

    struct Snapshot { moder::SampleMap map; std::set<int> selected; int primary; };
    std::vector<Snapshot> undoStack, redoStack;
    juce::String lastTag;
    juce::uint32 lastTagTime = 0;

    std::unique_ptr<ZoneMap> zoneMap;
    std::unique_ptr<SampleList> sampleList;
    std::unique_ptr<SampleView> sampleView;
    bool sampleMode = false;
    int panelTop = 60;

    IconButton closeButton { IconButton::Icon::Close, "Close (Esc)" };
    juce::TextButton viewButton { "SAMPLE" }, undoButton { "UNDO" }, redoButton { "REDO" }, fitButton { "FIT" },
                     allKeysButton { "ALL KEYS" }, addSamplesButton { "ADD FILES" };
    juce::Label title, subtitle, sampleInfo, hint;
    juce::ComboBox sampleBox;
    juce::TextButton saveWavButton { "SAVE WAV" };
    std::unique_ptr<juce::FileChooser> fileChooser;
    std::array<juce::Slider, 5> rangeSliders;   // root, key lo, key hi, vel lo, vel hi
    std::array<juce::Label, 5> rangeLabels;
    std::array<juce::Slider, 5> outSliders;     // tune, level, pan, key track, velocity -> level
    std::array<juce::Label, 5> outLabels;
    juce::TextButton addButton { "ADD" }, duplicateButton { "DUPLICATE" }, deleteButton { "DELETE" },
                     splitVelButton { "SPLIT VEL" }, splitKeyButton { "SPLIT KEYS" };

    std::array<int, 128> shownVelocity {};      // held keys (velocity, 0 = up), as last painted
    std::set<int> auditioning;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ZoneEditorPanel)
};

/** Opens the zone editor of a Multisample slot over the editor containing `from`. */
void showZoneEditor (juce::Component& from, ModerProcessor&, int slotKey);

} // namespace moder
