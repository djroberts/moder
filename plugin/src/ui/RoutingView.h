#pragma once

#include <functional>
#include <vector>

#include <juce_gui_basics/juce_gui_basics.h>

#include "../PluginProcessor.h"
#include "DxBrowser.h"

namespace moder
{

/** The patch's signal flow, pruned to what exists: switched-on slots, framed by their oscillator (a group
    sharing pitch and amp envelope), the voice lanes they feed, the buses those go to, and main. Anything
    that cannot be heard is left out; things that exist but go nowhere (a slot on no lane, a lane at
    volume 0) carry a warning. Mod routes are listed on the node they modulate. */
struct RoutingNode
{
    enum class Kind { Slot, Osc, VoiceLane, Bus, Main, ModSource, Output };   // Osc: a frame around its slots   // ModSource: index = moder::ModSource   // Output: index = plugin output pair 0..3
    Kind kind = Kind::Main;
    int osc = -1;     // 0-based oscillator (slots, oscillators)
    int index = -1;   // slot / lane / bus index
    int path = -1, lane = -1;   // for the lane meter (-1: none)
    juce::String title, detail;
    juce::Colour colour;
    struct Item { juce::String text; juce::Colour colour; bool off = false; };
    std::vector<Item> items;      // inserts / bus effects, in order
    juce::StringArray warnings;
    juce::StringArray badges;     // "MUTED", "SOLO": pills in the title row
    juce::StringArray mods;       // "LFO 1 → Cutoff 50 %"
    std::vector<juce::String> prefixes;   // parameter id prefixes it owns (mod destinations)
    bool silenced = false;        // muted / level 0: drawn faded
};

struct RoutingEdge { int from = 0, to = 0; float gain = 1.0f; };

/** A mod route: source node (Kind::ModSource) to the node owning the destination (an audio node, or another
    source when it modulates e.g. an LFO's rate). */
struct RoutingModEdge { int from = 0, to = 0; float amount = 0.0f; juce::String param; };

struct RoutingGraph
{
    std::vector<RoutingNode> nodes;
    std::vector<RoutingEdge> edges;
    std::vector<RoutingModEdge> modEdges;
    juce::StringArray otherMods;  // routes to destinations outside the signal path (envelopes, LFO rates ...)
    juce::String summary;
    int find (RoutingNode::Kind, int osc, int index) const;   // -1 = not in the graph
    juce::String signature() const;                           // changes when anything shown changes
};

RoutingGraph buildRoutingGraph (ModerProcessor&);

/** Full view over the cards: the routing graph, pannable (drag, trackpad scroll) and zoomable (wheel,
    pinch, Fit). Clicking a node opens its card (onNavigate). Esc or ✕ closes. */
class RoutingView final : public OverlayContent, public juce::TooltipClient, private juce::Timer
{
public:
    RoutingView (ModerProcessor&, std::function<void (const RoutingNode&)> onNavigate);
    ~RoutingView() override { stopTimer(); }

    void paint (juce::Graphics&) override;
    void resized() override;
    void opened() override;
    bool keyPressed (const juce::KeyPress&) override;
    void mouseMove (const juce::MouseEvent&) override;
    void mouseExit (const juce::MouseEvent&) override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;
    void mouseDoubleClick (const juce::MouseEvent&) override;
    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails&) override;
    void mouseMagnify (const juce::MouseEvent&, float scaleFactor) override;
    juce::String getTooltip() override;

    void fit();
    const RoutingGraph& graph() const { return graph_; }   // for tests

private:
    void timerCallback() override;
    void rebuild();
    void layout();
    void zoomAround (juce::Point<float> pos, float factor);
    juce::AffineTransform worldToView() const;
    juce::Point<float> toWorld (juce::Point<float> viewPos) const;
    int nodeAt (juce::Point<float> viewPos) const;
    juce::Rectangle<float> canvas() const;
    float nodeHeight (const RoutingNode&) const;

    ModerProcessor& processor;
    std::function<void (const RoutingNode&)> onNavigate;
    RoutingGraph graph_;
    juce::String signature_;
    std::vector<juce::Rectangle<float>> boxes_;   // per node, world coordinates
    struct Column { juce::String title; float x; };
    std::vector<Column> columns_;
    juce::Rectangle<float> modBox_, world_;
    float zoom = 1.0f;
    juce::Point<float> pan;   // view position of the world origin (in the canvas)
    juce::Point<float> dragStart, panStart;
    bool dragging = false, fitted = false;
    int hovered = -1;
    IconButton closeButton { IconButton::Icon::Close, "Close (Esc)" };
    juce::TextButton fitButton { "Fit" };
    juce::TextButton modButton { "Mod" };   // toggles the modulation wires
};

} // namespace moder
