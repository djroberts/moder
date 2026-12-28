#pragma once

#include "../DxLibrary.h"
#include "../PluginProcessor.h"

#include <juce_gui_basics/juce_gui_basics.h>

namespace moder
{

class Overlay;
class OverlayContent;

/** Implemented by the editor: one modal overlay (Settings, the DX7 browser) over everything else. */
struct OverlayHost
{
    virtual ~OverlayHost() = default;
    virtual void showOverlay (std::unique_ptr<Overlay>) = 0;
    virtual void closeOverlay() = 0;   // deferred, so an overlay may call it from its own callbacks (closes a view too)
    /** A full view in place of the cards (the header stays): a card over all the others, not modal. */
    virtual void showView (std::unique_ptr<OverlayContent>) = 0;
};

/** What an overlay shows. Esc, a click outside or a close button dismiss it (dismissed() undoes previews). */
class OverlayContent : public juce::Component
{
public:
    virtual void dismissed() {}
    virtual void opened() {}           // on screen: grab focus etc.
    void close();                      // removes the overlay (keeps what was done)
    void dismiss() { dismissed(); close(); }
};

/** A modal sheet: dims the editor and shows its content centred on a card. */
class Overlay final : public juce::Component
{
public:
    Overlay (std::unique_ptr<OverlayContent>, int width, int height);

    void paint (juce::Graphics&) override;
    void resized() override;
    void mouseDown (const juce::MouseEvent&) override;
    bool keyPressed (const juce::KeyPress&) override;
    OverlayContent& content() { return *body; }

private:
    juce::Rectangle<int> card() const;
    std::unique_ptr<OverlayContent> body;
    const int preferredW, preferredH;
};

/** Opens Settings / the DX7 voice browser over the editor that contains `from`. */
void showSettings (juce::Component& from);
void showDxBrowser (juce::Component& from, ModerProcessor&, int slotKey);

/** Rounded pill button: primary (filled with the accent) or quiet (outline). */
class PillButton final : public juce::Button
{
public:
    PillButton (const juce::String& text, juce::Colour accent, bool primary);
    void paintButton (juce::Graphics&, bool highlighted, bool down) override;

private:
    juce::Colour accent;
    bool primary;
};

/** Small round icon button (gear, close). */
class IconButton final : public juce::Button
{
public:
    enum class Icon { Gear, Close, Routing };
    IconButton (Icon, const juce::String& tooltip);
    void paintButton (juce::Graphics&, bool highlighted, bool down) override;

private:
    Icon icon;
};

namespace dxui
{
    /** A DX7 algorithm as the classic diagram: carriers on the bottom row, modulators stacked above their
        targets, the feedback loop drawn around its operators. `level` (0..1 per operator, OP1 first) fades
        operators that are silent; `highlight` (-1 = none) rings one operator. */
    void drawAlgorithm (juce::Graphics&, juce::Rectangle<float>, int algorithm, bool feedback,
                        const std::array<float, 6>& level, juce::Colour accent, int highlight = -1);

    /** A DX7 envelope (4 rates, 4 levels) as a curve: attack from L4 through L1, L2 to L3 (held), release to L4. */
    juce::Path envelopePath (juce::Rectangle<float>, const std::array<std::uint8_t, 4>& rates,
                             const std::array<std::uint8_t, 4>& levels, std::array<juce::Point<float>, 5>* points = nullptr);

    /** Ratio or fixed frequency of an operator (0 = OP1) as the DX7 shows it. */
    juce::String frequencyText (const moder::dx7::VoiceData&, int op);
}

} // namespace moder
