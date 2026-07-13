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



void MainComponent::setupUI() {
    setOpaque(true);

    // Professional DAW button look
    auto lookAndFeel = std::make_unique<DAWButtonLookAndFeel>();
    lookAndFeel->setAccentColor(customAccentColor);
    setLookAndFeel(lookAndFeel.get());
    lookAndFeelPtr = std::move(lookAndFeel);
    
    // Home button (only visible when opened from home screen)
    homeButton = std::make_unique<IconButton>("home", IconButton::Home);
    homeButton->setTooltip("Back to Home");
    homeButton->setAccentColor(customAccentColor);
    homeButton->addListener(this);
    if (viewManager != nullptr) {
        addAndMakeVisible(homeButton.get());
    } else {
        homeButton->setVisible(false);
    }

    // Title - Clean design (shows project name when loaded)
    // App logo mark in front of the title, scaled to the same logo:text ratio as
    // the home page (home uses 26 on a 20px title), laid out by layoutTitleWithLogo.
    titleIcon = std::make_unique<LogoMark>();
    titleIcon->setGlyph("\xf0\x9f\x93\x84");
    titleIcon->setGlyphFont(juce::FontOptions().withHeight(22.0f * (26.0f / 20.0f)).withStyle("bold"));
    titleIcon->setGlyphColour(DAWColors::text);
    addAndMakeVisible(titleIcon.get());

    titleLabel = std::make_unique<juce::Label>("title", "SONORA");
    titleLabel->setFont(juce::FontOptions().withHeight(22.0f).withStyle("bold"));
    titleLabel->setColour(juce::Label::textColourId, DAWColors::text);
    titleLabel->setJustificationType(juce::Justification::centredLeft);
    titleLabel->setBorderSize(juce::BorderSize<int>(0));
    addAndMakeVisible(titleLabel.get());
    
    // Metronome button - red dot icon to left of transport
    metronomeButton = std::make_unique<IconButton>("Metronome", IconButton::MetronomeDot);
    metronomeButton->setTooltip("Toggle metronome (M)");
    metronomeButton->setAccentColor(customAccentColor);
    metronomeButton->setInCapsule(true);
    metronomeButton->addListener(this);
    addAndMakeVisible(metronomeButton.get());

    // BPM control - sleek DAW-style with scroll wheel support
    bpmControl = std::make_unique<BpmControl>();
    bpmControl->setBpm(bpm);
    bpmControl->setAccentColor(customAccentColor);
    bpmControl->setInCapsule(true);
    bpmControl->setTooltip("Click to edit, use arrows or scroll wheel to adjust");
    bpmControl->onBpmChange = [this](float newBpm) {
        onBpmChange(newBpm);
    };
    addAndMakeVisible(bpmControl.get());

    // Transport buttons - professional style
    recordButton = std::make_unique<juce::TextButton>("REC");
    recordButton->setButtonText("REC");
    recordButton->setColour(juce::TextButton::buttonColourId, DAWColors::button);
    recordButton->setColour(juce::TextButton::textColourOffId, DAWColors::text);
    recordButton->getProperties().set("kind", "transport_rec");
    recordButton->getProperties().set("inCapsule", true);
    recordButton->setTooltip("Record (R)");
    recordButton->addListener(this);
    addAndMakeVisible(recordButton.get());

    playButton = std::make_unique<juce::TextButton>("PLAY");
    playButton->setButtonText("PLAY");
    playButton->setColour(juce::TextButton::buttonColourId, DAWColors::button);
    playButton->setColour(juce::TextButton::textColourOffId, DAWColors::text);
    playButton->getProperties().set("kind", "transport_play");
    playButton->getProperties().set("inCapsule", true);
    playButton->setTooltip("Play / pause (Space)");
    playButton->addListener(this);
    addAndMakeVisible(playButton.get());

    // Clear button
    clearButton = std::make_unique<juce::TextButton>("CLEAR ALL");
    clearButton->setColour(juce::TextButton::buttonColourId, DAWColors::button);
    clearButton->setColour(juce::TextButton::textColourOffId, DAWColors::text);
    clearButton->getProperties().set("kind", "destructive");
    clearButton->getProperties().set("inCapsule", true);
    clearButton->setTooltip("Clear all tracks");
    clearButton->addListener(this);
    addAndMakeVisible(clearButton.get());

    clearTrackButton = std::make_unique<juce::TextButton>("CLEAR");
    clearTrackButton->setColour(juce::TextButton::buttonColourId, DAWColors::button);
    clearTrackButton->setColour(juce::TextButton::textColourOffId, DAWColors::text);
    clearTrackButton->getProperties().set("kind", "destructive");
    clearTrackButton->getProperties().set("inCapsule", true);
    clearTrackButton->setTooltip("Clear selected track");
    clearTrackButton->addListener(this);
    addAndMakeVisible(clearTrackButton.get());

    addTrackButton = std::make_unique<juce::TextButton>("+");
    addTrackButton->setColour(juce::TextButton::buttonColourId, DAWColors::button);
    addTrackButton->setColour(juce::TextButton::textColourOffId, juce::Colours::white);
    addTrackButton->getProperties().set("kind", "icon_square");
    addTrackButton->getProperties().set("inCapsule", true);
    addTrackButton->setTooltip("Add new track");
    addTrackButton->addListener(this);
    addAndMakeVisible(addTrackButton.get());

    removeTrackButton = std::make_unique<juce::TextButton>("-");
    removeTrackButton->setColour(juce::TextButton::buttonColourId, DAWColors::button);
    removeTrackButton->setColour(juce::TextButton::textColourOffId, juce::Colours::white);
    removeTrackButton->getProperties().set("kind", "icon_square");
    removeTrackButton->getProperties().set("inCapsule", true);
    removeTrackButton->setTooltip("Remove selected track");
    removeTrackButton->addListener(this);
    addAndMakeVisible(removeTrackButton.get());

    undoButton = std::make_unique<juce::TextButton>("UNDO");
    undoButton->setColour(juce::TextButton::buttonColourId, DAWColors::button);
    undoButton->setColour(juce::TextButton::textColourOffId, juce::Colours::white);
    undoButton->getProperties().set("kind", "utility");
    undoButton->getProperties().set("inCapsule", true);
    undoButton->getProperties().set("glyph", "undo");
    undoButton->setTooltip("Undo (Cmd+Z)");
    undoButton->addListener(this);
    addAndMakeVisible(undoButton.get());

    redoButton = std::make_unique<juce::TextButton>("REDO");
    redoButton->setColour(juce::TextButton::buttonColourId, DAWColors::button);
    redoButton->setColour(juce::TextButton::textColourOffId, juce::Colours::white);
    redoButton->getProperties().set("kind", "utility");
    redoButton->getProperties().set("inCapsule", true);
    redoButton->getProperties().set("glyph", "redo");
    redoButton->setTooltip("Redo (Shift+Cmd+Z)");
    redoButton->addListener(this);
    addAndMakeVisible(redoButton.get());

    // Import/Export/Save/Load buttons
    fxClipsButton = std::make_unique<juce::TextButton>("FX");
    fxClipsButton->setColour(juce::TextButton::buttonColourId, DAWColors::button);
    fxClipsButton->setColour(juce::TextButton::textColourOffId, DAWColors::text);
    fxClipsButton->getProperties().set("kind", "file_op");
    fxClipsButton->getProperties().set("inCapsule", true);
    fxClipsButton->setTooltip("Browse bundled risers, impacts & sweeps");
    fxClipsButton->addListener(this);
    addAndMakeVisible(fxClipsButton.get());

    importButton = std::make_unique<juce::TextButton>("IMPORT");
    importButton->setColour(juce::TextButton::buttonColourId, DAWColors::button);
    importButton->setColour(juce::TextButton::textColourOffId, DAWColors::text);
    importButton->getProperties().set("kind", "file_op");
    importButton->getProperties().set("inCapsule", true);
    importButton->addListener(this);
    addAndMakeVisible(importButton.get());

    exportButton = std::make_unique<juce::TextButton>("EXPORT");
    exportButton->setColour(juce::TextButton::buttonColourId, DAWColors::button);
    exportButton->setColour(juce::TextButton::textColourOffId, DAWColors::text);
    exportButton->getProperties().set("kind", "file_op");
    exportButton->getProperties().set("inCapsule", true);
    exportButton->addListener(this);
    addAndMakeVisible(exportButton.get());

    saveButton = std::make_unique<juce::TextButton>("SAVE");
    saveButton->setColour(juce::TextButton::buttonColourId, DAWColors::button);
    saveButton->setColour(juce::TextButton::textColourOffId, DAWColors::text);
    saveButton->getProperties().set("kind", "utility");
    saveButton->getProperties().set("inCapsule", true);
    saveButton->addListener(this);
    addAndMakeVisible(saveButton.get());

    loadButton = std::make_unique<juce::TextButton>("LOAD");
    loadButton->setColour(juce::TextButton::buttonColourId, DAWColors::button);
    loadButton->setColour(juce::TextButton::textColourOffId, DAWColors::text);
    loadButton->getProperties().set("kind", "utility");
    loadButton->getProperties().set("inCapsule", true);
    loadButton->addListener(this);
    addAndMakeVisible(loadButton.get());
    
    // Initialize audio format manager for import/export
    formatManager.registerBasicFormats();
    
    // Status label
    statusLabel = std::make_unique<juce::Label>("status", "Ready");
    statusLabel->setFont(juce::FontOptions().withHeight(12.0f));
    statusLabel->setColour(juce::Label::textColourId, DAWColors::textDim);
    statusLabel->setJustificationType(juce::Justification::left);
    addAndMakeVisible(statusLabel.get());
    
    // Controls viewport (left side - vertical scroll only, NO horizontal scroll)
    controlsContainer.setOpaque(true);
    controlsViewport.setViewedComponent(&controlsContainer, false);
    // Hide scrollbars on controls (synced with track), but allow vertical wheel scrolling
    // so the user can scroll the track list with the cursor over the left panel.
    controlsViewport.setScrollBarsShown(false, false, true, false);
    addAndMakeVisible(controlsViewport);

    // Waveform viewport (right side - both scrolls, thin scrollbars)
    trackContainer.setOpaque(true);
    trackViewport.setViewedComponent(&trackContainer, false);
    trackViewport.setScrollBarsShown(true, true); // Enable both scrollbars
    trackViewport.setScrollBarThickness(8); // Thin but visible scrollbars
    
    // Set initial scrollbar colors to accent color
    trackViewport.getHorizontalScrollBar().setColour(juce::ScrollBar::thumbColourId, customAccentColor);
    trackViewport.getHorizontalScrollBar().setColour(juce::ScrollBar::trackColourId, customAccentColor.darker(0.3f));
    trackViewport.getVerticalScrollBar().setColour(juce::ScrollBar::thumbColourId, customAccentColor);
    trackViewport.getVerticalScrollBar().setColour(juce::ScrollBar::trackColourId, customAccentColor.darker(0.3f));
    controlsViewport.getVerticalScrollBar().setColour(juce::ScrollBar::thumbColourId, customAccentColor);
    controlsViewport.getVerticalScrollBar().setColour(juce::ScrollBar::trackColourId, customAccentColor.darker(0.3f));
    
    // Listen to scrollbar changes to update timeline and sync controls viewport
    trackViewport.getHorizontalScrollBar().addListener(this);
    trackViewport.getVerticalScrollBar().addListener(this);
    controlsViewport.getVerticalScrollBar().addListener(this);

    // Also observe raw mouse events on the horizontal scrollbar so we can detect
    // when the user drags its thumb to the far right and holds there, in order to
    // expand the timeline (handled in mouseDown/Drag/Up + timerCallback).
    trackViewport.getHorizontalScrollBar().addMouseListener(this, false);

    // Scroll-to-expand: scrolling right past the current right edge grows the timeline,
    // then the viewport glides into the new space. Reuses requestedTimelineWidth so it is
    // sticky and shares the clip-drag / scrollbar-drag extension behavior.
    trackViewport.onExtendRight = [this](int px) {
        if (recording) return;                       // mirror the manual-scroll guard in scrollBarMoved
        requestedTimelineWidth = std::max(requestedTimelineWidth, trackContainer.getWidth()) + px;
        updateTrackContainerSize();                  // grows container + track lanes; pin happens in the viewport
    };
    
    addAndMakeVisible(trackViewport);
    
    // Playhead overlay - sits on top of everything for drawing and clicking
    playheadOverlay = std::make_unique<PlayheadOverlay>(*this);
    addAndMakeVisible(playheadOverlay.get());

    // Fade-dot overlay - full-window, pass-through, ABOVE the playhead overlay so the fade handle
    // dots paint on top of the track-controls column (and the dim) instead of being clipped.
    fadeDotOverlay = std::make_unique<FadeDotOverlay>(*this);
    addAndMakeVisible(fadeDotOverlay.get());

    // Envelope-dot overlay - same idea for the volume-envelope handle dots: full-window, pass-through,
    // ABOVE the playhead overlay so the far/edge dots paint on top of the clip border, adjacent clips,
    // and the dim instead of hiding behind the clip edge.
    envelopeDotOverlay = std::make_unique<EnvelopeDotOverlay>(*this);
    addAndMakeVisible(envelopeDotOverlay.get());

    // Keyboard shortcuts panel
    shortcutsPanel = std::make_unique<ShortcutsPanel>(*this);
    addChildComponent(shortcutsPanel.get()); // Use addChildComponent so it's hidden by default
    
    // Settings panel
    settingsPanel = std::make_unique<SettingsPanel>(*this);
    addChildComponent(settingsPanel.get()); // Use addChildComponent so it's hidden by default

    // Effects panel
    effectsPanel = std::make_unique<EffectsPanel>(*this);
    addChildComponent(effectsPanel.get()); // Use addChildComponent so it's hidden by default

    // Non-modal instrument picker (opened from a track's instrument selector)
    instrumentPicker = std::make_unique<InstrumentPickerPanel>(*this);
    addChildComponent(instrumentPicker.get()); // hidden until a selector is clicked

    // Non-modal FX clip browser (opened from the transport "FX" button)
    fxBrowser = std::make_unique<FXClipBrowserPanel>(*this);
    addChildComponent(fxBrowser.get()); // hidden until the FX button is clicked

    // Tempo panel (same style as the effects panel)
    tempoPanel = std::make_unique<TempoPanel>(*this);
    addChildComponent(tempoPanel.get());

    // Octave/semitone-shift strips for the per-note editor (hidden until Edit Notes opens).
    // SEMI is clip-adjacent (slot 0); OCT sits one slot to its right (slot 1).
    noteSemitoneToolbar = std::make_unique<NoteShiftToolbar>(*this, NoteShiftToolbar::Mode::Semitone, 0);
    addChildComponent(noteSemitoneToolbar.get());
    noteShiftToolbar = std::make_unique<NoteShiftToolbar>(*this, NoteShiftToolbar::Mode::Octave, 1);
    addChildComponent(noteShiftToolbar.get());
    // Reset bar at the clip's top edge (hidden until Edit Notes opens AND something is resettable).
    noteResetBar = std::make_unique<NoteResetBar>(*this);
    addChildComponent(noteResetBar.get());
    // Single "Clear" chip for the volume-envelope / fade editors (hidden until one opens AND
    // there is something to clear). Same clip-anchored, above-the-dim placement as NoteResetBar.
    clipResetBar = std::make_unique<ClipResetBar>(*this);
    addChildComponent(clipResetBar.get());

    // Icon buttons - top right (hamburger menu for shortcuts, gear for settings)
    shortcutsButton = std::make_unique<IconButton>("Shortcuts", IconButton::HamburgerMenu);
    shortcutsButton->setTooltip("Keyboard Shortcuts");
    shortcutsButton->setAccentColor(customAccentColor);
    shortcutsButton->addListener(this);
    addAndMakeVisible(shortcutsButton.get());

    settingsButton = std::make_unique<IconButton>("Settings", IconButton::SettingsGear);
    settingsButton->setTooltip("Settings");
    settingsButton->setAccentColor(customAccentColor);
    settingsButton->addListener(this);
    addAndMakeVisible(settingsButton.get());
}

void MainComponent::buttonClicked(juce::Button* button) {
    // First press while a menu/panel is open just CLOSES it — the button itself does nothing;
    // the user presses again (now that the menu is gone) to actually use the button.
    //   - Clip editors (volume envelope / fades / notes): detected via their edit-mode flags.
    //   - Floating panels (Effects / Tempo / etc.): they auto-hide on mouseDown via their
    //     global listener (before this fires on mouseUp), so isVisible() is already false here;
    //     we detect the just-now dismissal by timestamp instead (markTransientDismissed()).
    if (isEnvelopeEditing() || isFadeEditing() || isNoteEditing()) {
        if (isEnvelopeEditing()) commitAndClearEnvelopeEditors();
        if (isFadeEditing())     commitAndClearFadeEditors();
        if (isNoteEditing())     commitAndClearNoteEditors();
        return;
    }
    if (consumeRecentTransientDismiss()) return;

    // Close shortcuts panel if visible when clicking any button (except the shortcuts button itself)
    if (shortcutsPanel && shortcutsPanel->isVisible() && button != shortcutsButton.get()) {
        shortcutsPanel->hide();
    }

    // Close settings panel if visible when clicking any button (except the settings button itself)
    if (settingsPanel && settingsPanel->isVisible() && button != settingsButton.get()) {
        settingsPanel->hide();
    }

    if (button == homeButton.get()) {
        onBackClick();
    } else if (button == recordButton.get()) {
        onRecordClick();
    } else if (button == playButton.get()) {
        onPlayClick();
    } else if (button == metronomeButton.get()) {
        onMetronomeToggle();
    } else if (button == clearButton.get()) {
        onClearClick();
    } else if (button == clearTrackButton.get()) {
        if (selectedTrackIndex >= 0 && selectedTrackIndex < static_cast<int>(tracks.size())) {
            onClearTrack(static_cast<size_t>(selectedTrackIndex));
        }
    } else if (button == addTrackButton.get()) {
        onAddTrackClick();
    } else if (button == removeTrackButton.get()) {
        onRemoveTrackClick();
    } else if (button == undoButton.get()) {
        onUndo();
    } else if (button == redoButton.get()) {
        onRedo();
    } else if (button == fxClipsButton.get()) {
        if (fxBrowser && fxBrowser->isVisible()) {
            fxBrowser->hide();
        } else if (fxBrowser) {
            if (instrumentPicker && instrumentPicker->isVisible()) instrumentPicker->hide();
            fxBrowser->show();
        }
    } else if (button == importButton.get()) {
        onImportClip();
    } else if (button == exportButton.get()) {
        onExportAudio();
    } else if (button == saveButton.get()) {
        onSaveProject();
    } else if (button == loadButton.get()) {
        onLoadProject();
    } else if (button == shortcutsButton.get()) {
        // Toggle shortcuts panel
        if (shortcutsPanel->isVisible()) {
            shortcutsPanel->hide();
        } else {
            // Close settings panel if open
            if (settingsPanel->isVisible()) {
                settingsPanel->hide();
            }
            shortcutsPanel->show();
        }
    } else if (button == settingsButton.get()) {
        // Toggle settings panel
        if (settingsPanel->isVisible()) {
            settingsPanel->hide();
        } else {
            // Close shortcuts panel if open
            if (shortcutsPanel->isVisible()) {
                shortcutsPanel->hide();
            }
            settingsPanel->show();
        }
    } else {
        // Any other button click closes both panels
        if (shortcutsPanel->isVisible()) {
            shortcutsPanel->hide();
        }
        if (settingsPanel->isVisible()) {
            settingsPanel->hide();
        }
    }
}
