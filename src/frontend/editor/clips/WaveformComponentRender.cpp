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

void WaveformComponent::drawClip(juce::Graphics& g, const AudioClip& clip, int clipIndex, float opacity) {
    if (clip.data.empty()) return;

    // While a group drag is in progress, hide the stationary originals of the selected
    // clips — the PlayheadOverlay draws them as a moving ghost so the group lifts off.
    if (clipIndex >= 0 && groupDragActiveFlag && *groupDragActiveFlag
        && selectedClipIds && selectedClipIds->count(clip.clipId) > 0) {
        return;
    }

    float centerY = getHeight() / 2.0f;
    // Keep the waveform inside the clip box: it's drawn at y=[2, H-2] with a ~2px
    // border, so a full-amplitude (clamped) peak must not exceed H/2 - 4 from the
    // centre or the red lines poke above/below the rounded rectangle.
    float halfHeight = juce::jmax(1.0f, getHeight() / 2.0f - 4.0f);
    float amplitudeBoost = 2.5f; // Boost quieter audio for visibility
    
    // Calculate clip bounds in pixels
    float clipStartX = clip.startPosition * PIXELS_PER_SAMPLE;
    float clipEndX = (clip.startPosition + clip.getRenderLength()) * PIXELS_PER_SAMPLE;
    float clipWidth = clipEndX - clipStartX;
    
    // Skip if clip is not visible
    auto visibleArea = g.getClipBounds().toFloat();
    // The playhead overlay repaints the clips behind it in a narrow (~16px) strip during
    // playback (repaintPlayheadStrip). Pad the slice horizontally so the waveform sub-path's
    // closing walls (the peak->centre verticals at the slice edges) land outside the real
    // dirty rect and get culled by JUCE, instead of streaking a trail of vertical lines across
    // the waveform as the playhead sweeps. Vertical pad stays 0 (lane separation unaffected);
    // pixel work is still clipped to the strip by g's clip region, so the perf win is kept.
    visibleArea = visibleArea.expanded(8.0f, 0.0f);
    if (clipEndX < visibleArea.getX() || clipStartX > visibleArea.getRight()) return;
    
    // Highlight when drag has actually armed or when the clip is currently moving.
    bool isPendingDrag = false;
    bool isCurrentlyDragging = (clipIndex == draggingClipIndex && draggingClipIndex >= 0);
    
    // For drag preview (clipIndex = -2), always highlight if there's an active drag preview
    // Check dragPreviewClip instead of draggingClipIndex since draggingClipIndex is only set on source track
    if (clipIndex == -2 && dragPreviewClip != nullptr) {
        isPendingDrag = true; // Highlight drag preview (follows clip across tracks)
    }
    // For actual clips, check if this is the one being dragged or waiting for drag threshold
    else if (clipIndex >= 0) {
        // Only highlight a pending drag after the drag threshold has been crossed.
        if (clipIndex == pendingDragClipIndex && pendingDragClipIndex >= 0) {
            if (dragReady) {
                isPendingDrag = true;
            }
        }
        
        // Also highlight if currently being dragged
        if (isCurrentlyDragging) {
            isPendingDrag = true;
        }
    }
    
    // Draw clip background - highlight if pending drag, resizing, or selected
    // No hover highlighting - clips should be invisible to quick clicks
    juce::Colour clipBg;
    bool isResizingClip = (clipIndex == resizingClipIndex && resizingClipIndex >= 0);
    bool isMultiSelected = (clipIndex >= 0 && selectedClipIds != nullptr
                            && selectedClipIds->count(clip.clipId) > 0);
    bool isSelectedClip = (clipIndex >= 0 && clipIndex == selectedClipIndex) || isMultiSelected;
    if (isPendingDrag || isResizingClip) {
        // Show subtle highlight when the clip is actively moving/resizing
        clipBg = DAWColors::trackBg.brighter(0.2f);
    } else if (isSelectedClip) {
        // Show selection highlight
        clipBg = DAWColors::trackBg.brighter(0.25f);
    } else {
        clipBg = DAWColors::trackBg.brighter(0.15f);
    }
    g.setColour(clipBg.withAlpha(opacity));
    g.fillRoundedRectangle(clipStartX, 2.0f, clipWidth, getHeight() - 4.0f, 4.0f);
    
    // Draw the waveform from displayWaveform() scaled horizontally to the clip's render
    // width. The source may be base-length (dry / un-stretched) or render-length (the
    // wet, which now renders on the post-stretch buffer): sp = sourceLen/totalSamples
    // maps a render column i -> the right source index in BOTH cases (== playbackSpeed
    // for a base-length source, == 1.0 for a render-length source). Indices i/posX are
    // render samples; getRenderLength() is computed directly (no time-stretch run here).
    const int totalSamples = clip.getRenderLength();
    if (totalSamples <= 0) return;

    // Build waveform path
    juce::Path waveformPath;
    std::vector<std::pair<float, float>> points; // (posX, normalized peak)

    // Live FX preview + the recording/cross-track-preview clips reshape every frame, so they
    // scan the visible span directly (bounded to one clip, identical to the old behavior). Every
    // other clip reads its cached, pre-decimated peaks and just slices the visible columns — no
    // per-frame audio re-scan or envelope search, so painting many clips stays cheap and flat.
    const bool bypassCache = (clipIndex < 0) || clip.fxPreviewValid();
    if (bypassCache) {
        const std::vector<float>& wf = clip.displayWaveform();  // wet shape when effects are on
        const int baseLen = static_cast<int>(wf.size());
        const float sp = (totalSamples > 0) ? static_cast<float>(baseLen) / static_cast<float>(totalSamples) : 1.0f;
        // The volume envelope is stored in base-`data` samples, so it's always indexed by the
        // render->base map (independent of whether wf is base- or render-length above).
        const float envSp = clip.isSpeedNormal() ? 1.0f : clip.playbackSpeed;
        const int startSample = std::max(0, static_cast<int>((visibleArea.getX() - clipStartX) / PIXELS_PER_SAMPLE) - 2);
        const int endSample = std::min(totalSamples - 1, static_cast<int>((visibleArea.getRight() - clipStartX) / PIXELS_PER_SAMPLE) + 2);
        if (startSample >= endSample) return;
        const int visibleSamples = endSample - startSample;
        const int maxPoints = std::max(400, static_cast<int>(clipWidth) * 2);
        const int step = std::max(1, visibleSamples / maxPoints);
        points.reserve(visibleSamples / step + 2);
        // Scale visual amplitude by both the per-clip and per-track volume so the
        // waveform reflects what the user will actually hear. Clamped to lane.
        const float volScale = clip.clipVolume * trackVolume;
        for (int i = startSample; i <= endSample; i += step) {
            float peak = 0.0f;
            int rangeEnd = std::min(i + step, endSample + 1);
            // Map the render column range [i, rangeEnd) to base samples [i*sp, rangeEnd*sp).
            int baseStart = std::min(static_cast<int>(std::lround(i * sp)), baseLen);
            int baseEnd   = std::min(static_cast<int>(std::lround(rangeEnd * sp)), baseLen);
            if (baseEnd <= baseStart) baseEnd = std::min(baseStart + 1, baseLen);
            for (int j = baseStart; j < baseEnd; j++) {
                peak = std::max(peak, std::abs(wf[(size_t)j]));
            }
            // Apply amplitude boost, the volume envelope (so the clip's waveform stays shaped by
            // crescendos/decrescendos even when the editor is closed — compounds with the wet
            // shape from effects via displayWaveform(), and scales with tempo via the render->base
            // `envSp` mapping), and clamp to the lane. Returns 1.0 for clips with no envelope.
            int envBaseIdx = static_cast<int>(std::lround(i * envSp));
            float envGain = clip.getEnvelopeGainAtPosition(envBaseIdx);
            float fadeGain = clip.getFadeGainAtPosition(envBaseIdx);  // taper the live (uncached) preview too
            peak = std::min(1.0f, peak * amplitudeBoost * volScale * envGain * fadeGain);
            float posX = clipStartX + static_cast<float>(i) * PIXELS_PER_SAMPLE;
            points.push_back({posX, peak});
        }
    } else {
        // Cached path: read the pre-decimated peaks and slice the visible columns. Boost,
        // volume and envelope are already baked in, so this is just an index walk.
        // Columns sit on the ABSOLUTE half-pixel grid buildClipPeaks anchored to the audio
        // (not the window), so each is drawn at its TRUE position — never spread uniformly
        // over the clip width, whose per-clip rounding would shift every column by a sub-
        // pixel amount and shimmer the contour when a cut re-windows the same audio.
        const std::vector<float>& peaks = ensureClipPeaks(clip);
        const int numCols = static_cast<int>(peaks.size());
        if (numCols <= 0) return;
        const double rpc = 0.5 / static_cast<double>(PIXELS_PER_SAMPLE);   // render samples per column
        const double absStart = static_cast<double>(clip.dataSrcOffset) * static_cast<double>(clip.renderScale());
        const float phasePx = static_cast<float>(
            (std::floor(absStart / rpc) * rpc - absStart) * PIXELS_PER_SAMPLE);  // (-0.5px, 0]
        const float colWidthPx = 0.5f;                                     // == rpc * PIXELS_PER_SAMPLE
        int firstCol = std::max(0, static_cast<int>((visibleArea.getX()  - clipStartX - phasePx) / colWidthPx) - 1);
        int lastCol  = std::min(numCols - 1, static_cast<int>((visibleArea.getRight() - clipStartX - phasePx) / colWidthPx) + 1);
        if (firstCol > lastCol) return;
        points.reserve(static_cast<size_t>(lastCol - firstCol + 1));
        for (int c = firstCol; c <= lastCol; c++)
            points.push_back({ clipStartX + phasePx + (static_cast<float>(c) + 0.5f) * colWidthPx, peaks[(size_t)c] });
    }

    if (points.empty()) return;
    
    // Draw mirrored waveform
    waveformPath.startNewSubPath(points[0].first, centerY);
    for (const auto& pt : points) {
        waveformPath.lineTo(pt.first, centerY - pt.second * halfHeight);
    }
    for (auto it = points.rbegin(); it != points.rend(); ++it) {
        waveformPath.lineTo(it->first, centerY + it->second * halfHeight);
    }
    waveformPath.closeSubPath();
    
    // Fill waveform - use accent color instead of clip.color
    // Slightly brighter if pending drag or resizing
    juce::Colour waveColor;
    bool isResizingWaveform = (clipIndex == resizingClipIndex && resizingClipIndex >= 0);
    if (isPendingDrag || isResizingWaveform) {
        waveColor = currentAccentColor.brighter(0.15f); // Subtle brightness when waiting for drag or resizing
    } else {
        waveColor = currentAccentColor;
    }
    g.setColour(waveColor.withAlpha(opacity));
    g.fillPath(waveformPath);
    
    // Outline
    g.setColour(waveColor.darker(0.3f).withAlpha(opacity));
    g.strokePath(waveformPath, juce::PathStrokeType(1.0f));

    // Per-clip "Converting" spinner (top-left). Pure read of clip state - never
    // mutates it, never enqueues work. Mirrors the TrackControlPanel pill so the
    // user can see exactly which clip is being processed.
    const bool clipConverting =
        clip.instrumentProcessingState == AudioClip::InstrumentProcessingState::Queued ||
        clip.instrumentProcessingState == AudioClip::InstrumentProcessingState::Processing;
    if (clipConverting && clipWidth > 20.0f) {
        const float spinnerCx = clipStartX + 12.0f;
        const float spinnerCy = 12.0f;
        const float spinnerRadius = 4.5f;
        const float spinnerStrokeWidth = 1.5f;

        juce::Path spinnerBackdrop;
        spinnerBackdrop.addEllipse(spinnerCx - spinnerRadius, spinnerCy - spinnerRadius,
                                   spinnerRadius * 2.0f, spinnerRadius * 2.0f);
        g.setColour(juce::Colours::white.withAlpha(0.10f * opacity));
        g.strokePath(spinnerBackdrop, juce::PathStrokeType(spinnerStrokeWidth));

        // Angle from wall-clock so every clip rotates in phase regardless of
        // when this particular clip last repainted.
        const float twoPi = juce::MathConstants<float>::twoPi;
        const float spinnerAngle = static_cast<float>(
            std::fmod(juce::Time::getMillisecondCounterHiRes() * 0.0027,
                      static_cast<double>(twoPi)));

        juce::Path spinnerArc;
        spinnerArc.addCentredArc(spinnerCx, spinnerCy, spinnerRadius, spinnerRadius,
                                 0.0f, spinnerAngle, spinnerAngle + twoPi * 0.7f, true);
        g.setColour(currentAccentColor.withAlpha(opacity));
        g.strokePath(spinnerArc, juce::PathStrokeType(spinnerStrokeWidth,
                                                       juce::PathStrokeType::curved,
                                                       juce::PathStrokeType::rounded));
    }

    // Draw the volume envelope (crescendo/decrescendo) ONLY while this clip is being
    // edited. On the main DAW the envelope is hidden (still stored + applied to playback).
    if (clipIndex >= 0 && clipIndex == envelopeEditClipIndex) {
        drawVolumeEnvelope(g, clip, clipIndex, clipStartX, clipWidth, opacity);
    }

    // Draw the inline per-note (piano-roll) editor ONLY while this clip is being
    // note-edited. The detected notes are otherwise invisible.
    if (clipIndex >= 0 && clipIndex == noteEditClipIndex) {
        drawNoteEdits(g, clip, clipIndex, clipStartX, clipWidth, opacity);
    }

    // Draw clip border - use accent color instead of clip.color
    // Slightly thicker if pending drag, resizing, or selected
    float borderWidth;
    juce::Colour borderColor;
    bool isResizing = (clipIndex == resizingClipIndex && resizingClipIndex >= 0);

    if (isPendingDrag || isResizing) {
        borderWidth = 2.0f; // Slightly thicker border when waiting for drag or resizing
        borderColor = currentAccentColor.withAlpha(0.7f); // Subtle accent color
    } else if (isSelectedClip) {
        borderWidth = 2.0f; // Thicker border for selected clip
        borderColor = currentAccentColor.withAlpha(0.8f); // Brighter accent color for selection
    } else {
        borderWidth = 1.5f;
        borderColor = currentAccentColor.darker(0.5f);
    }
    g.setColour(borderColor.withAlpha(opacity * 0.9f));
    g.drawRoundedRectangle(clipStartX, 2.0f, clipWidth, getHeight() - 4.0f, 4.0f, borderWidth);

    // (The fade in/out editor overlay is drawn in a FINAL pass after every clip — see paint() — so
    // its dots never get covered by an adjacent clip drawn afterward.)

    // Draw resize handles if resizing
    if (isResizing) {
        g.setColour(currentAccentColor);
        float handleWidth = 3.0f;
        float handleHeight = getHeight() - 8.0f;
        
        if (!resizeEdge) {
            // Left edge handle
            g.fillRect(clipStartX - 1.0f, 4.0f, handleWidth, handleHeight);
        } else {
            // Right edge handle
            g.fillRect(clipEndX - handleWidth - 1.0f, 4.0f, handleWidth, handleHeight);
        }
    }

    // While this clip is in a modal inline editor (note pitch editor or volume envelope),
    // the top-right clip UI (FX button + instrument identity badge) is suppressed so it
    // doesn't draw over / clash with the editor.
    const bool clipBeingEdited = (clipIndex >= 0)
        && (clipIndex == noteEditClipIndex || clipIndex == envelopeEditClipIndex
            || clipIndex == fadeEditClipIndex);  // fade edit: clear the top-right so the fade bars aren't obscured

    // Draw FX button (top-right corner of clip)
    // Show if clip is hovered OR if clip has effects applied
    int effectCount = 0;
    if (onGetClipEffectsCount) {
        effectCount = onGetClipEffectsCount(clipIndex);
    }
    bool clipHasEffects = effectCount > 0;

    bool showFxButton = !clipBeingEdited && ((clipIndex == hoveredClipIndex) || clipHasEffects);
    bool fxButtonDrawn = showFxButton && clipIndex >= 0 && clipWidth > 40.0f;
    float fxButtonX = clipEndX - 32.0f;

    if (showFxButton && clipIndex >= 0) {
        float fxButtonY = 4.0f;
        float fxButtonWidth = 28.0f;
        float fxButtonHeight = 18.0f;

        // Only draw if there's enough space in the clip
        if (clipWidth > 40.0f) {
            auto fxRect = juce::Rectangle<float>(fxButtonX, fxButtonY, fxButtonWidth, fxButtonHeight);

            // Background
            g.setColour(DAWColors::button.withAlpha(0.9f * opacity));
            g.fillRoundedRectangle(fxRect, 3.0f);

            // Text
            g.setFont(10.0f);
            g.setColour(clipHasEffects ? currentAccentColor : DAWColors::textDim.withAlpha(opacity));
            g.drawText("FX", fxRect, juce::Justification::centred);

            // Glow if effects are active
            if (clipHasEffects) {
                g.setColour(currentAccentColor.withAlpha(0.4f * opacity));
                g.drawRoundedRectangle(fxRect.expanded(1.5f), 4.0f, 1.5f);

                // Draw effect count badge (small circle in top-right)
                float badgeSize = 12.0f;
                float badgeX = fxRect.getRight() - badgeSize / 2.0f;
                float badgeY = fxRect.getY() - badgeSize / 2.0f;
                auto badgeCircle = juce::Rectangle<float>(badgeX, badgeY, badgeSize, badgeSize);

                // Badge background
                g.setColour(currentAccentColor.withAlpha(0.95f * opacity));
                g.fillEllipse(badgeCircle);

                // Badge border
                g.setColour(DAWColors::trackBg);
                g.drawEllipse(badgeCircle, 1.0f);

                // Badge text (effect count)
                g.setFont(8.0f);
                g.setColour(juce::Colours::white.withAlpha(opacity));
                g.drawText(juce::String(effectCount), badgeCircle, juce::Justification::centred);
            }
        }
    }

    // Draw identity label (top-right corner, shifts left of FX button when visible).
    // FX clips show the effect's own name (Title Case) so they read as an FX rather
    // than the track's instrument. Prefer the serialized fxLabel; fall back to a
    // captured clip name; only show generic "FX" if neither is set. Other clips show
    // the track instrument.
    std::string idLabel;
    if (clipBeingEdited) {
        idLabel.clear();  // suppressed while the inline note/envelope editor is open
    } else if (clip.isFxClip) {
        if (!clip.fxLabel.empty())
            idLabel = clip.fxLabel;
        else if (!clip.name.empty() && clip.name != "Clip")
            idLabel = prettifyFxName(juce::String(clip.name)).toStdString();
        else
            idLabel = "FX";
    } else {
        idLabel = currentInstrumentName;
    }
    if (!idLabel.empty()) {
        juce::String labelText(idLabel);
        juce::Font labelFont{juce::FontOptions{10.0f}};
        float textWidth = juce::GlyphArrangement::getStringWidth(labelFont, labelText);
        float labelPadX = 6.0f;
        float labelHeight = 18.0f;
        float labelWidth = textWidth + labelPadX * 2.0f;
        float labelY = 4.0f;
        float labelRightEdge = fxButtonDrawn ? (fxButtonX - 4.0f) : (clipEndX - 4.0f);
        float labelX = labelRightEdge - labelWidth;

        // Only draw if it fits without overflowing into the left half of the clip
        if (labelX >= clipStartX + 8.0f && labelWidth + 8.0f < clipWidth) {
            auto labelRect = juce::Rectangle<float>(labelX, labelY, labelWidth, labelHeight);

            g.setColour(DAWColors::button.withAlpha(0.85f * opacity));
            g.fillRoundedRectangle(labelRect, 3.0f);

            g.setColour(currentAccentColor.withAlpha(0.5f * opacity));
            g.drawRoundedRectangle(labelRect, 3.0f, 1.0f);

            g.setFont(labelFont);
            g.setColour(currentAccentColor.brighter(0.4f).withAlpha(opacity));
            g.drawText(labelText, labelRect, juce::Justification::centred);
        }
    }
}

void WaveformComponent::drawClipSpectrogram(juce::Graphics& g, const AudioClip& clip, int clipIndex) {
    if (clip.data.empty()) return;

    // FFT parameters
    constexpr int fftOrder = 9;  // 512-point FFT
    constexpr int fftSize = 1 << fftOrder;
    constexpr int hopSize = fftSize / 4;  // 75% overlap

    float clipStartX = clip.startPosition * PIXELS_PER_SAMPLE;
    float clipEndX = (clip.startPosition + clip.getRenderLength()) * PIXELS_PER_SAMPLE;
    float clipWidth = clipEndX - clipStartX;
    float clipHeight = getHeight() - 4.0f;
    float clipY = 2.0f;

    // Skip if not visible
    auto visibleArea = g.getClipBounds().toFloat();
    if (clipEndX < visibleArea.getX() || clipStartX > visibleArea.getRight()) return;

    // Clip background
    g.setColour(clip.color.withAlpha(0.15f));
    g.fillRoundedRectangle(clipStartX, clipY, clipWidth, clipHeight, 4.0f);

    // Simple spectrogram: compute RMS energy in frequency bands per column
    juce::dsp::FFT fft(fftOrder);
    int numColumns = std::max(1, static_cast<int>(clipWidth));
    int numBands = std::max(1, static_cast<int>(clipHeight / 3.0f));  // 3 pixels per band

    // Read from the BASE buffer, mapping render column -> base sample (* playbackSpeed),
    // so the spectrogram tracks the clip's on-screen width without running the time-stretch.
    const std::vector<float>& sd = clip.data;
    const float sp = clip.isSpeedNormal() ? 1.0f : clip.playbackSpeed;  // render -> base factor
    for (int col = 0; col < numColumns; col++) {
        float colX = clipStartX + col;
        if (colX < visibleArea.getX() || colX > visibleArea.getRight()) continue;

        // Map column (render samples) to a base sample position
        int samplePos = static_cast<int>(std::lround((col / PIXELS_PER_SAMPLE) * sp));
        if (samplePos + fftSize > static_cast<int>(sd.size())) break;

        // Copy audio chunk and apply window
        std::vector<float> fftData(fftSize * 2, 0.0f);
        for (int i = 0; i < fftSize; i++) {
            float window = 0.5f * (1.0f - std::cos(2.0f * juce::MathConstants<float>::pi * i / fftSize));
            fftData[i] = sd[samplePos + i] * window;
        }

        // Perform FFT
        fft.performRealOnlyForwardTransform(fftData.data());

        // Draw frequency bands (bottom = low freq, top = high freq)
        for (int band = 0; band < numBands; band++) {
            int binStart = band * (fftSize / 2) / numBands;
            int binEnd = (band + 1) * (fftSize / 2) / numBands;

            // Compute magnitude for this band
            float mag = 0.0f;
            for (int bin = binStart; bin < binEnd; bin++) {
                float re = fftData[bin * 2];
                float im = fftData[bin * 2 + 1];
                mag += std::sqrt(re * re + im * im);
            }
            mag /= std::max(1, binEnd - binStart);

            // Convert to dB and normalize
            float db = 20.0f * std::log10(std::max(mag, 1e-10f));
            float normalized = juce::jlimit(0.0f, 1.0f, (db + 80.0f) / 80.0f);

            // Color mapping: dark blue -> cyan -> yellow -> red
            auto color = juce::Colour::fromHSV(
                0.7f - normalized * 0.7f,  // Hue: blue to red
                0.8f,
                normalized * 0.9f,
                normalized * 0.8f
            );

            float bandY = clipY + clipHeight - (band + 1) * (clipHeight / numBands);
            float bandHeight = clipHeight / numBands;
            g.setColour(color);
            g.fillRect(colX, bandY, 1.0f, bandHeight);
        }
    }

    // Border
    g.setColour(clip.color.withAlpha(0.5f));
    g.drawRoundedRectangle(clipStartX, clipY, clipWidth, clipHeight, 4.0f, 1.0f);
}
