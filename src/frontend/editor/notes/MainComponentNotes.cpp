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

// ===== Per-note pitch editor ("Edit Notes" mode) =====
bool MainComponent::isClipInNoteEdit(size_t trackIndex, int clipIndex) const {
    if (trackIndex >= trackLanes.size() || !trackLanes[trackIndex]) return false;
    if (auto* w = trackLanes[trackIndex]->getWaveformComponent())
        return w->getNoteEditClip() == clipIndex;
    return false;
}

WaveformComponent* MainComponent::noteEditWaveform() const {
    if (noteEditTrack < 0 || noteEditTrack >= static_cast<int>(trackLanes.size())
        || !trackLanes[noteEditTrack])
        return nullptr;
    return trackLanes[noteEditTrack]->getWaveformComponent();
}

void MainComponent::commitAndClearNoteEditors() {
    for (size_t t = 0; t < trackLanes.size(); ++t) {
        if (!trackLanes[t]) continue;
        if (auto* w = trackLanes[t]->getWaveformComponent())
            w->setNoteEditClip(-1);  // also repaints the lane
    }
    noteEditTrack = -1;
    noteEditClipIdx = -1;
    noteEditAnalyzing = false;
    // Reset per-gesture state; KEEP notePreviewBank cached so re-opening the same instrument's
    // editor is a pure in-memory lookup (ensureNoteBank reloads only on an instrument change).
    notePreviewVoiceSeg.clear();
    notePreviewLastPitch = -1000;
    player.stopPreview();  // silence a lingering note audition (leaves the shared stream open)
    hideNoteShiftToolbars();
    if (playheadOverlay) playheadOverlay->repaint();
}

// Open (or close) the inline on-clip note editor for one clip. Only one clip can be in
// note-edit mode at a time. Mirrors toggleEnvelopeEditMode's modal entry.
void MainComponent::toggleNoteEditMode(size_t trackIndex, int clipIndex) {
    if (trackIndex >= tracks.size() || clipIndex < 0 ||
        clipIndex >= static_cast<int>(tracks[trackIndex].clips.size())) {
        return;
    }

    const bool alreadyEditing = isClipInNoteEdit(trackIndex, clipIndex);

    // Note, volume, and fade editors are mutually exclusive — close any other open editor.
    if (isEnvelopeEditing()) commitAndClearEnvelopeEditors();
    if (isFadeEditing()) commitAndClearFadeEditors();
    commitAndClearNoteEditors();

    if (!alreadyEditing) {
        // Enter the focused MODAL state: stop playback, hide floating panels, dim
        // everything but this clip (handled in PlayheadOverlay::paint).
        if (playing) onPlayClick();
        if (effectsPanel && effectsPanel->isVisible())   effectsPanel->hide();
        if (settingsPanel && settingsPanel->isVisible()) settingsPanel->hide();
        if (shortcutsPanel && shortcutsPanel->isVisible()) shortcutsPanel->hide();
        if (tempoPanel && tempoPanel->isVisible())       tempoPanel->setVisible(false);

        noteEditTrack = static_cast<int>(trackIndex);
        noteEditClipIdx = clipIndex;

        // Populate notes if this clip has none yet (legacy converted clip, or a raw
        // voice clip). The detect-only result lands via onJobComplete and repaints.
        auto& clip = tracks[trackIndex].clips[clipIndex];
        if (!clip.hasDetectedNotes())
            requestNoteDetection(trackIndex, clipIndex);

        // Make sure the instrument's audition bank is in memory (normally a no-op or a
        // milliseconds disk read — bake-on-convert already persisted the rendered notes).
        ensureNoteBankForClip(trackIndex, clipIndex);

        if (trackIndex < trackLanes.size() && trackLanes[trackIndex])
            if (auto* w = trackLanes[trackIndex]->getWaveformComponent())
                w->setNoteEditClip(clipIndex);

        if (playheadOverlay) { playheadOverlay->toFront(false); playheadOverlay->repaint(); }

        // Octave/semitone-shift toolbars — shown AFTER the overlay is fronted so their buttons
        // sit on top of the dim and receive clicks (rather than the overlay's exit-on-click-off).
        showNoteShiftToolbars(trackIndex, clipIndex);
    }

    if (trackIndex < trackLanes.size() && trackLanes[trackIndex])
        trackLanes[trackIndex]->getWaveformComponent()->repaint();

    if (statusLabel) {
        statusLabel->setText(alreadyEditing ? "Note editing off"
                                            : "Editing notes - drag a note up/down to change its pitch; click off to finish",
                             juce::dontSendNotification);
        statusLabel->setColour(juce::Label::textColourId, getAccentColor());
    }
}

// Extract a note's rendered mono segment [startOffset,endOffset]. Instruments read the FULL
// base-domain take (instrumentData) directly; voice (or an instrument without instrumentData)
// reads the trimmed window (clip.data) via the base->data map (idx = baseOffset - dataSrcOffset,
// like noteBarRect). Returns {} if the note has no audio in range.
static std::vector<float> extractNoteSegment(const AudioClip& clip,
                                             const AudioClip::DetectedNote& note, bool preferFull) {
    if (preferFull && !clip.instrumentData.empty()) {
        const int n = static_cast<int>(clip.instrumentData.size());
        const int s0 = juce::jlimit(0, n, note.startOffset);
        const int s1 = juce::jlimit(0, n, note.endOffset);
        if (s1 <= s0) return {};
        return std::vector<float>(clip.instrumentData.begin() + s0, clip.instrumentData.begin() + s1);
    }
    const int W0 = clip.dataSrcOffset;
    const int dataSize = static_cast<int>(clip.data.size());
    const int W1 = W0 + std::max(0, dataSize - 1);
    const int s0 = juce::jlimit(0, dataSize, std::max(note.startOffset, W0) - W0);
    const int s1 = juce::jlimit(0, dataSize, std::min(note.endOffset,   W1) - W0);
    if (s1 <= s0) return {};
    return std::vector<float>(clip.data.begin() + s0, clip.data.begin() + s1);
}

// ===== Instant note auditions: persistent per-instrument note bank =====
//
// Guarantee the absolute pitches [loAbs..hiAbs] of `instrument`'s audition bank are (a) already
// in the in-memory bank, (b) loading from the disk cache, or (c) baking on the dedicated
// noteBankProcessor worker — in that order of preference. Baking reuses the SAME sfizz+gate+FX
// path the clip renders through (queueJob with --notes-in; the gate is note-time based, so a
// SILENT dummy input renders clean full notes), so a bank note is identical to what the clip
// plays for that MIDI pitch. Completed bakes always persist to disk even if the user has
// switched instruments — the cache is permanent and shared across projects/sessions.
// loadIntoMemory=false only guarantees DISK presence (used by fire-and-forget triggers like
// conversion-request; the note editor's own triggers load into memory).
void MainComponent::ensureNoteBank(const std::string& instrument, int loAbs, int hiAbs,
                                   bool loadIntoMemory) {
    if (instrument.empty() || instrument == "Voice") return;
    if (!noteBankProcessor || !noteBankProcessor->isPipelineAvailable()) return;
    loAbs = juce::jlimit(0, 127, loAbs);
    hiAbs = juce::jlimit(0, 127, hiAbs);
    if (hiAbs < loAbs) return;

    if (loadIntoMemory) {
        // Never let a background trigger for ANOTHER instrument clear the bank an open note
        // editor is auditioning from; the render still lands on disk via its pending job.
        const std::string editInstrument =
            (noteEditTrack >= 0 && noteEditTrack < static_cast<int>(tracks.size()))
                ? tracks[static_cast<size_t>(noteEditTrack)].instrumentName : std::string();
        if (isNoteEditing() && editInstrument != "Voice" && editInstrument != instrument) {
            loadIntoMemory = false;
        } else if (notePreviewBankInstrument != instrument) {
            notePreviewBank.clear();  // memory holds ONE instrument (~19 MB max); disk keeps all
            notePreviewBankInstrument = instrument;
        }
    }

    // Pitches already in flight (baking or disk-loading) — never request them twice.
    std::set<int> inFlight;
    for (const auto& kv : noteBankPendingJobs)
        if (kv.second.first == instrument)
            inFlight.insert(kv.second.second.begin(), kv.second.second.end());
    if (auto lit = noteBankLoading.find(instrument); lit != noteBankLoading.end())
        inFlight.insert(lit->second.begin(), lit->second.end());

    std::vector<int> toLoad, toBake;
    for (int p = loAbs; p <= hiAbs; ++p) {
        if (inFlight.count(p)) continue;
        if (loadIntoMemory && notePreviewBank.count(p)) continue;
        if (noteBankFile(instrument, p).existsAsFile()) {
            if (loadIntoMemory) toLoad.push_back(p);
        } else {
            toBake.push_back(p);
        }
    }

    // Disk hits: read + fade off the message thread, merge back on it (a full bank is ~19 MB,
    // so the read finishes in tens of ms — long before the user can click a note).
    if (!toLoad.empty()) {
        noteBankLoading[instrument].insert(toLoad.begin(), toLoad.end());
        juce::Component::SafePointer<MainComponent> safeThis(this);
        const std::string inst = instrument;
        juce::Thread::launch([safeThis, inst, toLoad] {
            auto loaded = std::make_shared<std::map<int, std::vector<float>>>();
            for (int p : toLoad) {
                std::vector<float> seg;
                if (readNoteBankFile(inst, p, seg)) (*loaded)[p] = std::move(seg);
            }
            juce::MessageManager::callAsync([safeThis, inst, toLoad, loaded] {
                if (safeThis == nullptr) return;
                auto& loading = safeThis->noteBankLoading;
                if (auto lit = loading.find(inst); lit != loading.end()) {
                    for (int p : toLoad) lit->second.erase(p);
                    if (lit->second.empty()) loading.erase(lit);
                }
                if (safeThis->notePreviewBankInstrument != inst) return;  // switched away
                for (auto& kv : *loaded) {
                    applyNoteBankEdgeFades(kv.second);
                    safeThis->notePreviewBank[kv.first] = std::move(kv.second);
                }
            });
        });
    }

    // Misses: bake once on the dedicated worker (concurrent with any real conversion), laid out
    // one long note per pitch at i*(dur+gap). The completion handler merges + persists.
    if (!toBake.empty()) {
        VoiceToInstrumentProcessor::Job job;
        job.clipId = makeClipId();  // sentinel id — routed via noteBankPendingJobs, never a real clip
        job.trackIndex = 0;
        job.instrument = instrument;
        job.sampleRate = kNoteBankSampleRate;
        job.lowPriority = true;
        const int stride = kNoteBankDurSamples + kNoteBankGapSamples;
        job.voiceData.assign(toBake.size() * static_cast<size_t>(stride)
                                 + static_cast<size_t>(kNoteBankSampleRate),
                             0.0f);  // silent input, +1 s tail pad
        const double durSec = kNoteBankDurSamples / static_cast<double>(kNoteBankSampleRate);
        const double gapSec = kNoteBankGapSamples / static_cast<double>(kNoteBankSampleRate);
        for (int i = 0; i < static_cast<int>(toBake.size()); ++i) {
            VoiceToInstrumentProcessor::NoteData nd;
            nd.start = static_cast<double>(i) * (durSec + gapSec);
            nd.end = nd.start + durSec;
            nd.pitch = toBake[static_cast<size_t>(i)];  // ABSOLUTE pitch (S folded in by callers)
            nd.raw = nd.pitch;
            nd.velocity = 100;
            job.notesOverride.push_back(nd);
        }
        noteBankPendingJobs[job.clipId] = { instrument, toBake };
        noteBankProcessor->queueJob(std::move(job));
    }
}

// Ensure every audition pitch THIS clip can reach exists (memory / disk / bake). Range = the
// clip's raw drag window (mirrors WaveformComponent::noteEditPitchRange BEFORE its +S
// translation) shifted by its transpose S — previewNotePitch looks up (rawPitch + S) — plus a
// one-time G0..G6 fill so the instrument's whole practical range becomes permanent on disk
// after its first use (any other clip/window of this instrument is then a pure cache hit).
void MainComponent::ensureNoteBankForClip(size_t trackIndex, int clipIndex, bool loadIntoMemory) {
    if (trackIndex >= tracks.size() || clipIndex < 0 ||
        clipIndex >= static_cast<int>(tracks[trackIndex].clips.size()))
        return;
    const std::string& instrument = tracks[trackIndex].instrumentName;
    if (instrument == "Voice") return;  // voice auditions use the raw voice, no bank
    const auto& clip = tracks[trackIndex].clips[clipIndex];

    if (clip.hasDetectedNotes()) {
        int mn = 127, mx = 0;
        for (const auto& n : clip.detectedNotes) {
            mn = std::min(mn, n.detectedPitch);
            mx = std::max(mx, n.detectedPitch);
        }
        if (mn > mx) { mn = 57; mx = 69; }
        int lo = mn - 12, hi = mx + 12;
        if (hi - lo < 24) { const int mid = (lo + hi) / 2; lo = mid - 12; hi = mid + 12; }
        lo = juce::jlimit(19, 91, lo);
        hi = juce::jlimit(19, 91, hi);
        if (hi < lo) hi = lo;
        const int S = clip.totalNoteShiftSemis();
        ensureNoteBank(instrument, lo + S, hi + S, loadIntoMemory);
    } else {
        // Notes unknown (first conversion still detecting): bake the core vocal range first so
        // it lands well inside the conversion wait; the G0..G6 fill below queues the rest.
        ensureNoteBank(instrument, 36, 84, loadIntoMemory);
    }
    ensureNoteBank(instrument, 19, 91, loadIntoMemory);
}

// Live audition of a note's pitch for the inline editor (FL-Studio style). Each new pitch crossfades
// onto the persistent preview stream so fast moves sound like one continuous stream (not stop/start).
//   INSTRUMENTS: ONE code path — the real rendered note from the persistent bank, keyed by
//   ABSOLUTE effective pitch (raw drag pitch + transpose S). Notes are baked ahead of time
//   (bake-on-convert, see ensureNoteBank) and cached to disk, so the first millisecond of the
//   first audition is already the exact sfizz+FX note — no DSP fallback, no loading state, no
//   switch. A cold-cache miss plays the NEAREST cached pitch (real timbre) while the background
//   bake fills in. VOICE: the dragged note's own segment at its actual length, shifted.
void MainComponent::previewNotePitch(size_t trackIndex, int clipIndex, int noteIndex,
                                     int pitch, bool gestureStart) {
    if (trackIndex >= tracks.size() || clipIndex < 0 ||
        clipIndex >= static_cast<int>(tracks[trackIndex].clips.size()))
        return;
    const auto& clip = tracks[trackIndex].clips[clipIndex];
    if (noteIndex < 0 || noteIndex >= static_cast<int>(clip.detectedNotes.size())) return;
    const auto& note = clip.detectedNotes[noteIndex];
    const bool isVoice = (tracks[trackIndex].instrumentName == "Voice");
    constexpr int kXf = 1100;  // ~25 ms equal-power crossfade between successive notes

    if (gestureStart) notePreviewLastPitch = -1000;                 // force the first play
    if (!gestureStart && pitch == notePreviewLastPitch) return;     // still on the same semitone

    // Cache the dragged note's OWN segment once per gesture — voice auditions only.
    if (isVoice && gestureStart) {
        notePreviewVoiceSeg = extractNoteSegment(clip, note, /*preferFull*/ false);
        constexpr int kSafetyCap = 220500;  // ~5 s @ 44.1 kHz
        if (static_cast<int>(notePreviewVoiceSeg.size()) > kSafetyCap)
            notePreviewVoiceSeg.resize(kSafetyCap);
        const int n = static_cast<int>(notePreviewVoiceSeg.size());
        const int fade = std::min(220, n / 2);  // ~5 ms edge fades so retriggers don't click
        for (int i = 0; i < fade; ++i) {
            const float g = static_cast<float>(i) / static_cast<float>(fade);
            notePreviewVoiceSeg[i]         *= g;
            notePreviewVoiceSeg[n - 1 - i] *= g;
        }
        notePreviewVoiceBasePitch = note.midiPitch;
    }

    std::vector<float> out;

    if (!isVoice) {
        if (gestureStart) ensureNoteBankForClip(trackIndex, clipIndex);  // no-op once cached
        if (notePreviewBank.empty()
            || notePreviewBankInstrument != tracks[trackIndex].instrumentName)
            return;  // cold cache, bake in flight — brief silence, never a different timbre
        // The bank holds ABSOLUTE pitches; the drag delivers the raw pitch, the clip plays it
        // at (raw + S) — same clamp the render job applies.
        const int eff = juce::jlimit(0, 127, pitch + clip.totalNoteShiftSemis());
        auto it = notePreviewBank.find(eff);
        if (it == notePreviewBank.end()) {
            int bestPitch = notePreviewBank.begin()->first, bestDist = 1 << 30;
            for (const auto& kv : notePreviewBank) {
                const int d = std::abs(kv.first - eff);
                if (d < bestDist) { bestDist = d; bestPitch = kv.first; }
            }
            it = notePreviewBank.find(bestPitch);
        }
        out = it->second;
    } else {
        // VOICE: pitch-shift the note's OWN segment to the target pitch at its NATURAL length
        // (Signalsmith, length preserved) and play it ONCE. No varispeed and no sustain-loop,
        // so the note can never re-articulate/stutter.
        if (notePreviewVoiceSeg.empty()) return;
        const int shift = pitch - notePreviewVoiceBasePitch;
        out = (shift == 0) ? notePreviewVoiceSeg
                           : pitchShiftPreserveLength(notePreviewVoiceSeg, static_cast<float>(shift));
    }

    if (out.empty()) return;

    // Soft release: a raised-cosine fade over the last ~150 ms so a note that rings out to its end
    // tapers naturally instead of hard-cutting at the length limit (the preview player itself never
    // fades the tail). Baked into `out`, which is always a fresh copy (bank lookup / fallback build),
    // so the cached bank is never mutated. The short inter-note crossfade (kXf) is unaffected.
    {
        const int outLen = static_cast<int>(out.size());
        const int rel = std::min(6615, outLen / 2);  // ~150 ms @ 44.1 kHz
        for (int i = 0; i < rel; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(rel);          // 0..1 into the fade
            const float g = 0.5f * (1.0f + std::cos(juce::MathConstants<float>::pi * t));  // 1 -> 0, cosine
            out[static_cast<size_t>(outLen - rel + i)] *= g;
        }
    }

    notePreviewLastPitch = pitch;
    player.previewClipCrossfade(out, 0.9f, kXf);
}

// Apply a per-note pitch edit from the inline editor. noteIndex < 0 is the finish
// sentinel (clicked off the clip). While dragging we only update the visual pitch; on
// release we commit + queue the re-render (audio updates async, like a key change).
void MainComponent::onNoteEdited(size_t trackIndex, int clipIndex, int noteIndex,
                                 int newMidiPitch, bool isDragging) {
    if (noteIndex < 0) {  // finish/exit
        commitAndClearNoteEditors();
        return;
    }
    if (trackIndex >= tracks.size() || clipIndex < 0 ||
        clipIndex >= static_cast<int>(tracks[trackIndex].clips.size())) {
        return;
    }
    auto& clip = tracks[trackIndex].clips[clipIndex];
    if (noteIndex >= static_cast<int>(clip.detectedNotes.size())) return;

    auto& note = clip.detectedNotes[noteIndex];
    const int clamped = juce::jlimit(0, 127, newMidiPitch);

    if (isDragging) {
        // Live visual update only — repaint the editing lane, no re-render.
        if (note.midiPitch != clamped) {
            // Capture undo ONCE, immediately before the gesture's FIRST actual pitch change,
            // so a single ⌘Z reverts the whole gesture — and a drag that never crosses a row
            // pushes nothing (its release then skips the re-render via the guard below).
            if (!noteDragUndoPushed) {
                saveUndoState("Edit note pitch");
                noteDragUndoPushed = true;
            }
            note.midiPitch = clamped;
            note.edited = (note.midiPitch != note.detectedPitch);
            if (trackIndex < trackLanes.size() && trackLanes[trackIndex])
                if (auto* w = trackLanes[trackIndex]->getWaveformComponent())
                    w->repaint();
            // Audition the new semitone: cut the old preview, play this pitch (FL-Studio style).
            previewNotePitch(trackIndex, clipIndex, noteIndex, clamped, false /*gestureStart*/);
        }
        return;
    }

    // Release. A plain click (no drag occurred, so no undo was pushed) selects the note
    // but changes nothing — don't re-render.
    if (!noteDragUndoPushed) return;
    noteDragUndoPushed = false;  // ready for the next drag
    note.midiPitch = clamped;
    note.edited = (note.midiPitch != note.detectedPitch);
    queueNoteEditRender(trackIndex, clipIndex);
    scheduleProjectAutoSave();  // persist the note edit even before the render lands
    refreshNoteShiftToolbars();  // reveal the "Reset Notes" pill now that an edit exists
}

// Queue a render-from-notes job (--notes-in) that bakes clip.detectedNotes into audio.
// Reuses the same conversion rails as a key change (onJobComplete reapplies trim, FX,
// tempo and normalize), so per-note edits compose with every other clip feature.
void MainComponent::queueNoteEditRender(size_t trackIndex, int clipIndex) {
    if (trackIndex >= tracks.size() || clipIndex < 0 ||
        clipIndex >= static_cast<int>(tracks[trackIndex].clips.size())) {
        return;
    }
    auto& clip = tracks[trackIndex].clips[clipIndex];
    if (clip.isFxClip || clip.detectedNotes.empty() || !instrumentProcessor) return;
    if (!instrumentProcessor->isPipelineAvailable()) return;
    if (clip.clipId == 0) clip.clipId = makeClipId();

    const auto& voiceData = clip.originalData.empty() ? clip.data : clip.originalData;
    if (voiceData.empty()) return;

    // Voice tracks pitch-shift the raw voice (pseudo-instrument "autotune"); instrument
    // tracks rebuild MIDI for their instrument.
    const std::string& trackInstrument = tracks[trackIndex].instrumentName;
    const std::string renderInstrument =
        (trackInstrument == "Voice") ? std::string("autotune") : trackInstrument;

    // Effective key for THIS clip — recorded as the converted key so a later cached-key
    // check stays consistent (the pitches are already baked into the notes).
    const int effKeyRoot = (clip.clipKeyRoot == -2) ? projectKeyRoot : clip.clipKeyRoot;
    const juce::String effScale = (clip.clipKeyRoot == -2) ? projectScale : clip.clipScale;

    instrumentProcessor->cancelJobsForClip(clip.clipId);

    VoiceToInstrumentProcessor::Job job;
    job.clipId = clip.clipId;
    job.trackIndex = trackIndex;
    job.instrument = renderInstrument;
    job.voiceData = voiceData;  // copy of pristine base audio
    job.keyRoot = effKeyRoot;
    job.scale = effScale.toStdString();
    job.notesOverride = notesToPipeline(clip.detectedNotes);  // authoritative pitches
    // Apply the clip's global octave+semitone shift to the rendered TARGET pitch only (not
    // n.raw, the voice shift base) so the shift is audible; re-clamp after adding since
    // notesToPipeline clamped the unshifted value.
    if (clip.totalNoteShiftSemis() != 0) {
        const int S = clip.totalNoteShiftSemis();
        for (auto& n : job.notesOverride) n.pitch = juce::jlimit(0, 127, n.pitch + S);
    }

    clip.instrumentProcessingState = AudioClip::InstrumentProcessingState::Queued;
    instrumentProcessor->queueJob(std::move(job));
    // Keep the audition bank in step (e.g. a transpose change exposes new effective pitches);
    // cache hits make this a no-op, misses bake concurrently with the clip re-render above.
    ensureNoteBankForClip(trackIndex, clipIndex);
    refreshTrackOverlay(trackIndex);
}
