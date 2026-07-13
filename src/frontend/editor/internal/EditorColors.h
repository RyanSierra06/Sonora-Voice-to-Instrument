#pragma once

#include <juce_graphics/juce_graphics.h>

// Professional DAW Color Palette (balanced between home page and original DAW style)
namespace DAWColors {
    const juce::Colour background = juce::Colour(0xff1a1a1a);     // Balanced grey (between #141414 and #1e1e1e)
    const juce::Colour panel = juce::Colour(0xff242424);          // Balanced panel (between #1a1a1a and #2d2d2d)
    const juce::Colour trackBg = juce::Colour(0xff202020);        // Balanced track bg (between #1a1a1a and #252525)
    const juce::Colour trackBgSelected = juce::Colour(0xff2d2d2d); // Balanced selected track (between #252525 and #3a3a3a)
    const juce::Colour border = juce::Colour(0xff353535);         // Balanced borders (between #2a2a2a and #404040)
    const juce::Colour buttonBorder = juce::Colour(0xff3a3a3a);   // Button borders (matches home)
    const juce::Colour text = juce::Colour(0xffe8e8e8);           // Primary text
    const juce::Colour textDim = juce::Colour(0xff888888);        // Balanced dimmed text (between #707070 and #999999)
    const juce::Colour accent = juce::Colour(0xff4a9eff);         // Blue accent
    const juce::Colour recordRed = juce::Colour(0xffef4444);      // Recording red
    const juce::Colour playGreen = juce::Colour(0xff22c55e);      // Play green
    const juce::Colour button = juce::Colour(0xff2d2d2d);         // Balanced button (between #252525 and #353535)
    const juce::Colour buttonHover = juce::Colour(0xff383838);    // Balanced hover (between #303030 and #404040)
    const juce::Colour buttonActive = juce::Colour(0xff424242);   // Balanced active (between #383838 and #4a4a4a)
    const juce::Colour warning = juce::Colour(0xfffbbf24);        // Warning yellow
    const juce::Colour waveform = juce::Colour(0xff5a9eff);       // Waveform color
}
