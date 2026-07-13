#include "home/HomeScreenComponent.h"
#include "app/ViewManager.h"
#include "home/DAWColors.h"
#include "common/ColorPalette.h"
#include "common/TitleLogo.h"
#include "home/HomeLookAndFeel.h"
#include "home/dialogs/DialogButton.h"

HomeScreenComponent::HelpPanel::HelpPanel(HomeScreenComponent& parent) : owner(parent) {
    setOpaque(false);
    setInterceptsMouseClicks(false, false);
    startTimer(16);
    initializeHelpContent();
}

void HomeScreenComponent::HelpPanel::initializeHelpContent() {
    helpSections = {
        {
            "Getting Started",
            {
                "New Project or Import Audio to begin",
                "Click a project card to open it",
                "Add tracks with +, remove with -",
                "Each track holds one instrument"
            }
        },
        {
            "Recording",
            {
                "Select a track, then press R (or REC)",
                "Press R or S to stop recording",
                "Toggle the metronome with M",
                "Set the tempo in the BPM box"
            }
        },
        {
            "Voice to Instrument",
            {
                "Sing or play a melody into a track",
                "Pick an instrument from its selector",
                "Sonora replays your take on that sound",
                "Choose 'Voice (Original)' to keep the raw take"
            }
        },
        {
            "Editing Clips",
            {
                "Drag a clip body to move it (any track)",
                "Drag a clip's edges to trim or extend",
                "C splits the clip at the playhead",
                "Cmd+B duplicates a clip to the right",
                "D or Delete removes the clip at the playhead"
            }
        },
        {
            "Clip Tools (right-click a clip)",
            {
                "Effects: reverb, delay and more, live preview",
                "Volume Envelope: draw swells and dips",
                "Fade In / Out: drag the corner handles",
                "Tempo: time-stretch the clip, pitch kept",
                "Notes: edit individual note pitches",
                "Normalize evens out a clip's loudness"
            }
        },
        {
            "FX Clips, Export & Saving",
            {
                "FX button: browse risers, impacts and sweeps",
                "IMPORT adds audio, EXPORT renders your mix",
                "Projects auto-save when you return home",
                "Right-click project cards for more options"
            }
        },
        {
            "Keyboard Shortcuts",
            {
                "Space or P - Play / Pause",
                "R - Record     S - Stop",
                "C - Split clip at playhead",
                "Cmd+Z / Cmd+Shift+Z - Undo / Redo",
                "Cmd+C / Cmd+X / Cmd+V - Copy / Cut / Paste",
                "1-9 - Select track     M - Metronome",
                "Arrows - Move playhead / change track",
                "? - Show this guide"
            }
        }
    };
}

void HomeScreenComponent::HelpPanel::paint(juce::Graphics& g) {
    float xOffset = (1.0f - animationProgress) * PANEL_WIDTH;
    auto bounds = getLocalBounds().toFloat();
    bounds.translate(xOffset, 0);

    // Panel background
    g.setColour(DAWColors::panel);
    g.fillRoundedRectangle(bounds, 10.0f);

    // Inner shadow
    g.setColour(juce::Colour(0x10000000));
    g.fillRoundedRectangle(bounds.reduced(1, 1), 9.0f);

    // Border
    g.setColour(DAWColors::border.withAlpha(0.6f));
    g.drawRoundedRectangle(bounds.reduced(0.5f, 0.5f), 10.0f, 1.0f);

    // Title
    g.setColour(DAWColors::text);
    g.setFont(juce::FontOptions().withHeight(18.0f).withStyle("bold"));
    g.drawText("Quick Start", bounds.getX() + 20, bounds.getY() + 16,
               bounds.getWidth() - 56, 24, juce::Justification::centredLeft);

    // Close button (X) in top right
    float closeButtonSize = 20.0f;
    float closeButtonX = bounds.getRight() - closeButtonSize - 12.0f;
    float closeButtonY = bounds.getY() + 14.0f;
    closeButtonBounds = juce::Rectangle<float>(closeButtonX, closeButtonY, closeButtonSize, closeButtonSize);

    // Draw close button background on hover
    if (closeButtonHovered) {
        g.setColour(DAWColors::buttonHover);
        g.fillRoundedRectangle(closeButtonBounds, 4.0f);
    }

    // Draw X
    g.setColour(closeButtonHovered ? DAWColors::text : DAWColors::textSecondary);
    float xPadding = 5.0f;
    float x1 = closeButtonX + xPadding;
    float y1 = closeButtonY + xPadding;
    float x2 = closeButtonX + closeButtonSize - xPadding;
    float y2 = closeButtonY + closeButtonSize - xPadding;
    g.drawLine(x1, y1, x2, y2, 1.5f);
    g.drawLine(x1, y2, x2, y1, 1.5f);

    // Separator
    g.setColour(DAWColors::border.withAlpha(0.4f));
    g.drawLine(bounds.getX() + 20, bounds.getY() + 46, bounds.getX() + bounds.getWidth() - 20, bounds.getY() + 46, 1.0f);

    // Content area with clipping
    float contentTop = bounds.getY() + 54;
    float contentHeight = bounds.getHeight() - 64;
    float leftMargin = bounds.getX() + 20;
    float contentWidth = bounds.getWidth() - 40;

    g.saveState();
    g.reduceClipRegion(juce::Rectangle<int>(
        static_cast<int>(leftMargin - 4),
        static_cast<int>(contentTop),
        static_cast<int>(contentWidth + 8),
        static_cast<int>(contentHeight)
    ));

    float yPos = contentTop - scrollOffset;

    for (const auto& section : helpSections) {
        // Section header background
        g.setColour(DAWColors::trackBg.withAlpha(0.3f));
        g.fillRoundedRectangle(leftMargin - 4, yPos, contentWidth + 8, 24.0f, 4.0f);

        // Section title
        g.setColour(DAWColors::text);
        g.setFont(juce::FontOptions().withHeight(12.0f).withStyle("bold"));
        g.drawText(section.title, leftMargin, yPos + 4, contentWidth, 16, juce::Justification::centredLeft);
        yPos += 28;

        // Section items - clean styling without bullets
        g.setFont(juce::FontOptions().withHeight(11.0f));
        for (const auto& item : section.items) {
            g.setColour(DAWColors::textSecondary);
            g.drawText(item, leftMargin + 8, yPos, contentWidth - 8, 14, juce::Justification::centredLeft);
            yPos += 16;
        }

        yPos += 12;  // Spacing between sections
    }

    g.restoreState();

    // Calculate max scroll
    float totalContentHeight = yPos + scrollOffset - contentTop;
    maxScrollOffset = std::max(0.0f, totalContentHeight - contentHeight);

    // Scroll indicator
    if (maxScrollOffset > 0) {
        float scrollBarHeight = contentHeight * (contentHeight / totalContentHeight);
        float scrollBarY = contentTop + (scrollOffset / maxScrollOffset) * (contentHeight - scrollBarHeight);
        g.setColour(DAWColors::border.withAlpha(0.5f));
        g.fillRoundedRectangle(bounds.getRight() - 8, scrollBarY, 4, scrollBarHeight, 2.0f);
    }
}

void HomeScreenComponent::HelpPanel::resized() {
    // Panel is positioned by parent
}

void HomeScreenComponent::HelpPanel::timerCallback() {
    float target = visible ? 1.0f : 0.0f;
    float diff = target - animationProgress;

    if (std::abs(diff) < 0.01f) {
        animationProgress = target;
        if (!visible) {
            setVisible(false);
        }
        stopTimer();
    } else {
        animationProgress += diff * ANIMATION_SPEED;
    }
    repaint();
}

bool HomeScreenComponent::HelpPanel::hitTest(int x, int y) {
    if (!visible) return false;
    float xOffset = (1.0f - animationProgress) * PANEL_WIDTH;
    return x >= xOffset && x < getWidth() && y >= 0 && y < getHeight();
}

void HomeScreenComponent::HelpPanel::mouseDown(const juce::MouseEvent& e) {
    // Check if click is on close button (closeButtonBounds is in translated space)
    if (closeButtonBounds.contains(e.position)) {
        hide();
    }
}

void HomeScreenComponent::HelpPanel::mouseMove(const juce::MouseEvent& e) {
    bool wasHovered = closeButtonHovered;
    closeButtonHovered = closeButtonBounds.contains(e.position);

    if (wasHovered != closeButtonHovered) {
        repaint();
    }
}

void HomeScreenComponent::HelpPanel::mouseExit(const juce::MouseEvent&) {
    if (closeButtonHovered) {
        closeButtonHovered = false;
        repaint();
    }
}

void HomeScreenComponent::HelpPanel::mouseWheelMove(const juce::MouseEvent&, const juce::MouseWheelDetails& wheel) {
    scrollOffset -= wheel.deltaY * 50.0f;
    scrollOffset = juce::jlimit(0.0f, maxScrollOffset, scrollOffset);
    repaint();
}

void HomeScreenComponent::HelpPanel::show() {
    setVisible(true);
    visible = true;
    scrollOffset = 0.0f;
    setInterceptsMouseClicks(true, true);
    toFront(false);
    startTimer(16);
}

void HomeScreenComponent::HelpPanel::hide() {
    visible = false;
    setInterceptsMouseClicks(false, false);
    startTimer(16);
}
