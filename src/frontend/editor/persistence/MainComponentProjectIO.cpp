#include "editor/core/MainComponent.h"
#include "app/ViewManager.h"
#include "project/ProjectManager.h"
#include "common/ColorPalette.h"
#include "common/TitleLogo.h"
#include "editor/effects/FLStudioEffectsDialog.h"
#include "fx/effects/ReverbEffect.h"
#include "fx/effects/DelayEffect.h"
#include "fx/effects/PitchShiftEffect.h"
#include "fx/effects/CompressorEffect.h"
#include "fx/effects/EqualizerEffect.h"
#include "fx/effects/ChorusEffect.h"
#include "fx/effects/DistortionEffect.h"
#include "fx/effects/FilterEffect.h"
#include "fx/effects/LimiterEffect.h"
#include "fx/effects/NoiseGateEffect.h"
#include "fx/CppFxChain.h"
#include <signalsmith-stretch.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include <portaudio.h>
#include <algorithm>
#include <cmath>
#include <iomanip>
#include <sstream>
#include <functional>
#include "editor/internal/EditorColors.h"
#include "editor/internal/AudioMath.h"
#include "editor/internal/FadeGeometry.h"
#include "editor/internal/FxNames.h"
#include "editor/internal/DAWLookAndFeel.h"

void MainComponent::onSaveProject() {
    if (recording || playing) return;
    
    auto chooser = std::make_shared<juce::FileChooser>("Save Project",
                              juce::File::getSpecialLocation(juce::File::userDocumentsDirectory).getChildFile("project.sonora"),
                              "*.sonora");
    
    chooser->launchAsync(juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles,
        [this, chooser](const juce::FileChooser& fc) {
            if (fc.getResults().isEmpty()) return;
            
            juce::File file = fc.getResult();

            // Serialize via the shared ProjectManager path so this File-menu save captures
            // the exact same state as auto-save: trim offset (visibleOffset/Length), the full
            // originalData, per-clip tempo, key, normalize and effects. The old hand-rolled
            // loop here saved only clip.data and silently dropped trims/tempo/key on reload.
            double maxDur = 0.0;
            juce::String json = ProjectManager::getInstance().serializeProjectToJson(
                tracks, playheadPosition, bpm,
                timeSignatureNumerator, timeSignatureDenominator, maxDur);

            file.deleteFile();
            file.replaceWithText(json);

            statusLabel->setText("Saved: " + file.getFileName(), juce::dontSendNotification);
            statusLabel->setColour(juce::Label::textColourId, customAccentColor);
        });
}

void MainComponent::onLoadProject() {
    if (recording || playing) return;
    
    auto chooser = std::make_shared<juce::FileChooser>("Load Project",
                              juce::File::getSpecialLocation(juce::File::userDocumentsDirectory),
                              "*.sonora");
    
    chooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
        [this, chooser](const juce::FileChooser& fc) {
            if (fc.getResults().isEmpty()) return;
            
            juce::File file = fc.getResult();

            // Route the File-menu open through the SAME loader the project list uses
            // (loadProject -> loadProjectMetadataOnly + decodeClipAudio), instead of a second
            // hand-rolled parser. loadProjectMetadataOnly only reads Project::projectFile, so
            // a lightweight temporary Project pointing at the chosen file is enough. This
            // restores trims (visibleOffset/visibleLength -> dataSrcOffset), the full
            // originalData, per-clip tempo, key and normalize state — all of which the old
            // inline parser silently dropped. loadProject handles invalid files, UI rebuild,
            // background audio decode and status messaging itself.
            Project temp;
            temp.name = file.getFileNameWithoutExtension().toStdString();
            temp.projectFile = file;
            loadProject(temp);
        });
}

// Project management methods (for ViewManager integration)
void MainComponent::prepareForNavigation() {
    // Cancel any in-flight background audio decode and wait for it to exit
    // - serializing the project on the way home must not race with the
    // decode thread mutating clips.
    joinAudioLoadThread();
    // Invalidate any project.sonora parse still in flight so its callback won't
    // rebuild this (now hidden) editor or start a decode after we've left.
    ++loadGeneration;
    audioLoading.store(false);
    setTransportEnabled(true);

    if (recording) {
        onRecordClick(); // Toggle off
    }
    if (playing) {
        onPlayClick(); // Toggle off
    }
}

void MainComponent::joinAudioLoadThread() {
    loadCancelled.store(true);
    if (audioLoadThread.joinable()) {
        audioLoadThread.join();
    }
}

void MainComponent::onBackClick() {
    if (viewManager) {
        prepareForNavigation();
        // ViewManager will auto-save before switching
        viewManager->showHomeScreen();
    }
}

void MainComponent::loadProject(const Project& project) {
    // ---- Phase A: msg-thread setup (fast) ----
    if (recording) {
        onRecordClick();
    }
    if (playing) {
        onPlayClick();
    }

    // Cancel any prior in-flight decode and wait for the thread to exit
    // before we mutate tracks. Decode loop checks loadCancelled between clips.
    joinAudioLoadThread();
    loadCancelled.store(false);
    afterLoadAction = nullptr;
    projectShellReady.store(false);

    // A newer load supersedes any project.sonora parse still in flight.
    const int myGeneration = ++loadGeneration;

    currentProjectName = project.name;

    // ---- Instant path: project was preloaded into the decoded-audio cache while
    //      the home screen was up. Build + reveal the full editor SYNCHRONOUSLY in
    //      this same click handler, so no empty/"Loading" frame is ever painted. ----
    {
        auto cached = std::make_shared<LoadedProjectData>();
        if (ProjectManager::getInstance().getCachedProjectAudio(
                project.projectFolder, cached->tracks, cached->playheadPosition,
                cached->bpm, cached->timeSignatureNum, cached->timeSignatureDenom)) {
            onProjectMetadataParsed(project, cached, true);
            return;
        }
    }

    // Block transport and clear the current contents, showing a single "Loading…"
    // state - NOT empty track lanes that then fill in piecemeal. The fully
    // populated editor (lanes + waveforms) appears all at once when ready.
    setTransportEnabled(false);
    audioLoading.store(true);
    tracks.clear();
    mixerTracks.clear();
    trackLanes.clear();
    trackControlPanels.clear();
    updateTrackLanes();
    updateTrackContainerSize();
    resized();

    if (titleLabel) {
        titleLabel->setText("SONORA", juce::dontSendNotification);
    }
    statusLabel->setText("Loading\xe2\x80\xa6", juce::dontSendNotification);
    statusLabel->setColour(juce::Label::textColourId, DAWColors::textDim);

    // ---- Background: parse project.sonora AND decode ALL clip audio (binary
    //      sidecar reads, or legacy base64) into a LOCAL structure, in parallel.
    //      No UI / member access here, so nothing races with painting. The fully
    //      decoded result is installed + revealed in one shot below. ----
    Project projectCopy = project;
    std::weak_ptr<bool> weakAlive = loadAliveFlag;
    audioLoadThread = std::thread([this, projectCopy, myGeneration, weakAlive]() {
        auto& pm = ProjectManager::getInstance();
        auto loaded = std::make_shared<LoadedProjectData>();
        bool ok = pm.loadProjectMetadataOnly(
            projectCopy, loaded->tracks, loaded->playheadPosition, loaded->bpm,
            loaded->timeSignatureNum, loaded->timeSignatureDenom);

        if (ok && !loadCancelled.load()) {
            // Flatten every clip into one work list so N worker threads pull from a
            // shared queue (keeps all cores busy). decodeClipAudio only touches the
            // clip passed to it, so decoding distinct clips concurrently is safe. Each
            // item carries its track's instrument name: decode also promotes the cached
            // instrument audio and finalizes the stretch/wet/display caches (all keyed
            // on the final, possibly promoted, data), so clips come out of this pass in
            // their steady state and nothing re-renders after the editor reveals.
            std::vector<std::pair<AudioClip*, const std::string*>> clipList;
            for (auto& track : loaded->tracks)
                for (auto& clip : track.clips)
                    clipList.push_back({ &clip, &track.instrumentName });

            if (!clipList.empty()) {
                std::atomic<size_t> nextClip { 0 };
                const unsigned int hw =
                    static_cast<unsigned int>(std::max(1, juce::SystemStats::getNumCpus()));
                const unsigned int workerCount =
                    std::min<unsigned int>(hw, static_cast<unsigned int>(clipList.size()));

                auto decodeLoop = [this, &pm, &nextClip, &clipList]() {
                    for (;;) {
                        if (loadCancelled.load()) return;
                        size_t i = nextClip.fetch_add(1);
                        if (i >= clipList.size()) return;
                        pm.decodeClipAudio(*clipList[i].first, *clipList[i].second);
                    }
                };

                std::vector<std::thread> workers;
                for (unsigned int w = 1; w < workerCount; ++w) workers.emplace_back(decodeLoop);
                decodeLoop();  // this thread is also a worker
                for (auto& th : workers) th.join();
            }

            // Populate the cache so the NEXT open of this project is instant.
            if (!loadCancelled.load())
                pm.putCachedProjectAudio(projectCopy.projectFolder, loaded->tracks,
                                         loaded->playheadPosition, loaded->bpm,
                                         loaded->timeSignatureNum, loaded->timeSignatureDenom);
        }

        juce::MessageManager::callAsync([this, projectCopy, loaded, ok, myGeneration, weakAlive]() {
            if (weakAlive.expired()) return;             // MainComponent destroyed
            if (myGeneration != loadGeneration) return;  // a newer load started
            onProjectMetadataParsed(projectCopy, loaded, ok);
        });
    });
}

void MainComponent::onProjectMetadataParsed(const Project& project,
                                            std::shared_ptr<LoadedProjectData> loaded,
                                            bool ok) {
    // ---- Phase A2: apply parsed structure + build UI shell (message thread) ----
    if (!ok) {
        statusLabel->setText("Failed to load project", juce::dontSendNotification);
        statusLabel->setColour(juce::Label::textColourId, DAWColors::warning);
        if (titleLabel) {
            titleLabel->setText("SONORA", juce::dontSendNotification);
        }
        audioLoading.store(false);
        setTransportEnabled(true);
        return;
    }

    tracks = std::move(loaded->tracks);
    playheadPosition = loaded->playheadPosition;
    bpm = loaded->bpm;
    timeSignatureNumerator = loaded->timeSignatureNum;
    timeSignatureDenominator = loaded->timeSignatureDenom;

    if (bpmControl) {
        bpmControl->setBpm(bpm);
    }
    player.setBPM(bpm);

    // Color migration (unchanged from prior logic).
    juce::Colour accentToUse = project.accentColor;
    juce::Colour playheadToUse = project.playheadColor;
    bool accentInPalette = false;
    for (const auto& c : SonoraColors::accentPalette) {
        if (c == accentToUse) { accentInPalette = true; break; }
    }
    if (!accentInPalette) accentToUse = SonoraColors::defaultAccent;
    bool playheadInPalette = false;
    for (const auto& c : SonoraColors::accentPalette) {
        if (c == playheadToUse) { playheadInPalette = true; break; }
    }
    if (!playheadInPalette) playheadToUse = SonoraColors::defaultPlayhead;
    setAccentColor(accentToUse);
    setPlayheadColor(playheadToUse);

    // If no tracks loaded, create default empty tracks.
    if (tracks.empty()) {
        for (int i = 0; i < 7; i++) {
            TrackInfo newTrack;
            newTrack.name = "Track " + std::to_string(i + 1);
            newTrack.muted = false;
            newTrack.solo = false;
            newTrack.volume = 1.0f;
            newTrack.color = DAWColors::waveform;
            newTrack.mixerTrackIndex = i;
            tracks.push_back(newTrack);
        }
    }

    mixerTracks.clear();
    for (size_t i = 0; i < tracks.size(); i++) {
        MixerTrack mixerTrack;
        mixerTrack.name = "Mixer " + std::to_string(i + 1);
        mixerTrack.volume = tracks[i].volume;
        mixerTrack.muted = tracks[i].muted;
        mixerTrack.solo = tracks[i].solo;
        mixerTrack.color = tracks[i].color;
        mixerTracks.push_back(mixerTrack);
        tracks[i].mixerTrackIndex = i;
    }

    selectedTrackIndex = 0;
    selectedClipIndex = -1;

    // A project load replaces every clip wholesale; cancel any pending live-preview
    // render so a late result can't land on a freshly-loaded clip.
    if (previewProcessor) previewProcessor->cancel();
    invalidatePreviewBaseMix();

    undoStack.clear();
    redoStack.clear();

    trackLanes.clear();
    trackControlPanels.clear();
    updateTrackLanes();
    updateTrackContainerSize();
    resized();

    if (titleLabel) {
        titleLabel->setText("SONORA", juce::dontSendNotification);
    }

    // The editor now holds this project's data; a save-on-leave is safe again.
    projectShellReady.store(true);

    // All clip audio was already decoded on the background thread before this
    // install, so finish (build player buffers + effects) and reveal the fully
    // populated editor in one shot - no empty lanes, no piecemeal waveform fill.
    finishProjectLoad();
    statusLabel->setText("Opened: " + juce::String(project.name),
                         juce::dontSendNotification);
    statusLabel->setColour(juce::Label::textColourId, getAccentColor());
    runAfterLoadAction();

    // Self-heal the note-audition disk cache for everything this project can note-edit
    // (covers projects converted before the cache existed). Deferred + disk-only: with a
    // warm cache this is just file stats; misses bake quietly on the dedicated worker so
    // the first "Notes" open is already instant. Nothing is pulled into memory here.
    {
        juce::Component::SafePointer<MainComponent> safeThis(this);
        juce::Timer::callAfterDelay(1500, [safeThis] {
            if (safeThis == nullptr) return;
            for (size_t t = 0; t < safeThis->tracks.size(); ++t)
                for (size_t c = 0; c < safeThis->tracks[t].clips.size(); ++c)
                    if (safeThis->tracks[t].clips[c].hasDetectedNotes())
                        safeThis->ensureNoteBankForClip(t, static_cast<int>(c),
                                                        /*loadIntoMemory*/ false);
        });
    }
}

void MainComponent::runAfterLoadAction() {
    if (afterLoadAction) {
        auto fn = std::move(afterLoadAction);
        afterLoadAction = nullptr;
        fn();
    }
}

void MainComponent::finishProjectLoad() {
    // ---- Phase C: post-decode, message-thread player/effect setup ----
    player.clearTracks();
    playbackTrackMapping.clear();
    for (size_t i = 0; i < tracks.size(); i++) {
        auto rendered = tracks[i].renderToBuffer();
        if (!rendered.empty()) {
            size_t playerTrackIndex = player.addTrack(rendered);
            playbackTrackMapping[i] = playerTrackIndex;
        }
    }

    for (size_t trackIdx = 0; trackIdx < tracks.size(); trackIdx++) {
        for (size_t clipIdx = 0; clipIdx < tracks[trackIdx].clips.size(); clipIdx++) {
            rebuildPlayerEffects(trackIdx, clipIdx);
        }
    }

    // Restore any converted clip whose full-take cache (instrumentData) was lost on reload —
    // notably CUT fragments, whose .inst.f32 isn't always persisted. Such a clip shows its
    // instrument window (clip.data) but has empty instrumentData, so a cut/expand would fall
    // back to the raw voice. Re-render it so the instrument + octave + per-note edits come back
    // and the cache repopulates (and then persists on the next save). Gated on having detected
    // notes (i.e. it WAS analyzed/converted) so a never-converted raw clip is left alone; a
    // properly cached clip returns false from clipNeedsConversion and is skipped (no Python run).
    for (size_t t = 0; t < tracks.size(); ++t) {
        for (size_t c = 0; c < tracks[t].clips.size(); ++c) {
            auto& clip = tracks[t].clips[c];
            if (clip.isFxClip || !clip.hasOriginalState()) continue;
            if (clip.instrumentData.empty() && clip.hasDetectedNotes()
                && clipNeedsConversion(t, clip))
                processClipForInstrument(t, c);
        }
    }

    audioLoading.store(false);
    setTransportEnabled(true);
    updateTrackLanes();
}

void MainComponent::scheduleProjectAutoSave() {
    // No ViewManager == standalone usage, nothing to persist to.
    if (viewManager == nullptr) return;

    auto& pm = ProjectManager::getInstance();

    // Resolve the project to save. Prefer the live activeProject (user still
    // in the editor). Fall back to the cached list by name so completions
    // arriving after the user navigated home still reach disk.
    Project projectCopy;
    if (auto* active = viewManager->getActiveProject()) {
        projectCopy = *active;
    } else if (const Project* cached = pm.findProjectByName(currentProjectName)) {
        projectCopy = *cached;
    } else {
        return;  // Project no longer tracked - skip.
    }

    // Debounce: if a save for this folder is already running, skip. The
    // in-flight save serialized the latest state at submit time; if newer
    // conversions complete, each one re-enters this function and will
    // schedule again once the prior save drains.
    if (pm.hasPendingSaveFor(projectCopy.projectFolder)) return;

    applyColorsToProject(projectCopy);

    double maxDuration = ProjectManager::computeMaxDurationFromTracks(tracks);

    pm.updateCachedMetadataAfterSave(projectCopy, tracks, bpm,
                                     timeSignatureNumerator,
                                     timeSignatureDenominator,
                                     maxDuration);

    // Assign/de-dupe clip audio ids on the live tracks so the snapshot's ids are
    // stable and match the binary files the worker writes.
    ensureClipAudioIds();

    // Deep-copy tracks so the worker can serialize without racing further
    // edits or follow-up conversion completions.
    std::vector<TrackInfo> tracksCopy = tracks;

    ProjectManager::PendingFullSave job;
    job.project              = std::move(projectCopy);
    job.tracks               = std::move(tracksCopy);
    job.playheadPosition     = playheadPosition;
    job.bpm                  = bpm;
    job.timeSignatureNum     = timeSignatureNumerator;
    job.timeSignatureDenom   = timeSignatureDenominator;
    // No thumbnail update for conversion-triggered saves - the visible state
    // didn't change in a way worth re-rendering.
    pm.enqueueFullAsyncSave(std::move(job));
}

void MainComponent::saveCurrentProject(Project& project) {
    // Update project colors with current editor colors
    project.accentColor = customAccentColor;
    project.playheadColor = customPlayheadColor;

    // Stable/unique clip audio ids before the (binary-writing) save.
    ensureClipAudioIds();

    // Save project data using ProjectManager
    ProjectManager::getInstance().saveProjectData(project, tracks, playheadPosition,
                                                   bpm, timeSignatureNumerator, timeSignatureDenominator);

    // Also save metadata with colors
    project.saveMetadata();
}

void MainComponent::ensureClipAudioIds() {
    ProjectManager::ensureClipAudioIds(tracks);
}

void MainComponent::applyColorsToProject(Project& project) const {
    project.accentColor = customAccentColor;
    project.playheadColor = customPlayheadColor;
}

void MainComponent::setTransportEnabled(bool enabled) {
    if (recordButton) recordButton->setEnabled(enabled);
    if (playButton)   playButton->setEnabled(enabled);
}

juce::Image MainComponent::captureScreenshot(int width, int height) {
    if (getWidth() <= 0 || getHeight() <= 0 || width <= 0 || height <= 0)
        return {};

    // Render directly into a thumbnail-sized image with a downscaling transform.
    // Skips the full-resolution intermediate buffer (~5 MB at 1400x900) and the
    // expensive highResamplingQuality rescale pass.
    juce::Image thumb(juce::Image::ARGB, width, height, true);
    juce::Graphics g(thumb);
    g.addTransform(juce::AffineTransform::scale(
        static_cast<float>(width)  / static_cast<float>(getWidth()),
        static_cast<float>(height) / static_cast<float>(getHeight())));
    paintEntireComponent(g, true);
    return thumb;
}
