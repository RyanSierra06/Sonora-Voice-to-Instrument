#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "editor/internal/EditorColors.h"

// Professional DAW button look and feel (matches HomeScreenLookAndFeel)
//
// Buttons can be tagged via getProperties().set("kind", <string>) to receive
// per-group styling. Recognised kinds:
//   "transport_rec"  REC button (red-dot glyph + text)
//   "transport_play" PLAY button (play-triangle glyph + text)
//   "destructive"    CLEAR ALL / CLEAR (subtle red edge)
//   "utility"        UNDO / REDO / SAVE / LOAD (quiet, accent only on hover)
//   "icon_square"    +/- track buttons (larger centered glyph)
//   "file_op"        IMPORT / EXPORT (subtle accent edge)
// Untagged buttons get the legacy accent-bordered look so other usages stay intact.
class DAWButtonLookAndFeel : public juce::LookAndFeel_V4 {
public:
    void setAccentColor(juce::Colour color) {
        accentColor = color;
    }

    void drawButtonBackground(juce::Graphics& g, juce::Button& button,
                             const juce::Colour& backgroundColour,
                             bool shouldDrawButtonAsHighlighted,
                             bool shouldDrawButtonAsDown) override {
        auto bounds = button.getLocalBounds().toFloat().reduced(0.5f, 0.5f);

        const juce::String kind = button.getProperties().getWithDefault("kind", "").toString();
        const bool inCapsule = (bool)button.getProperties().getWithDefault("inCapsule", false);
        const bool hasCustomColor = (backgroundColour != DAWColors::button);

        // Capsule members: the capsule painted behind us provides the fill +
        // border. We render only the interactive hover/pressed inset highlight,
        // *except* when REC has been swapped to STOP-state (custom red fill) —
        // in that case we paint the red ourselves, clipped to a stadium shape
        // so it nests cleanly inside the surrounding capsule.
        if (inCapsule) {
            if (hasCustomColor) {
                juce::Colour baseColour = backgroundColour;
                if (shouldDrawButtonAsDown)        baseColour = backgroundColour.darker(0.15f);
                else if (shouldDrawButtonAsHighlighted) baseColour = backgroundColour.brighter(0.1f);

                const float r = bounds.getHeight() * 0.5f;
                g.setColour(baseColour);
                g.fillRoundedRectangle(bounds.reduced(2.0f, 2.0f), r);
                return;
            }

            if (shouldDrawButtonAsDown || shouldDrawButtonAsHighlighted) {
                const float r = bounds.getHeight() * 0.5f;
                juce::Colour overlay = accentColor.withAlpha(shouldDrawButtonAsDown ? 0.20f : 0.12f);
                g.setColour(overlay);
                g.fillRoundedRectangle(bounds.reduced(2.0f, 2.0f), r);
            }
            return;
        }

        // STOP-state record button keeps the existing custom-color behavior
        if (hasCustomColor) {
            juce::Colour baseColour = backgroundColour;
            if (shouldDrawButtonAsDown)        baseColour = backgroundColour.darker(0.15f);
            else if (shouldDrawButtonAsHighlighted) baseColour = backgroundColour.brighter(0.1f);

            g.setColour(baseColour);
            g.fillRoundedRectangle(bounds, kind.startsWith("transport") ? 6.0f : 4.0f);
            g.setColour(DAWColors::buttonBorder);
            g.drawRoundedRectangle(bounds, kind.startsWith("transport") ? 6.0f : 4.0f, 1.0f);
            return;
        }

        // Per-kind styling for normal-state buttons
        const float radius = (kind.startsWith("transport")) ? 6.0f : 4.0f;

        juce::Colour fillBase = DAWColors::button;
        juce::Colour borderBase;
        float borderThickness = 1.0f;

        if (kind == "destructive") {
            borderBase = juce::Colour(0xffef4444).withAlpha(0.45f); // DAWColors::error red
        } else if (kind == "utility") {
            borderBase = DAWColors::buttonBorder;
        } else if (kind == "icon_square") {
            borderBase = DAWColors::buttonBorder;
        } else if (kind == "file_op") {
            borderBase = accentColor.withAlpha(0.4f);
        } else if (kind.startsWith("transport")) {
            // Transport sits slightly elevated
            fillBase = DAWColors::buttonHover; // a touch lighter than the rest
            borderBase = accentColor.withAlpha(0.6f);
            borderThickness = 1.2f;
        } else {
            // Legacy default for any untagged button
            borderBase = accentColor.withAlpha(0.5f);
        }

        juce::Colour fill = fillBase;
        juce::Colour border = borderBase;

        if (shouldDrawButtonAsDown) {
            fill = DAWColors::buttonActive;
            if (kind == "destructive")
                border = juce::Colour(0xffef4444).withAlpha(0.75f);
            else if (kind == "file_op" || kind.startsWith("transport"))
                border = accentColor.withAlpha(0.85f);
            else
                border = accentColor.withAlpha(0.65f);
        } else if (shouldDrawButtonAsHighlighted) {
            if (kind == "destructive") {
                fill = juce::Colour(0xffef4444).withAlpha(0.10f).overlaidWith(DAWColors::buttonHover);
                border = juce::Colour(0xffef4444).withAlpha(0.65f);
            } else if (kind == "utility" || kind == "icon_square") {
                fill = accentColor.withAlpha(0.08f).overlaidWith(DAWColors::buttonHover);
                border = accentColor.withAlpha(0.55f);
            } else if (kind == "file_op") {
                fill = accentColor.withAlpha(0.10f).overlaidWith(DAWColors::buttonHover);
                border = accentColor.withAlpha(0.7f);
            } else if (kind.startsWith("transport")) {
                fill = accentColor.withAlpha(0.14f).overlaidWith(DAWColors::buttonHover);
                border = accentColor.withAlpha(0.85f);
            } else {
                fill = accentColor.withAlpha(0.1f).overlaidWith(DAWColors::buttonHover);
                border = accentColor.withAlpha(0.75f);
            }
        }

        g.setColour(fill);
        g.fillRoundedRectangle(bounds, radius);
        g.setColour(border);
        g.drawRoundedRectangle(bounds, radius, borderThickness);
    }

    void drawButtonText(juce::Graphics& g, juce::TextButton& button,
                       bool, bool) override {
        const juce::String kind = button.getProperties().getWithDefault("kind", "").toString();
        const bool inCapsule = (bool)button.getProperties().getWithDefault("inCapsule", false);
        const juce::String label = button.getButtonText();
        auto bounds = button.getLocalBounds();

        const bool isTransportRec  = (kind == "transport_rec");
        const bool isTransportPlay = (kind == "transport_play");
        const bool isStopState     = (button.findColour(juce::TextButton::buttonColourId) != DAWColors::button);

        // ---- Capsule-member rendering (Bandlab-style) ----
        if (inCapsule) {
            // STOP state on REC: filled red bg already painted; draw centered white square.
            if (isTransportRec && isStopState) {
                const float side = juce::jmin(bounds.getWidth(), bounds.getHeight()) * 0.30f;
                auto sq = juce::Rectangle<float>(side, side).withCentre(bounds.toFloat().getCentre());
                g.setColour(juce::Colours::white);
                g.fillRoundedRectangle(sq, 1.5f);
                return;
            }

            if (isTransportRec) {
                // Centered filled circle in the user's accent color with a soft halo.
                const float r = juce::jmin(bounds.getWidth(), bounds.getHeight()) * 0.22f;
                auto dot = juce::Rectangle<float>(r * 2.0f, r * 2.0f)
                              .withCentre(bounds.toFloat().getCentre());
                g.setColour(accentColor.withAlpha(0.30f));
                g.fillEllipse(dot.expanded(2.5f));
                g.setColour(accentColor);
                g.fillEllipse(dot);
                return;
            }

            if (isTransportPlay) {
                auto centre = bounds.toFloat().getCentre();
                const float side = juce::jmin(bounds.getWidth(), bounds.getHeight());

                // Playing state (button color swapped to customAccentColor) → pause bars.
                if (isStopState) {
                    const float barW = side * 0.12f;
                    const float barH = side * 0.40f;
                    const float gap  = side * 0.08f;
                    g.setColour(juce::Colours::white);
                    g.fillRoundedRectangle(juce::Rectangle<float>(
                        centre.x - gap - barW, centre.y - barH * 0.5f, barW, barH),
                        barW * 0.4f);
                    g.fillRoundedRectangle(juce::Rectangle<float>(
                        centre.x + gap, centre.y - barH * 0.5f, barW, barH),
                        barW * 0.4f);
                    return;
                }

                // Idle state → play triangle (aligned strictly to button centre so
                // play, rec, undo/redo, and +/- all sit on the same X axis).
                const float h = side * 0.46f;
                const float w = h * 0.92f;
                auto triCentre = centre;
                juce::Path tri;
                tri.startNewSubPath(triCentre.x - w * 0.5f, triCentre.y - h * 0.5f);
                tri.lineTo(triCentre.x + w * 0.5f,         triCentre.y);
                tri.lineTo(triCentre.x - w * 0.5f,         triCentre.y + h * 0.5f);
                tri.closeSubPath();
                g.setColour(juce::Colours::white.withAlpha(0.92f));
                g.fillPath(tri);
                return;
            }

            // Icon-square (+/-): larger centered glyph, nudged up to align vertically
            // with the rec/play and undo/redo glyph baselines.
            if (kind == "icon_square") {
                g.setColour(button.findColour(juce::TextButton::textColourOffId));
                g.setFont(juce::FontOptions().withHeight(26.0f).withStyle("bold"));
                g.drawText(label, bounds.translated(0, -1), juce::Justification::centred, true);
                return;
            }

            // Horizontal hook arrows (undo / redo). Two parallel horizontal
            // arms joined by a semicircular bend on the closed side; a single
            // arrowhead at the open end of the TOP arm pointing horizontally
            // outward. Undo: bend on right, arrow on left. Redo: mirror.
            const juce::String glyph = button.getProperties().getWithDefault("glyph", "").toString();
            if (glyph == "undo" || glyph == "redo") {
                auto fbounds = bounds.toFloat();
                const float side = juce::jmin(fbounds.getWidth(), fbounds.getHeight());
                auto centre = fbounds.getCentre().translated(0.0f, 2.0f); // nudge down to align baselines
                const bool isUndo = (glyph == "undo");

                const float armLen  = side * 0.42f;
                const float armGap  = side * 0.24f;
                const float bendR   = armGap * 0.5f;
                const float strokeT = 1.9f;

                const float topY = centre.y - armGap * 0.5f;
                const float botY = centre.y + armGap * 0.5f;

                float openTipX;
                float bendCx;
                float arcEnd;
                if (isUndo) {
                    openTipX = centre.x - armLen * 0.5f;            // arrowhead on left
                    bendCx   = centre.x + armLen * 0.5f - bendR;    // bend on right
                    arcEnd   = juce::MathConstants<float>::pi;      // CW 12 → 6 o'clock
                } else {
                    openTipX = centre.x + armLen * 0.5f;            // arrowhead on right
                    bendCx   = centre.x - armLen * 0.5f + bendR;    // bend on left
                    arcEnd   = -juce::MathConstants<float>::pi;     // CCW 12 → 6 o'clock
                }

                juce::Path hook;
                hook.startNewSubPath(openTipX, topY);
                hook.lineTo(bendCx, topY);
                hook.addCentredArc(bendCx, centre.y, bendR, bendR, 0.0f,
                                   0.0f, arcEnd, false);
                hook.lineTo(openTipX, botY);

                g.setColour(button.findColour(juce::TextButton::textColourOffId));
                g.strokePath(hook, juce::PathStrokeType(strokeT,
                                                        juce::PathStrokeType::curved,
                                                        juce::PathStrokeType::rounded));

                // Arrowhead at the open end of the TOP arm pointing horizontally outward.
                const float ah = side * 0.22f;
                juce::Path head;
                if (isUndo) {
                    const float tipX = openTipX - ah * 0.55f;
                    head.startNewSubPath(tipX, topY);
                    head.lineTo(openTipX + ah * 0.20f, topY - ah * 0.55f);
                    head.lineTo(openTipX + ah * 0.20f, topY + ah * 0.55f);
                } else {
                    const float tipX = openTipX + ah * 0.55f;
                    head.startNewSubPath(tipX, topY);
                    head.lineTo(openTipX - ah * 0.20f, topY - ah * 0.55f);
                    head.lineTo(openTipX - ah * 0.20f, topY + ah * 0.55f);
                }
                head.closeSubPath();
                g.fillPath(head);
                return;
            }

            // Text-bearing capsule members (CLEAR ALL/CLEAR/SAVE/LOAD/IMPORT/EXPORT)
            g.setColour(button.findColour(juce::TextButton::textColourOffId));
            g.setFont(juce::FontOptions().withHeight(12.0f).withStyle("bold"));
            g.drawText(label, bounds, juce::Justification::centred, true);
            return;
        }

        // ---- Non-capsule rendering (legacy) ----
        if (kind == "icon_square") {
            g.setColour(button.findColour(juce::TextButton::textColourOffId));
            g.setFont(juce::FontOptions().withHeight(17.0f).withStyle("bold"));
            g.drawText(label, bounds, juce::Justification::centred, true);
            return;
        }

        if ((isTransportRec || isTransportPlay) && !isStopState) {
            const float glyphSize = 10.0f;
            const float padding   = 12.0f;
            auto glyphBounds = juce::Rectangle<float>(padding,
                                                      (bounds.getHeight() - glyphSize) * 0.5f,
                                                      glyphSize, glyphSize);
            if (isTransportRec) {
                g.setColour(juce::Colour(0xffef4444));
                g.fillEllipse(glyphBounds);
                g.setColour(juce::Colour(0xffef4444).withAlpha(0.4f));
                g.fillEllipse(glyphBounds.expanded(1.5f));
            } else {
                juce::Path tri;
                tri.startNewSubPath(glyphBounds.getX(),     glyphBounds.getY());
                tri.lineTo(glyphBounds.getRight(),          glyphBounds.getCentreY());
                tri.lineTo(glyphBounds.getX(),              glyphBounds.getBottom());
                tri.closeSubPath();
                g.setColour(accentColor);
                g.fillPath(tri);
            }

            g.setColour(button.findColour(juce::TextButton::textColourOffId));
            g.setFont(juce::FontOptions().withHeight(13.0f).withStyle("bold"));
            auto textBounds = bounds.withTrimmedLeft(static_cast<int>(padding + glyphSize + 6.0f))
                                    .withTrimmedRight(8);
            g.drawText(label, textBounds, juce::Justification::centredLeft, true);
            return;
        }

        g.setColour(button.findColour(juce::TextButton::textColourOffId));
        g.setFont(juce::FontOptions().withHeight(13.0f).withStyle("bold"));
        g.drawText(label, bounds, juce::Justification::centred, true);
    }

private:
    juce::Colour accentColor = juce::Colour(0xff4a9eff); // Default accent color
};
