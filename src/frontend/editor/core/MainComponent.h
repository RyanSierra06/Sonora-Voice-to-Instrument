#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include <juce_gui_extra/juce_gui_extra.h>
#include <juce_graphics/juce_graphics.h>
#include <juce_core/juce_core.h>
#include <juce_events/juce_events.h>
#include <juce_audio_devices/juce_audio_devices.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include "audio/AudioRecorder.hpp"
#include "audio/AudioPlayer.hpp"
#include "project/Project.h"
#include "fx/EffectSystem.h"
#include "editor/effects/FLStudioEffectsDialog.h"
#include "voice/VoiceToInstrument.h"
#include "fx/EffectRenderProcessor.h"
#include "fx/LiveFxPreviewProcessor.h"
#include "voice/TrackConversionOverlay.h"
#include "common/TitleLogo.h"
#include <vector>
#include <string>
#include <chrono>
#include <functional>
#include <memory>
#include <map>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <optional>
#include <atomic>
#include <cstdint>
#include <thread>
#include "editor/clips/AudioClip.h"
#include "editor/tracks/TrackInfo.h"
#include "editor/clips/WaveformComponent.h"
#include "editor/widgets/IconButton.h"
#include "editor/widgets/EditorWidgets.h"
#include "editor/tracks/TrackControlPanel.h"
#include "editor/tracks/TrackLaneComponent.h"

// Forward declaration
class ViewManager;

class MainComponent : public juce::Component, public juce::Button::Listener, public juce::Timer, public juce::ScrollBar::Listener {
public:
    class BpmControl;  // defined in editor/playback/BpmControl.h (included at the bottom of this file)

    MainComponent(ViewManager* viewManager = nullptr);
    ~MainComponent() override;

    void paint(juce::Graphics& g) override;
    void resized() override;
    void buttonClicked(juce::Button* button) override;
    void timerCallback() override;
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseDrag(const juce::MouseEvent& e) override;
    void mouseUp(const juce::MouseEvent& e) override;
    void scrollBarMoved(juce::ScrollBar* scrollBar, double newRangeStart) override;
    bool keyPressed(const juce::KeyPress& key) override;
    void visibilityChanged() override;

    // Project management (called by ViewManager)
    void loadProject(const Project& project);
    void saveCurrentProject(Project& project);
    const std::vector<TrackInfo>& getTracks() const { return tracks; }

    // Read-only accessors used by ViewManager for async save without going
    // through saveCurrentProject (which mutates project metadata side-effects).
    const std::vector<TrackInfo>& getTracksRef() const { return tracks; }
    int getPlayheadPosition() const { return playheadPosition; }
    float getBpm() const { return bpm; }
    int getTimeSignatureNumerator() const { return timeSignatureNumerator; }
    int getTimeSignatureDenominator() const { return timeSignatureDenominator; }

    // Apply the current editor colors to a Project (called by ViewManager when
    // building the async-save snapshot).
    void applyColorsToProject(Project& project) const;

    // True while project audio is still being decoded on a background thread
    // after loadProject. Transport actions are gated by this.
    bool isAudioLoading() const { return audioLoading; }

    // Import audio file into first track
    void importAudioFile(const juce::File& audioFile);

    // Capture screenshot for project thumbnail
    juce::Image captureScreenshot(int width, int height);

    // Panel toggles (called by ViewManager)
    void toggleSettingsPanel();
    void toggleShortcutsPanel();

    // Prepare for navigation (stops recording/playback)
    void prepareForNavigation();

    // Persist the current project to disk via the background save worker.
    // Called from instrumentProcessor->onJobComplete so converted audio reaches
    // disk even if the user is mid-navigation away from the project. No-op if
    // the editor is in standalone mode (no ViewManager) or a save for this
    // project is already in flight.
    void scheduleProjectAutoSave();

private:
    void setupUI();
    void onRecordClick();
    void startRecordingNow();
    void prepareOverdubPlayback();  // Helper: Setup playback of existing tracks during recording
    void rebuildPlayerTracksInPlace();  // Rebuild player tracks without resetting playback position

    // Rebuild ONLY one track's player buffer in place (single-clip conversion completion), avoiding
    // the O(all tracks) stall of a full rebuild. Falls back to the full rebuild when unsafe.
    void rebuildPlayerTrackInPlace(size_t trackIndex);

    // Refresh the given tracks' player buffers after a structural edit while playing/recording.
    // Per-track buffer swaps when safe (O(affected tracks), position preserved); one full
    // in-place rebuild when recording, solo is active, or an affected track isn't mapped.
    void refreshPlayerTracksAfterEdit(const std::set<size_t>& affectedTracks);
    void onPlayClick();
    bool preparePlayback();          // Render tracks + clamp/setPosition; false if nothing to play
    void startPreparedPlayback();    // Open the stream + flip transport to PLAYING (after preparePlayback)
    void startPlaybackDuringRecording();  // Helper: Start playback while recording (FL Studio behavior)
    void rebuildPlayerTracksWithNewRecording();  // Helper: Rebuild playback after recording stops
    void rebuildPlayerEffects(size_t trackIndex, int clipIndex);  // Helper: re-render a clip's effects (background) + refresh playback
    void applyAllClipEffectsToPlayer();  // Helper: render effects for every clip that needs it (after track rebuild)
    void requestClipEffectRender(size_t trackIndex, int clipIndex);  // enqueue a background pedalboard FX render for a clip
    const std::vector<float>& clipExtendableSource(const AudioClip& clip, size_t trackIndex) const;  // the clip's FULL base take (instrumentData/originalData/data) effects render over so trim/extend re-window with no re-render
    // True when clip.instrumentData is the ACTIVE converted take for its track — i.e. the
    // audio FX/extend should build on, not the raw voice. Handles the "autotune"
    // pseudo-instrument on a "Voice" track (its convertedInstrument is "autotune", which
    // would never string-match the track name "Voice").
    bool clipConvertedAudioActiveForTrack(const AudioClip& clip, size_t trackIndex) const;
    void normalizeClip(size_t trackIndex, int clipIndex);  // enqueue a background loudness measure; bakes the gain into the clip (undoable)
    void reapplyClipNormalizeAndEffects(size_t trackIndex, int clipIndex);  // after a key/scale data swap: re-bake normalize (if requested) then re-render FX
    void reapplyClipPostProcessing(size_t trackIndex, int clipIndex);  // after copy/paste/duplicate/move: re-validate the data-keyed caches (HQ stretch + wet FX). No-op when the copied caches already match.
    void applyFxClipTranspose(size_t trackIndex, int clipIndex, int targetRoot);  // FX clips: Key dropdown -> transpose via a single PitchShiftEffect (no autotune)
    void runFxSelfTest();  // SONORA_FXTEST=1 headless check: does a Pitch effect reach playback?
    void onClearClick();
    void onAddTrackClick();
    void onRemoveTrackClick();
    void renumberTracks(); // Renumber all tracks sequentially
    void onDeleteClip(size_t trackIndex, int clipIndex);
    void onDeleteSelectedClips();  // Delete every clip in selectedClipIds across all tracks (one undo step)
    void onDeleteClipAtPlayhead(size_t trackIndex);

    // Which clip should an edit action on this track target? The selected clip when it
    // lives on this track (even if playback moved the playhead off it), else the clip
    // under the playhead, else -1. Multi-selection is handled by callers before this.
    int resolveEditTargetClip(size_t trackIndex) const;
    void onTrackSelect(size_t trackIndex);
    void onClearTrack(size_t trackIndex);
    void onTrackVolumeChange(size_t trackIndex, float volume);
    void onTrackMuteChange(size_t trackIndex, bool muted);
    void onInstrumentChange(size_t trackIndex, const std::string& instrument);
    void processClipForInstrument(size_t trackIndex, size_t clipIndex);

    // False when conversion can be skipped: Voice track, empty audio, or the
    // clip already holds cached instrumentData for the track's current instrument.
    bool clipNeedsConversion(size_t trackIndex, const AudioClip& clip) const;

    // True when any clip on the track is queued or being processed by the
    // voice-to-instrument backend. Drives the per-track conversion overlay.
    bool trackIsConverting(size_t trackIndex) const;
    // Show or hide the per-track overlay based on trackIsConverting().
    void refreshTrackOverlay(size_t trackIndex);
    // Reposition all visible overlays (called from resized, scrollBarMoved, timerCallback).
    void updateTrackOverlayBounds();
    void onSplitAtPlayhead(size_t trackIndex); // Split clips at playhead
    void onSelectClip(size_t trackIndex, int clipIndex); // Select a specific clip
    void onCopyClip();  // Copy selected clip to clipboard
    void onCutClip();   // Cut (copy + remove) selected clip(s) — single or multi-selection
    void onPasteClip(); // Paste clipboard at playhead position
    void onDuplicateClip(); // Duplicate selected clip to the right (Cmd+B)
    void onMoveClip(size_t sourceTrackIndex, int clipIndex, size_t targetTrackIndex, int newPosition); // Move clip within or between tracks
    void onClipDrag(size_t trackIndex, int clipIndex, int newPosition, bool isDragging); // Handle clip dragging (within or cross-track)
    void onClipResize(size_t trackIndex, int clipIndex, int newStartPosition, int newLength, bool isResizing, bool isRightEdge); // Handle clip resizing (trim/extend)
    // Handle overlaps when placing a clip. protectedIds (optional) lists clipIds that
    // must never be split/trimmed (e.g. fellow members of a group move/paste), so a
    // moving group behaves like one large clip and only carves out non-group clips.
    void handleClipCollisions(size_t trackIndex, const AudioClip& newClip,
                              const std::set<uint64_t>* protectedIds = nullptr);

    // --- Mass-select (group) operations ---------------------------------------
    // Recompute selectedClipIds from the current marquee rect (content coords).
    void updateMarqueeSelection();
    // Shared auto-scroll used by both single-clip drag and the marquee drag: scrolls
    // the timeline left/right (and grows the container) as the cursor nears the edges.
    void autoScrollForDrag();
    // Drop a whole group of selected clips at once (same overlap logic as one clip).
    void onMoveClipGroup(int anchorTimeDelta, int anchorTrackDelta);
    // Look up a clip's (track,index) by its stable id; returns false if not found.
    bool findClipById(uint64_t clipId, size_t& trackOut, int& indexOut) const;
    void clearMultiSelection();   // clear selectedClipIds and repaint waveforms
    // Build a sliced fragment of a clip (used by handleClipCollisions when a
    // record-over splits an existing clip). Slices data/originalData/instrumentData
    // by the same sample offsets, assigns a fresh clipId, and normalizes any
    // in-flight conversion state so the fragment never shows a phantom spinner.
    AudioClip makeClipFragment(const AudioClip& parent, int startSample, int length, int newStartPosition);

    // Clip context menu
    void showClipContextMenu(size_t trackIndex, int clipIndex, juce::Point<int> screenPos);
    // Per-clip tempo (BPM-based time-stretch, pitch preserved). pushUndo=false for live
    // slider drags (a single undo snapshot is taken at drag start instead).
    void setClipTempo(size_t trackIndex, int clipIndex, float newTempo, bool pushUndo = true);
    // Live drag tick: apply tempo->speed + resize the clip visually 1:1, and (if playing)
    // follow audio live via the instant cheap resample, throttled ~30 Hz like the FX
    // preview. No undo / no collision trimming / no HQ stretch — those run on release.
    void setClipTempoLive(size_t trackIndex, int clipIndex, float newTempo);
    // Release end of a live tempo drag: the speed is already applied live, so run the
    // heavy tail once (collisions + HQ stretch + player). Undo was taken at drag start.
    void commitClipTempo(size_t trackIndex, int clipIndex);
    // Raise `clipIndex` on `trackIndex` to draw on top during a tempo drag (so a clip
    // stretched longer floats in front of its right neighbor instead of behind it). Pass
    // clipIndex = -1 to clear; every other lane is cleared so only the drag target is raised.
    void setTempoRaiseClip(size_t trackIndex, int clipIndex);
    // Heavy tail shared by setClipTempo/commitClipTempo: collision-trim neighbors,
    // relayout/repaint, kick the HQ stretch, swap the player. Assumes clipTempo/
    // playbackSpeed are already applied and the speed buffer invalidated. No undo.
    void applyClipTempoHeavy(size_t trackIndex, int clipIndex);
    // Background HQ (pitch-preserving) time-stretch so tempo changes never block playback.
    void requestClipStretch(size_t trackIndex, int clipIndex);  // enqueue/refresh HQ job for a clip
    void applyStretchResult(uint64_t clipId, uint64_t generation, int baseLen, float speed,
                            std::vector<float> hq);              // message-thread apply of HQ result
    void refreshPlayerTrackInPlace(size_t trackIndex);          // swap one track's buffer, keep position
    void warmStretchesForPlayback();                            // kick HQ for speed!=1 clips lacking HQ

    // Effect editor
    void showFLStudioEffectsDialog(size_t trackIndex, int clipIndex, juce::Point<int> screenPos);

    // ===== Crescendo / decrescendo (volume envelope) =====
    // Rebuild every player track buffer from the current clip state so envelope edits
    // are heard on the next playback.
    void rebuildPlayerTracks();
    void toggleEnvelopeEditMode(size_t trackIndex, int clipIndex); // open/close the inline editor
    void clearEnvelope(size_t trackIndex, int clipIndex);            // remove all breakpoints
    bool isClipInEnvelopeEdit(size_t trackIndex, int clipIndex) const; // is the inline editor open on this clip?

    // ---- "Click away closes the open menu first" guard (shared by the floating panels) ----
    // The floating panels (Effects / Tempo / etc.) auto-hide on a mouse press via their global
    // mouse listener, which fires on mouseDown — BEFORE a TextButton fires buttonClicked() on
    // mouseUp. So by the time buttonClicked() runs the panel is already gone and isVisible() is
    // false. Instead, a panel stamps the time it dismissed itself here, and a toolbar button
    // swallows its own click if a dismissal just happened in the same gesture (so the first
    // press only closes the menu; a second press actually runs the button). Clip editors use
    // their own edit-mode flags (isFadeEditing()/...) and don't need this.
    juce::int64 lastTransientDismissMs = 0;
    void markTransientDismissed() { lastTransientDismissMs = juce::Time::currentTimeMillis(); }
    bool consumeRecentTransientDismiss() {
        if (juce::Time::currentTimeMillis() - lastTransientDismissMs < 250) {
            lastTransientDismissMs = 0;
            return true;
        }
        return false;
    }

    // Modal "edit volume" state: while active, the whole UI focuses on one clip's volume
    // envelope — the playhead is hidden, playback is stopped, everything else is dimmed,
    // and the PlayheadOverlay routes all mouse input to that clip's WaveformComponent
    // until the user clicks off. -1 = not editing.
    int envelopeEditTrack = -1;
    int envelopeEditClipIdx = -1;
    bool isEnvelopeEditing() const { return envelopeEditTrack >= 0; }
    WaveformComponent* envelopeEditWaveform() const; // the editing clip's waveform, or nullptr
    // Exit the inline editor on every lane, dropping any purely-flat (100%) baseline so no
    // dead envelope lingers. Does NOT rebuild player tracks (clearing a flat envelope is
    // audio-silent); callers that change real audio rebuild themselves.
    void commitAndClearEnvelopeEditors();
    // Apply an envelope edit coming from the WaveformComponent (move/add/delete).
    void onEnvelopeChange(size_t trackIndex, int clipIndex, int pointIndex, int sampleOffset,
                          float gain, int action, bool isDragging);
    // Materialize a cut/trimmed clip's IN-WINDOW envelope as its own self-contained curve: real
    // points at the window edges (W0/W1) at their current interpolated gains, plus any interior
    // in-window points, dropping the now-outside points. Called on the first real edit of a cut
    // section so it gains its two grabbable end-dots (until then the section stays un-baked so a
    // re-expand still restores the original curve). Pure vector surgery — no undo/repaint/rebuild.
    void bakeEnvelopeWindowEndpoints(AudioClip& clip);

    // ===== Envelope-local undo/redo (active only while the modal editor is open) =====
    // Snapshots are just the edited clip's breakpoint list (+ enabled flag), so undo/redo
    // never rebuilds lanes or drops edit mode. The whole session is ALSO one global undo
    // step (a barrier snapshot captured at entry, pushed on the first change).
    struct EnvelopeUndoSnapshot { std::vector<AudioClip::EnvelopePoint> points; bool enabled = false; };
    std::vector<EnvelopeUndoSnapshot> envUndoStack, envRedoStack;
    bool envBarrierPushed = false;   // global one-step barrier pushed yet this session?
    UndoState envEntrySnapshot;      // whole-state snapshot captured at editor entry (pre-seed)
    void pushEnvelopeUndoStep();     // capture pre-change envelope locally (+ global barrier once)
    void envelopeUndo();             // local undo (editing clip only)
    void envelopeRedo();             // local redo

    // ===== Fade in / out editor (mirrors the volume-envelope modal editor) =====
    void toggleFadeEditMode(size_t trackIndex, int clipIndex); // open/close the inline fade editor
    void clearFades(size_t trackIndex, int clipIndex);          // reset both fades to 0
    bool isClipInFadeEdit(size_t trackIndex, int clipIndex) const;
    int fadeEditTrack = -1;
    int fadeEditClipIdx = -1;
    bool isFadeEditing() const { return fadeEditTrack >= 0; }
    WaveformComponent* fadeEditWaveform() const;   // the editing clip's waveform, or nullptr
    void commitAndClearFadeEditors();              // exit the inline fade editor on every lane
    // Apply a fade edit from the WaveformComponent (set a handle length+top gain, set a curve, or
    // finish). newTopGainMilli = the dot's top/completion gain * 1000 (-1 = leave top unchanged).
    void onFadeChange(size_t trackIndex, int clipIndex, int handle, int newLenSamples,
                      int action, bool isDragging, int newTopGainMilli = -1);
    // Fade-local undo/redo (active only while the modal editor is open). Mirrors the
    // envelope's: the whole session is ALSO one global undo step (entry barrier).
    struct FadeUndoSnapshot {
        int   fadeInStartBase  = 0; int fadeInEndBase  = 0; int fadeInMidBase  = 0; float fadeInMidGain  = 0.0f; float fadeInTopGain  = 1.0f;
        int   fadeOutStartBase = 0; int fadeOutEndBase = 0; int fadeOutMidBase = 0; float fadeOutMidGain = 0.0f; float fadeOutTopGain = 1.0f;
    };
    std::vector<FadeUndoSnapshot> fadeUndoStack, fadeRedoStack;
    bool fadeBarrierPushed = false;  // global one-step barrier pushed yet this session?
    UndoState fadeEntrySnapshot;     // whole-state snapshot captured at editor entry
    void pushFadeUndoStep();         // capture pre-change lengths locally (+ global barrier once)
    void fadeUndo();                 // local undo (editing clip only)
    void fadeRedo();                 // local redo

    // ===== Per-note pitch editor ("Edit Notes" mode) =====
    // A modal inline editor that mirrors the volume-envelope editor: while active the
    // whole UI focuses on one clip's notes (playhead hidden, playback stopped,
    // everything else dimmed, PlayheadOverlay routes mouse input to that clip's
    // WaveformComponent until the user clicks off). The editor shows the clip's
    // detectedNotes (piano-roll style) and lets the user drag a note to a new
    // chromatic pitch; on release the clip re-renders. -1 = not editing.
    void toggleNoteEditMode(size_t trackIndex, int clipIndex);          // open/close the inline editor
    bool isClipInNoteEdit(size_t trackIndex, int clipIndex) const;      // is the editor open on this clip?
    int noteEditTrack = -1;
    int noteEditClipIdx = -1;
    bool noteEditAnalyzing = false;  // a detect-only pass is in flight to populate notes
    float noteSpinnerAngle = 0.0f;   // "Analyzing notes…" spinner arc angle (timer-driven while analyzing)
    bool noteDragUndoPushed = false; // undo captured once at the start of a pitch drag
    // Live note-pitch audition (FL-Studio style). INSTRUMENTS: ONE code path — the real rendered
    // note (same sfizz+FX pipeline as the clip) looked up from a PERSISTENT per-instrument bank
    // keyed by ABSOLUTE effective pitch. Notes are baked by a dedicated worker the moment a
    // conversion is requested (concurrent with it — never queued behind it) and each rendered
    // note is written to a permanent disk cache, so every audition — including the very first
    // after a convert, and the first after relaunch — is a pure lookup: no synthesis, no Python,
    // no DSP fallback, no loading state. VOICE: the dragged note's own segment, shifted.
    std::map<int, std::vector<float>> notePreviewBank;  // key = ABSOLUTE MIDI pitch -> rendered note (edge-faded)
    std::string notePreviewBankInstrument;  // instrument the in-memory bank holds ("" = none)
    // In-flight bookkeeping (message thread only): bakes by sentinel job id, disk reads by pitch.
    std::map<uint64_t, std::pair<std::string, std::vector<int>>> noteBankPendingJobs;
    std::map<std::string, std::set<int>> noteBankLoading;
    std::vector<float> notePreviewVoiceSeg; // dragged note's cached segment (VOICE auditions)
    int notePreviewVoiceBasePitch = 60;     // pitch notePreviewVoiceSeg was recorded at
    int notePreviewLastPitch = -1000;       // last pitch previewed this gesture (dedupe repeat semitones)
    void previewNotePitch(size_t trackIndex, int clipIndex, int noteIndex, int pitch, bool gestureStart);
    // Guarantee the absolute pitches [loAbs..hiAbs] of `instrument`'s audition bank are in
    // memory, loading from the disk cache, or baking on noteBankProcessor.
    // loadIntoMemory=false ensures DISK presence only (fire-and-forget pre-bake triggers).
    void ensureNoteBank(const std::string& instrument, int loAbs, int hiAbs, bool loadIntoMemory = true);
    // Clip-scoped ensure: the clip's drag window (+ its transpose) plus a one-time G0..G6 fill.
    void ensureNoteBankForClip(size_t trackIndex, int clipIndex, bool loadIntoMemory = true);
    bool isNoteEditing() const { return noteEditTrack >= 0; }
    WaveformComponent* noteEditWaveform() const;                        // the editing clip's waveform, or nullptr
    void commitAndClearNoteEditors();                                   // exit the editor on every lane
    // Apply a single note's pitch edit from the WaveformComponent. While dragging we
    // only update the visual (clip.detectedNotes[noteIndex].midiPitch); on release
    // (isDragging=false) we queue the re-render from the edited note list.
    void onNoteEdited(size_t trackIndex, int clipIndex, int noteIndex, int newMidiPitch, bool isDragging);
    // Queue a render-from-notes job (--notes-in) that bakes clip.detectedNotes into
    // audio. Reuses the same conversion rails as a key change (FX/tempo/normalize/trim
    // all reapply on completion).
    void queueNoteEditRender(size_t trackIndex, int clipIndex);
    // Queue a detect-only job to populate clip.detectedNotes when the editor opens on a
    // clip that has none yet (legacy converted clip, or a raw voice clip).
    void requestNoteDetection(size_t trackIndex, int clipIndex);
    // Shift EVERY note in the currently note-edited clip up (dir=+1) or down (dir=-1) by a
    // full octave (Octave) or a single semitone (Semitone). The view stays pixel-identical
    // (only labels/rendered pitch move); one undo step; re-renders. No-op + returns false if
    // the shift would push the window out of range (drives the toolbar/keyboard enable state).
    bool shiftAllNotesOctave(int dir);
    bool shiftAllNotesSemitone(int dir);
    bool canShiftNotesOctave(int dir) const;    // is a +1/-1 octave shift currently allowed?
    bool canShiftNotesSemitone(int dir) const;  // is a +1/-1 semitone shift currently allowed?
    // Shared validator: would shifting the note-edited clip's COMBINED transpose by
    // deltaSemis keep its full ±1-octave drag window inside MIDI 0..127?
    bool canShiftNotesBy(int deltaSemis) const;
    // Reset controls for the note editor (mirror the shift methods above). Each is INDEPENDENT
    // and keeps the key change applied: octave/semitone resets zero one transpose axis;
    // resetNoteEdits restores every note to its key-snapped baseline (midiPitch = detectedPitch)
    // WITHOUT touching detectedPitch/rawPitch, so the active key (and the other controls) stay.
    bool resetNoteOctaveShift();    // zero noteOctaveShift; no-op + false if already 0
    bool resetNoteSemitoneShift();  // zero noteSemitoneShift; no-op + false if already 0
    void resetNoteEdits(size_t trackIndex, int clipIndex);  // undo all per-note pitch drags

    void updateTrackLanes();
    void updateTrackContainerSize();
    void scrollToRevealClip(size_t trackIdx, int samplePosition);
    void scrollToRevealTrack(size_t trackIdx);
    
    // Undo/Redo system
    void saveUndoState(const std::string& description);
    void onUndo();
    void onRedo();
    // Full-snapshot helpers shared by save/undo/redo.
    UndoState snapshotState(const std::string& description) const;  // capture current tracks + selection
    UndoState captureStateByMove();                                 // capture current state by MOVING tracks out (undo/redo only)
    void restoreFromState(UndoState&& state);                       // restore structure, preserve live effects, rebuild UI
    // Drop transient Queued/Processing conversion flags from a captured state (shared by
    // snapshotState and captureStateByMove).
    static void normalizeTransientConversionState(std::vector<TrackInfo>& capturedTracks);
    
    // Import/Export/Save/Load
    void onImportClip();
    void onExportAudio();
    void onSaveProject();
    void onLoadProject();

    // Shared clip helpers (used by import AND the FX clip browser).
    // Decode an audio file to mono 44.1 kHz samples (empty on failure).
    std::vector<float> loadAudioFileToMono44k(const juce::File& file);
    // Place decoded samples as a new clip on the selected track at the playhead.
    void insertClipFromSamples(std::vector<float>&& samples, const juce::String& name, bool isFxClip = false, const juce::String& fxLabel = {});
    // Resolve a bundled resource path (app bundle → dev working-dir fallbacks).
    juce::File resolveResourceFile(const juce::String& relPath);
    // Same, but for a directory (used to scan the FX clip category folders).
    juce::File resolveResourceDir(const juce::String& relPath);

    // Settings and session persistence
    juce::File getSettingsFile() const;
    juce::File getSessionFile() const;
    void saveSettings();
    void loadSettings();
    void saveSessionState();
    void loadSessionState();
    bool isLoadingSettings = false;  // Flag to prevent auto-save during load

    // Async project-load state (Section 6 in plan).
    std::atomic<bool> audioLoading { false };
    std::atomic<bool> loadCancelled { false };
    std::thread audioLoadThread;  // joined on cancel / re-load / destruction
    void setTransportEnabled(bool enabled);
    void finishProjectLoad();  // Phase C: builds player tracks and effects on msg thread.
    void joinAudioLoadThread();

    // Heavy project.sonora JSON parse is run off the message thread; the result
    // (track structure, no decoded audio yet) is handed back here on the message
    // thread to build the UI shell and kick off the parallel audio decode.
    struct LoadedProjectData {
        std::vector<TrackInfo> tracks;
        int playheadPosition = 0;
        float bpm = 120.0f;
        int timeSignatureNum = 4;
        int timeSignatureDenom = 4;
    };
    void onProjectMetadataParsed(const Project& project,
                                 std::shared_ptr<LoadedProjectData> loaded,
                                 bool ok);
    // Bumped at the start of every loadProject; a parse result whose generation
    // no longer matches is stale (a newer load started) and is discarded.
    int loadGeneration = 0;
    // False from the start of a load until the parsed project is actually
    // installed into the editor (tracks + UI built). While false the editor does
    // NOT hold this project's data, so a save-on-leave must be skipped to avoid
    // overwriting the on-disk project with stale/empty state.
    std::atomic<bool> projectShellReady { false };
    // Detects destruction so a late parse callback posted to the message thread
    // can no-op instead of touching a dead MainComponent.
    std::shared_ptr<bool> loadAliveFlag = std::make_shared<bool>(true);

    // Optional action run once the project finishes loading (tracks installed,
    // UI built). Used by showEditorWithImport so the import runs AFTER the now
    // asynchronous load installs the project, not before. Cleared on each load.
    std::function<void()> afterLoadAction;
    void runAfterLoadAction();

public:
    // Register an action to run when the current/next load completes. Set
    // immediately after calling loadProject(). See afterLoadAction.
    void setAfterLoadAction(std::function<void()> fn) { afterLoadAction = std::move(fn); }
    // True once the project being loaded is fully installed into the editor.
    // ViewManager checks this before saving on leave/quit.
    bool isProjectShellReady() const { return projectShellReady.load(); }
    // Assign/de-duplicate audioFileId on the live clips so the upcoming save
    // writes stable, unique binary sidecar files. Called before snapshotting.
    void ensureClipAudioIds();
private:
    
    AudioRecorder recorder;
    AudioPlayer player;
    std::unique_ptr<VoiceToInstrumentProcessor> instrumentProcessor;
    // Dedicated worker for note-audition bank renders — bakes run CONCURRENTLY with real
    // conversions on instrumentProcessor instead of queueing behind them (see ensureNoteBank).
    std::unique_ptr<VoiceToInstrumentProcessor> noteBankProcessor;
    std::unique_ptr<EffectRenderProcessor> effectProcessor;
    // Fast in-process C++ effect render for the LIVE preview while a slider is
    // dragged (the HQ pedalboard render via effectProcessor still runs on release).
    std::unique_ptr<LiveFxPreviewProcessor> previewProcessor;
    // Throttle the live-preview AUDIO hot-swap to ~30 Hz so 60 Hz visual repaints
    // don't trigger 60 full-track re-renders/buffer-swaps a second during playback
    // (which could glitch audio). The visual repaint itself runs on every result.
    juce::uint32 lastPreviewAudioSwapMs = 0;
    // Same ~30 Hz throttle for the live tempo-drag AUDIO hot-swap (visual resize is
    // unthrottled). Independent of the FX swap above so the two never interfere.
    juce::uint32 lastTempoAudioSwapMs = 0;

    // Base-mix cache for the live-preview audio swap: the edited track rendered
    // WITHOUT the edited clip, built once per gesture so each swap only re-mixes the
    // one edited clip on top (O(edited clip) instead of O(whole track)). Invalidated
    // on any event that could change the other clips (gesture end, clip switch, HQ
    // render landing, normalize, undo, load, stop) so it can never go stale.
    StereoBuffer previewBaseMix;
    bool previewBaseValid = false;
    size_t previewBaseTrackIdx = SIZE_MAX;
    uint64_t previewBaseClipId = 0;
    void invalidatePreviewBaseMix() { previewBaseValid = false; previewBaseMix = {}; }
    // Bounded live-preview audio swap (base mix + edited clip). Falls back to a full
    // refreshPlayerTrackInPlace if the track isn't mapped.
    void refreshEditedTrackPreviewAudio(size_t trackIndex, uint64_t editedClipId, int editedClipIdx);
    // Detect a clip's closest key from its CURRENT heard audio (wet if present,
    // else dry) synchronously in-process (FFT chroma) and update the effects panel.
    void requestKeySuggestion(size_t trackIndex, int clipIndex);
    juce::ThreadPool stretchPool { 1 };  // background worker for HQ pitch-preserving stretches
    
    std::vector<TrackInfo> tracks;
    std::vector<MixerTrack> mixerTracks;  // FL Studio-style mixer tracks with effect chains
    std::vector<std::unique_ptr<TrackControlPanel>> trackControlPanels;
    std::vector<std::unique_ptr<TrackLaneComponent>> trackLanes;
    // One per track. Floats above the trackViewport (a child of MainComponent
    // itself, NOT inside the viewport) so it stays anchored to the screen as
    // the user scrolls horizontally.
    std::vector<std::unique_ptr<TrackConversionOverlay>> trackOverlays;
    std::map<size_t, size_t> playbackTrackMapping; // UI track index -> player track index
    
    bool recording;
    bool playing;
    std::chrono::steady_clock::time_point recordingStartTime;

    // Metronome state
    bool metronomeEnabled = false;
    float bpm = 120.0f;
    int timeSignatureNumerator = 4;   // Beats per bar
    int timeSignatureDenominator = 4; // Note value that gets one beat
    void onMetronomeToggle();
    // Stop the metronome when the transport stops (end of play/record). The user must
    // re-enable it manually for the next pass.
    void stopMetronomeForTransportStop();
    void onBpmChange(float newBpm);

    // DAW-style count-in: when the metronome is on, pressing Record/Play counts in for
    // `countInBeats` metronome beats, then auto-starts on the beat. 0 = off. Persisted.
    int countInBeats = 4;
    bool countInActive = false;
    enum class CountInMode { Record, Play } countInMode = CountInMode::Record;
    double countInSamplesPerBeat = 0.0;
    double countInTargetSamples   = 0.0;
    int countInLastBeatShown = -1;    // throttles overlay/button updates during the count
    void beginCountIn(CountInMode mode);
    void cancelCountIn();
    void finishCountIn();
    // Push the current tempo / time-signature into every track lane so the in-lane
    // beat grid stays in sync with the bars/beats ruler.
    void pushGridTempoToLanes();

    // Overall project key — auto-tunes FUTURE voice-to-instrument conversions to
    // this key so clips stay pitch-consistent. -1 = None (no snapping, default).
    // 0=C, 1=C#, ... 11=B. Existing clips are never re-tuned.
    int projectKeyRoot = -1;
    juce::String projectScale = "major"; // "major" or "minor"
    void onProjectKeyChange(int keyRoot, juce::String scale);

    int selectedTrackIndex;
    int recordingTrackIndex = -1;
    int selectedClipIndex = -1;  // Index of selected clip on selected track (-1 = none)

    // Playhead position (in samples)
    int playheadPosition = 0;
    bool playheadDragging = false;
    int recordingStartPosition = 0; // Where recording started (in samples)
    
    // Arrow key hold state for smooth playhead movement
    bool leftArrowHeld = false;
    bool rightArrowHeld = false;
    std::chrono::steady_clock::time_point arrowKeyPressTime;
    bool arrowKeyInitialPress = true; // True for first press, false for continuous movement
    AudioClip currentRecordingClip; // The clip being recorded
    
    // Clip dragging state (for cross-track dragging)
    bool isDraggingClip = false;
    size_t draggingSourceTrackIndex = 0;
    int draggingClipIndex = -1;
    size_t draggingTargetTrackIndex = 0;
    int draggingNewPosition = 0;
    AudioClip draggingClipCopy; // Copy of clip being dragged
    int draggingClipOffsetX = 0; // Pixel offset from where user clicked within the clip
    bool isCrossTrackDrag = false; // True when dragging across tracks (to hide original)
    bool undoStateSavedForDrag = false; // Track if undo state was saved for current drag operation

    // Clipboard state for copy/paste
    std::optional<AudioClip> clipboardClip;  // Stores copied clip data
    std::vector<std::shared_ptr<AudioEffect>> effectsClipboard;  // Effects-only clipboard
    float tempoClipboardRatio = -1.0f;  // copied clip speed ratio (clipTempo/baseTempo); < 0 = empty

    // --- Mass-selection (group) state -----------------------------------------
    // Authoritative multi-selection across ALL tracks, keyed by stable clipId so it
    // survives sorting/splitting. WaveformComponents point at this for the highlight.
    std::set<uint64_t> selectedClipIds;

    // Marquee (⌘+drag rubber-band). Coordinates are CONTENT-space:
    //   x = sample position * PIXELS_PER_SAMPLE (i.e. trackContainer pixels)
    //   y = pixels from the top of the track area (below the timeline strip) + scrollY
    bool marqueeActive = false;
    juce::Point<int> marqueeStart;    // content-space anchor
    juce::Point<int> marqueeCurrent;  // content-space current cursor

    // Group-drag state: when the dragged clip is part of a multi-selection, the whole
    // group moves together. Snapshot each member's origin so deltas can be applied.
    struct GroupDragMember { uint64_t clipId; size_t srcTrack; int origStart; };
    bool groupDragActive = false;
    std::vector<GroupDragMember> groupDragMembers;
    uint64_t groupDragAnchorId = 0;   // the clip actually under the cursor
    int groupDragAnchorOrigStart = 0; // anchor's original startPosition (samples)
    size_t groupDragAnchorSrcTrack = 0;

    // Multi-clip clipboard: each entry stores a clip plus its offset from the group
    // anchor (earliest start / topmost track), so paste preserves relative layout.
    struct ClipboardClipEntry { AudioClip clip; int sampleOffset; int trackOffset; };
    std::vector<ClipboardClipEntry> clipboardClips;

    // Duplicate chain state (for Cmd+B repeat duplication)
    int nextDuplicatePosition = -1;  // Where next duplicate should be placed (-1 = use clip end)
    
    // Smooth scroll state for view extension during drag
    float smoothedScrollX = 0.0f; // Smoothed scroll position
    int lastContainerUpdateFrame = 0; // Frame counter to throttle container updates
    int maxContainerWidthReached = 0; // Maximum container width reached during drag operations (prevents shrinking)

    // Bottom horizontal scrollbar "drag-to-extend timeline" state
    bool isDraggingHScrollbar = false;   // true while the user holds the H scrollbar
    int  hScrollLastMouseX = 0;          // last mouse X relative to the H scrollbar
    int  requestedTimelineWidth = 0;     // user-requested extra timeline width (sticky)
    
    // ViewManager for navigation
    ViewManager* viewManager = nullptr;

    // Home button (shown when opened from home screen)
    std::unique_ptr<IconButton> homeButton;
    void onBackClick();

    // Current project name (displayed in title)
    std::string currentProjectName;

    // UI Components
    std::unique_ptr<juce::TextButton> recordButton;
    std::unique_ptr<juce::TextButton> playButton;
    std::unique_ptr<IconButton> metronomeButton;
    std::unique_ptr<BpmControl> bpmControl;
    std::unique_ptr<juce::TextButton> clearButton;
    std::unique_ptr<juce::TextButton> clearTrackButton;
    std::unique_ptr<juce::TextButton> addTrackButton;
    std::unique_ptr<juce::TextButton> removeTrackButton;
    std::unique_ptr<juce::TextButton> undoButton;
    std::unique_ptr<juce::TextButton> redoButton;
    std::unique_ptr<juce::TextButton> fxClipsButton;
    std::unique_ptr<juce::TextButton> importButton;
    std::unique_ptr<juce::TextButton> exportButton;
    std::unique_ptr<juce::TextButton> saveButton;
    std::unique_ptr<juce::TextButton> loadButton;
    std::unique_ptr<juce::Label> statusLabel;
    std::unique_ptr<LogoMark>    titleIcon;   // app logo mark, left of the title (see TitleLogo.h)
    std::unique_ptr<juce::Label> titleLabel;
    
    // Undo/Redo stacks
    std::vector<UndoState> undoStack;
    std::vector<UndoState> redoStack;
    static constexpr size_t MAX_UNDO_LEVELS = 50;

    // Conversion watchdog: self-heals clips left Queued/Processing with no live job
    // (e.g. after rapid undo/redo + compound edits), so the "Converting…" spinner can
    // never hang forever. lastConvWatchdogMs throttles the per-tick scan; danglingConvSince
    // maps a clipId -> the time (ms) it was first seen dangling, so we only resolve it once
    // the condition has held past a short grace window (never interrupting a real job).
    double lastConvWatchdogMs = 0.0;
    std::unordered_map<uint64_t /*clipId*/, double /*firstSeenMs*/> danglingConvSince;
    
    // Audio format manager for import/export
    juce::AudioFormatManager formatManager;

    // Track controls viewport (left side - only scrolls VERTICALLY)
    juce::Viewport controlsViewport;
    class ControlsContainer : public juce::Component {
    public:
        void paint(juce::Graphics& g) override {
            g.fillAll(juce::Colour(0xff2d2d2d));
        }
    };
    ControlsContainer controlsContainer;
    
    // Waveform viewport (right side - scrolls BOTH ways)
    // Viewport that lets the user "scroll past the right edge" to grow the timeline.
    // While already at the right edge, a rightward scroll grows the content by ~one native
    // scroll step and pins the view to the new right edge, so the scrollbar thumb stays put
    // and shrinks smoothly (instead of ricocheting back and forth).
    class ExtendableViewport : public juce::Viewport {
    public:
        std::function<void(int)> onExtendRight;   // grow the timeline by N px to the right
        void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) override {
            const bool noMods = !(e.mods.isAltDown() || e.mods.isCtrlDown() || e.mods.isCommandDown());
            // JUCE scrolls with pos.x -= deltaX (sign preserved), so "rightward" == negative delta.
            float effX = wheel.deltaX;
            bool shiftHoriz = false;
            if (effX == 0.0f && e.mods.isShiftDown()) { effX = wheel.deltaY; shiftHoriz = true; } // shift+wheel == horizontal
            if (noMods && effX < 0.0f && onExtendRight != nullptr) {
                if (auto* content = getViewedComponent()) {
                    const int maxScrollX = juce::jmax(0, content->getWidth() - getWidth());
                    if (getViewPositionX() >= maxScrollX - 1) {           // already pinned at the right edge
                        // One native scroll step (JUCE: distance * 14 * singleStep, singleStep defaults to 16).
                        const int growBy = juce::jmax(1, juce::roundToInt(-effX * 14.0f * 16.0f));
                        int newY = getViewPositionY();                    // preserve a genuine vertical component
                        if (!shiftHoriz && wheel.deltaY != 0.0f) {
                            const int maxScrollY = juce::jmax(0, content->getHeight() - getHeight());
                            newY = juce::jlimit(0, maxScrollY, newY - juce::roundToInt(wheel.deltaY * 14.0f * 16.0f));
                        }
                        onExtendRight(growBy);                            // grow container + track lanes
                        const int newMax = juce::jmax(0, content->getWidth() - getWidth());
                        setViewPosition(newMax, newY);                    // pin thumb to the right edge
                        return;                                           // handled — do NOT defer to base
                    }
                }
            }
            juce::Viewport::mouseWheelMove(e, wheel);                     // normal scroll otherwise
        }
    };
    ExtendableViewport trackViewport;
    class TrackContainer : public juce::Component {
    public:
        void paint(juce::Graphics& g) override {
            g.fillAll(juce::Colour(0xff1e1e1e));
        }
    };
    TrackContainer trackContainer;
    
    class PlayheadOverlay;  // defined in editor/core/PlayheadOverlay.h (included at the bottom of this file)
    std::unique_ptr<PlayheadOverlay> playheadOverlay;

    class FadeDotOverlay;  // defined in editor/fades/FadeDotOverlay.h (included at the bottom of this file)
    std::unique_ptr<FadeDotOverlay> fadeDotOverlay;

    class EnvelopeDotOverlay;  // defined in editor/envelope/EnvelopeDotOverlay.h (included at the bottom of this file)
    std::unique_ptr<EnvelopeDotOverlay> envelopeDotOverlay;

    class ShortcutsPanel;  // defined in editor/panels/ShortcutsPanel.h (included at the bottom of this file)
    std::unique_ptr<ShortcutsPanel> shortcutsPanel;
    
    class SettingsPanel;  // defined in editor/panels/EditorSettingsPanel.h (included at the bottom of this file)
    std::unique_ptr<SettingsPanel> settingsPanel;

    class EffectsPanel;  // defined in editor/effects/EffectsPanel.h (included at the bottom of this file)
    std::unique_ptr<EffectsPanel> effectsPanel;
    void toggleEffectsPanel(size_t trackIndex, int clipIndex, juce::Point<int> screenPos);

    class TempoPanel;  // defined in editor/tempo/TempoPanel.h (included at the bottom of this file)
    std::unique_ptr<TempoPanel> tempoPanel;
    void showClipTempoPanel(size_t trackIndex, int clipIndex, juce::Point<int> screenPos);

    class NoteShiftToolbar;  // defined in editor/notes/NoteShiftToolbar.h (included at the bottom of this file)
    std::unique_ptr<NoteShiftToolbar> noteShiftToolbar;      // OCT (octave) strip
    std::unique_ptr<NoteShiftToolbar> noteSemitoneToolbar;   // SEMI (semitone) strip, left of OCT

    class NoteResetBar;  // defined in editor/notes/NoteResetBar.h (included at the bottom of this file)
    std::unique_ptr<NoteResetBar> noteResetBar;

    // Single-chip reset bar for the inline VOLUME-ENVELOPE and FADE editors — the "Clear" pill
    // analog of NoteResetBar's chips, floated in the same spot just above the edited clip. One
    // shared instance (the note/envelope/fade editors are mutually exclusive). Hidden unless the
    // matching editor is open AND there is something to clear (Envelope: a non-flat envelope;
    // Fade: a real fade). Clicking it reverts to the editor's default and stays editing.
    class ClipResetBar : public juce::Component {
    public:
        enum class Mode { Envelope, Fade };
        explicit ClipResetBar(MainComponent& parent) : owner(parent) {
            setOpaque(false);
            setInterceptsMouseClicks(true, true);
        }
        void paint(juce::Graphics& g) override;
        void mouseMove(const juce::MouseEvent& e) override;
        void mouseDown(const juce::MouseEvent& e) override;
        void mouseExit(const juce::MouseEvent&) override {
            if (hovered) { hovered = false; repaint(); }
        }
        bool hitTest(int x, int y) override;   // click-through where the chip ducks behind the chrome
        void show(Mode m, size_t trackIndex, int clipIndex);  // re-evaluate + anchor + reveal if applicable
        void hide();
        void refresh();                                       // re-evaluate visibility + repaint
        bool isShown() const { return shown; }

        static constexpr int BAR_HEIGHT = 28;
    private:
        bool chipApplies() const;                  // is there anything to clear for the current clip+mode?
        juce::Rectangle<float> chipBounds() const; // the single pill's local bounds

        MainComponent& owner;
        Mode mode = Mode::Envelope;
        bool shown = false;
        bool hovered = false;
        size_t currentTrackIndex = 0;
        int currentClipIndex = -1;
    };
    std::unique_ptr<ClipResetBar> clipResetBar;

    void showClipEditResetBar(ClipResetBar::Mode mode, size_t trackIndex, int clipIndex);
    void hideClipEditResetBar();
    void refreshClipEditResetBar();
    // Revert the edited clip's volume envelope to a flat 100% baseline WITHOUT leaving the editor
    // (the in-editor "Clear" analog of resetNoteEdits; clearEnvelope tears the editor down instead).
    void resetEnvelopeInEditor(size_t trackIndex, int clipIndex);

    void showNoteShiftToolbars(size_t trackIndex, int clipIndex);  // show/anchor both strips + reset bar
    void hideNoteShiftToolbars();                                  // hide both strips + reset bar
    void refreshNoteShiftToolbars();                               // repaint both (readout + enable) + reset bar
    // Clamped X of the edited clip's right edge, reserving room for BOTH shift strips left of
    // the vertical scrollbar. Shared by the strips and the reset bar so they stay grouped.
    int noteStripAnchorX(size_t trackIndex, int clipIndex);
    // Like noteStripAnchorX but with NO strip reservation — the X the envelope/fade "Clear" chip
    // right-aligns to so it hugs the clip's right edge (rightBound on a wide clip).
    int clipRightEdgeX(size_t trackIndex, int clipIndex);
    // The edited clip's LEFT edge X in owner coords (no clamp). Used to lower-bound the reset chips'
    // LEFT edge so a right-aligned chip never draws past the clip's left edge.
    int clipLeftEdgeX(size_t trackIndex, int clipIndex);
    // The visible clip-content band in owner (window) coords: the region the clip-anchored overlays
    // AND floating editor controls clip themselves to, so they duck behind the tracks menu (left),
    // vertical scrollbar (right), ruler+transport (top) and horizontal scrollbar (bottom). Graces at
    // the scroll origin match the clip's own overhang: at viewPositionX==0 it may overhang the menu by
    // leftGrace, and at viewPositionY==0 (track 1) it may sit in front of the ruler — until you scroll.
    // topThroughRuler: keep the band top at the transport bottom (content ducks behind the transport
    // bar THROUGH the ruler) — used by the reset chips so a tiny scroll doesn't instantly hide them.
    juce::Rectangle<int> timelineOverlayBand(int leftGrace, bool topThroughRuler = false) const;

    class InstrumentPickerPanel;  // defined in editor/panels/InstrumentPickerPanel.h (included at the bottom of this file)
    std::unique_ptr<InstrumentPickerPanel> instrumentPicker;
    // Apply an instrument chosen from the picker to a track (updates the combo display,
    // runs the existing onInstrumentChange pipeline, then closes the picker).
    void selectInstrumentForTrack(size_t trackIndex, const std::string& key);

    class FXClipBrowserPanel;  // defined in editor/panels/FXClipBrowserPanel.h (included at the bottom of this file)
    std::unique_ptr<FXClipBrowserPanel> fxBrowser;
    // Preview a bundled clip's sound (does not add it); insert one onto the selected track.
    void previewFXClip(const FXClipEntry& entry);
    void insertFXClip(const FXClipEntry& entry);
    // Decode-once cache for FX clips (keyed by relative file path) so previewing keeps the
    // message thread instant — decode happens at most once per clip per session.
    std::map<std::string, std::vector<float>> fxClipCache;
    const std::vector<float>& fxClipSamples(const FXClipEntry& entry);

    // LookAndFeel for the right-click clip context menu so it matches the DAW
    // theme instead of using the default JUCE menu styling.
    std::unique_ptr<juce::LookAndFeel> clipContextMenuLookAndFeel;

    // Customizable colors
    juce::Colour customAccentColor = juce::Colour(0xff4a9eff); // Default blue
    juce::Colour customPlayheadColor = juce::Colour(0xffff4444); // Default red
    
    // Helper methods to get colors (returns custom if set, otherwise default)
    juce::Colour getAccentColor() const { return customAccentColor; }
    juce::Colour getPlayheadColor() const { return customPlayheadColor; }
    void setAccentColor(juce::Colour color);
    void setPlayheadColor(juce::Colour color);

    // Audio device management
    bool rescanAudioDevices();  // Re-initializes PortAudio to detect new devices
    bool isAudioBusy() const { return recording || playing || player.isMetronomeRunning(); }

    std::unique_ptr<IconButton> shortcutsButton;
    std::unique_ptr<IconButton> settingsButton;
    
    // Calculate maximum waveform width across all tracks
    int getMaxWaveformWidth() const;
    
    std::unique_ptr<juce::LookAndFeel> lookAndFeelPtr;
    
    static constexpr int WINDOW_WIDTH = 1400;
    static constexpr int WINDOW_HEIGHT = 900;
    static constexpr int TRANSPORT_HEIGHT = 100;
    static constexpr int TIMELINE_HEIGHT = 28;
    static constexpr int TRACK_HEIGHT = 120;
    static constexpr int TRACK_CONTROLS_WIDTH = 150;
    static constexpr int ICON_BUTTON_SIZE = 32;
    static constexpr int ICON_BUTTON_Y = 10;
    static constexpr int ICON_BUTTON_SPACING = 8;
    static constexpr int ICON_RIGHT_MARGIN = 15;
};

// Out-of-line nested class definitions (see forward declarations above).
#include "editor/playback/BpmControl.h"
#include "editor/core/PlayheadOverlay.h"
#include "editor/fades/FadeDotOverlay.h"
#include "editor/envelope/EnvelopeDotOverlay.h"
#include "editor/panels/ShortcutsPanel.h"
#include "editor/panels/EditorSettingsPanel.h"
#include "editor/effects/EffectsPanel.h"
#include "editor/tempo/TempoPanel.h"
#include "editor/notes/NoteShiftToolbar.h"
#include "editor/notes/NoteResetBar.h"
#include "editor/panels/InstrumentPickerPanel.h"
#include "editor/panels/FXClipBrowserPanel.h"
