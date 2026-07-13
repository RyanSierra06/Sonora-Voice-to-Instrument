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

// TrackLaneComponent implementation

// ==================== TrackLaneComponent (waveform only, scrolls horizontally) ====================
TrackLaneComponent::TrackLaneComponent(size_t index, TrackInfo& t)
    : trackIndex(index), track(t), isSelected(false) {
    setOpaque(true);
    // Allow child components (WaveformComponent) to receive mouse events directly
    // This ensures proper mouse capture for dragging operations
    setInterceptsMouseClicks(false, true);

    waveformComponent = std::make_unique<WaveformComponent>();
    waveformComponent->setColor(DAWColors::waveform);
    waveformComponent->setClips(&track.clips);
    waveformComponent->setInstrumentName(track.instrumentName);
    waveformComponent->setTrackVolume(track.volume);
    addAndMakeVisible(waveformComponent.get());
}

void TrackLaneComponent::paint(juce::Graphics& g) {
    auto bounds = getLocalBounds().toFloat();
    
    juce::Colour bgColor = isSelected ? DAWColors::trackBgSelected : DAWColors::trackBg;
    g.setColour(bgColor);
    g.fillRect(bounds);
    
    // Drag preview is now drawn in WaveformComponent::paint() for correct coordinate system
    
    // Bottom border
    g.setColour(DAWColors::border.withAlpha(0.3f));
    g.drawLine(bounds.getX(), bounds.getBottom() - 1, bounds.getRight(), bounds.getBottom() - 1, 0.5f);
}

void TrackLaneComponent::setDragPreview(const AudioClip* previewClip, int previewPosition) {
    dragPreviewClip = previewClip;
    dragPreviewPosition = previewPosition;
    // Forward to waveform component so it can draw the preview in its coordinate system
    if (waveformComponent) {
        waveformComponent->setDragPreview(previewClip, previewPosition);
    }
    repaint();
}

void TrackLaneComponent::clearDragPreview() {
    dragPreviewClip = nullptr;
    dragPreviewPosition = -1;
    // Clear from waveform component too
    if (waveformComponent) {
        waveformComponent->clearDragPreview();
    }
    repaint();
}

void TrackLaneComponent::resized() {
    auto bounds = getLocalBounds();
    bounds.reduce(4, 6);
    
    if (waveformComponent) {
        int preferredWidth = waveformComponent->getPreferredWidth();
        int minWidth = bounds.getWidth();
        int actualWidth = std::max(preferredWidth, minWidth);
        waveformComponent->setBounds(bounds.getX(), bounds.getY(), actualWidth, bounds.getHeight());
    }
}

void TrackLaneComponent::mouseDown(const juce::MouseEvent& e) {
    try {
        // Prevent circular event forwarding
        if (handlingWaveformEvent) {
            return;
        }
        
        // Forward mouse events to waveform component first (for clip dragging)
        if (waveformComponent) {
            try {
                // Safety check: ensure waveform component is valid and in component tree
                if (!waveformComponent->getParentComponent() || !waveformComponent->isShowing()) {
                    // Component not ready, just select track
                    if (onSelectCallback) {
                        onSelectCallback(trackIndex);
                    }
                    return;
                }
                
                juce::MouseEvent waveformEvent = e.getEventRelativeTo(waveformComponent.get());
                
                // Set flag to prevent circular forwarding
                handlingWaveformEvent = true;
                
                // Let waveform component handle it first (for clip dragging)
                waveformComponent->mouseDown(waveformEvent);
                
                // Reset flag
                handlingWaveformEvent = false;
                
                // Check if waveform started any interaction - if so, don't select track
                // If not, select the track
                if (!waveformComponent->isDraggingClip() && !waveformComponent->isResizingClip()) {
                    if (onSelectCallback) {
                        try {
                            onSelectCallback(trackIndex);
                        } catch (...) {
                            // If callback fails, just continue
                        }
                    }
                }
            } catch (...) {
                // Reset flag on error
                handlingWaveformEvent = false;
                
                // If waveform event handling fails, just select track
                if (onSelectCallback) {
                    try {
                        onSelectCallback(trackIndex);
                    } catch (...) {
                        // If callback fails, just continue
                    }
                }
            }
        } else {
            // No waveform component, just select track
            if (onSelectCallback) {
                try {
                    onSelectCallback(trackIndex);
                } catch (...) {
                    // If callback fails, just continue
                }
            }
        }
    } catch (...) {
        // Reset flag on any error
        handlingWaveformEvent = false;
        // If anything fails, just do nothing
    }
}

void TrackLaneComponent::mouseDrag(const juce::MouseEvent& e) {
    try {
        // Prevent circular event forwarding
        if (handlingWaveformEvent) {
            return;
        }
        
        // Forward drag events to waveform component
        if (waveformComponent) {
            try {
                // Safety check: ensure waveform component is valid and in component tree
                if (!waveformComponent->getParentComponent() || !waveformComponent->isShowing()) {
                    return;
                }
                
                juce::MouseEvent waveformEvent = e.getEventRelativeTo(waveformComponent.get());
                
                // Set flag to prevent circular forwarding
                handlingWaveformEvent = true;
                waveformComponent->mouseDrag(waveformEvent);
                handlingWaveformEvent = false;
            } catch (...) {
                // Reset flag on error
                handlingWaveformEvent = false;
                // If event forwarding fails, just ignore
            }
        }
    } catch (...) {
        // Reset flag on any error
        handlingWaveformEvent = false;
        // If anything fails, just do nothing
    }
}

void TrackLaneComponent::mouseUp(const juce::MouseEvent& e) {
    try {
        // Prevent circular event forwarding
        if (handlingWaveformEvent) {
            return;
        }
        
        // Forward mouse up events to waveform component
        if (waveformComponent) {
            try {
                // Safety check: ensure waveform component is valid and in component tree
                if (!waveformComponent->getParentComponent() || !waveformComponent->isShowing()) {
                    return;
                }
                
                juce::MouseEvent waveformEvent = e.getEventRelativeTo(waveformComponent.get());
                
                // Set flag to prevent circular forwarding
                handlingWaveformEvent = true;
                waveformComponent->mouseUp(waveformEvent);
                handlingWaveformEvent = false;
            } catch (...) {
                // Reset flag on error
                handlingWaveformEvent = false;
                // If event forwarding fails, just ignore
            }
        }
    } catch (...) {
        // Reset flag on any error
        handlingWaveformEvent = false;
        // If anything fails, just do nothing
    }
}

void TrackLaneComponent::setSelected(bool selected) {
    isSelected = selected;
    repaint();
}
