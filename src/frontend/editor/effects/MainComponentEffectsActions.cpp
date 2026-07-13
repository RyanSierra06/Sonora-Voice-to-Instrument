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

void MainComponent::EffectsPanel::resetClipKey() {
    if (currentClipIndex < 0 || currentTrackIndex >= owner.tracks.size()) return;
    if (static_cast<size_t>(currentClipIndex) >= owner.tracks[currentTrackIndex].clips.size()) return;
    owner.saveUndoState("Change key");   // atomic: snapshot before reverting the keyed render
    auto& c = owner.tracks[currentTrackIndex].clips[currentClipIndex];
    c.clipKeyRoot = -1;          // explicit None (no key change)
    c.clipScale = "major";
    if (keyComboClip)   keyComboClip->setSelectedId(1, juce::dontSendNotification);    // None
    if (scaleComboClip) scaleComboClip->setSelectedId(1, juce::dontSendNotification);  // Major
    if (c.isFxClip) {
        // FX clip: clear the transpose (0 shift) instead of reverting an instrument render.
        owner.applyFxClipTranspose(currentTrackIndex, currentClipIndex, -1);
        owner.scheduleProjectAutoSave();
    } else {
        owner.processClipForInstrument(currentTrackIndex, currentClipIndex);  // revert to un-keyed render
    }
    owner.refreshTrackOverlay(currentTrackIndex);
}

// Reset ONE effect's parameters to the neutral OFF state — the COMPLETE set that drives
// AudioEffect::isActive() to false for that type. Shared by the per-effect reset
// (resetSingleEffect) and the top-right "Reset All" (resetEffectsToDefaults) so the two can
// never drift apart: a partial reset (e.g. zeroing only some of reverb's params) leaves
// isActive() true, so hasActiveEffects() stays true and requestClipEffectRender never clears
// the wet render / live preview — the bug this unifies away. Touches params only; callers
// refresh the slider UI (syncSectionControlsFromParams for one row, rebuildSections for all).
static void neutralizeEffectParams(AudioEffect* effect) {
    if (!effect) return;
    if (auto* reverb = dynamic_cast<ReverbEffect*>(effect)) {
        reverb->preDelayMs = 0.0f; reverb->decayTime = 0.0f; reverb->diffusion = 0.0f;
        reverb->dampHigh = 0.0f; reverb->dampLow = 0.0f; reverb->modulation = 0.0f;
        reverb->wetLevel = 0.0f;
        reverb->updateParameters();
    } else if (auto* delay = dynamic_cast<DelayEffect*>(effect)) {
        delay->delayTimeMs = 0.0f; delay->feedbackAmount = 0.0f; delay->mix = 0.0f;
        delay->filterCutoff = 12000.0f;
        delay->updateParameters();
    } else if (auto* pitch = dynamic_cast<PitchShiftEffect*>(effect)) {
        pitch->semitones = 0.0f;
        pitch->updateParameters();
    } else if (auto* comp = dynamic_cast<CompressorEffect*>(effect)) {
        comp->threshold = 0.0f; comp->ratio = 1.0f; comp->attack = 0.1f;
        comp->release = 10.0f; comp->makeupGain = 0.0f; comp->mix = 0.0f;
        comp->updateParameters();
    } else if (auto* eq = dynamic_cast<EqualizerEffect*>(effect)) {
        eq->lowGain = 0.0f; eq->lowFreq = 100.0f; eq->midGain = 0.0f;
        eq->midFreq = 1000.0f; eq->midQ = 1.0f; eq->highGain = 0.0f;
        eq->highFreq = 8000.0f; eq->outputGain = 0.0f;
        eq->updateParameters();
    } else if (auto* chorus = dynamic_cast<ChorusEffect*>(effect)) {
        chorus->rate = 0.1f; chorus->depth = 0.0f; chorus->mix = 0.0f;
        chorus->feedback = 0.0f; chorus->centreDelay = 1.0f;
        chorus->updateParameters();
    } else if (auto* dist = dynamic_cast<DistortionEffect*>(effect)) {
        dist->drive = 0.0f; dist->tone = 200.0f; dist->mix = 0.0f;
        dist->distortionType = 0;
        dist->updateParameters();
    } else if (auto* filter = dynamic_cast<FilterEffect*>(effect)) {
        filter->cutoff = 20.0f; filter->resonance = 0.0f; filter->mix = 0.0f;
        filter->filterType = 0;
        filter->updateParameters();
    } else if (auto* limiter = dynamic_cast<LimiterEffect*>(effect)) {
        limiter->threshold = 0.0f; limiter->release = 10.0f; limiter->ceiling = 0.0f;
        limiter->updateParameters();
    } else if (auto* gate = dynamic_cast<NoiseGateEffect*>(effect)) {
        gate->threshold = -80.0f; gate->attack = 0.1f; gate->release = 10.0f; gate->range = 1.0f;
        gate->updateParameters();
    } else if (auto* phaser = dynamic_cast<PhaserEffect*>(effect)) {
        phaser->amount = 0.0f; phaser->rate = 0.5f; phaser->updateParameters();
    } else if (auto* lofi = dynamic_cast<LoFiEffect*>(effect)) {
        lofi->amount = 0.0f; lofi->tone = 6000.0f; lofi->updateParameters();
    } else if (auto* tape = dynamic_cast<TapeEffect*>(effect)) {
        tape->amount = 0.0f; tape->wobble = 0.5f; tape->updateParameters();
    } else if (auto* tele = dynamic_cast<TelephoneEffect*>(effect)) {
        tele->amount = 0.0f; tele->drive = 0.3f; tele->updateParameters();
    } else if (auto* flanger = dynamic_cast<FlangerEffect*>(effect)) {
        flanger->amount = 0.0f; flanger->rate = 0.3f; flanger->updateParameters();
    } else if (auto* trem = dynamic_cast<TremoloEffect*>(effect)) {
        trem->amount = 0.0f; trem->rate = 5.0f; trem->updateParameters();
    } else if (auto* apan = dynamic_cast<AutoPanEffect*>(effect)) {
        apan->amount = 0.0f; apan->rate = 2.0f; apan->updateParameters();
    }
}

void MainComponent::EffectsPanel::resetEffectsToDefaults() {
    if (currentClipIndex < 0 || currentTrackIndex >= owner.tracks.size() ||
        currentClipIndex >= static_cast<int>(owner.tracks[currentTrackIndex].clips.size())) {
        return;
    }

    owner.saveUndoState("Reset effects");   // atomic: snapshot before clearing all params

    auto& clip = owner.tracks[currentTrackIndex].clips[currentClipIndex];

    // Drive EVERY effect to its full neutral OFF state (same routine the per-effect reset
    // uses), so isActive() goes false across the chain -> hasActiveEffects() false ->
    // requestClipEffectRender clears the wet + live preview and the waveform reverts to dry.
    for (auto& effect : clip.effects)
        if (effect) neutralizeEffectParams(effect.get());

    // Overall reset clears the per-clip key too (back to None).
    clip.clipKeyRoot = -1;
    clip.clipScale = "major";

    // Rebuild UI to reflect reset values
    rebuildSections();
    // Resetting the effects must NOT remove the key suggestion — re-detect and
    // re-display it immediately (rebuildSections() recreates the row hidden).
    owner.requestKeySuggestion(currentTrackIndex, currentClipIndex);
    // Recompute enabled flags (all effects now off) and update audio engine
    syncCurrentClipEnabled();
    owner.rebuildPlayerEffects(currentTrackIndex, currentClipIndex);
    propagateEffectsToGroup();   // mass-select: reset the whole group identically
    owner.processClipForInstrument(currentTrackIndex, currentClipIndex);  // revert key -> un-keyed render
    owner.scheduleProjectAutoSave();
}

void MainComponent::EffectsPanel::copyEffectsToClipboard() {
    if (currentClipIndex < 0 || currentTrackIndex >= owner.tracks.size() ||
        currentClipIndex >= static_cast<int>(owner.tracks[currentTrackIndex].clips.size())) {
        return;
    }

    auto& clip = owner.tracks[currentTrackIndex].clips[currentClipIndex];

    // Deep copy effects into the clipboard using existing deepCopyEffects()
    AudioClip tempClip;
    tempClip.effects = clip.effects;
    tempClip.deepCopyEffects();
    owner.effectsClipboard = std::move(tempClip.effects);

    repaint();  // Update paste button visual (no longer dimmed)
}

void MainComponent::EffectsPanel::pasteEffectsFromClipboard() {
    if (owner.effectsClipboard.empty()) return;

    if (currentClipIndex < 0 || currentTrackIndex >= owner.tracks.size() ||
        currentClipIndex >= static_cast<int>(owner.tracks[currentTrackIndex].clips.size())) {
        return;
    }

    owner.saveUndoState("Paste effects");   // atomic: snapshot before overwriting the chain

    auto& clip = owner.tracks[currentTrackIndex].clips[currentClipIndex];

    // Deep copy from clipboard to target clip
    AudioClip tempClip;
    tempClip.effects = owner.effectsClipboard;
    tempClip.deepCopyEffects();
    clip.effects = std::move(tempClip.effects);

    // Rebuild UI and update audio engine; recompute enabled from pasted params
    rebuildSections();
    syncCurrentClipEnabled();
    owner.rebuildPlayerEffects(currentTrackIndex, currentClipIndex);
    propagateEffectsToGroup();   // mass-select: paste these effects across the group
    owner.scheduleProjectAutoSave();
}

void MainComponent::EffectsPanel::resetSingleEffect(size_t index) {
    if (index >= sections.size()) return;
    auto& section = sections[index];
    if (!section->effect) return;

    owner.saveUndoState("Reset effect");   // atomic: snapshot before clearing params

    // Neutralize this effect's params to the full OFF state, then refresh its row's sliders
    // from those params. Same routine the "Reset All" button uses, so a single-effect reset
    // and a reset-all behave identically per effect.
    neutralizeEffectParams(section->effect.get());
    syncSectionControlsFromParams(*section);

    // Recompute enabled (this effect now off) and update audio engine. Mirror the slider
    // drag-end path (commitEffectNow): fire the FAST live preview of the REMAINING stacked
    // effects so the waveform reverts the instant we reset — instead of waiting on the slow
    // HQ render, which made the individual reset lag behind the mass reset on heavy stacks.
    // With no effects left, requestLivePreview drops the preview and rebuildPlayerEffects
    // clears to dry, so that case stays instant too.
    syncCurrentClipEnabled();
    requestLivePreview(/*fullQuality=*/true);
    owner.invalidatePreviewBaseMix();
    owner.rebuildPlayerEffects(currentTrackIndex, currentClipIndex);
    propagateEffectsToGroup();   // mass-select: reset this effect across the group
    owner.scheduleProjectAutoSave();
    contentComponent->repaint();
}

void MainComponent::EffectsPanel::syncSectionControlsFromParams(EffectSection& section) {
    if (!section.effect) return;
    auto& sliders = section.sliders;
    auto setVal = [](std::unique_ptr<EffectSlider>& s, double v) {
        s->slider.setValue(v, juce::dontSendNotification);
    };
    auto setGeneral = [&](double v) {
        if (section.generalSlider) section.generalSlider->slider.setValue(v, juce::dontSendNotification);
    };

    if (auto* reverb = dynamic_cast<ReverbEffect*>(section.effect.get())) {
        if (sliders.size() >= 7) {
            setVal(sliders[0], reverb->preDelayMs);
            setVal(sliders[1], reverb->decayTime);
            setVal(sliders[2], reverb->diffusion);
            setVal(sliders[3], reverb->dampHigh);
            setVal(sliders[4], reverb->dampLow);
            setVal(sliders[5], reverb->modulation);
            setVal(sliders[6], reverb->wetLevel);
        }
        setGeneral(reverb->wetLevel * 100.0);
    } else if (auto* delay = dynamic_cast<DelayEffect*>(section.effect.get())) {
        if (sliders.size() >= 4) {
            setVal(sliders[0], delay->delayTimeMs);
            setVal(sliders[1], delay->feedbackAmount);
            setVal(sliders[2], delay->mix);
            setVal(sliders[3], delay->filterCutoff);
        }
        setGeneral(delay->mix * 100.0);
    } else if (auto* pitch = dynamic_cast<PitchShiftEffect*>(section.effect.get())) {
        if (sliders.size() >= 1) setVal(sliders[0], pitch->semitones);
        setGeneral(pitch->semitones);
    } else if (auto* comp = dynamic_cast<CompressorEffect*>(section.effect.get())) {
        if (sliders.size() >= 6) {
            setVal(sliders[0], comp->threshold);
            setVal(sliders[1], comp->ratio);
            setVal(sliders[2], comp->attack);
            setVal(sliders[3], comp->release);
            setVal(sliders[4], comp->makeupGain);
            setVal(sliders[5], comp->mix);
        }
        setGeneral(comp->mix * 100.0);
    } else if (auto* eq = dynamic_cast<EqualizerEffect*>(section.effect.get())) {
        if (sliders.size() >= 8) {
            setVal(sliders[0], eq->lowGain);
            setVal(sliders[1], eq->lowFreq);
            setVal(sliders[2], eq->midGain);
            setVal(sliders[3], eq->midFreq);
            setVal(sliders[4], eq->midQ);
            setVal(sliders[5], eq->highGain);
            setVal(sliders[6], eq->highFreq);
            setVal(sliders[7], eq->outputGain);
        }
        // Quick knob is the tone/tilt control: derive it from the shelf gains.
        setGeneral(juce::jlimit(-100.0f, 100.0f,
            (eq->highGain - eq->lowGain) * 0.5f / 12.0f * 100.0f));
    } else if (auto* chorus = dynamic_cast<ChorusEffect*>(section.effect.get())) {
        if (sliders.size() >= 5) {
            setVal(sliders[0], chorus->rate);
            setVal(sliders[1], chorus->depth);
            setVal(sliders[2], chorus->mix);
            setVal(sliders[3], chorus->feedback);
            setVal(sliders[4], chorus->centreDelay);
        }
        setGeneral(chorus->mix * 100.0);
    } else if (auto* dist = dynamic_cast<DistortionEffect*>(section.effect.get())) {
        if (sliders.size() >= 4) {
            setVal(sliders[0], dist->drive);
            setVal(sliders[1], dist->tone);
            setVal(sliders[2], dist->mix);
            setVal(sliders[3], static_cast<double>(dist->distortionType));
        }
        setGeneral(dist->mix * 100.0);
    } else if (auto* filter = dynamic_cast<FilterEffect*>(section.effect.get())) {
        if (sliders.size() >= 4) {
            setVal(sliders[0], filter->cutoff);
            setVal(sliders[1], filter->resonance);
            setVal(sliders[2], filter->mix);
            setVal(sliders[3], static_cast<double>(filter->filterType));
        }
        setGeneral(filter->mix * 100.0);
    } else if (auto* limiter = dynamic_cast<LimiterEffect*>(section.effect.get())) {
        if (sliders.size() >= 3) {
            setVal(sliders[0], limiter->threshold);
            setVal(sliders[1], limiter->release);
            setVal(sliders[2], limiter->ceiling);
        }
        setGeneral(limiter->threshold);
    } else if (auto* gate = dynamic_cast<NoiseGateEffect*>(section.effect.get())) {
        if (sliders.size() >= 4) {
            setVal(sliders[0], gate->threshold);
            setVal(sliders[1], gate->attack);
            setVal(sliders[2], gate->release);
            setVal(sliders[3], gate->range);
        }
        setGeneral(gate->threshold);
    } else if (auto* ph = dynamic_cast<PhaserEffect*>(section.effect.get())) {
        if (sliders.size() >= 2) { setVal(sliders[0], ph->amount); setVal(sliders[1], ph->rate); }
        setGeneral(ph->amount * 100.0);
    } else if (auto* lf = dynamic_cast<LoFiEffect*>(section.effect.get())) {
        if (sliders.size() >= 2) { setVal(sliders[0], lf->amount); setVal(sliders[1], lf->tone); }
        setGeneral(lf->amount * 100.0);
    } else if (auto* tp = dynamic_cast<TapeEffect*>(section.effect.get())) {
        if (sliders.size() >= 2) { setVal(sliders[0], tp->amount); setVal(sliders[1], tp->wobble); }
        setGeneral(tp->amount * 100.0);
    } else if (auto* te = dynamic_cast<TelephoneEffect*>(section.effect.get())) {
        if (sliders.size() >= 2) { setVal(sliders[0], te->amount); setVal(sliders[1], te->drive); }
        setGeneral(te->amount * 100.0);
    } else if (auto* fl = dynamic_cast<FlangerEffect*>(section.effect.get())) {
        if (sliders.size() >= 2) { setVal(sliders[0], fl->amount); setVal(sliders[1], fl->rate); }
        setGeneral(fl->amount * 100.0);
    } else if (auto* tr = dynamic_cast<TremoloEffect*>(section.effect.get())) {
        if (sliders.size() >= 2) { setVal(sliders[0], tr->amount); setVal(sliders[1], tr->rate); }
        setGeneral(tr->amount * 100.0);
    } else if (auto* ap = dynamic_cast<AutoPanEffect*>(section.effect.get())) {
        if (sliders.size() >= 2) { setVal(sliders[0], ap->amount); setVal(sliders[1], ap->rate); }
        setGeneral(ap->amount * 100.0);
    }
}

void MainComponent::EffectsPanel::toggleExpanded(size_t index) {
    if (index >= sections.size()) return;

    auto& section = sections[index];
    section->expanded = !section->expanded;

    // Update expand arrow state
    if (auto* arrow = dynamic_cast<ExpandArrowButton*>(section->expandButton.get())) {
        arrow->expanded = section->expanded;
        arrow->repaint();
    }

    // Sync detailed sliders + general slider to the effect's current params on expand
    // (so the dropdown reflects whatever the general macro / auto-engage set).
    if (section->expanded && section->effect) {
        syncSectionControlsFromParams(*section);
    }
    // Sync general slider from sub-param values when collapsing
    else if (!section->expanded && section->effect && section->generalSlider) {
        auto avg = [](std::initializer_list<std::pair<float,float>> pairs) {
            // pairs: {(currentVal - base), (target - base)} for each param
            float sum = 0.0f;
            int count = 0;
            for (auto& [num, den] : pairs) {
                if (den != 0.0f) { sum += num / den; count++; }
            }
            return count > 0 ? sum / count : 0.0f;
        };

        if (auto* reverb = dynamic_cast<ReverbEffect*>(section->effect.get())) {
            float t = avg({
                {reverb->preDelayMs, 30.0f}, {reverb->decayTime, 0.7f},
                {reverb->diffusion, 0.7f}, {reverb->dampHigh, 0.5f},
                {reverb->dampLow, 0.3f}, {reverb->modulation, 0.3f},
                {reverb->wetLevel, 1.0f}
            });
            section->generalSlider->slider.setValue(t * 100.0, juce::dontSendNotification);
        } else if (auto* delay = dynamic_cast<DelayEffect*>(section->effect.get())) {
            float t = avg({
                {delay->delayTimeMs, 500.0f}, {delay->feedbackAmount, 0.5f},
                {delay->mix, 1.0f}, {delay->filterCutoff - 200.0f, 3800.0f},
                {delay->modDepth, 0.3f}, {delay->modRate - 0.1f, 0.9f}
            });
            section->generalSlider->slider.setValue(t * 100.0, juce::dontSendNotification);
        } else if (auto* pitch = dynamic_cast<PitchShiftEffect*>(section->effect.get())) {
            section->generalSlider->slider.setValue(pitch->semitones, juce::dontSendNotification);
        } else if (auto* comp = dynamic_cast<CompressorEffect*>(section->effect.get())) {
            float t = avg({
                {comp->threshold, -20.0f}, {comp->ratio - 1.0f, 3.0f},
                {comp->attack - 0.1f, 9.9f}, {comp->release - 10.0f, 90.0f},
                {comp->makeupGain, 10.0f}, {comp->mix, 1.0f}
            });
            section->generalSlider->slider.setValue(t * 100.0, juce::dontSendNotification);
        } else if (auto* eq = dynamic_cast<EqualizerEffect*>(section->effect.get())) {
            section->generalSlider->slider.setValue(eq->outputGain, juce::dontSendNotification);
        } else if (auto* chorus = dynamic_cast<ChorusEffect*>(section->effect.get())) {
            float t = avg({
                {chorus->rate - 0.1f, 0.9f}, {chorus->depth, 0.5f},
                {chorus->mix, 1.0f}, {chorus->feedback, 0.3f},
                {chorus->centreDelay - 1.0f, 6.0f}
            });
            section->generalSlider->slider.setValue(t * 100.0, juce::dontSendNotification);
        } else if (auto* dist = dynamic_cast<DistortionEffect*>(section->effect.get())) {
            float t = avg({
                {dist->drive, 0.5f}, {dist->tone - 200.0f, 3800.0f},
                {dist->mix, 1.0f}
            });
            section->generalSlider->slider.setValue(t * 100.0, juce::dontSendNotification);
        } else if (auto* filter = dynamic_cast<FilterEffect*>(section->effect.get())) {
            float t = avg({
                {filter->cutoff - 20.0f, 980.0f}, {filter->resonance, 0.5f},
                {filter->mix, 1.0f}
            });
            section->generalSlider->slider.setValue(t * 100.0, juce::dontSendNotification);
        } else if (auto* limiter = dynamic_cast<LimiterEffect*>(section->effect.get())) {
            section->generalSlider->slider.setValue(limiter->threshold, juce::dontSendNotification);
        } else if (auto* gate = dynamic_cast<NoiseGateEffect*>(section->effect.get())) {
            section->generalSlider->slider.setValue(gate->threshold, juce::dontSendNotification);
        }
    }

    // Recalculate content height and resize panel
    int contentHeight = calculateContentHeight();
    contentComponent->setSize(contentComponent->getWidth(), contentHeight);

    int panelHeight = juce::jmin(HEADER_HEIGHT + contentHeight + 10, MAX_PANEL_HEIGHT);
    setSize(PANEL_WIDTH, panelHeight);

    resized();
    contentComponent->repaint();
}
