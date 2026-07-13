#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include <juce_graphics/juce_graphics.h>

// Per-track non-blocking overlay shown while a track's clips are being converted
// to a new instrument by the Voice-to-Instrument backend. Paints a semi-transparent
// dark wash, an animated spinner arc, and a "Converting to <Instrument>..." label.
// The user can keep working on other tracks while this is visible.
class TrackConversionOverlay : public juce::Component, private juce::Timer {
public:
    TrackConversionOverlay() {
        // Don't intercept clicks - track lane behind us must remain interactive.
        setInterceptsMouseClicks(false, false);
    }

    void setInstrumentName(const juce::String& name) {
        if (instrumentName == name) return;
        instrumentName = name;
        repaint();
    }

    void setAccentColor(juce::Colour color) {
        accentColor = color;
        repaint();
    }

    // Show/hide and start/stop the spinner animation in lockstep.
    void setActive(bool active) {
        if (active == isVisible()) return;
        setVisible(active);
        if (active) {
            spinnerAngle = 0.0f;
            startTimerHz(30);
        } else {
            stopTimer();
        }
    }

    void paint(juce::Graphics& g) override {
        auto bounds = getLocalBounds().toFloat().reduced(3.0f);
        if (bounds.getWidth() < 4.0f || bounds.getHeight() < 4.0f) return;

        // Semi-transparent dark fill so the waveform behind shows through faintly.
        g.setColour(juce::Colour(0xff121212).withAlpha(0.78f));
        g.fillRoundedRectangle(bounds, 6.0f);

        // Accent border to tie the overlay to the track's color.
        g.setColour(accentColor.withAlpha(0.55f));
        g.drawRoundedRectangle(bounds, 6.0f, 1.5f);

        // Spinner arc.
        const float spinnerRadius = juce::jlimit(8.0f, 18.0f, bounds.getHeight() * 0.22f);
        const float spinnerStrokeWidth = 2.5f;

        // Build label text and measure it so we can center spinner+label as a group.
        juce::String label = instrumentName.isEmpty()
            ? juce::String("Converting...")
            : juce::String("Converting to ") + instrumentName + juce::String("...");

        juce::Font labelFont(juce::FontOptions(15.0f).withStyle("Bold"));
        g.setFont(labelFont);

        // Measure the label using the same pattern as the rest of this codebase.
        juce::GlyphArrangement glyphs;
        glyphs.addLineOfText(labelFont, label, 0.0f, 0.0f);
        const float textWidth = glyphs.getBoundingBox(0, -1, false).getWidth();
        const float gap = 14.0f;
        const float groupWidth = spinnerRadius * 2.0f + gap + textWidth;

        const float groupLeft = bounds.getCentreX() - groupWidth * 0.5f;
        const float spinnerCx = groupLeft + spinnerRadius;
        const float spinnerCy = bounds.getCentreY();

        // Faint full-circle backdrop for the spinner so the moving arc reads clearly.
        juce::Path backdrop;
        backdrop.addEllipse(spinnerCx - spinnerRadius, spinnerCy - spinnerRadius,
                            spinnerRadius * 2.0f, spinnerRadius * 2.0f);
        g.setColour(juce::Colours::white.withAlpha(0.10f));
        g.strokePath(backdrop, juce::PathStrokeType(spinnerStrokeWidth));

        // Animated arc covering ~70% of the circle.
        juce::Path arc;
        const float twoPi = juce::MathConstants<float>::twoPi;
        arc.addCentredArc(spinnerCx, spinnerCy, spinnerRadius, spinnerRadius,
                          0.0f, spinnerAngle, spinnerAngle + twoPi * 0.7f, true);
        g.setColour(accentColor);
        g.strokePath(arc, juce::PathStrokeType(spinnerStrokeWidth, juce::PathStrokeType::curved,
                                                juce::PathStrokeType::rounded));

        // Label, immediately to the right of the spinner.
        g.setColour(juce::Colours::white);
        juce::Rectangle<float> textBounds(spinnerCx + spinnerRadius + gap,
                                           bounds.getY(),
                                           textWidth + 4.0f,
                                           bounds.getHeight());
        g.drawText(label, textBounds, juce::Justification::centredLeft, false);
    }

private:
    void timerCallback() override {
        spinnerAngle += 0.18f;
        const float twoPi = juce::MathConstants<float>::twoPi;
        if (spinnerAngle > twoPi) spinnerAngle -= twoPi;
        repaint();
    }

    juce::String instrumentName;
    juce::Colour accentColor { 0xff4a9eff };
    float spinnerAngle = 0.0f;
};
