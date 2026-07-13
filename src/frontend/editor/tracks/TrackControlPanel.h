#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "editor/tracks/TrackInfo.h"
#include "editor/widgets/IconButton.h"
#include "editor/widgets/EditorWidgets.h"

// Track control panel (fixed on left side) - contains name, buttons, slider
class TrackControlPanel : public juce::Component, public juce::Button::Listener,
                          public juce::Slider::Listener, public juce::ComboBox::Listener,
                          private juce::Timer {
public:
    TrackControlPanel(size_t trackIndex, TrackInfo& track,
                     std::function<void(size_t)> onSelect,
                     std::function<void(size_t)> onDeleteClipAtPlayhead,
                     std::function<void(size_t, float)> onVolumeChange,
                     std::function<void(size_t, bool)> onMuteChange,
                     std::function<void(size_t)> onSplitAction,
                     std::function<void(size_t, const std::string&)> onInstrumentChange = nullptr,
                     std::function<void()> onAnyButtonClick = nullptr);
    ~TrackControlPanel() override;
    void paint(juce::Graphics& g) override;
    void resized() override;
    void buttonClicked(juce::Button* button) override;
    void sliderValueChanged(juce::Slider* slider) override;
    void comboBoxChanged(juce::ComboBox* comboBox) override;
    void mouseDown(const juce::MouseEvent& e) override;
    void setSelected(bool selected);
    void updateAccentColor(juce::Colour color);

    // Fired when the instrument selector is clicked — MainComponent opens the non-modal
    // InstrumentPickerPanel for this track. Set after construction.
    std::function<void(size_t)> onInstrumentPopupRequested;
    void setInstrument(const std::string& instrumentName);
    void setConverting(bool active, const juce::String& instrumentName);

    // Fired right BEFORE a mute/solo toggle flips the flag, so MainComponent can snapshot
    // the pre-toggle state for undo. Settable after construction (no ctor change).
    std::function<void()> onBeforeMuteSoloEdit;
private:
    void timerCallback() override;
    bool converting = false;
    juce::String convertingInstrument;
    float spinnerAngle = 0.0f;

    size_t trackIndex;
    TrackInfo& track;
    std::function<void(size_t)> onSelectCallback;
    std::function<void(size_t)> onDeleteClipAtPlayheadCallback;
    std::function<void(size_t, float)> onVolumeChangeCallback;
    std::function<void(size_t, bool)> onMuteChangeCallback;
    std::function<void(size_t)> onSplitCallback;
    std::function<void(size_t, const std::string&)> onInstrumentChangeCallback;
    std::function<void()> onAnyButtonClickCallback;
    bool isSelected;

    std::unique_ptr<IconButton> muteButton;
    std::unique_ptr<IconButton> soloButton;
    std::unique_ptr<IconButton> clearTrackButton;
    std::unique_ptr<IconButton> splitButton;
    std::unique_ptr<juce::Slider> volumeSlider;
    std::unique_ptr<InstrumentComboBox> instrumentCombo;
    std::unique_ptr<juce::LookAndFeel> lookAndFeelPtr;
    std::unique_ptr<juce::LookAndFeel> instrumentComboLookAndFeelPtr;

    // Map ComboBox item IDs to instrument names
    std::vector<std::string> instrumentNames;
    void populateInstrumentCombo();

    juce::Colour currentAccentColor;
};
