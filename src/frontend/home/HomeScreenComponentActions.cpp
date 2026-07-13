#include "home/HomeScreenComponent.h"
#include "app/ViewManager.h"
#include "home/DAWColors.h"
#include "common/ColorPalette.h"
#include "common/TitleLogo.h"
#include "home/HomeLookAndFeel.h"
#include "home/dialogs/DialogButton.h"

HomeScreenComponent::SettingsButton::SettingsButton() {
    setSize(28, 28);
}

void HomeScreenComponent::SettingsButton::paint(juce::Graphics& g) {
    auto bounds = getLocalBounds().toFloat();
    float centerX = bounds.getCentreX();
    float centerY = bounds.getCentreY();

    // Background on hover
    if (hovering || pressing) {
        g.setColour(pressing ? DAWColors::buttonActive : DAWColors::buttonHover);
        g.fillRoundedRectangle(bounds.reduced(2), 4.0f);
    }

    // Gear icon
    g.setColour(hovering ? DAWColors::text : DAWColors::textSecondary);

    // Draw gear body (circle)
    g.drawEllipse(centerX - 5, centerY - 5, 10, 10, 1.5f);

    // Draw gear teeth
    for (int i = 0; i < 8; i++) {
        float angle = i * 3.14159f / 4.0f;
        float innerR = 5.5f;
        float outerR = 8.0f;
        float x1 = centerX + std::cos(angle) * innerR;
        float y1 = centerY + std::sin(angle) * innerR;
        float x2 = centerX + std::cos(angle) * outerR;
        float y2 = centerY + std::sin(angle) * outerR;
        g.drawLine(x1, y1, x2, y2, 2.0f);
    }

    // Center dot
    g.fillEllipse(centerX - 2, centerY - 2, 4, 4);
}

void HomeScreenComponent::SettingsButton::mouseEnter(const juce::MouseEvent&) {
    hovering = true;
    repaint();
}

void HomeScreenComponent::SettingsButton::mouseExit(const juce::MouseEvent&) {
    hovering = false;
    pressing = false;
    repaint();
}

void HomeScreenComponent::SettingsButton::mouseDown(const juce::MouseEvent&) {
    pressing = true;
    repaint();
}

void HomeScreenComponent::SettingsButton::mouseUp(const juce::MouseEvent& e) {
    if (pressing && contains(e.getPosition())) {
        if (onClick) onClick();
    }
    pressing = false;
    repaint();
}

bool HomeScreenComponent::keyPressed(const juce::KeyPress& key) {
    if (key.isKeyCode('N') && key.getModifiers().isCommandDown()) {
        showCreateProjectDialog();
        return true;
    }
    return false;
}

void HomeScreenComponent::mouseDown(const juce::MouseEvent& e) {
    // Check if click is outside panels and close them
    auto mousePos = e.getEventRelativeTo(this).getPosition();

    // Check settings panel
    if (settingsPanel && settingsPanel->isShowing()) {
        auto panelBounds = settingsPanel->getBounds();
        if (!panelBounds.contains(mousePos)) {
            // Also check if click is on the settings button
            if (settingsButton && !settingsButton->getBounds().contains(mousePos)) {
                settingsPanel->hide();
            }
        }
    }

    // Check help panel
    if (helpPanel && helpPanel->isShowing()) {
        auto panelBounds = helpPanel->getBounds();
        if (!panelBounds.contains(mousePos)) {
            helpPanel->hide();
        }
    }
}

void HomeScreenComponent::PanelDismissListener::mouseDown(const juce::MouseEvent& e) {
    // Convert mouse position to parent coordinates
    auto mousePos = e.getEventRelativeTo(&parent).getPosition();

    // Check settings panel
    if (parent.settingsPanel && parent.settingsPanel->isShowing()) {
        auto panelBounds = parent.settingsPanel->getBounds();
        if (!panelBounds.contains(mousePos)) {
            // Also check if click is on the settings button
            if (parent.settingsButton && !parent.settingsButton->getBounds().contains(mousePos)) {
                parent.settingsPanel->hide();
            }
        }
    }

    // Check help panel
    if (parent.helpPanel && parent.helpPanel->isShowing()) {
        auto panelBounds = parent.helpPanel->getBounds();
        if (!panelBounds.contains(mousePos)) {
            parent.helpPanel->hide();
        }
    }
}

void HomeScreenComponent::showCreateProjectDialog() {
    if (createProjectDialog) {
        createProjectDialog->show();
    }
}

void HomeScreenComponent::showProjectContextMenu(const Project& project, juce::Point<int> screenPos) {
    juce::PopupMenu menu;
    menu.setLookAndFeel(contextMenuLookAndFeel.get());
    menu.addItem(1, "Open");
    menu.addSeparator();
    menu.addItem(2, "Rename...");
    menu.addItem(3, "Duplicate");
    menu.addItem(4, "Show in Finder");
    menu.addSeparator();
    menu.addItem(5, "Delete");

    menu.showMenuAsync(juce::PopupMenu::Options()
        .withTargetScreenArea(juce::Rectangle<int>(screenPos.x, screenPos.y, 1, 1)),
        [this, project](int result) {
            switch (result) {
                case 1: openProject(project); break;
                case 2: renameProject(project); break;
                case 3: duplicateProject(project); break;
                case 4: showInFinder(project); break;
                case 5: deleteProject(project); break;
            }
        });
}

void HomeScreenComponent::openProject(const Project& project) {
    viewManager.showEditor(project);
}

void HomeScreenComponent::deleteProject(const Project& project) {
    // Move to trash directly without confirmation - user can restore from trash if needed
    ProjectManager::getInstance().deleteProject(project);
}

void HomeScreenComponent::renameProject(const Project& project) {
    if (renameProjectDialog) {
        renameProjectDialog->showFor(project);
    }
}

void HomeScreenComponent::duplicateProject(const Project& project) {
    std::string newName = project.name + " (Copy)";
    ProjectManager::getInstance().duplicateProject(project, newName);
}

void HomeScreenComponent::showInFinder(const Project& project) {
    project.projectFolder.revealToUser();
}

void HomeScreenComponent::restoreProject(const Project& project) {
    ProjectManager::getInstance().restoreFromTrash(project);
    sidebar->setAllProjectsCount(static_cast<int>(ProjectManager::getInstance().getCachedProjects().size()));
    sidebar->setTrashCount(static_cast<int>(ProjectManager::getInstance().getCachedTrashedProjects().size()));
}

void HomeScreenComponent::permanentlyDeleteProject(const Project& project) {
    ProjectManager::getInstance().permanentlyDeleteProject(project);
    sidebar->setTrashCount(static_cast<int>(ProjectManager::getInstance().getCachedTrashedProjects().size()));
}

void HomeScreenComponent::showTrashView() {
    showingTrash = true;
    // Restore the sort option for trash view
    if (searchFilterBar) {
        searchFilterBar->setSortOptionSilent(currentTrashSortOption);
    }
    refreshProjectList();
}

void HomeScreenComponent::showAllProjectsView() {
    showingTrash = false;
    // Restore the sort option for projects view
    if (searchFilterBar) {
        searchFilterBar->setSortOptionSilent(currentSortOption);
    }
    refreshProjectList();
}

void HomeScreenComponent::showTrashContextMenu(const Project& project, juce::Point<int> screenPos) {
    juce::PopupMenu menu;
    menu.setLookAndFeel(contextMenuLookAndFeel.get());
    menu.addItem(1, "Restore");
    menu.addSeparator();
    menu.addItem(2, "Delete Permanently");

    menu.showMenuAsync(juce::PopupMenu::Options()
        .withTargetScreenArea(juce::Rectangle<int>(screenPos.x, screenPos.y, 1, 1)),
        [this, project](int result) {
            switch (result) {
                case 1: restoreProject(project); break;
                case 2: permanentlyDeleteProject(project); break;
            }
        });
}

juce::File HomeScreenComponent::getSettingsFile() const {
    return juce::File::getSpecialLocation(juce::File::userDocumentsDirectory)
        .getChildFile("Sonora")
        .getChildFile("home_settings.json");
}

void HomeScreenComponent::loadHomeSettings() {
    auto settingsFile = getSettingsFile();
    if (!settingsFile.existsAsFile()) return;

    juce::String json = settingsFile.loadFileAsString();
    juce::var settings = juce::JSON::parse(json);

    if (settings.isObject()) {
        if (settings.hasProperty("accentColor")) {
            homeAccentColor = juce::Colour::fromString(settings["accentColor"].toString());
        }
        if (settings.hasProperty("windowWidth") && settings.hasProperty("windowHeight")) {
            savedHomeWidth = static_cast<int>(settings["windowWidth"]);
            savedHomeHeight = static_cast<int>(settings["windowHeight"]);
        }
    }
}

void HomeScreenComponent::saveHomeSettings() {
    auto settingsFile = getSettingsFile();

    // Ensure directory exists
    settingsFile.getParentDirectory().createDirectory();

    juce::DynamicObject* obj = new juce::DynamicObject();
    obj->setProperty("accentColor", homeAccentColor.toString());
    if (savedHomeWidth > 0 && savedHomeHeight > 0) {
        obj->setProperty("windowWidth", savedHomeWidth);
        obj->setProperty("windowHeight", savedHomeHeight);
    }

    juce::String json = juce::JSON::toString(juce::var(obj));
    settingsFile.replaceWithText(json);
}

void HomeScreenComponent::setSavedWindowSize(int width, int height) {
    if (width <= 0 || height <= 0) return;
    if (width == savedHomeWidth && height == savedHomeHeight) return;  // no-op
    savedHomeWidth = width;
    savedHomeHeight = height;
    saveHomeSettings();
}

bool HomeScreenComponent::getSavedWindowSize(int& width, int& height) const {
    if (savedHomeWidth <= 0 || savedHomeHeight <= 0) return false;
    width = savedHomeWidth;
    height = savedHomeHeight;
    return true;
}

void HomeScreenComponent::applyAccentColorToComponents() {
    // Update QuickStartSection
    if (quickStartSection) {
        quickStartSection->setAccentColor(homeAccentColor);
    }

    // Update all ProjectCards
    for (auto& card : projectCards) {
        card->setAccentColor(homeAccentColor);
    }

    // Update EmptyState
    if (emptyState) {
        emptyState->updateAccentColor();
    }

    // Update SearchFilterBar
    if (searchFilterBar) {
        searchFilterBar->setAccentColor(homeAccentColor);
    }

    // Update Sidebar
    if (sidebar) {
        sidebar->setAccentColor(homeAccentColor);
    }
}
