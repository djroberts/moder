#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

#include <array>
#include <functional>

namespace moder
{

/** aptum's envelope display, extended with a Hold stage: draws one envelope's curved AHDSR shape
    from the current parameter values, with draggable nodes (times / sustain) and curve handles,
    plus a dot for each of the last few notes at its current position on the envelope. */
class EnvelopeDisplay final : public juce::Component, private juce::Timer
{
public:
    static constexpr int maxVoices = 16;
    static constexpr int maxDrawnVoices = 3;   // dots for the last 3 notes; more just becomes a mess

    /** Fills pos (-1 = not drawn; 0..1 A, 1..2 H, 2..3 D, 3 S, 4..5 R) for the voices to draw. */
    using VoiceSource = std::function<void (std::array<float, maxVoices>& pos)>;

    EnvelopeDisplay (juce::AudioProcessorValueTreeState& state, int envIndex, juce::Colour accent, VoiceSource voices);
    ~EnvelopeDisplay() override { stopTimer(); }

    void paint (juce::Graphics&) override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;
    void mouseMove (const juce::MouseEvent&) override;

private:
    void timerCallback() override;

    static constexpr int numHandles = 8;   // 0 A, 1 H, 2 D, 3 S, 4 R, 5-7 curve A / D / R

    struct Geo { float x0, xA, xH, xD, xS, xR, top, bottom, k, s, ca, cd, cr; };
    Geo geometry() const;
    juce::Point<float> handlePos (int handle, const Geo&) const;
    int handleAt (juce::Point<float>) const;
    void setParam (const char* key, float value);
    float getParam (const char* key) const;

    juce::AudioProcessorValueTreeState& state;
    int envIndex;
    int dragHandle = -1, hoverHandle = -1;
    float dragK = 1.0f;
    juce::Colour accent;
    VoiceSource voiceSource;
    std::array<float, 8> last { -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f };
    std::array<float, maxVoices> voicePos {};   // last few notes only (-1 = not drawn)
};

} // namespace moder
