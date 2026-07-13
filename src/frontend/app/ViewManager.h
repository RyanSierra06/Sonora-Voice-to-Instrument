#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include <juce_core/juce_core.h>
#include "project/Project.h"
#include <memory>
#include <functional>

// Forward declarations
class HomeScreenComponent;
class MainComponent;

class ViewManager : public juce::Component {
public:
    enum class View { Home, Editor };

    ViewManager();
    ~ViewManager() override;

    void paint(juce::Graphics& g) override;
    void resized() override;

    // View switching
    void showHomeScreen();
    void showEditor(const Project& project);
    void showEditorWithImport(const Project& project, const juce::File& audioFile);

    // Get current view
    View getCurrentView() const { return currentView; }

    // Handle close button - returns true if app should quit, false if navigated home
    bool handleCloseRequest();

    // Get active project (when in editor)
    const Project* getActiveProject() const { return activeProject.get(); }

    // Access components
    MainComponent* getEditor() const { return editor.get(); }
    HomeScreenComponent* getHomeScreen() const { return homeScreen.get(); }

    // Settings panel access (for keyboard shortcut)
    void toggleSettings();
    void toggleShortcuts();

private:
    View currentView = View::Home;
    std::unique_ptr<HomeScreenComponent> homeScreen;
    std::unique_ptr<MainComponent> editor;
    std::unique_ptr<Project> activeProject;

    // Last bounds the home window had, so returning from a project restores the
    // user's size/position instead of snapping back to the default. Refreshed in
    // resized() while on the home screen.
    juce::Rectangle<int> homeWindowBounds;
    bool hasHomeBounds = false;

    // Capture the home window's current bounds (when on the home screen) and
    // persist its size to disk. Called at navigation boundaries.
    void captureAndPersistHomeBounds();

    // Persist the last-captured home size to disk (home_settings.json) so it
    // survives app restarts.
    void persistHomeSize();

    // Snapshot current editor state and hand the disk write off to a
    // background worker. Returns immediately; UI can switch views right away.
    void startAsyncSaveOfCurrentProject();

    // Inline save used on app shutdown (no background worker available).
    // Performs the same work as startAsyncSaveOfCurrentProject but writes
    // synchronously so we don't lose state when the process is about to exit.
    void quickSaveOnQuit();

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ViewManager)
};
