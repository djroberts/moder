#pragma once

#include "../PluginProcessor.h"
#include "CurveEditor.h"
#include "Knob.h"
#include "Widgets.h"

namespace moder
{

/** Each lane's colour (badges, the lane toggles of slots and oscillators). */
inline juce::Colour laneColour (int lane)
{
    // Own hues, apart from the modulation sources' (env sky blue, LFO green) so routing never reads as modulation
    static const juce::Colour colours[] = { juce::Colour (0xff4f6bed), juce::Colour (0xffe0913a),
                                            juce::Colour (0xff17a398), juce::Colour (0xffc44fa0) };
    return colours[juce::jlimit (0, kNumLanes - 1, lane)];
}

/** Each bus's colour (bus 0..2 = bus 1..3, params::kMainBus = main): apart from the lanes' hues. */
inline juce::Colour busColour (int bus)
{
    static const juce::Colour colours[] = { juce::Colour (0xff8a5cf5), juce::Colour (0xffd9a21b),
                                            juce::Colour (0xffe0525f), juce::Colour (0xff4a5568) };
    return colours[juce::jlimit (0, params::kNumFxBuses - 1, bus)];
}

/** Which lanes a source feeds: four toggles (1..4) bound to a lane-mask parameter (bit l = lane l + 1).
    With send ids (one per lane), each toggle gets a small send-level dial next to it. */
class LaneMask final : public juce::Component, public juce::SettableTooltipClient, private juce::Timer
{
public:
    /** Optional: the path the lanes belong to (params::kVoicePath for the voice), so a hovered lane's tooltip
        says what it runs and where it goes; and whether the source makes sound, so a sounding source that
        feeds no lane is marked (it is silent). */
    void setPath (ModerProcessor& p, int pathIndex, std::function<bool()> soundingFn = {});
    juce::String getTooltip() override;
    void mouseMove (const juce::MouseEvent& e) override { hover = e.position; }

    LaneMask (juce::AudioProcessorValueTreeState&, const juce::String& paramID, juce::StringArray sendIDs = {});
    ~LaneMask() override;

    void paint (juce::Graphics&) override;
    void resized() override;
    void mouseDown (const juce::MouseEvent&) override;
    int mask() const { return value; }
    bool hasSends() const { return ! sends.empty(); }
    /** Caps the chip width (centred in each lane's cell), e.g. to sit as titles over a row of knobs. */
    void setChipWidth (float w) { chipWidth = w; repaint(); }

private:
    void timerCallback() override;
    bool silent() const { return value == 0 && sounding != nullptr && sounding(); }
    ModerProcessor* processor = nullptr;
    int path = -1;
    std::function<bool()> sounding;
    bool shownSilent = false;
    juce::Point<float> hover;
    float chipWidth = 0.0f;
    juce::Rectangle<float> cell (int lane) const;
    juce::Rectangle<float> box (int lane) const;
    void updateSends();

    std::unique_ptr<juce::ParameterAttachment> attachment;
    // A small ring showing a lane's send level (no knob body or popup: it sits beside a lane chip).
    class SendDial final : public juce::Slider
    {
    public:
        explicit SendDial (juce::Colour);
        void paint (juce::Graphics&) override;
    private:
        juce::Colour colour;
    };
    std::vector<std::unique_ptr<SendDial>> sends;
    std::vector<std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment>> sendAttachments;
    int value = 1;
};

/** The distortion's transfer curve (drive included) for the current mode and shape. */
class TransferView final : public juce::Component
{
public:
    juce::Colour colour;
    int mode = 0;
    float driveDb = 0.0f, shape = 0.0f;
    void paint (juce::Graphics&) override;
};

/** A magnitude response on a log-frequency grid (20 Hz .. 20 kHz, dbBottom .. dbTop), with optional
    marker lines (the resonator's partials). */
class ResponseView final : public juce::Component
{
public:
    juce::Colour colour;
    float dbTop = 18.0f, dbBottom = -36.0f;
    std::function<float (float hz)> magnitude;  // linear out / in
    std::function<float (float hz)> liveMagnitude;  // where modulation currently has it (lighter), or null
    std::vector<float> markers;                 // Hz
    juce::String caption;
    void paint (juce::Graphics&) override;
};

/** One insert (a pool slot of a path): its type, then per type: the filter's model and knobs, the shaper's
    curve, mode and knobs, the distortion's mode, curve and knobs, the ring modulator's mode, carrier
    and frequency, or the resonator's, flanger's or formant filter's response and knobs. Every insert
    has a dry / wet Mix. */
class InsertEditor final : public juce::Component, private juce::Timer
{
public:
    InsertEditor (ModerProcessor&, int path, int slot, juce::Colour accent);
    ~InsertEditor() override { stopTimer(); }

    void paint (juce::Graphics&) override;
    void resized() override;

private:
    void timerCallback() override { refresh(); }
    void refresh();
    float value (int field) const { return processor.insertValue (path, slot, field); }

    ModerProcessor& processor;
    const int path, slot;
    const juce::Colour accent;
    void updateResponse();

    Selector kind, filterType, shaperMode, distMode, ringMode, ringTrack, resMode;
    Knob cutoff, res, drive, keyTrack, smooth, floor, pre, post, distDrive, distShape, distOut, ringRatio, ringHz,
         resTune, resDecay, resBright, flRate, flDepth, flDelay, flFeedback, fmVowel, fmShift, fmSharp, mix;
    CurveEditor curve;
    TransferView transfer;
    ResponseView response;
    std::array<float, 8> shownResponse {};
    int shownKind = -1, shownTrack = -1;
    float shownFloor = 0.0f, shownSmooth = -1.0f;
    juce::Rectangle<int> modelLabel, trackLabel;
};

/** A lane's routing: where it goes, and what feeds it (its volume and pan sit in its column). */
class LaneEditor final : public juce::Component, private juce::Timer
{
public:
    LaneEditor (ModerProcessor&, int path, int lane, juce::Colour accent);
    ~LaneEditor() override { stopTimer(); }

    void paint (juce::Graphics&) override;
    void resized() override;

private:
    void timerCallback() override;

    ModerProcessor& processor;
    const int path, lane;
    Selector output;
    juce::String fedBy;
    juce::Rectangle<int> outputLabel, fedLabel, fedText;
};

/** One signal path's lanes: four columns, each with its number, output, volume and pan, then its inserts
    (only the ones that exist) and an add button. Inserts are dragged to reorder them or move them to
    another lane; right-click one to change its type or remove it. The selected insert's (or lane's)
    editor sits below; the columns scroll when they outgrow their area. Used for each oscillator (fed by
    its slots) and for the voice (fed by the oscillators). */
class LanePanel final : public juce::Component, public juce::DragAndDropContainer, private juce::Timer
{
public:
    /** With a title the panel draws its own card (header, body tint), like a SlotCard; without one it sits
        inside a card its owner draws (the voice lanes). */
    LanePanel (ModerProcessor&, int path, juce::Colour accent, const juce::String& title = {});
    ~LanePanel() override;

    void paint (juce::Graphics&) override;
    void resized() override;
    void mouseDown (const juce::MouseEvent&) override;

    /** True when the path has any insert (for badges). */
    static bool anyActive (ModerProcessor&, int path);
    /** What feeds a lane: its sources (slots / oscillators) and earlier lanes routed into it. */
    static juce::StringArray feeders (ModerProcessor&, int path, int lane);
    /** One line on a lane: what it runs and where it goes, e.g. "Lane 2: Filter → Drive → main out". */
    static juce::String summary (ModerProcessor&, int path, int lane);

    /** Selects an insert (its pool slot) or a lane's routing (kLaneSelection + lane); -1 closes the editor. */
    void select (int index);
    static constexpr int kLaneSelection = 100;

    class Column;

private:
    friend class Column;

    void timerCallback() override { refresh(); }
    void refresh();
    void layoutColumns();
    void showAddMenu (int lane, juce::Component& target);
    void showInsertMenu (int slot, juce::Component& target);

    ModerProcessor& processor;
    const int path;
    const juce::Colour accent;
    const juce::String title;
    juce::Viewport view;
    juce::Component grid;
    std::array<std::unique_ptr<Column>, kNumLanes> columns;
    std::unique_ptr<juce::Component> editor;
    juce::TextButton closeButton;
    int selected = -1;
    bool shownActive = false;
    juce::String shownStructure;   // lanes' inserts and names, to rebuild the chips when they change
    juce::Rectangle<int> headerArea, hintArea, editorWell, editorTitle, editorArea;
};

} // namespace moder
