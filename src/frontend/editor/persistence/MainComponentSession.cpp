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

void MainComponent::saveSessionState() {
    juce::DynamicObject* session = new juce::DynamicObject();

    // Version for future compatibility
    session->setProperty("version", 1);
    session->setProperty("sampleRate", 44100);

    // Playhead position
    session->setProperty("playheadPosition", playheadPosition);

    // Selected track
    session->setProperty("selectedTrackIndex", selectedTrackIndex);

    // Scroll positions
    session->setProperty("horizontalScrollPosition", trackViewport.getViewPositionX());
    session->setProperty("verticalScrollPosition", trackViewport.getViewPositionY());

    // Window size (if resizable)
    session->setProperty("windowWidth", getWidth());
    session->setProperty("windowHeight", getHeight());

    // Full track data including audio clips (same format as project save)
    juce::Array<juce::var> trackArray;
    for (const auto& track : tracks) {
        juce::DynamicObject* trackObj = new juce::DynamicObject();
        trackObj->setProperty("name", juce::String(track.name));
        trackObj->setProperty("muted", track.muted);
        trackObj->setProperty("solo", track.solo);
        trackObj->setProperty("volume", static_cast<double>(track.volume));
        trackObj->setProperty("instrumentName", juce::String(track.instrumentName));

        // Save all clips with their audio data
        juce::Array<juce::var> clipArray;
        for (const auto& clip : track.clips) {
            juce::DynamicObject* clipObj = new juce::DynamicObject();
            clipObj->setProperty("startPosition", clip.startPosition);
            clipObj->setProperty("color", static_cast<int>(clip.color.getARGB()));

            // Always save the original voice data (so we can re-process on load)
            const auto& voiceData = clip.originalData.empty() ? clip.data : clip.originalData;
            juce::MemoryBlock audioBlock(voiceData.data(), voiceData.size() * sizeof(float));
            clipObj->setProperty("audioData", audioBlock.toBase64Encoding());
            clipObj->setProperty("sampleCount", static_cast<int>(voiceData.size()));

            // Save per-clip tempo (BPM time-stretch). playbackSpeed is derived
            // (clipTempo/baseTempo) and kept for back-compat. speedData is not saved.
            clipObj->setProperty("baseTempo", static_cast<double>(clip.baseTempo));
            clipObj->setProperty("clipTempo", static_cast<double>(clip.clipTempo));
            clipObj->setProperty("playbackSpeed", static_cast<double>(clip.playbackSpeed));

            // Save volume envelope (crescendo/decrescendo) so it survives session restore.
            {
                juce::Array<juce::var> envArray;
                for (const auto& p : clip.volumeEnvelope) {
                    juce::DynamicObject* pt = new juce::DynamicObject();
                    pt->setProperty("o", p.sampleOffset);
                    pt->setProperty("g", static_cast<double>(p.gain));
                    envArray.add(juce::var(pt));
                }
                clipObj->setProperty("volumeEnvelope", envArray);
                clipObj->setProperty("volumeEnvelopeEnabled", clip.volumeEnvelopeEnabled);
            }

            // Save fades. They're anchored in the ABSOLUTE base domain (like the volume envelope), so a
            // cut/trim re-windows them with no shift. fadeInSamples/fadeOutSamples are still written as
            // derived spans so an OLDER build can still show the fade; legacy rigid/offset stay 0/false.
            clipObj->setProperty("fadeInStartBase",  clip.fadeInStartBase);
            clipObj->setProperty("fadeInEndBase",    clip.fadeInEndBase);
            clipObj->setProperty("fadeOutStartBase", clip.fadeOutStartBase);
            clipObj->setProperty("fadeOutEndBase",   clip.fadeOutEndBase);
            clipObj->setProperty("fadeInMidBase",   clip.fadeInMidBase);
            clipObj->setProperty("fadeInMidGain",   clip.fadeInMidGain);
            clipObj->setProperty("fadeOutMidBase",  clip.fadeOutMidBase);
            clipObj->setProperty("fadeOutMidGain",  clip.fadeOutMidGain);
            clipObj->setProperty("fadeInCurve", clip.fadeInCurve);   // legacy/interop only (mid supersedes)
            clipObj->setProperty("fadeOutCurve", clip.fadeOutCurve);
            clipObj->setProperty("fadeInTopGain", clip.fadeInTopGain);
            clipObj->setProperty("fadeOutTopGain", clip.fadeOutTopGain);
            clipObj->setProperty("fadeInSamples", std::max(0, clip.fadeInEndBase - clip.fadeInStartBase));
            clipObj->setProperty("fadeOutSamples", std::max(0, clip.fadeOutEndBase - clip.fadeOutStartBase));
            clipObj->setProperty("fadeInOffset", 0);
            clipObj->setProperty("fadeOutOffset", 0);
            clipObj->setProperty("fadeInRigid", false);
            clipObj->setProperty("fadeOutRigid", false);

            clipArray.add(juce::var(clipObj));
        }
        trackObj->setProperty("clips", clipArray);
        trackArray.add(juce::var(trackObj));
    }
    session->setProperty("tracks", trackArray);

    // Write to file
    juce::var sessionVar(session);
    juce::String json = juce::JSON::toString(sessionVar);
    getSessionFile().replaceWithText(json);
}

void MainComponent::loadSessionState() {
    juce::File sessionFile = getSessionFile();
    if (!sessionFile.existsAsFile()) {
        return; // No session file yet, use defaults
    }

    juce::String json = sessionFile.loadFileAsString();
    juce::var sessionVar = juce::JSON::parse(json);

    if (!sessionVar.isObject()) {
        return; // Invalid session file
    }

    // Check if this session file has full track data (new format with clips)
    bool hasFullTrackData = sessionVar.hasProperty("tracks");

    if (hasFullTrackData) {
        // Load full track data including audio clips
        juce::var tracksVar = sessionVar["tracks"];
        if (tracksVar.isArray()) {
            // Clear existing tracks and rebuild from session
            tracks.clear();
            trackLanes.clear();
            trackControlPanels.clear();

            for (int i = 0; i < tracksVar.size(); i++) {
                juce::var trackVar = tracksVar[i];

                TrackInfo track;
                track.name = trackVar["name"].toString().toStdString();
                track.muted = static_cast<bool>(trackVar["muted"]);
                track.solo = static_cast<bool>(trackVar["solo"]);
                track.volume = static_cast<float>(static_cast<double>(trackVar["volume"]));
                if (trackVar.hasProperty("instrumentName")) {
                    track.instrumentName = trackVar["instrumentName"].toString().toStdString();
                }

                // Load clips with audio data
                juce::var clipsVar = trackVar["clips"];
                if (clipsVar.isArray()) {
                    for (int j = 0; j < clipsVar.size(); j++) {
                        juce::var clipVar = clipsVar[j];

                        AudioClip clip;
                        clip.clipId = makeClipId();  // fresh runtime id (not persisted)
                        clip.startPosition = static_cast<int>(clipVar["startPosition"]);
                        // Use the current accent color instead of saved color to stay consistent with settings
                        clip.color = customAccentColor;

                        // Decode audio data from base64
                        juce::String audioBase64 = clipVar["audioData"].toString();
                        int sampleCount = static_cast<int>(clipVar["sampleCount"]);

                        juce::MemoryBlock audioBlock;
                        if (audioBlock.fromBase64Encoding(audioBase64)) {
                            clip.data.resize(sampleCount);
                            memcpy(clip.data.data(), audioBlock.getData(),
                                   std::min(audioBlock.getSize(), static_cast<size_t>(sampleCount) * sizeof(float)));
                        }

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
                        if (clipVar.hasProperty("volumeEnvelopeEnabled"))
                            clip.volumeEnvelopeEnabled = static_cast<bool>(clipVar["volumeEnvelopeEnabled"]);

                        // Restore fades. New projects store absolute base anchors; OLD projects stored
                        // visible edge lengths (fadeInSamples...) -> rebuild the anchors below once data is set.
                        if (clipVar.hasProperty("fadeInStartBase")) {
                            clip.fadeInStartBase  = static_cast<int>(clipVar["fadeInStartBase"]);
                            clip.fadeInEndBase    = static_cast<int>(clipVar["fadeInEndBase"]);
                            clip.fadeOutStartBase = static_cast<int>(clipVar["fadeOutStartBase"]);
                            clip.fadeOutEndBase   = static_cast<int>(clipVar["fadeOutEndBase"]);
                            clip.fadeAnchorsLoaded = true;
                        } else {
                            clip.fadeAnchorsLoaded = false;   // legacy: rebuild from fadeInSamples below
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

                        // Set originalData to enable clip extension after loading
                        clip.originalData = clip.data;
                        clip.originalStartPosition = clip.startPosition;
                        // Data + dataSrcOffset are settled now: rebuild legacy fades into base anchors.
                        if (!clip.fadeAnchorsLoaded) clip.rebuildFadeAnchorsFromLegacy();
                        else if (!hasMid) clip.migrateFadeCurveToMid();   // anchors but no mid -> derive from the old curve

                        track.clips.push_back(clip);
                    }
                }

                tracks.push_back(track);
            }

            // If no tracks loaded, create default empty tracks
            if (tracks.empty()) {
                for (int i = 0; i < 7; i++) {
                    TrackInfo newTrack;
                    newTrack.name = "Track " + std::to_string(i + 1);
                    newTrack.muted = false;
                    newTrack.solo = false;
                    newTrack.volume = 1.0f;
                    tracks.push_back(newTrack);
                }
            }

            // Rebuild player with loaded tracks
            player.clearTracks();
            for (const auto& track : tracks) {
                auto rendered = track.renderToBuffer();
                if (!rendered.empty()) {
                    player.addTrack(rendered);
                }
            }

            // Re-process clips for tracks with instruments assigned
            for (size_t ti = 0; ti < tracks.size(); ti++) {
                if (tracks[ti].instrumentName != "Voice") {
                    for (size_t ci = 0; ci < tracks[ti].clips.size(); ci++) {
                        processClipForInstrument(ti, ci);
                    }
                }
            }
        }
    } else {
        // Old format: just load track states (muted, solo, volume) without clips
        if (sessionVar.hasProperty("trackStates")) {
            juce::var trackStatesVar = sessionVar["trackStates"];
            if (trackStatesVar.isArray()) {
                for (int i = 0; i < trackStatesVar.size() && i < static_cast<int>(tracks.size()); i++) {
                    juce::var trackState = trackStatesVar[i];
                    if (trackState.isObject()) {
                        tracks[i].muted = static_cast<bool>(trackState["muted"]);
                        tracks[i].solo = static_cast<bool>(trackState["solo"]);
                        tracks[i].volume = static_cast<float>(static_cast<double>(trackState["volume"]));
                    }
                }
            }
        }
    }

    // Load playhead position
    if (sessionVar.hasProperty("playheadPosition")) {
        playheadPosition = static_cast<int>(sessionVar["playheadPosition"]);
    }

    // Load selected track
    if (sessionVar.hasProperty("selectedTrackIndex")) {
        int loadedIndex = static_cast<int>(sessionVar["selectedTrackIndex"]);
        if (loadedIndex >= 0 && loadedIndex < static_cast<int>(tracks.size())) {
            selectedTrackIndex = loadedIndex;
        }
    }

    // Defer scroll position restoration until after layout is complete
    int savedHScroll = 0;
    int savedVScroll = 0;
    if (sessionVar.hasProperty("horizontalScrollPosition")) {
        savedHScroll = static_cast<int>(sessionVar["horizontalScrollPosition"]);
    }
    if (sessionVar.hasProperty("verticalScrollPosition")) {
        savedVScroll = static_cast<int>(sessionVar["verticalScrollPosition"]);
    }

    // Update track UI to reflect loaded states
    updateTrackLanes();
    updateTrackContainerSize();
    resized();

    // Use a timer callback to restore scroll after layout
    juce::Timer::callAfterDelay(100, [this, savedHScroll, savedVScroll]() {
        trackViewport.setViewPosition(savedHScroll, savedVScroll);
        controlsViewport.setViewPosition(0, savedVScroll);
    });
}
