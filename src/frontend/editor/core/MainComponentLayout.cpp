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



void MainComponent::paint(juce::Graphics& g) {
    // Professional dark background
    g.fillAll(DAWColors::background);
    
    // Transport bar - subtle top→bottom gradient for an elevated, professional feel
    auto transportBar = juce::Rectangle<int>(0, 0, getWidth(), TRANSPORT_HEIGHT);
    juce::ColourGradient headerGradient(DAWColors::panel.brighter(0.04f), 0.0f, 0.0f,
                                        DAWColors::panel.darker(0.18f), 0.0f, (float)TRANSPORT_HEIGHT,
                                        false);
    g.setGradientFill(headerGradient);
    g.fillRect(transportBar);

    // Thin highlight line at the very top — catches the eye and adds depth
    g.setColour(juce::Colours::white.withAlpha(0.04f));
    g.drawHorizontalLine(0, 0.0f, (float)getWidth());

    // Bottom border
    g.setColour(DAWColors::border);
    g.drawLine(0, TRANSPORT_HEIGHT - 1, getWidth(), TRANSPORT_HEIGHT - 1, 1.0f);

    // Bandlab-style pill capsules: each capsule wraps a related cluster of
    // controls. The capsule paints the fill + border; member buttons paint
    // only their glyph/text. Thin internal dividers separate buttons inside.
    if (bpmControl && recordButton && playButton && clearButton && clearTrackButton
        && undoButton && redoButton && addTrackButton && removeTrackButton
        && importButton && exportButton && saveButton && loadButton && metronomeButton)
    {
        const int innerPad = 7; // capsule extends this far past member bounds

        enum class CapsuleStyle { BPM, Transport, Utility, Track, Destructive, FileOp };

        auto paintCapsule = [&](juce::Component* first, juce::Component* last, CapsuleStyle style) {
            const int left  = first->getX();
            const int right = last->getRight();
            const int top   = first->getY();
            const int h     = first->getHeight();

            auto r = juce::Rectangle<float>(
                (float)(left  - innerPad),
                (float)(top   - 2),
                (float)(right - left + 2 * innerPad),
                (float)(h     + 4));

            const float radius = r.getHeight() * 0.5f;

            juce::Colour fill;
            juce::Colour border;
            float borderThickness = 1.0f;

            // Unified outline across all capsules so no single pill reads as
            // "highlighted" relative to the others. Fill varies subtly by style
            // for tint, but border alpha and stroke weight are identical.
            switch (style) {
                case CapsuleStyle::Transport:
                    fill   = DAWColors::button.brighter(0.06f);
                    break;
                case CapsuleStyle::Destructive:
                    fill   = customAccentColor.withAlpha(0.07f)
                                .overlaidWith(DAWColors::button.brighter(0.03f));
                    break;
                case CapsuleStyle::FileOp:
                case CapsuleStyle::BPM:
                case CapsuleStyle::Utility:
                case CapsuleStyle::Track:
                default:
                    fill   = DAWColors::button.brighter(0.04f);
                    break;
            }
            border = customAccentColor.withAlpha(0.35f);
            borderThickness = 1.0f;

            // Faint dropped shadow / floor line under the pill for depth
            g.setColour(juce::Colours::black.withAlpha(0.18f));
            g.drawRoundedRectangle(r.translated(0.0f, 1.0f), radius, 1.0f);

            g.setColour(fill);
            g.fillRoundedRectangle(r, radius);
            g.setColour(border);
            g.drawRoundedRectangle(r, radius, borderThickness);
        };

        auto paintDivider = [&](juce::Component* leftBtn, juce::Component* rightBtn) {
            const float x = (float)(leftBtn->getRight() + rightBtn->getX()) * 0.5f;
            const int top = leftBtn->getY();
            const int h   = leftBtn->getHeight();
            // Soft light line — visible against the pill fill but not loud.
            g.setColour(DAWColors::text.withAlpha(0.18f));
            g.drawLine(x, (float)(top + 6), x, (float)(top + h - 6), 1.0f);
        };

        // Capsule 1: Metronome | BPM
        paintCapsule(metronomeButton.get(), bpmControl.get(), CapsuleStyle::BPM);
        paintDivider(metronomeButton.get(), bpmControl.get());

        // Capsule 2: REC | PLAY
        paintCapsule(recordButton.get(), playButton.get(), CapsuleStyle::Transport);
        paintDivider(recordButton.get(), playButton.get());

        // Capsule 3: UNDO | REDO
        paintCapsule(undoButton.get(), redoButton.get(), CapsuleStyle::Utility);
        paintDivider(undoButton.get(), redoButton.get());

        // Capsule 4: + | -
        paintCapsule(addTrackButton.get(), removeTrackButton.get(), CapsuleStyle::Track);
        paintDivider(addTrackButton.get(), removeTrackButton.get());

        // Capsule 5: CLEAR ALL | CLEAR  (destructive)
        paintCapsule(clearButton.get(), clearTrackButton.get(), CapsuleStyle::Destructive);
        paintDivider(clearButton.get(), clearTrackButton.get());

        // Capsule 6: FX | IMPORT | EXPORT | SAVE | LOAD
        paintCapsule(fxClipsButton.get(), loadButton.get(), CapsuleStyle::FileOp);
        paintDivider(fxClipsButton.get(), importButton.get());
        paintDivider(importButton.get(), exportButton.get());
        paintDivider(exportButton.get(), saveButton.get());
        paintDivider(saveButton.get(),   loadButton.get());
    }

    // Timeline ruler - must match waveform PIXELS_PER_SAMPLE exactly
    // WaveformComponent uses: PIXELS_PER_SAMPLE = 120.0f / 44100.0f
    // So 1 second = 44100 samples * (120.0f / 44100.0f) = 120 pixels
    const float SAMPLE_RATE = 44100.0f;
    const float PIXELS_PER_SAMPLE = 120.0f / SAMPLE_RATE;
    const float pixelsPerSecond = SAMPLE_RATE * PIXELS_PER_SAMPLE; // = 120.0f
    
    // Waveform area starts after track controls + 4px margin (from reduce(4,6) in TrackLaneComponent)
    const int waveformAreaX = TRACK_CONTROLS_WIDTH + 4;
    const int scrollX = trackViewport.getViewPositionX();
    
    // Timeline background (scrolling portion)
    auto timelineArea = juce::Rectangle<int>(TRACK_CONTROLS_WIDTH, TRANSPORT_HEIGHT, getWidth() - TRACK_CONTROLS_WIDTH, TIMELINE_HEIGHT);
    g.setColour(DAWColors::trackBg);
    g.fillRect(timelineArea);
    
    // Fixed track controls header (left panel) - matches the track controls below
    g.setColour(DAWColors::panel);
    g.fillRect(0, TRANSPORT_HEIGHT, TRACK_CONTROLS_WIDTH, TIMELINE_HEIGHT);
    
    // "Bars" label in the fixed header (ruler now shows musical bars/beats, not seconds)
    g.setColour(DAWColors::textDim);
    g.setFont(juce::FontOptions().withHeight(11.0f));
    g.drawText("BARS", 10, TRANSPORT_HEIGHT + 6, TRACK_CONTROLS_WIDTH - 20, TIMELINE_HEIGHT - 12, juce::Justification::centredLeft, false);
    
    // Borders
    g.setColour(DAWColors::border);
    g.drawLine((float)TRACK_CONTROLS_WIDTH, (float)TRANSPORT_HEIGHT, (float)TRACK_CONTROLS_WIDTH, (float)(TRANSPORT_HEIGHT + TIMELINE_HEIGHT), 1.0f);
    g.drawLine(0.0f, (float)(TRANSPORT_HEIGHT + TIMELINE_HEIGHT) - 1, (float)getWidth(), (float)(TRANSPORT_HEIGHT + TIMELINE_HEIGHT) - 1, 1.0f);

    // Set up font for bar-number labels
    g.setFont(juce::FontOptions().withHeight(10.0f));

    // Musical bars/beats grid that follows the project tempo.
    //   one beat  = 60 / bpm seconds  ->  pixelsPerBeat = pixelsPerSecond * 60 / bpm
    //   downbeat  = first beat of a bar (every `beatsPerBar` beats), labeled with the bar number
    //   upbeat    = the other beats in the bar (lighter, shorter tick)
    // Beat 0 == sample 0, so the grid lines up with clip starts and the in-lane grid below.
    const float pixelsPerBeat = pixelsPerSecond * 60.0f / juce::jmax(1.0f, bpm);
    const int beatsPerBar = juce::jmax(1, timeSignatureNumerator);

    // Which beats are visible (start one beat early so off-screen-left ticks still fill gaps)
    const float scrollBeats = scrollX / pixelsPerBeat;
    const int firstBeat = std::max(0, (int)std::floor(scrollBeats) - 1);
    const int lastBeat = (int)std::ceil((scrollX + getWidth()) / pixelsPerBeat) + 1;

    // Clip to timeline area (excluding the fixed left panel)
    g.saveState();
    g.reduceClipRegion(TRACK_CONTROLS_WIDTH, TRANSPORT_HEIGHT, getWidth() - TRACK_CONTROLS_WIDTH, TIMELINE_HEIGHT);

    // Draw bar/beat markers
    for (int beat = firstBeat; beat <= lastBeat; ++beat) {
        // Calculate screen X position for this beat
        float screenX = waveformAreaX + (beat * pixelsPerBeat) - scrollX;
        if (screenX < TRACK_CONTROLS_WIDTH - 30 || screenX > getWidth() + 10)
            continue;

        if ((beat % beatsPerBar) == 0) {
            // Downbeat: strong full-height line + bar number label (1-based)
            g.setColour(DAWColors::text);
            g.drawLine(screenX, (float)TRANSPORT_HEIGHT + 6, screenX, (float)(TRANSPORT_HEIGHT + TIMELINE_HEIGHT) - 4, 1.0f);

            const int barNumber = beat / beatsPerBar + 1;
            g.drawText(juce::String(barNumber), (int)screenX + 2, TRANSPORT_HEIGHT + 2, 35, TIMELINE_HEIGHT - 4, juce::Justification::centredLeft, false);
        } else {
            // Upbeat: lighter, shorter tick
            g.setColour(DAWColors::textDim.withAlpha(0.4f));
            g.drawLine(screenX, (float)(TRANSPORT_HEIGHT + TIMELINE_HEIGHT / 2), screenX, (float)(TRANSPORT_HEIGHT + TIMELINE_HEIGHT) - 4, 1.0f);
        }
    }

    g.restoreState();
    
    // Playhead is now drawn by PlayheadOverlay
}

void MainComponent::resized() {
    auto bounds = getLocalBounds();
    
    // Transport bar
    auto transportBar = bounds.removeFromTop(TRANSPORT_HEIGHT);

    float buttonY = 30.0f;
    float buttonHeight = 40.0f;
    float titleX = 20.0f;

    // Title always shows "[logo] SONORA" (shared layout with the home screen).
    titleLabel->setText("SONORA", juce::dontSendNotification);
    const int titleW = layoutTitleWithLogo(*titleIcon, *titleLabel,
                                            static_cast<int>(titleX),
                                            static_cast<int>(buttonY) + 5, 30);

    // Layout: buttons sit flush against each other inside their capsule
    // (intraCapsule = 0), with extraInnerPad of free space at the capsule's
    // rounded ends. capsuleGap is the space between adjacent capsules.
    float buttonX        = juce::jmax(150.0f, titleX + static_cast<float>(titleW) + 10.0f);
    float capsuleGap     = 16.0f;
    float intraCapsule   = 0.0f;
    float extraInnerPad  = 8.0f; // padding inside a capsule (left of first / right of last button)

    auto place = [&](juce::Component& c, float w) {
        c.setBounds(static_cast<int>(buttonX),
                    static_cast<int>(buttonY),
                    static_cast<int>(w),
                    static_cast<int>(buttonHeight));
        buttonX += w + intraCapsule;
    };

    auto startCapsule = [&]() { buttonX += extraInnerPad; };
    auto endCapsule   = [&]() { buttonX += extraInnerPad - intraCapsule + capsuleGap; };

    // Capsule 1: Metronome | BPM
    startCapsule();
    place(*metronomeButton, 36);
    place(*bpmControl, 70);
    endCapsule();

    // Capsule 2: REC | PLAY  (icon-only, square-ish)
    startCapsule();
    place(*recordButton, 56);
    place(*playButton,   56);
    endCapsule();

    const float utilityBtnW = 56.0f; // shared width for UNDO|REDO and +|- capsules

    // Capsule 3: UNDO | REDO
    startCapsule();
    place(*undoButton, utilityBtnW);
    place(*redoButton, utilityBtnW);
    endCapsule();

    // Capsule 4: + | -  (matches UNDO|REDO via utilityBtnW)
    startCapsule();
    place(*addTrackButton,    utilityBtnW);
    place(*removeTrackButton, utilityBtnW);
    endCapsule();

    // Capsule 5: CLEAR ALL | CLEAR
    startCapsule();
    place(*clearButton,      78);
    place(*clearTrackButton, 60);
    endCapsule();

    // Capsule 6: FX | IMPORT | EXPORT | SAVE | LOAD
    startCapsule();
    place(*fxClipsButton, 44);
    place(*importButton, 64);
    place(*exportButton, 64);
    place(*saveButton,   60);
    place(*loadButton,   60);
    // last capsule — no trailing gap needed, but keep math symmetric:
    buttonX += extraInnerPad - intraCapsule;

    // Icon buttons - anchored to right edge of transport bar (stationary positioning)
    int iconButtonSize = ICON_BUTTON_SIZE;
    int iconButtonY = ICON_BUTTON_Y;
    int iconSpacing = ICON_BUTTON_SPACING;
    int rightMargin = ICON_RIGHT_MARGIN;

    // Calculate positions from right edge
    int settingsX = getWidth() - iconButtonSize - rightMargin;
    int shortcutsX = settingsX - iconButtonSize - iconSpacing;
    int homeX = shortcutsX - iconButtonSize - iconSpacing;

    // Left boundary where toolbar buttons end (buttonX already sits past loadButton + capsule padding)
    int leftBoundary = static_cast<int>(buttonX) + 30;

    // Determine leftmost icon position
    int leftmostIconX = (viewManager != nullptr && homeButton) ? homeX : shortcutsX;

    // Prevent overlap - clamp to safe position if needed
    if (leftmostIconX < leftBoundary) {
        leftmostIconX = leftBoundary;
        if (viewManager != nullptr && homeButton) {
            homeX = leftmostIconX;
            shortcutsX = homeX + iconButtonSize + iconSpacing;
            settingsX = shortcutsX + iconButtonSize + iconSpacing;
        } else {
            shortcutsX = leftmostIconX;
            settingsX = shortcutsX + iconButtonSize + iconSpacing;
        }
    }

    // Apply bounds - buttons stay stationary at their calculated positions
    settingsButton->setBounds(settingsX, iconButtonY, iconButtonSize, iconButtonSize);
    shortcutsButton->setBounds(shortcutsX, iconButtonY, iconButtonSize, iconButtonSize);

    if (viewManager != nullptr && homeButton) {
        homeButton->setBounds(homeX, iconButtonY, iconButtonSize, iconButtonSize);
    }

    // Status label - hide if space is tight between toolbar and icon buttons
    int statusLabelX = static_cast<int>(buttonX) + 20;
    int rightIconsStart = leftmostIconX;

    if (statusLabelX + 300 < rightIconsStart - 20) {
        statusLabel->setVisible(true);
        statusLabel->setBounds(statusLabelX, buttonY + 15, 300, 20);
    } else {
        statusLabel->setVisible(false);
    }
    
    // Shortcuts panel - positioned at top right, will slide out from right edge
    shortcutsPanel->setBounds(getWidth() - ShortcutsPanel::PANEL_WIDTH, TRANSPORT_HEIGHT, 
                              ShortcutsPanel::PANEL_WIDTH, ShortcutsPanel::PANEL_HEIGHT);
    
    // Settings panel - positioned at top right, will slide out from right edge
    settingsPanel->setBounds(getWidth() - SettingsPanel::PANEL_WIDTH, TRANSPORT_HEIGHT,
                             SettingsPanel::PANEL_WIDTH, SettingsPanel::PANEL_HEIGHT);

    // Effects panel - positioned dynamically at right-click location (don't override bounds here)

    // Timeline spacer
    bounds.removeFromTop(TIMELINE_HEIGHT);

    // Controls viewport (fixed left panel)
    controlsViewport.setBounds(0, TRANSPORT_HEIGHT + TIMELINE_HEIGHT, TRACK_CONTROLS_WIDTH, bounds.getHeight());

    // Keep the open instrument picker pinned to its fixed region if the window is resized
    // while it's showing (same geometry as showForTrack).
    if (instrumentPicker && instrumentPicker->isVisible())
        instrumentPicker->applyWindowBounds();
    if (fxBrowser && fxBrowser->isVisible())
        fxBrowser->applyWindowBounds();

    // Waveform viewport (right side, scrollable)
    trackViewport.setBounds(TRACK_CONTROLS_WIDTH, TRANSPORT_HEIGHT + TIMELINE_HEIGHT, 
                           bounds.getWidth() - TRACK_CONTROLS_WIDTH, bounds.getHeight());
    
    // Playhead overlay covers the track area (timeline + tracks)
    if (playheadOverlay) {
        playheadOverlay->setBounds(TRACK_CONTROLS_WIDTH, TRANSPORT_HEIGHT,
                                   getWidth() - TRACK_CONTROLS_WIDTH, getHeight() - TRANSPORT_HEIGHT);
        playheadOverlay->toFront(false);
    }

    // Fade-dot overlay spans the FULL window (over the controls column too) and sits ABOVE the
    // playhead overlay, so a fade dot on a clip jammed against the controls is never clipped.
    if (fadeDotOverlay) {
        fadeDotOverlay->setBounds(getLocalBounds());
        fadeDotOverlay->toFront(false);
    }

    // Envelope-dot overlay: same full-window, above-the-playhead placement so the volume-envelope
    // edge dots are never clipped by the lane and always sit in front of the clip edge/dim.
    if (envelopeDotOverlay) {
        envelopeDotOverlay->setBounds(getLocalBounds());
        envelopeDotOverlay->toFront(false);
    }

    updateTrackLanes();
}
