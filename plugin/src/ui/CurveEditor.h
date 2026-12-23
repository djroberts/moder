#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include "moder/Shaper.h"

#include <functional>
#include <vector>

namespace moder
{

/** Waveshaper transfer curve (aptum's CurveEditor): input level (x) against output level (y), in dB from
    the floor to 0. Drag points; click empty space to add one; double-click or right-click a point to remove
    it (right-click elsewhere resets). The end points move vertically only. */
class CurveEditor final : public juce::Component
{
public:
    std::function<std::vector<CurvePoint>()> getPoints;
    std::function<void (std::vector<CurvePoint>)> setPoints;
    std::function<float()> getFloorDb, getSmooth;
    juce::Colour colour { 0xff7b5cff };

    void paint (juce::Graphics&) override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;
    void mouseDoubleClick (const juce::MouseEvent&) override;

private:
    juce::Rectangle<float> plot() const;
    juce::Point<float> toScreen (CurvePoint) const;
    CurvePoint fromScreen (juce::Point<float>) const;
    int hit (juce::Point<float>, const std::vector<CurvePoint>&) const;
    void removePoint (int index);
    int dragging = -1;
};

} // namespace moder
