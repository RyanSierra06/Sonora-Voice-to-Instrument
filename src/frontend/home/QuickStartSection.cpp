#include "home/QuickStartSection.h"
#include "home/DAWColors.h"

// ============================================================================
// ActionCard Implementation
// ============================================================================

QuickStartSection::ActionCard::ActionCard(const juce::String& t, const juce::String& sub,
                                          const juce::String& i, Style s)
    : title(t), subtitle(sub), icon(i), style(s) {
    setSize(CARD_WIDTH, CARD_HEIGHT);
}

void QuickStartSection::ActionCard::setAccentColor(juce::Colour color) {
    accentColor = color;
    repaint();
}

void QuickStartSection::ActionCard::paint(juce::Graphics& g) {
    auto bounds = getLocalBounds().toFloat().reduced(2.0f);

    // Determine colors based on style and state
    juce::Colour bgColor, borderColor, iconColor;

    if (style == Style::Primary) {
        if (pressing) {
            bgColor = accentColor.darker(0.2f);
        } else if (hovering) {
            bgColor = accentColor.brighter(0.1f);
        } else {
            bgColor = accentColor;
        }
        borderColor = accentColor.brighter(0.1f);
        iconColor = juce::Colours::white;
    } else {
        if (pressing) {
            bgColor = accentColor.withAlpha(0.10f).overlaidWith(DAWColors::backgroundLight);
        } else if (hovering) {
            bgColor = accentColor.withAlpha(0.06f).overlaidWith(DAWColors::backgroundLight);
        } else {
            bgColor = DAWColors::background;
        }
        borderColor = accentColor.withAlpha(0.3f);
        iconColor = accentColor;
    }

    // Draw card background with subtle gradient
    juce::ColourGradient gradient(
        bgColor.brighter(0.05f), bounds.getX(), bounds.getY(),
        bgColor.darker(0.05f), bounds.getX(), bounds.getBottom(),
        false
    );
    g.setGradientFill(gradient);
    g.fillRoundedRectangle(bounds, 4.0f);

    // Border
    g.setColour(borderColor.withAlpha(hovering ? 0.8f : 0.4f));
    g.drawRoundedRectangle(bounds, 4.0f, 1.0f);

    // Icon area (left side)
    auto iconBounds = bounds.removeFromLeft(50.0f);
    drawIcon(g, iconBounds);

    // Text content
    auto textBounds = bounds.reduced(8.0f, 12.0f);

    // Title
    g.setColour(style == Style::Primary ? juce::Colours::white : DAWColors::text);
    g.setFont(juce::FontOptions().withHeight(14.0f).withStyle("bold"));
    g.drawText(title, textBounds.removeFromTop(22.0f), juce::Justification::centredLeft);

    // Subtitle
    g.setColour(style == Style::Primary ? juce::Colours::white.withAlpha(0.8f) : DAWColors::textDim);
    g.setFont(juce::FontOptions().withHeight(11.0f));
    g.drawText(subtitle, textBounds, juce::Justification::topLeft);
}

void QuickStartSection::ActionCard::drawIcon(juce::Graphics& g, juce::Rectangle<float> bounds) {
    float iconSize = 24.0f;
    float centerX = bounds.getCentreX();
    float centerY = bounds.getCentreY();

    juce::Colour iconCol = (style == Style::Primary) ? juce::Colours::white : accentColor;
    g.setColour(iconCol);

    if (icon == "plus") {
        // Plus icon for new project
        float lineLength = iconSize * 0.6f;
        float thickness = 2.5f;

        g.fillRoundedRectangle(centerX - lineLength / 2, centerY - thickness / 2,
                               lineLength, thickness, 1.0f);
        g.fillRoundedRectangle(centerX - thickness / 2, centerY - lineLength / 2,
                               thickness, lineLength, 1.0f);
    }
    else if (icon == "import") {
        // Download/import arrow icon
        float arrowSize = iconSize * 0.5f;

        juce::Path arrow;
        arrow.startNewSubPath(centerX, centerY + arrowSize / 2);
        arrow.lineTo(centerX - arrowSize / 2, centerY - arrowSize / 4);
        arrow.lineTo(centerX - arrowSize / 4, centerY - arrowSize / 4);
        arrow.lineTo(centerX - arrowSize / 4, centerY - arrowSize / 2);
        arrow.lineTo(centerX + arrowSize / 4, centerY - arrowSize / 2);
        arrow.lineTo(centerX + arrowSize / 4, centerY - arrowSize / 4);
        arrow.lineTo(centerX + arrowSize / 2, centerY - arrowSize / 4);
        arrow.closeSubPath();

        g.fillPath(arrow);

        // Base line
        g.fillRoundedRectangle(centerX - arrowSize / 2, centerY + arrowSize / 2 + 4,
                               arrowSize, 2.0f, 1.0f);
    }
    else if (icon == "help") {
        // Question mark / book icon
        g.setFont(juce::FontOptions().withHeight(20.0f).withStyle("bold"));
        g.drawText("?", bounds, juce::Justification::centred);
    }
}

void QuickStartSection::ActionCard::mouseEnter(const juce::MouseEvent&) {
    hovering = true;
    repaint();
}

void QuickStartSection::ActionCard::mouseExit(const juce::MouseEvent&) {
    hovering = false;
    pressing = false;
    repaint();
}

void QuickStartSection::ActionCard::mouseDown(const juce::MouseEvent&) {
    pressing = true;
    repaint();
}

void QuickStartSection::ActionCard::mouseUp(const juce::MouseEvent& e) {
    if (pressing && contains(e.getPosition())) {
        if (onClick) onClick();
    }
    pressing = false;
    repaint();
}

// ============================================================================
// QuickStartSection Implementation
// ============================================================================

void QuickStartSection::setAccentColor(juce::Colour color) {
    accentColor = color;
    if (newProjectCard) newProjectCard->setAccentColor(color);
    if (importAudioCard) importAudioCard->setAccentColor(color);
    if (helpCard) helpCard->setAccentColor(color);
    repaint();
}

QuickStartSection::QuickStartSection() {
    // New Project card (primary style)
    newProjectCard = std::make_unique<ActionCard>(
        "New Project",
        "Start fresh",
        "plus",
        ActionCard::Style::Primary
    );
    newProjectCard->onClick = [this]() {
        if (onNewProject) onNewProject();
    };
    addAndMakeVisible(newProjectCard.get());

    // Import Audio card
    importAudioCard = std::make_unique<ActionCard>(
        "Import Audio",
        "Open audio files",
        "import",
        ActionCard::Style::Secondary
    );
    importAudioCard->onClick = [this]() {
        if (onImportAudio) onImportAudio();
    };
    addAndMakeVisible(importAudioCard.get());

    // Help card
    helpCard = std::make_unique<ActionCard>(
        "Quick Start",
        "Learn the basics",
        "help",
        ActionCard::Style::Secondary
    );
    helpCard->onClick = [this]() {
        if (onOpenHelp) onOpenHelp();
    };
    addAndMakeVisible(helpCard.get());
}

void QuickStartSection::paint(juce::Graphics& g) {
    auto bounds = getLocalBounds().toFloat();

    // Gradient background using accent color
    // Creates a visible tinted background that changes with the selected color
    juce::Colour gradientTop = accentColor.withAlpha(0.18f).overlaidWith(DAWColors::background);
    juce::Colour gradientBottom = DAWColors::background;

    juce::ColourGradient gradient(
        gradientTop, bounds.getX(), bounds.getY(),
        gradientBottom, bounds.getX(), bounds.getBottom(),
        false
    );
    g.setGradientFill(gradient);
    g.fillRect(bounds);

    // Bottom separator
    g.setColour(DAWColors::panelBorder);
    g.drawHorizontalLine(getHeight() - 1, 0.0f, static_cast<float>(getWidth()));
}

void QuickStartSection::resized() {
    const int cardSpacing = 12;

    // Keep the row left-aligned, but center it vertically within the section frame.
    int startX = 16;
    int cardY = (getHeight() - ActionCard::CARD_HEIGHT) / 2;

    newProjectCard->setBounds(startX, cardY,
                               ActionCard::CARD_WIDTH, ActionCard::CARD_HEIGHT);

    importAudioCard->setBounds(startX + ActionCard::CARD_WIDTH + cardSpacing, cardY,
                                ActionCard::CARD_WIDTH, ActionCard::CARD_HEIGHT);

    helpCard->setBounds(startX + (ActionCard::CARD_WIDTH + cardSpacing) * 2, cardY,
                         ActionCard::CARD_WIDTH, ActionCard::CARD_HEIGHT);
}
