#pragma once

#include <algorithm>

#include <juce_audio_processors/juce_audio_processors.h>

#include "Theme.h"
#include "moder/AnalogModels.h"
#include "moder/Warp.h"
#include "moder/Wavetable.h"

#include <array>

namespace moder
{

namespace ui
{
    /** One accent per generator slot (aptum's palette). */
    inline juce::Colour slotAccent (int slot)
    {
        const juce::Colour colours[] = { theme::saw, theme::pulse, theme::sine, theme::tri,
                                         theme::sub1, theme::unison, theme::pitch, theme::drift };
        return colours[((slot % 8) + 8) % 8];   // (a slot index or a slot key)
    }

    /** Sample of a wavetable (full-band level) at a morph index 0..1 and phase 0..1. */
    inline float sampleTable (const Wavetable& table, float index, double phase)
    {
        if (table.frames.empty())
            return 0.0f;
        const float pos = juce::jlimit (0.0f, 1.0f, index) * (float) (table.numFrames() - 1);
        const int a = (int) pos;
        const int b = juce::jmin (a + 1, table.numFrames() - 1);
        const float frac = pos - (float) a;
        const float va = table.frames[(size_t) a].level (0).read (phase);
        if (frac <= 0.0f)
            return va;
        return va + (table.frames[(size_t) b].level (0).read (phase) - va) * frac;
    }

    /** A slot's output at its own phase p (0..1): the table (or the analog model's band at `hz`),
        and for a pulse saw(p) - saw(p + width). */
    inline float sampleSlot (const Wavetable& table, float index, double phase, float pulseWidth,
                             const AnalogTable* analog = nullptr, double hz = kModelRefHz,
                             const WarpStack* warp = nullptr)
    {
        auto read = [&] (double p)
        {
            return analog != nullptr ? analog->readFullBand (hz, p) : sampleTable (table, index, p);
        };
        // (the display shows the phase and amplitude stages; stages that need a voice's state, noise or
        // another slot are drawn as if they were off)
        auto at = [&] (double p)
        {
            return warp != nullptr ? evalWarped (*warp, p, p, read) : read (p);
        };
        float v = at (phase);
        if (pulseWidth > 0.0f)
        {
            double p2 = phase + (double) pulseWidth;
            v -= at (p2 - std::floor (p2));
        }
        return v;
    }

    /** Icon for a basic shape (aptum's WaveCard icons; the Square entry is the pulse). Stroke colour is the current one. */
    inline void drawShapeIcon (juce::Graphics& g, Waveform shape, juce::Rectangle<float> r, float thickness = 2.0f)
    {
        juce::Path p;
        const float l = r.getX(), t = r.getY(), w = r.getWidth(), h = r.getHeight();
        const float mid = r.getCentreY();

        switch (shape)
        {
            case Waveform::Saw:
                p.startNewSubPath (l, r.getBottom());
                p.lineTo (l + w * 0.5f, t);
                p.lineTo (l + w * 0.5f, r.getBottom());
                p.lineTo (r.getRight(), t);
                break;
            case Waveform::Square:   // pulse: narrow high part
                p.startNewSubPath (l, r.getBottom());
                p.lineTo (l, t);
                p.lineTo (l + w * 0.15f, t);
                p.lineTo (l + w * 0.15f, r.getBottom());
                p.lineTo (l + w * 0.5f, r.getBottom());
                p.lineTo (l + w * 0.5f, t);
                p.lineTo (l + w * 0.65f, t);
                p.lineTo (l + w * 0.65f, r.getBottom());
                p.lineTo (r.getRight(), r.getBottom());
                break;
            case Waveform::Sine:
                for (int i = 0; i <= 32; ++i)
                {
                    const float x = l + w * (float) i / 32.0f;
                    const float y = mid - std::sin (juce::MathConstants<float>::twoPi * (float) i / 32.0f) * h * 0.5f;
                    i == 0 ? p.startNewSubPath (x, y) : p.lineTo (x, y);
                }
                break;
            case Waveform::Triangle:
                p.startNewSubPath (l, mid);
                p.lineTo (l + w * 0.25f, t);
                p.lineTo (l + w * 0.75f, r.getBottom());
                p.lineTo (r.getRight(), mid);
                break;
            case Waveform::Count:
            default: break;
        }
        g.strokePath (p, { thickness, juce::PathStrokeType::curved, juce::PathStrokeType::rounded });
    }

    /** Icon for a loaded single cycle: a wobbly wave. */
    inline void drawWaveformIcon (juce::Graphics& g, juce::Rectangle<float> r, float thickness = 2.0f)
    {
        juce::Path p;
        for (int i = 0; i <= 32; ++i)
        {
            const float x = (float) i / 32.0f;
            const float v = std::sin (juce::MathConstants<float>::twoPi * x) * 0.7f
                          + std::sin (juce::MathConstants<float>::twoPi * 3.0f * x) * 0.3f;
            const juce::Point<float> pt (r.getX() + r.getWidth() * x, r.getCentreY() - v * r.getHeight() * 0.5f);
            i == 0 ? p.startNewSubPath (pt) : p.lineTo (pt);
        }
        g.strokePath (p, { thickness, juce::PathStrokeType::curved, juce::PathStrokeType::rounded });
    }

    /** Icon for a wavetable: three stacked, offset waves. */
    inline void drawWavetableIcon (juce::Graphics& g, juce::Rectangle<float> r, juce::Colour colour)
    {
        for (int k = 2; k >= 0; --k)
        {
            auto rr = r.reduced (3.0f, 2.0f).translated ((float) k * 2.0f - 2.0f, (float) -k * 2.5f + 2.5f);
            g.setColour (colour.withAlpha (k == 0 ? 1.0f : 0.45f - 0.12f * (float) k));
            juce::Path p;
            for (int i = 0; i <= 24; ++i)
            {
                const float x = (float) i / 24.0f;
                const float v = std::sin (juce::MathConstants<float>::twoPi * x) * (1.0f - 0.25f * (float) k)
                              + std::sin (juce::MathConstants<float>::twoPi * 2.0f * x) * 0.2f * (float) k;
                const juce::Point<float> pt (rr.getX() + rr.getWidth() * x, rr.getCentreY() - v * rr.getHeight() * 0.45f);
                i == 0 ? p.startNewSubPath (pt) : p.lineTo (pt);
            }
            g.strokePath (p, { k == 0 ? 1.8f : 1.3f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded });
        }
    }
}

/** Compact pill combo box bound to a choice parameter (aptum's ModelSelector). */
class Selector final : public juce::ComboBox
{
public:
    Selector (juce::AudioProcessorValueTreeState& state, const juce::String& paramID, juce::Colour accent,
              const juce::String& tooltip = {})
    {
        if (auto* choice = dynamic_cast<juce::AudioParameterChoice*> (state.getParameter (paramID)))
        {
            choices = choice->choices;
            addItemList (choices, 1);
        }
        setColour (juce::ComboBox::focusedOutlineColourId, accent);
        setTooltip (tooltip);
        attachment = std::make_unique<juce::AudioProcessorValueTreeState::ComboBoxAttachment> (state, paramID, *this);
        param = state.getParameter (paramID);
    }

    /** Unbound (the owner binds it, see InsertBinding.h): item id = choice index + 1. */
    Selector (const juce::StringArray& items, juce::Colour accent, const juce::String& tooltip = {})
    {
        choices = items;
        addItemList (choices, 1);
        setColour (juce::ComboBox::focusedOutlineColourId, accent);
        setTooltip (tooltip);
    }

    ~Selector() override { idAttachment.reset(); }

    std::shared_ptr<void> binding;

    /** Replaces the list with one submenu per group of choice indices (aptum's ModelSelector::setGroups).
        Groups need not be contiguous, so the stock attachment (which maps by flattened position) is swapped
        for one that maps by item id = choice index + 1. */
    void setGroups (const std::vector<std::pair<juce::String, std::vector<int>>>& groups)
    {
        attachment.reset();
        clear (juce::dontSendNotification);
        auto* root = getRootMenu();
        for (const auto& g : groups)
        {
            juce::PopupMenu sub;
            for (int idx : g.second)
                sub.addItem (idx + 1, choices[idx]);
            root->addSubMenu (g.first, std::move (sub));
        }
        bindById();
    }

    /** Flat list in a custom display order (choice indices); ids stay index + 1. */
    void setOrder (const std::vector<int>& order)
    {
        attachment.reset();
        clear (juce::dontSendNotification);
        for (int idx : order)
            addItem (choices[idx], idx + 1);
        bindById();
    }

    void bindById()
    {
        if (param == nullptr)
            return;
        idAttachment = std::make_unique<juce::ParameterAttachment> (*param, [this] (float v)
        {
            setSelectedId (juce::roundToInt (v) + 1, juce::dontSendNotification);
        });
        onChange = [this]
        {
            if (idAttachment != nullptr && getSelectedId() > 0)
                idAttachment->setValueAsCompleteGesture ((float) (getSelectedId() - 1));
        };
        idAttachment->sendInitialUpdate();
    }

    /** Groups the choices into submenus: each pair is (index of the first choice in the group, title);
        choices before the first group stay at the top level. Item ids stay index + 1, so the parameter
        attachment is unaffected. */
    void setHeadings (const std::vector<std::pair<int, juce::String>>& headings)
    {
        const int selectedId = getSelectedId();
        clear (juce::dontSendNotification);
        auto* root = getRootMenu();
        for (int i = 0; i < choices.size();)
        {
            const auto group = std::find_if (headings.begin(), headings.end(), [i] (const auto& h) { return h.first == i; });
            if (group == headings.end())
            {
                root->addItem (i + 1, choices[i]);
                ++i;
                continue;
            }
            juce::PopupMenu sub;
            sub.addItem (i + 1, choices[i]);
            for (++i; i < choices.size() && std::none_of (headings.begin(), headings.end(), [i] (const auto& h) { return h.first == i; }); ++i)
                sub.addItem (i + 1, choices[i]);
            root->addSubMenu (group->second, std::move (sub));
        }
        setSelectedId (selectedId, juce::dontSendNotification);
    }

private:
    juce::StringArray choices;
    juce::RangedAudioParameter* param = nullptr;
    std::unique_ptr<juce::ParameterAttachment> idAttachment;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ComboBoxAttachment> attachment;
};

/** Four icon tiles (sine / saw / pulse / triangle) bound to a basic-shape choice parameter. */
class ShapePicker final : public juce::Component
{
public:
    ShapePicker (juce::AudioProcessorValueTreeState& state, const juce::String& paramID, juce::Colour c)
        : accent (c)
    {
        if (auto* p = state.getParameter (paramID))
        {
            attachment = std::make_unique<juce::ParameterAttachment> (*p, [this] (float v)
            {
                selected = juce::roundToInt (v);
                repaint();
            });
            attachment->sendInitialUpdate();
        }
        setMouseCursor (juce::MouseCursor::PointingHandCursor);
    }

    void paint (juce::Graphics& g) override
    {
        static const char* const names[] = { "SINE", "SAW", "PULSE", "TRI" };
        for (int i = 0; i < numShapes; ++i)
        {
            auto tile = tileBounds (i);
            const bool on = i == selected, hover = i == hovered;

            juce::Path p;
            p.addRoundedRectangle (tile, 10.0f);
            if (on)
                juce::DropShadow (accent.withAlpha (0.35f), 6, { 0, 2 }).drawForPath (g, p);
            g.setColour (on ? accent : (hover ? accent.withAlpha (0.08f) : theme::panel));
            g.fillPath (p);
            g.setColour (on ? accent : (hover ? accent.withAlpha (0.5f) : theme::panelBorder.darker (0.05f)));
            g.strokePath (p, juce::PathStrokeType (1.2f));

            auto inner = tile.reduced (10.0f, 8.0f);
            auto label = inner.removeFromBottom (14.0f);
            g.setColour (on ? juce::Colours::white : theme::textMuted);
            ui::drawShapeIcon (g, (Waveform) i, inner.withSizeKeepingCentre (juce::jmin (34.0f, inner.getWidth()), juce::jmin (16.0f, inner.getHeight())), 2.2f);
            g.setFont (theme::font (10.5f, true));
            g.drawText (names[i], label, juce::Justification::centred);
        }
    }

    void mouseMove (const juce::MouseEvent& e) override { setHovered (tileAt (e.position)); }
    void mouseExit (const juce::MouseEvent&) override { setHovered (-1); }
    void mouseDown (const juce::MouseEvent& e) override
    {
        const int i = tileAt (e.position);
        if (i >= 0 && attachment != nullptr)
            attachment->setValueAsCompleteGesture ((float) i);
    }

private:
    static constexpr int numShapes = (int) Waveform::Count;

    juce::Rectangle<float> tileBounds (int i) const
    {
        auto b = getLocalBounds().toFloat();
        constexpr float gap = 8.0f;
        const float w = (b.getWidth() - gap * (numShapes - 1)) / (float) numShapes;
        return { b.getX() + (float) i * (w + gap), b.getY(), w, b.getHeight() };
    }

    int tileAt (juce::Point<float> p) const
    {
        for (int i = 0; i < numShapes; ++i)
            if (tileBounds (i).contains (p))
                return i;
        return -1;
    }

    void setHovered (int i)
    {
        if (i != hovered) { hovered = i; repaint(); }
    }

    juce::Colour accent;
    int selected = 0, hovered = -1;
    std::unique_ptr<juce::ParameterAttachment> attachment;
};

/** Pill button showing the chosen source with a chevron (opens the preset browser).
    With onStep set, ‹ › arrows before the chevron step to the previous / next source (-1 / +1). */
class SourcePill final : public juce::Component, public juce::SettableTooltipClient
{
public:
    explicit SourcePill (juce::Colour c) : accent (c) { setMouseCursor (juce::MouseCursor::PointingHandCursor); }

    std::function<void()> onClick;
    std::function<void (int)> onStep;

    void setText (const juce::String& main, const juce::String& placeholderIfEmpty)
    {
        const auto t = main.isEmpty() ? placeholderIfEmpty : main;
        const bool empty = main.isEmpty();
        if (t != text || empty != isPlaceholder) { text = t; isPlaceholder = empty; repaint(); }
    }

    void paint (juce::Graphics& g) override
    {
        auto r = getLocalBounds().toFloat().reduced (1.0f);
        const float radius = r.getHeight() * 0.5f;
        const bool over = isMouseOver (true);

        g.setColour (over ? accent.withAlpha (0.08f) : theme::panel);
        g.fillRoundedRectangle (r, radius);
        g.setColour (over ? accent.withAlpha (0.7f) : theme::panelBorder.darker (0.05f));
        g.drawRoundedRectangle (r, radius, 1.2f);

        // Folder glyph
        auto glyph = r.removeFromLeft (r.getHeight() + 4.0f).withSizeKeepingCentre (14.0f, 11.0f);
        juce::Path folder;
        folder.startNewSubPath (glyph.getX(), glyph.getBottom());
        folder.lineTo (glyph.getX(), glyph.getY());
        folder.lineTo (glyph.getX() + 5.0f, glyph.getY());
        folder.lineTo (glyph.getX() + 6.5f, glyph.getY() + 2.0f);
        folder.lineTo (glyph.getRight(), glyph.getY() + 2.0f);
        folder.lineTo (glyph.getRight(), glyph.getBottom());
        folder.closeSubPath();
        g.setColour (accent);
        g.strokePath (folder, { 1.4f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded });

        // Chevron
        auto chev = r.removeFromRight (24.0f);
        const float cx = chev.getCentreX(), cy = chev.getCentreY();
        juce::Path chevron;
        chevron.startNewSubPath (cx - 3.5f, cy - 1.5f);
        chevron.lineTo (cx, cy + 2.0f);
        chevron.lineTo (cx + 3.5f, cy - 1.5f);
        g.strokePath (chevron, { 1.6f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded });

        if (onStep)
        {
            for (int dir : { -1, 1 })
            {
                const auto a = stepArea (dir);
                if (hoveredStep == dir)
                {
                    g.setColour (accent.withAlpha (0.15f));
                    g.fillRoundedRectangle (a.reduced (1.0f, 4.0f), 4.0f);
                }
                const float ax = a.getCentreX(), ay = a.getCentreY();
                juce::Path arrow;
                arrow.startNewSubPath (ax + 1.5f * (float) -dir, ay - 3.5f);
                arrow.lineTo (ax - 2.0f * (float) -dir, ay);
                arrow.lineTo (ax + 1.5f * (float) -dir, ay + 3.5f);
                g.setColour (accent);
                g.strokePath (arrow, { 1.6f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded });
            }
            r.removeFromRight (2.0f * kStepWidth);
        }

        g.setColour (isPlaceholder ? theme::textMuted : theme::textStrong);
        g.setFont (theme::font (12.0f, true));
        g.drawFittedText (text, r.toNearestInt(), juce::Justification::centredLeft, 1, 0.8f);
    }

    void mouseEnter (const juce::MouseEvent&) override { repaint(); }
    void mouseExit (const juce::MouseEvent&) override { hoveredStep = 0; repaint(); }
    void mouseMove (const juce::MouseEvent& e) override
    {
        const int h = stepAt (e.position);
        if (h != hoveredStep) { hoveredStep = h; repaint(); }
    }
    void mouseUp (const juce::MouseEvent& e) override
    {
        if (! getLocalBounds().contains (e.getPosition()))
            return;
        if (const int dir = stepAt (e.position); dir != 0)
            onStep (dir);
        else if (onClick)
            onClick();
    }

private:
    static constexpr float kStepWidth = 20.0f;

    /** The ‹ (dir -1) and › (dir +1) hit areas, left of the chevron. */
    juce::Rectangle<float> stepArea (int dir) const
    {
        auto r = getLocalBounds().toFloat().reduced (1.0f);
        r.removeFromRight (24.0f);   // chevron
        auto next = r.removeFromRight (kStepWidth);
        return dir > 0 ? next : r.removeFromRight (kStepWidth);
    }
    int stepAt (juce::Point<float> p) const
    {
        if (! onStep)
            return 0;
        return stepArea (-1).contains (p) ? -1 : stepArea (1).contains (p) ? 1 : 0;
    }

    juce::Colour accent;
    juce::String text;
    bool isPlaceholder = true;
    int hoveredStep = 0;
};

} // namespace moder
