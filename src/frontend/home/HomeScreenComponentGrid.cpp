#include "home/HomeScreenComponent.h"
#include "app/ViewManager.h"
#include "home/DAWColors.h"
#include "common/ColorPalette.h"
#include "common/TitleLogo.h"
#include "home/HomeLookAndFeel.h"
#include "home/dialogs/DialogButton.h"

HomeScreenComponent::EmptyStateComponent::EmptyStateComponent(HomeScreenComponent& parent) : owner(parent) {
}

void HomeScreenComponent::EmptyStateComponent::updateAccentColor() {
    repaint();
}

void HomeScreenComponent::EmptyStateComponent::setSearchMode(bool isSearching, const juce::String& searchText) {
    isSearchMode = isSearching;
    currentSearchText = searchText;
    repaint();
}

void HomeScreenComponent::EmptyStateComponent::paint(juce::Graphics& g) {
    auto bounds = getLocalBounds().toFloat();
    float centerX = bounds.getCentreX();

    // Calculate total content height and center it vertically
    float totalContentHeight = 200.0f;  // waveform area + text + spacing
    float startY = std::max(20.0f, (bounds.getHeight() - totalContentHeight) / 2.0f);

    // Large stylized waveform illustration
    float waveWidth = 200.0f;
    float waveHeight = 80.0f;
    float waveY = startY + 20.0f;
    float waveX = centerX - waveWidth / 2;

    // Waveform background circle
    g.setColour(DAWColors::surface);
    g.fillEllipse(centerX - 60.0f, waveY - 20.0f, 120.0f, 120.0f);

    // Draw animated-style waveform
    juce::Path waveform;
    g.setColour(owner.homeAccentColor.withAlpha(0.8f));

    waveform.startNewSubPath(waveX, waveY + waveHeight / 2);

    // Create smooth waveform shape
    for (float x = 0; x <= waveWidth; x += 4.0f) {
        float progress = x / waveWidth;
        float amplitude = std::sin(progress * 3.14159f) * (waveHeight / 2 - 10);
        float wave = std::sin(progress * 12.0f) * amplitude;
        waveform.lineTo(waveX + x, waveY + waveHeight / 2 + wave);
    }

    g.strokePath(waveform, juce::PathStrokeType(3.5f, juce::PathStrokeType::curved));

    // Title and subtitle text - different based on search mode
    float titleY = waveY + waveHeight + 40.0f;
    g.setColour(DAWColors::text);
    g.setFont(juce::FontOptions().withHeight(20.0f).withStyle("bold"));

    juce::String titleText;
    juce::String subtitleText;

    if (isSearchMode) {
        titleText = "No Results Found";
        subtitleText = "No projects matching \"" + currentSearchText + "\"";
    } else {
        titleText = "No Projects Yet";
        subtitleText = "Use the menu above to create a new project";
    }

    g.drawText(titleText, bounds.withY(titleY).withHeight(30),
               juce::Justification::centredTop);

    // Subtitle
    float subtitleY = titleY + 30.0f;
    g.setColour(DAWColors::textSecondary);
    g.setFont(juce::FontOptions().withHeight(14.0f));
    g.drawText(subtitleText, bounds.withY(subtitleY).withHeight(24),
               juce::Justification::centredTop);
}

void HomeScreenComponent::refreshProjectList() {
    // Safety check - ensure UI components are initialized
    if (!projectContainer || !sidebar) {
        return;
    }

    std::vector<Project> projects;

    if (showingTrash) {
        // Show trashed projects
        projects = ProjectManager::getInstance().getCachedTrashedProjects();

        // Apply search filter to trash too
        if (!currentSearchText.isEmpty()) {
            juce::String searchLower = currentSearchText.toLowerCase();
            std::vector<Project> filtered;
            for (const auto& project : projects) {
                juce::String nameLower = juce::String(project.name).toLowerCase();
                if (nameLower.contains(searchLower)) {
                    filtered.push_back(project);
                }
            }
            projects = filtered;
        }
    } else {
        projects = getFilteredProjects();
    }

    // Fast path: if the set of project folders is identical in identity and
    // order, just update each card's metadata in place. Avoids the destroy /
    // recreate / re-layout cost (which is what makes back-to-home feel slow).
    bool sameStructure = (projectCards.size() == projects.size());
    if (sameStructure) {
        for (size_t i = 0; i < projects.size(); ++i) {
            if (projectCards[i]->getProject().projectFolder.getFullPathName()
                != projects[i].projectFolder.getFullPathName()) {
                sameStructure = false;
                break;
            }
        }
    }

    if (sameStructure) {
        for (size_t i = 0; i < projects.size(); ++i) {
            projectCards[i]->updateMetadata(projects[i]);
        }
    } else {
        // Full rebuild path (structure changed: create/delete/rename/duplicate
        // happened, or we toggled between projects/trash views).
        projectCards.clear();
        projectContainer->removeAllChildren();

        for (const auto& project : projects) {
            auto card = std::make_unique<ProjectCard>(project);
            card->setAccentColor(homeAccentColor);

            if (showingTrash) {
                card->onDoubleClick = [](const Project&) {};
                card->onClick = [](const Project&) {};
                card->onRightClick = [this](const Project& p, juce::Point<int> pos) {
                    showTrashContextMenu(p, pos);
                };
            } else {
                card->onDoubleClick = [this](const Project& p) {
                    openProject(p);
                };
                card->onClick = [this](const Project& p) {
                    openProject(p);
                };
                card->onRightClick = [this](const Project& p, juce::Point<int> pos) {
                    showProjectContextMenu(p, pos);
                };
            }

            projectContainer->addAndMakeVisible(card.get());
            projectCards.push_back(std::move(card));
        }
    }

    // Update sidebar with all projects (not filtered) and trash count
    sidebar->setRecentProjects(ProjectManager::getInstance().getCachedProjects());
    sidebar->setAllProjectsCount(static_cast<int>(ProjectManager::getInstance().getCachedProjects().size()));
    sidebar->setTrashCount(static_cast<int>(ProjectManager::getInstance().getCachedTrashedProjects().size()));

    // Update empty state mode based on whether we're searching
    bool hasSearchText = !currentSearchText.isEmpty();
    bool hasNoResults = projectCards.empty();
    if (hasNoResults && hasSearchText) {
        emptyState->setSearchMode(true, currentSearchText);
    } else {
        emptyState->setSearchMode(false);
    }

    if (!sameStructure) {
        resized();
    }
    repaint();
}

std::vector<Project> HomeScreenComponent::getFilteredProjects() {
    const auto& allProjects = ProjectManager::getInstance().getCachedProjects();

    if (currentSearchText.isEmpty()) {
        return allProjects;
    }

    std::vector<Project> filtered;
    juce::String searchLower = currentSearchText.toLowerCase();

    for (const auto& project : allProjects) {
        juce::String nameLower = juce::String(project.name).toLowerCase();
        if (nameLower.contains(searchLower)) {
            filtered.push_back(project);
        }
    }

    return filtered;
}

void HomeScreenComponent::updateProjectGrid() {
    if (projectCards.empty()) return;

    int viewportWidth = projectViewport->getWidth() - 16;  // Account for scrollbar

    if (currentViewMode == SearchFilterBar::ViewMode::Grid) {
        // Responsive grid: stretch cards to fill each row edge-to-edge so there's
        // no dead space on the right. Column count is derived from the base card
        // width, then each card flexes to consume the leftover width (capped so a
        // few projects don't balloon - the block is centered when capped).
        const int gap = CARD_MARGIN;
        const int numCards = static_cast<int>(projectCards.size());

        int cardsPerRow = std::max(1, (viewportWidth + gap) / (ProjectCard::CARD_WIDTH + gap));
        cardsPerRow = std::min(cardsPerRow, numCards);  // keep centering correct with few cards

        int totalGap = (cardsPerRow - 1) * gap;
        int cardW = std::max(1, (viewportWidth - totalGap) / cardsPerRow);  // guard transient tiny widths
        bool capped = cardW > MAX_CARD_WIDTH;
        if (capped) cardW = MAX_CARD_WIDTH;

        int rowWidth = cardsPerRow * cardW + totalGap;
        int xOffset = std::max(0, (viewportWidth - rowWidth) / 2);  // center only when capped
        // Spread the integer-division remainder across the first few cards so the
        // row fills edge-to-edge with no sliver gap (skip when capped/centered).
        int extra = capped ? 0 : (viewportWidth - rowWidth);

        int totalRows = (numCards + cardsPerRow - 1) / cardsPerRow;
        int containerHeight = totalRows * (ProjectCard::CARD_HEIGHT + gap) + gap;

        projectContainer->setSize(viewportWidth, containerHeight);

        int cardIndex = 0;
        for (int row = 0; row < totalRows; row++) {
            int x = xOffset;
            int y = row * (ProjectCard::CARD_HEIGHT + gap);
            for (int col = 0; col < cardsPerRow && cardIndex < numCards; col++) {
                int w = cardW + (col < extra ? 1 : 0);
                projectCards[cardIndex]->setListMode(false);
                projectCards[cardIndex]->setBounds(x, y, w, ProjectCard::CARD_HEIGHT);
                x += w + gap;
                cardIndex++;
            }
        }
    } else {
        // List layout - horizontal cards with proper thumbnail proportions
        int listItemHeight = 88;  // Increased for better thumbnail display
        int containerHeight = static_cast<int>(projectCards.size()) * (listItemHeight + 8);

        projectContainer->setSize(viewportWidth, containerHeight);

        int y = 0;
        for (auto& card : projectCards) {
            card->setListMode(true);
            card->setBounds(0, y, viewportWidth, listItemHeight);
            y += listItemHeight + 8;
        }
    }
}
