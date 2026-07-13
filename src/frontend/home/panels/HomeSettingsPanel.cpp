#include "home/HomeScreenComponent.h"
#include "app/ViewManager.h"
#include "home/DAWColors.h"
#include "common/ColorPalette.h"
#include "common/TitleLogo.h"
#include "home/HomeLookAndFeel.h"
#include "home/dialogs/DialogButton.h"

HomeScreenComponent::SettingsPanel::SettingsPanel(HomeScreenComponent& parent) : owner(parent) {
    setOpaque(false);
    setInterceptsMouseClicks(false, false);
    startTimer(16);  // 60fps animation
    initializeColors();
}

void HomeScreenComponent::SettingsPanel::initializeColors() {
    // Use shared color palette
    baseColors = SonoraColors::accentPalette;
}

void HomeScreenComponent::SettingsPanel::paint(juce::Graphics& g) {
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
    g.drawText("Home Settings", bounds.getX() + 20, bounds.getY() + 16,
               bounds.getWidth() - 56, 24, juce::Justification::centredLeft);

    // Close button (X) in top right
    const float closeButtonSize = 20.0f;
    const float closeButtonX = bounds.getRight() - closeButtonSize - 12.0f;
    const float closeButtonY = bounds.getY() + 14.0f;
    closeButtonBounds = juce::Rectangle<float>(closeButtonX, closeButtonY, closeButtonSize, closeButtonSize);

    if (closeButtonHovered) {
        g.setColour(DAWColors::buttonHover);
        g.fillRoundedRectangle(closeButtonBounds, 4.0f);
    }

    g.setColour(closeButtonHovered ? DAWColors::text : DAWColors::textSecondary);
    const float xPad = 5.0f;
    g.drawLine(closeButtonX + xPad, closeButtonY + xPad,
               closeButtonX + closeButtonSize - xPad, closeButtonY + closeButtonSize - xPad, 1.5f);
    g.drawLine(closeButtonX + xPad, closeButtonY + closeButtonSize - xPad,
               closeButtonX + closeButtonSize - xPad, closeButtonY + xPad, 1.5f);

    // Separator
    g.setColour(DAWColors::border.withAlpha(0.4f));
    g.drawLine(bounds.getX() + 20, bounds.getY() + 46, bounds.getX() + bounds.getWidth() - 20, bounds.getY() + 46, 1.0f);

    float leftMargin = bounds.getX() + 20;
    float sectionWidth = bounds.getWidth() - 40;
    float yPos = bounds.getY() + 58;

    // Accent color section
    g.setColour(DAWColors::trackBg.withAlpha(0.3f));
    g.fillRoundedRectangle(leftMargin - 4, yPos - 4, sectionWidth + 8, 100.0f, 6.0f);

    g.setColour(DAWColors::text);
    g.setFont(juce::FontOptions().withHeight(12.0f).withStyle("bold"));
    g.drawText("Accent Color", leftMargin, yPos, sectionWidth, 16, juce::Justification::centredLeft);

    g.setFont(juce::FontOptions().withHeight(10.0f));
    g.setColour(DAWColors::textDim);
    g.drawText("Home screen highlights", leftMargin, yPos + 14, sectionWidth, 12, juce::Justification::centredLeft);

    // Draw color swatches
    float swatchStartY = yPos + 32;
    float swatchSize = 28.0f;
    float swatchSpacing = 6.0f;
    int swatchesPerRow = 4;

    juce::Colour currentAccent = owner.homeAccentColor;
    for (size_t i = 0; i < baseColors.size(); i++) {
        int row = static_cast<int>(i) / swatchesPerRow;
        int col = static_cast<int>(i) % swatchesPerRow;
        float x = leftMargin + col * (swatchSize + swatchSpacing);
        float y = swatchStartY + row * (swatchSize + swatchSpacing);

        juce::Rectangle<float> swatch(x, y, swatchSize, swatchSize);
        bool isSelected = baseColors[i] == currentAccent;

        g.setColour(baseColors[i]);
        g.fillRoundedRectangle(swatch, 4.0f);

        juce::Colour borderCol = isSelected ? juce::Colours::white : DAWColors::border.withAlpha(0.4f);
        g.setColour(borderCol);
        g.drawRoundedRectangle(swatch.reduced(0.5f), 4.0f, isSelected ? 2.0f : 1.0f);

        if (isSelected) {
            g.setColour(juce::Colours::white);
            juce::Path checkmark;
            // Center the checkmark (10px wide, 8px tall) in the 28x28 swatch
            float checkX = x + (swatchSize - 10) / 2;
            float checkY = y + swatchSize / 2;
            checkmark.addLineSegment(juce::Line<float>(checkX, checkY, checkX + 4, checkY + 4), 2.0f);
            checkmark.addLineSegment(juce::Line<float>(checkX + 4, checkY + 4, checkX + 10, checkY - 4), 2.0f);
            g.strokePath(checkmark, juce::PathStrokeType(2.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        }
    }

    // Info text
    yPos += 110;
    g.setColour(DAWColors::textDim);
    g.setFont(juce::FontOptions().withHeight(10.0f));
    g.drawText("Each project has its own color", leftMargin, yPos, sectionWidth, 14, juce::Justification::centredLeft);
    g.drawText("settings in the editor.", leftMargin, yPos + 12, sectionWidth, 14, juce::Justification::centredLeft);
}

void HomeScreenComponent::SettingsPanel::resized() {
    // Panel is positioned by parent
}

void HomeScreenComponent::SettingsPanel::timerCallback() {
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

bool HomeScreenComponent::SettingsPanel::hitTest(int x, int y) {
    if (!visible) return false;
    float xOffset = (1.0f - animationProgress) * PANEL_WIDTH;
    return x >= xOffset && x < getWidth() && y >= 0 && y < getHeight();
}

void HomeScreenComponent::SettingsPanel::mouseDown(const juce::MouseEvent& e) {
    if (!visible) return;

    if (closeButtonBounds.contains(e.position)) {
        hide();
        return;
    }

    float xOffset = (1.0f - animationProgress) * PANEL_WIDTH;
    auto bounds = getLocalBounds().toFloat();
    bounds.translate(xOffset, 0);

    float leftMargin = bounds.getX() + 20;
    float yPos = bounds.getY() + 58 + 32;  // Start of color swatches
    float swatchSize = 28.0f;
    float swatchSpacing = 6.0f;
    int swatchesPerRow = 4;

    // Check if click is on a color swatch
    for (size_t i = 0; i < baseColors.size(); i++) {
        int row = static_cast<int>(i) / swatchesPerRow;
        int col = static_cast<int>(i) % swatchesPerRow;
        float x = leftMargin + col * (swatchSize + swatchSpacing);
        float y = yPos + row * (swatchSize + swatchSpacing);

        juce::Rectangle<float> swatch(x, y, swatchSize, swatchSize);
        if (swatch.contains(e.position)) {
            owner.homeAccentColor = baseColors[i];
            owner.saveHomeSettings();
            owner.applyAccentColorToComponents();
            repaint();
            owner.repaint();
            return;
        }
    }
}

void HomeScreenComponent::SettingsPanel::mouseMove(const juce::MouseEvent& e) {
    bool wasHovered = closeButtonHovered;
    closeButtonHovered = closeButtonBounds.contains(e.position);
    if (wasHovered != closeButtonHovered) {
        setMouseCursor(closeButtonHovered ? juce::MouseCursor::PointingHandCursor
                                          : juce::MouseCursor::NormalCursor);
        repaint();
    }
}

void HomeScreenComponent::SettingsPanel::mouseExit(const juce::MouseEvent&) {
    if (closeButtonHovered) {
        closeButtonHovered = false;
        setMouseCursor(juce::MouseCursor::NormalCursor);
        repaint();
    }
}

juce::Rectangle<float> HomeScreenComponent::SettingsPanel::getColorSwatchBounds(int index, float startY) {
    float swatchSize = 28.0f;
    float swatchSpacing = 6.0f;
    int swatchesPerRow = 4;
    float leftMargin = 16.0f;

    int row = index / swatchesPerRow;
    int col = index % swatchesPerRow;
    float x = leftMargin + col * (swatchSize + swatchSpacing);
    float y = startY + row * (swatchSize + swatchSpacing);

    return juce::Rectangle<float>(x, y, swatchSize, swatchSize);
}

int HomeScreenComponent::SettingsPanel::getColorSwatchAtPosition(juce::Point<float> pos, float startY) {
    float swatchSize = 28.0f;
    float swatchSpacing = 6.0f;
    int swatchesPerRow = 4;
    float leftMargin = 16.0f;

    for (size_t i = 0; i < baseColors.size(); i++) {
        auto swatch = getColorSwatchBounds(static_cast<int>(i), startY);
        swatch.translate(leftMargin, 0);
        if (swatch.contains(pos)) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

void HomeScreenComponent::SettingsPanel::show() {
    setVisible(true);
    visible = true;
    setInterceptsMouseClicks(true, true);
    toFront(false);
    startTimer(16);
}

void HomeScreenComponent::SettingsPanel::hide() {
    visible = false;
    setInterceptsMouseClicks(false, false);
    startTimer(16);
}
