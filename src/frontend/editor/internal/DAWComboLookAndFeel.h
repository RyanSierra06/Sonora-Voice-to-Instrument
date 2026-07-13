#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "editor/internal/EditorColors.h"

class DAWPanelComboLookAndFeel : public juce::LookAndFeel_V4 {
public:
    DAWPanelComboLookAndFeel() {
        // Force the popup window to be alpha-blended so the rounded corners
        // are truly transparent outside our rounded fill (otherwise JUCE
        // creates an opaque window and the OS-painted backdrop bleeds through
        // the corners of our rounded shape).
        setColour(juce::PopupMenu::backgroundColourId, juce::Colour(0x00000000));
    }

    void setAccentColor(juce::Colour color) {
        accentColor = color;
    }

    void drawComboBox(juce::Graphics& g, int width, int height, bool isButtonDown,
                      int, int, int, int, juce::ComboBox& box) override {
        auto bounds = juce::Rectangle<float>(0.5f, 0.5f, static_cast<float>(width) - 1.0f, static_cast<float>(height) - 1.0f);
        const bool isHovered = box.isMouseOver(true);
        const bool isOpen = box.isPopupActive();

        juce::Colour baseColour = DAWColors::panel;
        if (isOpen) {
            baseColour = accentColor.withAlpha(0.10f).overlaidWith(DAWColors::panel.brighter(0.08f));
        } else if (isButtonDown) {
            baseColour = DAWColors::trackBg.brighter(0.08f);
        } else if (isHovered) {
            baseColour = accentColor.withAlpha(0.06f).overlaidWith(DAWColors::trackBg.brighter(0.05f));
        }

        g.setColour(baseColour);
        g.fillRoundedRectangle(bounds, 6.0f);

        g.setColour(juce::Colours::black.withAlpha(0.10f));
        g.drawRoundedRectangle(bounds.translated(0.0f, 1.0f), 6.0f, 1.0f);

        g.setColour((isOpen || isHovered) ? accentColor.withAlpha(0.65f) : DAWColors::border.withAlpha(0.75f));
        g.drawRoundedRectangle(bounds, 6.0f, 1.0f);

        auto arrowBounds = juce::Rectangle<float>(static_cast<float>(width - 18), 0.0f, 12.0f, static_cast<float>(height));
        juce::Path arrow;
        const float centerX = arrowBounds.getCentreX();
        const float centerY = arrowBounds.getCentreY() + 1.0f;
        arrow.startNewSubPath(centerX - 4.0f, centerY - 2.0f);
        arrow.lineTo(centerX, centerY + 2.5f);
        arrow.lineTo(centerX + 4.0f, centerY - 2.0f);

        g.setColour((isOpen || isHovered) ? accentColor : DAWColors::textDim);
        g.strokePath(arrow, juce::PathStrokeType(1.6f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    }

    juce::Font getComboBoxFont(juce::ComboBox&) override {
        return juce::FontOptions().withHeight(comboFontHeight).withStyle("bold");
    }

    void positionComboBoxText(juce::ComboBox& box, juce::Label& label) override {
        label.setBounds(10, 1, box.getWidth() - 28, box.getHeight() - 2);
        label.setFont(getComboBoxFont(box));
        label.setJustificationType(juce::Justification::centredLeft);
    }


    juce::Font getPopupMenuFont() override {
        return juce::FontOptions().withHeight(popupItemFontHeight);
    }

    void drawPopupMenuBackgroundWithOptions(juce::Graphics& g, int width, int height,
                                            const juce::PopupMenu::Options&) override {
        const float w = static_cast<float>(width);
        const float h = static_cast<float>(height);
        const float radius = 12.0f;

        // Match the track-lane / clip-area background; the bright border defines the popup.
        g.setColour(DAWColors::trackBg);
        g.fillRoundedRectangle(0.0f, 0.0f, w, h, radius);

        // Strong, brighter border so the popup clearly stands out from the dark background.
        g.setColour(DAWColors::border.brighter(0.75f));
        g.drawRoundedRectangle(juce::Rectangle<float>(0.75f, 0.75f, w - 1.5f, h - 1.5f), radius - 0.75f, 1.5f);
    }

    int getPopupMenuBorderSizeWithOptions(const juce::PopupMenu::Options&) override {
        // Extra padding above the first item and below the last (default is 2) so the list
        // isn't crammed against the rounded border; also insets the popup from the surrounding UI.
        return 8;
    }

    void drawPopupMenuItemWithOptions(juce::Graphics& g, const juce::Rectangle<int>& area,
                                      bool isHighlighted, const juce::PopupMenu::Item& item,
                                      const juce::PopupMenu::Options&) override {
        if (item.isSeparator) {
            auto separator = area.reduced(16, area.getHeight() / 2).withHeight(1);
            g.setColour(DAWColors::border.withAlpha(0.45f));
            g.fillRect(separator);
            return;
        }

        auto itemBounds = area.toFloat().reduced(6.0f, 2.0f);
        if (isHighlighted && item.isEnabled) {
            g.setColour(accentColor.withAlpha(0.14f).overlaidWith(DAWColors::trackBg.brighter(0.08f)));
            g.fillRoundedRectangle(itemBounds, 6.0f);
            g.setColour(accentColor.withAlpha(0.55f));
            g.drawRoundedRectangle(itemBounds, 6.0f, 1.0f);
        }

        auto textArea = area.reduced(28, 0);
        auto textColour = item.isEnabled ? DAWColors::text : DAWColors::textDim.withAlpha(0.7f);
        if (item.isTicked)
            textColour = accentColor.brighter(0.15f);

        g.setColour(textColour);
        g.setFont(juce::FontOptions().withHeight(popupItemFontHeight).withStyle("bold"));
        g.drawText(item.text, textArea, juce::Justification::centredLeft, true);

        if (item.isTicked) {
            juce::Path check;
            const float x = static_cast<float>(area.getX() + 8);
            const float y = static_cast<float>(area.getCentreY());
            check.startNewSubPath(x, y);
            check.lineTo(x + 4.0f, y + 4.0f);
            check.lineTo(x + 10.0f, y - 4.0f);
            g.setColour(accentColor);
            g.strokePath(check, juce::PathStrokeType(1.8f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        }
    }

    void drawPopupMenuSectionHeaderWithOptions(juce::Graphics& g, const juce::Rectangle<int>& area,
                                               const juce::String& sectionName,
                                               const juce::PopupMenu::Options&) override {
        auto areaF = area.toFloat();

        // Faint white divider above each section heading to separate instrument groups.
        // (Section headers paint in local coords, so we can't gate on area.getY(); the
        // header has extra top padding, so this sits in the whitespace between groups.)
        const float lineY = areaF.getY() + 8.0f;
        g.setColour(juce::Colours::white.withAlpha(0.15f));
        g.drawLine(areaF.getX() + 16.0f, lineY,
                   areaF.getRight() - 16.0f, lineY, 1.0f);

        auto textArea = areaF.withTop(lineY + 4.0f).reduced(18.0f, 0.0f);
        g.setColour(accentColor);
        g.setFont(juce::FontOptions().withHeight(17.0f).withStyle("bold"));
        g.drawText(sectionName, textArea, juce::Justification::centredLeft, true);
    }

    void getIdealPopupMenuItemSizeWithOptions(const juce::String& text, bool isSeparator,
                                              int standardMenuItemHeight, int& idealWidth, int& idealHeight,
                                              const juce::PopupMenu::Options& options) override {
        juce::LookAndFeel_V4::getIdealPopupMenuItemSizeWithOptions(text, isSeparator,
                                                                   standardMenuItemHeight,
                                                                   idealWidth, idealHeight, options);
        if (isSeparator) {
            idealHeight = 10;
        } else {
            idealHeight = std::max(28, idealHeight + 4);
            idealWidth += 24;
        }
    }

    void getIdealPopupMenuSectionHeaderSizeWithOptions(const juce::String& text, int standardMenuItemHeight,
                                                       int& idealWidth, int& idealHeight,
                                                       const juce::PopupMenu::Options& options) override {
        juce::LookAndFeel_V4::getIdealPopupMenuSectionHeaderSizeWithOptions(text, standardMenuItemHeight,
                                                                            idealWidth, idealHeight, options);
        idealHeight = std::max(42, idealHeight + 18);
        idealWidth += 28;
    }

protected:
    // Subclasses can enlarge the text; defaults match the instrument selector.
    float comboFontHeight = 12.0f;     // closed combo box (selected value)
    float popupItemFontHeight = 13.0f; // popup rows

private:
    juce::Colour accentColor = juce::Colour(0xff4a9eff);
};

// Dropdown style for the Settings / Effects panel combos: same combo button, accent
// hover and ticks as the instrument selector, but slightly larger text and a thin,
// subtle popup outline matching EffectsPanel::paint instead of the bold bright
// instrument-picker border.
class DAWSettingsComboLookAndFeel : public DAWPanelComboLookAndFeel {
public:
    DAWSettingsComboLookAndFeel() {
        comboFontHeight = 14.0f;
        popupItemFontHeight = 15.0f;
    }

    void drawPopupMenuBackgroundWithOptions(juce::Graphics& g, int width, int height,
                                            const juce::PopupMenu::Options&) override {
        auto bounds = juce::Rectangle<float>(0.5f, 0.5f,
                                             static_cast<float>(width) - 1.0f,
                                             static_cast<float>(height) - 1.0f);
        constexpr float radius = 10.0f; // matches SettingsPanel + EffectsPanel
        // Soft drop shadow under the panel
        g.setColour(juce::Colours::black.withAlpha(0.30f));
        g.fillRoundedRectangle(bounds.translated(0.0f, 2.0f), radius);
        // Panel fill + inner shadow + thin border, same recipe as EffectsPanel::paint
        g.setColour(DAWColors::button);
        g.fillRoundedRectangle(bounds, radius);
        g.setColour(juce::Colour(0x10000000));
        g.fillRoundedRectangle(bounds.reduced(1.0f), radius - 1.0f);
        g.setColour(DAWColors::border.withAlpha(0.6f));
        g.drawRoundedRectangle(bounds, radius, 1.0f);
    }

    // Constrain the dropdown to popupParent (the Effects panel / the main window) so it
    // can't run off the page or spill outside its menu — JUCE draws the menu INTO that
    // component and scrolls internally when the list is taller. Dropping the default
    // withItemThatMustBeVisible() (scroll-to-selection) keeps it at a consistent spot.
    void setPopupParent(juce::Component* c) { popupParent = c; }

    juce::PopupMenu::Options getOptionsForComboBoxPopupMenu(juce::ComboBox& box,
                                                            juce::Label& label) override {
        auto opts = juce::PopupMenu::Options()
            .withTargetComponent(&box)
            .withMinimumWidth(box.getWidth())
            .withMaximumNumColumns(1)
            .withStandardItemHeight(label.getHeight());
        if (popupParent != nullptr)
            opts = opts.withParentComponent(popupParent);
        return opts;
    }

private:
    juce::Component* popupParent = nullptr;
};
