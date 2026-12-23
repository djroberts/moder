#pragma once

#include "../PluginProcessor.h"
#include "../Parameters.h"

#include <juce_gui_basics/juce_gui_basics.h>

namespace moder
{

/** Binds a slider or a combo box to one setting of an insert (the processor's insert store, not a host
    parameter): range, default and value text come from the field's template; the control follows the
    store (automation, presets) and writes it back, wrapping host gestures when the setting is automated. */
class InsertBinding final : private juce::Timer
{
public:
    InsertBinding (ModerProcessor& p, int pa, int sl, int fi, juce::Slider& s)
        : processor (p), path (pa), slot (sl), field (fi), slider (&s)
    {
        auto& t = p.insertField (fi);
        auto range = t.getNormalisableRange();
        s.setNormalisableRange ({ (double) range.start, (double) range.end,
                                  [range] (double, double, double v) mutable { return (double) range.convertFrom0to1 ((float) v); },
                                  [range] (double, double, double v) mutable { return (double) range.convertTo0to1 ((float) v); },
                                  [range] (double, double, double v) mutable { return (double) range.snapToLegalValue ((float) v); } });
        s.textFromValueFunction = [&t] (double v) { return t.getText (t.convertTo0to1 ((float) v), 0); };
        s.valueFromTextFunction = [&t] (const juce::String& text) { return (double) t.convertFrom0to1 (t.getValueForText (text)); };
        s.setDoubleClickReturnValue (true, t.convertFrom0to1 (t.getDefaultValue()));
        s.setValue (p.insertValue (pa, sl, fi), juce::dontSendNotification);
        s.updateText();
        s.onValueChange = [this] { if (! updating) processor.setInsertValue (this->path, this->slot, this->field, (float) slider->getValue()); };
        s.onDragStart = [this] { processor.insertGesture (this->path, this->slot, this->field, true); };
        s.onDragEnd = [this] { processor.insertGesture (this->path, this->slot, this->field, false); };
        startTimerHz (20);
    }

    InsertBinding (ModerProcessor& p, int pa, int sl, int fi, juce::ComboBox& c)
        : processor (p), path (pa), slot (sl), field (fi), combo (&c)
    {
        c.setSelectedId (juce::roundToInt (p.insertValue (pa, sl, fi)) + 1, juce::dontSendNotification);
        c.onChange = [this]
        {
            if (! updating && combo->getSelectedId() > 0)
                processor.setInsertValue (this->path, this->slot, this->field, (float) (combo->getSelectedId() - 1));
        };
        startTimerHz (10);
    }

    ~InsertBinding() override { stopTimer(); }

private:
    void timerCallback() override
    {
        const float v = processor.insertValue (path, slot, field);
        const juce::ScopedValueSetter<bool> guard (updating, true);
        if (slider != nullptr && slider->getThumbBeingDragged() < 0 && ! juce::approximatelyEqual ((float) slider->getValue(), v))
            slider->setValue (v, juce::dontSendNotification);
        if (combo != nullptr && combo->getSelectedId() != juce::roundToInt (v) + 1)
            combo->setSelectedId (juce::roundToInt (v) + 1, juce::dontSendNotification);
    }

    ModerProcessor& processor;
    const int path, slot, field;
    juce::Slider* slider = nullptr;
    juce::ComboBox* combo = nullptr;
    bool updating = false;
};

} // namespace moder
