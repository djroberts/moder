#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

/** Colour tokens. Two palettes (light = bright, white-based; dark = deep blue-slate "studio at night" (from aptum)).
    They are plain globals so painting code stays `theme::panel`; `setDark()` swaps them and the editor
    rebuilds its view so colours cached via setColour() pick up the change. GUI thread only. */
namespace moder::theme
{
    // Surfaces
    inline juce::Colour background   { 0xfff4f6fb };
    inline juce::Colour backgroundTop{ 0xffffffff };   // top of the window gradient
    inline juce::Colour panel        { 0xffffffff };
    inline juce::Colour panelBorder  { 0xffe6e9f2 };
    inline juce::Colour track        { 0xffe8ebf3 };
    inline juce::Colour grid         { 0xffeef1f7 };
    inline juce::Colour well         { 0xfff2f4f8 };   // recessed areas (meters)
    inline juce::Colour knobTop      { 0xffffffff };   // knob body gradient, handle / plug fills
    inline juce::Colour knobBottom   { 0xfff1f3f9 };
    inline juce::Colour shadow       { 0xff3a4270 };   // drop-shadow tint (alpha applied at use)
    inline juce::Colour keyWhite     { 0xffffffff };
    inline juce::Colour tooltipBg    { 0xff23263a };
    inline juce::Colour tooltipEdge  { 0xff3a3f5c };

    // Text
    inline juce::Colour textStrong   { 0xff23263a };
    inline juce::Colour text         { 0xff3d4259 };
    inline juce::Colour textMuted    { 0xff585e78 };   // ~6.4:1 on white: still readable when the UI is scaled down

    // Switched-off sections: faded, but labels must stay readable
    inline float disabledAlpha = 0.6f;

    // Accents - one per waveform / section
    inline juce::Colour saw          { 0xffff4f6d };   // coral red
    inline juce::Colour pulse        { 0xffffa41b };   // amber
    inline juce::Colour sine         { 0xff00c2a8 };   // teal
    inline juce::Colour tri          { 0xff7b5cff };   // violet
    inline juce::Colour sub1         { 0xff22c55e };   // green
    inline juce::Colour sub2         { 0xff0fae8f };   // deep green-teal
    inline juce::Colour unison       { 0xffff5cc8 };   // pink
    inline juce::Colour drift        { 0xffff7a2f };   // warm orange
    inline juce::Colour pitch        { 0xff2f9bff };   // sky blue
    inline juce::Colour env          { 0xff2f9bff };
    inline juce::Colour master       { 0xff23263a };
    inline juce::Colour filter1      { 0xff7b5cff };   // violet
    inline juce::Colour filter2      { 0xffff5cc8 };   // pink
    inline juce::Colour filter3      { 0xff00c2a8 };   // teal
    inline juce::Colour lfo          { 0xff65a30d };   // lime
    inline juce::Colour noise        { 0xff64748b };   // slate
    inline juce::Colour arp          { 0xfff97316 };   // orange
    inline juce::Colour macro        { 0xffe11d74 };   // magenta

    inline bool isDark = false;

    /** Swap every token to the light or dark palette. */
    inline void setDark (bool dark)
    {
        isDark = dark;
        using C = juce::Colour;
        auto pick = [dark] (juce::uint32 light, juce::uint32 night) { return C (dark ? night : light); };

        // Dark: layered blue-slate (never pure black), cards lift off the background by lightness,
        // borders are subtle, text is off-white so it doesn't glare.
        background    = pick (0xfff4f6fb, 0xff0f111a);
        backgroundTop = pick (0xffffffff, 0xff1a1d2b);
        panel         = pick (0xffffffff, 0xff1b1f2c);
        panelBorder   = pick (0xffe6e9f2, 0xff2c3142);
        track         = pick (0xffe8ebf3, 0xff2e3446);
        grid          = pick (0xffeef1f7, 0xff242938);
        well          = pick (0xfff2f4f8, 0xff121520);
        knobTop       = pick (0xffffffff, 0xff3a4054);
        knobBottom    = pick (0xfff1f3f9, 0xff262b3a);
        shadow        = pick (0xff3a4270, 0xff000000);
        keyWhite      = pick (0xffffffff, 0xffdde1ec);
        tooltipBg     = pick (0xff23263a, 0xff2d3346);
        tooltipEdge   = pick (0xff3a3f5c, 0xff454c64);

        textStrong    = pick (0xff23263a, 0xffeef0f8);
        text          = pick (0xff3d4259, 0xffd2d7e6);
        textMuted     = pick (0xff585e78, 0xffa6adc4);   // ~7:1 on the dark panel
        disabledAlpha = dark ? 0.5f : 0.6f;

        // Accents: same hues; on dark the deep ones are lifted so they glow rather than sink.
        saw     = pick (0xffff4f6d, 0xffff5c78);
        pulse   = pick (0xffffa41b, 0xffffb03a);
        sine    = pick (0xff00c2a8, 0xff19d4bb);
        tri     = pick (0xff7b5cff, 0xff8f75ff);
        sub1    = pick (0xff22c55e, 0xff34d672);
        sub2    = pick (0xff0fae8f, 0xff22c9a6);
        unison  = pick (0xffff5cc8, 0xffff6fd0);
        drift   = pick (0xffff7a2f, 0xffff8a45);
        pitch   = pick (0xff2f9bff, 0xff4aa8ff);
        env     = pitch;
        master  = textStrong;
        filter1 = tri;
        filter2 = unison;
        filter3 = sine;
        lfo     = pick (0xff65a30d, 0xff8fd11e);
        noise   = pick (0xff64748b, 0xff94a3b8);
        arp     = pick (0xfff97316, 0xffff8a3d);
        macro   = pick (0xffe11d74, 0xfff43f8e);
    }

    inline juce::Font font (float height, bool bold = false)
    {
        auto opts = juce::FontOptions (juce::jmax (11.0f, height));   // floor: smaller is unreadable on laptops
        return juce::Font (bold ? opts.withStyle ("Bold") : opts);
    }
}
