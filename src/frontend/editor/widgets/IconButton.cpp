#include "editor/core/MainComponent.h"
#include "app/ViewManager.h"
#include "project/ProjectManager.h"
#include "common/ColorPalette.h"
#include "common/TitleLogo.h"
#include "editor/effects/FLStudioEffectsDialog.h"
#include "fx/effects/ReverbEffect.h"
#include "fx/effects/DelayEffect.h"
#include "fx/effects/PitchShiftEffect.h"
#include "fx/effects/CompressorEffect.h"
#include "fx/effects/EqualizerEffect.h"
#include "fx/effects/ChorusEffect.h"
#include "fx/effects/DistortionEffect.h"
#include "fx/effects/FilterEffect.h"
#include "fx/effects/LimiterEffect.h"
#include "fx/effects/NoiseGateEffect.h"
#include "fx/CppFxChain.h"
#include <signalsmith-stretch.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include <portaudio.h>
#include <algorithm>
#include <cmath>
#include <iomanip>
#include <sstream>
#include <functional>
#include "editor/internal/EditorColors.h"
#include "editor/internal/AudioMath.h"
#include "editor/internal/FadeGeometry.h"
#include "editor/internal/FxNames.h"
#include "editor/internal/DAWLookAndFeel.h"

// IconButton implementation (for hamburger menu and settings gear)
IconButton::IconButton(const juce::String& name, IconType type)
    : juce::Button(name), iconType(type) {
    setOpaque(false);
}

juce::Font IconButton::getFontAwesomeFont() {
    // Leaked master (see noteLabelFont): a static juce::Font's dtor crashes at process exit.
    // The function returns a transient copy, which is destroyed normally during runtime.
    static juce::Font* fontAwesomePtr = new juce::Font(juce::FontOptions{});
    juce::Font& fontAwesome = *fontAwesomePtr;
    static bool loaded = false;

    if (!loaded) {
        // Try to load Font Awesome font from multiple locations
        juce::File fontFile;

        // First try app bundle Resources folder (macOS)
        #if JUCE_MAC
        fontFile = juce::File::getSpecialLocation(juce::File::currentApplicationFile)
            .getChildFile("Contents/Resources/fonts/fa-solid-900.ttf");
        #endif

        // Fall back to working directory (development)
        if (!fontFile.existsAsFile()) {
            fontFile = juce::File::getCurrentWorkingDirectory()
                .getChildFile("resources/fonts/fa-solid-900.ttf");
        }

        // Try build directory
        if (!fontFile.existsAsFile()) {
            fontFile = juce::File::getCurrentWorkingDirectory()
                .getChildFile("build/resources/fonts/fa-solid-900.ttf");
        }

        if (fontFile.existsAsFile()) {
            juce::MemoryBlock fontData;
            if (fontFile.loadFileAsData(fontData)) {
                auto typeface = juce::Typeface::createSystemTypefaceFor(
                    fontData.getData(),
                    fontData.getSize());
                if (typeface != nullptr) {
                    fontAwesome = juce::Font{juce::FontOptions{typeface}};
                }
            }
        }
        loaded = true;
    }

    return fontAwesome;
}

juce::String IconButton::getIconCharacter(IconType type) {
    // Font Awesome 6 Unicode characters
    switch (type) {
        case Mute:     return juce::String::fromUTF8("\xef\x9a\xa9");  // volume-xmark (f6a9)
        case Solo:     return juce::String::fromUTF8("\xef\x80\xa5");  // headphones (f025)
        case Delete:   return juce::String::fromUTF8("\xef\x8b\xad");  // trash-can (f2ed)
        case Scissors: return juce::String::fromUTF8("\xef\x83\x84");  // scissors (f0c4)
        default:       return "";
    }
}

void IconButton::paintButton(juce::Graphics& g, bool shouldDrawButtonAsHighlighted, bool shouldDrawButtonAsDown) {
    auto bounds = getLocalBounds().toFloat().reduced(1.0f);

    // Check if this is a top bar button (Home, Settings, Shortcuts, Metronome)
    bool isTopBarButton = (iconType == Home || iconType == SettingsGear || iconType == HamburgerMenu || iconType == MetronomeDot);

    if (inCapsule) {
        // The capsule painted behind provides the fill + border. We only paint
        // a soft inset highlight when hovered/pressed.
        if (shouldDrawButtonAsDown || shouldDrawButtonAsHighlighted) {
            const float r = bounds.getHeight() * 0.5f;
            g.setColour(accentColor.withAlpha(shouldDrawButtonAsDown ? 0.18f : 0.10f));
            g.fillRoundedRectangle(bounds.reduced(2.0f, 2.0f), r);
        }
    } else {
        // Draw button background
        juce::Colour bgColour = DAWColors::button;

        // Special background colors for active mute/solo buttons
        if (isActive && iconType == Mute) {
            bgColour = accentColor;  // Use accent color for muted
        } else if (isActive && iconType == Solo) {
            bgColour = accentColor;  // Use accent color for soloed
        } else if (shouldDrawButtonAsDown) {
            bgColour = DAWColors::buttonActive;
        } else if (shouldDrawButtonAsHighlighted) {
            bgColour = isTopBarButton ? accentColor.withAlpha(0.1f).overlaidWith(DAWColors::buttonHover) : DAWColors::buttonHover;
        }

        g.setColour(bgColour);
        g.fillRoundedRectangle(bounds, 4.0f);

        // Draw border - use accent color for top bar buttons
        if (isTopBarButton) {
            g.setColour(accentColor.withAlpha(shouldDrawButtonAsHighlighted ? 0.75f : 0.5f));
        } else {
            g.setColour(DAWColors::border);
        }
        g.drawRoundedRectangle(bounds, 4.0f, 1.0f);
    }
    
    // Draw icon
    if (iconType == MetronomeDot) {
        drawMetronomeDot(g, bounds.reduced(3.0f, 3.0f));
    } else if (iconType == Mute || iconType == Solo || iconType == Delete || iconType == Scissors) {
        g.setColour(DAWColors::text);
        const float iconSize = std::min(bounds.getWidth(), bounds.getHeight()) - 8.0f;
        auto iconBounds = bounds.withSizeKeepingCentre(iconSize, iconSize);
        if (iconType == Mute)        drawMuteIcon(g, iconBounds);
        else if (iconType == Solo)   drawSoloIcon(g, iconBounds);
        else if (iconType == Delete) drawTrashIcon(g, iconBounds);
        else                         drawScissorsIcon(g, iconBounds);
    } else {
        // Use custom drawn icons for other types
        g.setColour(DAWColors::text);
        if (iconType == HamburgerMenu) {
            drawHamburgerMenu(g, bounds.reduced(8.0f, 8.0f));
        } else if (iconType == SettingsGear) {
            drawSettingsGear(g, bounds.reduced(6.0f, 6.0f));
        } else if (iconType == Home) {
            drawHomeIcon(g, bounds.reduced(6.0f, 6.0f));
        }
    }
}

void IconButton::drawHamburgerMenu(juce::Graphics& g, juce::Rectangle<float> bounds) {
    // Draw 3 horizontal lines
    float lineHeight = 2.0f;
    float lineSpacing = 4.0f;
    float centerY = bounds.getCentreY();
    float leftX = bounds.getX();
    float rightX = bounds.getRight();
    
    // Top line
    g.fillRoundedRectangle(leftX, centerY - lineSpacing - lineHeight / 2.0f, 
                          rightX - leftX, lineHeight, lineHeight / 2.0f);
    // Middle line
    g.fillRoundedRectangle(leftX, centerY - lineHeight / 2.0f, 
                          rightX - leftX, lineHeight, lineHeight / 2.0f);
    // Bottom line
    g.fillRoundedRectangle(leftX, centerY + lineSpacing - lineHeight / 2.0f, 
                          rightX - leftX, lineHeight, lineHeight / 2.0f);
}

void IconButton::drawSettingsGear(juce::Graphics& g, juce::Rectangle<float> bounds) {
    float centerX = bounds.getCentreX();
    float centerY = bounds.getCentreY();
    float size = std::min(bounds.getWidth(), bounds.getHeight());

    // Gear dimensions
    float outerRadius = size * 0.48f;
    float innerRadius = size * 0.32f;
    float toothHeight = size * 0.14f;
    float toothWidth = 0.38f; // Proportion of tooth arc
    int numTeeth = 6;

    juce::Path gear;
    float angleStep = juce::MathConstants<float>::twoPi / numTeeth;

    for (int i = 0; i < numTeeth; i++) {
        float baseAngle = i * angleStep - juce::MathConstants<float>::halfPi; // Start from top
        float halfTooth = angleStep * toothWidth * 0.5f;
        float halfGap = angleStep * (1.0f - toothWidth) * 0.5f;

        // Tooth outer left corner
        float a1 = baseAngle - halfTooth;
        float x1 = centerX + outerRadius * std::cos(a1);
        float y1 = centerY + outerRadius * std::sin(a1);

        // Tooth outer right corner
        float a2 = baseAngle + halfTooth;
        float x2 = centerX + outerRadius * std::cos(a2);
        float y2 = centerY + outerRadius * std::sin(a2);

        // Inner right (gap start)
        float a3 = baseAngle + halfTooth + halfGap * 0.3f;
        float x3 = centerX + innerRadius * std::cos(a3);
        float y3 = centerY + innerRadius * std::sin(a3);

        // Inner left of next tooth (gap end)
        float a4 = baseAngle + angleStep - halfTooth - halfGap * 0.3f;
        float x4 = centerX + innerRadius * std::cos(a4);
        float y4 = centerY + innerRadius * std::sin(a4);

        if (i == 0) {
            gear.startNewSubPath(x1, y1);
        }

        // Draw tooth top
        gear.lineTo(x2, y2);
        // Curve down to inner radius
        gear.lineTo(x3, y3);
        // Arc along inner radius
        gear.lineTo(x4, y4);
        // Up to next tooth
        float nextA1 = (i + 1) * angleStep - juce::MathConstants<float>::halfPi - halfTooth;
        float nextX1 = centerX + outerRadius * std::cos(nextA1);
        float nextY1 = centerY + outerRadius * std::sin(nextA1);
        gear.lineTo(nextX1, nextY1);
    }

    gear.closeSubPath();

    // Draw filled gear
    g.fillPath(gear);

    // Draw center hole
    float holeRadius = size * 0.14f;
    g.setColour(DAWColors::button);
    g.fillEllipse(centerX - holeRadius, centerY - holeRadius, holeRadius * 2.0f, holeRadius * 2.0f);
}

void IconButton::drawMetronomeDot(juce::Graphics& g, juce::Rectangle<float> bounds) {
    // Classic stroked-outline metronome: tall tapered trapezoid body, inner
    // base shelf, two small feet, and an angled pendulum arm exiting through
    // the upper-right with a stroked circular bob at the tip. Color follows
    // the accent; active state tilts the arm further and adds a halo.
    const float cx = bounds.getCentreX();
    const float cy = bounds.getCentreY();
    const float h  = bounds.getHeight();
    const float w  = bounds.getWidth();
    const float minSide = std::min(w, h);
    const float stroke  = std::max(1.3f, minSide * 0.055f);

    const juce::Colour mainColor = isActive ? accentColor
                                            : juce::Colours::white.withAlpha(0.75f);

    // Body geometry — steep taper (top ~25% of base width), tall.
    const float baseHalf = minSide * 0.36f;
    const float topHalf  = baseHalf * 0.25f;
    const float bodyTop  = cy - h * 0.32f;
    const float bodyBot  = cy + h * 0.28f;
    const float bodyH    = bodyBot - bodyTop;

    // Halo behind body when active.
    if (isActive) {
        auto halo = juce::Rectangle<float>(baseHalf * 2.8f, bodyH * 1.25f)
                        .withCentre({ cx, cy });
        g.setColour(accentColor.withAlpha(0.16f));
        g.fillRoundedRectangle(halo, baseHalf * 0.55f);
    }

    g.setColour(mainColor);

    // Stroked trapezoid body.
    juce::Path body;
    body.startNewSubPath(cx - baseHalf, bodyBot);
    body.lineTo(cx + baseHalf,          bodyBot);
    body.lineTo(cx + topHalf,           bodyTop);
    body.lineTo(cx - topHalf,           bodyTop);
    body.closeSubPath();
    g.strokePath(body, juce::PathStrokeType(stroke,
                                            juce::PathStrokeType::mitered,
                                            juce::PathStrokeType::butt));

    // Inner base shelf — horizontal stroke whose endpoints lie on the trapezoid edges.
    const float shelfY = bodyTop + bodyH * 0.72f;
    const float t      = (shelfY - bodyTop) / bodyH;                // 0 at top, 1 at bottom
    const float shelfHalf = topHalf + (baseHalf - topHalf) * t;
    g.drawLine(cx - shelfHalf, shelfY, cx + shelfHalf, shelfY, stroke);

    // Two small feet sticking out below the base.
    const float footLen = h * 0.08f;
    const float footX1  = cx - baseHalf * 0.70f;
    const float footX2  = cx + baseHalf * 0.70f;
    g.drawLine(footX1, bodyBot, footX1, bodyBot + footLen, stroke);
    g.drawLine(footX2, bodyBot, footX2, bodyBot + footLen, stroke);

    // Pendulum arm — anchored near the shelf on the centerline, angled to the right.
    const float armAnchorY = shelfY - stroke * 0.5f;
    const float armLen     = bodyH * 0.95f;
    const float tilt       = isActive ? juce::degreesToRadians(38.0f)
                                      : juce::degreesToRadians(24.0f);
    const float armTipX = cx + std::sin(tilt) * armLen;
    const float armTipY = armAnchorY - std::cos(tilt) * armLen;
    g.drawLine(cx, armAnchorY, armTipX, armTipY, stroke);

    // Bob — stroked outline circle at arm tip.
    const float bobR = std::max(2.0f, minSide * (isActive ? 0.10f : 0.09f));
    g.drawEllipse(armTipX - bobR, armTipY - bobR,
                  bobR * 2.0f, bobR * 2.0f, stroke * 0.95f);
}

void IconButton::drawMuteIcon(juce::Graphics& g, juce::Rectangle<float> bounds) {
    const float w = bounds.getWidth();
    const float h = bounds.getHeight();
    const float cy = bounds.getCentreY();

    const float speakerW = w * 0.42f;
    const float speakerX = bounds.getX() + w * 0.05f;
    const float boxW = speakerW * 0.40f;
    const float boxH = h * 0.40f;
    const float coneH = h * 0.78f;

    juce::Path speaker;
    speaker.startNewSubPath(speakerX, cy - boxH * 0.5f);
    speaker.lineTo(speakerX + boxW, cy - boxH * 0.5f);
    speaker.lineTo(speakerX + speakerW, cy - coneH * 0.5f);
    speaker.lineTo(speakerX + speakerW, cy + coneH * 0.5f);
    speaker.lineTo(speakerX + boxW, cy + boxH * 0.5f);
    speaker.lineTo(speakerX, cy + boxH * 0.5f);
    speaker.closeSubPath();
    g.strokePath(speaker, juce::PathStrokeType(1.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));

    const float xSize = w * 0.28f;
    const float xCx = bounds.getRight() - xSize * 0.55f - w * 0.02f;
    const float xCy = cy;
    juce::Path xMark;
    xMark.startNewSubPath(xCx - xSize * 0.5f, xCy - xSize * 0.5f);
    xMark.lineTo(xCx + xSize * 0.5f, xCy + xSize * 0.5f);
    xMark.startNewSubPath(xCx + xSize * 0.5f, xCy - xSize * 0.5f);
    xMark.lineTo(xCx - xSize * 0.5f, xCy + xSize * 0.5f);
    g.strokePath(xMark, juce::PathStrokeType(1.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
}

void IconButton::drawSoloIcon(juce::Graphics& g, juce::Rectangle<float> bounds) {
    const float w = bounds.getWidth();
    const float h = bounds.getHeight();
    const float cx = bounds.getCentreX();
    const float cy = bounds.getCentreY();

    const float bandW = w * 0.78f;
    const float bandH = h * 0.78f;
    const float bandLeft = cx - bandW * 0.5f;
    const float bandRight = cx + bandW * 0.5f;
    const float bandTop = cy - bandH * 0.42f;
    const float bandMidY = cy + h * 0.05f;

    juce::Path band;
    band.startNewSubPath(bandLeft, bandMidY);
    band.cubicTo(bandLeft, bandTop,
                 bandRight, bandTop,
                 bandRight, bandMidY);
    g.strokePath(band, juce::PathStrokeType(1.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));

    const float cupW = w * 0.18f;
    const float cupH = h * 0.38f;
    const float cupY = bandMidY - cupH * 0.18f;
    const float corner = cupW * 0.35f;
    juce::Rectangle<float> leftCup(bandLeft - cupW * 0.5f + 0.5f, cupY, cupW, cupH);
    juce::Rectangle<float> rightCup(bandRight - cupW * 0.5f - 0.5f, cupY, cupW, cupH);
    g.drawRoundedRectangle(leftCup, corner, 1.0f);
    g.drawRoundedRectangle(rightCup, corner, 1.0f);
}

void IconButton::drawTrashIcon(juce::Graphics& g, juce::Rectangle<float> bounds) {
    const float w = bounds.getWidth();
    const float h = bounds.getHeight();
    const float cx = bounds.getCentreX();
    const float topY = bounds.getY();
    const float bottomY = bounds.getBottom();

    const float handleW = w * 0.28f;
    const float handleH = h * 0.08f;
    const float handleY = topY + h * 0.04f;
    g.drawRoundedRectangle(cx - handleW * 0.5f, handleY, handleW, handleH, handleH * 0.4f, 1.0f);

    const float lidW = w * 0.82f;
    const float lidH = 1.2f;
    const float lidY = handleY + handleH + 1.0f;
    g.fillRect(cx - lidW * 0.5f, lidY, lidW, lidH);

    const float bodyTopW = w * 0.66f;
    const float bodyBottomW = w * 0.54f;
    const float bodyTopY = lidY + lidH + 1.5f;
    juce::Path body;
    body.startNewSubPath(cx - bodyTopW * 0.5f, bodyTopY);
    body.lineTo(cx + bodyTopW * 0.5f, bodyTopY);
    body.lineTo(cx + bodyBottomW * 0.5f, bottomY - 0.5f);
    body.lineTo(cx - bodyBottomW * 0.5f, bottomY - 0.5f);
    body.closeSubPath();
    g.strokePath(body, juce::PathStrokeType(1.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));

    const float ribW = 0.9f;
    const float ribTop = bodyTopY + (bottomY - bodyTopY) * 0.20f;
    const float ribBottom = bottomY - (bottomY - bodyTopY) * 0.20f;
    juce::Path ribs;
    ribs.startNewSubPath(cx - bodyTopW * 0.18f, ribTop);
    ribs.lineTo(cx - bodyBottomW * 0.18f, ribBottom);
    ribs.startNewSubPath(cx, ribTop);
    ribs.lineTo(cx, ribBottom);
    ribs.startNewSubPath(cx + bodyTopW * 0.18f, ribTop);
    ribs.lineTo(cx + bodyBottomW * 0.18f, ribBottom);
    g.strokePath(ribs, juce::PathStrokeType(ribW, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
}

void IconButton::drawScissorsIcon(juce::Graphics& g, juce::Rectangle<float> bounds) {
    const float w = bounds.getWidth();
    const float h = bounds.getHeight();
    const float cx = bounds.getCentreX();
    const float topY = bounds.getY();
    const float bottomY = bounds.getBottom();

    const float handleR = h * 0.16f;
    const float handleY = bottomY - handleR - 0.5f;
    const float leftHandleX = cx - w * 0.22f;
    const float rightHandleX = cx + w * 0.22f;
    const float strokeW = 1.0f;

    g.drawEllipse(leftHandleX - handleR, handleY - handleR, handleR * 2.0f, handleR * 2.0f, strokeW);
    g.drawEllipse(rightHandleX - handleR, handleY - handleR, handleR * 2.0f, handleR * 2.0f, strokeW);

    juce::Path blades;
    blades.startNewSubPath(leftHandleX + handleR * 0.55f, handleY - handleR * 0.55f);
    blades.lineTo(cx + w * 0.34f, topY + h * 0.06f);
    blades.startNewSubPath(rightHandleX - handleR * 0.55f, handleY - handleR * 0.55f);
    blades.lineTo(cx - w * 0.34f, topY + h * 0.06f);
    g.strokePath(blades, juce::PathStrokeType(strokeW, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
}

void IconButton::drawHomeIcon(juce::Graphics& g, juce::Rectangle<float> bounds) {
    float centerX = bounds.getCentreX();
    float centerY = bounds.getCentreY();
    float size = std::min(bounds.getWidth(), bounds.getHeight());

    // Calculate dimensions - keep icon properly centered
    float halfWidth = size * 0.45f;
    float totalHeight = size * 0.85f;
    float roofHeight = totalHeight * 0.45f;
    float bodyHeight = totalHeight * 0.55f;

    // Vertical positioning - center the whole icon
    float top = centerY - totalHeight / 2.0f;
    float roofBase = top + roofHeight;
    float bottom = top + totalHeight;

    // Draw roof (triangle)
    juce::Path roof;
    roof.startNewSubPath(centerX, top);                      // Peak
    roof.lineTo(centerX + halfWidth + 1.0f, roofBase);       // Right corner
    roof.lineTo(centerX - halfWidth - 1.0f, roofBase);       // Left corner
    roof.closeSubPath();
    g.fillPath(roof);

    // Draw house body (rectangle) - slightly narrower than roof
    float bodyHalfWidth = halfWidth * 0.75f;
    g.fillRect(centerX - bodyHalfWidth, roofBase - 1.0f, bodyHalfWidth * 2.0f, bodyHeight + 1.0f);

    // Draw door cutout (small rectangle in center bottom)
    float doorWidth = bodyHalfWidth * 0.55f;
    float doorHeight = bodyHeight * 0.55f;
    g.setColour(DAWColors::button);
    g.fillRect(centerX - doorWidth / 2.0f, bottom - doorHeight, doorWidth, doorHeight);
}
