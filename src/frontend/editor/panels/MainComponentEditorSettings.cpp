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

void MainComponent::toggleEffectsPanel(size_t trackIndex, int clipIndex, juce::Point<int> screenPos) {
    if (effectsPanel) {
        if (effectsPanel->isVisible()) {
            // Switch to show the new clip's effects instead of closing
            effectsPanel->showForClip(trackIndex, clipIndex, screenPos);
        } else {
            // Hide other panels
            if (shortcutsPanel && shortcutsPanel->isVisible()) {
                shortcutsPanel->hide();
            }
            if (settingsPanel && settingsPanel->isVisible()) {
                settingsPanel->hide();
            }
            if (tempoPanel && tempoPanel->isVisible()) {
                tempoPanel->hide();
            }
            effectsPanel->showForClip(trackIndex, clipIndex, screenPos);
        }
    }
}

// Color setter methods
void MainComponent::setAccentColor(juce::Colour color) {
    customAccentColor = color;
    
    // Update all existing clips' colors to match the new accent color
    for (auto& track : tracks) {
        for (auto& clip : track.clips) {
            clip.color = color;
        }
    }
    // Also update the current recording clip if recording
    if (recording) {
        currentRecordingClip.color = color;
    }
    
    // Update all components that use accent color
    repaint();
    // Update track control panels (volume sliders, buttons)
    for (auto& panel : trackControlPanels) {
        if (panel) {
            panel->updateAccentColor(color);
        }
    }
    // Update waveform components (clip borders and waveforms)
    for (auto& lane : trackLanes) {
        if (lane) {
            if (auto* waveform = lane->getWaveformComponent()) {
                waveform->updateAccentColor(color);
            }
        }
    }
    // Update BPM control accent color (button text stays white)
    if (bpmControl) {
        bpmControl->setAccentColor(color);
    }

    // Update top bar icon buttons with accent color
    if (homeButton) {
        homeButton->setAccentColor(color);
    }
    if (settingsButton) {
        settingsButton->setAccentColor(color);
    }
    if (shortcutsButton) {
        shortcutsButton->setAccentColor(color);
    }
    if (metronomeButton) {
        metronomeButton->setAccentColor(color);
    }

    // Update button look and feel with accent color
    if (auto* dawLookAndFeel = dynamic_cast<DAWButtonLookAndFeel*>(lookAndFeelPtr.get())) {
        dawLookAndFeel->setAccentColor(color);
        // Repaint all buttons to show new color
        if (recordButton) recordButton->repaint();
        if (playButton) playButton->repaint();
        if (clearButton) clearButton->repaint();
        if (clearTrackButton) clearTrackButton->repaint();
        if (addTrackButton) addTrackButton->repaint();
        if (removeTrackButton) removeTrackButton->repaint();
        if (undoButton) undoButton->repaint();
        if (redoButton) redoButton->repaint();
        if (importButton) importButton->repaint();
        if (exportButton) exportButton->repaint();
        if (saveButton) saveButton->repaint();
        if (loadButton) loadButton->repaint();
    }

    // Update scrollbar colors
    trackViewport.getHorizontalScrollBar().setColour(juce::ScrollBar::thumbColourId, color);
    trackViewport.getHorizontalScrollBar().setColour(juce::ScrollBar::trackColourId, color.darker(0.3f));
    trackViewport.getVerticalScrollBar().setColour(juce::ScrollBar::thumbColourId, color);
    trackViewport.getVerticalScrollBar().setColour(juce::ScrollBar::trackColourId, color.darker(0.3f));
    controlsViewport.getVerticalScrollBar().setColour(juce::ScrollBar::thumbColourId, color);
    controlsViewport.getVerticalScrollBar().setColour(juce::ScrollBar::trackColourId, color.darker(0.3f));
    
    // Repaint viewports to show updated scrollbar colors
    trackViewport.repaint();
    controlsViewport.repaint();

    // Update effects panel scrollbar
    if (effectsPanel) {
        effectsPanel->updateAccentColor(color);
    }

    // Recolor the Settings panel dropdowns/controls and the floating instrument picker.
    if (settingsPanel) settingsPanel->updateAccentColor(color);
    if (instrumentPicker) instrumentPicker->setAccentColor(color);

    // Auto-save settings when color changes
    saveSettings();
}

void MainComponent::setPlayheadColor(juce::Colour color) {
    customPlayheadColor = color;
    // Update playhead overlay
    if (playheadOverlay) {
        playheadOverlay->repaint();
    }
    repaint();

    // Auto-save settings when color changes
    saveSettings();
}

bool MainComponent::rescanAudioDevices() {
    // Cannot rescan while recording or playing
    if (recording || playing) {
        return false;
    }

    // Clean up existing streams
    recorder.cleanup();
    player.cleanup();

    // Terminate and re-initialize PortAudio to detect new devices
    Pa_Terminate();

    PaError err = Pa_Initialize();
    if (err != paNoError) {
        std::cerr << "Failed to re-initialize PortAudio: " << Pa_GetErrorText(err) << std::endl;
        return false;
    }

    // Re-initialize recorder and player
    recorder.initialize();
    player.initialize();

    return true;
}

// Settings and session persistence
juce::File MainComponent::getSettingsFile() const {
    // Use JUCE's application data directory for cross-platform support
    auto appDataDir = juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
                        .getChildFile("Sonora");
    if (!appDataDir.exists()) {
        appDataDir.createDirectory();
    }
    return appDataDir.getChildFile("settings.json");
}

juce::File MainComponent::getSessionFile() const {
    auto appDataDir = juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
                        .getChildFile("Sonora");
    if (!appDataDir.exists()) {
        appDataDir.createDirectory();
    }
    return appDataDir.getChildFile("session.json");
}

void MainComponent::saveSettings() {
    // Don't save during initial load to prevent overwriting with incomplete data
    if (isLoadingSettings) {
        return;
    }

    juce::DynamicObject* settings = new juce::DynamicObject();

    // Colors
    settings->setProperty("accentColor", static_cast<juce::int64>(customAccentColor.getARGB()));
    settings->setProperty("playheadColor", static_cast<juce::int64>(customPlayheadColor.getARGB()));

    // Metronome settings
    settings->setProperty("bpm", static_cast<double>(bpm));
    settings->setProperty("metronomeEnabled", metronomeEnabled);
    settings->setProperty("timeSignatureNumerator", timeSignatureNumerator);
    settings->setProperty("timeSignatureDenominator", timeSignatureDenominator);
    settings->setProperty("countInBeats", countInBeats);

    // Overall project key (auto-tune target for future converted clips).
    // -1 keyRoot means "None" — no snapping (default, today's behavior).
    settings->setProperty("projectKeyRoot", projectKeyRoot);
    settings->setProperty("projectScale", projectScale);

    // Audio device indices
    settings->setProperty("inputDeviceIndex", recorder.getInputDevice());
    settings->setProperty("outputDeviceIndex", player.getOutputDevice());

    // Write to file
    juce::var settingsVar(settings);
    juce::String json = juce::JSON::toString(settingsVar);
    getSettingsFile().replaceWithText(json);
}

void MainComponent::loadSettings() {
    juce::File settingsFile = getSettingsFile();
    if (!settingsFile.existsAsFile()) {
        return; // No settings file yet, use defaults
    }

    // Set flag to prevent auto-save during load
    isLoadingSettings = true;

    juce::String json = settingsFile.loadFileAsString();
    juce::var settingsVar = juce::JSON::parse(json);

    if (!settingsVar.isObject()) {
        isLoadingSettings = false; // Reset flag before returning
        return; // Invalid settings file
    }

    // Load colors
    if (settingsVar.hasProperty("accentColor")) {
        juce::uint32 colorValue = static_cast<juce::uint32>(static_cast<juce::int64>(settingsVar["accentColor"]));
        setAccentColor(juce::Colour(colorValue));
    }
    if (settingsVar.hasProperty("playheadColor")) {
        juce::uint32 colorValue = static_cast<juce::uint32>(static_cast<juce::int64>(settingsVar["playheadColor"]));
        setPlayheadColor(juce::Colour(colorValue));
    }

    // Load metronome settings
    if (settingsVar.hasProperty("bpm")) {
        float loadedBpm = static_cast<float>(static_cast<double>(settingsVar["bpm"]));
        bpm = loadedBpm;
        player.setBPM(bpm);
        if (bpmControl) {
            bpmControl->setBpm(bpm);
        }
        if (settingsPanel) {
            settingsPanel->updateBpmSlider(bpm);
        }
    }
    if (settingsVar.hasProperty("metronomeEnabled")) {
        metronomeEnabled = static_cast<bool>(settingsVar["metronomeEnabled"]);
        if (metronomeButton) {
            metronomeButton->setActive(metronomeEnabled);
        }
    }

    // Overall project key (auto-tune target for future converted clips)
    if (settingsVar.hasProperty("projectKeyRoot")) {
        projectKeyRoot = static_cast<int>(settingsVar["projectKeyRoot"]);
    }
    if (settingsVar.hasProperty("projectScale")) {
        projectScale = settingsVar["projectScale"].toString();
    }
    if (settingsPanel) {
        settingsPanel->updateProjectKey(projectKeyRoot, projectScale);
    }
    if (settingsVar.hasProperty("timeSignatureNumerator")) {
        timeSignatureNumerator = static_cast<int>(settingsVar["timeSignatureNumerator"]);
    }
    if (settingsVar.hasProperty("timeSignatureDenominator")) {
        timeSignatureDenominator = static_cast<int>(settingsVar["timeSignatureDenominator"]);
    }
    player.setTimeSignature(timeSignatureNumerator, timeSignatureDenominator);
    if (settingsPanel) {
        settingsPanel->updateTimeSignature(timeSignatureNumerator, timeSignatureDenominator);
    }

    if (settingsVar.hasProperty("countInBeats")) {
        countInBeats = static_cast<int>(settingsVar["countInBeats"]);
    }
    if (settingsPanel) {
        settingsPanel->updateCountInCombo(countInBeats);
    }

    // Load audio device settings (apply after a short delay to ensure devices are initialized)
    if (settingsVar.hasProperty("inputDeviceIndex")) {
        int inputIndex = static_cast<int>(settingsVar["inputDeviceIndex"]);
        recorder.setInputDevice(inputIndex);
    }
    if (settingsVar.hasProperty("outputDeviceIndex")) {
        int outputIndex = static_cast<int>(settingsVar["outputDeviceIndex"]);
        player.setOutputDevice(outputIndex);
        recorder.setMonitoringOutputDevice(outputIndex);
    }

    // Clear flag after loading is complete
    isLoadingSettings = false;
}

void MainComponent::toggleSettingsPanel() {
    if (settingsPanel) {
        if (settingsPanel->isVisible()) {
            settingsPanel->hide();
        } else {
            if (shortcutsPanel && shortcutsPanel->isVisible()) {
                shortcutsPanel->hide();
            }
            if (effectsPanel && effectsPanel->isVisible()) {
                effectsPanel->hide();
            }
            settingsPanel->show();
        }
    }
}

void MainComponent::toggleShortcutsPanel() {
    if (shortcutsPanel) {
        if (shortcutsPanel->isVisible()) {
            shortcutsPanel->hide();
        } else {
            if (settingsPanel && settingsPanel->isVisible()) {
                settingsPanel->hide();
            }
            if (effectsPanel && effectsPanel->isVisible()) {
                effectsPanel->hide();
            }
            shortcutsPanel->show();
        }
    }
}
