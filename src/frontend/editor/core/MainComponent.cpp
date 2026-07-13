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



// MainComponent implementation
MainComponent::MainComponent(ViewManager* vm)
    : viewManager(vm), recording(false), playing(false), selectedTrackIndex(-1) {

    // Enable keyboard focus so we can receive keyboard shortcuts
    setWantsKeyboardFocus(true);

    // Set up a file logger if none is currently active so [ConvDiag] traces
    // and other juce::Logger writes land in a known file we can tail.
    if (juce::Logger::getCurrentLogger() == nullptr) {
        static std::unique_ptr<juce::FileLogger> sLogger(juce::FileLogger::createDefaultAppLogger(
            "Sonora", "Sonora.log", "Sonora session start"));
        juce::Logger::setCurrentLogger(sLogger.get());
        juce::Logger::writeToLog("[Sonora] log path = " + sLogger->getLogFile().getFullPathName());
    }

    // Initialize PortAudio once for both recorder and player.
    // requestMicrophonePermission may have already done it; skip the redundant
    // init in that case (Pa_Initialize is refcounted but the prior code
    // explicitly called Pa_Terminate, paying the init cost twice).
    if (!AudioRecorder::wasPortAudioPreInitialized()) {
        PaError err = Pa_Initialize();
        if (err != paNoError) {
            juce::NativeMessageBox::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon, "Error",
                "Failed to initialize PortAudio: " + juce::String(Pa_GetErrorText(err)));
            return;
        }
    }

    if (!recorder.initialize()) {
        juce::NativeMessageBox::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon, "Error", "Failed to initialize audio recorder");
        return;
    }

    if (!player.initialize()) {
        juce::NativeMessageBox::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon, "Error", "Failed to initialize audio player");
        return;
    }
    
    // Initialize with 7 empty tracks only if not using ViewManager
    // (ViewManager will call loadProject() to populate tracks)
    if (viewManager == nullptr) {
        for (int i = 0; i < 7; i++) {
            TrackInfo newTrack;
            newTrack.name = "Track " + std::to_string(i + 1);
            newTrack.muted = false;
            newTrack.solo = false;
            newTrack.volume = 1.0f;
            newTrack.color = DAWColors::waveform;
            newTrack.mixerTrackIndex = i;  // Link to corresponding mixer track
            tracks.push_back(newTrack);

            // Create corresponding mixer track
            MixerTrack mixerTrack;
            mixerTrack.name = "Mixer " + std::to_string(i + 1);
            mixerTrack.volume = 1.0f;
            mixerTrack.muted = false;
            mixerTrack.solo = false;
            mixerTrack.color = DAWColors::waveform;
            mixerTracks.push_back(mixerTrack);
        }
        selectedTrackIndex = 0; // Select first track by default
    }

    // Dedicated worker for note-audition bank renders: bakes run CONCURRENTLY with real
    // conversions (own thread + own Python process) instead of queueing behind them on
    // instrumentProcessor — that serial queue is why the note editor used to open 2-3 s
    // before its real notes existed. Completed notes are merged into the live bank and
    // persisted to the disk cache, making them permanent (see ensureNoteBank).
    noteBankProcessor = std::make_unique<VoiceToInstrumentProcessor>();
    noteBankProcessor->onJobComplete = [this](uint64_t clipId,
                                              std::vector<float> result, std::string error,
                                              std::string, int, std::string,
                                              std::vector<VoiceToInstrumentProcessor::NoteData>,
                                              bool, bool) {
        auto it = noteBankPendingJobs.find(clipId);
        if (it == noteBankPendingJobs.end()) return;
        const std::string instrument = std::move(it->second.first);
        const std::vector<int> pitches = std::move(it->second.second);
        noteBankPendingJobs.erase(it);
        if (!error.empty() || result.empty()) return;  // dropped; the next ensure retries

        auto slices = std::make_shared<std::map<int, std::vector<float>>>(
            sliceNoteBankResult(result, pitches));
        // Live bank first (a user may be mid-edit waiting on these exact pitches)...
        if (notePreviewBankInstrument == instrument) {
            for (const auto& kv : *slices) {
                auto seg = kv.second;
                applyNoteBankEdgeFades(seg);
                notePreviewBank[kv.first] = std::move(seg);
            }
        }
        // ...then persist the pre-fade slices off the message thread. From here on this
        // instrument+pitch is a pure disk read in every session — no render, no Python.
        juce::Thread::launch([instrument, slices] {
            for (const auto& kv : *slices) writeNoteBankFile(instrument, kv.first, kv.second);
        });
    };

    // Initialize voice-to-instrument processor
    instrumentProcessor = std::make_unique<VoiceToInstrumentProcessor>();
    instrumentProcessor->onJobComplete = [this](uint64_t clipId,
                                                std::vector<float> result, std::string error,
                                                std::string completedInstrument,
                                                int completedKeyRoot, std::string completedScale,
                                                std::vector<VoiceToInstrumentProcessor::NoteData> completedNotes,
                                                bool detectOnly, bool fromNotesRender) {
        // Already on message thread (posted via callAsync).
        if (clipId == 0) return;

        // Resolve the clip by stable id - it may have moved between tracks
        // (or to a different index within its track) while the Python
        // subprocess was running.
        size_t trackIdx = SIZE_MAX;
        size_t clipIdx = SIZE_MAX;
        for (size_t t = 0; t < tracks.size(); ++t) {
            for (size_t c = 0; c < tracks[t].clips.size(); ++c) {
                if (tracks[t].clips[c].clipId == clipId) {
                    trackIdx = t;
                    clipIdx = c;
                    break;
                }
            }
            if (trackIdx != SIZE_MAX) break;
        }
        if (trackIdx == SIZE_MAX) {
            // The clip was deleted or replaced (e.g. record-over) while this job
            // ran. We can't write the result anywhere, but we must re-evaluate
            // every track's overlay so an already-running, un-cancellable job
            // completing after its clip is gone can't leave a spinner stuck on.
            for (size_t t = 0; t < tracks.size(); ++t) refreshTrackOverlay(t);
            return;
        }

        // Detect-only: a lightweight analysis pass for the note editor. Populate the
        // clip's notes (no audio rendered) and refresh the open editor, then stop —
        // it must bypass the instrument stale-guard and the audio-swap path below.
        if (detectOnly) {
            auto& dclip = tracks[trackIdx].clips[clipIdx];
            if (error.empty())
                dclip.detectedNotes = notesFromPipeline(completedNotes);
            noteEditAnalyzing = false;
            // The clip's drag window just became known — pull its audition notes into memory
            // (disk hit in the common case; a cold cache starts the bake immediately).
            if (dclip.hasDetectedNotes())
                ensureNoteBankForClip(trackIdx, static_cast<int>(clipIdx));
            if (auto* wf = noteEditWaveform()) wf->repaint();
            refreshTrackOverlay(trackIdx);
            return;
        }

        // Stale-result guard: if the destination track's current instrument no
        // longer matches the instrument this job was queued for (user switched
        // instruments, or moved the clip to a track with a different instrument
        // and a fresher job is already inflight), drop the result. The "autotune"
        // pseudo-instrument is valid on a Voice track (raw-voice key change).
        const bool autotuneOnVoice = (completedInstrument == "autotune"
                                      && tracks[trackIdx].instrumentName == "Voice");
        if (tracks[trackIdx].instrumentName != completedInstrument && !autotuneOnVoice) {
            refreshTrackOverlay(trackIdx);
            return;
        }

        // Capture viewport scroll position before any rebuild that could resize
        // containers and let JUCE auto-clamp our Y. We unconditionally restore
        // it after updateTrackLanes() so a lower-track conversion completing
        // doesn't jerk the user back upward.
        const int savedScrollX = trackViewport.getViewPositionX();
        const int savedScrollY = trackViewport.getViewPositionY();

        auto& clip = tracks[trackIdx].clips[clipIdx];

        // An empty result with no error message is still a failure - we'd be
        // writing silence into the clip and silently corrupting it. Surface it.
        if (error.empty() && result.empty()) {
            error = "Conversion produced no audio";
        }

        if (error.empty() && !result.empty()) {
            // Per-note re-render guards (fromNotesRender only):
            if (fromNotesRender) {
                // Stale-guard: if the clip's notes changed since this render was queued
                // (an undo/redo restored older notes, or a newer edit superseded it), the
                // result no longer matches — drop it so it can't clobber the current state.
                if (!renderedNotesMatch(completedNotes, clip.detectedNotes,
                                        clip.totalNoteShiftSemis())) {
                    refreshTrackOverlay(trackIdx);
                    return;
                }
                // Keep the clip's OVERALL loudness across a single-note edit: the worker
                // normalized this render to a content-dependent level, which would re-scale
                // the whole clip (and shrink/grow its waveform) on every edit. Scale it to
                // match the existing render so only the edited note changes. ONLY for a real
                // same-instrument note edit — completedInstrument still equals the clip's
                // (not-yet-updated) convertedInstrument. A fresh CROSS-TRACK render (e.g. a
                // paste/move onto a Voice track = "autotune" vs the source/cleared
                // instrument) skips this and keeps the worker's standard level, so it's
                // never matched to the quiet raw voice.
                if (completedInstrument == clip.convertedInstrument && !clip.instrumentData.empty()) {
                    const float refRms = activeRms(clip.instrumentData);
                    const float newRms = activeRms(result);
                    if (refRms > 1.0e-6f && newRms > 1.0e-6f) {
                        const float scale = refRms / newRms;
                        for (float& s : result) s = juce::jlimit(-1.0f, 1.0f, s * scale);
                    }
                }
            }

            clip.instrumentData = std::move(result);
            // Keep the trim window so a chopped clip stays chopped once the
            // async conversion lands (the converted audio is length-aligned
            // with originalData).
            clip.resourceDataKeepingTrim(clip.instrumentData);
            clip.convertedInstrument = completedInstrument;
            // Record the key this cache was built with so we only re-convert when
            // the user explicitly changes the clip's key (see clipNeedsConversion).
            clip.convertedKeyRoot = completedKeyRoot;
            clip.convertedScale = completedScale.empty() ? juce::String("major")
                                                         : juce::String(completedScale);
            clip.instrumentProcessingState = AudioClip::InstrumentProcessingState::Done;

            // Per-note editor bookkeeping. A render from an explicit edited note list
            // already matches clip.detectedNotes (don't disturb it). A re-detection
            // (first convert, key change, instrument switch) refreshes the note list;
            // any prior user pitch edits are re-applied by onset match so they survive
            // a key change — and if any did, the just-rendered audio doesn't reflect
            // them yet, so re-render once from the merged notes.
            if (!fromNotesRender) {
                const std::vector<AudioClip::DetectedNote> priorEdits = [&clip] {
                    std::vector<AudioClip::DetectedNote> v;
                    for (const auto& n : clip.detectedNotes) if (n.edited) v.push_back(n);
                    return v;
                }();
                clip.detectedNotes = notesFromPipeline(completedNotes);
                const bool reapplied = reapplyEditsByOnset(clip.detectedNotes, priorEdits);
                // A global octave/semitone shift must also survive re-detection: this render
                // came from a fresh detection (no shift), so re-render once more from the notes
                // (which re-applies the shift) whenever edits OR a shift are present.
                if (reapplied || clip.totalNoteShiftSemis() != 0) {
                    // Bake the surviving edits/shift into audio (a second, notes-render pass).
                    queueNoteEditRender(trackIdx, static_cast<int>(clipIdx));
                }
            }

            // Top up the audition bank now that the clip's detected notes (= its exact drag
            // window) are known. Bake-on-convert already started this render when the job was
            // QUEUED, so this is normally a cheap no-op / gap-catcher for edge pitches.
            if (!isNoteEditing() && clip.hasDetectedNotes())
                ensureNoteBankForClip(trackIdx, static_cast<int>(clipIdx));

            // The clip's dry audio just changed (new instrument render, same length as
            // the voice it replaced), which invalidates the cached HQ time-stretch AND
            // the FX wet render, and drops the loudness bake (normalization lives in
            // clip.data, which we just replaced). Rebuild the stretch (if tempo-changed),
            // re-bake the normalize (if it was on), then re-render the effect chain on
            // top — so a key/scale change keeps the clip's tempo + normalization + effects.
            // The user's manual per-clip volume is intentionally preserved across the swap.
            reapplyClipPostProcessing(trackIdx, static_cast<int>(clipIdx));

            // Rebuild player for updated audio — ONLY this track (scoped), so a note-edit/key change
            // landing doesn't re-render every track on the message thread (the big lag spike). The
            // per-clip stretch/FX were already re-queued by reapplyClipPostProcessing above.
            rebuildPlayerTrackInPlace(trackIdx);
            updateTrackLanes();
            trackViewport.setViewPosition(savedScrollX, savedScrollY);
            controlsViewport.setViewPosition(0, savedScrollY);

            // The clip's sound changed -> refresh the key suggestion if shown.
            // (FX render, if any, also triggers this; the detector coalesces.)
            if (effectsPanel) effectsPanel->refreshSuggestionFor(clip.clipId);

            statusLabel->setText("Processed: " + juce::String(tracks[trackIdx].instrumentName),
                                juce::dontSendNotification);
            statusLabel->setColour(juce::Label::textColourId, getAccentColor());

            // Persist the converted audio immediately so reopening this
            // project doesn't kick off a fresh conversion pass.
            scheduleProjectAutoSave();
        } else {
            clip.instrumentProcessingState = AudioClip::InstrumentProcessingState::Error;
            statusLabel->setText("Instrument error: " + juce::String(error),
                                juce::dontSendNotification);
            statusLabel->setColour(juce::Label::textColourId, DAWColors::warning);
        }

        // Re-evaluate the overlay: hide it once every clip on this track is done.
        refreshTrackOverlay(trackIdx);
    };

    // Initialize the per-clip effects renderer (pedalboard subprocess). When a
    // render finishes we store the stereo wet on the clip (by stable id) and
    // refresh playback so the effect becomes audible.
    effectProcessor = std::make_unique<EffectRenderProcessor>();
    effectProcessor->onJobComplete = [this](uint64_t clipId, uint64_t fxKey,
                                            StereoBuffer result, std::string error,
                                            bool fullSource, uint64_t fullFp) {
        if (clipId == 0) return;

        AudioClip* clip = nullptr;
        size_t clipTrackIdx = SIZE_MAX;
        for (size_t t = 0; t < tracks.size() && clip == nullptr; ++t) {
            for (auto& c : tracks[t].clips) {
                if (c.clipId == clipId) { clip = &c; clipTrackIdx = t; break; }
            }
        }
        if (clip == nullptr) return;  // clip deleted while rendering

        // On failure (or no pipeline), leave the clip dry — never crash playback.
        if (!error.empty() || result.empty()) {
            juce::Logger::writeToLog("[EffectRender] clip " + juce::String((juce::int64)clipId) +
                                     " render failed: " + juce::String(error));
            return;
        }

        if (fullSource) {
            // Full-take render -> cache it (fxSrc*) and window the visible wet from it, so
            // extend/trim/cut later re-window with no re-render. The stale guard uses the
            // FULL-TAKE identity, so a trim/extend that changed only the window (not the
            // take or effects) does NOT drop the result.
            const std::vector<float>& full = clipExtendableSource(*clip, clipTrackIdx);
            if (result.left.size() != full.size()
                || fullFp != AudioClip::fingerprintOf(full)
                || fxKey != clip->fxKey(fullFp)) {
                juce::Logger::writeToLog("[FXDiag] onComplete clip=" + juce::String((juce::int64)clipId) +
                                         " STALE-DROP full-take");
                return;
            }
            clip->fxSrcLeft  = std::move(result.left);
            clip->fxSrcRight = std::move(result.right);
            clip->fxSrcKey   = clip->fxKey(fullFp);
            // Full-take display (light kPreviewBudget render); windowed into fxDisplay below.
            {
                std::vector<float> disp = cppfx::renderDisplayMono(
                    full, clip->effectsJson().toStdString(), 44100);
                if (disp.size() == full.size()) {
                    clip->fxSrcDisplay = std::move(disp);
                } else {
                    const size_t n = clip->fxSrcLeft.size();
                    clip->fxSrcDisplay.resize(n);
                    for (size_t i = 0; i < n; ++i)
                        clip->fxSrcDisplay[i] = 0.5f * (clip->fxSrcLeft[i] + clip->fxSrcRight[i]);
                }
            }
            // Window the visible wet/display to the clip's CURRENT view (handles a trim
            // that landed while the take rendered). Sets fxRenderedKey current.
            clip->windowFxFromSrc(clip->dataSrcOffset, static_cast<int>(clip->data.size()));
        } else {
            // Stale guard: the clip's audio/effects changed since this job was queued
            // (a fresher job is already inflight) — drop this now-stale wet render.
            if (fxKey != clip->fxKey()) {
                juce::Logger::writeToLog("[FXDiag] onComplete clip=" + juce::String((juce::int64)clipId) +
                                         " STALE-DROP jobKey=" + juce::String((juce::int64)fxKey) +
                                         " nowKey=" + juce::String((juce::int64)clip->fxKey()));
                return;
            }
            clip->fxLeft  = std::move(result.left);
            clip->fxRight = std::move(result.right);
            clip->fxRenderedKey = fxKey;
            clip->clearFxSrc();  // window-only render (stretched / no original): no full-take cache
        }
        // The HQ wet is now current; drop the transient live preview so
        // renderToBuffer/displayWaveform snap from preview to final quality.
        clip->clearFxPreview();
        // A clip's audio just changed -> the live-preview base mix (which may have
        // included this clip) is now stale; rebuild it on the next preview swap.
        invalidatePreviewBaseMix();
        juce::Logger::writeToLog("[FXDiag] onComplete clip=" + juce::String((juce::int64)clipId) +
                                 " APPLIED wet=" + juce::String((int)clip->fxLeft.size()) +
                                 " data=" + juce::String((int)clip->data.size()) +
                                 " playing=" + juce::String(playing ? 1 : 0));
        if (statusLabel) {
            statusLabel->setText(playing ? "Effects applied" : "Effects applied — press Play to hear",
                                 juce::dontSendNotification);
            statusLabel->setColour(juce::Label::textColourId, getAccentColor());
        }

        // Waveform display = the LIGHTER kPreviewBudget render (same path the live
        // preview uses), so the on-release swap from the preview to fxDisplay is shape-
        // identical (no shift) and heavy stacks stay light. The played/baked audio
        // (fxLeft/fxRight above) stays full kWeightedBudget quality. Fall back to the
        // full-res mono sum if the light render yields nothing unexpected.
        if (!fullSource) {
            // Window-render path: render the display on the same post-stretch buffer as the
            // wet so the shapes line up (render-length; == data at normal speed). The
            // full-take path already set fxDisplay via windowFxFromSrc above.
            std::vector<float> disp = cppfx::renderDisplayMono(
                clip->getPlaybackData(), clip->effectsJson().toStdString(), 44100);
            if (disp.size() == static_cast<size_t>(clip->getRenderLength())) {
                clip->fxDisplay = std::move(disp);
            } else {
                const size_t n = clip->fxLeft.size();
                clip->fxDisplay.resize(n);
                for (size_t i = 0; i < n; ++i)
                    clip->fxDisplay[i] = 0.5f * (clip->fxLeft[i] + clip->fxRight[i]);
            }
        }
        if (clipTrackIdx < trackLanes.size() && trackLanes[clipTrackIdx]) {
            if (auto* w = trackLanes[clipTrackIdx]->getWaveformComponent()) w->repaint();
        }

        // Swap in the wet audio for playback (only the affected track, and only
        // while playing — otherwise the next Play picks up the stored wet).
        if (playing || recording) {
            refreshPlayerTrackInPlace(clipTrackIdx);
        }

        // The clip's heard sound just changed -> refresh the key suggestion if the
        // effects panel is open on this clip.
        if (effectsPanel) effectsPanel->refreshSuggestionFor(clipId);

        // Persist the rendered wet immediately (mirrors the voice-to-instrument
        // completion) so the .fxl/.fxr sidecars land on disk and the preload
        // cache is refreshed. Without this the wet only reaches disk if a later
        // save happens to catch it, so the FIRST open re-renders the effect.
        // scheduleProjectAutoSave() falls back to findProjectByName when no
        // project is active, so a render that finishes after navigating home is
        // still persisted.
        scheduleProjectAutoSave();
    };

    // Destructive clip Normalize: cli_normalize.py measured the loudness and
    // returned a linear gain; bake it into the clip's audio (undoable) so the
    // waveform visibly rescales and it's instantly audible at any speed.
    effectProcessor->onNormalizeComplete = [this](uint64_t clipId, std::vector<float> audio,
                                                   double gainDb, bool changed, std::string error) {
        if (clipId == 0) return;

        AudioClip* clip = nullptr;
        size_t clipTrackIdx = SIZE_MAX;
        int clipIdx = -1;
        for (size_t t = 0; t < tracks.size() && clip == nullptr; ++t) {
            for (size_t c = 0; c < tracks[t].clips.size(); ++c) {
                if (tracks[t].clips[c].clipId == clipId) {
                    clip = &tracks[t].clips[c]; clipTrackIdx = t; clipIdx = static_cast<int>(c); break;
                }
            }
        }
        if (clip == nullptr) {  // clip deleted while measuring
            if (effectsPanel) effectsPanel->clearNormalizePending(clipId);
            return;
        }

        if (!error.empty()) {
            juce::Logger::writeToLog("[FXDiag] normalize clip=" + juce::String((juce::int64)clipId) +
                                     " FAILED: " + juce::String(error));
            if (statusLabel) {
                statusLabel->setText("Normalize failed: " + juce::String(error), juce::dontSendNotification);
                statusLabel->setColour(juce::Label::textColourId, DAWColors::warning);
            }
            if (effectsPanel) effectsPanel->refreshNormalizeButton(clipId);  // clears the loading state
            return;
        }

        if (!changed || audio.empty()) {
            // Already at target loudness: nothing to bake, nothing to revert, so
            // the button stays "Normalize" — just tell the user it's fine.
            if (statusLabel) {
                statusLabel->setText("Already at target loudness", juce::dontSendNotification);
                statusLabel->setColour(juce::Label::textColourId, getAccentColor());
            }
            if (effectsPanel) effectsPanel->refreshNormalizeButton(clipId);
            return;
        }

        saveUndoState("Normalize clip");
        clip->preNormalizeData = clip->data;    // stash so a second click can un-normalize
        clip->data = std::move(audio);          // bake the loudness-matched audio in
        clip->normalizedDataFP = clip->dataFingerprint();  // mark "applied" (self-clears if data changes)
        clip->invalidateSpeedBuffer();          // stretched cache must rebuild at new level
        clip->clearFx();                        // any wet render is now stale
        clip->clearFxPreview();                 // preview was rendered against pre-normalize audio
        invalidatePreviewBaseMix();             // edited clip's audio changed -> base stale

        // Repaint the waveform (drawn from the now-normalized dry data).
        if (clipTrackIdx < trackLanes.size() && trackLanes[clipTrackIdx]) {
            if (auto* w = trackLanes[clipTrackIdx]->getWaveformComponent()) w->repaint();
        }
        // Re-render the wet chain on the new audio if the clip has active effects.
        requestClipEffectRender(clipTrackIdx, clipIdx);
        // Swap the track's buffer if we're mid-playback so it's heard immediately.
        if (playing || recording) refreshPlayerTrackInPlace(clipTrackIdx);

        juce::Logger::writeToLog("[FXDiag] normalize clip=" + juce::String((juce::int64)clipId) +
                                 " APPLIED " + juce::String(gainDb, 2) + " dB");
        if (statusLabel) {
            statusLabel->setText("Normalized " + juce::String(gainDb >= 0.0 ? "+" : "") +
                                 juce::String(gainDb, 1) + " dB", juce::dontSendNotification);
            statusLabel->setColour(juce::Label::textColourId, getAccentColor());
        }
        if (effectsPanel) effectsPanel->refreshNormalizeButton(clipId);
    };

    // Live in-process C++ preview while an effects slider is dragged. A render
    // posts its (clipId, previewKey, stereo) result here on the message thread.
    previewProcessor = std::make_unique<LiveFxPreviewProcessor>();
    previewProcessor->onPreviewComplete = [this](uint64_t clipId, uint64_t previewKey,
                                                 StereoBuffer result, size_t trackIdx, int clipIdx) {
        if (clipId == 0) return;

        // O(1) lookup via the job's location hint (validated by clipId); scan only
        // if the hint is stale, so projects with many clips don't slow the drag.
        AudioClip* clip = nullptr;
        size_t clipTrackIdx = SIZE_MAX;
        int    editedIdx = -1;
        if (trackIdx < tracks.size() && clipIdx >= 0 &&
            clipIdx < static_cast<int>(tracks[trackIdx].clips.size()) &&
            tracks[trackIdx].clips[clipIdx].clipId == clipId) {
            clip = &tracks[trackIdx].clips[clipIdx];
            clipTrackIdx = trackIdx;
            editedIdx = clipIdx;
        } else {
            for (size_t t = 0; t < tracks.size() && clip == nullptr; ++t)
                for (size_t c = 0; c < tracks[t].clips.size(); ++c)
                    if (tracks[t].clips[c].clipId == clipId) {
                        clip = &tracks[t].clips[c]; clipTrackIdx = t; editedIdx = static_cast<int>(c); break;
                    }
        }
        if (clip == nullptr) return;  // clip deleted while previewing

        // Only apply to the clip the panel is currently editing (a late result for
        // a clip we've navigated away from must not reshape it).
        if (!effectsPanel || !effectsPanel->isEditingClip(clipId)) return;

        // Show EVERY preview result (showing the intermediate ones IS the morph):
        // a single worker renders one job at a time and posts via callAsync in FIFO
        // order, so the freshest preview always lands last. We deliberately do NOT
        // drop on previewKey != fxKey() — during a continuous drag fxKey() changes
        // every tick, so that check discarded every mid-drag preview. The only thing
        // we still guard is the HQ wet having already landed for the current params,
        // so a late preview can't overwrite the finished high-quality render.
        (void)previewKey;
        if (clip->fxCurrent()) {
            clip->clearFxPreview();
            return;
        }

        // The result is either the FULL take (rendered so extend/trim reveal effects with
        // no re-render) or the post-stretch window. Window a full-take result to the clip's
        // current view; use a window result directly. Anything else == nothing previewable:
        // clear so dry/HQ shows through (only repaint/hot-swap if we actually cleared one).
        const std::vector<float>& fullSrc = clipExtendableSource(*clip, clipTrackIdx);
        const size_t rl = static_cast<size_t>(clip->getRenderLength());
        const int off = clip->dataSrcOffset;
        const int len = static_cast<int>(clip->data.size());
        const bool isWindow = !result.empty() && result.left.size() == rl;
        const bool fullWindowOk = !result.empty() && result.left.size() == fullSrc.size()
            && fullSrc.size() != rl && off >= 0 && off + len <= static_cast<int>(result.left.size());
        if (!isWindow && !fullWindowOk) {
            if (clip->fxPreviewActive) {
                clip->clearFxPreview();
                if (clipTrackIdx < trackLanes.size() && trackLanes[clipTrackIdx])
                    if (auto* w = trackLanes[clipTrackIdx]->getWaveformComponent()) w->repaint();
                if (playing || recording) refreshPlayerTrackInPlace(clipTrackIdx);
            }
            return;
        }

        if (fullWindowOk) {
            clip->fxPreviewLeft.assign(result.left.begin()  + off, result.left.begin()  + off + len);
            clip->fxPreviewRight.assign(result.right.begin() + off, result.right.begin() + off + len);
        } else {
            clip->fxPreviewLeft  = std::move(result.left);
            clip->fxPreviewRight = std::move(result.right);
        }
        {
            const size_t n = clip->fxPreviewLeft.size();
            clip->fxPreviewDisplay.resize(n);
            for (size_t i = 0; i < n; ++i)
                clip->fxPreviewDisplay[i] = 0.5f * (clip->fxPreviewLeft[i] + clip->fxPreviewRight[i]);
        }
        clip->fxPreviewActive = true;

        // Reshape the waveform now (visual) — every result, for an instant morph.
        if (clipTrackIdx < trackLanes.size() && trackLanes[clipTrackIdx])
            if (auto* w = trackLanes[clipTrackIdx]->getWaveformComponent()) w->repaint();

        // During playback hot-swap the track buffer so the audio morphs too, but at
        // ~30 Hz so the 60 Hz visual cadence doesn't churn full-track re-renders and
        // glitch playback. (HQ render on release delivers the exact final audio.)
        if (playing || recording) {
            const juce::uint32 now = juce::Time::getMillisecondCounter();
            if (now - lastPreviewAudioSwapMs >= 33) {
                lastPreviewAudioSwapMs = now;
                refreshEditedTrackPreviewAudio(clipTrackIdx, clipId, editedIdx);
            }
        }
    };

    setupUI();
    setSize(WINDOW_WIDTH, WINDOW_HEIGHT);
    startTimer(16); // ~60 FPS

    // Load saved settings (colors, BPM, devices, etc.)
    loadSettings();

    // Load session state only if not using ViewManager
    // (ViewManager handles project loading separately)
    if (viewManager == nullptr) {
        loadSessionState();
    }

    // Diagnostic: headless check that a Pitch effect reaches playback (env-gated).
    runFxSelfTest();

    // Grab keyboard focus once component is visible so arrow keys work immediately
    // Use a timer callback to ensure component is fully shown
    juce::Timer::callAfterDelay(100, [this]() {
        if (isShowing()) {
            grabKeyboardFocus();
        }
    });
}

MainComponent::~MainComponent() {
    // Save session state before cleanup only if not using ViewManager
    // (ViewManager handles project auto-save separately)
    if (viewManager == nullptr) {
        saveSessionState();
    }

    // Kick off background-processor shutdown FIRST so any in-flight render/
    // conversion subprocess is killed in parallel with audio teardown below,
    // instead of the processor destructors blocking on it at the very end.
    if (instrumentProcessor) instrumentProcessor->requestShutdown();
    if (noteBankProcessor) noteBankProcessor->requestShutdown();
    if (effectProcessor) effectProcessor->requestShutdown();
    if (previewProcessor) previewProcessor->requestShutdown();

    // Signal any in-flight background load to abandon and wait for it.
    joinAudioLoadThread();

    stopTimer();

    // Run player and recorder cleanup in parallel - both block on
    // Pa_CloseStream waiting for audio callbacks to drain, and they own
    // independent streams. Saves ~100-300 ms on macOS.
    std::thread playerCleanup([this] { player.cleanup(); });
    recorder.cleanup();
    playerCleanup.join();

    Pa_Terminate();
}

void MainComponent::visibilityChanged() {
    // Grab keyboard focus when component becomes visible so arrow keys work immediately
    if (isShowing() && !hasKeyboardFocus(false)) {
        grabKeyboardFocus();
    }
}
