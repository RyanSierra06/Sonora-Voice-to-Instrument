#pragma once

#include <juce_graphics/juce_graphics.h>

namespace DAWColors {
    // === PRIMARY BACKGROUNDS ===
    // Deep, cinematic dark palette inspired by DaVinci Resolve
    inline const juce::Colour backgroundDeep   = juce::Colour(0xff0d0d0d);  // Deepest black
    inline const juce::Colour background       = juce::Colour(0xff141414);  // Main background
    inline const juce::Colour backgroundLight  = juce::Colour(0xff1a1a1a);  // Elevated surfaces
    inline const juce::Colour surface          = juce::Colour(0xff1e1e1e);  // Cards, panels
    inline const juce::Colour surfaceLight     = juce::Colour(0xff252525);  // Hover states

    // === SIDEBAR (FL Studio browser-style) ===
    inline const juce::Colour sidebar          = juce::Colour(0xff111111);  // Sidebar bg
    inline const juce::Colour sidebarHover     = juce::Colour(0xff1a1a1a);  // Item hover
    inline const juce::Colour sidebarActive    = juce::Colour(0xff222222);  // Active item
    inline const juce::Colour sidebarDivider   = juce::Colour(0xff2a2a2a);  // Section dividers

    // === CARDS ===
    inline const juce::Colour cardBg           = juce::Colour(0xff1a1a1a);  // Card background
    inline const juce::Colour cardHover        = juce::Colour(0xff222222);  // Card hover
    inline const juce::Colour cardSelected     = juce::Colour(0xff1e2a3a);  // Blue-tinted selection
    inline const juce::Colour cardBorder       = juce::Colour(0xff2a2a2a);  // Subtle border

    // === PANEL & HEADER ===
    inline const juce::Colour panel            = juce::Colour(0xff1a1a1a);  // Header/panel bg
    inline const juce::Colour panelBorder      = juce::Colour(0xff2a2a2a);  // Panel borders

    // === BUTTONS ===
    inline const juce::Colour button           = juce::Colour(0xff252525);  // Button bg
    inline const juce::Colour buttonHover      = juce::Colour(0xff303030);  // Button hover
    inline const juce::Colour buttonActive     = juce::Colour(0xff383838);  // Button pressed
    inline const juce::Colour buttonBorder     = juce::Colour(0xff3a3a3a);  // Button border

    // === TEXT ===
    inline const juce::Colour text             = juce::Colour(0xffe8e8e8);  // Primary text
    inline const juce::Colour textSecondary    = juce::Colour(0xffb0b0b0);  // Secondary text
    inline const juce::Colour textDim          = juce::Colour(0xff707070);  // Dimmed/disabled
    inline const juce::Colour textMuted        = juce::Colour(0xff505050);  // Very muted

    // === ACCENTS ===
    inline const juce::Colour accent           = juce::Colour(0xff4a9eff);  // Primary blue
    inline const juce::Colour accentHover      = juce::Colour(0xff5aabff);  // Accent hover
    inline const juce::Colour accentDim        = juce::Colour(0xff3a7acc);  // Dimmed accent
    inline const juce::Colour accentSubtle     = juce::Colour(0xff1a3a5c);  // Very subtle accent tint

    // Secondary accents
    inline const juce::Colour success          = juce::Colour(0xff22c55e);  // Green for positive
    inline const juce::Colour warning          = juce::Colour(0xfffbbf24);  // Yellow for warnings
    inline const juce::Colour error            = juce::Colour(0xffef4444);  // Red for errors/record

    // === WAVEFORM ===
    inline const juce::Colour waveform         = juce::Colour(0xff5a9eff);  // Waveform color
    inline const juce::Colour waveformDim      = juce::Colour(0xff3a6acc);  // Dimmed waveform

    // === LEGACY COMPATIBILITY (matches old DAWColors namespace) ===
    inline const juce::Colour trackBg          = juce::Colour(0xff1a1a1a);
    inline const juce::Colour border           = juce::Colour(0xff2a2a2a);

    // === GRADIENTS ===
    inline const juce::Colour gradientStart    = juce::Colour(0xff1a2332);  // Subtle blue tint
    inline const juce::Colour gradientEnd      = juce::Colour(0xff141414);  // Fades to bg

    // === HERO SECTION ===
    inline const juce::Colour heroBg           = juce::Colour(0xff161a20);  // Hero background
    inline const juce::Colour heroCard         = juce::Colour(0xff1c2128);  // Hero card bg
    inline const juce::Colour heroCardHover    = juce::Colour(0xff242a32);  // Hero card hover
}
