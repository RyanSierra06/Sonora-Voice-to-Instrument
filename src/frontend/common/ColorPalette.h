#pragma once
#include <juce_graphics/juce_graphics.h>
#include <vector>

namespace SonoraColors {
    // Shared accent color palette used across homescreen and project editor
    inline const std::vector<juce::Colour> accentPalette = {
        juce::Colour(0xff4a9eff),  // Blue
        juce::Colour(0xffff6b6b),  // Coral red (default)
        juce::Colour(0xff51cf66),  // Green
        juce::Colour(0xffffd43b),  // Yellow
        juce::Colour(0xffcc5de8),  // Purple
        juce::Colour(0xfff783ac),  // Pink
        juce::Colour(0xff20c997),  // Teal
        juce::Colour(0xffff922b),  // Orange
    };

    // Default colors
    inline const juce::Colour defaultAccent = accentPalette[1];     // Coral red
    inline const juce::Colour defaultPlayhead = juce::Colour(0xffff4444);  // Red
}
