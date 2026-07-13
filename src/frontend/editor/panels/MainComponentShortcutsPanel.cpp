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

// ShortcutsPanel implementation
MainComponent::ShortcutsPanel::ShortcutsPanel(MainComponent& parent) : owner(parent) {
    setOpaque(false);
    // Don't intercept all clicks - let clicks outside pass through
    setInterceptsMouseClicks(false, false);
    startTimer(16); // ~60 FPS for smooth animation
}

void MainComponent::ShortcutsPanel::paint(juce::Graphics& g) {
    // Calculate animated position (slides from right)
    float xOffset = (1.0f - animationProgress) * PANEL_WIDTH;
    auto bounds = getLocalBounds().toFloat();
    bounds.translate(xOffset, 0);

    // Draw panel background with rounded corners
    g.setColour(DAWColors::panel);
    g.fillRoundedRectangle(bounds.reduced(0, 0), 8.0f);

    // Draw border
    g.setColour(DAWColors::border);
    g.drawRoundedRectangle(bounds.reduced(0.5f, 0.5f), 8.0f, 1.5f);

    // Draw title
    g.setColour(DAWColors::text);
    g.setFont(juce::FontOptions().withHeight(18.0f).withStyle("bold"));
    g.drawText("Keyboard Shortcuts", bounds.getX() + 20, bounds.getY() + 20,
               bounds.getWidth() - 40, 30, juce::Justification::centredLeft);

    // Draw separator line
    g.setColour(DAWColors::border);
    g.drawLine(bounds.getX() + 20, bounds.getY() + 55, bounds.getX() + bounds.getWidth() - 20, bounds.getY() + 55, 1.0f);

    // Shortcuts list configuration
    float lineHeight = 26.0f;
    float leftMargin = bounds.getX() + 25;
    float rightMargin = bounds.getX() + bounds.getWidth() - 25;
    float keyWidth = 120.0f;
    float listStartY = bounds.getY() + 65;
    float listHeight = bounds.getHeight() - 100; // Reserve space for header and footer

    struct Shortcut {
        juce::String key;
        juce::String description;
        bool isArrowKeys = false;
    };

    // Modifier labels track the platform: JUCE maps its "command" modifier to Cmd on macOS
    // and Ctrl on Windows/Linux (and "alt" to Opt/Alt), so the panel shows the key the user
    // actually presses on each OS — the shortcuts themselves are the same gesture on both.
#if JUCE_MAC
    const juce::String kCmd = "Cmd";
    const juce::String kOpt = "Opt";
#else
    const juce::String kCmd = "Ctrl";
    const juce::String kOpt = "Alt";
#endif

    std::vector<Shortcut> shortcuts = {
        {kCmd + "+Z", "Undo", false},
        {kCmd + "+Shift+Z", "Redo", false},
        {kCmd + "+C", "Copy selected clip(s)", false},
        {kCmd + "+X", "Cut selected clip(s)", false},
        {kCmd + "+V", "Paste at playhead", false},
        {kCmd + "+B", "Duplicate clip to right", false},
        {"Drag", "Move clip", false},
        {kCmd + "+Drag", "Select multiple clips (marquee)", false},
        {"D / Delete", "Delete clip at playhead", false},
        {"C", "Cut/Split clip at playhead", false},
        {"P", "Play/Pause", false},
        {"R", "Start/Stop recording", false},
        {"S", "Stop recording/playback", false},
        {"M", "Toggle metronome", false},
        {"?", "Show/hide shortcuts", false},
        {"Escape", "Close panels / Cancel", false},
        {"Space", "Play/Pause (alternative)", false},
        {"1-9", "Select track by number", false},
        // Decode the arrows (U+2191/U+2193) and ± (U+00B1) as UTF-8 so they don't
        // render as Latin-1 mojibake — same fromUTF8 idiom as the footer/icons above.
        {juce::String::fromUTF8("Shift+\xe2\x86\x91/\xe2\x86\x93"),
         juce::String::fromUTF8("Note editor: shift all notes \xc2\xb1 octave"), false},
        {kOpt + juce::String::fromUTF8("+\xe2\x86\x91/\xe2\x86\x93"),
         juce::String::fromUTF8("Note editor: shift all notes \xc2\xb1 semitone"), false},
        {"", "Navigate between tracks", true},
        {"", "Move playhead left/right", true},
    };

    // Calculate max scroll offset
    float totalContentHeight = shortcuts.size() * lineHeight;
    maxScrollOffset = std::max(0.0f, totalContentHeight - listHeight);

    // Clamp scroll offset
    scrollOffset = std::clamp(scrollOffset, 0.0f, maxScrollOffset);

    // Set up clipping region for shortcuts list
    g.saveState();
    g.reduceClipRegion(juce::Rectangle<int>(
        static_cast<int>(bounds.getX()),
        static_cast<int>(listStartY),
        static_cast<int>(bounds.getWidth()),
        static_cast<int>(listHeight)
    ));

    // Helper function to draw arrow icons
    auto drawArrowIcons = [&](float x, float y, float width, float height, bool isUpDown, juce::Colour arrowColor) {
        float iconSize = 8.0f;
        float centerY = y + height / 2.0f;
        float spacing = 4.0f;

        g.setColour(arrowColor);

        if (isUpDown) {
            juce::Path upArrow, downArrow;
            float upX = x;
            upArrow.addTriangle(upX + iconSize / 2.0f, centerY - iconSize / 2.0f,
                               upX, centerY + iconSize / 4.0f,
                               upX + iconSize, centerY + iconSize / 4.0f);
            float downX = upX + iconSize + spacing;
            downArrow.addTriangle(downX + iconSize / 2.0f, centerY + iconSize / 2.0f,
                                 downX, centerY - iconSize / 4.0f,
                                 downX + iconSize, centerY - iconSize / 4.0f);
            g.fillPath(upArrow);
            g.fillPath(downArrow);
        } else {
            juce::Path leftArrow, rightArrow;
            float leftX = x;
            leftArrow.addTriangle(leftX + iconSize / 3.0f, centerY,
                                 leftX + iconSize, centerY - iconSize / 2.0f,
                                 leftX + iconSize, centerY + iconSize / 2.0f);
            float rightX = leftX + iconSize + spacing;
            rightArrow.addTriangle(rightX + iconSize * 2.0f / 3.0f, centerY,
                                  rightX, centerY - iconSize / 2.0f,
                                  rightX, centerY + iconSize / 2.0f);
            g.fillPath(leftArrow);
            g.fillPath(rightArrow);
        }
    };

    // Draw shortcuts with scroll offset
    float yPos = listStartY - scrollOffset;
    for (const auto& shortcut : shortcuts) {
        // Only draw if visible
        if (yPos + lineHeight > listStartY && yPos < listStartY + listHeight) {
            g.setColour(owner.getAccentColor());
            g.setFont(juce::FontOptions().withHeight(12.0f).withStyle("bold"));

            if (shortcut.isArrowKeys) {
                drawArrowIcons(leftMargin, yPos, keyWidth, lineHeight,
                              shortcut.description.contains("Navigate"), owner.getAccentColor());
            } else {
                g.drawText(shortcut.key, leftMargin, yPos, keyWidth, lineHeight, juce::Justification::centredLeft);
            }

            g.setColour(DAWColors::text);
            g.setFont(juce::FontOptions().withHeight(12.0f));
            g.drawText(shortcut.description, leftMargin + keyWidth + 15, yPos,
                       rightMargin - leftMargin - keyWidth - 15, lineHeight, juce::Justification::centredLeft);
        }
        yPos += lineHeight;
    }

    g.restoreState();

    // Draw scroll indicator if content is scrollable
    if (maxScrollOffset > 0) {
        float scrollBarX = bounds.getRight() - 8;
        float scrollBarHeight = listHeight * (listHeight / totalContentHeight);
        float scrollBarY = listStartY + (scrollOffset / maxScrollOffset) * (listHeight - scrollBarHeight);

        g.setColour(DAWColors::border.withAlpha(0.5f));
        g.fillRoundedRectangle(scrollBarX, scrollBarY, 4.0f, scrollBarHeight, 2.0f);
    }

    // Draw footer note
    float footerY = bounds.getBottom() - 25.0f;
    g.setColour(DAWColors::textDim);
    g.setFont(juce::FontOptions().withHeight(10.0f));
    g.drawText(juce::String::fromUTF8("Scroll to see more \xe2\x80\xa2 Click outside or press ? to close"),
               bounds.getX() + 20, footerY,
               bounds.getWidth() - 40, 20, juce::Justification::centred);
}

void MainComponent::ShortcutsPanel::mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) {
    if (!visible) return;

    // Check if mouse is within the animated panel bounds
    float xOffset = (1.0f - animationProgress) * PANEL_WIDTH;
    auto bounds = getLocalBounds().toFloat().translated(xOffset, 0);

    if (bounds.contains(e.position)) {
        scrollOffset -= wheel.deltaY * 150.0f; // Scroll sensitivity (faster)
        scrollOffset = std::clamp(scrollOffset, 0.0f, maxScrollOffset);
        repaint();
    }
}

void MainComponent::ShortcutsPanel::resized() {
    // Panel size is managed by parent
}

bool MainComponent::ShortcutsPanel::hitTest(int x, int y) {
    // Only intercept clicks within the visible animated panel bounds
    // This allows clicks outside to pass through to MainComponent
    auto bounds = getLocalBounds().toFloat();
    float xOffset = (1.0f - animationProgress) * PANEL_WIDTH;
    auto animatedBounds = bounds.translated(xOffset, 0);
    
    return animatedBounds.contains(static_cast<float>(x), static_cast<float>(y));
}

void MainComponent::ShortcutsPanel::mouseDown(const juce::MouseEvent& e) {
    // This will only be called for clicks within the panel (due to hitTest)
    // No need to check bounds here - just consume the event
}

void MainComponent::ShortcutsPanel::timerCallback() {
    if (visible && animationProgress < 1.0f) {
        animationProgress = std::min(1.0f, animationProgress + ANIMATION_SPEED);
        repaint();
    } else if (!visible && animationProgress > 0.0f) {
        animationProgress = std::max(0.0f, animationProgress - ANIMATION_SPEED);
        repaint();
        if (animationProgress <= 0.0f) {
            setVisible(false);
        }
    }
}

void MainComponent::ShortcutsPanel::show() {
    visible = true;
    scrollOffset = 0.0f; // Reset scroll position when showing
    setVisible(true);
    toFront(false); // Bring to front but don't grab focus
}

void MainComponent::ShortcutsPanel::hide() {
    visible = false;
    // Don't setVisible(false) immediately - let animation finish
}
