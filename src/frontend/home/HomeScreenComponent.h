#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include <juce_gui_extra/juce_gui_extra.h>
#include "project/Project.h"
#include "home/ProjectCard.h"
#include "project/ProjectManager.h"
#include "home/HomeSidebar.h"
#include "home/QuickStartSection.h"
#include "home/SearchFilterBar.h"
#include "common/TitleLogo.h"
#include <vector>
#include <memory>
#include <functional>

class ViewManager;

class HomeScreenComponent : public juce::Component {
public:
    HomeScreenComponent(ViewManager& viewManager);
    ~HomeScreenComponent() override;

    void paint(juce::Graphics& g) override;
    void resized() override;

    // Refresh project list from ProjectManager
    void refreshProjectList();

    // Apply an already-decoded thumbnail to the card for the given project
    // folder (no disk I/O). Called when leaving the editor so the card updates
    // instantly instead of waiting for the background save to write the PNG.
    void updateCardThumbnail(const juce::File& projectFolder, const juce::Image& img);

    // Persisted home-window size (stored in home_settings.json so the window
    // keeps the size the user gave it across app restarts). setSavedWindowSize
    // writes through to disk immediately; getSavedWindowSize returns false when
    // no size has ever been saved.
    void setSavedWindowSize(int width, int height);
    bool getSavedWindowSize(int& width, int& height) const;

    // Keyboard handling
    bool keyPressed(const juce::KeyPress& key) override;

    // Mouse handling for click-outside-to-close
    void mouseDown(const juce::MouseEvent& e) override;

    // Mouse listener for catching clicks on child components
    class PanelDismissListener : public juce::MouseListener {
    public:
        PanelDismissListener(HomeScreenComponent& owner) : parent(owner) {}
        void mouseDown(const juce::MouseEvent& e) override;
    private:
        HomeScreenComponent& parent;
    };
    std::unique_ptr<PanelDismissListener> panelDismissListener;

private:
    ViewManager& viewManager;

    // === NEW LAYOUT COMPONENTS ===
    std::unique_ptr<HomeSidebar> sidebar;
    std::unique_ptr<QuickStartSection> quickStartSection;
    std::unique_ptr<SearchFilterBar> searchFilterBar;

    // === HEADER COMPONENTS ===
    std::unique_ptr<LogoMark>    titleIcon;   // app logo mark, left of the title
    std::unique_ptr<juce::Label> titleLabel;

    // === SETTINGS BUTTON ===
    class SettingsButton : public juce::Component {
    public:
        SettingsButton();
        void paint(juce::Graphics& g) override;
        void mouseEnter(const juce::MouseEvent&) override;
        void mouseExit(const juce::MouseEvent&) override;
        void mouseDown(const juce::MouseEvent&) override;
        void mouseUp(const juce::MouseEvent&) override;

        std::function<void()> onClick;

    private:
        bool hovering = false;
        bool pressing = false;
    };
    std::unique_ptr<SettingsButton> settingsButton;

    // === PROJECT GRID ===
    std::unique_ptr<juce::Viewport> projectViewport;
    std::unique_ptr<juce::Component> projectContainer;
    std::vector<std::unique_ptr<ProjectCard>> projectCards;

    // === EMPTY STATE ===
    class EmptyStateComponent : public juce::Component {
    public:
        EmptyStateComponent(HomeScreenComponent& parent);
        void paint(juce::Graphics& g) override;
        void updateAccentColor();
        void setSearchMode(bool isSearching, const juce::String& searchText = "");
    private:
        HomeScreenComponent& owner;
        bool isSearchMode = false;
        juce::String currentSearchText;
    };
    std::unique_ptr<EmptyStateComponent> emptyState;

    // === SETTINGS PANEL ===
    class SettingsPanel : public juce::Component, private juce::Timer {
    public:
        SettingsPanel(HomeScreenComponent& parent);
        void paint(juce::Graphics& g) override;
        void resized() override;
        void mouseDown(const juce::MouseEvent& e) override;
        void mouseMove(const juce::MouseEvent& e) override;
        void mouseExit(const juce::MouseEvent& e) override;
        bool hitTest(int x, int y) override;
        void show();
        void hide();
        bool isShowing() const { return visible; }

        static constexpr int PANEL_WIDTH = 260;
        static constexpr int PANEL_HEIGHT = 300;

    private:
        HomeScreenComponent& owner;
        bool visible = false;
        float animationProgress = 0.0f;
        static constexpr float ANIMATION_SPEED = 0.15f;

        std::vector<juce::Colour> baseColors;

        // Close button
        juce::Rectangle<float> closeButtonBounds;
        bool closeButtonHovered = false;

        void timerCallback() override;
        void initializeColors();
        juce::Rectangle<float> getColorSwatchBounds(int index, float startY);
        int getColorSwatchAtPosition(juce::Point<float> pos, float startY);
    };
    std::unique_ptr<SettingsPanel> settingsPanel;

    // === HOME SCREEN COLOR SETTINGS ===
    juce::Colour homeAccentColor = juce::Colour(0xffff6b6b);  // Default coral red

    // Persisted home-window size (0 = never saved).
    int savedHomeWidth = 0;
    int savedHomeHeight = 0;

    // Settings persistence
    void loadHomeSettings();
    void saveHomeSettings();
    juce::File getSettingsFile() const;

    // Apply accent color to all components
    void applyAccentColorToComponents();

    // === HELP PANEL ===
    class HelpPanel : public juce::Component, private juce::Timer {
    public:
        HelpPanel(HomeScreenComponent& parent);
        void paint(juce::Graphics& g) override;
        void resized() override;
        void mouseDown(const juce::MouseEvent& e) override;
        void mouseMove(const juce::MouseEvent& e) override;
        void mouseExit(const juce::MouseEvent& e) override;
        void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) override;
        bool hitTest(int x, int y) override;
        void show();
        void hide();
        bool isShowing() const { return visible; }

        static constexpr int PANEL_WIDTH = 340;
        static constexpr int PANEL_HEIGHT = 420;

    private:
        HomeScreenComponent& owner;
        bool visible = false;
        float animationProgress = 0.0f;
        float scrollOffset = 0.0f;
        float maxScrollOffset = 0.0f;
        static constexpr float ANIMATION_SPEED = 0.15f;

        // Close button
        juce::Rectangle<float> closeButtonBounds;
        bool closeButtonHovered = false;

        void timerCallback() override;

        struct HelpSection {
            juce::String title;
            std::vector<juce::String> items;
        };
        std::vector<HelpSection> helpSections;

        void initializeHelpContent();
    };
    std::unique_ptr<HelpPanel> helpPanel;

    // === CREATE PROJECT DIALOG ===
    class CreateProjectDialog : public juce::Component,
                                private juce::Timer,
                                private juce::TextEditor::Listener {
    public:
        CreateProjectDialog(HomeScreenComponent& parent);
        void paint(juce::Graphics& g) override;
        void resized() override;
        bool keyPressed(const juce::KeyPress& key) override;
        void show();
        void hide();
        bool isShowing() const { return visible; }

        static constexpr int DIALOG_WIDTH = 360;
        static constexpr int DIALOG_HEIGHT = 205;

    private:
        HomeScreenComponent& owner;
        bool visible = false;
        float animationProgress = 0.0f;
        static constexpr float ANIMATION_SPEED = 0.18f;

        std::unique_ptr<juce::TextEditor> nameEditor;
        std::unique_ptr<juce::Component> createButton;
        std::unique_ptr<juce::Component> cancelButton;
        bool nameTaken = false;

        void timerCallback() override;
        void textEditorTextChanged(juce::TextEditor& editor) override;
        void refreshNameValidity();
        void updateChildPositions();
        void createProject();
        void cancel();
    };
    std::unique_ptr<CreateProjectDialog> createProjectDialog;

    // === RENAME PROJECT DIALOG ===
    // Styled in-app rename popup that mirrors CreateProjectDialog (rounded panel, dim overlay,
    // styled text field + buttons, fade animation, inline error).
    class RenameProjectDialog : public juce::Component,
                                private juce::Timer,
                                private juce::TextEditor::Listener {
    public:
        RenameProjectDialog(HomeScreenComponent& parent);
        void paint(juce::Graphics& g) override;
        void resized() override;
        bool keyPressed(const juce::KeyPress& key) override;
        void showFor(const Project& project);
        void hide();
        bool isShowing() const { return visible; }

        static constexpr int DIALOG_WIDTH = 360;
        static constexpr int DIALOG_HEIGHT = 205;

    private:
        HomeScreenComponent& owner;
        Project targetProject;  // the project being renamed
        bool visible = false;
        float animationProgress = 0.0f;
        static constexpr float ANIMATION_SPEED = 0.18f;

        std::unique_ptr<juce::TextEditor> nameEditor;
        std::unique_ptr<juce::Component> renameButton;
        std::unique_ptr<juce::Component> cancelButton;
        bool nameTaken = false;

        void timerCallback() override;
        void textEditorTextChanged(juce::TextEditor& editor) override;
        void refreshNameValidity();
        void updateChildPositions();
        void confirmRename();
        void cancel();
    };
    std::unique_ptr<RenameProjectDialog> renameProjectDialog;

    // === CUSTOM LOOK AND FEEL ===
    std::unique_ptr<juce::LookAndFeel> lookAndFeel;

    // Clip-menu-style look applied only to the project/trash right-click popups.
    std::unique_ptr<juce::LookAndFeel> contextMenuLookAndFeel;

    // === LAYOUT CONSTANTS ===
    static constexpr int HEADER_HEIGHT = 64;
    static constexpr int CARD_MARGIN = 16;
    static constexpr int GRID_PADDING = 20;

    // Cap on the flex-to-fill grid card width so a handful of projects don't
    // balloon into giant cards on a wide window (the block is centered instead).
    static constexpr int MAX_CARD_WIDTH = 320;

    // === STATE ===
    juce::String currentSearchText;
    int currentSortOption = 1;      // Sort option for projects view
    int currentTrashSortOption = 1; // Sort option for trash view
    SearchFilterBar::ViewMode currentViewMode = SearchFilterBar::ViewMode::Grid;
    bool showQuickStart = true;
    bool showingTrash = false;  // True when viewing trash folder

    // === PROJECT ACTIONS ===
    void showCreateProjectDialog();
    void showProjectContextMenu(const Project& project, juce::Point<int> screenPos);
    void showTrashContextMenu(const Project& project, juce::Point<int> screenPos);
    void openProject(const Project& project);
    void deleteProject(const Project& project);
    void renameProject(const Project& project);
    void duplicateProject(const Project& project);
    void showInFinder(const Project& project);
    void restoreProject(const Project& project);
    void permanentlyDeleteProject(const Project& project);

    // === TRASH ACTIONS ===
    void showTrashView();
    void showAllProjectsView();

    // === GRID MANAGEMENT ===
    void updateProjectGrid();
    void filterProjects();
    std::vector<Project> getFilteredProjects();

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(HomeScreenComponent)
};
