#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "editor/clips/AudioClip.h"
#include "voice/TrackConversionOverlay.h"

class WaveformComponent : public juce::Component {
public:
    WaveformComponent();
    void paint(juce::Graphics& g) override;

    // Draw the inline fade editor (ramp/fill/rest-lines + the handle dots) for the fade-edited clip
    // in THIS waveform's coordinate space. Called by FadeDotOverlay (with a transform) so the WHOLE
    // fade — line and dots — renders on top of the track-controls column instead of being clipped by
    // the lane viewport. No-op unless this clip is the one being fade-edited.
    void drawFade(juce::Graphics& g, const AudioClip& clip, int clipIndex, float opacity);

    // The handle dots only (length 0/1 + mid 2/3); called at the end of drawFade.
    void drawFadeHandleDots(juce::Graphics& g, const AudioClip& clip, int clipIndex, float opacity);

    // The volume-envelope handle DOTS only (real breakpoints + pinned window-edge dots). Split out of
    // drawVolumeEnvelope so EnvelopeDotOverlay can render them on top of everything (over the clip
    // border, adjacent clips after a cut, and the edit dim) via a coordinate transform; computes its
    // own clip geometry. No-op unless this clip is the one being envelope-edited.
    void drawEnvelopeHandleDots(juce::Graphics& g, const AudioClip& clip, int clipIndex, float opacity);

    // Hit-test the corner + mid handles; returns 0/1 (length), 2/3 (mid curve), or -1. Public so the
    // full-window FadeDotOverlay can grab a dot even where its click falls over the track-controls menu.
    int getFadeHandleAtPosition(int x, int y, int clipIndex) const;

    // Notified (set by MainComponent) whenever the fade dots need a repaint on the overlay — fired on
    // every fade hover/drag/edit so the on-top dot layer stays in sync with the waveform.
    std::function<void()> onFadeVisualChanged;

    // Same idea for the volume-envelope dots: fired on every envelope hover/drag/select so the on-top
    // EnvelopeDotOverlay stays in sync with the waveform.
    std::function<void()> onEnvelopeVisualChanged;
    void mouseMove(const juce::MouseEvent& e) override;
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseDrag(const juce::MouseEvent& e) override;
    void mouseUp(const juce::MouseEvent& e) override;
    void mouseExit(const juce::MouseEvent& e) override;
    
    void setClips(const std::vector<AudioClip>* clipList) { clips = clipList; repaint(); }
    void setRecordingClip(const AudioClip* clip) { recordingClip = clip; }
    void setColor(juce::Colour c);
    void setRecording(bool isRecording);
    void setTrackVolume(float v) { trackVolume = v; repaint(); }

    // Tempo-driven beat grid: drawn down through the track so clips line up with the
    // bars/beats ruler above. Pushed from MainComponent whenever BPM / time-sig change.
    void setGridTempo(float b, int n) { gridBpm = b; gridBeatsPerBar = std::max(1, n); repaint(); }
    void updateAccentColor(juce::Colour color);
    int getPreferredWidth() const;
    bool isRecordingActive() const { return recording; }
    
    // Get clip index at mouse position (-1 if none)
    int getClipIndexAtPosition(int x) const;
    int getHoveredClipIndex() const { return hoveredClipIndex; }
    
    // Drag state
    bool isDraggingClip() const { return draggingClipIndex >= 0; }
    int getDraggingClipIndex() const { return draggingClipIndex; }

    // Reset any tentative/active body-drag state (used when a gesture is taken over by
    // the ⌘ marquee, so a merely-clicked clip doesn't linger as a half-armed drag).
    void cancelInteractions() {
        pendingDragClipIndex = -1;
        dragReady = false;
        draggingClipIndex = -1;
        smoothedDragInitialized = false;
        setMouseCursor(juce::MouseCursor::NormalCursor);
        repaint();
    }
    int getDragPosition() const { return dragPosition; }
    int getDragOffsetX() const { return dragOffsetX; } // Get the drag offset (where user clicked within clip)
    bool hasPendingDrag() const { return pendingDragClipIndex >= 0; } // Check if waiting for drag threshold

    // Selection state
    bool hasSelectedClip() const { return selectedClipIndex >= 0; }
    int getSelectedClipIndex() const { return selectedClipIndex; }

    // Resize state
    bool isResizingClip() const { return resizingClipIndex >= 0; } // Check if clip is being resized

    // Raise a clip to draw on top during a tempo live-drag (see tempoRaiseClipIndex). -1 = none.
    void setTempoRaiseClipIndex(int idx) {
        if (tempoRaiseClipIndex != idx) { tempoRaiseClipIndex = idx; repaint(); }
    }

    // Public method to draw a clip preview (for drag preview purposes)
    void drawClipPreview(juce::Graphics& g, const AudioClip& clip, float opacity = 1.0f) {
        drawClip(g, clip, -2, opacity); // -2 = preview index
    }
    
    // Set drag preview for cross-track dragging
    void setDragPreview(const AudioClip* previewClip, int previewPosition) {
        dragPreviewClip = previewClip;
        dragPreviewPosition = previewPosition;
        repaint();
    }
    
    void clearDragPreview() {
        dragPreviewClip = nullptr;
        dragPreviewPosition = -1;
        repaint();
    }
    
    // Callback for clip deletion
    std::function<void(int)> onDeleteClip;
    
    // Callback for clip drag (called during drag to update position)
    // Parameters: clipIndex, newPosition (in samples), isDragging
    std::function<void(int, int, bool)> onClipDrag;
    
    // Callback for clip resize (called during resize to trim/extend clip)
    // Parameters: clipIndex, newStartPosition, newLength (in samples), isResizing, isRightEdge
    std::function<void(int, int, int, bool, bool)> onClipResize;
    
    // Callback to check if a clip is being cross-track dragged (to hide it on source track)
    std::function<bool(int)> isClipCrossTrackDragged;

    // Callback for clip selection (single click)
    std::function<void(int)> onSelectClip;

    // Callback for clip context menu (right-click)
    // Parameters: clipIndex, screenPosition
    std::function<void(int, juce::Point<int>)> onClipContextMenu;

    // Callback to check if clip has effects (for FX button display)
    // Parameters: clipIndex
    // Returns: number of effects on the clip's mixer track
    std::function<int(int)> onGetClipEffectsCount;

    // Callback for volume-envelope edits (crescendo/decrescendo breakpoints).
    // Parameters: clipIndex, pointIndex, sampleOffset (base samples), gain (linear),
    //             action (0=move, 1=add, 2=delete), isDragging
    std::function<void(int, int, int, float, int, bool)> onEnvelopeChange;

    // Which clip (if any) currently shows the on-clip envelope editor with draggable
    // handles. -1 = none. Set by MainComponent::toggleEnvelopeEditMode.
    void setEnvelopeEditClip(int index) { envelopeEditClipIndex = index; envelopeDragPointIndex = -1; envelopeDragNeedsBake = false; envelopeEdgeDrag = 0; envelopeEdgeSpawned = false; envelopeGestureDirty = false; envelopeHoveredPointIndex = -1; envelopeSelectedPointIndex = -1; repaint(); }
    int getEnvelopeEditClip() const { return envelopeEditClipIndex; }
    bool isEditingEnvelope() const { return envelopeEditClipIndex >= 0; }

    // The breakpoint last clicked (persists after the click) — Delete removes this one.
    int getEnvelopeSelectedPoint() const { return envelopeSelectedPointIndex; }
    void setEnvelopeSelectedPoint(int i) { envelopeSelectedPointIndex = i; repaint(); if (onEnvelopeVisualChanged) onEnvelopeVisualChanged(); }

    // Callback for a fade-handle edit (Fade In / Out mode). Parameters:
    // clipIndex, handle (0=fade-in length, 1=fade-out length, 2=fade-in mid-curve, 3=fade-out
    // mid-curve), newLenSamples (visible-`data` samples; or midpoint-gain*1000 for action 5),
    // action (0=set length+top, 3=finish/exit, 5=set curve), isDragging, newTopGainMilli
    // (top/completion gain*1000 for a length drag; -1 = leave top unchanged). Set by MainComponent.
    std::function<void(int, int, int, int, bool, int)> onFadeChange;

    // Which clip (if any) shows the inline fade editor with draggable corner handles.
    // -1 = none. Set by MainComponent::toggleFadeEditMode.
    void setFadeEditClip(int index) { fadeEditClipIndex = index; fadeDragHandle = -1; fadeHoveredHandle = -1; repaint(); }
    int getFadeEditClip() const { return fadeEditClipIndex; }
    bool isEditingFades() const { return fadeEditClipIndex >= 0; }

    // Callback for a per-note pitch edit (Edit Notes mode). Parameters:
    // clipIndex, noteIndex, newMidiPitch, isDragging. noteIndex < 0 is the
    // "finish/exit" sentinel (used when the user clicks off the clip).
    std::function<void(int, int, int, bool)> onNoteEdited;

    // Live audio audition of a note's pitch (Edit Notes mode). Parameters:
    // clipIndex, noteIndex, pitch, gestureStart. Fired on note mouseDown (gestureStart=true,
    // primes the cache + plays the current pitch) and on each new semitone during a drag.
    std::function<void(int, int, int, bool)> onNotePreview;

    // Which clip (if any) shows the inline note (piano-roll) editor. -1 = none.
    // Set by MainComponent::toggleNoteEditMode.
    void setNoteEditClip(int index) { noteEditClipIndex = index; noteDragIndex = -1; noteDragEngaged = false; noteHoveredIndex = -1; noteSelectedIndex = -1; repaint(); }
    int getNoteEditClip() const { return noteEditClipIndex; }
    bool isEditingNotes() const { return noteEditClipIndex >= 0; }

    // Transient octave-shift cue: when all notes shift up/down an octave, the bars give a
    // small directional bump and ease back to rest (no permanent displacement). dir = +1 up
    // / -1 down. Driven by MainComponent's 60 FPS timer while active.
    void flashNoteShift(int dir) {
        noteShiftFlashDir = dir;
        noteShiftFlashStartMs = juce::Time::getMillisecondCounterHiRes();
        repaint();
    }
    bool isNoteShiftFlashActive() const {
        return noteShiftFlashDir != 0
            && (juce::Time::getMillisecondCounterHiRes() - noteShiftFlashStartMs) < kNoteShiftFlashMs;
    }

    // Signed pixel offset for the bars right now (0 when inactive). Up = screen-up (negative).
    float noteShiftFlashOffsetPx() const {
        if (!isNoteShiftFlashActive()) return 0.0f;
        const float t = static_cast<float>(
            (juce::Time::getMillisecondCounterHiRes() - noteShiftFlashStartMs) / kNoteShiftFlashMs);
        return -static_cast<float>(noteShiftFlashDir) * 5.0f
               * std::sin(juce::jlimit(0.0f, 1.0f, t) * juce::MathConstants<float>::pi);
    }

    // Points at MainComponent::noteEditAnalyzing so the editor can show "Analyzing…"
    // while a detect-only pass populates the clip's notes.
    const bool* noteAnalyzingFlag = nullptr;
    void setNoteAnalyzingFlag(const bool* f) { noteAnalyzingFlag = f; }

    // Points at MainComponent::noteSpinnerAngle — MainComponent's 60 FPS timer advances
    // it (and repaints this lane) only while analyzing, so the "Analyzing notes…" state
    // shows the same animated arc spinner as TrackConversionOverlay.
    const float* noteSpinnerAngle = nullptr;
    void setNoteSpinnerAngle(const float* a) { noteSpinnerAngle = a; }

    // Selected clip state
    int selectedClipIndex = -1;  // Currently selected clip on this waveform
    void setSelectedClipIndex(int index) { selectedClipIndex = index; repaint(); }

    // Multi-selection (mass-select) — points at MainComponent::selectedClipIds.
    // A clip is part of the group highlight when its stable clipId is in this set.
    const std::set<uint64_t>* selectedClipIds = nullptr;
    void setSelectedClipIds(const std::set<uint64_t>* ids) { selectedClipIds = ids; repaint(); }

    // Points at MainComponent::groupDragActive. While a group drag is in progress the
    // selected clips' stationary originals are hidden here (the moving ghost is drawn
    // by the PlayheadOverlay instead), so the group visibly lifts off and moves.
    const bool* groupDragActiveFlag = nullptr;
    void setGroupDragActiveFlag(const bool* flag) { groupDragActiveFlag = flag; }

    // Spectrogram visualization toggle
    bool showSpectrogram = false;
    void setShowSpectrogram(bool show) { showSpectrogram = show; repaint(); }
    bool isSpectrogramVisible() const { return showSpectrogram; }

    // Instrument label shown in top-right of each clip
    void setInstrumentName(const std::string& name) {
        if (currentInstrumentName != name) {
            currentInstrumentName = name;
            repaint();
        }
    }

private:
    void drawClip(juce::Graphics& g, const AudioClip& clip, int clipIndex, float opacity = 1.0f);
    void drawClipSpectrogram(juce::Graphics& g, const AudioClip& clip, int clipIndex);

    // ===== Per-clip waveform peak cache (perf: keep scroll/playback flat in clip count) =====
    // One normalized peak per ~half-pixel column across each clip's FULL width, with the
    // amplitude boost + clip/track volume + the volume envelope baked in. Built once and
    // reused until a clip's shape fingerprint changes (data/fx/volume/envelope/length), then
    // sliced to the visible columns each paint — so painting N clips avoids re-scanning N
    // audio buffers or running the per-point envelope search every frame. Live FX preview and the
    // recording/cross-track-preview clips bypass this and scan the visible span directly.
    struct CachedPeaks { uint64_t key = 0; std::vector<float> peaks; };
    std::unordered_map<uint64_t /*clipId*/, CachedPeaks> waveformPeakCache;
    void buildClipPeaks(const AudioClip& clip, std::vector<float>& out) const;
    const std::vector<float>& ensureClipPeaks(const AudioClip& clip);
    void pruneClipPeakCache(); // drop cache entries for clips that no longer exist

    const std::vector<AudioClip>* clips = nullptr;
    const AudioClip* recordingClip = nullptr;
    juce::Colour waveformColor;
    juce::Colour currentAccentColor; // Store current accent color for clip borders
    std::string currentInstrumentName; // Track's instrument name, drawn on each clip
    float trackVolume = 1.0f; // Drives visual amplitude in drawClip
    float gridBpm = 120.0f;      // Tempo driving the beat grid drawn through this lane
    int gridBeatsPerBar = 4;     // Time-signature numerator (downbeat every N beats)
    bool recording;
    int hoveredClipIndex = -1;
    std::chrono::steady_clock::time_point recordingStartTime;
    static constexpr float PIXELS_PER_SAMPLE = 120.0f / 44100.0f;
    
    // Drag state
    int draggingClipIndex = -1;
    int dragStartX = 0;
    int dragStartPosition = 0; // Original startPosition of dragged clip
    int dragPosition = 0; // Current drag position in samples
    int dragOffsetX = 0; // Offset from click position to clip start
    int smoothedDragPosition = 0; // Smoothed drag position for smooth movement
    bool smoothedDragInitialized = false; // True after first drag frame to properly initialize smoothing

    // Drag arming state - a body click becomes a move once the cursor travels far enough.
    int pendingDragClipIndex = -1; // Clip waiting for drag threshold before move starts
    std::chrono::steady_clock::time_point mouseDownTime; // When mouse was pressed
    bool dragReady = false; // True once the drag threshold has been crossed
    
    // Cross-track drag preview
    const AudioClip* dragPreviewClip = nullptr;
    int dragPreviewPosition = -1;
    
    // Index of the clip whose tempo is being live-dragged. While >= 0 it is deferred and
    // drawn LAST so a clip stretched longer floats ON TOP of its (right) neighbor instead
    // of behind it — same idea as the resize-on-top behavior. -1 = none.
    int tempoRaiseClipIndex = -1;

    // Resize state
    int resizingClipIndex = -1; // -1 = not resizing, >= 0 = resizing this clip
    bool resizeEdge = false; // false = left edge, true = right edge
    int resizeStartX = 0; // Mouse X position when resize started
    int originalResizeStartPosition = 0; // Original clip start position when resize started
    int originalResizeLength = 0; // Original clip length when resize started
    std::vector<float> originalResizeData; // Original clip data for undo
    int smoothedResizePosition = 0; // Smoothed resize position to prevent glitching
    int lastResizePosition = 0; // Last resize position for smoothing

    // Helper method to check if mouse is near clip edge
    int getClipEdgeAtPosition(int x, int clipIndex) const; // Returns -1 = no edge, 0 = left edge, 1 = right edge

    // Find the resize edge nearest pixel x across ALL clips. When two adjacent clips share a
    // boundary (a cut), the contested boundary is split by cursor side so BOTH edges are grabbable:
    // x left of the boundary -> the left clip's right edge; x right of it -> the right clip's left
    // edge. Returns true and fills outClipIndex / outEdgeType (0 = left edge, 1 = right edge).
    bool findResizeEdge(int x, int& outClipIndex, int& outEdgeType) const;

    // ===== Volume envelope (crescendo/decrescendo) editor state =====
    int envelopeEditClipIndex = -1;     // Clip whose inline envelope editor is active (-1 = none)
    int envelopeDragPointIndex = -1;    // Breakpoint being dragged (-1 = none; < -1 = a virtual edge, see below)
    int envelopeHoveredPointIndex = -1; // Breakpoint under the cursor (-1 = none)
    int envelopeSelectedPointIndex = -1; // Last-clicked breakpoint; Delete removes it (-1 = none)
    static constexpr float ENVELOPE_HANDLE_RADIUS = 5.5f; // base handle radius (px)

    // After a CUT the window sits between the inherited (off-window) end points, so no real dot
    // is in-window. We draw a "pinned" dot at each window edge and let it be grabbed; the first
    // real drag bakes the section into its own curve (mirrors the fade editor's pinned dot). These
    // sentinel drag indices mark that a pinned edge (not a real point) is being grabbed.
    static constexpr int kEnvEdgeLeft  = -2;   // envelopeDragPointIndex value: left pinned edge
    static constexpr int kEnvEdgeRight = -3;   // ... right pinned edge
    bool envelopeDragNeedsBake = false;        // a pinned-edge grab that hasn't baked in-window yet

    // This drag started on a window-EDGE dot (seeded endpoint at W0/W1, or a pinned edge). Dragging
    // it INWARD spawns a new independent dot (this clears to 0 and the drag hands off to that dot),
    // leaving the edge anchored; a pure up/down drag adjusts the edge dot's own height in place.
    int   envelopeEdgeDrag       = 0;          // 0 = not an edge drag, 1 = left edge, 2 = right edge
    bool  envelopeEdgeSpawned    = false;      // within an edge gesture: dragging the spawned inner dot

                                               // (push it back onto the edge to delete it + drag the edge)
    // ANY isDragging=true envelope mutation happened this gesture. mouseUp uses it to fire the
    // final !isDragging commit (the only player-audio rebuild) even when the drag index died
    // mid-gesture — otherwise fast edge in/out sequences leave the audible envelope stale while
    // the dots/waveform look right, and stale edge flags leak into the next gesture.
    bool  envelopeGestureDirty   = false;

    // Map a clip's base-sample offset / linear gain to on-clip pixel coordinates and back.
    float envelopeOffsetToX(const AudioClip& clip, int sampleOffset) const;
    float envelopeGainToY(float gain, float clipY, float clipHeight) const;
    int   envelopeXToOffset(const AudioClip& clip, int x) const;     // clamped to [0, data-1]
    float envelopeYToGain(int y, float clipY, float clipHeight) const; // clamped to [0, MAX]

    // Hit-test a breakpoint handle; returns point index or -1.
    int getEnvelopePointAtPosition(int x, int y, int clipIndex) const;

    // Hit-test a "pinned" window-edge dot (only drawn when that edge has no real point, i.e. after
    // a cut/trim). Returns 0 = left edge, 1 = right edge, -1 = none.
    int getEnvelopeEdgeHandleAtPosition(int x, int y, int clipIndex) const;

    // True when pixel x falls within the on-screen extent of the clip being edited.
    bool isXInEnvelopeEditClip(int x) const;
    void drawVolumeEnvelope(juce::Graphics& g, const AudioClip& clip, int clipIndex,
                            float clipStartX, float clipWidth, float opacity);

    // ===== Fade in / out editor state =====
    int fadeEditClipIndex = -1;   // Clip whose inline fade editor is active (-1 = none)
    int fadeDragHandle = -1;      // Dot being dragged (-1 = none; 0/1 = fade-in/out length, 2/3 = mid)
    int fadeHoveredHandle = -1;   // Dot under the cursor (-1 = none; 0..3)

    // Grab snapshot for DELTA-based handle editing: a fade cut before it completes is a window into a
    // longer absolute curve, so its handles are clamped proxies that don't match the authored anchors.
    // Editing as a delta from the grab point makes a click an exact no-op and a small drag a small,
    // 1:1 change (and preserves the off-screen anchor). For an uncut fade the grab equals the authored
    // value so this is identical to absolute editing. Captured on mouseDown, applied in mouseDrag.
    int   fadeDragGrabX = 0;           // cursor X at grab (X delta baseline for both dots)
    bool  fadeDragExisted = false;     // did the grabbed fade exist at grab? (edit vs create-from-rest)
    int   fadeDragOrigInnerBase = 0;   // length dot: fadeInEndBase (h0) / fadeOutStartBase (h1) at grab
    float fadeDragOrigTopGain = 1.0f;  // length dot: completion gain at grab (Y delta baseline)
    int   fadeDragOrigMidBase = 0;     // mid dot: fadeIn/OutMidBase at grab (X delta baseline)
    float fadeDragOrigMidGain = 0.0f;  // mid dot: fadeIn/OutMidGain at grab (Y delta baseline)
    float fadeDragGrabGain = 0.0f;     // fadeYToGain(grabY) at grab (Y delta baseline for both dots)
    bool  fadeDragNeedsBake = false;   // grabbed fade has an off-screen anchor -> bake in-window on 1st drag
    bool  fadeDragBaked = false;       // off-screen fade already baked in-window this drag (once)

    // Screen X of a fade handle (the inner end of a fade, where gain reaches full). Reuses
    // the envelope X mapping by converting the visible-domain handle to original-audio domain.
    float fadeHandleX(const AudioClip& clip, int handle) const;

    // Map a fade gain (0..1) to a screen Y in the clip's fade band — shared by drawFade (the ramp)
    // and fadeHandlePos (the dot) so the handle always sits exactly on the ramp's drawn end.
    float fadeGainToY(float gain) const;
    float fadeYToGain(float y) const;   // inverse of fadeGainToY (mid-dot vertical drag -> gain)

    // On-screen centre of a fade handle DOT: fadeHandleX, but inset from the side edge + dropped
    // below the top so a zero/short fade parks the dot visibly inside the corner (not clipped).
    juce::Point<float> fadeHandlePos(const AudioClip& clip, int handle) const;

    // Whether a fade handle should be shown/grabbed: hides a too-narrow mid (curve) dot and a
    // zero-fade rest dot that would collide with the other fade's dot (small-clip clean-up).
    bool fadeHandleVisible(const AudioClip& clip, int handle) const;
    bool isXInFadeEditClip(int x) const;

    // ===== Per-note pitch editor ("Edit Notes" mode) state =====
    int noteEditClipIndex = -1;  // Clip whose inline note editor is active (-1 = none)
    int noteDragIndex = -1;      // Note being pitch-dragged (-1 = none)
    int noteHoveredIndex = -1;   // Note under the cursor (-1 = none)
    int noteSelectedIndex = -1;  // Last-clicked note (-1 = none)

    // Click-to-listen wiggle room: a press just auditions the note as-is; pitch editing engages
    // only after the cursor passes a vertical dead zone, then moves the pitch as a DELTA from
    // the note's own pitch anchored at the grab point. The zone is two-tier by press duration:
    // a quick press keeps the full zone (a bare click, even with jitter, never re-pitches the
    // note it was meant to play), while a press held past kNoteHoldEngageMs is edit intent, so
    // only a small jitter guard remains and the drag engages almost immediately.
    static constexpr int kNoteDragDeadZonePx = 6;   // ~half a note bar's height (quick press)
    static constexpr int kNoteHoldEngageMs   = 200; // press held this long signals edit intent
    static constexpr int kNoteHoldDeadZonePx = 2;   // jitter guard once the press is a hold
    int  noteDragGrabY     = 0;      // press Y (the delta anchor)
    int  noteDragGrabPitch = 60;     // grabbed note's UNSHIFTED midiPitch at press
    bool noteDragEngaged   = false;  // cursor has left the dead zone this gesture

    // Transient octave-shift cue (see flashNoteShift): a brief directional bar bump.
    static constexpr double kNoteShiftFlashMs = 220.0;
    double noteShiftFlashStartMs = 0.0;
    int    noteShiftFlashDir = 0;  // +1 up / -1 down / 0 inactive

    // Fixed visible pitch window (MIDI lo..hi) for the piano roll, derived from the clip's
    // ORIGINAL detected pitches (detectedPitch) ± ~1 octave — so it's identical every time
    // the editor opens and a drag never re-scales it (no octave creep).
    void noteEditPitchRange(const AudioClip& clip, int& lo, int& hi) const;
    float notePitchToY(int pitch, int lo, int hi, float clipY, float clipHeight) const;
    int   noteYToPitch(int y, int lo, int hi, float clipY, float clipHeight) const;
    int   getNoteAtPosition(int x, int y, int clipIndex) const;  // note index or -1

    // Move-intent hit test: a click clearly above/below a bar (every listen halo already
    // missed) but within its horizontal span targets a NEW pitch row for that note. Returns
    // the vertically nearest X-matching note, or -1 (so off-note clicks still deselect).
    int   getNoteMoveTargetAtPosition(int x, int y, int clipIndex) const;
    bool  isXInNoteEditClip(int x) const;

    // On-clip rectangle for one note's bar: time extent (clamped to the visible window)
    // widened to a minimum so a trimmed/cut note stays visible + grabbable, and the pitch
    // row from the frozen scale. Shared by drawNoteEdits + getNoteAtPosition so the drawn
    // bar and the grab target match.
    // Width (px) needed to fit a note's name label (text + padding); shared by draw +
    // hit-test so they agree on bar sizing.
    float noteNameWidth(int midiPitch) const;

    // Bar rect for one note = its TRUE on-screen extent [start,end] (tempo-aware via
    // renderScale), widened only if shorter than its name (minNameWidth) so the full name
    // always fits, pinned inside the clip. Always valid — every note is drawn; bars may
    // overlap when notes are small/close (accepted).
    juce::Rectangle<float> noteBarRect(const AudioClip& clip, const AudioClip::DetectedNote& n,
                                       float minNameWidth, int lo, int hi,
                                       float clipStartX, float clipEndX,
                                       float clipY, float clipHeight) const;
    void  drawNoteEdits(juce::Graphics& g, const AudioClip& clip, int clipIndex,
                        float clipStartX, float clipWidth, float opacity);
};
