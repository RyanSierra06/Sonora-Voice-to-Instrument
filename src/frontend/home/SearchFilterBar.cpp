#include "home/SearchFilterBar.h"
#include "home/DAWColors.h"
#include <cmath>

// ============================================================================
// SearchBarLookAndFeel Implementation
// ============================================================================

void SearchFilterBar::SearchBarLookAndFeel::fillTextEditorBackground(
    juce::Graphics& g, int width, int height, juce::TextEditor&) {
    // Match the sort dropdown: subtle vertical gradient + 6px rounded corners
    auto bounds = juce::Rectangle<float>(0, 0, static_cast<float>(width),
                                         static_cast<float>(height)).reduced(0.5f);
    juce::ColourGradient bgGradient(
        DAWColors::button.brighter(0.02f), bounds.getCentreX(), bounds.getY(),
        DAWColors::button.darker(0.01f),  bounds.getCentreX(), bounds.getBottom(),
        false);
    g.setGradientFill(bgGradient);
    g.fillRoundedRectangle(bounds, 6.0f);
}

void SearchFilterBar::SearchBarLookAndFeel::drawTextEditorOutline(
    juce::Graphics& g, int width, int height, juce::TextEditor& editor) {
    // Resting border uses the dropdown's more visible buttonBorder ("highlight");
    // keep the accent edge while typing.
    auto focused = editor.hasKeyboardFocus(true);
    g.setColour(focused ? accentColor : DAWColors::buttonBorder);
    auto bounds = juce::Rectangle<float>(0, 0, static_cast<float>(width),
                                         static_cast<float>(height)).reduced(0.5f);
    g.drawRoundedRectangle(bounds, 6.0f, 1.0f);
}

void SearchFilterBar::SearchBarLookAndFeel::drawComboBox(
    juce::Graphics& g, int width, int height, bool isButtonDown,
    int, int, int, int, juce::ComboBox& box) {

    auto bounds = juce::Rectangle<float>(0, 0, static_cast<float>(width),
                                         static_cast<float>(height)).reduced(0.5f);

    // Subtle gradient background for depth
    bool isHovered = box.isMouseOver();
    juce::Colour bgColor = isButtonDown ? DAWColors::buttonActive :
                           (isHovered ? DAWColors::buttonHover : DAWColors::button);

    juce::ColourGradient bgGradient(
        bgColor.brighter(0.02f), bounds.getCentreX(), bounds.getY(),
        bgColor.darker(0.01f), bounds.getCentreX(), bounds.getBottom(),
        false
    );
    g.setGradientFill(bgGradient);
    g.fillRoundedRectangle(bounds, 6.0f);

    // Neutral border (no accent tint) so the control reads as part of the
    // dark context-menu family.
    g.setColour(DAWColors::buttonBorder);
    g.drawRoundedRectangle(bounds, 6.0f, 1.0f);

    // Refined dropdown arrow — neutral gray
    juce::Path arrow;
    float arrowX = width - 18.0f;
    float arrowY = height * 0.5f - 2.5f;
    arrow.addTriangle(arrowX, arrowY, arrowX + 8.0f, arrowY, arrowX + 4.0f, arrowY + 5.0f);
    g.setColour(isHovered ? DAWColors::textSecondary : DAWColors::textDim);
    g.fillPath(arrow);
}

void SearchFilterBar::SearchBarLookAndFeel::drawPopupMenuItem(
    juce::Graphics& g, const juce::Rectangle<int>& area,
    bool isSeparator, bool isActive, bool isHighlighted,
    bool isTicked, bool, const juce::String& text, const juce::String&,
    const juce::Drawable*, const juce::Colour*) {

    // Mirrors DAWContextMenuLookAndFeel so the Sort popup matches the
    // two-finger (right-click) context menus.
    auto bounds = area.toFloat().reduced(8.0f, 3.0f);  // breathing room

    if (isSeparator) {
        float y = bounds.getCentreY();
        g.setColour(DAWColors::border.withAlpha(0.5f));
        g.drawLine(bounds.getX() + 4.0f, y, bounds.getRight() - 4.0f, y, 1.0f);
        return;
    }

    // Neutral row hover — no accent tint.
    if (isHighlighted && isActive) {
        g.setColour(DAWColors::trackBg.brighter(0.20f));
        g.fillRoundedRectangle(bounds, 6.0f);
    }

    // Selected (ticked) item: accent checkmark + accent text, matching the
    // instrument / settings combo dropdowns elsewhere in the app
    // (DAWPanelComboLookAndFeel) rather than a context-menu tick dot.
    auto textColor = isActive ? DAWColors::text : DAWColors::textDim;
    if (isTicked)
        textColor = accentColor.brighter(0.15f);

    g.setColour(textColor);
    g.setFont(juce::FontOptions().withHeight(13.0f).withStyle("bold"));
    // Leave a checkmark column on the left so ticked/unticked rows stay aligned.
    auto textArea = area.withTrimmedLeft(26).withTrimmedRight(12);
    g.drawText(text, textArea, juce::Justification::centredLeft, true);

    if (isTicked) {
        juce::Path check;
        const float x = static_cast<float>(area.getX() + 12);
        const float y = static_cast<float>(area.getCentreY());
        check.startNewSubPath(x, y);
        check.lineTo(x + 4.0f, y + 4.0f);
        check.lineTo(x + 10.0f, y - 4.0f);
        g.setColour(accentColor);
        g.strokePath(check, juce::PathStrokeType(1.8f, juce::PathStrokeType::curved,
                                                 juce::PathStrokeType::rounded));
    }
}

void SearchFilterBar::SearchBarLookAndFeel::drawPopupMenuBackground(
    juce::Graphics& g, int width, int height) {
    // Same recipe as DAWContextMenuLookAndFeel: 10px panel, soft drop shadow,
    // inner shadow, thin neutral border. Corners stay transparent (see the
    // PopupMenu::backgroundColourId set in the constructor).
    auto bounds = juce::Rectangle<float>(0.5f, 0.5f, width - 1.0f, height - 1.0f);
    constexpr float radius = 10.0f;  // matches SettingsPanel + EffectsPanel

    // Soft drop shadow under the panel
    g.setColour(juce::Colours::black.withAlpha(0.30f));
    g.fillRoundedRectangle(bounds.translated(0.0f, 2.0f), radius);

    // Panel fill + inner shadow + thin border
    g.setColour(DAWColors::button);
    g.fillRoundedRectangle(bounds, radius);
    g.setColour(juce::Colour(0x10000000));
    g.fillRoundedRectangle(bounds.reduced(1.0f), radius - 1.0f);
    g.setColour(DAWColors::border.withAlpha(0.6f));
    g.drawRoundedRectangle(bounds, radius, 1.0f);
}

void SearchFilterBar::SearchBarLookAndFeel::getIdealPopupMenuItemSize(
    const juce::String& text, bool isSeparator, int standardMenuItemHeight,
    int& idealWidth, int& idealHeight) {
    if (isSeparator) {
        idealHeight = 10;
        idealWidth = 100;
        return;
    }
    juce::Font font(juce::FontOptions().withHeight(13.0f).withStyle("bold"));
    idealHeight = juce::jmax(32, standardMenuItemHeight + 8);  // taller rows
    juce::GlyphArrangement glyphs;
    glyphs.addLineOfText(font, text, 0.0f, 0.0f);
    // +46 leaves room for the left checkmark column (26) and right inset (12).
    idealWidth = static_cast<int>(std::ceil(glyphs.getBoundingBox(0, -1, false).getWidth())) + 46;
}

// ============================================================================
// ViewModeButton Implementation
// ============================================================================

SearchFilterBar::ViewModeButton::ViewModeButton(bool gridMode) : isGridMode(gridMode) {
    setSize(32, 32);
    setWantsKeyboardFocus(false);  // Don't steal focus from search bar
}

void SearchFilterBar::ViewModeButton::paint(juce::Graphics& g) {
    auto bounds = getLocalBounds().toFloat().reduced(2.0f);

    // Background
    if (isActive) {
        g.setColour(accentColor.withAlpha(0.15f));
    } else if (hovering) {
        g.setColour(DAWColors::buttonHover);
    } else {
        g.setColour(DAWColors::button);
    }
    g.fillRoundedRectangle(bounds, 4.0f);

    // Border
    g.setColour(isActive ? accentColor.withAlpha(0.5f) : DAWColors::buttonBorder);
    g.drawRoundedRectangle(bounds, 4.0f, 1.0f);

    // Icon
    g.setColour(isActive ? accentColor : DAWColors::textSecondary);

    float iconSize = 14.0f;
    float centerX = bounds.getCentreX();
    float centerY = bounds.getCentreY();

    if (isGridMode) {
        // 2x2 grid icon
        float cellSize = 5.0f;
        float gap = 2.0f;
        float startX = centerX - (cellSize + gap / 2);
        float startY = centerY - (cellSize + gap / 2);

        g.fillRoundedRectangle(startX, startY, cellSize, cellSize, 1.0f);
        g.fillRoundedRectangle(startX + cellSize + gap, startY, cellSize, cellSize, 1.0f);
        g.fillRoundedRectangle(startX, startY + cellSize + gap, cellSize, cellSize, 1.0f);
        g.fillRoundedRectangle(startX + cellSize + gap, startY + cellSize + gap, cellSize, cellSize, 1.0f);
    } else {
        // List icon (3 horizontal lines)
        float lineWidth = iconSize;
        float lineHeight = 2.0f;
        float lineGap = 4.0f;
        float startX = centerX - lineWidth / 2;
        float startY = centerY - lineHeight - lineGap;

        g.fillRoundedRectangle(startX, startY, lineWidth, lineHeight, 1.0f);
        g.fillRoundedRectangle(startX, startY + lineHeight + lineGap, lineWidth, lineHeight, 1.0f);
        g.fillRoundedRectangle(startX, startY + (lineHeight + lineGap) * 2, lineWidth, lineHeight, 1.0f);
    }
}

void SearchFilterBar::ViewModeButton::mouseDown(const juce::MouseEvent&) {
    if (onClick) onClick();
}

// ============================================================================
// SearchFilterBar Implementation
// ============================================================================

SearchFilterBar::SearchFilterBar() {
    lookAndFeel = std::make_unique<SearchBarLookAndFeel>();

    // Search field
    searchField = std::make_unique<juce::TextEditor>();
    searchField->setLookAndFeel(lookAndFeel.get());
    searchField->setTextToShowWhenEmpty("Search projects...", DAWColors::textDim);
    searchField->setColour(juce::TextEditor::textColourId, DAWColors::text);
    searchField->setColour(juce::TextEditor::backgroundColourId, DAWColors::button);
    searchField->setColour(juce::TextEditor::outlineColourId, DAWColors::buttonBorder);
    searchField->setColour(juce::CaretComponent::caretColourId, DAWColors::accent);
    searchField->setFont(juce::FontOptions().withHeight(13.0f));
    searchField->setJustification(juce::Justification::centred);
    searchField->setBorder(juce::BorderSize<int>(0, 10, 0, 10));  // Horizontal padding for text
    searchField->setIndents(0, 0);  // Remove default indents
    searchField->addListener(this);
    addAndMakeVisible(searchField.get());

    // Sort label
    sortLabel = std::make_unique<juce::Label>("sortLabel", "Sort:");
    sortLabel->setFont(juce::FontOptions().withHeight(12.0f));
    sortLabel->setColour(juce::Label::textColourId, DAWColors::textSecondary);
    addAndMakeVisible(sortLabel.get());

    // Sort dropdown
    sortDropdown = std::make_unique<juce::ComboBox>();
    sortDropdown->setLookAndFeel(lookAndFeel.get());
    sortDropdown->addItem("Recent", 1);
    sortDropdown->addItem("Created", 2);
    sortDropdown->addItem("Name", 3);
    sortDropdown->addItem("Duration", 4);
    sortDropdown->setSelectedId(1);
    sortDropdown->setColour(juce::ComboBox::textColourId, DAWColors::text);
    sortDropdown->addListener(this);
    addAndMakeVisible(sortDropdown.get());

    // View mode buttons - don't take focus when clicked
    gridButton = std::make_unique<ViewModeButton>(true);
    gridButton->setActive(true);
    gridButton->onClick = [this]() {
        // Remove focus from search field so it doesn't stay highlighted
        if (searchField->hasKeyboardFocus(true)) {
            searchField->giveAwayKeyboardFocus();
        }
        viewMode = ViewMode::Grid;
        gridButton->setActive(true);
        listButton->setActive(false);
        if (onViewModeChanged) onViewModeChanged(viewMode);
    };
    addAndMakeVisible(gridButton.get());

    listButton = std::make_unique<ViewModeButton>(false);
    listButton->onClick = [this]() {
        // Remove focus from search field so it doesn't stay highlighted
        if (searchField->hasKeyboardFocus(true)) {
            searchField->giveAwayKeyboardFocus();
        }
        viewMode = ViewMode::List;
        gridButton->setActive(false);
        listButton->setActive(true);
        if (onViewModeChanged) onViewModeChanged(viewMode);
    };
    addAndMakeVisible(listButton.get());

    // Sort label is purely visual - never takes focus.
    sortLabel->setWantsKeyboardFocus(false);
    // Sort dropdown should grab focus on click so the search field's
    // keyboard focus (and accent outline) goes away when the user
    // interacts with anything else on the bar.
    sortDropdown->setWantsKeyboardFocus(true);
    sortDropdown->setMouseClickGrabsKeyboardFocus(true);
}

SearchFilterBar::~SearchFilterBar() {
    searchField->setLookAndFeel(nullptr);
    sortDropdown->setLookAndFeel(nullptr);
}

void SearchFilterBar::paint(juce::Graphics& g) {
    // Background
    g.setColour(DAWColors::panel);
    g.fillRect(getLocalBounds());

    // Bottom border
    g.setColour(DAWColors::panelBorder);
    g.drawHorizontalLine(getHeight() - 1, 0.0f, static_cast<float>(getWidth()));
}

void SearchFilterBar::resized() {
    auto bounds = getLocalBounds().reduced(16, 8);

    // Search field on the left (flexible width); reduced 2px top/bottom — a touch
    // taller than the sort dropdown (which is reduced 4) so the much wider field
    // doesn't read as thin, while staying in the same cohesive style.
    int searchWidth = juce::jmin(300, bounds.getWidth() / 3);
    searchField->setBounds(bounds.removeFromLeft(searchWidth).reduced(0, 2));

    // View mode buttons on the right
    bounds.removeFromRight(8);
    listButton->setBounds(bounds.removeFromRight(32).reduced(0, 4));
    bounds.removeFromRight(4);
    gridButton->setBounds(bounds.removeFromRight(32).reduced(0, 4));

    // Sort controls
    bounds.removeFromRight(16);
    sortDropdown->setBounds(bounds.removeFromRight(100).reduced(0, 4));
    bounds.removeFromRight(4);
    sortLabel->setBounds(bounds.removeFromRight(35).reduced(0, 4));
}

void SearchFilterBar::textEditorTextChanged(juce::TextEditor& editor) {
    if (&editor == searchField.get()) {
        if (onSearchChanged) {
            onSearchChanged(searchField->getText());
        }
    }
}

void SearchFilterBar::comboBoxChanged(juce::ComboBox* comboBox) {
    if (comboBox == sortDropdown.get()) {
        if (searchField->hasKeyboardFocus(true)) {
            searchField->giveAwayKeyboardFocus();
        }
        if (onSortChanged) {
            onSortChanged(sortDropdown->getSelectedId());
        }
    }
}

void SearchFilterBar::mouseDown(const juce::MouseEvent& e) {
    // Click on bar background (or the Sort label) — drop the search field's
    // focus so its accent outline goes away. Clicks on the search field
    // itself are handled by TextEditor and never reach here.
    juce::ignoreUnused(e);
    if (searchField && searchField->hasKeyboardFocus(true)) {
        searchField->giveAwayKeyboardFocus();
    }
}

juce::String SearchFilterBar::getSearchText() const {
    return searchField->getText();
}

int SearchFilterBar::getSortOption() const {
    return sortDropdown->getSelectedId();
}

void SearchFilterBar::setSortOptionSilent(int option) {
    // Temporarily remove listener to prevent callback
    sortDropdown->removeListener(this);
    sortDropdown->setSelectedId(option, juce::dontSendNotification);
    sortDropdown->addListener(this);
}

void SearchFilterBar::setAccentColor(juce::Colour color) {
    accentColor = color;
    if (lookAndFeel) lookAndFeel->setAccentColor(color);
    if (gridButton) gridButton->setAccentColor(color);
    if (listButton) listButton->setAccentColor(color);
    if (searchField) {
        searchField->setColour(juce::CaretComponent::caretColourId, color);
        searchField->repaint();
    }
    repaint();
}
