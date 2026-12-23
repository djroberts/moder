#include "BusPanel.h"

#include "Theme.h"

namespace moder
{

juce::Colour fxColour (int type)
{
    switch (type)
    {
        case moderfx::FxReverb:     return theme::pitch;
        case moderfx::FxChorus:     return theme::unison;
        case moderfx::FxDelay:      return theme::pulse;
        case moderfx::FxPhaser:     return theme::tri;
        case moderfx::FxFlanger:    return theme::sine;
        case moderfx::FxRingMod:    return theme::saw;
        case moderfx::FxTremolo:    return theme::lfo;
        case moderfx::FxDisperser:  return theme::drift;
        case moderfx::FxCompressor: return theme::drift;
        case moderfx::FxWaveshaper: return theme::pulse;
        case moderfx::FxCosmos:     return theme::pitch;
        default:                    return theme::noise;
    }
}

namespace
{
    // A selection index: bus * kSel + place in its chain
    constexpr int kSel = params::kBusFxPool;

    // The effects a bus offers, in menu order (the waveshaper needs a drawn curve: the lanes' shaper does that)
    const std::vector<int>& offeredTypes()
    {
        using namespace moderfx;
        static const std::vector<int> types { FxReverb, FxCosmos, FxDelay, FxChorus, FxPhaser, FxFlanger,
                                              FxTremolo, FxRingMod, FxDisperser, FxCompressor };
        return types;
    }

    void addTypeItems (juce::PopupMenu& menu, int idBase, int current)
    {
        for (int t : offeredTypes())
            menu.addItem (idBase + t, moderfx::fxInfo (t).name, true, t == current);
    }
}

//==============================================================================
/** Binds a knob, combo box or toggle to one setting of a bus effect (the processor's store, not a host
    parameter); follows the store (automation, presets) and writes it back, wrapping host gestures. */
class BusFxBinding final : private juce::Timer
{
public:
    BusFxBinding (ModerProcessor& p, int po, int k, juce::Slider& s, int type)
        : processor (p), pool (po), key (k), slider (&s)
    {
        s.setNormalisableRange ({ 0.0, 1.0 });
        if (key == params::BusFxMix)
            s.textFromValueFunction = [] (double v) { return juce::String (juce::roundToInt (v * 100.0)) + " %"; };
        else
            s.textFromValueFunction = [type, i = key - params::BusFxP1] (double v) { return moderfx::fxParamText (type, i, (float) v); };
        s.valueFromTextFunction = [] (const juce::String& t) { return juce::jlimit (0.0, 1.0, t.getDoubleValue() / 100.0); };
        const auto& info = moderfx::fxInfo (type);
        s.setDoubleClickReturnValue (true, key == params::BusFxMix ? info.defaultMix : info.defaults[(size_t) (key - params::BusFxP1)]);
        s.setValue (p.busFxValue (pool, key), juce::dontSendNotification);
        s.updateText();
        s.onValueChange = [this] { if (! updating) processor.setBusFxValue (pool, key, (float) slider->getValue()); };
        s.onDragStart = [this] { processor.busFxGesture (pool, key, true); };
        s.onDragEnd = [this] { processor.busFxGesture (pool, key, false); };
        startTimerHz (20);
    }

    BusFxBinding (ModerProcessor& p, int po, int k, juce::ComboBox& c)
        : processor (p), pool (po), key (k), combo (&c)
    {
        c.setSelectedId (juce::roundToInt (p.busFxValue (pool, key)) + 1, juce::dontSendNotification);
        c.onChange = [this]
        {
            if (! updating && combo->getSelectedId() > 0)
                complete ((float) (combo->getSelectedId() - 1));
        };
        startTimerHz (10);
    }

    BusFxBinding (ModerProcessor& p, int po, int k, juce::Button& b)
        : processor (p), pool (po), key (k), button (&b)
    {
        b.setClickingTogglesState (true);
        b.setToggleState (p.busFxValue (pool, key) > 0.5f, juce::dontSendNotification);
        b.onClick = [this] { if (! updating) complete (button->getToggleState() ? 1.0f : 0.0f); };
        startTimerHz (10);
    }

    ~BusFxBinding() override { stopTimer(); }

private:
    void complete (float v)
    {
        processor.busFxGesture (pool, key, true);
        processor.setBusFxValue (pool, key, v);
        processor.busFxGesture (pool, key, false);
    }
    void timerCallback() override
    {
        const float v = processor.busFxValue (pool, key);
        const juce::ScopedValueSetter<bool> guard (updating, true);
        if (slider != nullptr && slider->getThumbBeingDragged() < 0 && ! juce::approximatelyEqual ((float) slider->getValue(), v))
            slider->setValue (v, juce::dontSendNotification);
        if (combo != nullptr && combo->getSelectedId() != juce::roundToInt (v) + 1)
            combo->setSelectedId (juce::roundToInt (v) + 1, juce::dontSendNotification);
        if (button != nullptr && button->getToggleState() != (v > 0.5f))
            button->setToggleState (v > 0.5f, juce::dontSendNotification);
    }

    ModerProcessor& processor;
    const int pool, key;
    juce::Slider* slider = nullptr;
    juce::ComboBox* combo = nullptr;
    juce::Button* button = nullptr;
    bool updating = false;
};

//==============================================================================
BusFxEditor::BusFxEditor (ModerProcessor& p, int b, int s)
    : bus (b), slot (s), pool (p.busFxPoolSlot (b, s)), type (p.busFxType (b, s)), processor (p)
{
    const auto& info = moderfx::fxInfo (type);
    const auto accent = fxColour (type);

    for (int t : offeredTypes())
        typeBox.addItem (moderfx::fxInfo (t).name, t + 1);
    typeBox.setSelectedId (type + 1, juce::dontSendNotification);
    typeBox.setColour (juce::ComboBox::focusedOutlineColourId, accent);
    typeBox.setTooltip ("The effect (a new one starts from its defaults)");
    typeBox.onChange = [this]
    {
        const int t = typeBox.getSelectedId() - 1;
        if (t > 0 && t != type)
            processor.setBusFxType (bus, slot, t);   // the panel rebuilds this editor for the new type
    };
    addAndMakeVisible (typeBox);

    onButton.setColour (juce::ToggleButton::tickColourId, accent);
    onButton.setTooltip ("Bypass / enable (cross-fades)");
    bindings.push_back (std::make_unique<BusFxBinding> (p, pool, params::BusFxOn, onButton));
    addAndMakeVisible (onButton);

    if (! info.modes.isEmpty())
    {
        modeBox.addItemList (info.modes, 1);
        modeBox.setColour (juce::ComboBox::focusedOutlineColourId, accent);
        modeBox.setTooltip (info.name + " mode");
        bindings.push_back (std::make_unique<BusFxBinding> (p, pool, params::BusFxMode, modeBox));
        addAndMakeVisible (modeBox);
    }

    auto knobFor = [&] (int key, const juce::String& name)
    {
        auto knob = std::make_unique<Knob> (params::busFxDestId (pool, key), name, accent);
        knob->binding = std::make_shared<BusFxBinding> (p, pool, key, knob->slider, type);
        addAndMakeVisible (*knob);
        return knob;
    };
    for (int k = 0; k < moderfx::numFxParams; ++k)
        if (info.params[(size_t) k].isNotEmpty())
        {
            auto knob = knobFor (params::BusFxP1 + k, info.params[(size_t) k]);
            if (k == moderfx::fxSyncParam (type))
                knob->slider.setTooltip ("Tempo sync: overrides " + info.params[0] + " (Off = free)");
            knobs.push_back (std::move (knob));
        }
    auto mix = knobFor (params::BusFxMix, "Mix");
    mix->slider.setTooltip ("Dry / wet");
    knobs.push_back (std::move (mix));

    if (type == moderfx::FxCompressor)
        startTimerHz (24);
}

BusFxEditor::~BusFxEditor() { stopTimer(); }

void BusFxEditor::timerCallback()
{
    const float r = processor.busFxReductionDb (bus, slot);
    shownReduction = r > shownReduction ? r : shownReduction * 0.85f + r * 0.15f;
    repaint (meterArea);
}

void BusFxEditor::paint (juce::Graphics& g)
{
    const auto accent = fxColour (type);
    if (! modeLabel.isEmpty())
    {
        g.setColour (theme::textMuted);
        g.setFont (theme::font (10.5f, true));
        g.drawText ("MODE", modeLabel, juce::Justification::centredRight);
    }

    if (! meterArea.isEmpty())
    {
        // Gain reduction: ten LEDs, 0..20 dB
        constexpr int leds = 10;
        auto m = meterArea.toFloat();
        g.setColour (theme::textMuted);
        g.setFont (theme::font (10.0f, true));
        g.drawText ("GR", m.removeFromLeft (24.0f), juce::Justification::centredLeft);
        auto value = m.removeFromRight (56.0f);
        g.drawText (juce::String (shownReduction, 1) + " dB", value, juce::Justification::centredRight);
        const float w = (m.getWidth() - (float) (leds - 1) * 3.0f) / (float) leds;
        for (int i = 0; i < leds; ++i)
        {
            const bool lit = shownReduction >= 2.0f * (float) i + 1.0f;
            auto led = juce::Rectangle<float> (m.getX() + (float) i * (w + 3.0f), m.getCentreY() - 4.0f, w, 8.0f);
            g.setColour (lit ? accent.withAlpha (0.6f + 0.04f * (float) i) : theme::well);
            g.fillRoundedRectangle (led, 2.5f);
        }
    }

    g.setColour (theme::textMuted);
    g.setFont (theme::font (10.5f));
    g.drawFittedText (moderfx::fxInfo (type).tooltip, infoArea, juce::Justification::topLeft, 3, 0.9f);
}

void BusFxEditor::resized()
{
    auto b = getLocalBounds();
    auto top = b.removeFromTop (24);
    typeBox.setBounds (top.removeFromLeft (juce::jmin (140, top.getWidth())));
    top.removeFromLeft (8);
    onButton.setBounds (top.removeFromLeft (44));
    modeLabel = {};
    if (modeBox.isVisible())
    {
        top.removeFromLeft (6);
        modeLabel = top.removeFromLeft (40);
        top.removeFromLeft (6);
        modeBox.setBounds (top.removeFromLeft (juce::jmin (120, top.getWidth())));
    }

    b.removeFromTop (8);
    auto row = b.removeFromTop (juce::jmin (76, b.getHeight()));
    const int n = (int) knobs.size();
    const int kw = n > 0 ? juce::jmin (72, row.getWidth() / n) : 0;
    row = row.withSizeKeepingCentre (kw * n, row.getHeight()).withX (row.getX());
    for (auto& k : knobs)
        k->setBounds (row.removeFromLeft (kw));

    meterArea = {};
    if (type == moderfx::FxCompressor)
    {
        b.removeFromTop (4);
        meterArea = b.removeFromTop (16).withWidth (juce::jmin (260, b.getWidth()));
    }
    b.removeFromTop (6);
    infoArea = b;
}

//==============================================================================
/** One bus: its name and the lanes that feed it, volume and pan (buses 1..3), then its effects and +. */
class BusPanel::Column final : public juce::Component
{
public:
    struct Chip final : public juce::Component, public juce::SettableTooltipClient
    {
        Column& column;
        const int slot, type;
        bool on = false, selected = false, dragging = false;

        Chip (Column& c, int s, int t) : column (c), slot (s), type (t)
        {
            setTooltip ("Click to edit, drag to reorder or move to another bus, click the dot to bypass, right-click for type / remove");
            setMouseCursor (juce::MouseCursor::DraggingHandCursor);
        }
        juce::Rectangle<float> dot() const { return getLocalBounds().toFloat().removeFromLeft (22.0f).withSizeKeepingCentre (8.0f, 8.0f); }

        void paint (juce::Graphics& g) override
        {
            const auto c = fxColour (type);
            auto r = getLocalBounds().toFloat().reduced (1.0f);
            const float a = on ? 1.0f : 0.45f;
            g.setColour (c.withAlpha ((selected ? 0.24f : 0.11f) * a));
            g.fillRoundedRectangle (r, 7.0f);
            g.setColour (selected ? c : c.withAlpha (0.5f * a));
            g.drawRoundedRectangle (r, 7.0f, selected ? 2.0f : 1.2f);

            const auto d = dot();
            if (on)
            {
                g.setColour (c.withAlpha (0.3f));
                g.fillEllipse (d.expanded (2.5f));
                g.setColour (c);
                g.fillEllipse (d);
            }
            else
            {
                g.setColour (theme::textMuted.withAlpha (0.7f));
                g.drawEllipse (d, 1.3f);
            }

            g.setColour ((on ? theme::textStrong : theme::textMuted).withAlpha (dragging ? 0.4f : 1.0f));
            g.setFont (theme::font (11.0f, true));
            g.drawFittedText (moderfx::fxInfo (type).name, getLocalBounds().withTrimmedLeft (20).reduced (4, 0),
                              juce::Justification::centredLeft, 1, 0.75f);
        }

        void mouseDown (const juce::MouseEvent& e) override
        {
            auto& panel = column.owner;
            if (e.mods.isPopupMenu())
            {
                panel.showFxMenu (column.bus, slot, *this);
                return;
            }
            if (dot().expanded (5.0f).contains (e.position))
            {
                panel.processor.setBusFxOn (column.bus, slot, ! on);
                return;
            }
            const int index = column.bus * kSel + slot;
            panel.select (panel.selected == index ? -1 : index);
        }
        void mouseDrag (const juce::MouseEvent& e) override
        {
            if (e.mods.isPopupMenu() || e.getDistanceFromDragStart() < 4)
                return;
            dragging = true;
            column.dragOver (e);
            repaint();
        }
        void mouseUp (const juce::MouseEvent&) override
        {
            if (! dragging)
                return;
            dragging = false;
            column.dropDrag (slot);
        }
    };

    Column (BusPanel& o, int b) : owner (o), bus (b)
    {
        auto& state = o.processor.state();
        const auto c = busColour (b);
        volume = std::make_unique<Knob> (state, params::busId (b, "volume"), "Vol", c);
        pan = std::make_unique<Knob> (state, params::busId (b, "pan"), "Pan", c);
        volume->slider.setTooltip (b == params::kMainBus ? juce::String ("Main output level (after its effects)")
                                                         : params::busName (b) + " level into main (after its effects)");
        pan->slider.setTooltip (params::busName (b) + " stereo balance");
        addAndMakeVisible (*volume);
        addAndMakeVisible (*pan);
        addButton.setButtonText ("+");
        addButton.setTooltip ("Add an effect to " + params::busName (b));
        addButton.setColour (juce::TextButton::buttonColourId, theme::panel);
        addButton.setColour (juce::TextButton::textColourOffId, c);
        addButton.onClick = [this] { owner.showAddMenu (bus, addButton); };
        addAndMakeVisible (addButton);
    }

    void setEffects (const std::vector<std::pair<int, bool>>& types, int feeding)
    {
        chips.clear();
        for (size_t s = 0; s < types.size(); ++s)
        {
            auto chip = std::make_unique<Chip> (*this, (int) s, types[s].first);
            chip->on = types[s].second;
            chip->selected = owner.selected == bus * kSel + (int) s;
            addAndMakeVisible (*chip);
            chips.push_back (std::move (chip));
        }
        lanes = feeding;
        resized();
        repaint();
    }
    void setSelected (int sel)
    {
        for (auto& c : chips)
        {
            const bool s = sel == bus * kSel + c->slot;
            if (c->selected != s)
            {
                c->selected = s;
                c->repaint();
            }
        }
    }

    // Top: name pill (left) beside the volume / pan knobs (right), then what feeds it, then the chain
    static constexpr int kTopH = 52, kHeaderH = 22, kFedH = 16, kChipH = 24, kGap = 4, kPillW = 52;
    // Rows (effects + the add button) at a pitch (chip height + gap): the chips shrink when a chain is long
    static int heightFor (int rows, int rowPitch) { return kTopH + kFedH + 2 * kGap + rows * rowPitch + 8; }
    int pitch = kChipH + kGap;

    void resized() override
    {
        auto b = getLocalBounds().reduced (4, 4);
        auto top = b.removeFromTop (kTopH);
        header = top.withWidth (juce::jmin (kPillW, top.getWidth())).withHeight (kHeaderH);
        knobArea = top.withTrimmedLeft (kPillW + 2);
        {
            auto k = knobArea;
            volume->setBounds (k.removeFromLeft (k.getWidth() / 2));
            pan->setBounds (k);
        }
        fed = b.removeFromTop (kFedH);
        b.removeFromTop (kGap);
        chipTop = b.getY();
        for (auto& c : chips)
        {
            c->setBounds (b.removeFromTop (pitch - kGap));
            b.removeFromTop (kGap);
        }
        addButton.setBounds (b.removeFromTop (pitch - kGap - 2));
    }

    void paint (juce::Graphics& g) override
    {
        const auto c = busColour (bus);
        const bool main = bus == params::kMainBus;
        const bool live = lanes != 0 || main;
        g.setColour (c.withAlpha (live ? 0.06f : 0.03f));
        g.fillRoundedRectangle (getLocalBounds().toFloat(), 10.0f);
        if (main)
        {
            g.setColour (c.withAlpha (0.25f));
            g.drawRoundedRectangle (getLocalBounds().toFloat().reduced (0.5f), 10.0f, 1.0f);
        }

        // Name pill
        auto pill = header.toFloat().withWidth (juce::jmin ((float) header.getWidth(), main ? 52.0f : 50.0f));
        g.setColour (c.withAlpha (live ? 1.0f : 0.35f));
        g.fillRoundedRectangle (pill, pill.getHeight() * 0.5f);
        g.setColour (juce::Colours::white);
        g.setFont (theme::font (10.5f, true));
        g.drawText (params::busName (bus).toUpperCase(), pill, juce::Justification::centred);

        // What feeds it: lane dots
        auto f = fed.toFloat();
        g.setFont (theme::font (10.0f));
        if (lanes == 0 && ! main)
        {
            g.setColour (theme::textMuted.withAlpha (0.7f));
            g.drawText ("no lanes", f, juce::Justification::centredLeft);
        }
        else
        {
            for (int l = 0; l < kNumLanes; ++l)
                if ((lanes >> l & 1) != 0)
                {
                    auto d = f.removeFromLeft (15.0f).withSizeKeepingCentre (13.0f, 13.0f);
                    g.setColour (laneColour (l).withAlpha (0.2f));
                    g.fillEllipse (d);
                    g.setColour (laneColour (l));
                    g.setFont (theme::font (9.0f, true));
                    g.drawText (juce::String (l + 1), d, juce::Justification::centred);
                    f.removeFromLeft (2.0f);
                }
            if (main)
            {
                g.setColour (theme::textMuted);
                g.setFont (theme::font (10.0f));
                g.drawText (lanes != 0 ? "+ buses" : "buses", f, juce::Justification::centredLeft);
            }
        }

        if (dropIndex >= 0)
        {
            const int y = chipTop + dropIndex * pitch - kGap / 2;
            g.setColour (c);
            g.fillRoundedRectangle (juce::Rectangle<float> (4.0f, (float) y - 1.5f, (float) getWidth() - 8.0f, 3.0f), 1.5f);
        }
    }

    // Dragging a chip: the drop line goes in whichever column is under the pointer (any bus, not only its own)
    Column* columnAt (juce::Point<int> panelPos) const
    {
        for (auto& c : owner.columns)
            if (c->getBounds().contains (panelPos))
                return c.get();
        return nullptr;
    }
    void showDropAt (float y)
    {
        const int i = juce::jlimit (0, (int) chips.size(), juce::roundToInt ((y - (float) chipTop + kGap / 2) / (float) pitch));
        if (i != dropIndex)
        {
            dropIndex = i;
            repaint();
        }
    }
    void clearDrop()
    {
        if (dropIndex >= 0)
        {
            dropIndex = -1;
            repaint();
        }
    }
    void dragOver (const juce::MouseEvent& e)
    {
        auto* target = columnAt (e.getEventRelativeTo (&owner).getPosition());
        for (auto& c : owner.columns)
            if (c.get() != target)
                c->clearDrop();
        if (target != nullptr)
            target->showDropAt (e.getEventRelativeTo (target).position.y);
    }
    void dropDrag (int from)
    {
        Column* target = nullptr;
        for (auto& c : owner.columns)
            if (c->dropIndex >= 0)
                target = c.get();
        if (target != nullptr)
        {
            int to = target->dropIndex;
            for (auto& c : owner.columns)
                c->clearDrop();
            if (target == this && to > from)
                --to;   // the dragged chip's own place does not count
            if (target != this || to != from)
            {
                const bool wasSelected = owner.selected == bus * kSel + from;
                const int slot = owner.processor.moveBusFxToBus (bus, from, target->bus, to);
                if (wasSelected)
                    owner.selected = slot >= 0 ? target->bus * kSel + slot : -1;
                owner.editor.reset();
                owner.shownStructure = {};
            }
        }
        repaint();
        // Rebuild after the dragged chip's mouse event is over (the rebuild deletes it)
        juce::Component::SafePointer<BusPanel> safe (&owner);
        juce::MessageManager::callAsync ([safe] { if (safe != nullptr) safe->refresh(); });
    }

    BusPanel& owner;
    const int bus;
    std::unique_ptr<Knob> volume, pan;
    juce::TextButton addButton;
    std::vector<std::unique_ptr<Chip>> chips;
    juce::Rectangle<int> header, fed, knobArea;
    int chipTop = 0, dropIndex = -1, lanes = 0;
};

//==============================================================================
BusPanel::BusPanel (ModerProcessor& p) : processor (p)
{
    for (int b = 0; b < params::kNumFxBuses; ++b)
    {
        columns[(size_t) b] = std::make_unique<Column> (*this, b);
        addAndMakeVisible (*columns[(size_t) b]);
    }
    closeButton.setButtonText (juce::String::fromUTF8 ("\xc3\x97  CLOSE"));
    closeButton.setTooltip ("Close the editor");
    closeButton.setMouseCursor (juce::MouseCursor::PointingHandCursor);
    closeButton.onClick = [this] { select (-1); };
    closeButton.setColour (juce::TextButton::buttonColourId, theme::panel);
    closeButton.setColour (juce::TextButton::textColourOffId, theme::textStrong);
    addChildComponent (closeButton);
    refresh();
    startTimerHz (10);
}

BusPanel::~BusPanel()
{
    stopTimer();
    editor.reset();
    for (auto& c : columns)
        c.reset();
}

bool BusPanel::anyActive (ModerProcessor& p)
{
    for (int b = 0; b < params::kNumFxBuses; ++b)
        for (int s = 0; s < p.busFxCount (b); ++s)
            if (p.busFxOn (b, s))
                return true;
    return false;
}

void BusPanel::refresh()
{
    juce::String structure;
    std::array<std::vector<std::pair<int, bool>>, params::kNumFxBuses> lists;
    std::array<int, params::kNumFxBuses> feeding {};
    for (int b = 0; b < params::kNumFxBuses; ++b)
    {
        for (int s = 0; s < processor.busFxCount (b); ++s)
        {
            const int t = processor.busFxType (b, s);
            const bool on = processor.busFxOn (b, s);
            lists[(size_t) b].emplace_back (t, on);
            structure << t << (on ? '+' : '-') << ',';
        }
        feeding[(size_t) b] = processor.lanesIntoBus (b);
        structure << '/' << feeding[(size_t) b] << '|';
    }
    if (structure == shownStructure)
        return;
    shownStructure = structure;
    for (int b = 0; b < params::kNumFxBuses; ++b)
        columns[(size_t) b]->setEffects (lists[(size_t) b], feeding[(size_t) b]);
    resized();   // the longest chain sets the columns' height

    // The selection: gone, or its type changed (the editor is per type)
    if (selected >= 0)
    {
        const int b = selected / kSel, s = selected % kSel;
        if (s >= processor.busFxCount (b))
            select (-1);
        else if (editor == nullptr || editor->type != processor.busFxType (b, s) || editor->slot != s || editor->bus != b)
        {
            const int keep = selected;
            selected = -1;
            select (keep);
        }
    }
}

void BusPanel::select (int index)
{
    if (index >= 0 && (index % kSel) >= processor.busFxCount (index / kSel))
        index = -1;
    if (index == selected && (index < 0 || editor != nullptr))
        return;
    selected = index;
    editor.reset();
    if (index >= 0)
    {
        editor = std::make_unique<BusFxEditor> (processor, index / kSel, index % kSel);
        addAndMakeVisible (*editor);
        editor->sendLookAndFeelChange();   // built unparented: let its sliders pick up the editor's value boxes
    }
    closeButton.setVisible (index >= 0);
    for (auto& c : columns)
        c->setSelected (index);
    resized();
    repaint();
}

void BusPanel::showAddMenu (int bus, juce::Component& target)
{
    juce::PopupMenu menu;
    menu.addSectionHeader ("Add to " + params::busName (bus));
    addTypeItems (menu, 1, -1);
    juce::Component::SafePointer<BusPanel> safe (this);
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&target), [safe, bus] (int id)
    {
        if (safe == nullptr || id <= 0)
            return;
        const int slot = safe->processor.addBusFx (bus, id - 1);
        safe->refresh();
        if (slot >= 0)
            safe->select (bus * kSel + slot);
    });
}

void BusPanel::showFxMenu (int bus, int slot, juce::Component& target)
{
    const int type = processor.busFxType (bus, slot);
    const bool on = processor.busFxOn (bus, slot);
    const int count = processor.busFxCount (bus);
    juce::PopupMenu menu, types;
    addTypeItems (types, 100, type);
    menu.addSubMenu ("Type", types);
    menu.addItem (1, on ? "Bypass" : "Enable");
    menu.addItem (2, "Move up", slot > 0);
    menu.addItem (3, "Move down", slot + 1 < count);
    menu.addSeparator();
    menu.addItem (4, "Remove");
    juce::Component::SafePointer<BusPanel> safe (this);
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&target), [safe, bus, slot, on] (int id)
    {
        if (safe == nullptr || id <= 0)
            return;
        auto& p = safe->processor;
        const int index = bus * kSel + slot;
        if (id >= 100)
            p.setBusFxType (bus, slot, id - 100);
        else if (id == 1)
        {
            p.setBusFxOn (bus, slot, ! on);
        }
        else if (id == 2 || id == 3)
        {
            const int to = slot + (id == 2 ? -1 : 1);
            p.moveBusFx (bus, slot, to);
            if (safe->selected == index)
                safe->selected = bus * kSel + to;
            safe->editor.reset();   // rebuilt for the slot it follows
        }
        else if (id == 4)
        {
            p.removeBusFx (bus, slot);
            if (safe->selected == index)
                safe->select (-1);
            else if (safe->selected > index && safe->selected / kSel == bus)
            {
                safe->selected -= 1;
                safe->editor.reset();
            }
        }
        safe->shownStructure = {};
        safe->refresh();
    });
}

void BusPanel::paint (juce::Graphics& g)
{
    g.setColour (theme::textMuted);
    g.setFont (theme::font (10.5f));
    g.drawText ("Global effects after all voices. Route a lane to a bus with its OUT tag. + adds an effect, drag to reorder or move between buses.",
                hintArea, juce::Justification::centredLeft);

    // Signal flow: buses 1..3 run into main
    if (! flowArea.isEmpty() && columns[0] != nullptr)
    {
        const float y = (float) flowArea.getCentreY();
        const auto& mainCol = columns[(size_t) params::kMainBus]->getBounds();
        const float mainX = (float) mainCol.getCentreX();
        const float x0 = (float) columns[0]->getBounds().getCentreX();
        g.setColour (theme::textMuted.withAlpha (0.35f));
        g.drawLine (x0, y, mainX, y, 1.2f);
        for (int b = 0; b < params::kNumBuses; ++b)
        {
            const auto cb = columns[(size_t) b]->getBounds();
            const float x = (float) cb.getCentreX();
            g.setColour (busColour (b).withAlpha (0.7f));
            g.drawLine (x, (float) flowArea.getY(), x, y, 1.6f);
            g.fillEllipse (juce::Rectangle<float> (7.0f, 7.0f).withCentre ({ x, y }));
        }
        juce::Path arrow;
        arrow.addTriangle (mainX - 5.0f, (float) flowArea.getY() + 5.0f, mainX + 5.0f, (float) flowArea.getY() + 5.0f,
                           mainX, (float) flowArea.getY() - 1.0f);
        g.setColour (busColour (params::kMainBus).withAlpha (0.7f));
        g.drawLine (mainX, y, mainX, (float) flowArea.getY() + 4.0f, 1.6f);
        g.fillPath (arrow);
        g.setColour (theme::textMuted);
        g.setFont (theme::font (9.5f, true));
        const float midX = ((float) columns[(size_t) params::kNumBuses - 1]->getBounds().getCentreX() + mainX) * 0.5f;
        g.drawText ("INTO MAIN", juce::Rectangle<float> (midX - 40.0f, y - 13.0f, 80.0f, 11.0f), juce::Justification::centred);
    }

    if (selected >= 0 && editor != nullptr)
    {
        const int b = selected / kSel;
        const auto c = fxColour (editor->type);
        const auto f = editorWell.toFloat();
        g.setColour (c.withAlpha (0.07f));
        g.fillRoundedRectangle (f, 10.0f);
        g.setColour (c.withAlpha (0.4f));
        g.drawRoundedRectangle (f, 10.0f, 1.0f);
        g.setColour (busColour (b));
        g.setFont (theme::font (11.5f, true));
        g.drawText (params::busName (b).toUpperCase() + juce::String::fromUTF8 ("  \xc2\xb7  FX ") + juce::String (selected % kSel + 1) + "  "
                        + moderfx::fxInfo (editor->type).name.toUpperCase(),
                    editorTitle, juce::Justification::centredLeft);
    }
}

void BusPanel::resized()
{
    auto b = getLocalBounds();
    hintArea = b.removeFromTop (16).withTrimmedLeft (4);
    b.removeFromTop (6);

    // Room for the longest chain (at least four effects), leaving the editor some space
    int rows = 5;
    for (auto& c : columns)
        rows = juce::jmax (rows, (int) c->chips.size() + 1);
    const int fixed = Column::heightFor (0, 0);
    const int room = juce::jmax (b.getHeight() - 44 - 150, Column::heightFor (5, Column::kChipH + Column::kGap)) - fixed;
    const int rowPitch = juce::jlimit (16 + Column::kGap, Column::kChipH + Column::kGap, room / rows);
    for (auto& c : columns)
        c->pitch = rowPitch;
    const int gridH = juce::jmin (Column::heightFor (rows, rowPitch), b.getHeight());
    gridArea = b.removeFromTop (gridH);
    constexpr int gap = 8;
    const int colW = (gridArea.getWidth() - gap * (params::kNumFxBuses - 1)) / params::kNumFxBuses;
    for (int c = 0; c < params::kNumFxBuses; ++c)
        columns[(size_t) c]->setBounds (gridArea.getX() + c * (colW + gap), gridArea.getY(), colW, gridH);
    b.removeFromTop (4);
    flowArea = b.removeFromTop (28);
    b.removeFromTop (12);

    editorWell = b;
    auto inner = b.reduced (10, 0);
    editorTitle = inner.removeFromTop (26);
    closeButton.setBounds (editorTitle.withLeft (editorTitle.getRight() - 72).withSizeKeepingCentre (72, 20).translated (0, 3));
    inner.removeFromBottom (8);
    editorArea = inner;
    if (editor != nullptr)
        editor->setBounds (editorArea);
}

} // namespace moder
