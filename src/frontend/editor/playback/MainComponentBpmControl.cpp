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

// BpmControl implementation
MainComponent::BpmControl::BpmControl() : accentColor(DAWColors::accent) {
    setMouseCursor(juce::MouseCursor::PointingHandCursor);
    setWantsKeyboardFocus(true);
}

MainComponent::BpmControl::~BpmControl() {
    stopTimer();
}

void MainComponent::BpmControl::paint(juce::Graphics& g) {
    auto bounds = getLocalBounds().toFloat().reduced(0.5f, 0.5f);

    if (inCapsule) {
        // Capsule paints the fill + border behind us; we only render hover/edit
        // state as a soft inset highlight so this slot still feels interactive.
        if (isHovered || isEditing) {
            const float r = bounds.getHeight() * 0.5f;
            g.setColour(accentColor.withAlpha(isEditing ? 0.16f : 0.10f));
            g.fillRoundedRectangle(bounds.reduced(2.0f, 2.0f), r);
        }
    } else {
        // Standalone (non-capsule) rendering — keep the previous look.
        juce::Colour bgColor = isHovered
            ? accentColor.withAlpha(0.10f).overlaidWith(DAWColors::buttonHover)
            : DAWColors::button;
        g.setColour(bgColor);
        g.fillRoundedRectangle(bounds, 5.0f);

        if (isEditing)
            g.setColour(accentColor);
        else
            g.setColour(accentColor.withAlpha(isHovered ? 0.75f : 0.5f));
        g.drawRoundedRectangle(bounds, 5.0f, 1.0f);
    }

    // Split into caption ("BPM") and value rows
    const float captionRatio = 0.42f;
    auto captionBounds = bounds.removeFromTop(bounds.getHeight() * captionRatio);
    auto valueBounds   = bounds;

    // Hairline divider between caption and value
    g.setColour(accentColor.withAlpha(isEditing ? 0.45f : 0.22f));
    g.drawHorizontalLine(static_cast<int>(captionBounds.getBottom()),
                         captionBounds.getX() + 6.0f,
                         captionBounds.getRight() - 6.0f);

    // "BPM" caption
    g.setColour(DAWColors::textDim);
    g.setFont(juce::FontOptions().withHeight(9.0f).withStyle("bold"));
    g.drawText("BPM", captionBounds.translated(0.0f, 1.0f),
               juce::Justification::centred, false);

    // Value
    g.setFont(juce::FontOptions().withHeight(16.0f).withStyle("bold"));

    if (isEditing) {
        g.setColour(accentColor);

        juce::String displayText = editText;
        juce::GlyphArrangement glyphs;
        glyphs.addLineOfText(g.getCurrentFont(), displayText, 0.0f, 0.0f);
        float textWidth = glyphs.getBoundingBox(0, -1, false).getWidth();
        float textX = valueBounds.getCentreX() - textWidth / 2.0f;
        float textY = valueBounds.getCentreY() - g.getCurrentFont().getHeight() / 2.0f;

        g.drawText(displayText, valueBounds, juce::Justification::centred, true);

        if (cursorVisible) {
            float cursorX = textX + textWidth + 1.0f;
            float cursorTop = textY + 2.0f;
            float cursorBottom = textY + g.getCurrentFont().getHeight() - 2.0f;
            g.setColour(accentColor);
            g.drawLine(cursorX, cursorTop, cursorX, cursorBottom, 1.5f);
        }
    } else {
        g.setColour(accentColor);
        g.drawText(juce::String(static_cast<int>(bpm)),
                   valueBounds, juce::Justification::centred, true);
    }
}

void MainComponent::BpmControl::resized() {
    // No child components to position anymore
}

void MainComponent::BpmControl::mouseEnter(const juce::MouseEvent& e) {
    isHovered = true;
    repaint();
}

void MainComponent::BpmControl::mouseExit(const juce::MouseEvent& e) {
    isHovered = false;
    repaint();
}

void MainComponent::BpmControl::mouseDown(const juce::MouseEvent& e) {
    startEditing();
}

void MainComponent::BpmControl::mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) {
    if (isEditing) return;

    float delta = wheel.deltaY > 0 ? 1.0f : -1.0f;
    if (e.mods.isShiftDown()) {
        delta *= 0.1f;
    }

    float newBpm = std::clamp(bpm + delta, 40.0f, 300.0f);
    if (newBpm != bpm) {
        bpm = newBpm;
        repaint();
        if (onBpmChange) {
            onBpmChange(bpm);
        }
    }
}

void MainComponent::BpmControl::incrementBpm() {
    float newBpm = std::clamp(bpm + 1.0f, 40.0f, 300.0f);
    if (newBpm != bpm) {
        bpm = newBpm;
        repaint();
        if (onBpmChange) {
            onBpmChange(bpm);
        }
    }
}

void MainComponent::BpmControl::decrementBpm() {
    float newBpm = std::clamp(bpm - 1.0f, 40.0f, 300.0f);
    if (newBpm != bpm) {
        bpm = newBpm;
        repaint();
        if (onBpmChange) {
            onBpmChange(bpm);
        }
    }
}

void MainComponent::BpmControl::startEditing() {
    isEditing = true;
    editText = juce::String(static_cast<int>(bpm));
    cursorVisible = true;
    grabKeyboardFocus();
    startTimer(530); // Cursor blink rate
    repaint();
}

void MainComponent::BpmControl::stopEditing() {
    isEditing = false;
    stopTimer();
    repaint();
}

void MainComponent::BpmControl::commitTextEdit() {
    int newBpmInt = editText.getIntValue();
    float newBpm = std::clamp(static_cast<float>(newBpmInt), 40.0f, 300.0f);

    if (newBpm != bpm) {
        bpm = newBpm;
        if (onBpmChange) {
            onBpmChange(bpm);
        }
    }
    stopEditing();
}

bool MainComponent::BpmControl::keyPressed(const juce::KeyPress& key) {
    if (!isEditing) return false;

    if (key == juce::KeyPress::returnKey) {
        commitTextEdit();
        return true;
    }

    if (key == juce::KeyPress::escapeKey) {
        stopEditing();
        return true;
    }

    if (key == juce::KeyPress::backspaceKey) {
        if (editText.isNotEmpty()) {
            editText = editText.dropLastCharacters(1);
            cursorVisible = true;
            repaint();
        }
        return true;
    }

    // Accept digits only, max 3 characters
    juce::juce_wchar c = key.getTextCharacter();
    if (c >= '0' && c <= '9' && editText.length() < 3) {
        editText += juce::String::charToString(c);
        cursorVisible = true;
        repaint();
        return true;
    }

    return true; // Consume all keys while editing
}

void MainComponent::BpmControl::focusLost(FocusChangeType cause) {
    if (isEditing) {
        commitTextEdit();
    }
}

void MainComponent::BpmControl::timerCallback() {
    cursorVisible = !cursorVisible;
    repaint();
}

void MainComponent::BpmControl::setBpm(float newBpm) {
    bpm = std::clamp(newBpm, 40.0f, 300.0f);
    if (!isEditing) {
        repaint();
    }
}
