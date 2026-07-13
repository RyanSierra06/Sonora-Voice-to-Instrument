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

// ==================== TrackControlPanel (fixed left panel) ====================
TrackControlPanel::TrackControlPanel(size_t index, TrackInfo& t,
                                    std::function<void(size_t)> onSelect,
                                    std::function<void(size_t)> onDeleteClipAtPlayhead,
                                    std::function<void(size_t, float)> onVolumeChange,
                                    std::function<void(size_t, bool)> onMuteChange,
                                    std::function<void(size_t)> onSplitAction,
                                    std::function<void(size_t, const std::string&)> onInstrumentChange,
                                    std::function<void()> onAnyButtonClick)
    : trackIndex(index), track(t), onSelectCallback(onSelect), onDeleteClipAtPlayheadCallback(onDeleteClipAtPlayhead),
      onVolumeChangeCallback(onVolumeChange), onMuteChangeCallback(onMuteChange),
      onSplitCallback(onSplitAction),
      onInstrumentChangeCallback(onInstrumentChange),
      onAnyButtonClickCallback(onAnyButtonClick), isSelected(false),
      currentAccentColor(DAWColors::accent) {
    setOpaque(true);

    auto lookAndFeel = std::make_unique<DAWButtonLookAndFeel>();
    setLookAndFeel(lookAndFeel.get());
    lookAndFeelPtr = std::move(lookAndFeel);

    muteButton = std::make_unique<IconButton>("Mute", IconButton::Mute);
    muteButton->setTooltip("Mute track");
    muteButton->setActive(track.muted);
    muteButton->addListener(this);
    addAndMakeVisible(muteButton.get());

    soloButton = std::make_unique<IconButton>("Solo", IconButton::Solo);
    soloButton->setTooltip("Solo track");
    soloButton->setActive(track.solo);
    soloButton->addListener(this);
    addAndMakeVisible(soloButton.get());

    clearTrackButton = std::make_unique<IconButton>("Delete", IconButton::Delete);
    clearTrackButton->setTooltip("Delete clip at playhead");
    clearTrackButton->addListener(this);
    addAndMakeVisible(clearTrackButton.get());

    // Split button - splits clips at playhead
    splitButton = std::make_unique<IconButton>("Split", IconButton::Scissors);
    splitButton->setTooltip("Split clip at playhead");
    splitButton->addListener(this);
    addAndMakeVisible(splitButton.get());

    volumeSlider = std::make_unique<juce::Slider>(juce::Slider::LinearHorizontal, juce::Slider::NoTextBox);
    volumeSlider->setScrollWheelEnabled(false);
    volumeSlider->setRange(0.0, 2.0, 0.01);
    volumeSlider->setValue(track.volume);
    volumeSlider->setDoubleClickReturnValue(true, 1.0);
    volumeSlider->setColour(juce::Slider::trackColourId, currentAccentColor);
    volumeSlider->setColour(juce::Slider::thumbColourId, DAWColors::text);
    volumeSlider->setColour(juce::Slider::backgroundColourId, DAWColors::button);
    volumeSlider->addListener(this);
    addAndMakeVisible(volumeSlider.get());

    // Instrument selector ComboBox — opens the non-modal InstrumentPickerPanel
    // (which floats while the track area scrolls) instead of JUCE's modal popup.
    instrumentCombo = std::make_unique<InstrumentComboBox>("Instrument");
    instrumentCombo->onOpenRequested = [this] {
        if (onInstrumentPopupRequested) onInstrumentPopupRequested(trackIndex);
    };
    instrumentCombo->setTooltip("Select instrument for this track");
    instrumentCombo->setColour(juce::ComboBox::backgroundColourId, DAWColors::panel);
    instrumentCombo->setColour(juce::ComboBox::textColourId, DAWColors::text);
    instrumentCombo->setColour(juce::ComboBox::outlineColourId, DAWColors::border);
    instrumentCombo->setColour(juce::ComboBox::arrowColourId, DAWColors::textDim);
    auto instrumentComboLookAndFeel = std::make_unique<DAWPanelComboLookAndFeel>();
    instrumentComboLookAndFeel->setAccentColor(currentAccentColor);
    instrumentCombo->setLookAndFeel(instrumentComboLookAndFeel.get());
    instrumentComboLookAndFeelPtr = std::move(instrumentComboLookAndFeel);
    populateInstrumentCombo();
    instrumentCombo->addListener(this);
    addAndMakeVisible(instrumentCombo.get());

    // Set initial selection based on track's instrument
    setInstrument(track.instrumentName);
}

// Single source of truth for the instrument list — iterated by BOTH the combo
// (to build its item IDs + the instrumentNames key map) and the non-modal
// InstrumentPickerPanel (to render its rows). Keeping one ordered catalog means
// the two can never drift apart.
//
// Every instrument is sourced from a real VST/sampler library — the Decent Sampler
// ecosystem + CC0 SFZ libraries, rendered headlessly by sfizz — plus Surge XT, which
// runs live. The DISPLAY label is just the (already Title-Case) name; the bare `key`
// is sent to the Python backend and MUST match a key in
// src/backend/pipeline/instrument_registry.py.
const std::vector<InstrumentSection>& instrumentCatalog() {
    static const std::vector<InstrumentSection> catalog = [] {
        auto vst = [](const char* n) { return juce::String(n); };
        auto sec = [&](const char* heading, std::initializer_list<const char*> names) {
            InstrumentSection s; s.heading = heading;
            for (const auto* n : names) s.entries.push_back({ std::string(n), vst(n) });
            return s;
        };
        std::vector<InstrumentSection> c;
        // Voice (default — no processing); its label is "Voice (Original)", not "(VST)".
        c.push_back({ "Voice", { { "Voice", "Voice (Original)" } } });
        c.push_back(sec("Keys", {
            "Grand Piano", "Concert Grand", "Felt Piano", "Rhodes Mk I",
            "Wurlitzer 200A", "CP-80", "Pianet", "Tape Rhodes", "Detuned Keys"}));
        c.push_back(sec("Lo-Fi", {
            "Lo-Fi Piano", "Lo-Fi Keys", "Lo-Fi Rhodes", "Lo-Fi Pad"}));
        c.push_back(sec("Bass", {
            "Clean 808", "Reese Bass", "Sub Bass", "Analog Bass",
            "Distorted 808", "Moog Bass", "Sine Sub Bass"}));
        c.push_back(sec("Plucks & Leads", {
            "Soft Pluck", "Supersaw Lead", "Square Lead",
            "Saw Lead", "Mono Synth Lead", "Digital Lead", "Ambient Lead"}));
        c.push_back(sec("Pads", {
            "Warm Vintage Pad", "Big Swell Pad", "New Worlds Pad", "Layer Synth",
            "Juno Pad", "Prophet Pad", "Vapor Pad", "Analog Pad", "Air Pad", "Ambient Pad", "Wide Pad"}));
        c.push_back(sec("Bells", {
            "FM Bell", "Ice Bells", "Lunar Bells", "Glass Bell", "Digital Bell"}));
        c.push_back(sec("Synth", {
            "Surge Synth", "Megatron", "Vintage Synth", "Analog Lead", "Filtered Synth"}));
        c.push_back(sec("Soul & R&B", {
            "Suitcase Rhodes", "Wonky Piano", "DX Piano", "Soul Organ", "Mellotron Choir",
            "Vibraphone", "Glockenspiel", "Tubular Bells",
            "Lately Bass", "Soul Bass", "Soul Guitar", "Acoustic Guitar"}));
        c.push_back(sec("Strings", { "Violin", "Viola", "Cello", "String Bass"}));
        c.push_back(sec("Brass", { "French Horn", "Trumpet", "Trombone", "Tuba", "Euphonium"}));
        c.push_back(sec("Woodwinds", { "Flute", "Clarinet", "Saxophone"}));
        // Drums — authentic TR-808 kit (prefixed keys, custom labels)
        InstrumentSection drums; drums.heading = "Drums (808)";
        drums.entries = {
            { "drum:full_kit", vst("808 Full Kit") },
            { "drum:trap_kit", vst("808 Trap Kit") },
            { "drum:kick",     vst("808 Kick") },
            { "drum:snare",    vst("Trap Snare") },
            { "drum:hihat",    vst("Trap Hat") },
            { "drum:clap",     vst("Clap") },
        };
        c.push_back(drums);
        return c;
    }();
    return catalog;
}

// Scan resources/instruments/custom/ for user drop-in instruments.
// Conventions (mirrored by _custom_spec in pipeline/instruments/resolvers.py):
//  - each subfolder containing at least one .sfz = one instrument; display label
//    is the folder name, overridable via an optional instrument.json {"label": ...}
//  - each loose .sf2 file directly in custom/ = one instrument named after the
//    file stem; a folder with the same name wins the key.
InstrumentSection customInstrumentSection() {
    InstrumentSection section;
    section.heading = "Custom";
    const juce::File backend = VoiceToInstrumentProcessor::resolveBackendDir();
    if (backend == juce::File{}) return section;
    // resources/ lives at the repo root, two levels above src/backend — the same
    // derivation pipeline/instruments/catalog.py uses, so the UI menu and the Python
    // registry always scan the SAME instruments/custom folder.
    const juce::File customDir = backend.getParentDirectory().getParentDirectory()
            .getChildFile("resources").getChildFile("instruments").getChildFile("custom");
    if (!customDir.isDirectory()) return section;

    auto dirs = customDir.findChildFiles(juce::File::findDirectories, false);
    dirs.sort();
    for (const auto& dir : dirs) {
        if (dir.findChildFiles(juce::File::findFiles, false, "*.sfz").isEmpty())
            continue;  // not a valid instrument folder — ignored on both sides
        juce::String label = dir.getFileName();
        const juce::File manifest = dir.getChildFile("instrument.json");
        if (manifest.existsAsFile()) {
            const juce::var parsed = juce::JSON::parse(manifest.loadFileAsString());
            const juce::String m = parsed.getProperty("label", juce::String()).toString();
            if (m.isNotEmpty()) label = m;
        }
        section.entries.push_back({ ("custom:" + dir.getFileName()).toStdString(), label });
    }

    auto sf2s = customDir.findChildFiles(juce::File::findFiles, false, "*.sf2");
    sf2s.sort();
    for (const auto& f : sf2s) {
        const std::string key = ("custom:" + f.getFileNameWithoutExtension()).toStdString();
        bool taken = false;
        for (const auto& e : section.entries)
            if (e.key == key) { taken = true; break; }
        if (!taken) section.entries.push_back({ key, f.getFileNameWithoutExtension() });
    }
    return section;
}

void TrackControlPanel::populateInstrumentCombo() {
    instrumentCombo->clear(juce::dontSendNotification);  // re-callable (setInstrument rescan)
    instrumentNames.clear();
    int id = 1;
    for (const auto& section : instrumentCatalog()) {
        instrumentCombo->addSectionHeading(section.heading);
        for (const auto& entry : section.entries) {
            instrumentNames.push_back(entry.key);
            instrumentCombo->addItem(entry.label, id++);
        }
    }
    // User instruments appended at the bottom, only when any exist.
    const InstrumentSection custom = customInstrumentSection();
    if (!custom.entries.empty()) {
        instrumentCombo->addSectionHeading(custom.heading);
        for (const auto& entry : custom.entries) {
            instrumentNames.push_back(entry.key);
            instrumentCombo->addItem(entry.label, id++);
        }
    }
}

void TrackControlPanel::setInstrument(const std::string& instrumentName) {
    for (size_t i = 0; i < instrumentNames.size(); i++) {
        if (instrumentNames[i] == instrumentName) {
            instrumentCombo->setSelectedId(static_cast<int>(i) + 1, juce::dontSendNotification);
            return;
        }
    }
    // Key not in this combo — e.g. a custom instrument dropped in after this panel
    // was built and picked from the freshly-rescanned picker. Rebuild once and retry.
    populateInstrumentCombo();
    for (size_t i = 0; i < instrumentNames.size(); i++) {
        if (instrumentNames[i] == instrumentName) {
            instrumentCombo->setSelectedId(static_cast<int>(i) + 1, juce::dontSendNotification);
            return;
        }
    }
    // Default to Voice if not found
    instrumentCombo->setSelectedId(1, juce::dontSendNotification);
}

void TrackControlPanel::comboBoxChanged(juce::ComboBox* comboBox) {
    if (comboBox == instrumentCombo.get()) {
        int selectedId = instrumentCombo->getSelectedId();
        if (selectedId > 0 && selectedId <= static_cast<int>(instrumentNames.size())) {
            const std::string& selected = instrumentNames[selectedId - 1];
            track.instrumentName = selected;
            if (onInstrumentChangeCallback) onInstrumentChangeCallback(trackIndex, selected);
        }
    }
}

TrackControlPanel::~TrackControlPanel() {
    if (instrumentCombo) {
        instrumentCombo->setLookAndFeel(nullptr);
    }
    setLookAndFeel(nullptr);
}

void TrackControlPanel::paint(juce::Graphics& g) {
    auto bounds = getLocalBounds().toFloat();
    
    juce::Colour bgColor = isSelected ? DAWColors::trackBgSelected : DAWColors::panel;
    g.setColour(bgColor);
    g.fillRect(bounds);
    
    // Right border
    g.setColour(DAWColors::border);
    g.drawLine(bounds.getRight() - 1, bounds.getY(), bounds.getRight() - 1, bounds.getBottom(), 1.0f);
    
    // Bottom border
    g.setColour(DAWColors::border.withAlpha(0.5f));
    g.drawLine(bounds.getX(), bounds.getBottom() - 1, bounds.getRight(), bounds.getBottom() - 1, 0.5f);
    
    // Selection indicator
    if (isSelected) {
        g.setColour(currentAccentColor);
        g.fillRect(0.0f, bounds.getY(), 3.0f, bounds.getHeight());
    }
    
    // Track name
    g.setColour(isSelected ? DAWColors::text : DAWColors::textDim);
    g.setFont(juce::FontOptions().withHeight(13.0f).withStyle("bold"));
    juce::String trackName = track.name;
    if (track.clips.empty()) trackName += " (Empty)";
    const int titleWidth = converting ? 60 : 130;
    g.drawText(trackName, juce::Rectangle<int>(10, 8, titleWidth, 18), juce::Justification::left, true);
    
    // Volume percentage (right-aligned next to slider)
    g.setFont(juce::FontOptions().withHeight(9.0f));
    g.setColour(DAWColors::textDim);
    g.drawText(juce::String(static_cast<int>(track.volume * 100)) + "%",
               juce::Rectangle<int>(10, 73, 130, 12), juce::Justification::left, true);

    // Converting indicator: accent-colored pill on the title row wrapping a
    // spinner + "Converting" label. Stays visible while the instrument dropdown
    // popup is open and uses the user-chosen accent color so it pops.
    if (converting) {
        const float badgeX = 72.0f;
        const float badgeY = 8.0f;
        const float badgeW = 76.0f;
        const float badgeH = 18.0f;
        const float badgeRadius = 4.0f;

        g.setColour(currentAccentColor.withAlpha(0.28f));
        g.fillRoundedRectangle(badgeX, badgeY, badgeW, badgeH, badgeRadius);
        g.setColour(currentAccentColor);
        g.drawRoundedRectangle(badgeX, badgeY, badgeW, badgeH, badgeRadius, 1.2f);

        const float spinnerCx = 80.0f;
        const float spinnerCy = 17.0f;
        const float spinnerRadius = 4.5f;
        const float spinnerStrokeWidth = 1.5f;

        juce::Path backdrop;
        backdrop.addEllipse(spinnerCx - spinnerRadius, spinnerCy - spinnerRadius,
                            spinnerRadius * 2.0f, spinnerRadius * 2.0f);
        g.setColour(juce::Colours::white.withAlpha(0.10f));
        g.strokePath(backdrop, juce::PathStrokeType(spinnerStrokeWidth));

        juce::Path arc;
        const float twoPi = juce::MathConstants<float>::twoPi;
        arc.addCentredArc(spinnerCx, spinnerCy, spinnerRadius, spinnerRadius,
                          0.0f, spinnerAngle, spinnerAngle + twoPi * 0.7f, true);
        g.setColour(currentAccentColor);
        g.strokePath(arc, juce::PathStrokeType(spinnerStrokeWidth, juce::PathStrokeType::curved,
                                                juce::PathStrokeType::rounded));

        g.setFont(juce::FontOptions().withHeight(10.0f));
        g.setColour(DAWColors::text);
        g.drawText("Converting",
                   juce::Rectangle<int>(90, 8, 54, 18),
                   juce::Justification::centredLeft, true);
    }
}

void TrackControlPanel::setConverting(bool active, const juce::String& instrumentName) {
    if (converting == active && convertingInstrument == instrumentName) return;
    convertingInstrument = instrumentName;
    if (converting != active) {
        converting = active;
        if (active) {
            spinnerAngle = 0.0f;
            startTimerHz(30);
        } else {
            stopTimer();
        }
    }
    // Repaint the title row so the inline spinner + label and the (re-widened)
    // track title both refresh without redrawing the whole panel.
    repaint(0, 0, getWidth(), 28);
}

void TrackControlPanel::timerCallback() {
    spinnerAngle += 0.18f;
    const float twoPi = juce::MathConstants<float>::twoPi;
    if (spinnerAngle > twoPi) spinnerAngle -= twoPi;
    repaint(0, 0, getWidth(), 28);
}

void TrackControlPanel::resized() {
    muteButton->setBounds(10, 30, 28, 22);
    soloButton->setBounds(42, 30, 28, 22);
    clearTrackButton->setBounds(74, 30, 28, 22);

    // Split button
    splitButton->setBounds(106, 30, 36, 22);

    volumeSlider->setBounds(10, 55, 130, 18);

    // Instrument selector
    instrumentCombo->setBounds(10, 88, 130, 20);
}

void TrackControlPanel::buttonClicked(juce::Button* button) {
    // Call the callback to close shortcuts panel if visible
    if (onAnyButtonClickCallback) {
        onAnyButtonClickCallback();
    }
    
    if (button == muteButton.get()) {
        if (onBeforeMuteSoloEdit) onBeforeMuteSoloEdit();  // snapshot pre-toggle state for undo
        track.muted = !track.muted;
        muteButton->setActive(track.muted);
        // Mute and solo are mutually exclusive
        if (track.muted && track.solo) {
            track.solo = false;
            soloButton->setActive(false);
        }
        repaint();
        if (onMuteChangeCallback) onMuteChangeCallback(trackIndex, track.muted);
    } else if (button == soloButton.get()) {
        if (onBeforeMuteSoloEdit) onBeforeMuteSoloEdit();  // snapshot pre-toggle state for undo
        track.solo = !track.solo;
        soloButton->setActive(track.solo);
        // Solo and mute are mutually exclusive
        if (track.solo && track.muted) {
            track.muted = false;
            muteButton->setActive(false);
        }
        repaint();
        if (onMuteChangeCallback) onMuteChangeCallback(trackIndex, track.muted);
    } else if (button == clearTrackButton.get()) {
        // X button deletes the clip at the playhead position (like iMovie)
        if (onDeleteClipAtPlayheadCallback) onDeleteClipAtPlayheadCallback(trackIndex);
    } else if (button == splitButton.get()) {
        if (onSplitCallback) onSplitCallback(trackIndex);
    }
}

void TrackControlPanel::sliderValueChanged(juce::Slider* slider) {
    if (slider == volumeSlider.get()) {
        track.volume = static_cast<float>(slider->getValue());
        repaint();
        if (onVolumeChangeCallback) onVolumeChangeCallback(trackIndex, track.volume);
    }
}

void TrackControlPanel::mouseDown(const juce::MouseEvent& e) {
    if (muteButton && muteButton->getBounds().contains(e.getPosition())) return;
    if (soloButton && soloButton->getBounds().contains(e.getPosition())) return;
    if (clearTrackButton && clearTrackButton->getBounds().contains(e.getPosition())) return;
    if (splitButton && splitButton->getBounds().contains(e.getPosition())) return;
    if (volumeSlider && volumeSlider->getBounds().contains(e.getPosition())) return;
    if (instrumentCombo && instrumentCombo->getBounds().contains(e.getPosition())) return;
    if (onSelectCallback) onSelectCallback(trackIndex);
}

void TrackControlPanel::setSelected(bool selected) {
    isSelected = selected;
    repaint();
}

void TrackControlPanel::updateAccentColor(juce::Colour color) {
    currentAccentColor = color;
    // Update volume slider color
    if (volumeSlider) {
        volumeSlider->setColour(juce::Slider::trackColourId, color);
    }
    // Update mute/solo button accent colors
    if (muteButton) {
        muteButton->setAccentColor(color);
    }
    if (soloButton) {
        soloButton->setAccentColor(color);
    }
    if (auto* comboLookAndFeel = dynamic_cast<DAWPanelComboLookAndFeel*>(instrumentComboLookAndFeelPtr.get())) {
        comboLookAndFeel->setAccentColor(color);
    }
    if (instrumentCombo) {
        instrumentCombo->repaint();
    }
    repaint();
}
