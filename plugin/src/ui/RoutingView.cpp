#include "RoutingView.h"

#include <map>

#include "../Parameters.h"
#include "../fx/FxTypes.h"
#include "LanePanel.h"
#include "ModUI.h"
#include "Theme.h"
#include "Widgets.h"

namespace moder
{

namespace
{
    using Kind = RoutingNode::Kind;

    float rawValue (ModerProcessor& p, const juce::String& id)
    {
        auto* v = p.state().getRawParameterValue (id);
        return v != nullptr ? v->load() : 0.0f;
    }
    int rawInt (ModerProcessor& p, const juce::String& id) { return juce::roundToInt (rawValue (p, id)); }

    juce::String pct (float v) { return juce::String (juce::roundToInt (v * 100.0f)) + " %"; }
    juce::String panText (float v)
    {
        const int n = juce::roundToInt (v * 100.0f);
        return n == 0 ? juce::String ("C") : (n < 0 ? "L" : "R") + juce::String (std::abs (n));
    }

    // Where a lane goes: a later lane (0..3), or -1 = the path's output with `bus` (kMainBus = main)
    int laneTarget (ModerProcessor& p, int path, int lane, int& bus)
    {
        const int out = params::laneOutputValue (rawInt (p, params::laneId (path, lane, "out")));
        bus = params::kMainBus;
        if (out > lane && out < params::kNumLanes)
            return out;
        if (path == params::kVoicePath && out <= -2 && out >= -1 - params::kNumBuses)
            bus = -2 - out;
        return -1;
    }

    // Lanes reached from the `fed` mask (targets are always later lanes, so one pass in order settles it)
    unsigned reachLanes (ModerProcessor& p, int path, unsigned fed)
    {
        for (int l = 0; l < params::kNumLanes; ++l)
            if ((fed >> l & 1u) != 0)
            {
                int bus = 0;
                const int t = laneTarget (p, path, l, bus);
                if (t >= 0)
                    fed |= 1u << t;
            }
        return fed;
    }

    // Mute / solo of a slot (slot >= 0) or an oscillator (slot -1): badges, and silenced by another's solo
    void monitorState (ModerProcessor& p, RoutingNode& n, int osc, int slot)
    {
        using M = ModerProcessor::Monitor;
        const bool muted = p.monitor (M::Mute, osc, slot), solo = p.monitor (M::Solo, osc, slot);
        if (muted)
            n.badges.add ("MUTED");
        if (solo)
            n.badges.add ("SOLO");
        if (p.monitorSilenced (osc, slot))
        {
            n.silenced = true;
            if (! muted)
                n.warnings.add (slot >= 0 ? "silenced: another slot is soloed" : "silenced: another osc is soloed");
        }
    }

    // The parameter id prefix of a mod source (its own settings), empty for performance sources
    juce::String sourcePrefix (int src)
    {
        const auto name = params::modSources[juce::jlimit (0, params::modSources.size() - 1, src)];
        const auto num = name.getTrailingIntValue();
        if (name.startsWith ("Env "))     return params::envId (num, "");
        if (name.startsWith ("LFO "))     return params::lfoId (num, "");
        if (name.startsWith ("Mod Seq ")) return params::modSeqId (num, "");
        if (name.startsWith ("Arp Seq ")) return params::arpSeqId (num, "");
        if (name.startsWith ("MS Env "))  return params::envSeqId (num, "");
        return {};
    }

    RoutingNode laneNode (ModerProcessor& p, Kind kind, int path, int lane)
    {
        RoutingNode n;
        n.kind = kind;
        n.osc = path == params::kVoicePath ? -1 : path;
        n.index = lane;
        n.path = path;
        n.lane = lane;
        n.title = "Lane " + juce::String (lane + 1);
        n.colour = laneColour (lane);
        const float vol = rawValue (p, params::laneId (path, lane, "volume"));
        n.detail = pct (vol) + "  " + panText (rawValue (p, params::laneId (path, lane, "pan")));
        n.prefixes.push_back (params::laneId (path, lane, ""));
        for (int slot : p.laneInserts (path, lane))
        {
            const bool off = p.insertKind (path, slot) == params::KindOff;
            n.items.push_back ({ p.insertLabel (path, slot), n.colour, off });
            n.prefixes.push_back (params::fxPrefix (path, slot));
        }
        if (vol <= 0.0001f)
        {
            n.warnings.add ("volume 0");
            n.silenced = true;
        }
        return n;
    }

    RoutingNode busNode (ModerProcessor& p, int bus)
    {
        RoutingNode n;
        n.kind = bus == params::kMainBus ? Kind::Main : Kind::Bus;
        n.index = bus;
        n.title = params::busName (bus);
        n.colour = busColour (bus);
        const float vol = rawValue (p, params::busId (bus, "volume"));
        n.detail = pct (vol) + "  " + panText (rawValue (p, params::busId (bus, "pan")));
        n.prefixes.push_back (params::busPrefix (bus));
        const int count = p.busFxCount (bus);
        for (int k = 0; k < count; ++k)
        {
            const int type = p.busFxType (bus, k);
            const bool off = ! p.busFxOn (bus, k) || type == moderfx::FxNone;
            n.items.push_back ({ moderfx::fxInfo (type).name, busColour (bus), off });
            const int pool = p.busFxPoolSlot (bus, k);
            if (pool >= 0)
                n.prefixes.push_back ("busfx" + juce::String (pool + 1) + "_");
        }
        if (vol <= 0.0001f)
        {
            n.warnings.add ("volume 0");
            n.silenced = true;
        }
        return n;
    }
}

int RoutingGraph::find (RoutingNode::Kind kind, int osc, int index) const
{
    for (size_t i = 0; i < nodes.size(); ++i)
        if (nodes[i].kind == kind && nodes[i].osc == osc && nodes[i].index == index)
            return (int) i;
    return -1;
}

juce::String RoutingGraph::signature() const
{
    juce::String s;
    for (const auto& n : nodes)
    {
        s << (int) n.kind << ':' << n.osc << ':' << n.index << ':' << n.detail << ':' << (int) n.silenced
          << ':' << n.warnings.joinIntoString (",") << ':' << n.mods.joinIntoString (",") << ':';
        for (const auto& it : n.items)
            s << it.text << (int) it.off << ',';
        s << ';';
    }
    for (const auto& e : edges)
        s << e.from << '>' << e.to << '@' << juce::roundToInt (e.gain * 100.0f) << ';';
    for (const auto& e : modEdges)
        s << e.from << '~' << e.to << '@' << juce::roundToInt (e.amount * 100.0f) << ';';
    for (const auto& n : nodes)
        s << n.badges.joinIntoString (",");
    s << otherMods.joinIntoString (",");
    return s;
}

RoutingGraph buildRoutingGraph (ModerProcessor& p)
{
    RoutingGraph g;
    auto add = [&g] (RoutingNode n) { g.nodes.push_back (std::move (n)); return (int) g.nodes.size() - 1; };
    auto edge = [&g] (int from, int to, float gain) { if (from >= 0 && to >= 0) g.edges.push_back ({ from, to, gain }); };

    unsigned voiceFed = 0;
    std::array<std::vector<std::pair<int, float>>, params::kNumLanes> intoVoiceLane;   // (slot node, send)
    int numOscs = 0, numSlots = 0, numLanes = 0, numInserts = 0;

    // Oscillators: a group (pitch, amp envelope, mute / solo) around its switched-on slots; the slots feed the voice lanes
    for (int o = 1; o <= params::kNumOscs; ++o)
    {
        const int path = o - 1;
        bool any = false;
        for (int s = 0; s < kNumGeneratorSlots; ++s)
        {
            const int key = params::slotKey (o, s);
            const int type = rawInt (p, params::keyId (key, "type"));
            if (type == params::TypeOff)
                continue;
            RoutingNode n;
            n.kind = Kind::Slot;
            n.osc = path;
            n.index = s;
            n.title = "Slot " + juce::String (s + 1);
            n.colour = ui::slotAccent (s);
            const float level = rawValue (p, params::keyId (key, "level"));
            n.detail = params::generatorTypes[juce::jlimit (0, params::generatorTypes.size() - 1, type)] + "  " + pct (level);
            n.prefixes.push_back (params::slotId (o, s, ""));
            const auto lanes = (unsigned) rawInt (p, params::keyId (key, "lanes")) & (unsigned) params::kAllLanes;
            monitorState (p, n, path, s);
            if (level <= 0.0001f)
            {
                n.warnings.add ("level 0");
                n.silenced = true;
            }
            if (lanes == 0)
                n.warnings.add ("feeds no lane: silent");
            const int node = add (std::move (n));
            for (int l = 0; l < params::kNumLanes; ++l)
                if ((lanes >> l & 1u) != 0)
                    intoVoiceLane[(size_t) l].push_back ({ node, rawValue (p, params::slotSendId (o, s, l)) });
            voiceFed |= lanes;
            ++numSlots;
            any = true;
        }
        if (! any)
            continue;
        ++numOscs;

        RoutingNode on;
        on.kind = Kind::Osc;
        on.osc = path;
        on.index = path;
        on.title = "Osc " + juce::String (o);
        on.colour = theme::master;
        const int amp = rawInt (p, params::oscAmpEnvId (o));
        const int oct = rawInt (p, params::oscId (o, "octave")), semi = rawInt (p, params::oscId (o, "semi"));
        const float fine = rawValue (p, params::oscId (o, "fine"));
        on.detail = (amp >= 0 && amp < params::kNumEnvs ? "Env " + juce::String (amp + 1) : juce::String ("Gate"));
        if (oct != 0 || semi != 0 || std::abs (fine) >= 0.05f)
        {
            const double st = 12.0 * oct + semi + fine / 100.0;
            on.detail << "  " << (st > 0 ? "+" : "") << juce::String (st, std::abs (fine) >= 0.05f ? 2 : 0) << " st";
        }
        on.prefixes.push_back (params::oscId (o, ""));
        monitorState (p, on, path, -1);
        add (std::move (on));
    }

    // Voice lanes, then buses and main
    const int vp = params::kVoicePath;
    const unsigned voiceReached = numOscs > 0 ? reachLanes (p, vp, voiceFed) : 0u;
    std::array<int, params::kNumLanes> voiceIdx {};
    voiceIdx.fill (-1);
    for (int l = 0; l < params::kNumLanes; ++l)
        if ((voiceReached >> l & 1u) != 0)
        {
            auto n = laneNode (p, Kind::VoiceLane, vp, l);
            numInserts += (int) n.items.size();
            voiceIdx[(size_t) l] = add (std::move (n));
            ++numLanes;
        }
    std::array<bool, params::kNumBuses> busUsed {};
    for (int l = 0; l < params::kNumLanes; ++l)
        if (voiceIdx[(size_t) l] >= 0)
        {
            int bus = 0;
            if (laneTarget (p, vp, l, bus) < 0 && bus < params::kNumBuses)
                busUsed[(size_t) bus] = true;
        }
    std::array<int, params::kNumFxBuses> busIdx {};
    busIdx.fill (-1);
    for (int b = 0; b < params::kNumBuses; ++b)
        if (busUsed[(size_t) b])
            busIdx[(size_t) b] = add (busNode (p, b));
    busIdx[(size_t) params::kMainBus] = add (busNode (p, params::kMainBus));

    for (int l = 0; l < params::kNumLanes; ++l)
    {
        if (voiceIdx[(size_t) l] < 0)
            continue;
        for (const auto& [slotNode, send] : intoVoiceLane[(size_t) l])
            edge (slotNode, voiceIdx[(size_t) l], send);
        int bus = 0;
        const int t = laneTarget (p, vp, l, bus);
        edge (voiceIdx[(size_t) l], t >= 0 ? voiceIdx[(size_t) t] : busIdx[(size_t) bus],
              rawValue (p, params::laneId (vp, l, "volume")));
    }
    // A bus sent straight to a plugin output pair (busN_out) skips main; with any such bus the outputs get
    // their own column, main feeding out 1/2
    std::array<int, params::kNumOutputPairs> outIdx {};
    outIdx.fill (-1);
    auto outputNode = [&] (int pair) {
        if (outIdx[(size_t) pair] >= 0)
            return outIdx[(size_t) pair];
        RoutingNode n;
        n.kind = Kind::Output;
        n.index = pair;
        n.title = "Out " + params::busOutputs[pair + 1].fromFirstOccurrenceOf ("Out ", false, false);
        n.colour = busColour (params::kMainBus);
        n.detail = pair == 0 ? juce::String ("main output") : juce::String ("aux output");
        if (! p.outputPairActive (pair))
        {
            n.warnings.add ("not enabled in the host: silent");
            n.silenced = true;
        }
        return outIdx[(size_t) pair] = add (std::move (n));
    };
    bool anyDirect = false;
    for (int b = 0; b < params::kNumBuses; ++b)
    {
        if (busIdx[(size_t) b] < 0)
            continue;
        const int pair = juce::roundToInt (rawValue (p, params::busId (b, "out"))) - 1;
        const float vol = rawValue (p, params::busId (b, "volume"));
        if (pair >= 0 && pair < params::kNumOutputPairs)
        {
            edge (busIdx[(size_t) b], outputNode (pair), vol);
            anyDirect = true;
        }
        else
            edge (busIdx[(size_t) b], busIdx[(size_t) params::kMainBus], vol);
    }
    if (anyDirect)
        edge (busIdx[(size_t) params::kMainBus], outputNode (0), rawValue (p, params::busId (params::kMainBus, "volume")));
    if (numOscs == 0)
        g.nodes[(size_t) busIdx[(size_t) params::kMainBus]].warnings.add ("no slot is switched on");

    // Mod routes: a node per source, wired to the node owning the destination (longest id prefix); a
    // destination on another source (an LFO's rate, an envelope's gate) wires source to source
    const int numAudio = (int) g.nodes.size();
    auto sourceNode = [&] (int src) {
        const int found = g.find (Kind::ModSource, -1, src);
        if (found >= 0)
            return found;
        RoutingNode n;
        n.kind = Kind::ModSource;
        n.index = src;
        n.title = params::modSources[juce::jlimit (0, params::modSources.size() - 1, src)];
        n.colour = modSourceColour (src);
        const auto prefix = sourcePrefix (src);
        if (prefix.isNotEmpty())
            n.prefixes.push_back (prefix);
        if (modSourceLfo ((ModSource) src) >= 0 && p.modSourceIsGlobal (src))
            n.badges.add ("GLOBAL");
        return add (std::move (n));
    };
    auto sourceOwning = [&] (const juce::String& dest) {
        for (int s = 1; s < params::modSources.size(); ++s)
        {
            const auto prefix = sourcePrefix (s);
            if (prefix.isNotEmpty() && dest.startsWith (prefix))
                return s;
        }
        return 0;
    };
    int numMods = 0;
    for (int m = 0; m < params::kNumModSlots; ++m)
    {
        const int src = rawInt (p, params::modId (m, "src"));
        const float amt = rawValue (p, params::modId (m, "amt"));
        const auto dest = p.modDest (m);
        if (src <= 0 || dest.isEmpty() || rawValue (p, params::modId (m, "on")) < 0.5f || std::abs (amt) < 0.0005f)
            continue;
        ++numMods;
        const auto destName = p.modDestName (dest);
        const auto amountText = (amt > 0 ? "+" : "") + pct (amt);
        const auto text = params::modSources[juce::jlimit (0, params::modSources.size() - 1, src)] + " > " + destName + "  " + amountText;
        int best = -1;
        int bestLen = 0;
        for (int i = 0; i < numAudio; ++i)
            for (const auto& prefix : g.nodes[(size_t) i].prefixes)
                if (prefix.length() > bestLen && dest.startsWith (prefix))
                {
                    best = i;
                    bestLen = prefix.length();
                }
        if (best < 0)
            if (const int owner = sourceOwning (dest); owner > 0)
                best = sourceNode (owner);
        const int from = sourceNode (src);
        if (! p.modRouteWorks (m))   // a per-voice source on a global destination: no wire, a warning
        {
            g.nodes[(size_t) from].warnings.add ("per voice: can't reach " + destName);
            g.nodes[(size_t) from].mods.add ("> " + destName + "  (inactive)");
            continue;
        }
        if (best >= 0)
        {
            g.nodes[(size_t) best].mods.add (text);
            g.modEdges.push_back ({ from, best, amt, destName });
        }
        else
            g.otherMods.add (text);
        g.nodes[(size_t) from].mods.add ("> " + destName + "  " + amountText);
    }
    for (auto& n : g.nodes)
        if (n.kind == Kind::ModSource)
        {
            const int outs = (int) std::count_if (g.modEdges.begin(), g.modEdges.end(),
                                                  [&] (const RoutingModEdge& e) { return &g.nodes[(size_t) e.from] == &n; });
            n.detail = outs == 0 ? juce::String ("modulated only") : juce::String (outs) + (outs == 1 ? " route" : " routes");
        }

    juce::StringArray parts;
    auto count = [&parts] (int n, const char* one, const char* many) {
        if (n > 0)
            parts.add (juce::String (n) + " " + (n == 1 ? one : many));
    };
    count (numOscs, "osc", "oscs");
    count (numSlots, "slot", "slots");
    count (numLanes, "lane", "lanes");
    count (numInserts, "insert", "inserts");
    int busCount = 0;
    for (bool b : busUsed)
        busCount += b ? 1 : 0;
    count (busCount, "bus", "buses");
    count (numMods, "mod route", "mod routes");
    g.summary = parts.isEmpty() ? juce::String ("nothing sounds") : parts.joinIntoString (juce::String::fromUTF8 ("  \xc2\xb7  "));
    return g;
}

//==============================================================================

namespace
{
    constexpr float kColW = 210.0f, kColGap = 80.0f, kRowGap = 12.0f, kGroupGap = 34.0f;
    constexpr float kHead = 44.0f, kItemH = 20.0f, kLineH = 16.0f, kPad = 8.0f;
    constexpr float kToolbar = 48.0f;
    constexpr float kGroupPad = 12.0f;   // an oscillator's frame around its slots
    const juce::Colour kWarn { 0xffe0525f };
    const juce::Colour kMod { 0xffe11d74 };
}

RoutingView::RoutingView (ModerProcessor& p, std::function<void (const RoutingNode&)> nav)
    : processor (p), onNavigate (std::move (nav))
{
    setWantsKeyboardFocus (true);
    addAndMakeVisible (closeButton);
    closeButton.onClick = [this] { close(); };
    addAndMakeVisible (fitButton);
    fitButton.setTooltip ("Fit the whole graph (double-click the background)");
    fitButton.onClick = [this] { fit(); };
    addAndMakeVisible (modButton);
    modButton.setClickingTogglesState (true);
    modButton.setToggleState (true, juce::dontSendNotification);
    modButton.setColour (juce::TextButton::buttonOnColourId, juce::Colour (0xffe11d74));
    modButton.setTooltip ("Show the modulation: each source and where its routes go");
    modButton.onClick = [this] { layout(); fit(); };
    rebuild();
    startTimerHz (15);
}

void RoutingView::opened() { grabKeyboardFocus(); }

bool RoutingView::keyPressed (const juce::KeyPress& k)
{
    if (k == juce::KeyPress::escapeKey)
    {
        close();
        return true;
    }
    return false;
}

void RoutingView::resized()
{
    auto bar = getLocalBounds().removeFromTop ((int) kToolbar).reduced (14, 8);
    closeButton.setBounds (bar.removeFromRight (32).withSizeKeepingCentre (30, 30));
    bar.removeFromRight (8);
    fitButton.setBounds (bar.removeFromRight (56).withSizeKeepingCentre (56, 26));
    bar.removeFromRight (8);
    modButton.setBounds (bar.removeFromRight (56).withSizeKeepingCentre (56, 26));
    if (! fitted && ! world_.isEmpty())
        fit();
}

juce::Rectangle<float> RoutingView::canvas() const
{
    return getLocalBounds().toFloat().withTrimmedTop (kToolbar).reduced (10.0f).withTrimmedTop (-4.0f);
}

void RoutingView::timerCallback()
{
    rebuild();
    repaint();   // meters
}

void RoutingView::rebuild()
{
    graph_ = buildRoutingGraph (processor);
    const auto sig = graph_.signature();
    if (sig == signature_)
        return;
    signature_ = sig;
    hovered = -1;
    layout();
    if (! fitted && ! getLocalBounds().isEmpty())
        fit();
}

float RoutingView::nodeHeight (const RoutingNode& n) const
{
    float h = kHead + kItemH * (float) n.items.size() + kLineH * (float) n.warnings.size();
    if (! n.mods.isEmpty())
        h += kLineH;
    return h + (n.items.empty() && n.warnings.isEmpty() && n.mods.isEmpty() ? 0.0f : kPad);
}

void RoutingView::layout()
{
    const auto& nodes = graph_.nodes;
    boxes_.assign (nodes.size(), {});
    columns_.clear();

    auto present = [&nodes] (Kind k) {
        return std::any_of (nodes.begin(), nodes.end(), [k] (const RoutingNode& n) { return n.kind == k; });
    };
    float x = 0.0f;
    std::map<int, float> colX;
    auto column = [&] (Kind k, const char* title) {
        if (! present (k))
            return;
        colX[(int) k] = x;
        columns_.push_back ({ title, x });
        x += kColW + kColGap;
    };
    if (modButton.getToggleState())
        column (Kind::ModSource, "MODULATION");
    column (Kind::Slot, "OSCILLATORS / SLOTS");
    column (Kind::VoiceLane, "VOICE LANES");
    column (Kind::Bus, "BUSES");
    column (Kind::Main, present (Kind::Output) ? "MAIN" : "OUT");
    column (Kind::Output, "OUTPUTS");

    // Oscillators: a frame each (title row, its slots stacked inside, then its warnings / mod line)
    float y = 0.0f;
    for (int o = 0; o < params::kNumOscs; ++o)
    {
        const int oscNode = graph_.find (Kind::Osc, o, o);
        if (oscNode < 0)
            continue;
        const auto& on = nodes[(size_t) oscNode];
        float slotY = y + kHead;
        for (size_t i = 0; i < nodes.size(); ++i)
        {
            const auto& n = nodes[i];
            if (n.osc != o || n.kind != Kind::Slot)
                continue;
            boxes_[i] = { colX[(int) Kind::Slot], slotY, kColW, nodeHeight (n) };
            slotY += boxes_[i].getHeight() + kRowGap;
        }
        const float footer = kLineH * (float) (on.warnings.size() + (on.mods.isEmpty() ? 0 : 1));
        const float bottom = slotY - kRowGap + (footer > 0.0f ? footer + 4.0f : 0.0f) + kGroupPad;
        boxes_[(size_t) oscNode] = { colX[(int) Kind::Slot] - kGroupPad, y, kColW + 2.0f * kGroupPad, bottom - y };
        y = bottom + kGroupGap;
    }
    const float oscsH = std::max (0.0f, y - kGroupGap);

    // The later columns: stacked, centred on the oscillators
    auto stack = [&] (Kind k) {
        float total = 0.0f;
        for (const auto& n : nodes)
            if (n.kind == k)
                total += nodeHeight (n) + kRowGap;
        total -= kRowGap;
        float yy = std::max (0.0f, (oscsH - total) * 0.5f);
        for (size_t i = 0; i < nodes.size(); ++i)
            if (nodes[i].kind == k)
            {
                boxes_[i] = { colX[(int) k], yy, kColW, nodeHeight (nodes[i]) };
                yy += boxes_[i].getHeight() + kRowGap;
            }
    };
    if (modButton.getToggleState())   // top-aligned
    {
        float yy = 0.0f;
        for (size_t i = 0; i < nodes.size(); ++i)
            if (nodes[i].kind == Kind::ModSource)
            {
                boxes_[i] = { colX[(int) Kind::ModSource], yy, kColW, nodeHeight (nodes[i]) };
                yy += boxes_[i].getHeight() + kRowGap;
            }
    }
    stack (Kind::VoiceLane);
    stack (Kind::Bus);
    stack (Kind::Main);
    stack (Kind::Output);

    world_ = {};
    for (const auto& b : boxes_)
        if (! b.isEmpty())
            world_ = world_.isEmpty() ? b : world_.getUnion (b);
    // Mod routes to destinations outside the signal path: a list under the graph
    modBox_ = {};
    if (! graph_.otherMods.isEmpty() && modButton.getToggleState())
    {
        modBox_ = { 0.0f, world_.getBottom() + kGroupGap, 2.0f * kColW + kColGap,
                    kHead - 12.0f + kLineH * (float) graph_.otherMods.size() + kPad };
        world_ = world_.getUnion (modBox_);
    }
    world_ = world_.withTrimmedTop (-28.0f);   // column titles
    if (modButton.getToggleState() && ! graph_.modEdges.empty())
        world_ = world_.withTrimmedLeft (-70.0f);   // source-to-source wires loop round the left
}

juce::AffineTransform RoutingView::worldToView() const
{
    return juce::AffineTransform::scale (zoom).translated (pan.x, pan.y);
}

juce::Point<float> RoutingView::toWorld (juce::Point<float> v) const
{
    return { (v.x - pan.x) / zoom, (v.y - pan.y) / zoom };
}

void RoutingView::fit()
{
    const auto c = canvas().reduced (20.0f);
    if (world_.isEmpty() || c.isEmpty())
        return;
    zoom = juce::jlimit (0.2f, 1.6f, std::min (c.getWidth() / world_.getWidth(), c.getHeight() / world_.getHeight()));
    pan = { c.getCentreX() - world_.getCentreX() * zoom, c.getCentreY() - world_.getCentreY() * zoom };
    fitted = true;
    repaint();
}

void RoutingView::zoomAround (juce::Point<float> pos, float factor)
{
    const auto w = toWorld (pos);
    zoom = juce::jlimit (0.2f, 3.0f, zoom * factor);
    pan = { pos.x - w.x * zoom, pos.y - w.y * zoom };
    repaint();
}

int RoutingView::nodeAt (juce::Point<float> viewPos) const
{
    if (! canvas().contains (viewPos))
        return -1;
    const auto w = toWorld (viewPos);
    int frame = -1;
    for (size_t i = 0; i < boxes_.size(); ++i)
        if (boxes_[i].contains (w))
        {
            if (graph_.nodes[i].kind != Kind::Osc)
                return (int) i;
            frame = (int) i;   // an oscillator's frame: only where none of its slots is
        }
    return frame;
}

void RoutingView::mouseMove (const juce::MouseEvent& e)
{
    const int h = nodeAt (e.position);
    setMouseCursor (h >= 0 ? juce::MouseCursor::PointingHandCursor : juce::MouseCursor::NormalCursor);
    if (h != hovered)
    {
        hovered = h;
        repaint();
    }
}

void RoutingView::mouseExit (const juce::MouseEvent&)
{
    hovered = -1;
    repaint();
}

void RoutingView::mouseDown (const juce::MouseEvent& e)
{
    dragStart = e.position;
    panStart = pan;
    dragging = false;
}

void RoutingView::mouseDrag (const juce::MouseEvent& e)
{
    if (! dragging && e.position.getDistanceFrom (dragStart) < 4.0f)
        return;
    dragging = true;
    setMouseCursor (juce::MouseCursor::DraggingHandCursor);
    pan = panStart + (e.position - dragStart);
    repaint();
}

void RoutingView::mouseUp (const juce::MouseEvent& e)
{
    if (dragging)
    {
        dragging = false;
        setMouseCursor (juce::MouseCursor::NormalCursor);
        return;
    }
    const int n = nodeAt (e.position);
    if (n >= 0 && onNavigate)
    {
        const auto node = graph_.nodes[(size_t) n];   // a copy: navigating closes (and later deletes) this view
        auto nav = onNavigate;
        nav (node);
    }
}

void RoutingView::mouseDoubleClick (const juce::MouseEvent& e)
{
    if (nodeAt (e.position) < 0)
        fit();
}

void RoutingView::mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& w)
{
    // Trackpad scroll pans; a mouse wheel (or Cmd / Ctrl + scroll) zooms
    if (w.isSmooth && ! e.mods.isCommandDown() && ! e.mods.isCtrlDown())
    {
        pan += juce::Point<float> (w.deltaX, w.deltaY) * 300.0f;
        repaint();
        return;
    }
    zoomAround (e.position, std::pow (1.0015f, (w.deltaY != 0.0f ? w.deltaY : w.deltaX) * 300.0f));
}

void RoutingView::mouseMagnify (const juce::MouseEvent& e, float scale)
{
    zoomAround (e.position, scale);
}

juce::String RoutingView::getTooltip()
{
    if (hovered < 0 || hovered >= (int) graph_.nodes.size())
        return {};
    const auto& n = graph_.nodes[(size_t) hovered];
    juce::StringArray lines;
    for (const auto& w : n.warnings)
        lines.add ("! " + w);
    for (const auto& m : n.mods)
        lines.add (m);
    lines.add ("Click to open");
    return lines.joinIntoString ("\n");
}

void RoutingView::paint (juce::Graphics& g)
{
    const auto bounds = getLocalBounds().toFloat();
    g.setColour (theme::panel);
    g.fillRoundedRectangle (bounds, 14.0f);
    g.setColour (theme::panelBorder);
    g.drawRoundedRectangle (bounds.reduced (0.5f), 14.0f, 1.0f);

    // Toolbar
    {
        auto bar = bounds.withHeight (kToolbar).reduced (18.0f, 0.0f);
        g.setColour (theme::filter2);
        g.fillEllipse (bar.getX(), bar.getCentreY() - 5.0f, 10.0f, 10.0f);
        bar.removeFromLeft (20.0f);
        g.setColour (theme::textStrong);
        g.setFont (theme::font (15.0f, true));
        g.drawText ("ROUTING", bar.removeFromLeft (90.0f), juce::Justification::centredLeft);
        g.setColour (theme::text);
        g.setFont (theme::font (12.0f));
        g.drawText (graph_.summary, bar.removeFromLeft (520.0f), juce::Justification::centredLeft);
        g.setColour (theme::textMuted);
        bar.removeFromRight (180.0f);
        g.drawText (juce::String::fromUTF8 ("drag to pan  \xc2\xb7  scroll / pinch to zoom  \xc2\xb7  click to open"), bar,
                    juce::Justification::centredRight);
        g.setColour (theme::panelBorder);
        g.drawHorizontalLine ((int) kToolbar, bounds.getX() + 1.0f, bounds.getRight() - 1.0f);
    }

    const auto area = canvas();
    g.saveState();
    g.reduceClipRegion (area.toNearestInt());
    g.setColour (theme::well);
    g.fillRoundedRectangle (area, 10.0f);

    // Dot grid, so panning is visible
    {
        const float step = 28.0f * zoom;
        if (step > 6.0f)
        {
            g.setColour (theme::panelBorder);
            const float x0 = area.getX() + std::fmod (pan.x - area.getX(), step) - step;
            const float y0 = area.getY() + std::fmod (pan.y - area.getY(), step) - step;
            for (float yy = y0; yy < area.getBottom(); yy += step)
                for (float xx = x0; xx < area.getRight(); xx += step)
                    g.fillRect (xx, yy, 1.5f, 1.5f);
        }
    }

    g.addTransform (worldToView());
    const auto& nodes = graph_.nodes;
    auto connected = [this] (const RoutingEdge& e) { return hovered < 0 || e.from == hovered || e.to == hovered; };
    auto lit = [&] (int i) {
        if (hovered < 0 || i == hovered)
            return true;
        const auto& h = nodes[(size_t) hovered];
        const auto& n = nodes[(size_t) i];
        if (n.osc >= 0 && n.osc == h.osc && (n.kind == Kind::Osc) != (h.kind == Kind::Osc))
            return true;   // an oscillator and its slots
        for (const auto& e : graph_.edges)
            if ((e.from == hovered && e.to == i) || (e.to == hovered && e.from == i))
                return true;
        if (modButton.getToggleState())
            for (const auto& e : graph_.modEdges)
                if ((e.from == hovered && e.to == i) || (e.to == hovered && e.from == i))
                    return true;
        return false;
    };
    const bool showMod = modButton.getToggleState();

    // Column titles
    g.setFont (theme::font (11.0f, true));
    g.setColour (theme::textMuted);
    for (const auto& c : columns_)
        g.drawText (c.title, juce::Rectangle<float> (c.x, -26.0f, kColW, 18.0f), juce::Justification::centredLeft);

    // Oscillator frames (under everything): title row, the slots sit inside
    const auto& nodesRef = nodes;
    for (size_t i = 0; i < nodesRef.size(); ++i)
    {
        const auto& n = nodesRef[i];
        const auto r = boxes_[i];
        if (n.kind != Kind::Osc || r.isEmpty())
            continue;
        const float alpha = (lit ((int) i) ? 1.0f : 0.35f) * (n.silenced ? 0.55f : 1.0f);
        const bool hot = (int) i == hovered;
        g.setColour (theme::grid.withAlpha (0.35f * alpha));
        g.fillRoundedRectangle (r, 12.0f);
        g.setColour (n.colour.withAlpha ((hot ? 0.9f : 0.35f) * alpha));
        g.drawRoundedRectangle (r.reduced (0.5f), 12.0f, hot ? 2.0f : 1.2f);
        auto head = juce::Rectangle<float> (r.getX() + 14.0f, r.getY() + 2.0f, r.getWidth() - 24.0f, kHead - 8.0f);
        for (int b = n.badges.size(); --b >= 0;)
        {
            const auto& text = n.badges[b];
            g.setFont (theme::font (11.0f, true));
            const float w = juce::GlyphArrangement::getStringWidth (g.getCurrentFont(), text) + 12.0f;
            auto pill = head.removeFromRight (w).withSizeKeepingCentre (w, 18.0f);
            head.removeFromRight (4.0f);
            g.setColour (text == "MUTED" ? kWarn : theme::pulse);
            g.fillRoundedRectangle (pill, 9.0f);
            g.setColour (juce::Colours::white);
            g.drawText (text, pill, juce::Justification::centred);
        }
        g.setColour (theme::textStrong.withAlpha (alpha));
        g.setFont (theme::font (13.0f, true));
        const float tw = juce::GlyphArrangement::getStringWidth (g.getCurrentFont(), n.title) + 10.0f;
        g.drawText (n.title, head.removeFromLeft (tw), juce::Justification::centredLeft, true);
        g.setColour (theme::textMuted.withAlpha (alpha));
        g.setFont (theme::font (11.0f));
        g.drawText (n.detail, head, juce::Justification::centredLeft, true);
        float y = r.getBottom() - kGroupPad - kLineH * (float) (n.warnings.size() + (n.mods.isEmpty() ? 0 : 1));
        g.setFont (theme::font (11.0f, true));
        for (const auto& w : n.warnings)
        {
            g.setColour (kWarn.withAlpha (std::max (alpha, 0.8f)));
            g.drawText ("!  " + w, juce::Rectangle<float> (r.getX() + 14.0f, y, r.getWidth() - 24.0f, kLineH), juce::Justification::centredLeft, true);
            y += kLineH;
        }
        if (! n.mods.isEmpty())
        {
            g.setColour (kMod.withAlpha (alpha));
            g.drawText (juce::String (n.mods.size()) + (n.mods.size() == 1 ? " mod route" : " mod routes") + "  (hover)",
                        juce::Rectangle<float> (r.getX() + 14.0f, y, r.getWidth() - 24.0f, kLineH), juce::Justification::centredLeft, true);
        }
    }

    // Edges (under the nodes)
    for (const auto& e : graph_.edges)
    {
        const auto& a = boxes_[(size_t) e.from];
        const auto& b = boxes_[(size_t) e.to];
        const auto& na = nodes[(size_t) e.from];
        const bool sameColumn = std::abs (a.getX() - b.getX()) < 1.0f;
        const float ay = a.getY() + kHead * 0.5f;
        const float by = b.getY() + kHead * 0.5f;
        juce::Path path;
        juce::Point<float> end, dir;
        if (sameColumn)   // lane into a later lane: loop around the right side
        {
            const float rx = a.getRight();
            path.startNewSubPath (rx, ay);
            path.cubicTo (rx + 46.0f, ay, rx + 46.0f, by, rx + 4.0f, by);
            end = { rx + 4.0f, by };
            dir = { -1.0f, 0.0f };
        }
        else
        {
            const float ax = a.getRight(), bx = b.getX();
            const float dx = std::max (30.0f, (bx - ax) * 0.5f);
            path.startNewSubPath (ax, ay);
            path.cubicTo (ax + dx, ay, bx - dx, by, bx - 6.0f, by);
            end = { bx - 6.0f, by };
            dir = { 1.0f, 0.0f };
        }
        const float gain = juce::jlimit (0.0f, 1.0f, e.gain);
        const bool on = connected (e);
        auto colour = na.colour;
        if (na.silenced || gain <= 0.0001f)
            colour = theme::textMuted;
        colour = colour.withAlpha ((on ? 0.35f + 0.55f * gain : 0.10f) * (na.silenced ? 0.6f : 1.0f));
        g.setColour (colour);
        if (gain <= 0.0001f)
        {
            juce::Path dashed;
            const float dashes[] = { 5.0f, 4.0f };
            juce::PathStrokeType (1.4f).createDashedStroke (dashed, path, dashes, 2);
            g.fillPath (dashed);
        }
        else
            g.strokePath (path, juce::PathStrokeType (1.4f + 2.2f * gain, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        juce::Path arrow;
        arrow.addTriangle (end + dir * 6.0f, end + juce::Point<float> (-dir.y, dir.x) * 4.5f, end - juce::Point<float> (-dir.y, dir.x) * 4.5f);
        g.fillPath (arrow);
    }

    // Modulation wires: dashed, source colour, into the lower left of the node they modulate
    struct ModLabel { juce::Point<float> at; juce::String text; juce::Colour colour; bool on; };
    std::vector<ModLabel> modLabels;
    if (showMod)
        for (const auto& e : graph_.modEdges)
        {
            const auto& a = boxes_[(size_t) e.from];
            const auto& b = boxes_[(size_t) e.to];
            if (a.isEmpty() || b.isEmpty())
                continue;
            const bool on = hovered < 0 || e.from == hovered || e.to == hovered;
            const auto colour = nodes[(size_t) e.from].colour;
            const float ay = a.getY() + kHead * 0.5f;
            const float by = nodes[(size_t) e.to].kind == Kind::Osc ? b.getY() + kHead * 0.5f : b.getBottom() - 10.0f;
            juce::Path path;
            juce::Point<float> end, dir;
            if (std::abs (a.getX() - b.getX()) < 1.0f)   // source onto source: loop around the left side
            {
                path.startNewSubPath (a.getX(), ay);
                path.cubicTo (a.getX() - 50.0f, ay, b.getX() - 50.0f, by, b.getX() - 6.0f, by);
                end = { b.getX() - 6.0f, by };
            }
            else
            {
                const float ax = a.getRight(), bx = b.getX();
                const float dx = std::max (40.0f, (bx - ax) * 0.4f);
                path.startNewSubPath (ax, ay);
                path.cubicTo (ax + dx, ay, bx - dx, by, bx - 6.0f, by);
                end = { bx - 6.0f, by };
            }
            dir = { 1.0f, 0.0f };
            juce::Path dashed;
            const float dashes[] = { 6.0f, 4.0f };
            juce::PathStrokeType (on ? 1.8f : 1.2f).createDashedStroke (dashed, path, dashes, 2);
            g.setColour (colour.withAlpha (on ? 0.85f : 0.12f));
            g.fillPath (dashed);
            juce::Path arrow;
            arrow.addTriangle (end + dir * 6.0f, end + juce::Point<float> (0.0f, 4.0f), end - juce::Point<float> (0.0f, 4.0f));
            g.fillPath (arrow);
            modLabels.push_back ({ end, (e.amount > 0 ? "+" : "") + juce::String (juce::roundToInt (e.amount * 100.0f)) + "%",
                                   colour, on });
        }

    // Nodes
    const auto& voices = processor.uiVoices();
    for (size_t i = 0; i < nodes.size(); ++i)
    {
        const auto& n = nodes[i];
        const auto r = boxes_[i];
        if (r.isEmpty() || n.kind == Kind::Osc)   // (frames: drawn first)
            continue;
        const float alpha = (lit ((int) i) ? 1.0f : 0.35f) * (n.silenced ? 0.55f : 1.0f);
        const bool hot = (int) i == hovered;

        g.setColour (theme::shadow.withAlpha (0.08f * alpha));
        g.fillRoundedRectangle (r.translated (0.0f, 2.0f), 9.0f);
        g.setColour (theme::panel.withAlpha (std::max (alpha, 0.9f)));
        g.fillRoundedRectangle (r, 9.0f);
        g.setColour (n.colour.withAlpha ((hot ? 0.95f : 0.45f) * alpha));
        g.drawRoundedRectangle (r.reduced (0.5f), 9.0f, hot ? 2.0f : 1.2f);
        g.setColour (n.colour.withAlpha (alpha));
        g.fillRoundedRectangle (r.getX() + 6.0f, r.getY() + 10.0f, 4.0f, kHead - 20.0f, 2.0f);

        auto head = juce::Rectangle<float> (r.getX() + 18.0f, r.getY() + 4.0f, r.getWidth() - 26.0f, kHead - 8.0f);
        if (n.path >= 0 && n.lane >= 0)   // live meter: the lane's held peak over all voices
        {
            const float peak = voices.lanePeak[(size_t) n.path][(size_t) n.lane].load (std::memory_order_relaxed);
            const float v = juce::jlimit (0.0f, 1.0f, (juce::Decibels::gainToDecibels (peak, -60.0f) + 60.0f) / 60.0f);
            auto m = head.removeFromRight (8.0f).withSizeKeepingCentre (5.0f, kHead - 18.0f);
            g.setColour (theme::track.withAlpha (alpha));
            g.fillRoundedRectangle (m, 2.5f);
            if (v > 0.0f)
            {
                g.setColour ((peak > 0.99f ? kWarn : theme::sub1).withAlpha (alpha));
                g.fillRoundedRectangle (m.withTrimmedTop (m.getHeight() * (1.0f - v)), 2.5f);
            }
            head.removeFromRight (6.0f);
        }
        for (int b = n.badges.size(); --b >= 0;)   // MUTED / SOLO pills, right of the title
        {
            const auto& text = n.badges[b];
            const bool mute = text == "MUTED";
            g.setFont (theme::font (11.0f, true));
            const float w = juce::GlyphArrangement::getStringWidth (g.getCurrentFont(), text) + 12.0f;
            auto pill = head.removeFromRight (w).withSizeKeepingCentre (w, 18.0f).withY (head.getY() + 3.0f);
            head.removeFromRight (4.0f);
            const auto c = mute ? kWarn : theme::pulse;
            g.setColour (c);
            g.fillRoundedRectangle (pill, 9.0f);
            g.setColour (juce::Colours::white);
            g.drawText (text, pill, juce::Justification::centred);
        }
        g.setColour (theme::textStrong.withAlpha (alpha));
        g.setFont (theme::font (13.0f, true));
        g.drawText (n.title, head.withHeight (head.getHeight() * 0.5f + 2.0f), juce::Justification::bottomLeft, true);
        g.setColour (theme::textMuted.withAlpha (alpha));
        g.setFont (theme::font (11.0f));
        g.drawText (n.detail, head.withTrimmedTop (head.getHeight() * 0.5f + 2.0f), juce::Justification::topLeft, true);

        float y = r.getY() + kHead;
        for (const auto& it : n.items)
        {
            auto chip = juce::Rectangle<float> (r.getX() + 12.0f, y, r.getWidth() - 24.0f, kItemH - 4.0f);
            g.setColour (it.colour.withAlpha ((it.off ? 0.05f : 0.12f) * alpha));
            g.fillRoundedRectangle (chip, 5.0f);
            g.setColour ((it.off ? theme::textMuted : theme::text).withAlpha (alpha));
            g.setFont (theme::font (11.0f));
            const auto label = it.off ? it.text + "  (off)" : it.text;
            g.drawText (label, chip.reduced (8.0f, 0.0f), juce::Justification::centredLeft, true);
            if (it.off)
                g.drawHorizontalLine ((int) chip.getCentreY(), chip.getX() + 8.0f,
                                      chip.getX() + 8.0f + juce::GlyphArrangement::getStringWidth (g.getCurrentFont(), it.text));
            y += kItemH;
        }
        g.setFont (theme::font (11.0f, true));
        for (const auto& w : n.warnings)
        {
            g.setColour (kWarn.withAlpha (std::max (alpha, 0.8f)));
            g.drawText ("!  " + w, juce::Rectangle<float> (r.getX() + 14.0f, y, r.getWidth() - 24.0f, kLineH),
                        juce::Justification::centredLeft, true);
            y += kLineH;
        }
        if (! n.mods.isEmpty())
        {
            g.setColour (kMod.withAlpha (alpha));
            g.drawText (juce::String (n.mods.size()) + (n.mods.size() == 1 ? " mod route" : " mod routes") + "  (hover)",
                        juce::Rectangle<float> (r.getX() + 14.0f, y, r.getWidth() - 24.0f, kLineH),
                        juce::Justification::centredLeft, true);
        }
    }

    // Amounts at the wire ends, over the nodes
    g.setFont (theme::font (11.0f, true));
    for (const auto& l : modLabels)
    {
        const float w = juce::GlyphArrangement::getStringWidth (g.getCurrentFont(), l.text) + 10.0f;
        const juce::Rectangle<float> pill (l.at.x - w - 4.0f, l.at.y - 17.0f, w, 15.0f);
        g.setColour (theme::panel.withAlpha (l.on ? 1.0f : 0.4f));
        g.fillRoundedRectangle (pill, 7.0f);
        g.setColour (l.colour.withAlpha (l.on ? 1.0f : 0.25f));
        g.drawRoundedRectangle (pill, 7.0f, 1.0f);
        g.drawText (l.text, pill, juce::Justification::centred);
    }

    if (! modBox_.isEmpty())
    {
        g.setColour (theme::panel);
        g.fillRoundedRectangle (modBox_, 9.0f);
        g.setColour (kMod.withAlpha (0.4f));
        g.drawRoundedRectangle (modBox_.reduced (0.5f), 9.0f, 1.2f);
        g.setColour (theme::textStrong);
        g.setFont (theme::font (12.0f, true));
        g.drawText ("OTHER MOD ROUTES", modBox_.reduced (14.0f, 0.0f).withHeight (kHead - 14.0f), juce::Justification::centredLeft);
        g.setFont (theme::font (11.0f));
        g.setColour (theme::text);
        float y = modBox_.getY() + kHead - 14.0f;
        for (const auto& m : graph_.otherMods)
        {
            g.drawText (m, juce::Rectangle<float> (modBox_.getX() + 14.0f, y, modBox_.getWidth() - 28.0f, kLineH),
                        juce::Justification::centredLeft, true);
            y += kLineH;
        }
    }
    g.restoreState();
}

} // namespace moder
