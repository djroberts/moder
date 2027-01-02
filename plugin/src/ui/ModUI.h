#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

#include "../PluginProcessor.h"

namespace moder
{

/** Colour of a modulation source (rings, wires, matrix rows). `source`: params::modSources index. */
juce::Colour modSourceColour (int source);

//==============================================================================
/** A section title ("ENV 2", "LFO 1") that can be dragged onto any knob to modulate it (aptum's).
    The owner draws the wire and resolves the drop. */
class ModSourceHandle final : public juce::Component, public juce::SettableTooltipClient
{
public:
    ModSourceHandle();

    void setSource (int source, const juce::String& text, bool draggable = true);
    int getSource() const noexcept { return source; }
    /** Compact (narrow spots, e.g. the macros): the socket dot and the text only, no grip dots. */
    void setCompact (bool c) { compact = c; repaint(); }
    /** Compact only: the group starts at the left edge (long text is cut with an ellipsis) instead of centred. */
    void setLeftAligned (bool l) { leftAligned = l; repaint(); }
    const juce::String& getText() const noexcept { return text; }
    void setText (const juce::String& t) { if (t != text) { text = t; repaint(); } }
    /** Where the cable starts: the socket dot's centre. */
    juce::Point<float> socketCentre() const;

    std::function<void (int source, const juce::MouseEvent&)> onDrag, onDrop;
    /** Optional: a double-click, and a right-click (no drag starts from a right-click). */
    std::function<void()> onDoubleClick, onMenu;

    void paint (juce::Graphics&) override;
    void mouseEnter (const juce::MouseEvent&) override { repaint(); }
    void mouseExit (const juce::MouseEvent&) override  { repaint(); }
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;
    void mouseDoubleClick (const juce::MouseEvent&) override { if (onDoubleClick) onDoubleClick(); }

private:
    int source = 0;
    juce::String text;
    bool draggable = true, dragging = false, compact = false, leftAligned = false, menuGesture = false;
};

//==============================================================================
/** Draws the patch cable while a source is being dragged, and highlights the target knob. */
class WireOverlay final : public juce::Component
{
public:
    WireOverlay() { setInterceptsMouseClicks (false, false); }

    void show (juce::Point<float> from, juce::Point<float> to, juce::Colour colour,
               juce::Rectangle<float> target, const juce::String& targetName);
    void hide();

    void paint (juce::Graphics&) override;

private:
    bool active = false;
    juce::Point<float> start, end;
    juce::Colour colour;
    juce::Rectangle<float> target;
    juce::String targetName;
};

//==============================================================================
/** Polarity switch for a matrix slot: a two-segment pill, "+" (unipolar: one way) | "±" (bipolar: both
    ways). Both states are always visible, the active one is filled with the source colour. */
class PolarityToggle final : public juce::Button
{
public:
    PolarityToggle();
    void setAccent (juce::Colour c) { accent = c; repaint(); }
    void paintButton (juce::Graphics&, bool highlighted, bool down) override;
    void mouseMove (const juce::MouseEvent&) override { repaint(); }

private:
    juce::Colour accent;
};

/** Destination picker: painted like the source combo (pill, outline, chevron) so the row reads as one. */
class DestButton final : public juce::TextButton
{
public:
    void setAccent (juce::Colour c) { accent = c; repaint(); }
    void paintButton (juce::Graphics&, bool highlighted, bool down) override;

private:
    juce::Colour accent { 0xff8a8f98 };
};

/** Checkbox that switches a matrix slot on or off. */
class SlotCheckBox final : public juce::Button
{
public:
    SlotCheckBox();
    void setAccent (juce::Colour c) { accent = c; repaint(); }
    void paintButton (juce::Graphics&, bool highlighted, bool down) override;

private:
    juce::Colour accent;
};

/** Horizontal bipolar amount bar (-100 % .. +100 %): drag to set, double-click resets. */
class BipolarBar final : public juce::Component
{
public:
    BipolarBar (juce::RangedAudioParameter& param, juce::Colour accent);

    void setAccent (juce::Colour c) { accent = c; repaint(); }
    void setMirrored (bool m) { if (m != mirrored) { mirrored = m; repaint(); } }

    void paint (juce::Graphics&) override;
    void mouseEnter (const juce::MouseEvent&) override { repaint(); }
    void mouseExit (const juce::MouseEvent&) override  { repaint(); }
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;
    void mouseDoubleClick (const juce::MouseEvent&) override;
    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails&) override;

private:
    juce::Colour accent;
    float value = 0.0f, dragStart = 0.0f;
    bool mirrored = false;
    juce::ParameterAttachment attachment;
};

/** Small amber pill with a word (a matrix route that can't work, and the click that fixes it). */
class WarnChip final : public juce::Button
{
public:
    WarnChip() : juce::Button ("warn") {}
    void paintButton (juce::Graphics&, bool highlighted, bool down) override;
};

/** Small painted "x" icon button (matrix clear). */
class CrossButton final : public juce::Button
{
public:
    CrossButton() : juce::Button ("clear") { setMouseCursor (juce::MouseCursor::PointingHandCursor); }
    void paintButton (juce::Graphics&, bool highlighted, bool down) override;
};

/** The whole destination list as nested menus (Osc 1 > Slot 2 > Level ...). Built when shown: there are
    well over a thousand destinations. Item id = index into params::modDestinations() + 2, 1 = none. */
/** Every destination as nested menus; lanes and inserts as they are now (empty lanes left out, inserts by
    name with only their own settings). Item id = destination index + 2, 1 = none. */
juce::PopupMenu buildModDestMenu (ModerProcessor&, const juce::String& current);

//==============================================================================
/** One matrix slot: on/off, source -> destination, amount, polarity, clear. */
class ModRow final : public juce::Component
{
public:
    ModRow (ModerProcessor&, int slot);

    void paint (juce::Graphics&) override;
    void resized() override;
    void refresh();   // picks up destination changes made elsewhere (drag and drop, presets)

    bool isUsed() const noexcept { return source != 0 || dest.isNotEmpty(); }

    struct Columns { juce::Rectangle<int> source, dest, amount; };
    Columns getColumns() const { return { sourceBox.getBounds(), destButton.getBounds(), amount.getBounds() }; }

private:
    void updateLook();

    ModerProcessor& processor;
    juce::AudioProcessorValueTreeState& state;
    int slot;
    int source = 0;
    juce::String dest;
    bool isOn = true, isBipolar = false;
    bool works = true;   // false: a per-voice source on a global destination (see ModerProcessor::modRouteWorks)
    WarnChip fix;        // shown while it doesn't: switches the source (LFO to Global, sequencer to Free)

    SlotCheckBox enabled;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> enabledAttachment;
    juce::ComboBox sourceBox;
    juce::ParameterAttachment sourceAttachment;
    DestButton destButton;
    BipolarBar amount;
    PolarityToggle bipolar;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> bipolarAttachment;
    CrossButton clear;
    juce::Rectangle<int> arrowArea;
    juce::String shownName;
};

/** The matrix: column header + scrollable list of the routes in use, then one empty slot to add another. */
class ModMatrixPanel final : public juce::Component, private juce::Timer
{
public:
    explicit ModMatrixPanel (ModerProcessor&);
    ~ModMatrixPanel() override { stopTimer(); }

    void paint (juce::Graphics&) override;
    void resized() override;

    /** Scrolls a slot into view (after drag-and-drop creates it). */
    void showSlot (int slot);

private:
    void timerCallback() override;
    void layoutRows();   // shows the used slots and the first free one

    juce::Viewport viewport;
    std::vector<bool> shown;
    juce::Component list;
    std::vector<std::unique_ptr<ModRow>> rows;
    juce::Rectangle<int> header;
};

} // namespace moder
