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

// SettingsPanel implementation
MainComponent::SettingsPanel::SettingsPanel(MainComponent& parent) : owner(parent) {
    setOpaque(false);
    // Don't intercept all clicks - let clicks outside pass through
    setInterceptsMouseClicks(false, false);
    startTimer(16); // ~60 FPS for smooth animation

    initializeColors();

    // Styled dropdown look shared by every ComboBox in this panel, so they match
    // the instrument selector instead of JUCE's flat default popup.
    {
        auto laf = std::make_unique<DAWSettingsComboLookAndFeel>();
        laf->setAccentColor(owner.getAccentColor());
        // Bound the dropdowns to the main window so they stay on the page and scroll.
        // (Must be the window, not this panel: SettingsPanel uses
        // setInterceptsMouseClicks(false,false), which would block clicks on an in-panel menu.)
        laf->setPopupParent(&owner);
        comboLookAndFeel = std::move(laf);
    }

    // Create audio device combo boxes (labels are drawn in paint())
    inputDeviceCombo = std::make_unique<HoverComboBox>("Input Device Combo");
    inputDeviceCombo->setColour(juce::ComboBox::backgroundColourId, DAWColors::trackBg);
    inputDeviceCombo->setColour(juce::ComboBox::textColourId, DAWColors::text);
    inputDeviceCombo->setColour(juce::ComboBox::outlineColourId, DAWColors::border);
    inputDeviceCombo->setColour(juce::ComboBox::arrowColourId, DAWColors::textDim);
    inputDeviceCombo->setLookAndFeel(comboLookAndFeel.get());
    inputDeviceCombo->addListener(this);
    addAndMakeVisible(inputDeviceCombo.get());

    outputDeviceCombo = std::make_unique<HoverComboBox>("Output Device Combo");
    outputDeviceCombo->setColour(juce::ComboBox::backgroundColourId, DAWColors::trackBg);
    outputDeviceCombo->setColour(juce::ComboBox::textColourId, DAWColors::text);
    outputDeviceCombo->setColour(juce::ComboBox::outlineColourId, DAWColors::border);
    outputDeviceCombo->setColour(juce::ComboBox::arrowColourId, DAWColors::textDim);
    outputDeviceCombo->setLookAndFeel(comboLookAndFeel.get());
    outputDeviceCombo->addListener(this);
    addAndMakeVisible(outputDeviceCombo.get());

    // BPM slider for metronome tempo
    bpmSlider = std::make_unique<juce::Slider>(juce::Slider::LinearHorizontal, juce::Slider::NoTextBox);
    bpmSlider->setRange(40.0, 300.0, 1.0);
    bpmSlider->setValue(owner.bpm);
    bpmSlider->setColour(juce::Slider::trackColourId, DAWColors::trackBg);
    bpmSlider->setColour(juce::Slider::thumbColourId, owner.getAccentColor());
    bpmSlider->setColour(juce::Slider::backgroundColourId, DAWColors::border);
    bpmSlider->addListener(this);
    addAndMakeVisible(bpmSlider.get());

    bpmValueLabel = std::make_unique<juce::Label>("bpmValue", juce::String(static_cast<int>(owner.bpm)));
    bpmValueLabel->setFont(juce::FontOptions().withHeight(14.0f).withStyle("bold"));
    bpmValueLabel->setColour(juce::Label::textColourId, owner.getAccentColor());
    bpmValueLabel->setJustificationType(juce::Justification::centred);
    addAndMakeVisible(bpmValueLabel.get());

    // Time signature selector
    timeSignatureCombo = std::make_unique<HoverComboBox>("Time Signature");
    timeSignatureCombo->setColour(juce::ComboBox::backgroundColourId, DAWColors::trackBg);
    timeSignatureCombo->setColour(juce::ComboBox::textColourId, DAWColors::text);
    timeSignatureCombo->setColour(juce::ComboBox::outlineColourId, DAWColors::border);
    timeSignatureCombo->setColour(juce::ComboBox::arrowColourId, DAWColors::textDim);
    timeSignatureCombo->setLookAndFeel(comboLookAndFeel.get());
    timeSignatureCombo->addItem("4/4", 1);
    timeSignatureCombo->addItem("3/4", 2);
    timeSignatureCombo->addItem("2/4", 3);
    timeSignatureCombo->addItem("6/8", 4);
    timeSignatureCombo->addItem("5/4", 5);
    timeSignatureCombo->addItem("7/8", 6);
    timeSignatureCombo->addItem("12/8", 7);
    timeSignatureCombo->setSelectedId(1); // Default to 4/4
    timeSignatureCombo->addListener(this);
    addAndMakeVisible(timeSignatureCombo.get());

    // Count-in selector — beats of metronome pre-roll before record/play auto-starts.
    // Item id encodes the beat count directly (id 1 == Off == 0 beats).
    countInCombo = std::make_unique<HoverComboBox>("Count-In");
    countInCombo->setColour(juce::ComboBox::backgroundColourId, DAWColors::trackBg);
    countInCombo->setColour(juce::ComboBox::textColourId, DAWColors::text);
    countInCombo->setColour(juce::ComboBox::outlineColourId, DAWColors::border);
    countInCombo->setColour(juce::ComboBox::arrowColourId, DAWColors::textDim);
    countInCombo->setLookAndFeel(comboLookAndFeel.get());
    countInCombo->addItem("Off", 1);          // 0 beats
    countInCombo->addItem("1 beat", 2);       // 1
    countInCombo->addItem("2 beats", 3);      // 2
    countInCombo->addItem("4 beats", 4);      // 4 (default)
    countInCombo->addItem("8 beats", 5);      // 8
    countInCombo->addListener(this);
    addAndMakeVisible(countInCombo.get());
    updateCountInCombo(owner.countInBeats);

    // Project key selector — auto-tune target for FUTURE converted clips.
    // Item id 1 = "None" (keyRoot -1); ids 2..13 map to keyRoot 0..11 (C..B).
    keyCombo = std::make_unique<HoverComboBox>("Key");
    keyCombo->setColour(juce::ComboBox::backgroundColourId, DAWColors::trackBg);
    keyCombo->setColour(juce::ComboBox::textColourId, DAWColors::text);
    keyCombo->setColour(juce::ComboBox::outlineColourId, DAWColors::border);
    keyCombo->setColour(juce::ComboBox::arrowColourId, DAWColors::textDim);
    keyCombo->setLookAndFeel(comboLookAndFeel.get());
    keyCombo->addItem("None", 1);
    {
        const char* noteNames[] = {"C", "C#", "D", "D#", "E", "F",
                                   "F#", "G", "G#", "A", "A#", "B"};
        for (int i = 0; i < 12; ++i)
            keyCombo->addItem(noteNames[i], i + 2);
    }
    keyCombo->setSelectedId(owner.projectKeyRoot < 0 ? 1 : owner.projectKeyRoot + 2,
                            juce::dontSendNotification);
    keyCombo->addListener(this);
    addAndMakeVisible(keyCombo.get());

    scaleCombo = std::make_unique<HoverComboBox>("Scale");
    scaleCombo->setColour(juce::ComboBox::backgroundColourId, DAWColors::trackBg);
    scaleCombo->setColour(juce::ComboBox::textColourId, DAWColors::text);
    scaleCombo->setColour(juce::ComboBox::outlineColourId, DAWColors::border);
    scaleCombo->setColour(juce::ComboBox::arrowColourId, DAWColors::textDim);
    scaleCombo->setLookAndFeel(comboLookAndFeel.get());
    scaleCombo->addItem("Major", 1);
    scaleCombo->addItem("Minor", 2);
    scaleCombo->setSelectedId(owner.projectScale == "minor" ? 2 : 1,
                             juce::dontSendNotification);
    scaleCombo->addListener(this);
    addAndMakeVisible(scaleCombo.get());

    refreshDeviceLists();
}

MainComponent::SettingsPanel::~SettingsPanel() {
    // Detach the shared LookAndFeel from every combo before it is destroyed.
    for (auto* c : { inputDeviceCombo.get(), outputDeviceCombo.get(),
                     timeSignatureCombo.get(), countInCombo.get(), keyCombo.get(), scaleCombo.get() })
        if (c) c->setLookAndFeel(nullptr);
}

void MainComponent::SettingsPanel::refreshDeviceLists() {
    // Refresh input devices
    inputDeviceCombo->clear();
    auto inputDevices = AudioRecorder::getAvailableInputDevices();
    const int configuredInputDevice = owner.recorder.getInputDevice();
    const int defaultInputDevice = AudioRecorder::getDefaultInputDeviceIndex();
    int resolvedInputDevice = configuredInputDevice;
    if (resolvedInputDevice < 0) {
        resolvedInputDevice = defaultInputDevice;
    }
    if (resolvedInputDevice < 0 && !inputDevices.empty()) {
        resolvedInputDevice = inputDevices.front().first;
    }

    int selectedInputIndex = -1;
    for (size_t i = 0; i < inputDevices.size(); i++) {
        inputDeviceCombo->addItem(juce::String(inputDevices[i].second), i + 1);  // ComboBox IDs start at 1
        if (inputDevices[i].first == resolvedInputDevice) {
            selectedInputIndex = static_cast<int>(i) + 1;
        }
    }

    if (selectedInputIndex >= 0) {
        inputDeviceCombo->setSelectedId(selectedInputIndex, juce::dontSendNotification);
        if (configuredInputDevice != resolvedInputDevice) {
            owner.recorder.setInputDevice(resolvedInputDevice);
            owner.saveSettings();
        }
    } else if (!inputDevices.empty()) {
        inputDeviceCombo->setSelectedId(1, juce::dontSendNotification);
        const int fallbackInputDevice = inputDevices.front().first;
        if (configuredInputDevice != fallbackInputDevice) {
            owner.recorder.setInputDevice(fallbackInputDevice);
            owner.saveSettings();
        }
    }

    // Refresh output devices
    outputDeviceCombo->clear();
    auto outputDevices = AudioPlayer::getAvailableOutputDevices();
    int selectedOutputIndex = -1;
    for (size_t i = 0; i < outputDevices.size(); i++) {
        outputDeviceCombo->addItem(juce::String(outputDevices[i].second), i + 1);  // ComboBox IDs start at 1
        if (outputDevices[i].first == owner.player.getOutputDevice()) {
            selectedOutputIndex = static_cast<int>(i) + 1;
        }
    }
    if (selectedOutputIndex >= 0) {
        outputDeviceCombo->setSelectedId(selectedOutputIndex, juce::dontSendNotification);
    } else if (!outputDevices.empty()) {
        outputDeviceCombo->setSelectedId(1, juce::dontSendNotification);  // Select first device by default
    }
}

void MainComponent::SettingsPanel::comboBoxChanged(juce::ComboBox* comboBox) {
    if (comboBox == inputDeviceCombo.get()) {
        int selectedId = inputDeviceCombo->getSelectedId() - 1;  // Convert from 1-based to 0-based
        auto inputDevices = AudioRecorder::getAvailableInputDevices();
        if (selectedId >= 0 && selectedId < static_cast<int>(inputDevices.size())) {
            owner.recorder.setInputDevice(inputDevices[selectedId].first);
            owner.saveSettings();  // Auto-save settings
        }
    } else if (comboBox == outputDeviceCombo.get()) {
        int selectedId = outputDeviceCombo->getSelectedId() - 1;  // Convert from 1-based to 0-based
        auto outputDevices = AudioPlayer::getAvailableOutputDevices();
        if (selectedId >= 0 && selectedId < static_cast<int>(outputDevices.size())) {
            int deviceIndex = outputDevices[selectedId].first;
            owner.player.setOutputDevice(deviceIndex);
            // Also set the monitoring output so recording plays back through same device
            owner.recorder.setMonitoringOutputDevice(deviceIndex);
            owner.saveSettings();  // Auto-save settings
        }
    } else if (comboBox == timeSignatureCombo.get()) {
        int selectedId = timeSignatureCombo->getSelectedId();
        int numerator = 4, denominator = 4;
        switch (selectedId) {
            case 1: numerator = 4; denominator = 4; break;  // 4/4
            case 2: numerator = 3; denominator = 4; break;  // 3/4
            case 3: numerator = 2; denominator = 4; break;  // 2/4
            case 4: numerator = 6; denominator = 8; break;  // 6/8
            case 5: numerator = 5; denominator = 4; break;  // 5/4
            case 6: numerator = 7; denominator = 8; break;  // 7/8
            case 7: numerator = 12; denominator = 8; break; // 12/8
        }
        owner.timeSignatureNumerator = numerator;
        owner.timeSignatureDenominator = denominator;
        owner.player.setTimeSignature(numerator, denominator);
        // Re-bar the ruler + in-lane grid so downbeats land every `numerator` beats.
        owner.repaint();
        owner.pushGridTempoToLanes();
        owner.saveSettings();  // Auto-save settings
    } else if (comboBox == countInCombo.get()) {
        // Item id -> beats: 1=Off(0), 2=1, 3=2, 4=4, 5=8
        switch (countInCombo->getSelectedId()) {
            case 1: owner.countInBeats = 0; break;
            case 2: owner.countInBeats = 1; break;
            case 3: owner.countInBeats = 2; break;
            case 4: owner.countInBeats = 4; break;
            case 5: owner.countInBeats = 8; break;
            default: owner.countInBeats = 4; break;
        }
        owner.saveSettings();  // Auto-save settings
    } else if (comboBox == keyCombo.get() || comboBox == scaleCombo.get()) {
        // Key combo: id 1 = None (-1), ids 2..13 = keyRoot 0..11 (C..B)
        int keyId = keyCombo->getSelectedId();
        int keyRoot = (keyId <= 1) ? -1 : (keyId - 2);
        juce::String scale = (scaleCombo->getSelectedId() == 2) ? "minor" : "major";
        owner.onProjectKeyChange(keyRoot, scale);
    }
}

void MainComponent::SettingsPanel::sliderValueChanged(juce::Slider* slider) {
    if (slider == bpmSlider.get()) {
        float newBpm = static_cast<float>(bpmSlider->getValue());
        owner.onBpmChange(newBpm);
        bpmValueLabel->setText(juce::String(static_cast<int>(newBpm)), juce::dontSendNotification);
        owner.saveSettings();  // Auto-save settings
    }
}

void MainComponent::SettingsPanel::show() {
    visible = true;
    setVisible(true);
    toFront(false); // Bring to front but don't grab focus

    // Rescan audio devices to detect newly connected devices (only when not busy)
    if (!owner.isAudioBusy()) {
        owner.rescanAudioDevices();
    }
    refreshDeviceLists();  // Refresh device lists when panel is shown
    deviceRefreshCounter = 0;  // Reset counter
}

void MainComponent::SettingsPanel::hide() {
    visible = false;
    // Don't setVisible(false) immediately - let animation finish
}

void MainComponent::SettingsPanel::updateBpmSlider(float newBpm) {
    if (bpmSlider != nullptr) {
        bpmSlider->setValue(newBpm, juce::dontSendNotification);
    }
    if (bpmValueLabel != nullptr) {
        bpmValueLabel->setText(juce::String(static_cast<int>(newBpm)), juce::dontSendNotification);
    }
}

void MainComponent::SettingsPanel::updateTimeSignature(int numerator, int denominator) {
    if (timeSignatureCombo == nullptr) return;

    // Map numerator/denominator to combo box ID
    int comboId = 1; // Default to 4/4
    if (numerator == 4 && denominator == 4) comboId = 1;
    else if (numerator == 3 && denominator == 4) comboId = 2;
    else if (numerator == 2 && denominator == 4) comboId = 3;
    else if (numerator == 6 && denominator == 8) comboId = 4;
    else if (numerator == 5 && denominator == 4) comboId = 5;
    else if (numerator == 7 && denominator == 8) comboId = 6;
    else if (numerator == 12 && denominator == 8) comboId = 7;

    timeSignatureCombo->setSelectedId(comboId, juce::dontSendNotification);
}

void MainComponent::SettingsPanel::updateCountInCombo(int beats) {
    if (countInCombo == nullptr) return;
    // beats -> item id: 0=Off(1), 1=2, 2=3, 4=4, 8=5
    int comboId = 4; // default 4 beats
    switch (beats) {
        case 0: comboId = 1; break;
        case 1: comboId = 2; break;
        case 2: comboId = 3; break;
        case 4: comboId = 4; break;
        case 8: comboId = 5; break;
        default: comboId = 4; break;
    }
    countInCombo->setSelectedId(comboId, juce::dontSendNotification);
}

void MainComponent::SettingsPanel::updateProjectKey(int keyRoot, juce::String scale) {
    if (keyCombo != nullptr) {
        keyCombo->setSelectedId(keyRoot < 0 ? 1 : keyRoot + 2, juce::dontSendNotification);
    }
    if (scaleCombo != nullptr) {
        scaleCombo->setSelectedId(scale == "minor" ? 2 : 1, juce::dontSendNotification);
    }
}

void MainComponent::SettingsPanel::buttonClicked(juce::Button* button) {
    // No buttons to handle - colors are selected by clicking swatches
}

void MainComponent::SettingsPanel::initializeColors() {
    // Use shared color palette
    baseColors = SonoraColors::accentPalette;
}

juce::Rectangle<float> MainComponent::SettingsPanel::getColorSwatchBounds(int index, float startY, bool /*isAccent*/) {
    float swatchSize = 32.0f;
    float swatchSpacing = 8.0f;
    int swatchesPerRow = 4;
    float leftMargin = 20.0f;

    int row = index / swatchesPerRow;
    int col = index % swatchesPerRow;
    float x = leftMargin + col * (swatchSize + swatchSpacing);
    float y = startY + row * (swatchSize + swatchSpacing);

    return juce::Rectangle<float>(x, y, swatchSize, swatchSize);
}

int MainComponent::SettingsPanel::getColorSwatchAtPosition(juce::Point<float> pos, float startY, bool isAccent) {
    for (size_t i = 0; i < baseColors.size(); i++) {
        auto swatch = getColorSwatchBounds(static_cast<int>(i), startY, isAccent);
        if (swatch.contains(pos)) {
            return static_cast<int>(i);
        }
    }
    return -1;
}
