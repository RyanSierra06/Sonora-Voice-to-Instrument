#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "editor/tracks/TrackInfo.h"
#include "editor/clips/WaveformComponent.h"

// Waveform lane (scrolls horizontally) - contains only the waveform
class TrackLaneComponent : public juce::Component {
public:
    TrackLaneComponent(size_t trackIndex, TrackInfo& track);
    ~TrackLaneComponent() override = default;
    void paint(juce::Graphics& g) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseDrag(const juce::MouseEvent& e) override;
    void mouseUp(const juce::MouseEvent& e) override;
    void setSelected(bool selected);
    WaveformComponent* getWaveformComponent() { return waveformComponent.get(); }
    void setDragPreview(const AudioClip* previewClip, int previewPosition); // Show drag preview
    void clearDragPreview(); // Clear drag preview
    
    // Callback for when track is clicked
    std::function<void(size_t)> onSelectCallback;
    
private:
    size_t trackIndex;
    TrackInfo& track;
    bool isSelected;
    std::unique_ptr<WaveformComponent> waveformComponent;
    const AudioClip* dragPreviewClip = nullptr;
    int dragPreviewPosition = -1;
    bool handlingWaveformEvent = false; // Flag to prevent circular event forwarding
};
