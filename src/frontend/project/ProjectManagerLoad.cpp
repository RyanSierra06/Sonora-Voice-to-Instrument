#include "project/ProjectManager.h"
#include "editor/core/MainComponent.h"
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
#include "fx/CppFxChain.h"
#include <algorithm>
#include <limits>
#include <cstring>
#include <mutex>
#include <unordered_map>

bool ProjectManager::loadProjectMetadataOnly(const Project& project,
                                              std::vector<TrackInfo>& outTracks,
                                              int& outPlayheadPosition,
                                              float& outBpm,
                                              int& outTimeSignatureNum,
                                              int& outTimeSignatureDenom) {
    if (!project.projectFile.existsAsFile()) {
        return false;
    }

    juce::String json = project.projectFile.loadFileAsString();
    juce::var projectVar = juce::JSON::parse(json);

    if (!projectVar.isObject()) {
        return false;
    }

    outTracks.clear();

    if (projectVar.hasProperty("playheadPosition")) {
        outPlayheadPosition = static_cast<int>(projectVar["playheadPosition"]);
    }
    if (projectVar.hasProperty("bpm")) {
        outBpm = static_cast<float>(projectVar["bpm"]);
    }
    if (projectVar.hasProperty("timeSignatureNum")) {
        outTimeSignatureNum = static_cast<int>(projectVar["timeSignatureNum"]);
    }
    if (projectVar.hasProperty("timeSignatureDenom")) {
        outTimeSignatureDenom = static_cast<int>(projectVar["timeSignatureDenom"]);
    }

    juce::var tracksVar = projectVar["tracks"];
    if (tracksVar.isArray()) {
        for (int i = 0; i < tracksVar.size(); i++) {
            juce::var trackVar = tracksVar[i];

            TrackInfo track;
            track.name = trackVar["name"].toString().toStdString();
            track.muted = static_cast<bool>(trackVar["muted"]);
            track.solo = static_cast<bool>(trackVar["solo"]);
            track.volume = static_cast<float>(trackVar["volume"]);
            if (trackVar.hasProperty("instrumentName")) {
                track.instrumentName = trackVar["instrumentName"].toString().toStdString();
            }

            juce::var clipsVar = trackVar["clips"];
            if (clipsVar.isArray()) {
                for (int j = 0; j < clipsVar.size(); j++) {
                    juce::var clipVar = clipsVar[j];

                    AudioClip clip;
                    clip.clipId = makeClipId();
                    clip.startPosition = static_cast<int>(clipVar["startPosition"]);
                    clip.color = juce::Colour(static_cast<juce::uint32>(static_cast<int>(clipVar["color"])));

                    // originalStartPosition: prefer the saved value; fall back to
                    // startPosition for project files written before this field existed.
                    if (clipVar.hasProperty("originalStartPosition")) {
                        clip.originalStartPosition = static_cast<int>(clipVar["originalStartPosition"]);
                    } else {
                        clip.originalStartPosition = clip.startPosition;
                    }

                    // Stash audio refs - actual read/decode happens off the message
                    // thread via decodeClipAudio. clip.data stays empty for now.
                    clip.audioFileId = clipVar.getProperty("audioFileId", "").toString().toStdString();
                    clip.pendingSampleCount = static_cast<int>(clipVar["sampleCount"]);

                    const juce::File audioDir = project.projectFolder.getChildFile("audio");
                    const juce::File binMain = clip.audioFileId.empty()
                        ? juce::File()
                        : audioDir.getChildFile(juce::String(clip.audioFileId) + ".f32");

                    if (binMain.existsAsFile() && binMain.getSize() > 0) {
                        // NEW binary-sidecar format: stash file paths for decodeClipAudio.
                        clip.pendingAudioFile = binMain;
                        if (clipVar.hasProperty("originalSampleCount")) {
                            clip.pendingOriginalSampleCount = static_cast<int>(clipVar.getProperty("originalSampleCount", 0));
                            clip.pendingDataSrcOffset = static_cast<int>(clipVar.getProperty("dataSrcOffset", 0));
                            const juce::File of = audioDir.getChildFile(juce::String(clip.audioFileId) + ".orig.f32");
                            if (of.existsAsFile() && of.getSize() > 0) clip.pendingOriginalFile = of;
                        }
                    } else {
                        // LEGACY base64 format (or missing binary): stash base64 strings.
                        clip.pendingAudioBase64 = clipVar["audioData"].toString();
                        if (clipVar.hasProperty("originalAudioData")) {
                            clip.pendingOriginalAudioBase64 = clipVar["originalAudioData"].toString();
                            clip.pendingOriginalSampleCount = static_cast<int>(clipVar.getProperty("originalSampleCount", 0));
                            clip.pendingDataSrcOffset = static_cast<int>(clipVar.getProperty("dataSrcOffset", 0));
                        }
                        // Oldest format: audioData was the FULL original plus
                        // visibleOffset/visibleLength (applied, clamped, in decodeClipAudio).
                        if (clipVar.hasProperty("visibleOffset")) {
                            clip.pendingVisibleOffset = static_cast<int>(clipVar["visibleOffset"]);
                        }
                        if (clipVar.hasProperty("visibleLength")) {
                            clip.pendingVisibleLength = static_cast<int>(clipVar["visibleLength"]);
                        }
                    }

                    // Restore volume envelope (crescendo/decrescendo).
                    if (clipVar.hasProperty("volumeEnvelope")) {
                        if (auto* arr = clipVar["volumeEnvelope"].getArray()) {
                            clip.volumeEnvelope.clear();
                            for (const auto& v : *arr) {
                                int o = static_cast<int>(v.getProperty("o", 0));
                                float gp = static_cast<float>(static_cast<double>(v.getProperty("g", 1.0)));
                                clip.volumeEnvelope.push_back({ o, gp });
                            }
                            std::sort(clip.volumeEnvelope.begin(), clip.volumeEnvelope.end(),
                                      [](const AudioClip::EnvelopePoint& a, const AudioClip::EnvelopePoint& b) {
                                          return a.sampleOffset < b.sampleOffset;
                                      });
                        }
                    }
                    if (clipVar.hasProperty("volumeEnvelopeEnabled")) {
                        clip.volumeEnvelopeEnabled = static_cast<bool>(clipVar["volumeEnvelopeEnabled"]);
                    }

                    // Restore fades. New projects store absolute base anchors; OLD projects stored
                    // visible edge lengths -> rebuild the anchors in applyPendingClipAudio once data is set.
                    if (clipVar.hasProperty("fadeInStartBase")) {
                        clip.fadeInStartBase  = static_cast<int>(clipVar["fadeInStartBase"]);
                        clip.fadeInEndBase    = static_cast<int>(clipVar["fadeInEndBase"]);
                        clip.fadeOutStartBase = static_cast<int>(clipVar["fadeOutStartBase"]);
                        clip.fadeOutEndBase   = static_cast<int>(clipVar["fadeOutEndBase"]);
                        clip.fadeAnchorsLoaded = true;
                    } else {
                        clip.fadeAnchorsLoaded = false;   // legacy: rebuild from fadeInSamples once data is ready
                    }
                    if (clipVar.hasProperty("fadeInSamples"))
                        clip.fadeInSamples = static_cast<int>(clipVar["fadeInSamples"]);
                    if (clipVar.hasProperty("fadeOutSamples"))
                        clip.fadeOutSamples = static_cast<int>(clipVar["fadeOutSamples"]);
                    if (clipVar.hasProperty("fadeInOffset"))
                        clip.fadeInOffset = static_cast<int>(clipVar["fadeInOffset"]);
                    if (clipVar.hasProperty("fadeOutOffset"))
                        clip.fadeOutOffset = static_cast<int>(clipVar["fadeOutOffset"]);
                    if (clipVar.hasProperty("fadeInRigid"))
                        clip.fadeInRigid = static_cast<bool>(clipVar["fadeInRigid"]);
                    if (clipVar.hasProperty("fadeOutRigid"))
                        clip.fadeOutRigid = static_cast<bool>(clipVar["fadeOutRigid"]);
                    if (clipVar.hasProperty("fadeInCurve"))
                        clip.fadeInCurve = static_cast<float>(static_cast<double>(clipVar["fadeInCurve"]));
                    if (clipVar.hasProperty("fadeOutCurve"))
                        clip.fadeOutCurve = static_cast<float>(static_cast<double>(clipVar["fadeOutCurve"]));
                    if (clipVar.hasProperty("fadeInTopGain"))
                        clip.fadeInTopGain = static_cast<float>(static_cast<double>(clipVar["fadeInTopGain"]));
                    if (clipVar.hasProperty("fadeOutTopGain"))
                        clip.fadeOutTopGain = static_cast<float>(static_cast<double>(clipVar["fadeOutTopGain"]));
                    const bool hasMid = clipVar.hasProperty("fadeInMidBase");
                    if (hasMid) {
                        clip.fadeInMidBase  = static_cast<int>(clipVar["fadeInMidBase"]);
                        clip.fadeInMidGain  = static_cast<float>(static_cast<double>(clipVar["fadeInMidGain"]));
                        clip.fadeOutMidBase = static_cast<int>(clipVar["fadeOutMidBase"]);
                        clip.fadeOutMidGain = static_cast<float>(static_cast<double>(clipVar["fadeOutMidGain"]));
                    }
                    clip.migrateLegacyRigidFade();   // fold any retired rigid offset into the legacy length
                    // Anchors load directly (absolute); if the mid is absent (intermediate format), derive
                    // it from the legacy curve now. Pure-legacy clips rebuild + migrate in applyPendingClipAudio.
                    if (clip.fadeAnchorsLoaded && !hasMid) clip.migrateFadeCurveToMid();

                    // Restore the per-note editor's note list.
                    if (clipVar.hasProperty("detectedNotes")) {
                        if (auto* arr = clipVar["detectedNotes"].getArray()) {
                            clip.detectedNotes.clear();
                            for (const auto& v : *arr) {
                                AudioClip::DetectedNote n;
                                n.startOffset = static_cast<int>(v.getProperty("s", 0));
                                n.endOffset = static_cast<int>(v.getProperty("e", 0));
                                n.midiPitch = static_cast<int>(v.getProperty("p", 60));
                                n.velocity = static_cast<int>(v.getProperty("v", 90));
                                n.detectedPitch = static_cast<int>(v.getProperty("dp", n.midiPitch));
                                n.rawPitch = static_cast<int>(v.getProperty("rp", n.detectedPitch));
                                n.edited = static_cast<bool>(v.getProperty("ed", false));
                                clip.detectedNotes.push_back(n);
                            }
                            std::sort(clip.detectedNotes.begin(), clip.detectedNotes.end(),
                                      [](const AudioClip::DetectedNote& a, const AudioClip::DetectedNote& b) {
                                          return a.startOffset < b.startOffset;
                                      });
                        }
                    }
                    if (clipVar.hasProperty("nos"))
                        clip.noteOctaveShift = static_cast<int>(clipVar["nos"]);
                    if (clipVar.hasProperty("nss"))
                        clip.noteSemitoneShift = static_cast<int>(clipVar["nss"]);
                    if (clipVar.hasProperty("playbackSpeed")) {
                        clip.playbackSpeed = static_cast<float>(static_cast<double>(clipVar["playbackSpeed"]));
                    }
                    {
                        bool hasTempo = false;
                        if (clipVar.hasProperty("baseTempo")) {
                            clip.baseTempo = static_cast<float>(static_cast<double>(clipVar["baseTempo"]));
                            hasTempo = true;
                        }
                        if (clipVar.hasProperty("clipTempo")) {
                            clip.clipTempo = static_cast<float>(static_cast<double>(clipVar["clipTempo"]));
                            hasTempo = true;
                        }
                        if (hasTempo) clip.applyTempoToSpeed();
                    }

                    if (clipVar.hasProperty("effects")) {
                        juce::var effectsVar = clipVar["effects"];
                        if (effectsVar.isArray()) {
                            for (int e = 0; e < effectsVar.size(); e++) {
                                juce::var effectVar = effectsVar[e];
                                juce::String effectType = effectVar["type"].toString();
                                juce::String effectState = effectVar["state"].toString();

                                // Compressor/Limiter/Noise Gate were removed from the menu;
                                // any in old saves fall through to nullptr and are dropped.
                                std::shared_ptr<AudioEffect> effect;
                                if (effectType == "Reverb") {
                                    effect = std::make_shared<ReverbEffect>();
                                } else if (effectType == "Delay") {
                                    effect = std::make_shared<DelayEffect>();
                                } else if (effectType == "Pitch" || effectType == "Pitch Shift"
                                           || effectType == "Key Change") {
                                    // Legacy names kept for backward-compat with older saves
                                    effect = std::make_shared<PitchShiftEffect>();
                                } else if (effectType == "Equalizer") {
                                    effect = std::make_shared<EqualizerEffect>();
                                } else if (effectType == "Chorus") {
                                    effect = std::make_shared<ChorusEffect>();
                                } else if (effectType == "Distortion") {
                                    effect = std::make_shared<DistortionEffect>();
                                } else if (effectType == "Filter") {
                                    effect = std::make_shared<FilterEffect>();
                                } else if (effectType == "Phaser") {
                                    effect = std::make_shared<PhaserEffect>();
                                } else if (effectType == "Tremolo") {
                                    effect = std::make_shared<TremoloEffect>();
                                }

                                if (effect) {
                                    auto effectXml = juce::XmlDocument::parse(effectState);
                                    if (effectXml) {
                                        effect->loadState(effectXml.get());
                                    }
                                    if (effectVar.hasProperty("enabled")) {
                                        effect->enabled = static_cast<bool>(effectVar["enabled"]);
                                    }
                                    clip.effects.push_back(std::move(effect));
                                }
                            }
                        }
                    }

                    // Stash instrument cache ref (binary file or legacy base64).
                    if (clipVar.hasProperty("convertedInstrument")) {
                        clip.pendingInstrumentSampleCount = static_cast<int>(clipVar.getProperty("instrumentSampleCount", 0));
                        clip.pendingConvertedInstrument = clipVar["convertedInstrument"].toString();
                        const juce::File audioDir = project.projectFolder.getChildFile("audio");
                        const juce::File instFile = clip.audioFileId.empty()
                            ? juce::File()
                            : audioDir.getChildFile(juce::String(clip.audioFileId) + ".inst.f32");
                        if (instFile.existsAsFile() && instFile.getSize() > 0) {
                            clip.pendingInstrumentFile = instFile;
                        } else if (clipVar.hasProperty("instrumentData")) {
                            clip.pendingInstrumentBase64 = clipVar["instrumentData"].toString();
                        }
                    }

                    // Stash the rendered wet effect audio so the clip loads
                    // fully-effected (decodeClipAudio reads the .fxl/.fxr files).
                    if (clipVar.hasProperty("fxRenderedKey") && !clip.audioFileId.empty()) {
                        const juce::File audioDir = project.projectFolder.getChildFile("audio");
                        const juce::File fxl = audioDir.getChildFile(juce::String(clip.audioFileId) + ".fxl.f32");
                        const juce::File fxr = audioDir.getChildFile(juce::String(clip.audioFileId) + ".fxr.f32");
                        if (fxl.existsAsFile() && fxl.getSize() > 0
                            && fxr.existsAsFile() && fxr.getSize() > 0) {
                            clip.pendingFxLeftFile = fxl;
                            clip.pendingFxRightFile = fxr;
                            clip.pendingFxSampleCount = static_cast<int>(clipVar.getProperty("fxSampleCount", 0));
                            clip.pendingFxRenderedKey = static_cast<uint64_t>(
                                clipVar["fxRenderedKey"].toString().getLargeIntValue());
                        }
                    }

                    // Stash the FULL-TAKE wet cache (.fxsl/.fxsr) so a trimmed/cut clip
                    // re-windows its steady-state wet on load with no heal render
                    // (decodeClipAudio validates the key against the real track source).
                    if (clipVar.hasProperty("fxSrcKey") && !clip.audioFileId.empty()) {
                        const juce::File audioDir = project.projectFolder.getChildFile("audio");
                        const juce::File fxsl = audioDir.getChildFile(juce::String(clip.audioFileId) + ".fxsl.f32");
                        const juce::File fxsr = audioDir.getChildFile(juce::String(clip.audioFileId) + ".fxsr.f32");
                        if (fxsl.existsAsFile() && fxsl.getSize() > 0
                            && fxsr.existsAsFile() && fxsr.getSize() > 0) {
                            clip.pendingFxSrcLeftFile = fxsl;
                            clip.pendingFxSrcRightFile = fxsr;
                            clip.pendingFxSrcSampleCount = static_cast<int>(clipVar.getProperty("fxSrcSampleCount", 0));
                            clip.pendingFxSrcKey = static_cast<uint64_t>(
                                clipVar["fxSrcKey"].toString().getLargeIntValue());
                        }
                    }

                    // Stash the cached time-stretch buffer (.spd.f32) so a stretched
                    // clip restores the exact playback buffer its wet was keyed on.
                    if (clipVar.hasProperty("spdSampleCount") && !clip.audioFileId.empty()) {
                        const juce::File audioDir = project.projectFolder.getChildFile("audio");
                        const juce::File spd = audioDir.getChildFile(juce::String(clip.audioFileId) + ".spd.f32");
                        if (spd.existsAsFile() && spd.getSize() > 0) {
                            clip.pendingSpeedFile = spd;
                            clip.pendingSpeedSampleCount = static_cast<int>(clipVar.getProperty("spdSampleCount", 0));
                            clip.pendingSpeedIsHQ = static_cast<bool>(clipVar.getProperty("speedIsHQ", false));
                        }
                    }

                    // Per-clip key (auto-tune) state — plain values, applied directly.
                    if (clipVar.hasProperty("clipKeyRoot"))
                        clip.clipKeyRoot = static_cast<int>(clipVar["clipKeyRoot"]);
                    if (clipVar.hasProperty("clipScale"))
                        clip.clipScale = clipVar["clipScale"].toString();
                    if (clipVar.hasProperty("convertedKeyRoot"))
                        clip.convertedKeyRoot = static_cast<int>(clipVar["convertedKeyRoot"]);
                    if (clipVar.hasProperty("convertedScale"))
                        clip.convertedScale = clipVar["convertedScale"].toString();
                    if (clipVar.hasProperty("normalizeRequested"))
                        clip.normalizeRequested = static_cast<bool>(clipVar["normalizeRequested"]);
                    if (clipVar.hasProperty("isFxClip"))
                        clip.isFxClip = static_cast<bool>(clipVar["isFxClip"]);
                    if (clipVar.hasProperty("fxBaseKeyRoot"))
                        clip.fxBaseKeyRoot = static_cast<int>(clipVar["fxBaseKeyRoot"]);
                    if (clipVar.hasProperty("fxLabel"))
                        clip.fxLabel = clipVar["fxLabel"].toString().toStdString();

                    track.clips.push_back(std::move(clip));
                }
            }

            outTracks.push_back(std::move(track));
        }
    }

    return true;
}

bool ProjectManager::loadProjectData(const Project& project,
                                      std::vector<TrackInfo>& outTracks,
                                      int& outPlayheadPosition,
                                      float& outBpm,
                                      int& outTimeSignatureNum,
                                      int& outTimeSignatureDenom) {
    // Synchronous wrapper: load structure, then decode + finalize every clip inline
    // (decodeClipAudio also applies the "use cached instrument as clip.data"
    // promotion and restores the stretch/wet/display caches).
    if (!loadProjectMetadataOnly(project, outTracks, outPlayheadPosition,
                                  outBpm, outTimeSignatureNum, outTimeSignatureDenom)) {
        return false;
    }
    for (auto& track : outTracks) {
        for (auto& clip : track.clips) {
            decodeClipAudio(clip, track.instrumentName);
        }
    }
    return true;
}
