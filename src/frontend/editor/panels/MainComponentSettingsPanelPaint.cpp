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

void MainComponent::SettingsPanel::updateAccentColor(juce::Colour color) {
    // The combo dropdown look caches the accent at construction; refresh it so the
    // styled dropdowns match the user's current accent, then repaint them.
    if (auto* laf = dynamic_cast<DAWSettingsComboLookAndFeel*>(comboLookAndFeel.get()))
        laf->setAccentColor(color);
    for (auto* c : { inputDeviceCombo.get(), outputDeviceCombo.get(),
                     timeSignatureCombo.get(), countInCombo.get(), keyCombo.get(), scaleCombo.get() })
        if (c) c->repaint();
    if (bpmSlider) bpmSlider->setColour(juce::Slider::thumbColourId, color);
    if (bpmValueLabel) bpmValueLabel->setColour(juce::Label::textColourId, color);
    repaint();
}

void MainComponent::SettingsPanel::paint(juce::Graphics& g) {
    // Calculate animated position (slides from right)
    float xOffset = (1.0f - animationProgress) * PANEL_WIDTH;
    auto bounds = getLocalBounds().toFloat();
    bounds.translate(xOffset, 0);

    // Draw panel background with rounded corners and subtle shadow
    g.setColour(DAWColors::panel);
    g.fillRoundedRectangle(bounds, 10.0f);

    // Subtle inner shadow effect
    g.setColour(juce::Colour(0x10000000));
    g.fillRoundedRectangle(bounds.reduced(1, 1), 9.0f);

    // Draw border with accent color hint
    g.setColour(DAWColors::border.withAlpha(0.6f));
    g.drawRoundedRectangle(bounds.reduced(0.5f, 0.5f), 10.0f, 1.0f);

    // Draw title with better spacing
    g.setColour(DAWColors::text);
    g.setFont(juce::FontOptions().withHeight(18.0f).withStyle("bold"));
    g.drawText("Settings", bounds.getX() + 20, bounds.getY() + 16,
               bounds.getWidth() - 40, 24, juce::Justification::centredLeft);

    // Draw subtle separator line
    g.setColour(DAWColors::border.withAlpha(0.4f));
    g.drawLine(bounds.getX() + 20, bounds.getY() + 46, bounds.getX() + bounds.getWidth() - 20, bounds.getY() + 46, 1.0f);

    float leftMargin = bounds.getX() + 20;
    float rightMargin = bounds.getX() + bounds.getWidth() - 20;
    float sectionWidth = rightMargin - leftMargin;
    float yPos = bounds.getY() + 58;

    // ========== ACCENT COLOR SECTION ==========
    float colorSectionHeight = 118.0f;
    juce::Rectangle<float> accentSection(leftMargin - 4, yPos - 4, sectionWidth + 8, colorSectionHeight);
    g.setColour(DAWColors::trackBg.withAlpha(0.3f));
    g.fillRoundedRectangle(accentSection, 6.0f);

    g.setColour(DAWColors::text);
    g.setFont(juce::FontOptions().withHeight(13.0f).withStyle("bold"));
    g.drawText("Accent Color", leftMargin, yPos, sectionWidth, 18, juce::Justification::centredLeft);

    g.setFont(juce::FontOptions().withHeight(10.0f));
    g.setColour(DAWColors::textDim.withAlpha(0.7f));
    g.drawText("Audio clips, volume sliders, highlighting", leftMargin, yPos + 16, sectionWidth, 12, juce::Justification::centredLeft);

    // Draw color swatches for accent color
    float swatchStartY = yPos + 34;
    float swatchSize = 32.0f;
    float swatchSpacing = 8.0f;
    int swatchesPerRow = 4;
    float swatchStartX = leftMargin;

    juce::Colour currentAccent = owner.getAccentColor();
    for (size_t i = 0; i < baseColors.size(); i++) {
        int row = static_cast<int>(i) / swatchesPerRow;
        int col = static_cast<int>(i) % swatchesPerRow;
        float x = swatchStartX + col * (swatchSize + swatchSpacing);
        float y = swatchStartY + row * (swatchSize + swatchSpacing);

        juce::Rectangle<float> swatch(x, y, swatchSize, swatchSize);
        bool isSelected = baseColors[i] == currentAccent;

        // Draw swatch
        g.setColour(baseColors[i]);
        g.fillRoundedRectangle(swatch, 4.0f);

        // Draw border - more prominent if selected
        juce::Colour borderCol = isSelected ? juce::Colours::white : DAWColors::border.withAlpha(0.4f);
        g.setColour(borderCol);
        g.drawRoundedRectangle(swatch.reduced(0.5f), 4.0f, isSelected ? 2.0f : 1.0f);

        // Draw checkmark if selected
        if (isSelected) {
            g.setColour(juce::Colours::white);
            juce::Path checkmark;
            // Center the checkmark (12px wide, 10px tall) in the 32x32 swatch
            float checkX = x + (swatchSize - 12) / 2;
            float checkY = y + swatchSize / 2;
            checkmark.addLineSegment(juce::Line<float>(checkX, checkY, checkX + 5, checkY + 5), 2.0f);
            checkmark.addLineSegment(juce::Line<float>(checkX + 5, checkY + 5, checkX + 12, checkY - 5), 2.0f);
            g.strokePath(checkmark, juce::PathStrokeType(2.2f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        }
    }

    int numColorRows = (static_cast<int>(baseColors.size()) + swatchesPerRow - 1) / swatchesPerRow;
    yPos = swatchStartY + numColorRows * (swatchSize + swatchSpacing) + 16;

    // ========== PLAYHEAD COLOR SECTION ==========
    juce::Rectangle<float> playheadSection(leftMargin - 4, yPos - 4, sectionWidth + 8, colorSectionHeight);
    g.setColour(DAWColors::trackBg.withAlpha(0.3f));
    g.fillRoundedRectangle(playheadSection, 6.0f);

    g.setColour(DAWColors::text);
    g.setFont(juce::FontOptions().withHeight(13.0f).withStyle("bold"));
    g.drawText("Playhead Color", leftMargin, yPos, sectionWidth, 18, juce::Justification::centredLeft);

    g.setFont(juce::FontOptions().withHeight(10.0f));
    g.setColour(DAWColors::textDim.withAlpha(0.7f));
    g.drawText("Timeline position indicator", leftMargin, yPos + 16, sectionWidth, 12, juce::Justification::centredLeft);

    // Draw color swatches for playhead color
    swatchStartY = yPos + 34;
    juce::Colour currentPlayhead = owner.getPlayheadColor();
    for (size_t i = 0; i < baseColors.size(); i++) {
        int row = static_cast<int>(i) / swatchesPerRow;
        int col = static_cast<int>(i) % swatchesPerRow;
        float x = swatchStartX + col * (swatchSize + swatchSpacing);
        float y = swatchStartY + row * (swatchSize + swatchSpacing);

        juce::Rectangle<float> swatch(x, y, swatchSize, swatchSize);
        bool isSelected = baseColors[i] == currentPlayhead;

        // Draw swatch
        g.setColour(baseColors[i]);
        g.fillRoundedRectangle(swatch, 4.0f);

        // Draw border
        juce::Colour borderCol = isSelected ? juce::Colours::white : DAWColors::border.withAlpha(0.4f);
        g.setColour(borderCol);
        g.drawRoundedRectangle(swatch.reduced(0.5f), 4.0f, isSelected ? 2.0f : 1.0f);

        // Draw checkmark if selected
        if (isSelected) {
            g.setColour(juce::Colours::white);
            juce::Path checkmark;
            // Center the checkmark (12px wide, 10px tall) in the 32x32 swatch
            float checkX = x + (swatchSize - 12) / 2;
            float checkY = y + swatchSize / 2;
            checkmark.addLineSegment(juce::Line<float>(checkX, checkY, checkX + 5, checkY + 5), 2.0f);
            checkmark.addLineSegment(juce::Line<float>(checkX + 5, checkY + 5, checkX + 12, checkY - 5), 2.0f);
            g.strokePath(checkmark, juce::PathStrokeType(2.2f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        }
    }

    yPos = swatchStartY + numColorRows * (swatchSize + swatchSpacing) + 16;

    // ========== AUDIO DEVICES SECTION ==========
    float deviceSectionHeight = 130.0f;
    juce::Rectangle<float> deviceSection(leftMargin - 4, yPos - 4, sectionWidth + 8, deviceSectionHeight);
    g.setColour(DAWColors::trackBg.withAlpha(0.3f));
    g.fillRoundedRectangle(deviceSection, 6.0f);

    g.setColour(DAWColors::text);
    g.setFont(juce::FontOptions().withHeight(13.0f).withStyle("bold"));
    g.drawText("Audio Devices", leftMargin, yPos, sectionWidth, 18, juce::Justification::centredLeft);

    g.setFont(juce::FontOptions().withHeight(10.0f));
    g.setColour(DAWColors::textDim.withAlpha(0.7f));
    g.drawText("Input and output configuration", leftMargin, yPos + 16, sectionWidth, 12, juce::Justification::centredLeft);

    // Labels for device combos are drawn here, combos positioned in resized()
    float deviceLabelY = yPos + 38;
    g.setColour(DAWColors::text.withAlpha(0.9f));
    g.setFont(juce::FontOptions().withHeight(11.0f));
    g.drawText("Input:", leftMargin, deviceLabelY, 50, 16, juce::Justification::centredLeft);
    g.drawText("Output:", leftMargin, deviceLabelY + 42, 50, 16, juce::Justification::centredLeft);

    // Store yPos for resized() to position combos
    deviceSectionY = yPos;

    yPos += deviceSectionHeight + 12;

    // ========== METRONOME / BPM SECTION ==========
    float bpmSectionHeight = 80.0f;
    juce::Rectangle<float> bpmSection(leftMargin - 4, yPos - 4, sectionWidth + 8, bpmSectionHeight);
    g.setColour(DAWColors::trackBg.withAlpha(0.3f));
    g.fillRoundedRectangle(bpmSection, 6.0f);

    g.setColour(DAWColors::text);
    g.setFont(juce::FontOptions().withHeight(13.0f).withStyle("bold"));
    g.drawText("Metronome Tempo", leftMargin, yPos, sectionWidth, 18, juce::Justification::centredLeft);

    g.setFont(juce::FontOptions().withHeight(10.0f));
    g.setColour(DAWColors::textDim.withAlpha(0.7f));
    g.drawText("Beats per minute (40-300)", leftMargin, yPos + 16, sectionWidth, 12, juce::Justification::centredLeft);

    // Store yPos for resized() to position slider
    bpmSectionY = yPos;
    yPos += bpmSectionHeight + 12;

    // ========== TIME SIGNATURE SECTION ==========
    float timeSigSectionHeight = 70.0f;
    juce::Rectangle<float> timeSigSection(leftMargin - 4, yPos - 4, sectionWidth + 8, timeSigSectionHeight);
    g.setColour(DAWColors::trackBg.withAlpha(0.3f));
    g.fillRoundedRectangle(timeSigSection, 6.0f);

    g.setColour(DAWColors::text);
    g.setFont(juce::FontOptions().withHeight(13.0f).withStyle("bold"));
    g.drawText("Time Signature", leftMargin, yPos, sectionWidth, 18, juce::Justification::centredLeft);

    g.setFont(juce::FontOptions().withHeight(10.0f));
    g.setColour(DAWColors::textDim.withAlpha(0.7f));
    g.drawText("Beats per bar for metronome accent", leftMargin, yPos + 16, sectionWidth, 12, juce::Justification::centredLeft);

    timeSigSectionY = yPos;
    yPos += timeSigSectionHeight + 12;

    // ========== COUNT-IN SECTION ==========
    float countInSectionHeight = 70.0f;
    juce::Rectangle<float> countInSection(leftMargin - 4, yPos - 4, sectionWidth + 8, countInSectionHeight);
    g.setColour(DAWColors::trackBg.withAlpha(0.3f));
    g.fillRoundedRectangle(countInSection, 6.0f);

    g.setColour(DAWColors::text);
    g.setFont(juce::FontOptions().withHeight(13.0f).withStyle("bold"));
    g.drawText("Count-In", leftMargin, yPos, sectionWidth, 18, juce::Justification::centredLeft);

    g.setFont(juce::FontOptions().withHeight(10.0f));
    g.setColour(DAWColors::textDim.withAlpha(0.7f));
    g.drawText("Metronome beats counted in before record/play", leftMargin, yPos + 16, sectionWidth, 12, juce::Justification::centredLeft);

    countInSectionY = yPos;
    yPos += countInSectionHeight + 12;

    // ========== PROJECT KEY SECTION ==========
    float keySectionHeight = 86.0f;
    juce::Rectangle<float> keySection(leftMargin - 4, yPos - 4, sectionWidth + 8, keySectionHeight);
    g.setColour(DAWColors::trackBg.withAlpha(0.3f));
    g.fillRoundedRectangle(keySection, 6.0f);

    g.setColour(DAWColors::text);
    g.setFont(juce::FontOptions().withHeight(13.0f).withStyle("bold"));
    g.drawText("Project Key", leftMargin, yPos, sectionWidth, 18, juce::Justification::centredLeft);

    g.setFont(juce::FontOptions().withHeight(10.0f));
    g.setColour(DAWColors::textDim.withAlpha(0.7f));
    g.drawText("Auto-tunes future recorded clips to this key", leftMargin, yPos + 16, sectionWidth, 12, juce::Justification::centredLeft);

    // Small labels above the Key / Scale combos (combos positioned in resized())
    g.setColour(DAWColors::text.withAlpha(0.9f));
    g.setFont(juce::FontOptions().withHeight(11.0f));
    g.drawText("Key", leftMargin, yPos + 34, 120, 14, juce::Justification::centredLeft);
    g.drawText("Scale", leftMargin + 130, yPos + 34, 120, 14, juce::Justification::centredLeft);

    keySectionY = yPos;

    // Draw footer note
    float footerY = bounds.getBottom() - 22.0f;
    g.setColour(DAWColors::textDim.withAlpha(0.5f));
    g.setFont(juce::FontOptions().withHeight(9.0f));
    g.drawText("Click outside to close", bounds.getX() + 20, footerY, bounds.getWidth() - 40, 14, juce::Justification::centred);
}

void MainComponent::SettingsPanel::resized() {
    // Position audio device combo boxes within the Audio Devices section
    int xOffset = static_cast<int>((1.0f - animationProgress) * PANEL_WIDTH);
    int leftMargin = 20 + xOffset;
    int comboWidth = PANEL_WIDTH - 80; // Leave room for "Input:" / "Output:" labels
    int comboX = leftMargin + 52; // After label

    // deviceSectionY is set by paint() - use a default if not yet set
    int yBase = static_cast<int>(deviceSectionY > 0 ? deviceSectionY : 410);

    if (inputDeviceCombo != nullptr) {
        inputDeviceCombo->setBounds(comboX, yBase + 36, comboWidth, 26);
    }

    if (outputDeviceCombo != nullptr) {
        outputDeviceCombo->setBounds(comboX, yBase + 78, comboWidth, 26);
    }

    // Position BPM slider
    int bpmYBase = static_cast<int>(bpmSectionY > 0 ? bpmSectionY : 550);
    int sliderWidth = PANEL_WIDTH - 100;
    if (bpmSlider != nullptr) {
        bpmSlider->setBounds(leftMargin, bpmYBase + 40, sliderWidth, 24);
    }
    if (bpmValueLabel != nullptr) {
        bpmValueLabel->setBounds(leftMargin + sliderWidth + 5, bpmYBase + 40, 50, 24);
    }

    // Position time signature combo
    int timeSigYBase = static_cast<int>(timeSigSectionY > 0 ? timeSigSectionY : 640);
    if (timeSignatureCombo != nullptr) {
        timeSignatureCombo->setBounds(leftMargin, timeSigYBase + 36, 100, 26);
    }

    // Position count-in combo
    int countInYBase = static_cast<int>(countInSectionY > 0 ? countInSectionY : 722);
    if (countInCombo != nullptr) {
        countInCombo->setBounds(leftMargin, countInYBase + 36, 120, 26);
    }

    // Position project key + scale combos (side by side)
    int keyYBase = static_cast<int>(keySectionY > 0 ? keySectionY : 722);
    if (keyCombo != nullptr) {
        keyCombo->setBounds(leftMargin, keyYBase + 50, 120, 26);
    }
    if (scaleCombo != nullptr) {
        scaleCombo->setBounds(leftMargin + 130, keyYBase + 50, 120, 26);
    }
}

void MainComponent::SettingsPanel::timerCallback() {
    bool needsRepaint = false;

    if (visible && animationProgress < 1.0f) {
        animationProgress = std::min(1.0f, animationProgress + ANIMATION_SPEED);
        needsRepaint = true;
    } else if (!visible && animationProgress > 0.0f) {
        animationProgress = std::max(0.0f, animationProgress - ANIMATION_SPEED);
        needsRepaint = true;
        if (animationProgress <= 0.0f) {
            setVisible(false);
        }
    }

    // Periodically refresh device list when panel is visible to detect new devices
    if (visible && animationProgress >= 1.0f) {
        deviceRefreshCounter++;
        if (deviceRefreshCounter >= DEVICE_REFRESH_INTERVAL) {
            deviceRefreshCounter = 0;
            // Rescan PortAudio to detect newly connected devices (only when not busy)
            if (!owner.isAudioBusy()) {
                owner.rescanAudioDevices();
            }
            refreshDeviceLists();
        }
    }

    if (needsRepaint) {
        repaint();
        resized();  // Update combo box positions during animation
    }
}

bool MainComponent::SettingsPanel::hitTest(int x, int y) {
    // Only intercept clicks within the visible animated panel bounds
    auto bounds = getLocalBounds().toFloat();
    float xOffset = (1.0f - animationProgress) * PANEL_WIDTH;
    auto animatedBounds = bounds.translated(xOffset, 0);
    
    return animatedBounds.contains(static_cast<float>(x), static_cast<float>(y));
}

void MainComponent::SettingsPanel::mouseDown(const juce::MouseEvent& e) {
    auto bounds = getLocalBounds().toFloat();
    float xOffset = (1.0f - animationProgress) * PANEL_WIDTH;
    auto animatedBounds = bounds.translated(xOffset, 0);
    auto clickPos = e.getPosition().toFloat();

    // If clicking outside the panel, close it
    if (!animatedBounds.contains(clickPos)) {
        hide();
        return;
    }

    // Convert click position to panel-relative coordinates
    clickPos = clickPos.translated(-xOffset, 0);

    // Layout constants matching paint()
    float swatchSize = 32.0f;
    float swatchSpacing = 8.0f;
    int swatchesPerRow = 4;
    int numColorRows = (static_cast<int>(baseColors.size()) + swatchesPerRow - 1) / swatchesPerRow;

    // Accent section starts at y=58, swatches at y=58+34=92
    float accentStartY = 58.0f + 34.0f;

    int accentIndex = getColorSwatchAtPosition(clickPos, accentStartY, true);
    if (accentIndex >= 0 && accentIndex < static_cast<int>(baseColors.size())) {
        owner.setAccentColor(baseColors[accentIndex]);
        repaint();
        return;
    }

    // Playhead section starts after accent swatches + spacing
    float playheadStartY = accentStartY + numColorRows * (swatchSize + swatchSpacing) + 16.0f + 34.0f;
    int playheadIndex = getColorSwatchAtPosition(clickPos, playheadStartY, false);
    if (playheadIndex >= 0 && playheadIndex < static_cast<int>(baseColors.size())) {
        owner.setPlayheadColor(baseColors[playheadIndex]);
        repaint();
        return;
    }
}
