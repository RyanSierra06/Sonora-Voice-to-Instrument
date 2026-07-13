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

// Whether shifting the note-edited clip's COMBINED transpose by deltaSemis would keep the
// full +/-1-octave drag window (min/max detected pitch +/- 12) inside valid MIDI range.
// Drives the toolbar/keyboard enable state so the view never has to clamp (and thus never
// collapses) at the extremes. The combined transpose is checked so the OCT strip respects an
// active SEMI shift and vice-versa.
bool MainComponent::canShiftNotesBy(int deltaSemis) const {
    if (noteEditTrack < 0 || noteEditTrack >= static_cast<int>(tracks.size())) return false;
    if (noteEditClipIdx < 0 ||
        noteEditClipIdx >= static_cast<int>(tracks[noteEditTrack].clips.size())) return false;
    const auto& clip = tracks[noteEditTrack].clips[noteEditClipIdx];
    if (clip.detectedNotes.empty()) return false;
    int mn = 127, mx = 0;
    for (const auto& n : clip.detectedNotes) {
        mn = std::min(mn, n.detectedPitch);
        mx = std::max(mx, n.detectedPitch);
    }
    const int newTotal = clip.totalNoteShiftSemis() + deltaSemis;
    return (mn - 12 + newTotal) >= 0 && (mx + 12 + newTotal) <= 127;
}

bool MainComponent::canShiftNotesOctave(int dir) const   { return dir != 0 && canShiftNotesBy(dir * 12); }

bool MainComponent::canShiftNotesSemitone(int dir) const { return dir != 0 && canShiftNotesBy(dir); }

// Shift EVERY note in the note-edited clip by stepSemis (added to octaveDelta/semitoneDelta).
// The window only TRANSLATES, so the bars stay pixel-identical and only the labels (and
// rendered pitch) move. Single undo step; saveUndoState BEFORE mutating so undo restores the
// old shift and the old baked audio together (no re-render flicker). Refreshes BOTH strips
// since each one's enable state depends on the combined transpose.
bool MainComponent::shiftAllNotesOctave(int dir) {
    if (!canShiftNotesOctave(dir)) return false;
    const size_t trackIndex = static_cast<size_t>(noteEditTrack);
    const int clipIndex = noteEditClipIdx;
    saveUndoState(dir > 0 ? "Shift notes up an octave" : "Shift notes down an octave");
    tracks[trackIndex].clips[clipIndex].noteOctaveShift += dir;
    if (trackIndex < trackLanes.size() && trackLanes[trackIndex])
        if (auto* w = trackLanes[trackIndex]->getWaveformComponent())
            w->flashNoteShift(dir);  // small directional bar bump; labels update immediately
    queueNoteEditRender(trackIndex, clipIndex);  // bake the shifted pitches into audio
    scheduleProjectAutoSave();
    refreshNoteShiftToolbars();  // update enable states + readout on both strips
    return true;
}

bool MainComponent::shiftAllNotesSemitone(int dir) {
    if (!canShiftNotesSemitone(dir)) return false;
    const size_t trackIndex = static_cast<size_t>(noteEditTrack);
    const int clipIndex = noteEditClipIdx;
    saveUndoState(dir > 0 ? "Shift notes up a semitone" : "Shift notes down a semitone");
    tracks[trackIndex].clips[clipIndex].noteSemitoneShift += dir;
    if (trackIndex < trackLanes.size() && trackLanes[trackIndex])
        if (auto* w = trackLanes[trackIndex]->getWaveformComponent())
            w->flashNoteShift(dir);  // small directional bar bump; labels update immediately
    queueNoteEditRender(trackIndex, clipIndex);  // bake the shifted pitches into audio
    scheduleProjectAutoSave();
    refreshNoteShiftToolbars();  // update enable states + readout on both strips
    return true;
}

// Zero the octave (or semitone) transpose on the note-edited clip. Mirrors shiftAllNotes*:
// one undo step captured BEFORE mutating so undo restores the old shift + old baked audio
// together, then re-render. No-op (false) if already 0 so the reset glyph self-hides.
bool MainComponent::resetNoteOctaveShift() {
    if (!isNoteEditing()) return false;
    const size_t trackIndex = static_cast<size_t>(noteEditTrack);
    const int clipIndex = noteEditClipIdx;
    if (tracks[trackIndex].clips[clipIndex].noteOctaveShift == 0) return false;
    saveUndoState("Reset octave shift");
    tracks[trackIndex].clips[clipIndex].noteOctaveShift = 0;
    queueNoteEditRender(trackIndex, clipIndex);  // bake the un-shifted pitches into audio
    scheduleProjectAutoSave();
    refreshNoteShiftToolbars();  // update enable states + readout on both strips
    return true;
}

bool MainComponent::resetNoteSemitoneShift() {
    if (!isNoteEditing()) return false;
    const size_t trackIndex = static_cast<size_t>(noteEditTrack);
    const int clipIndex = noteEditClipIdx;
    if (tracks[trackIndex].clips[clipIndex].noteSemitoneShift == 0) return false;
    saveUndoState("Reset semitone shift");
    tracks[trackIndex].clips[clipIndex].noteSemitoneShift = 0;
    queueNoteEditRender(trackIndex, clipIndex);  // bake the un-shifted pitches into audio
    scheduleProjectAutoSave();
    refreshNoteShiftToolbars();  // update enable states + readout on both strips
    return true;
}

// Undo every per-note pitch drag on a clip: restore each note to its key-snapped baseline
// (midiPitch = detectedPitch) and clear the edited flag. detectedPitch/rawPitch are left
// untouched, so the active key change (and the global octave/semitone transpose, re-applied
// by queueNoteEditRender) stay in place — only the manual drags are removed.
void MainComponent::resetNoteEdits(size_t trackIndex, int clipIndex) {
    if (trackIndex >= tracks.size() || clipIndex < 0 ||
        clipIndex >= static_cast<int>(tracks[trackIndex].clips.size())) {
        return;
    }
    auto& clip = tracks[trackIndex].clips[clipIndex];
    if (!clip.hasEditedNotes()) return;

    saveUndoState("Reset notes");
    for (auto& n : clip.detectedNotes) {
        n.midiPitch = n.detectedPitch;
        n.edited = false;
    }
    queueNoteEditRender(trackIndex, clipIndex);  // re-render from the baseline notes
    scheduleProjectAutoSave();

    if (trackIndex < trackLanes.size() && trackLanes[trackIndex])
        if (auto* w = trackLanes[trackIndex]->getWaveformComponent())
            w->repaint();
    refreshNoteShiftToolbars();  // also refreshes the reset bar (its "Notes" chip now drops out)
}

// Queue a detect-only job to populate clip.detectedNotes (no audio rendered). Used when
// the editor opens on a clip with no notes yet.
void MainComponent::requestNoteDetection(size_t trackIndex, int clipIndex) {
    if (trackIndex >= tracks.size() || clipIndex < 0 ||
        clipIndex >= static_cast<int>(tracks[trackIndex].clips.size())) {
        return;
    }
    auto& clip = tracks[trackIndex].clips[clipIndex];
    if (clip.isFxClip || !instrumentProcessor) return;
    if (!instrumentProcessor->isPipelineAvailable()) return;
    if (clip.clipId == 0) clip.clipId = makeClipId();

    const auto& voiceData = clip.originalData.empty() ? clip.data : clip.originalData;
    if (voiceData.empty()) return;

    // Match the clip's actual instrument + key so the reported (rendered) pitch lines
    // up with what the clip currently plays (so the editor isn't off on a keyed clip).
    const std::string& trackInstrument = tracks[trackIndex].instrumentName;
    const std::string renderInstrument =
        (trackInstrument == "Voice") ? std::string("autotune") : trackInstrument;
    const int effKeyRoot = (clip.clipKeyRoot == -2) ? projectKeyRoot : clip.clipKeyRoot;
    const juce::String effScale = (clip.clipKeyRoot == -2) ? projectScale : clip.clipScale;

    instrumentProcessor->cancelJobsForClip(clip.clipId);

    VoiceToInstrumentProcessor::Job job;
    job.clipId = clip.clipId;
    job.trackIndex = trackIndex;
    job.instrument = renderInstrument;
    job.voiceData = voiceData;
    job.keyRoot = effKeyRoot;
    job.scale = effScale.toStdString();
    job.detectOnly = true;

    noteEditAnalyzing = true;
    noteSpinnerAngle = 0.0f;  // spinner arc always starts at the same phase
    instrumentProcessor->queueJob(std::move(job));
}
