#include "app/ViewManager.h"
#include "home/HomeScreenComponent.h"
#include "editor/core/MainComponent.h"
#include "project/ProjectManager.h"

ViewManager::ViewManager() {
    // Create home screen first
    homeScreen = std::make_unique<HomeScreenComponent>(*this);
    addChildComponent(homeScreen.get());

    // Create editor (will be shown when a project is opened)
    editor = std::make_unique<MainComponent>(this);
    addChildComponent(editor.get());

    // Start with home screen visible
    homeScreen->setVisible(true);
    editor->setVisible(false);
    currentView = View::Home;

    // Begin decoding projects into the in-memory cache in the background so the
    // first click opens instantly (the home screen already populated the project
    // list synchronously in HomeScreenComponent's constructor).
    ProjectManager::getInstance().preloadProjectsAsync();
}

ViewManager::~ViewManager() {
    // Persist the home window size on quit so a resize-then-quit (without ever
    // opening a project) is remembered next launch.
    persistHomeSize();

    // Stop background preloading first so quit stays fast.
    ProjectManager::getInstance().stopPreloading();

    // Drain any background save next (e.g. a periodic auto-save) so it can't
    // race the final inline save below on the same project.sonora / audio files.
    // The async write is atomic, so a short cap keeps quit snappy.
    ProjectManager::getInstance().waitForPendingSaves(800);

    // App is shutting down. If we were in the editor, write the authoritative
    // final state inline (overwrites whatever the drained async save wrote).
    if (currentView == View::Editor && activeProject) {
        quickSaveOnQuit();
    }
}

void ViewManager::paint(juce::Graphics& g) {
    // Background (shouldn't be visible, but just in case)
    g.fillAll(juce::Colour(0xff1e1e1e));
}

void ViewManager::resized() {
    auto bounds = getLocalBounds();

    if (homeScreen)
        homeScreen->setBounds(bounds);

    if (editor)
        editor->setBounds(bounds);

    // While on the home screen, remember the window's current bounds so we can
    // restore them when the user returns from a project (and persist the size).
    if (currentView == View::Home) {
        if (auto* window = findParentComponentOfClass<juce::DocumentWindow>()) {
            homeWindowBounds = window->getBounds();
            hasHomeBounds = true;
        }
    }
}

void ViewManager::showHomeScreen() {
    if (currentView == View::Editor && activeProject) {
        // Snapshot + hand off save to background; returns immediately.
        startAsyncSaveOfCurrentProject();
    }

    editor->setVisible(false);
    homeScreen->setVisible(true);

    // Do NOT call ProjectManager::refreshProjectList() here. The cached project
    // list is already fresh because updateCachedMetadataAfterSave (in
    // startAsyncSaveOfCurrentProject) updates the cached entry in place.
    // refreshProjectList() does a full disk re-scan which is slow.
    homeScreen->refreshProjectList();

    currentView = View::Home;

    // Clear active project
    activeProject.reset();

    // Resume preloading any projects not yet cached (the just-left project was
    // refreshed into the cache by startAsyncSaveOfCurrentProject above).
    ProjectManager::getInstance().preloadProjectsAsync();

    // Restore the home window to the size/position the user last gave it (no
    // recenter jump). Falls back to the default only if we never captured it.
    if (auto* window = findParentComponentOfClass<juce::DocumentWindow>()) {
        if (hasHomeBounds)
            window->setBounds(homeWindowBounds);
        else
            window->centreWithSize(700, 500);
    }

    // Give focus to home screen
    homeScreen->grabKeyboardFocus();
}

void ViewManager::showEditor(const Project& project) {
    // Capture the home window's current size/position before we switch to the
    // editor, so returning later restores it (and persist it across restarts).
    captureAndPersistHomeBounds();

    // If the project we're about to open is mid-save, wait briefly for the
    // background write to finish so we don't load stale data from disk.
    auto& pm = ProjectManager::getInstance();
    if (pm.hasPendingSaveFor(project.projectFolder)) {
        pm.waitForPendingSaves(2000);
    }

    // Store active project
    activeProject = std::make_unique<Project>(project);

    // Swap view first - the editor's Phase A is fast (~50 ms) so the user
    // sees the editor frame almost instantly, with a "Loading audio..."
    // status while clip audio decodes on a background thread.
    homeScreen->setVisible(false);
    editor->setVisible(true);
    currentView = View::Editor;

    // Resize window to editor size
    if (auto* window = findParentComponentOfClass<juce::DocumentWindow>())
        window->centreWithSize(1400, 900);

    // Now load the project (UI shell first, audio in background).
    editor->loadProject(project);

    // Give focus to editor
    editor->grabKeyboardFocus();
}

void ViewManager::showEditorWithImport(const Project& project, const juce::File& audioFile) {
    // Remember the home window size/position before leaving for the editor.
    captureAndPersistHomeBounds();

    auto& pm = ProjectManager::getInstance();
    if (pm.hasPendingSaveFor(project.projectFolder)) {
        pm.waitForPendingSaves(2000);
    }

    // Store active project
    activeProject = std::make_unique<Project>(project);

    homeScreen->setVisible(false);
    editor->setVisible(true);
    currentView = View::Editor;

    if (auto* window = findParentComponentOfClass<juce::DocumentWindow>())
        window->centreWithSize(1400, 900);

    // Load project into editor (parses + decodes off the message thread).
    editor->loadProject(project);

    // Import the audio file AFTER the (now asynchronous) load installs the
    // project - otherwise the parse callback would overwrite the imported clip.
    MainComponent* ed = editor.get();
    juce::File fileToImport = audioFile;
    editor->setAfterLoadAction([ed, fileToImport]() {
        ed->importAudioFile(fileToImport);
    });

    // Give focus to editor
    editor->grabKeyboardFocus();
}

void ViewManager::captureAndPersistHomeBounds() {
    if (currentView == View::Home) {
        if (auto* window = findParentComponentOfClass<juce::DocumentWindow>()) {
            homeWindowBounds = window->getBounds();
            hasHomeBounds = true;
        }
    }
    persistHomeSize();
}

void ViewManager::persistHomeSize() {
    if (!hasHomeBounds || !homeScreen) return;
    homeScreen->setSavedWindowSize(homeWindowBounds.getWidth(), homeWindowBounds.getHeight());
}

void ViewManager::startAsyncSaveOfCurrentProject() {
    if (!activeProject || !editor) return;

    // If the project is still loading, the editor doesn't hold its data yet -
    // saving now would overwrite the on-disk project with stale/empty state.
    // The on-disk file is already correct, so just skip the save.
    if (!editor->isProjectShellReady()) return;

    auto& pm = ProjectManager::getInstance();

    // (0) Assign/de-dupe clip audio ids on the live tracks so the snapshot below
    //     carries stable ids that match the binary sidecar files the worker writes.
    editor->ensureClipAudioIds();

    // (1) Capture editor colors into the project snapshot.
    Project projectCopy = *activeProject;
    editor->applyColorsToProject(projectCopy);

    // (2) Cheap duration walk so the home card can show fresh stats without
    //     waiting on serialization.
    double maxDuration = ProjectManager::computeMaxDurationFromTracks(editor->getTracksRef());

    // (3) Update cached metadata (also writes the small .metadata.json sidecar
    //     so the home-screen card reflects fresh BPM/track count immediately).
    pm.updateCachedMetadataAfterSave(projectCopy, editor->getTracksRef(),
                                      editor->getBpm(),
                                      editor->getTimeSignatureNumerator(),
                                      editor->getTimeSignatureDenominator(),
                                      maxDuration);

    // (4) Snapshot tracks (deep copy of vector<TrackInfo> incl. audio data).
    //     Memcpy-bound; orders of magnitude cheaper than base64-encoding.
    std::vector<TrackInfo> tracksCopy = editor->getTracksRef();

    // (5) Capture thumbnail on the message thread (JUCE rendering must run on UI thread).
    juce::Image thumb = editor->captureScreenshot(200, 100);

    // (5b) Push the freshly captured image straight to the home card so it
    //      updates the instant we leave - no waiting on the background save to
    //      serialize all audio and write the PNG to disk.
    if (homeScreen && thumb.isValid())
        homeScreen->updateCardThumbnail(activeProject->projectFolder, thumb);

    // (6) Hand off everything else - JSON serialize, base64 encode, project.sonora
    //     write, thumbnail PNG encode/write, metadata sidecar write - to the worker.
    ProjectManager::PendingFullSave job;
    job.project              = std::move(projectCopy);
    job.tracks               = std::move(tracksCopy);
    job.playheadPosition     = editor->getPlayheadPosition();
    job.bpm                  = editor->getBpm();
    job.timeSignatureNum     = editor->getTimeSignatureNumerator();
    job.timeSignatureDenom   = editor->getTimeSignatureDenominator();
    job.thumbnail            = thumb;
    pm.enqueueFullAsyncSave(std::move(job));
}

void ViewManager::quickSaveOnQuit() {
    if (!activeProject || !editor) return;

    // Still loading - editor doesn't hold the project's data yet; the on-disk
    // file is correct, so skip the save rather than clobber it.
    if (!editor->isProjectShellReady()) return;

    // Cancel + join any in-flight decode so serialization doesn't race the
    // decode thread mutating clips.
    editor->prepareForNavigation();

    auto& pm = ProjectManager::getInstance();

    // Stable/unique clip ids, then write clip audio to binary sidecar files
    // (inline - process is about to exit) before the JSON that references them.
    editor->ensureClipAudioIds();

    Project projectCopy = *activeProject;
    editor->applyColorsToProject(projectCopy);

    ProjectManager::writeClipAudioFiles(projectCopy.projectFolder, editor->getTracksRef());

    double maxDuration = 0.0;
    juce::String json = pm.serializeProjectToJson(
        editor->getTracksRef(), editor->getPlayheadPosition(), editor->getBpm(),
        editor->getTimeSignatureNumerator(), editor->getTimeSignatureDenominator(),
        maxDuration);

    // Quit fast path: when this exact JSON is what our last completed save wrote
    // (content hash + on-disk size/mtime check) the project is provably unchanged —
    // skip the inline JSON write and the thumbnail capture. Any doubt -> full write.
    // The sidecar writes above already skip unchanged files via their own ledger.
    const bool jsonUnchanged =
        ProjectManager::projectJsonUnchanged(projectCopy.projectFile, json);

    if (!jsonUnchanged) {
        // Inline write - process is about to exit, no background worker is safe.
        if (projectCopy.projectFile.replaceWithText(json))
            ProjectManager::noteProjectJsonWritten(projectCopy.projectFile, json);
    }

    // Metadata is never skipped (cheap, and the home screen reads it).
    pm.updateCachedMetadataAfterSave(projectCopy, editor->getTracksRef(),
                                      editor->getBpm(),
                                      editor->getTimeSignatureNumerator(),
                                      editor->getTimeSignatureDenominator(),
                                      maxDuration);
    projectCopy.saveMetadata();

    // Capture and write thumbnail inline (fast after Section 2 change ~30-50 ms).
    if (!jsonUnchanged) {
        juce::Image thumb = editor->captureScreenshot(200, 100);
        if (thumb.isValid()) {
            projectCopy.thumbnailFile.deleteFile();
            juce::PNGImageFormat pngFormat;
            juce::FileOutputStream stream(projectCopy.thumbnailFile);
            if (stream.openedOk()) {
                pngFormat.writeImageToStream(thumb, stream);
                stream.flush();
            }
        }
    }
}

void ViewManager::toggleSettings() {
    if (currentView == View::Editor && editor) {
        editor->toggleSettingsPanel();
    }
    // Home screen settings could be added later
}

void ViewManager::toggleShortcuts() {
    if (currentView == View::Editor && editor) {
        editor->toggleShortcutsPanel();
    }
    // Home screen help could be added later
}

bool ViewManager::handleCloseRequest() {
    if (currentView == View::Home) {
        // On home screen - allow app to quit
        return true;
    }

    // On editor view - stop activity and navigate back to home
    if (editor) {
        editor->prepareForNavigation();
    }
    showHomeScreen();
    return false;  // Don't quit, navigated home instead
}
