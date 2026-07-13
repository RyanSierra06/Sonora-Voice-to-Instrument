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

void MainComponent::EffectsPanel::rebuildSections() {
    // Clear old sections
    sections.clear();
    // Remove all children from content component
    contentComponent->removeAllChildren();

    // Bounds-guard the stored index pair (mirrors syncCurrentClipEnabled /
    // propagateEffectsToGroup): a project load replaces `tracks` wholesale, so a panel
    // still holding a prior clip's indices would index past the new vectors. Guarding
    // here (the actual deref site) protects every caller, including the accent-color
    // path that runs during load. Sections are already cleared above, so a stale index
    // just leaves the panel empty instead of crashing.
    if (currentClipIndex < 0 || currentTrackIndex >= owner.tracks.size()
        || currentClipIndex >= static_cast<int>(owner.tracks[currentTrackIndex].clips.size()))
        return;

    auto& clip = owner.tracks[currentTrackIndex].clips[currentClipIndex];

    // Reconcile the clip's effects to the current canonical set every time the
    // panel opens. This MIGRATES existing/loaded clips: it adds any newly-shipped
    // effects (OFF), drops removed ones (Compressor/Limiter/Gate), and enforces a
    // consistent order — all while PRESERVING the params/enabled of effects the
    // clip already has. New effects start OFF (enabled defaults false + neutral
    // params), so a clip whose sliders are never touched stays silent and only
    // active effects ever get rendered (see AudioEffect::isActive()).
    {
        // Build an OFF instance for a given type, mirroring the constructors'
        // neutral state (some classes ship non-neutral "demo" defaults).
        auto makeOffEffect = [](EffectType t) -> std::shared_ptr<AudioEffect> {
            switch (t) {
                case EffectType::Reverb:     { auto r = std::make_shared<ReverbEffect>(); r->preDelayMs=0.0f; r->decayTime=0.0f; r->diffusion=0.0f; r->dampHigh=0.0f; r->dampLow=0.0f; r->modulation=0.0f; r->wetLevel=0.0f; r->updateParameters(); return r; }
                case EffectType::Distortion: { auto d = std::make_shared<DistortionEffect>(); d->mix = 0.0f; d->drive = 0.0f; return d; }
                case EffectType::Phaser:     return std::make_shared<PhaserEffect>();
                case EffectType::Flanger:    return std::make_shared<FlangerEffect>();
                case EffectType::Chorus:     { auto c = std::make_shared<ChorusEffect>(); c->mix = 0.0f; return c; }
                case EffectType::Tremolo:    return std::make_shared<TremoloEffect>();
                case EffectType::AutoPan:    return std::make_shared<AutoPanEffect>();
                case EffectType::Delay:      return std::make_shared<DelayEffect>();
                case EffectType::Filter:     { auto f = std::make_shared<FilterEffect>(); f->mix = 0.0f; return f; }
                case EffectType::Equalizer:  return std::make_shared<EqualizerEffect>();
                case EffectType::PitchShift: return std::make_shared<PitchShiftEffect>();
                default:                     return nullptr;
            }
        };
        // Canonical menu order. PitchShift is the raw "Pitch" slider (chipmunk/deep)
        // — a separate control from the Key+Scale auto-tune row above (which re-tunes
        // the clip by re-conversion).
        static const EffectType kCanonical[] = {
            EffectType::Reverb, EffectType::Distortion, EffectType::Phaser,
            EffectType::Chorus, EffectType::Tremolo, EffectType::Delay,
            EffectType::Filter, EffectType::Equalizer, EffectType::PitchShift
        };
        std::vector<std::shared_ptr<AudioEffect>> reconciled;
        for (EffectType t : kCanonical) {
            std::shared_ptr<AudioEffect> existing;
            for (auto& e : clip.effects)
                if (e && e->type == t) { existing = e; break; }
            reconciled.push_back(existing ? existing : makeOffEffect(t));
        }
        clip.effects = std::move(reconciled);
    }

    auto onChange = [this]() {
        // Per slider tick: enqueue a rate-gated preview for a smooth scroll (same
        // budget as the commit, so the shape never changes resolution), and arm two
        // countdowns — a short settle (~64ms) that lands the exact final slider value
        // once you pause, and the longer debounce that fires the actual commit. Both
        // run from timerCallback.
        syncCurrentClipEnabled();
        fxRenderCountdown = kFxDebounceFrames;
        fxFullPreviewCountdown = kFxSettleFrames;
        requestLivePreview(/*fullQuality=*/false);
        // No panel repaint here: paint() draws only static chrome, and the slider thumb
        // + EffectValueBox number repaint themselves (the value box is a Slider::Listener).
        // The clip waveform repaints when the preview render lands (onPreviewComplete).
        // Repainting the whole panel every tick just starved the message thread that
        // drives the slider, making the drag feel laggy.
    };

    auto accent = owner.getAccentColor();

    // Per-clip volume row at the top of the panel: 0-200% with 100% at centre
    clipVolumeLabel = std::make_unique<juce::Label>();
    clipVolumeLabel->setText("Clip Volume", juce::dontSendNotification);
    clipVolumeLabel->setFont(juce::Font(juce::FontOptions(14.0f, juce::Font::bold)));
    clipVolumeLabel->setColour(juce::Label::textColourId, DAWColors::text);
    contentComponent->addAndMakeVisible(clipVolumeLabel.get());

    clipVolumeValueLabel = std::make_unique<juce::Label>();
    clipVolumeValueLabel->setFont(juce::Font(juce::FontOptions(12.0f)));
    clipVolumeValueLabel->setColour(juce::Label::textColourId, accent);
    clipVolumeValueLabel->setJustificationType(juce::Justification::centredRight);
    clipVolumeValueLabel->setText(juce::String(static_cast<int>(clip.clipVolume * 100)) + "%",
                                  juce::dontSendNotification);
    contentComponent->addAndMakeVisible(clipVolumeValueLabel.get());

    clipVolumeSlider = std::make_unique<juce::Slider>(juce::Slider::LinearHorizontal, juce::Slider::NoTextBox);
    clipVolumeSlider->setRange(0.0, 2.0, 0.01);
    clipVolumeSlider->setValue(clip.clipVolume, juce::dontSendNotification);  // init only; don't snapshot on open
    clipVolumeSlider->setDoubleClickReturnValue(true, 1.0);
    clipVolumeSlider->setColour(juce::Slider::trackColourId, accent);
    clipVolumeSlider->setColour(juce::Slider::thumbColourId, DAWColors::text);
    clipVolumeSlider->setColour(juce::Slider::backgroundColourId, DAWColors::button);
    // One undo step per volume gesture: a drag snapshots once at drag-start; a
    // double-click reset / keyboard change snapshots once via onValueChange (no drag).
    clipVolumeSlider->onDragStart = [this]() {
        clipVolDragging = true;
        beginFxGesture("Change clip volume");
    };
    clipVolumeSlider->onDragEnd = [this]() {
        clipVolDragging = false;
        fxGestureSnapshotPushed = false;
    };
    clipVolumeSlider->onValueChange = [this]() {
        if (currentClipIndex < 0 || currentTrackIndex >= owner.tracks.size()) return;
        if (!clipVolDragging) {           // atomic edit (double-click reset / keyboard)
            beginFxGesture("Change clip volume");
            fxGestureSnapshotPushed = false;
        }
        auto& c = owner.tracks[currentTrackIndex].clips[currentClipIndex];
        c.clipVolume = static_cast<float>(clipVolumeSlider->getValue());
        if (clipVolumeValueLabel) {
            clipVolumeValueLabel->setText(juce::String(static_cast<int>(c.clipVolume * 100)) + "%",
                                          juce::dontSendNotification);
        }
        // clipVolume is baked into the rendered track buffer, so re-render the
        // affected track if we're currently playing so the change is audible.
        if (owner.playing || owner.recording) {
            owner.refreshPlayerTracksAfterEdit({currentTrackIndex});
        }
        // Refresh waveform so the visual amplitude tracks the slider
        if (currentTrackIndex < owner.trackLanes.size() && owner.trackLanes[currentTrackIndex]) {
            if (auto* w = owner.trackLanes[currentTrackIndex]->getWaveformComponent()) {
                w->repaint();
            }
        }
    };
    contentComponent->addAndMakeVisible(clipVolumeSlider.get());

    // "Normalize" — one-shot, undoable loudness normalize to a standard level
    // (-14 LUFS). Bakes the gain into the clip so the waveform visibly rescales;
    // the Volume slider above then rides on top.
    normalizeButton = std::make_unique<juce::TextButton>("Normalize");
    normalizeButton->setColour(juce::TextButton::buttonColourId, DAWColors::button);
    normalizeButton->setColour(juce::TextButton::textColourOffId, DAWColors::text);
    normalizeButton->setTooltip("Match this clip to a standard loudness (-14 LUFS) so every clip sits at the same volume. Bakes into the clip; Undo reverts.");
    normalizeButton->onClick = [this]() {
        if (currentClipIndex < 0 || currentTrackIndex >= owner.tracks.size()) return;
        owner.normalizeClip(currentTrackIndex, currentClipIndex);
    };
    contentComponent->addAndMakeVisible(normalizeButton.get());
    updateNormalizeButtonAppearance();   // reflect "Normalize" vs "Un-Normalize" for this clip

    // ----- Per-clip "Key Change" row (always shown, every clip) -----
    // Instrument clips re-convert in the chosen key; raw-voice clips auto-tune the
    // voice audio to the key (both handled in processClipForInstrument).
    {
        clipKeyLabel = std::make_unique<juce::Label>();
        clipKeyLabel->setText("Key Change", juce::dontSendNotification);
        clipKeyLabel->setFont(juce::Font(juce::FontOptions(14.0f, juce::Font::bold)));
        clipKeyLabel->setColour(juce::Label::textColourId, DAWColors::text);
        contentComponent->addAndMakeVisible(clipKeyLabel.get());

        // Per-Key reset icon (mirrors each effect's reset): Key -> None + revert.
        {
            auto keyReset = std::make_unique<ResetIconButton>();
            static_cast<ResetIconButton*>(keyReset.get())->onClick = [this]() { resetClipKey(); };
            contentComponent->addAndMakeVisible(keyReset.get());
            clipKeyResetButton = std::move(keyReset);
        }

        auto styleCombo = [](juce::ComboBox& c) {
            c.setColour(juce::ComboBox::backgroundColourId, DAWColors::trackBg);
            c.setColour(juce::ComboBox::textColourId, DAWColors::text);
            c.setColour(juce::ComboBox::outlineColourId, DAWColors::border);
            c.setColour(juce::ComboBox::arrowColourId, DAWColors::textDim);
        };

        // Styled dropdown look (matches the instrument selector). Panel-owned so it
        // outlives every rebuild; refresh its accent each time the panel is shown.
        if (!comboLookAndFeel) comboLookAndFeel = std::make_unique<DAWSettingsComboLookAndFeel>();
        static_cast<DAWPanelComboLookAndFeel*>(comboLookAndFeel.get())->setAccentColor(owner.getAccentColor());
        // Limit the Key/Scale dropdowns to this panel — they're drawn into it and scroll
        // internally instead of spilling outside the effects menu.
        static_cast<DAWSettingsComboLookAndFeel*>(comboLookAndFeel.get())->setPopupParent(this);

        keyComboClip = std::make_unique<HoverComboBox>("ClipKey");
        styleCombo(*keyComboClip);
        keyComboClip->setLookAndFeel(comboLookAndFeel.get());
        keyComboClip->addItem("None", 1);  // id 1 = None (-1), ids 2..13 = C..B (0..11)
        {
            const char* noteNames[] = {"C", "C#", "D", "D#", "E", "F",
                                       "F#", "G", "G#", "A", "A#", "B"};
            for (int i = 0; i < 12; ++i) keyComboClip->addItem(noteNames[i], i + 2);
        }

        scaleComboClip = std::make_unique<HoverComboBox>("ClipScale");
        styleCombo(*scaleComboClip);
        scaleComboClip->setLookAndFeel(comboLookAndFeel.get());
        scaleComboClip->addItem("Major", 1);
        scaleComboClip->addItem("Minor", 2);

        // Show the clip's current key: what it was actually converted with if it has
        // a render, otherwise the effective key it would convert with.
        const bool hasRender = !clip.instrumentData.empty();
        int showRoot = hasRender ? clip.convertedKeyRoot
                                 : (clip.clipKeyRoot == -2 ? owner.projectKeyRoot : clip.clipKeyRoot);
        juce::String showScale = hasRender ? clip.convertedScale
                                 : (clip.clipKeyRoot == -2 ? owner.projectScale : clip.clipScale);
        keyComboClip->setSelectedId(showRoot < 0 ? 1 : showRoot + 2, juce::dontSendNotification);
        scaleComboClip->setSelectedId(showScale == "minor" ? 2 : 1, juce::dontSendNotification);

        auto applyClipKey = [this]() {
            if (currentClipIndex < 0 || currentTrackIndex >= owner.tracks.size()) return;
            if (static_cast<size_t>(currentClipIndex) >= owner.tracks[currentTrackIndex].clips.size()) return;
            owner.saveUndoState("Change key");   // atomic: snapshot before the keyed re-conversion
            auto& c = owner.tracks[currentTrackIndex].clips[currentClipIndex];
            int keyId = keyComboClip->getSelectedId();        // 1 = None, 2..13 = C..B
            c.clipKeyRoot = (keyId <= 1) ? -1 : (keyId - 2);  // explicit override (trumps project key)
            c.clipScale = (scaleComboClip->getSelectedId() == 2) ? "minor" : "major";
            if (c.isFxClip) {
                // FX clips have no musical key: transpose by the interval instead of
                // running autotune. Audible on Play via the pedalboard pitch shift.
                owner.applyFxClipTranspose(currentTrackIndex, currentClipIndex, c.clipKeyRoot);
                owner.scheduleProjectAutoSave();
            } else {
                // Re-run the conversion for THIS clip in the chosen key (spinner shows).
                owner.processClipForInstrument(currentTrackIndex, currentClipIndex);
            }
            owner.refreshTrackOverlay(currentTrackIndex);
        };
        keyComboClip->onChange = applyClipKey;
        scaleComboClip->onChange = applyClipKey;

        contentComponent->addAndMakeVisible(keyComboClip.get());
        contentComponent->addAndMakeVisible(scaleComboClip.get());

        // Key suggestion: "Suggested: <key>" + Apply. Hidden until a detect lands.
        suggestedRoot = -1;
        suggestLabel = std::make_unique<juce::Label>();
        suggestLabel->setFont(juce::Font(juce::FontOptions(14.0f)));
        suggestLabel->setColour(juce::Label::textColourId, owner.getAccentColor());
        suggestLabel->setVisible(false);
        contentComponent->addAndMakeVisible(suggestLabel.get());

        suggestApplyButton = std::make_unique<juce::TextButton>("Apply");
        suggestApplyButton->setColour(juce::TextButton::buttonColourId, DAWColors::trackBg);
        suggestApplyButton->setColour(juce::TextButton::textColourOffId, owner.getAccentColor());
        suggestApplyButton->setVisible(false);
        suggestApplyButton->onClick = [this]() {
            if (suggestedRoot < 0 || !keyComboClip || !scaleComboClip) return;
            // Set scale silently, then key with notification so applyClipKey runs once
            // with both new values -> re-tunes the clip to the suggested key.
            scaleComboClip->setSelectedId(suggestedScale == "minor" ? 2 : 1, juce::dontSendNotification);
            keyComboClip->setSelectedId(suggestedRoot + 2, juce::sendNotificationSync);
        };
        contentComponent->addAndMakeVisible(suggestApplyButton.get());
    }

    // Build a section for each effect in the chain
    for (size_t i = 0; i < clip.effects.size(); ++i) {
        auto& effect = clip.effects[i];
        if (!effect) continue;

        auto section = std::make_unique<EffectSection>();
        section->effect = effect;
        section->name = effect->getName();
        section->effectIndex = i;

        // Section name label
        section->nameLabel = std::make_unique<juce::Label>();
        section->nameLabel->setText(section->name, juce::dontSendNotification);
        section->nameLabel->setFont(juce::Font(juce::FontOptions(14.0f, juce::Font::bold)));
        section->nameLabel->setColour(juce::Label::textColourId, DAWColors::text);
        contentComponent->addAndMakeVisible(section->nameLabel.get());

        // Expand/collapse toggle button
        section->expandButton = std::make_unique<ExpandArrowButton>();
        static_cast<ExpandArrowButton*>(section->expandButton.get())->onClick = [this, idx = i]() { toggleExpanded(idx); };
        contentComponent->addAndMakeVisible(section->expandButton.get());

        // Per-effect reset icon button
        auto resetBtn = std::make_unique<ResetIconButton>();
        resetBtn->onClick = [this, idx = i]() { resetSingleEffect(idx); };
        contentComponent->addAndMakeVisible(resetBtn.get());
        section->resetButton = std::move(resetBtn);

        // Create general (simplified) slider based on effect type
        if (auto* reverb = dynamic_cast<ReverbEffect*>(effect.get())) {
            section->generalSlider = std::make_unique<EffectSlider>("Reverb", 0.0f, 100.0f,
                reverb->wetLevel * 100.0f, "%", accent, 0);
            section->generalSlider->slider.onValueChange = [reverb, onChange, &sl = section->generalSlider->slider]() {
                float t = static_cast<float>(sl.getValue()) / 100.0f;
                reverb->preDelayMs = 30.0f * t;
                reverb->decayTime = 0.7f * t;
                reverb->diffusion = 0.7f * t;
                reverb->dampHigh = 0.5f * t;
                reverb->dampLow = 0.3f * t;
                reverb->modulation = 0.3f * t;
                reverb->wetLevel = t;
                reverb->updateParameters();
                onChange();
            };
        } else if (auto* delay = dynamic_cast<DelayEffect*>(effect.get())) {
            section->generalSlider = std::make_unique<EffectSlider>("Delay", 0.0f, 100.0f,
                delay->mix * 100.0f, "%", accent, 0);
            section->generalSlider->slider.onValueChange = [delay, onChange, &sl = section->generalSlider->slider]() {
                float t = static_cast<float>(sl.getValue()) / 100.0f;
                delay->delayTimeMs = 500.0f * t;
                delay->feedbackAmount = 0.5f * t;
                delay->mix = t;
                delay->filterCutoff = 200.0f + 3800.0f * t;
                delay->modDepth = 0.3f * t;
                delay->modRate = 0.1f + 0.9f * t;
                delay->updateParameters();
                onChange();
            };
        } else if (auto* pitch = dynamic_cast<PitchShiftEffect*>(effect.get())) {
            section->generalSlider = std::make_unique<EffectSlider>("Pitch", -12.0f, 12.0f,
                pitch->semitones, "st", accent, 0, true);
            section->generalSlider->slider.onValueChange = [pitch, onChange, &sl = section->generalSlider->slider]() {
                pitch->semitones = static_cast<float>(sl.getValue());
                pitch->formantPreserve = std::abs(pitch->semitones) / 12.0f;
                pitch->updateParameters();
                onChange();
            };
        } else if (auto* comp = dynamic_cast<CompressorEffect*>(effect.get())) {
            section->generalSlider = std::make_unique<EffectSlider>("Compress", 0.0f, 100.0f,
                comp->mix * 100.0f, "%", accent, 0);
            section->generalSlider->slider.onValueChange = [comp, onChange, &sl = section->generalSlider->slider]() {
                float t = static_cast<float>(sl.getValue()) / 100.0f;
                comp->threshold = -20.0f * t;
                comp->ratio = 1.0f + 3.0f * t;
                comp->attack = 0.1f + 9.9f * t;
                comp->release = 10.0f + 90.0f * t;
                comp->makeupGain = 10.0f * t;
                comp->mix = t;
                comp->updateParameters();
                onChange();
            };
        } else if (auto* eq = dynamic_cast<EqualizerEffect*>(effect.get())) {
            // Quick knob = TONE/TILT: one control, warm (-100) <-> bright (+100). It
            // drives the low & high shelves in opposite directions (0 = flat), so it
            // shapes tone instead of just changing level. Per-band control (Low/Mid/High
            // Gain+Freq+Q, Output) lives in the expanded view. Derive the starting tilt
            // from the current shelf gains so reopening doesn't jump.
            const float tilt0 = juce::jlimit(-100.0f, 100.0f,
                (eq->highGain - eq->lowGain) * 0.5f / 12.0f * 100.0f);
            section->generalSlider = std::make_unique<EffectSlider>("Tone", -100.0f, 100.0f,
                tilt0, "%", accent, 0, true);
            section->generalSlider->slider.onValueChange = [eq, onChange, &sl = section->generalSlider->slider]() {
                const float t = static_cast<float>(sl.getValue()) / 100.0f;  // -1..1
                eq->highGain =  t * 12.0f;   // bright: boost highs, cut lows
                eq->lowGain  = -t * 12.0f;   // warm: boost lows, cut highs
                eq->updateParameters();
                onChange();
            };
        } else if (auto* chorus = dynamic_cast<ChorusEffect*>(effect.get())) {
            section->generalSlider = std::make_unique<EffectSlider>("Chorus", 0.0f, 100.0f,
                chorus->mix * 100.0f, "%", accent, 0);
            section->generalSlider->slider.onValueChange = [chorus, onChange, &sl = section->generalSlider->slider]() {
                float t = static_cast<float>(sl.getValue()) / 100.0f;
                // Gentle, IN-TUNE chorus: low depth, no feedback, true chorus
                // delay range (12-20 ms). High depth/feedback/short delay turn it
                // into vibrato (pitch warble) — which is what sounded "off-key".
                chorus->rate = 0.4f + 0.6f * t;
                chorus->depth = 0.05f + 0.20f * t;
                chorus->mix = 0.5f * t;
                chorus->feedback = 0.0f;
                chorus->centreDelay = 12.0f + 8.0f * t;
                chorus->updateParameters();
                onChange();
            };
        } else if (auto* dist = dynamic_cast<DistortionEffect*>(effect.get())) {
            section->generalSlider = std::make_unique<EffectSlider>("Distortion", 0.0f, 100.0f,
                dist->mix * 100.0f, "%", accent, 0);
            section->generalSlider->slider.onValueChange = [dist, onChange, &sl = section->generalSlider->slider]() {
                float t = static_cast<float>(sl.getValue()) / 100.0f;
                dist->drive = 0.5f * t;
                dist->tone = 200.0f + 3800.0f * t;
                dist->mix = t;
                dist->updateParameters();
                onChange();
            };
        } else if (auto* filter = dynamic_cast<FilterEffect*>(effect.get())) {
            section->generalSlider = std::make_unique<EffectSlider>("Filter", 0.0f, 100.0f,
                filter->mix * 100.0f, "%", accent, 0);
            section->generalSlider->slider.onValueChange = [filter, onChange, &sl = section->generalSlider->slider]() {
                float t = static_cast<float>(sl.getValue()) / 100.0f;
                filter->cutoff = 20.0f + 980.0f * t;
                filter->resonance = 0.5f * t;
                filter->mix = t;
                filter->updateParameters();
                onChange();
            };
        } else if (auto* limiter = dynamic_cast<LimiterEffect*>(effect.get())) {
            section->generalSlider = std::make_unique<EffectSlider>("Limiter", -30.0f, 0.0f,
                limiter->threshold, "dB", accent, 1, true);
            section->generalSlider->slider.onValueChange = [limiter, onChange, &sl = section->generalSlider->slider]() {
                float v = static_cast<float>(sl.getValue());
                float t = (v - 0.0f) / (-30.0f - 0.0f); // 0 at 0dB, 1 at -30dB
                limiter->threshold = v;
                limiter->release = 10.0f + 90.0f * t;
                limiter->ceiling = -3.0f * t;
                limiter->updateParameters();
                onChange();
            };
        } else if (auto* gate = dynamic_cast<NoiseGateEffect*>(effect.get())) {
            section->generalSlider = std::make_unique<EffectSlider>("Gate", -80.0f, 0.0f,
                gate->threshold, "dB", accent, 1, true);
            section->generalSlider->slider.onValueChange = [gate, onChange, &sl = section->generalSlider->slider]() {
                float v = static_cast<float>(sl.getValue());
                float t = (v - (-80.0f)) / (0.0f - (-80.0f)); // 0 at -80dB, 1 at 0dB
                gate->threshold = v;
                gate->attack = 0.1f + 4.9f * t;
                gate->release = 10.0f + 90.0f * t;
                gate->range = 1.0f + 39.0f * t;
                gate->updateParameters();
                onChange();
            };
        } else if (auto* phaser = dynamic_cast<PhaserEffect*>(effect.get())) {
            section->generalSlider = std::make_unique<EffectSlider>("Phaser", 0.0f, 100.0f,
                phaser->amount * 100.0f, "%", accent, 0);
            section->generalSlider->slider.onValueChange = [phaser, onChange, &sl = section->generalSlider->slider]() {
                phaser->amount = static_cast<float>(sl.getValue()) / 100.0f;
                phaser->updateParameters();
                onChange();
            };
        } else if (auto* lofi = dynamic_cast<LoFiEffect*>(effect.get())) {
            section->generalSlider = std::make_unique<EffectSlider>("Lo-Fi", 0.0f, 100.0f,
                lofi->amount * 100.0f, "%", accent, 0);
            section->generalSlider->slider.onValueChange = [lofi, onChange, &sl = section->generalSlider->slider]() {
                lofi->amount = static_cast<float>(sl.getValue()) / 100.0f;
                lofi->updateParameters();
                onChange();
            };
        } else if (auto* tape = dynamic_cast<TapeEffect*>(effect.get())) {
            section->generalSlider = std::make_unique<EffectSlider>("Tape", 0.0f, 100.0f,
                tape->amount * 100.0f, "%", accent, 0);
            section->generalSlider->slider.onValueChange = [tape, onChange, &sl = section->generalSlider->slider]() {
                tape->amount = static_cast<float>(sl.getValue()) / 100.0f;
                tape->updateParameters();
                onChange();
            };
        } else if (auto* tele = dynamic_cast<TelephoneEffect*>(effect.get())) {
            section->generalSlider = std::make_unique<EffectSlider>("Telephone", 0.0f, 100.0f,
                tele->amount * 100.0f, "%", accent, 0);
            section->generalSlider->slider.onValueChange = [tele, onChange, &sl = section->generalSlider->slider]() {
                tele->amount = static_cast<float>(sl.getValue()) / 100.0f;
                tele->updateParameters();
                onChange();
            };
        } else if (auto* flanger = dynamic_cast<FlangerEffect*>(effect.get())) {
            section->generalSlider = std::make_unique<EffectSlider>("Flanger", 0.0f, 100.0f,
                flanger->amount * 100.0f, "%", accent, 0);
            section->generalSlider->slider.onValueChange = [flanger, onChange, &sl = section->generalSlider->slider]() {
                flanger->amount = static_cast<float>(sl.getValue()) / 100.0f;
                flanger->updateParameters();
                onChange();
            };
        } else if (auto* trem = dynamic_cast<TremoloEffect*>(effect.get())) {
            section->generalSlider = std::make_unique<EffectSlider>("Tremolo", 0.0f, 100.0f,
                trem->amount * 100.0f, "%", accent, 0);
            section->generalSlider->slider.onValueChange = [trem, onChange, &sl = section->generalSlider->slider]() {
                trem->amount = static_cast<float>(sl.getValue()) / 100.0f;
                trem->updateParameters();
                onChange();
            };
        } else if (auto* apan = dynamic_cast<AutoPanEffect*>(effect.get())) {
            section->generalSlider = std::make_unique<EffectSlider>("Auto-Pan", 0.0f, 100.0f,
                apan->amount * 100.0f, "%", accent, 0);
            section->generalSlider->slider.onValueChange = [apan, onChange, &sl = section->generalSlider->slider]() {
                apan->amount = static_cast<float>(sl.getValue()) / 100.0f;
                apan->updateParameters();
                onChange();
            };
        }

        if (section->generalSlider) {
            // Commit on release (mirror the per-parameter sliders): the general
            // slider is the primary control, but it only wired onValueChange -> the
            // ~190ms debounce. Dragging it then instantly closing the menu could lose
            // the commit, so the HQ render never baked the effect onto the clip and it
            // only existed as the live preview. onDragEnd now kicks the commit (and
            // onDragStart snapshots one undo step per gesture).
            section->generalSlider->slider.onDragStart = [this]() { beginFxGesture(); };
            section->generalSlider->slider.onDragEnd   = [this]() { commitEffectNow(); };
            contentComponent->addAndMakeVisible(section->generalSlider.get());
        }

        // Create detailed parameter sliders based on effect type
        if (auto* reverb = dynamic_cast<ReverbEffect*>(effect.get())) {
            auto addSlider = [&](const juce::String& name, float min, float max, float val,
                                  const juce::String& suffix, int dec, bool neg, auto setter) {
                auto s = std::make_unique<EffectSlider>(name, min, max, val, suffix, accent, dec, neg);
                s->slider.onValueChange = [reverb, onChange, setter, &sl = s->slider]() {
                    setter(reverb, static_cast<float>(sl.getValue()));
                    reverb->updateParameters();
                    onChange();
                };
                contentComponent->addAndMakeVisible(s.get());
                section->sliders.push_back(std::move(s));
            };
            addSlider("Pre-Delay", 0.0f, 100.0f, reverb->preDelayMs, "ms", 1, false,
                [](ReverbEffect* r, float v) { r->preDelayMs = v; });
            addSlider("Decay", 0.0f, 1.0f, reverb->decayTime, "", 2, false,
                [](ReverbEffect* r, float v) { r->decayTime = v; });
            addSlider("Diffusion", 0.0f, 1.0f, reverb->diffusion, "", 2, false,
                [](ReverbEffect* r, float v) { r->diffusion = v; });
            addSlider("High Damp", 0.0f, 1.0f, reverb->dampHigh, "", 2, false,
                [](ReverbEffect* r, float v) { r->dampHigh = v; });
            addSlider("Low Damp", 0.0f, 1.0f, reverb->dampLow, "", 2, false,
                [](ReverbEffect* r, float v) { r->dampLow = v; });
            addSlider("Modulation", 0.0f, 1.0f, reverb->modulation, "", 2, false,
                [](ReverbEffect* r, float v) { r->modulation = v; });
            addSlider("Wet Level", 0.0f, 1.0f, reverb->wetLevel, "", 2, false,
                [](ReverbEffect* r, float v) { r->wetLevel = v; });

        } else if (auto* delay = dynamic_cast<DelayEffect*>(effect.get())) {
            auto addSlider = [&](const juce::String& name, float min, float max, float val,
                                  const juce::String& suffix, int dec, bool neg, auto setter) {
                auto s = std::make_unique<EffectSlider>(name, min, max, val, suffix, accent, dec, neg);
                s->slider.onValueChange = [delay, onChange, setter, &sl = s->slider]() {
                    setter(delay, static_cast<float>(sl.getValue()));
                    delay->updateParameters();
                    onChange();
                };
                contentComponent->addAndMakeVisible(s.get());
                section->sliders.push_back(std::move(s));
            };
            addSlider("Delay Time", 0.0f, 2000.0f, delay->delayTimeMs, "ms", 0, false,
                [](DelayEffect* d, float v) { d->delayTimeMs = v; });
            addSlider("Feedback", 0.0f, 0.95f, delay->feedbackAmount, "", 2, false,
                [](DelayEffect* d, float v) { d->feedbackAmount = v; });
            addSlider("Mix", 0.0f, 1.0f, delay->mix, "", 2, false,
                [](DelayEffect* d, float v) { d->mix = v; });
            {
                auto s = std::make_unique<EffectSlider>("Filter", 200.0f, 12000.0f, delay->filterCutoff, "Hz", accent, 0, false);
                s->slider.setSkewFactorFromMidPoint(2000.0);
                s->slider.onValueChange = [delay, onChange, &sl = s->slider]() {
                    delay->filterCutoff = static_cast<float>(sl.getValue());
                    delay->updateParameters();
                    onChange();
                };
                contentComponent->addAndMakeVisible(s.get());
                section->sliders.push_back(std::move(s));
            }
            // (Mod Depth/Rate removed — pedalboard's Delay has no modulation.)

        } else if (auto* pitch = dynamic_cast<PitchShiftEffect*>(effect.get())) {
            {
                auto s = std::make_unique<EffectSlider>("Semitones", -24.0f, 24.0f, pitch->semitones, "st", accent, 0, true);
                s->slider.onValueChange = [pitch, onChange, &sl = s->slider]() {
                    pitch->semitones = static_cast<float>(sl.getValue());
                    pitch->updateParameters();
                    onChange();
                };
                contentComponent->addAndMakeVisible(s.get());
                section->sliders.push_back(std::move(s));
            }
            // (Formant removed — pedalboard's PitchShift has no formant control.)

        } else if (auto* comp = dynamic_cast<CompressorEffect*>(effect.get())) {
            auto addSlider = [&](const juce::String& name, float min, float max, float val,
                                  const juce::String& suffix, int dec, bool neg, auto setter) {
                auto s = std::make_unique<EffectSlider>(name, min, max, val, suffix, accent, dec, neg);
                s->slider.onValueChange = [comp, onChange, setter, &sl = s->slider]() {
                    setter(comp, static_cast<float>(sl.getValue()));
                    comp->updateParameters();
                    onChange();
                };
                contentComponent->addAndMakeVisible(s.get());
                section->sliders.push_back(std::move(s));
            };
            addSlider("Threshold", -60.0f, 0.0f, comp->threshold, "dB", 1, true,
                [](CompressorEffect* c, float v) { c->threshold = v; });
            addSlider("Ratio", 1.0f, 20.0f, comp->ratio, ":1", 1, false,
                [](CompressorEffect* c, float v) { c->ratio = v; });
            addSlider("Attack", 0.1f, 200.0f, comp->attack, "ms", 1, false,
                [](CompressorEffect* c, float v) { c->attack = v; });
            addSlider("Release", 10.0f, 2000.0f, comp->release, "ms", 0, false,
                [](CompressorEffect* c, float v) { c->release = v; });
            addSlider("Makeup", 0.0f, 30.0f, comp->makeupGain, "dB", 1, false,
                [](CompressorEffect* c, float v) { c->makeupGain = v; });
            addSlider("Mix", 0.0f, 1.0f, comp->mix, "", 2, false,
                [](CompressorEffect* c, float v) { c->mix = v; });

        } else if (auto* eq = dynamic_cast<EqualizerEffect*>(effect.get())) {
            auto addSlider = [&](const juce::String& name, float min, float max, float val,
                                  const juce::String& suffix, int dec, bool neg, auto setter,
                                  float skewMid = 0.0f) {
                auto s = std::make_unique<EffectSlider>(name, min, max, val, suffix, accent, dec, neg);
                if (skewMid > 0.0f) s->slider.setSkewFactorFromMidPoint(skewMid);
                s->slider.onValueChange = [eq, onChange, setter, &sl = s->slider]() {
                    setter(eq, static_cast<float>(sl.getValue()));
                    eq->updateParameters();
                    onChange();
                };
                contentComponent->addAndMakeVisible(s.get());
                section->sliders.push_back(std::move(s));
            };
            // A Frequency/Q knob is a modifier — it only does anything once its band has
            // gain. So when one is moved with its band still flat (~0 dB), engage that
            // band at a modest +6 dB (one-time) so sweeping the knob visibly moves a bump
            // across the waveform. Gains keep setting gain directly.
            addSlider("Low Gain", -12.0f, 12.0f, eq->lowGain, "dB", 1, true,
                [](EqualizerEffect* e, float v) { e->lowGain = v; });
            addSlider("Low Freq", 20.0f, 500.0f, eq->lowFreq, "Hz", 0, false,
                [](EqualizerEffect* e, float v) { e->lowFreq = v; if (std::abs(e->lowGain) < 0.1f) e->lowGain = 6.0f; }, 100.0f);
            addSlider("Mid Gain", -12.0f, 12.0f, eq->midGain, "dB", 1, true,
                [](EqualizerEffect* e, float v) { e->midGain = v; });
            addSlider("Mid Freq", 200.0f, 8000.0f, eq->midFreq, "Hz", 0, false,
                [](EqualizerEffect* e, float v) { e->midFreq = v; if (std::abs(e->midGain) < 0.1f) e->midGain = 6.0f; }, 1000.0f);
            addSlider("Mid Q", 0.1f, 10.0f, eq->midQ, "", 2, false,
                [](EqualizerEffect* e, float v) { e->midQ = v; if (std::abs(e->midGain) < 0.1f) e->midGain = 6.0f; }, 1.0f);
            addSlider("High Gain", -12.0f, 12.0f, eq->highGain, "dB", 1, true,
                [](EqualizerEffect* e, float v) { e->highGain = v; });
            addSlider("High Freq", 2000.0f, 20000.0f, eq->highFreq, "Hz", 0, false,
                [](EqualizerEffect* e, float v) { e->highFreq = v; if (std::abs(e->highGain) < 0.1f) e->highGain = 6.0f; }, 8000.0f);
            addSlider("Output", -12.0f, 12.0f, eq->outputGain, "dB", 1, true,
                [](EqualizerEffect* e, float v) { e->outputGain = v; });

        } else if (auto* chorus = dynamic_cast<ChorusEffect*>(effect.get())) {
            auto addSlider = [&](const juce::String& name, float min, float max, float val,
                                  const juce::String& suffix, int dec, bool neg, auto setter) {
                auto s = std::make_unique<EffectSlider>(name, min, max, val, suffix, accent, dec, neg);
                s->slider.onValueChange = [chorus, onChange, setter, &sl = s->slider]() {
                    setter(chorus, static_cast<float>(sl.getValue()));
                    chorus->updateParameters();
                    onChange();
                };
                contentComponent->addAndMakeVisible(s.get());
                section->sliders.push_back(std::move(s));
            };
            addSlider("Rate", 0.1f, 10.0f, chorus->rate, "Hz", 2, false,
                [](ChorusEffect* c, float v) { c->rate = v; });
            addSlider("Depth", 0.0f, 1.0f, chorus->depth, "", 2, false,
                [](ChorusEffect* c, float v) { c->depth = v; });
            addSlider("Mix", 0.0f, 1.0f, chorus->mix, "", 2, false,
                [](ChorusEffect* c, float v) { c->mix = v; });
            addSlider("Feedback", -1.0f, 1.0f, chorus->feedback, "", 2, true,
                [](ChorusEffect* c, float v) { c->feedback = v; });
            addSlider("Delay", 1.0f, 30.0f, chorus->centreDelay, "ms", 1, false,
                [](ChorusEffect* c, float v) { c->centreDelay = v; });

        } else if (auto* dist = dynamic_cast<DistortionEffect*>(effect.get())) {
            auto addSlider = [&](const juce::String& name, float min, float max, float val,
                                  const juce::String& suffix, int dec, bool neg, auto setter,
                                  float skewMid = 0.0f) {
                auto s = std::make_unique<EffectSlider>(name, min, max, val, suffix, accent, dec, neg);
                if (skewMid > 0.0f) s->slider.setSkewFactorFromMidPoint(skewMid);
                s->slider.onValueChange = [dist, onChange, setter, &sl = s->slider]() {
                    setter(dist, static_cast<float>(sl.getValue()));
                    dist->updateParameters();
                    onChange();
                };
                contentComponent->addAndMakeVisible(s.get());
                section->sliders.push_back(std::move(s));
            };
            addSlider("Drive", 0.0f, 1.0f, dist->drive, "", 2, false,
                [](DistortionEffect* d, float v) { d->drive = v; });
            addSlider("Tone", 200.0f, 12000.0f, dist->tone, "Hz", 0, false,
                [](DistortionEffect* d, float v) { d->tone = v; }, 2000.0f);
            addSlider("Mix", 0.0f, 1.0f, dist->mix, "", 2, false,
                [](DistortionEffect* d, float v) { d->mix = v; });
            addSlider("Type", 0.0f, 2.0f, static_cast<float>(dist->distortionType), "", 0, false,
                [](DistortionEffect* d, float v) { d->distortionType = static_cast<int>(std::round(v)); });
            // Discrete: snap to whole types (0 soft / 1 hard / 2 tape) so the slider
            // switches cleanly across its whole travel and the shown number matches.
            section->sliders.back()->slider.setRange(0.0, 2.0, 1.0);

        } else if (auto* filter = dynamic_cast<FilterEffect*>(effect.get())) {
            auto addSlider = [&](const juce::String& name, float min, float max, float val,
                                  const juce::String& suffix, int dec, bool neg, auto setter,
                                  float skewMid = 0.0f) {
                auto s = std::make_unique<EffectSlider>(name, min, max, val, suffix, accent, dec, neg);
                if (skewMid > 0.0f) s->slider.setSkewFactorFromMidPoint(skewMid);
                s->slider.onValueChange = [filter, onChange, setter, &sl = s->slider]() {
                    setter(filter, static_cast<float>(sl.getValue()));
                    filter->updateParameters();
                    onChange();
                };
                contentComponent->addAndMakeVisible(s.get());
                section->sliders.push_back(std::move(s));
            };
            addSlider("Cutoff", 20.0f, 20000.0f, filter->cutoff, "Hz", 0, false,
                [](FilterEffect* f, float v) { f->cutoff = v; }, 1000.0f);
            addSlider("Resonance", 0.0f, 1.0f, filter->resonance, "", 2, false,
                [](FilterEffect* f, float v) { f->resonance = v; });
            addSlider("Mix", 0.0f, 1.0f, filter->mix, "", 2, false,
                [](FilterEffect* f, float v) { f->mix = v; });
            addSlider("Type", 0.0f, 3.0f, static_cast<float>(filter->filterType), "", 0, false,
                [](FilterEffect* f, float v) { f->filterType = static_cast<int>(std::round(v)); });
            // Discrete: snap to whole modes (LP12 / HP12 / BP12 / LP24).
            section->sliders.back()->slider.setRange(0.0, 3.0, 1.0);

        } else if (auto* limiter = dynamic_cast<LimiterEffect*>(effect.get())) {
            auto addSlider = [&](const juce::String& name, float min, float max, float val,
                                  const juce::String& suffix, int dec, bool neg, auto setter) {
                auto s = std::make_unique<EffectSlider>(name, min, max, val, suffix, accent, dec, neg);
                s->slider.onValueChange = [limiter, onChange, setter, &sl = s->slider]() {
                    setter(limiter, static_cast<float>(sl.getValue()));
                    limiter->updateParameters();
                    onChange();
                };
                contentComponent->addAndMakeVisible(s.get());
                section->sliders.push_back(std::move(s));
            };
            addSlider("Threshold", -30.0f, 0.0f, limiter->threshold, "dB", 1, true,
                [](LimiterEffect* l, float v) { l->threshold = v; });
            addSlider("Release", 10.0f, 1000.0f, limiter->release, "ms", 0, false,
                [](LimiterEffect* l, float v) { l->release = v; });
            addSlider("Ceiling", -6.0f, 0.0f, limiter->ceiling, "dB", 1, true,
                [](LimiterEffect* l, float v) { l->ceiling = v; });

        } else if (auto* gate = dynamic_cast<NoiseGateEffect*>(effect.get())) {
            auto addSlider = [&](const juce::String& name, float min, float max, float val,
                                  const juce::String& suffix, int dec, bool neg, auto setter) {
                auto s = std::make_unique<EffectSlider>(name, min, max, val, suffix, accent, dec, neg);
                s->slider.onValueChange = [gate, onChange, setter, &sl = s->slider]() {
                    setter(gate, static_cast<float>(sl.getValue()));
                    gate->updateParameters();
                    onChange();
                };
                contentComponent->addAndMakeVisible(s.get());
                section->sliders.push_back(std::move(s));
            };
            addSlider("Threshold", -80.0f, 0.0f, gate->threshold, "dB", 1, true,
                [](NoiseGateEffect* g, float v) { g->threshold = v; });
            addSlider("Attack", 0.1f, 50.0f, gate->attack, "ms", 1, false,
                [](NoiseGateEffect* g, float v) { g->attack = v; });
            addSlider("Release", 10.0f, 500.0f, gate->release, "ms", 0, false,
                [](NoiseGateEffect* g, float v) { g->release = v; });
            addSlider("Range", 1.0f, 100.0f, gate->range, "", 1, false,
                [](NoiseGateEffect* g, float v) { g->range = v; });

        } else if (auto* phaser = dynamic_cast<PhaserEffect*>(effect.get())) {
            auto addSlider = [&](const juce::String& name, float min, float max, float val,
                                  const juce::String& suffix, int dec, bool neg, auto setter) {
                auto s = std::make_unique<EffectSlider>(name, min, max, val, suffix, accent, dec, neg);
                s->slider.onValueChange = [phaser, onChange, setter, &sl = s->slider]() {
                    setter(phaser, static_cast<float>(sl.getValue()));
                    phaser->updateParameters();
                    onChange();
                };
                contentComponent->addAndMakeVisible(s.get());
                section->sliders.push_back(std::move(s));
            };
            addSlider("Amount", 0.0f, 1.0f, phaser->amount, "", 2, false,
                [](PhaserEffect* p, float v) { p->amount = v; });
            addSlider("Rate", 0.05f, 8.0f, phaser->rate, "Hz", 2, false,
                [](PhaserEffect* p, float v) { p->rate = v; });

        } else if (auto* lofi = dynamic_cast<LoFiEffect*>(effect.get())) {
            auto addSlider = [&](const juce::String& name, float min, float max, float val,
                                  const juce::String& suffix, int dec, bool neg, auto setter) {
                auto s = std::make_unique<EffectSlider>(name, min, max, val, suffix, accent, dec, neg);
                s->slider.onValueChange = [lofi, onChange, setter, &sl = s->slider]() {
                    setter(lofi, static_cast<float>(sl.getValue()));
                    lofi->updateParameters();
                    onChange();
                };
                contentComponent->addAndMakeVisible(s.get());
                section->sliders.push_back(std::move(s));
            };
            addSlider("Amount", 0.0f, 1.0f, lofi->amount, "", 2, false,
                [](LoFiEffect* l, float v) { l->amount = v; });
            addSlider("Tone", 1000.0f, 12000.0f, lofi->tone, "Hz", 0, false,
                [](LoFiEffect* l, float v) { l->tone = v; });

        } else if (auto* tape = dynamic_cast<TapeEffect*>(effect.get())) {
            auto addSlider = [&](const juce::String& name, float min, float max, float val,
                                  const juce::String& suffix, int dec, bool neg, auto setter) {
                auto s = std::make_unique<EffectSlider>(name, min, max, val, suffix, accent, dec, neg);
                s->slider.onValueChange = [tape, onChange, setter, &sl = s->slider]() {
                    setter(tape, static_cast<float>(sl.getValue()));
                    tape->updateParameters();
                    onChange();
                };
                contentComponent->addAndMakeVisible(s.get());
                section->sliders.push_back(std::move(s));
            };
            addSlider("Amount", 0.0f, 1.0f, tape->amount, "", 2, false,
                [](TapeEffect* tp, float v) { tp->amount = v; });
            addSlider("Wobble", 0.0f, 1.0f, tape->wobble, "", 2, false,
                [](TapeEffect* tp, float v) { tp->wobble = v; });

        } else if (auto* tele = dynamic_cast<TelephoneEffect*>(effect.get())) {
            auto addSlider = [&](const juce::String& name, float min, float max, float val,
                                  const juce::String& suffix, int dec, bool neg, auto setter) {
                auto s = std::make_unique<EffectSlider>(name, min, max, val, suffix, accent, dec, neg);
                s->slider.onValueChange = [tele, onChange, setter, &sl = s->slider]() {
                    setter(tele, static_cast<float>(sl.getValue()));
                    tele->updateParameters();
                    onChange();
                };
                contentComponent->addAndMakeVisible(s.get());
                section->sliders.push_back(std::move(s));
            };
            addSlider("Amount", 0.0f, 1.0f, tele->amount, "", 2, false,
                [](TelephoneEffect* te, float v) { te->amount = v; });
            addSlider("Drive", 0.0f, 1.0f, tele->drive, "", 2, false,
                [](TelephoneEffect* te, float v) { te->drive = v; });

        } else if (auto* flanger = dynamic_cast<FlangerEffect*>(effect.get())) {
            auto addSlider = [&](const juce::String& name, float min, float max, float val,
                                  const juce::String& suffix, int dec, bool neg, auto setter) {
                auto s = std::make_unique<EffectSlider>(name, min, max, val, suffix, accent, dec, neg);
                s->slider.onValueChange = [flanger, onChange, setter, &sl = s->slider]() {
                    setter(flanger, static_cast<float>(sl.getValue()));
                    flanger->updateParameters();
                    onChange();
                };
                contentComponent->addAndMakeVisible(s.get());
                section->sliders.push_back(std::move(s));
            };
            addSlider("Amount", 0.0f, 1.0f, flanger->amount, "", 2, false,
                [](FlangerEffect* f, float v) { f->amount = v; });
            addSlider("Rate", 0.05f, 4.0f, flanger->rate, "Hz", 2, false,
                [](FlangerEffect* f, float v) { f->rate = v; });

        } else if (auto* trem = dynamic_cast<TremoloEffect*>(effect.get())) {
            auto addSlider = [&](const juce::String& name, float min, float max, float val,
                                  const juce::String& suffix, int dec, bool neg, auto setter) {
                auto s = std::make_unique<EffectSlider>(name, min, max, val, suffix, accent, dec, neg);
                s->slider.onValueChange = [trem, onChange, setter, &sl = s->slider]() {
                    setter(trem, static_cast<float>(sl.getValue()));
                    trem->updateParameters();
                    onChange();
                };
                contentComponent->addAndMakeVisible(s.get());
                section->sliders.push_back(std::move(s));
            };
            addSlider("Amount", 0.0f, 1.0f, trem->amount, "", 2, false,
                [](TremoloEffect* tr, float v) { tr->amount = v; });
            addSlider("Rate", 0.1f, 14.0f, trem->rate, "Hz", 2, false,
                [](TremoloEffect* tr, float v) { tr->rate = v; });

        } else if (auto* apan = dynamic_cast<AutoPanEffect*>(effect.get())) {
            auto addSlider = [&](const juce::String& name, float min, float max, float val,
                                  const juce::String& suffix, int dec, bool neg, auto setter) {
                auto s = std::make_unique<EffectSlider>(name, min, max, val, suffix, accent, dec, neg);
                s->slider.onValueChange = [apan, onChange, setter, &sl = s->slider]() {
                    setter(apan, static_cast<float>(sl.getValue()));
                    apan->updateParameters();
                    onChange();
                };
                contentComponent->addAndMakeVisible(s.get());
                section->sliders.push_back(std::move(s));
            };
            addSlider("Amount", 0.0f, 1.0f, apan->amount, "", 2, false,
                [](AutoPanEffect* a, float v) { a->amount = v; });
            addSlider("Rate", 0.05f, 8.0f, apan->rate, "Hz", 2, false,
                [](AutoPanEffect* a, float v) { a->rate = v; });
        }

        // Start collapsed: hide detailed sliders, show general slider
        for (auto& s : section->sliders) {
            s->setVisible(false);
        }

        // Auto-engage opt-out: the general slider engages via its own macro, and the
        // amount/gate sub-slider is the off switch — neither should auto-engage. Every
        // OTHER sub-slider auto-engages its effect when touched (see wireFx). amountIdx
        // is the gate slider's index in section->sliders (matches the addSlider order).
        if (section->generalSlider) section->generalSlider->autoEngages = false;
        {
            int amountIdx = -1;
            auto* fx = section->effect.get();
            if      (dynamic_cast<ReverbEffect*>(fx))     amountIdx = 6; // Wet Level
            else if (dynamic_cast<DelayEffect*>(fx))      amountIdx = 2; // Mix
            else if (dynamic_cast<CompressorEffect*>(fx)) amountIdx = 5; // Mix
            else if (dynamic_cast<ChorusEffect*>(fx))     amountIdx = 2; // Mix
            else if (dynamic_cast<DistortionEffect*>(fx)) amountIdx = 2; // Mix
            else if (dynamic_cast<FilterEffect*>(fx))     amountIdx = 2; // Mix
            else if (dynamic_cast<LimiterEffect*>(fx))    amountIdx = 0; // Threshold
            else if (dynamic_cast<NoiseGateEffect*>(fx))  amountIdx = 0; // Threshold
            else if (dynamic_cast<PhaserEffect*>(fx) || dynamic_cast<LoFiEffect*>(fx)
                  || dynamic_cast<TapeEffect*>(fx) || dynamic_cast<TelephoneEffect*>(fx)
                  || dynamic_cast<FlangerEffect*>(fx) || dynamic_cast<TremoloEffect*>(fx)
                  || dynamic_cast<AutoPanEffect*>(fx)) amountIdx = 0; // Amount
            if (amountIdx >= 0 && amountIdx < static_cast<int>(section->sliders.size()))
                section->sliders[(size_t)amountIdx]->autoEngages = false;
        }

        sections.push_back(std::move(section));
    }

    // Apply the effect the instant a slider is released (drag-end), so the clip
    // re-renders on release rather than waiting for the debounce / menu close.
    // onValueChange (above) keeps doing the cheap live param update + debounce
    // fallback for value-box/keyboard edits.
    // Undo: snapshot the pre-edit state once per gesture. A slider drag snapshots at
    // onDragStart (before the first onValueChange tick mutates the param); a typed
    // value-box commit snapshots via onBeforeValueBoxEdit (before setValue applies).
    // commitEffectNow (drag-end + debounce timer) closes the gesture.
    auto wireFx = [this](EffectSlider& es, EffectSection* sec) {
        EffectSlider* esp = &es;
        auto onInteract = [this, esp, sec]() {
            beginFxGesture();
            // Auto-engage: touching a "character" sub-slider on an off effect brings its
            // amount/wet/mix up to an audible default so the change registers immediately
            // (like the EQ bands). The amount slider + general slider opt out
            // (autoEngages=false) so they never fight an explicit off/level edit.
            if (esp->autoEngages && sec && sec->effect && !sec->effect->isActive()) {
                sec->effect->ensureEngaged();
                sec->effect->updateParameters();
                syncCurrentClipEnabled();             // enabled now reflects the engaged state
                syncSectionControlsFromParams(*sec);  // amount + general sliders catch up
            }
        };
        es.slider.onDragStart = onInteract;
        es.slider.onDragEnd   = [this]() { commitEffectNow(); };
        es.setOnBeforeValueBoxEdit(onInteract);
    };
    for (auto& section : sections) {
        if (section->generalSlider) wireFx(*section->generalSlider, section.get());
        for (auto& s : section->sliders) wireFx(*s, section.get());
    }

    // Update content size and layout
    int contentHeight = calculateContentHeight();
    contentComponent->setSize(PANEL_WIDTH - 4, contentHeight); // -4 for scrollbar space
    resized();
}
