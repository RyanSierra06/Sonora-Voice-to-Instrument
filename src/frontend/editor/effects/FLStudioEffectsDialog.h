#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include <juce_core/juce_core.h>
#include "fx/EffectSystem.h"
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
#include "fx/effects/PhaserEffect.h"
#include "fx/effects/LoFiEffect.h"
#include "fx/effects/TapeEffect.h"
#include "fx/effects/TelephoneEffect.h"
#include "fx/effects/FlangerEffect.h"
#include "fx/effects/TremoloEffect.h"
#include "fx/effects/AutoPanEffect.h"
#include <functional>
#include <memory>
#include <vector>

// Color scheme for FL Studio-style UI
namespace EffectColors {
    const juce::Colour slotBg = juce::Colour(0xff1e1e1e);
    const juce::Colour slotHeader = juce::Colour(0xff1a1a1a);
    const juce::Colour slotBorder = juce::Colour(0xff353535);
    const juce::Colour knobTrack = juce::Colour(0xff3a3a3a);
    const juce::Colour bypassDim = juce::Colour(0xff888888);
    const juce::Colour text = juce::Colour(0xffe8e8e8);
    const juce::Colour textSecondary = juce::Colour(0xff888888);
    const juce::Colour textBoxBg = juce::Colour(0xff2d2d2d);
}

// BPM-style value editor for sliders — click to edit with blinking cursor
class EffectValueBox : public juce::Component, public juce::Timer, public juce::Slider::Listener {
public:
    EffectValueBox(juce::Slider& s, const juce::String& suffix, juce::Colour accent,
                   int decimals = 2, bool negative = false)
        : slider(s), suffix(suffix), accentColor(accent), numDecimals(decimals), allowNegative(negative) {
        slider.addListener(this);
        setWantsKeyboardFocus(true);
    }

    ~EffectValueBox() override {
        slider.removeListener(this);
    }

    // Fired once at the START of a user-typed commit (before the value is applied),
    // so a host can snapshot the pre-edit state for undo. Only invoked when the typed
    // value actually differs from the current one.
    std::function<void()> onBeforeUserEdit;

    void sliderValueChanged(juce::Slider*) override {
        if (!isEditing) repaint();
    }

    void paint(juce::Graphics& g) override {
        auto bounds = getLocalBounds().toFloat().reduced(0.5f);

        // Background
        g.setColour(EffectColors::textBoxBg);
        g.fillRoundedRectangle(bounds, 4.0f);

        // Border — highlight when editing
        g.setColour(isEditing ? accentColor : accentColor.withAlpha(0.5f));
        g.drawRoundedRectangle(bounds, 4.0f, 1.0f);

        g.setFont(juce::FontOptions().withHeight(13.0f).withStyle("bold"));

        if (isEditing) {
            g.setColour(accentColor);
            juce::String displayText = editText;
            juce::GlyphArrangement glyphs;
            glyphs.addLineOfText(g.getCurrentFont(), displayText, 0.0f, 0.0f);
            float textWidth = glyphs.getBoundingBox(0, -1, false).getWidth();
            float textX = bounds.getCentreX() - textWidth / 2.0f;
            float textY = bounds.getCentreY() - g.getCurrentFont().getHeight() / 2.0f;

            g.drawText(displayText, bounds, juce::Justification::centred, true);

            if (cursorVisible) {
                float cursorX = textX + textWidth + 1.0f;
                float cursorTop = textY + 2.0f;
                float cursorBottom = textY + g.getCurrentFont().getHeight() - 2.0f;
                g.setColour(accentColor);
                g.drawLine(cursorX, cursorTop, cursorX, cursorBottom, 1.5f);
            }
        } else {
            g.setColour(accentColor);
            juce::String valueText;
            if (numDecimals == 0)
                valueText = juce::String(static_cast<int>(slider.getValue()));
            else
                valueText = juce::String(slider.getValue(), numDecimals);
            if (suffix.isNotEmpty())
                valueText += " " + suffix;
            g.drawText(valueText, bounds, juce::Justification::centred, true);
        }
    }

    void mouseDown(const juce::MouseEvent&) override {
        startEditing();
    }

    bool keyPressed(const juce::KeyPress& key) override {
        if (!isEditing) return false;

        if (key == juce::KeyPress::returnKey) {
            commitEdit();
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

        juce::juce_wchar c = key.getTextCharacter();

        // Accept digits
        if (c >= '0' && c <= '9' && editText.length() < 7) {
            editText += juce::String::charToString(c);
            cursorVisible = true;
            repaint();
            return true;
        }

        // Accept decimal point (once)
        if (c == '.' && numDecimals > 0 && !editText.contains(".") && editText.length() < 7) {
            editText += ".";
            cursorVisible = true;
            repaint();
            return true;
        }

        // Accept minus sign (once, at start)
        if (c == '-' && allowNegative && editText.isEmpty()) {
            editText += "-";
            cursorVisible = true;
            repaint();
            return true;
        }

        return true; // Consume all keys while editing
    }

    void focusLost(FocusChangeType) override {
        if (isEditing) commitEdit();
    }

    void timerCallback() override {
        cursorVisible = !cursorVisible;
        repaint();
    }

private:
    juce::Slider& slider;
    juce::String suffix;
    juce::Colour accentColor;
    int numDecimals;
    bool allowNegative;

    bool isEditing = false;
    juce::String editText;
    bool cursorVisible = true;

    void startEditing() {
        isEditing = true;
        if (numDecimals == 0)
            editText = juce::String(static_cast<int>(slider.getValue()));
        else
            editText = juce::String(slider.getValue(), numDecimals);
        cursorVisible = true;
        grabKeyboardFocus();
        startTimer(530);
        repaint();
    }

    void stopEditing() {
        isEditing = false;
        stopTimer();
        repaint();
    }

    void commitEdit() {
        double newVal = editText.getDoubleValue();
        newVal = juce::jlimit(slider.getMinimum(), slider.getMaximum(), newVal);

        // Snapshot the pre-edit state for undo BEFORE applying the typed value, and
        // only when it's a real change (a no-op focus-loss commit shouldn't push undo).
        if (onBeforeUserEdit && newVal != slider.getValue()) onBeforeUserEdit();
        slider.setValue(newVal, juce::sendNotificationSync);
        stopEditing();
    }
};

// Horizontal slider with label and BPM-style value box
class EffectSlider : public juce::Component {
public:
    EffectSlider(const juce::String& paramName, float minVal, float maxVal,
                 float defaultVal, const juce::String& suffix, juce::Colour accentColor,
                 int decimals = 2, bool allowNeg = false)
        : label(paramName), valueSuffix(suffix) {

        slider.setSliderStyle(juce::Slider::LinearHorizontal);
        slider.setTextBoxStyle(juce::Slider::NoTextBox, true, 0, 0);
        slider.setRange(minVal, maxVal, 0.01);

        // dontSendNotification: setValue defaults to sendNotificationAsync, which would
        // fire onValueChange on the next message loop (after rebuildSections wires the
        // callback) and kick a spurious preview render every time the panel (re)opens —
        // the source of the re-open waveform flicker. The value is still applied; only
        // the callback is suppressed (matches every other setValue on these sliders).
        slider.setValue(defaultVal, juce::dontSendNotification);
        slider.setScrollWheelEnabled(false);

        slider.setColour(juce::Slider::thumbColourId, accentColor);
        slider.setColour(juce::Slider::trackColourId, accentColor);
        slider.setColour(juce::Slider::backgroundColourId, EffectColors::knobTrack);

        addAndMakeVisible(slider);

        valueBox = std::make_unique<EffectValueBox>(slider, suffix, accentColor, decimals, allowNeg);
        addAndMakeVisible(valueBox.get());

        nameLabel.setText(label, juce::dontSendNotification);
        nameLabel.setJustificationType(juce::Justification::centredLeft);
        nameLabel.setColour(juce::Label::textColourId, EffectColors::textSecondary);
        nameLabel.setFont(juce::Font(juce::FontOptions(13.0f)));
        addAndMakeVisible(nameLabel);
    }

    void resized() override {
        auto area = getLocalBounds();
        nameLabel.setBounds(area.removeFromLeft(75));
        valueBox->setBounds(area.removeFromRight(58));
        area.removeFromRight(4); // gap between slider and value box
        slider.setBounds(area);
    }

    juce::Slider slider;

    // True for "character" sub-sliders that should auto-engage their effect when moved
    // (bring its amount/wet/mix up so the change is heard). Set false on the amount/gate
    // sub-slider itself so dragging it (e.g. to 0) never fights the user. Unused by the
    // collapsed general slider.
    bool autoEngages = true;

    // Forward a pre-edit hook to the value box (typed commits) for undo snapshots.
    void setOnBeforeValueBoxEdit(std::function<void()> fn) {
        if (valueBox) valueBox->onBeforeUserEdit = std::move(fn);
    }

private:
    juce::Label nameLabel;
    juce::String label;
    juce::String valueSuffix;
    std::unique_ptr<EffectValueBox> valueBox;
};

