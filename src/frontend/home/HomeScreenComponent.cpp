#include "home/HomeScreenComponent.h"
#include "app/ViewManager.h"
#include "home/DAWColors.h"
#include "common/ColorPalette.h"
#include "common/TitleLogo.h"
#include "home/HomeLookAndFeel.h"
#include "home/dialogs/DialogButton.h"

HomeScreenComponent::HomeScreenComponent(ViewManager& vm) : viewManager(vm) {
    // Set up custom look and feel
    lookAndFeel = std::make_unique<HomeScreenLookAndFeel>();
    setLookAndFeel(lookAndFeel.get());
    // Clip-menu-style popup look for the project/trash right-click menus.
    contextMenuLookAndFeel = std::make_unique<ProjectContextMenuLookAndFeel>();

    // === SIDEBAR ===
    sidebar = std::make_unique<HomeSidebar>();
    sidebar->onProjectSelected = [this](const Project& p) {
        openProject(p);
    };
    sidebar->onFolderSelected = [this](const juce::String&) {
        showAllProjectsView();
    };
    sidebar->onTrashSelected = [this]() {
        showTrashView();
    };
    addAndMakeVisible(sidebar.get());

    // === QUICK START SECTION ===
    quickStartSection = std::make_unique<QuickStartSection>();
    quickStartSection->onNewProject = [this]() {
        showCreateProjectDialog();
    };
    quickStartSection->onImportAudio = [this]() {
        // Capture color before async operation to avoid potential issues
        juce::Colour accentColor = homeAccentColor;

        // Open file browser to select audio file
        auto fileChooser = std::make_shared<juce::FileChooser>(
            "Import Audio",
            juce::File::getSpecialLocation(juce::File::userMusicDirectory),
            "*.wav;*.mp3;*.aiff;*.flac;*.ogg"
        );

        fileChooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
            [this, fileChooser, accentColor](const juce::FileChooser& fc) {
                auto file = fc.getResult();
                if (file.existsAsFile()) {
                    // Create new project with the audio file name
                    juce::String projectName = file.getFileNameWithoutExtension();
                    Project newProject = ProjectManager::getInstance().createNewProject(
                        projectName.toStdString(),
                        accentColor
                    );
                    // Open project and import the audio file
                    viewManager.showEditorWithImport(newProject, file);
                }
            });
    };
    quickStartSection->onOpenHelp = [this]() {
        if (helpPanel) {
            // Close settings panel if open
            if (settingsPanel && settingsPanel->isShowing()) {
                settingsPanel->hide();
            }
            if (helpPanel->isShowing()) {
                helpPanel->hide();
            } else {
                helpPanel->show();
            }
        }
    };
    addAndMakeVisible(quickStartSection.get());

    // === SEARCH/FILTER BAR ===
    searchFilterBar = std::make_unique<SearchFilterBar>();
    searchFilterBar->onSearchChanged = [this](const juce::String& text) {
        currentSearchText = text;
        refreshProjectList();
    };
    searchFilterBar->onSortChanged = [this](int sortOption) {
        // Store the sort option for the current view
        if (showingTrash) {
            currentTrashSortOption = sortOption;
        } else {
            currentSortOption = sortOption;
        }

        ProjectManager::SortOrder order;
        switch (sortOption) {
            case 1: order = ProjectManager::SortOrder::ByDateModified; break;
            case 2: order = ProjectManager::SortOrder::ByDateCreated; break;
            case 3: order = ProjectManager::SortOrder::ByName; break;
            case 4: order = ProjectManager::SortOrder::ByDateModified; break;  // Duration - use modified for now
            default: order = ProjectManager::SortOrder::ByDateModified; break;
        }
        // Apply sort to the appropriate list based on current view
        if (showingTrash) {
            ProjectManager::getInstance().sortTrashedProjects(order);
        } else {
            ProjectManager::getInstance().sortProjects(order);
        }
        refreshProjectList();
    };
    searchFilterBar->onViewModeChanged = [this](SearchFilterBar::ViewMode mode) {
        currentViewMode = mode;
        updateProjectGrid();
    };
    addAndMakeVisible(searchFilterBar.get());

    // === HEADER TITLE ===
    // The app logo mark (same glyph as the .icns / former sidebar icon) drawn
    // in the SAME font + colour as the title so it reads "[logo] SONORA" with
    // matching style. It's a separate label so its size/position can be tuned
    // independently while sharing the title's vertical centre line.
    titleIcon = std::make_unique<LogoMark>();
    titleIcon->setGlyph("\xf0\x9f\x93\x84");
    titleIcon->setGlyphFont(juce::FontOptions().withHeight(26.0f).withStyle("bold"));  // a bit bigger than the text so it doesn't look compressed
    titleIcon->setGlyphColour(DAWColors::text);
    addAndMakeVisible(titleIcon.get());

    titleLabel = std::make_unique<juce::Label>("title", "SONORA");
    titleLabel->setFont(juce::FontOptions().withHeight(20.0f).withStyle("bold"));
    titleLabel->setColour(juce::Label::textColourId, DAWColors::text);
    titleLabel->setJustificationType(juce::Justification::centredLeft);
    titleLabel->setBorderSize(juce::BorderSize<int>(0));  // drop default padding so it hugs the logo
    addAndMakeVisible(titleLabel.get());

    // === SETTINGS BUTTON ===
    settingsButton = std::make_unique<SettingsButton>();
    settingsButton->onClick = [this]() {
        if (settingsPanel) {
            // Close help panel if open
            if (helpPanel && helpPanel->isShowing()) {
                helpPanel->hide();
            }
            if (settingsPanel->isShowing()) {
                settingsPanel->hide();
            } else {
                settingsPanel->show();
            }
        }
    };
    addAndMakeVisible(settingsButton.get());

    // === SETTINGS PANEL ===
    settingsPanel = std::make_unique<SettingsPanel>(*this);
    addChildComponent(settingsPanel.get());

    // === HELP PANEL ===
    helpPanel = std::make_unique<HelpPanel>(*this);
    addChildComponent(helpPanel.get());

    // === CREATE PROJECT DIALOG ===
    createProjectDialog = std::make_unique<CreateProjectDialog>(*this);
    addChildComponent(createProjectDialog.get());

    // === RENAME PROJECT DIALOG ===
    renameProjectDialog = std::make_unique<RenameProjectDialog>(*this);
    addChildComponent(renameProjectDialog.get());

    // Load saved settings
    loadHomeSettings();

    // === PROJECT GRID ===
    projectContainer = std::make_unique<juce::Component>();
    projectViewport = std::make_unique<juce::Viewport>();
    projectViewport->setViewedComponent(projectContainer.get(), false);
    projectViewport->setScrollBarsShown(true, false);
    projectViewport->getVerticalScrollBar().setColour(juce::ScrollBar::thumbColourId,
                                                       DAWColors::border);
    projectViewport->getVerticalScrollBar().setColour(juce::ScrollBar::trackColourId,
                                                       juce::Colours::transparentBlack);
    addAndMakeVisible(projectViewport.get());

    // === EMPTY STATE ===
    emptyState = std::make_unique<EmptyStateComponent>(*this);
    addChildComponent(emptyState.get());

    // === REGISTER FOR PROJECT CHANGES ===
    ProjectManager::getInstance().onProjectListChanged = [this]() {
        juce::MessageManager::callAsync([this]() {
            refreshProjectList();
        });
    };

    // After an async save completes, just refresh that one card's thumbnail
    // - much cheaper than re-rendering the whole grid.
    ProjectManager::getInstance().onProjectSaved = [this](const juce::File& folder) {
        // Already on message thread (ProjectManager posts via callAsync).
        for (auto& card : projectCards) {
            if (card->getProject().projectFolder.getFullPathName()
                == folder.getFullPathName()) {
                card->reloadThumbnailAsync();
                break;
            }
        }
    };

    // Initial load - ensure directories exist first
    ProjectManager::getInstance().ensureProjectsDirectoryExists();
    ProjectManager::getInstance().ensureTrashDirectoryExists();

    // Load project lists (this won't trigger callbacks since we set them up above)
    ProjectManager::getInstance().refreshProjectList();
    ProjectManager::getInstance().refreshTrashList();

    // Defer the UI refresh to after construction is complete
    juce::MessageManager::callAsync([this]() {
        refreshProjectList();
    });

    // Add mouse listener to catch clicks on child components for panel dismissal
    panelDismissListener = std::make_unique<PanelDismissListener>(*this);
    addMouseListener(panelDismissListener.get(), true);  // true = listen to child components

    // Apply loaded accent color to all components
    applyAccentColorToComponents();

    setWantsKeyboardFocus(true);
}

HomeScreenComponent::~HomeScreenComponent() {
    // Remove mouse listener before destruction
    if (panelDismissListener) {
        removeMouseListener(panelDismissListener.get());
    }
    setLookAndFeel(nullptr);
    ProjectManager::getInstance().onProjectListChanged = nullptr;
    ProjectManager::getInstance().onProjectSaved = nullptr;
}

void HomeScreenComponent::paint(juce::Graphics& g) {
    // Main background
    g.fillAll(DAWColors::background);

    // Header bar
    g.setColour(DAWColors::panel);
    g.fillRect(HomeSidebar::SIDEBAR_WIDTH, 0, getWidth() - HomeSidebar::SIDEBAR_WIDTH, HEADER_HEIGHT);

    // Header bottom border
    g.setColour(DAWColors::panelBorder);
    g.drawHorizontalLine(HEADER_HEIGHT - 1, static_cast<float>(HomeSidebar::SIDEBAR_WIDTH),
                         static_cast<float>(getWidth()));
}

void HomeScreenComponent::resized() {
    // Safety check - ensure components are initialized
    if (!sidebar || !titleLabel || !titleIcon) {
        return;
    }

    auto bounds = getLocalBounds();

    // === SIDEBAR (left) ===
    sidebar->setBounds(bounds.removeFromLeft(HomeSidebar::SIDEBAR_WIDTH));

    // === HEADER (top of main area) ===
    auto headerBounds = bounds.removeFromTop(HEADER_HEIGHT);
    // "[logo] SONORA" — shared layout with the project view (see TitleLogo.h).
    auto titleArea = headerBounds.removeFromLeft(200).reduced(20, 16);
    layoutTitleWithLogo(*titleIcon, *titleLabel,
                        titleArea.getX(), titleArea.getY(), titleArea.getHeight());

    // Settings button in header (right side)
    if (settingsButton) {
        auto buttonArea = headerBounds.removeFromRight(44);
        settingsButton->setBounds(buttonArea.getCentreX() - 14, buttonArea.getCentreY() - 14, 28, 28);
    }

    // Settings panel (positioned from right edge)
    if (settingsPanel) {
        settingsPanel->setBounds(getWidth() - SettingsPanel::PANEL_WIDTH - 8,
                                 HEADER_HEIGHT + 8,
                                 SettingsPanel::PANEL_WIDTH,
                                 SettingsPanel::PANEL_HEIGHT);
    }

    // Help panel (positioned from right edge, below header)
    if (helpPanel) {
        helpPanel->setBounds(getWidth() - HelpPanel::PANEL_WIDTH - 8,
                             HEADER_HEIGHT + 8,
                             HelpPanel::PANEL_WIDTH,
                             HelpPanel::PANEL_HEIGHT);
    }

    // Create project dialog (full screen overlay)
    if (createProjectDialog) {
        createProjectDialog->setBounds(getLocalBounds());
    }

    // Rename project dialog (full screen overlay)
    if (renameProjectDialog) {
        renameProjectDialog->setBounds(getLocalBounds());
    }

    // === MAIN CONTENT AREA ===
    const auto& projects = ProjectManager::getInstance().getCachedProjects();

    // Show quick start section (hide only when viewing trash)
    showQuickStart = !showingTrash;

    if (showQuickStart) {
        quickStartSection->setVisible(true);
        quickStartSection->setBounds(bounds.removeFromTop(QuickStartSection::SECTION_HEIGHT));
    } else {
        quickStartSection->setVisible(false);
    }

    // Search/filter bar
    searchFilterBar->setVisible(true);
    searchFilterBar->setBounds(bounds.removeFromTop(SearchFilterBar::BAR_HEIGHT));

    // Content area (grid or empty state)
    auto contentBounds = bounds.reduced(GRID_PADDING);

    if (projectCards.empty()) {
        emptyState->setVisible(true);
        emptyState->setBounds(contentBounds);
        projectViewport->setVisible(false);
    } else {
        emptyState->setVisible(false);
        projectViewport->setVisible(true);
        projectViewport->setBounds(contentBounds);
        updateProjectGrid();
    }

    // Update sidebar with recent projects
    sidebar->setRecentProjects(projects);
}

void HomeScreenComponent::updateCardThumbnail(const juce::File& projectFolder,
                                              const juce::Image& img) {
    if (!img.isValid()) return;
    for (auto& card : projectCards) {
        if (card->getProject().projectFolder.getFullPathName()
            == projectFolder.getFullPathName()) {
            card->setThumbnailImage(img);
            break;
        }
    }
}
