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

bool MainComponent::keyPressed(const juce::KeyPress& key) {
    // When the per-clip Effects panel is open, Cmd+C / Cmd+V operate on that clip's
    // EFFECTS chain instead of clips. Clicking off the panel (it hides) reverts to
    // the normal clip copy/paste below.
    {
        auto mods = key.getModifiers();
        if (effectsPanel && effectsPanel->isVisible() && mods.isCommandDown() && !mods.isShiftDown()) {
            if (key.getKeyCode() == 'C') { effectsPanel->copyEffectsToClipboard(); return true; }
            if (key.getKeyCode() == 'V') { effectsPanel->pasteEffectsFromClipboard(); return true; }
        }
    }

    // Don't process shortcuts if a text editor or combo box has focus
    auto* focusedComponent = juce::Component::getCurrentlyFocusedComponent();
    if (focusedComponent != nullptr) {
        if (dynamic_cast<juce::TextEditor*>(focusedComponent) != nullptr ||
            dynamic_cast<juce::ComboBox*>(focusedComponent) != nullptr) {
            return false; // Let the focused component handle the key
        }
    }

    // Check for Command key (Ctrl on Windows/Linux, Cmd on Mac)
    bool isCommandDown = key.getModifiers().isCommandDown();
    bool isShiftDown = key.getModifiers().isShiftDown();
    bool isAltDown = key.getModifiers().isAltDown();
    
    // Undo: Cmd+Z (or Ctrl+Z). While the volume-envelope editor is open, this drives a
    // SEPARATE envelope-only undo stack; otherwise the normal app-wide undo.
    if (isCommandDown && !isShiftDown && key.getKeyCode() == 'Z') {
        if (isEnvelopeEditing()) envelopeUndo();
        else if (isFadeEditing()) fadeUndo();
        else onUndo();
        return true;
    }

    // Redo: Cmd+Shift+Z (or Ctrl+Shift+Z) — envelope/fade-local while editing, else app-wide.
    if (isCommandDown && isShiftDown && key.getKeyCode() == 'Z') {
        if (isEnvelopeEditing()) envelopeRedo();
        else if (isFadeEditing()) fadeRedo();
        else onRedo();
        return true;
    }

    // While the modal volume editor is open, Escape saves+exits and Delete removes ONLY the
    // selected dot (never the clip). Must run before the global Delete/Escape handlers.
    if (isEnvelopeEditing()) {
        if (key == juce::KeyPress::escapeKey) {
            commitAndClearEnvelopeEditors();
            return true;
        }
        if (key.getKeyCode() == juce::KeyPress::deleteKey ||
            key.getKeyCode() == juce::KeyPress::backspaceKey ||
            key.getKeyCode() == 'D' || key.getKeyCode() == 'd') {
            if (auto* w = envelopeEditWaveform()) {
                int sel = w->getEnvelopeSelectedPoint();
                if (sel >= 0) {
                    onEnvelopeChange(envelopeEditTrack, envelopeEditClipIdx, sel, 0, 0.0f, 2 /*delete*/, false);
                    w->setEnvelopeSelectedPoint(-1);
                }
            }
            return true;  // consume — never delete the whole clip while editing
        }
    }

    // While the modal fade editor is open, Escape saves+exits and Delete is consumed (never
    // deletes the clip). Backspace/Delete with no per-handle selection is a no-op.
    if (isFadeEditing()) {
        if (key == juce::KeyPress::escapeKey) {
            commitAndClearFadeEditors();
            return true;
        }
        if (key.getKeyCode() == juce::KeyPress::deleteKey ||
            key.getKeyCode() == juce::KeyPress::backspaceKey) {
            return true;  // consume — never delete the whole clip while editing
        }
    }

    // While the modal note editor is open, Escape exits (and consumes Delete so the
    // clip is never removed mid-edit). Pitch-only editing has no per-note delete.
    if (isNoteEditing()) {
        if (key == juce::KeyPress::escapeKey) {
            commitAndClearNoteEditors();
            return true;
        }
        if (key.getKeyCode() == juce::KeyPress::deleteKey ||
            key.getKeyCode() == juce::KeyPress::backspaceKey) {
            return true;  // consume — never delete the whole clip while editing
        }
        // Shift+Up / Shift+Down: move EVERY note a full octave at once. Opt/Alt+Up / Opt+Down:
        // move EVERY note a single semitone. (Same as the OCT/SEMI toolbar buttons.) No-op at
        // the range cap. Plain arrows fall through. Check Alt before Shift so the semitone
        // binding wins if both modifiers happen to be held.
        if (isAltDown && key.getKeyCode() == juce::KeyPress::upKey) {
            shiftAllNotesSemitone(+1);
            return true;
        }
        if (isAltDown && key.getKeyCode() == juce::KeyPress::downKey) {
            shiftAllNotesSemitone(-1);
            return true;
        }
        if (isShiftDown && key.getKeyCode() == juce::KeyPress::upKey) {
            shiftAllNotesOctave(+1);
            return true;
        }
        if (isShiftDown && key.getKeyCode() == juce::KeyPress::downKey) {
            shiftAllNotesOctave(-1);
            return true;
        }
    }

    // Any per-clip modal editor (volume envelope / fade / notes) is open: consume ALL
    // remaining keys so no global shortcut leaks through — clip cut/copy/paste/duplicate/
    // split/delete, play/record/metronome, panel toggles, and playhead/track arrows. The
    // menu's own keys (Escape exit, envelope dot-delete, note octave/semitone shifts) and
    // Undo (Cmd+Z) / Redo (Cmd+Shift+Z) are all handled ABOVE this point, so they still
    // work. You must click off the clip (or press Escape) to leave the menu first.
    if (isEnvelopeEditing() || isFadeEditing() || isNoteEditing()) {
        return true;  // block everything the menu didn't already handle
    }

    // Same lock for the per-clip Tempo and Effects popups: while either is open, keep focus
    // on that popup by blocking every clip/app shortcut (cut/copy/paste/duplicate/split/
    // delete, play/record/metronome, panel toggles, arrows). Escape closes the popup —
    // hide() flushes any pending edit, mirroring a click-off. The effects Cmd+C / Cmd+V
    // (effects chain copy/paste, handled at the very top of this fn) and Undo (Cmd+Z) /
    // Redo (Cmd+Shift+Z) above still work, and text fields (BPM box, effect-name editor)
    // keep their keys via the focused-editor bypass above.
    {
        bool effectsOpen = effectsPanel && effectsPanel->isVisible();
        bool tempoOpen   = tempoPanel   && tempoPanel->isVisible();
        if (effectsOpen || tempoOpen) {
            if (key == juce::KeyPress::escapeKey) {
                if (effectsOpen) effectsPanel->hide();
                if (tempoOpen)   tempoPanel->hide();
                return true;
            }
            return true;  // block everything the popup didn't already handle
        }
    }

    // Copy: Cmd+C (or Ctrl+C) - copy selected clip to clipboard
    if (isCommandDown && !isShiftDown && key.getKeyCode() == 'C') {
        onCopyClip();
        return true;
    }

    // Cut: Cmd+X (or Ctrl+X) - copy selected clip(s) to clipboard, then remove them
    if (isCommandDown && !isShiftDown && key.getKeyCode() == 'X') {
        onCutClip();
        return true;
    }

    // Paste: Cmd+V (or Ctrl+V) - paste clipboard at playhead position
    if (isCommandDown && !isShiftDown && key.getKeyCode() == 'V') {
        onPasteClip();
        return true;
    }

    // Duplicate: Cmd+B (or Ctrl+B) - duplicate selected clip to the right
    if (isCommandDown && !isShiftDown && key.getKeyCode() == 'B') {
        onDuplicateClip();
        return true;
    }

    // Delete key or D key: delete the mass-selection if one exists, otherwise the selected
    // clip (even when playback moved the playhead off it), otherwise the clip at the playhead
    if (key.getKeyCode() == juce::KeyPress::deleteKey ||
        key.getKeyCode() == juce::KeyPress::backspaceKey ||
        key.getKeyCode() == 'D' || key.getKeyCode() == 'd') {
        if (!selectedClipIds.empty()) {
            onDeleteSelectedClips();
            return true;
        }

        if (selectedTrackIndex >= 0 && selectedTrackIndex < static_cast<int>(tracks.size())) {
            size_t trackIdx = static_cast<size_t>(selectedTrackIndex);

            int clipToDelete = resolveEditTargetClip(trackIdx);
            if (clipToDelete >= 0) {
                onDeleteClip(trackIdx, clipToDelete);
                return true;
            } else {
                statusLabel->setText("No clip selected or at playhead", juce::dontSendNotification);
                statusLabel->setColour(juce::Label::textColourId, DAWColors::textDim);
            }
        }
    }
    
    // M key: Toggle metronome
    if (key.getKeyCode() == 'M' || key.getKeyCode() == 'm') {
        onMetronomeToggle();
        return true;
    }

    // R key: Start/Stop recording
    if (key.getKeyCode() == 'R' || key.getKeyCode() == 'r') {
        onRecordClick();
        return true;
    }
    
    // S key: Stop recording (if recording) or Stop playback (if playing)
    if (key.getKeyCode() == 'S' || key.getKeyCode() == 's') {
        if (recording) {
            // Stop recording
            onRecordClick();
            return true;
        } else if (playing) {
            // Stop playback
            onPlayClick();
            return true;
        }
    }
    
    // P key or Spacebar: Start/Stop playback
    if (key.getKeyCode() == 'P' || key.getKeyCode() == 'p' ||
        key.getKeyCode() == juce::KeyPress::spaceKey) {
        onPlayClick();
        return true;
    }
    
    // Escape key: Close any open panel
    if (key == juce::KeyPress::escapeKey) {
        bool closedSomething = false;
        if (effectsPanel && effectsPanel->isVisible()) {
            effectsPanel->hide();
            closedSomething = true;
        }
        if (shortcutsPanel && shortcutsPanel->isVisible()) {
            shortcutsPanel->hide();
            closedSomething = true;
        }
        if (settingsPanel && settingsPanel->isVisible()) {
            settingsPanel->hide();
            closedSomething = true;
        }
        if (closedSomething) return true;
    }

    // ? key: Toggle shortcuts panel
    if (key.getKeyCode() == '?' || key.getKeyCode() == '/') {
        if (shortcutsPanel && shortcutsPanel->isVisible()) {
            shortcutsPanel->hide();
        } else if (shortcutsPanel) {
            shortcutsPanel->show();
        }
        return true;
    }
    
    // C key: Cut/Split clip at playhead on selected track - only when not recording/playing
    // Note: !isCommandDown ensures Cmd+C is handled by copy, not split
    if (!isCommandDown && (key.getKeyCode() == 'C' || key.getKeyCode() == 'c')) {
        // Get the selected track
        if (selectedTrackIndex >= 0 && selectedTrackIndex < static_cast<int>(tracks.size())) {
            size_t trackIdx = static_cast<size_t>(selectedTrackIndex);
            onSplitAtPlayhead(trackIdx);
            return true;
        }
    }

    // Left arrow: Move playhead left - only when not recording
    if (!recording && key.getKeyCode() == juce::KeyPress::leftKey) {
        const int SAMPLE_RATE = 44100;
        const int SMALL_INCREMENT = SAMPLE_RATE / 10; // 0.1 seconds for single tap
        const float PIXELS_PER_SAMPLE = 120.0f / 44100.0f;
        
        // Calculate visible bounds in sample space
        // Playhead is drawn at: (playheadPosition * PIXELS_PER_SAMPLE) - scrollX + 4
        // For visibility: 0 <= playheadPixelX <= viewportWidth
        int viewportWidth = trackViewport.getWidth();
        int currentScrollX = trackViewport.getViewPositionX();
        
        // Calculate min/max sample positions that keep playhead visible
        // Left edge: (playheadPosition * PIXELS_PER_SAMPLE) - scrollX + 4 >= 0
        // Right edge: (playheadPosition * PIXELS_PER_SAMPLE) - scrollX + 4 <= viewportWidth
        int minVisibleSample = std::max(0, static_cast<int>((currentScrollX - 4) / PIXELS_PER_SAMPLE));
        int maxVisibleSample = static_cast<int>((currentScrollX + viewportWidth - 4) / PIXELS_PER_SAMPLE);
        
        // Calculate new position
        int newPosition = playheadPosition - SMALL_INCREMENT;
        newPosition = std::max(0, newPosition); // Ensure non-negative
        
        // Check if new position would be outside visible bounds
        int newPlayheadPixelX = static_cast<int>(newPosition * PIXELS_PER_SAMPLE) - currentScrollX + 4;
        
        if (newPlayheadPixelX < 0) {
            // Would go off left edge - try to scroll left
            int targetScrollX = static_cast<int>(newPosition * PIXELS_PER_SAMPLE) + 4;
            targetScrollX = std::max(0, targetScrollX);
            trackViewport.setViewPosition(targetScrollX, trackViewport.getViewPositionY());
            playheadPosition = newPosition;
        } else if (newPlayheadPixelX > viewportWidth) {
            // Would go off right edge - clamp to visible
            playheadPosition = maxVisibleSample;
        } else {
            // Stays visible
            playheadPosition = newPosition;
        }
        
        // If playing, seek to new position
        if (playing) {
            try {
                player.setPosition(static_cast<unsigned long>(playheadPosition));
            } catch (...) {
                // If seek fails, just continue
            }
        }
        
        // Update UI
        repaint();
        if (playheadOverlay) playheadOverlay->repaint();
        
        // Track that left arrow is held for continuous movement
        leftArrowHeld = true;
        rightArrowHeld = false;
        arrowKeyPressTime = std::chrono::steady_clock::now();
        arrowKeyInitialPress = true;
        
        return true;
    }
    
    // Right arrow: Move playhead right - only when not recording
    if (!recording && key.getKeyCode() == juce::KeyPress::rightKey) {
        const int SAMPLE_RATE = 44100;
        const int SMALL_INCREMENT = SAMPLE_RATE / 10; // 0.1 seconds for single tap
        const float PIXELS_PER_SAMPLE = 120.0f / 44100.0f;
        
        // Calculate visible bounds in sample space
        // Playhead is drawn at: (playheadPosition * PIXELS_PER_SAMPLE) - scrollX + 4
        // For visibility: 0 <= playheadPixelX <= viewportWidth
        int viewportWidth = trackViewport.getWidth();
        int currentScrollX = trackViewport.getViewPositionX();
        
        // Calculate maximum playhead position based on scrollable container width
        // Use the actual container width to determine the maximum scrollable position
        int containerWidth = trackContainer.getWidth();
        // Subtract TRACK_CONTROLS_WIDTH and padding to get the actual waveform width
        int waveformWidth = containerWidth - TRACK_CONTROLS_WIDTH - 48; // 48px for padding/margins
        // Calculate maximum position based on scrollable width
        // Add 2 seconds buffer to account for spacing
        const int BUFFER_SECONDS = 2;
        const int BUFFER_SAMPLES = SAMPLE_RATE * BUFFER_SECONDS; // 2 seconds worth of samples
        int maxContentPosition = static_cast<int>((waveformWidth - 4) / PIXELS_PER_SAMPLE) + BUFFER_SAMPLES;
        
        // Calculate new position
        int newPosition = playheadPosition + SMALL_INCREMENT;
        
        // Also clamp to maximum content length if content exists
        // Subtract THREE increments to stop three presses earlier than the maximum
        // This ensures the playhead stops one more click earlier than it currently does
        if (maxContentPosition > 0) {
            int effectiveMaxPosition = maxContentPosition - (SMALL_INCREMENT * 3);
            // Ensure effectiveMaxPosition is not negative
            if (effectiveMaxPosition < 0) effectiveMaxPosition = 0;
            newPosition = std::min(effectiveMaxPosition, newPosition);
        }
        
        // Check if new position would be outside visible bounds
        // Add small padding (20px) from right edge to prevent playhead from going too close to edge
        const int RIGHT_EDGE_PADDING = 20;
        int newPlayheadPixelX = static_cast<int>(newPosition * PIXELS_PER_SAMPLE) - currentScrollX + 4;
        
        if (newPlayheadPixelX > viewportWidth - RIGHT_EDGE_PADDING) {
            // Would go off right edge - try to scroll right
            int targetScrollX = static_cast<int>(newPosition * PIXELS_PER_SAMPLE) - viewportWidth + RIGHT_EDGE_PADDING + 4;
            targetScrollX = std::max(0, targetScrollX);
            
            // Don't scroll past the content
            if (maxContentPosition > 0) {
                int maxContentPixelX = static_cast<int>(maxContentPosition * PIXELS_PER_SAMPLE) + 4;
                int maxScrollX = std::max(0, maxContentPixelX - viewportWidth);
                targetScrollX = std::min(targetScrollX, maxScrollX);
            }
            
            trackViewport.setViewPosition(targetScrollX, trackViewport.getViewPositionY());
            playheadPosition = newPosition;
        } else if (newPlayheadPixelX < 0) {
            // Would go off left edge - clamp to visible
            int minVisibleSample = std::max(0, static_cast<int>((currentScrollX - 4) / PIXELS_PER_SAMPLE));
            playheadPosition = minVisibleSample;
        } else {
            // Stays visible
            playheadPosition = newPosition;
        }
        
        // If playing, seek to new position
        if (playing) {
            try {
                player.setPosition(static_cast<unsigned long>(playheadPosition));
            } catch (...) {
                // If seek fails, just continue
            }
        }
        
        // Update UI
        repaint();
        if (playheadOverlay) playheadOverlay->repaint();
        
        // Track that right arrow is held for continuous movement
        rightArrowHeld = true;
        leftArrowHeld = false;
        arrowKeyPressTime = std::chrono::steady_clock::now();
        arrowKeyInitialPress = true;
        
        return true;
    }
    
    // Up arrow: Move to previous track - only when not recording/playing
    if (key.getKeyCode() == juce::KeyPress::upKey) {
        if (tracks.empty()) {
            return false; // No tracks to navigate
        }
        
        if (selectedTrackIndex < 0) {
            // No track selected, select the last track
            onTrackSelect(tracks.size() - 1);
        } else if (selectedTrackIndex > 0) {
            // Move to previous track
            onTrackSelect(static_cast<size_t>(selectedTrackIndex - 1));
        } else {
            // At first track, wrap to last track
            onTrackSelect(tracks.size() - 1);
        }
        return true;
    }
    
    // Down arrow: Move to next track - only when not recording/playing
    if (key.getKeyCode() == juce::KeyPress::downKey) {
        if (tracks.empty()) {
            return false; // No tracks to navigate
        }
        
        if (selectedTrackIndex < 0) {
            // No track selected, select the first track
            onTrackSelect(0);
        } else if (selectedTrackIndex < static_cast<int>(tracks.size() - 1)) {
            // Move to next track
            onTrackSelect(static_cast<size_t>(selectedTrackIndex + 1));
        } else {
            // At last track, wrap to first track
            onTrackSelect(0);
        }
        return true;
    }

    // 1-9: Select track by number (1 = first track). Plain digit only — Cmd+digit is left
    // alone, and while a text field (BPM box, effect-name editor) has focus this handler is
    // never reached (the focused-editor bypass above returns early). A digit past the last
    // track is a no-op.
    if (!isCommandDown && key.getKeyCode() >= '1' && key.getKeyCode() <= '9') {
        size_t trackIdx = static_cast<size_t>(key.getKeyCode() - '1');
        if (trackIdx < tracks.size()) {
            onTrackSelect(trackIdx);
            return true;
        }
    }

    return false;
}
