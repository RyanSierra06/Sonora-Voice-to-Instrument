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
#include "audio/SoftClip.h"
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

// ==================== Import/Export/Save/Load ====================

// Decode any supported audio file into mono 44.1 kHz float samples.
// Returns an empty vector if the file can't be read. Shared by the file
// importer and the bundled FX clip browser so both paths behave identically.
std::vector<float> MainComponent::loadAudioFileToMono44k(const juce::File& file) {
    std::unique_ptr<juce::AudioFormatReader> reader(formatManager.createReaderFor(file));
    if (!reader) return {};

    // Read audio data using AudioBuffer
    int numSamples = static_cast<int>(reader->lengthInSamples);
    juce::AudioBuffer<float> buffer(static_cast<int>(reader->numChannels), numSamples);
    reader->read(&buffer, 0, numSamples, 0, true, true);

    // Convert to mono
    std::vector<float> audioData(numSamples);
    if (reader->numChannels == 1) {
        const float* data = buffer.getReadPointer(0);
        for (int i = 0; i < numSamples; i++) {
            audioData[i] = data[i];
        }
    } else {
        // Mix to mono
        const float* left = buffer.getReadPointer(0);
        const float* right = buffer.getReadPointer(1);
        for (int i = 0; i < numSamples; i++) {
            audioData[i] = (left[i] + right[i]) * 0.5f;
        }
    }

    // Resample if needed (target is 44100 Hz); resampleAudio is anti-aliased windowed sinc.
    if (reader->sampleRate != 44100.0) {
        audioData = resampleAudio(audioData, reader->sampleRate, 44100.0);
    }

    return audioData;
}

// Place already-decoded mono 44.1 kHz samples as a new clip on the selected
// track at the playhead. Shared add/collision/rebuild logic for import + FX browser.
void MainComponent::insertClipFromSamples(std::vector<float>&& samples, const juce::String& name, bool isFxClip, const juce::String& fxLabel) {
    if (selectedTrackIndex < 0 || selectedTrackIndex >= static_cast<int>(tracks.size())) {
        juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon,
            "Add Clip Error", "Please select a track first to add audio to.");
        return;
    }
    if (samples.empty()) return;

    // Lock the viewport in place for the whole insert. Adding a clip must never
    // move the user's view — capture the scroll now and force it back at the very
    // end, regardless of what container/lane rebuilds do in between (same
    // guarantee as paste, see onPasteClip).
    const int keepScrollX = trackViewport.getViewPositionX();
    const int keepScrollY = trackViewport.getViewPositionY();

    // Save undo state before adding the clip
    saveUndoState("Add clip: " + name.toStdString());

    AudioClip newClip;
    newClip.clipId = makeClipId();
    newClip.startPosition = playheadPosition;
    newClip.data = std::move(samples);
    newClip.color = customAccentColor; // Use current accent color
    newClip.name = name.toStdString();

    // FX clips (riser/impact/sweep): mark them so the Key dropdown transposes
    // instead of running autotune, and so they're exempt from voice-to-instrument
    // conversion. Anchor the transpose to the project key at add time (C if None).
    newClip.isFxClip = isFxClip;
    if (isFxClip) {
        newClip.fxBaseKeyRoot = (projectKeyRoot >= 0 && projectKeyRoot <= 11) ? projectKeyRoot : 0;
        newClip.fxLabel = fxLabel.toStdString();  // category tag for the identity badge
    }

    // Save original state before adding the clip (for expansion back to original)
    newClip.originalData = newClip.data;
    newClip.originalStartPosition = newClip.startPosition;

    // Clip is referenced to the current project tempo (plays 1x there).
    newClip.baseTempo = bpm;
    newClip.clipTempo = bpm;
    newClip.applyTempoToSpeed();

    // Trim existing clips that overlap the new clip
    handleClipCollisions(static_cast<size_t>(selectedTrackIndex), newClip);

    tracks[selectedTrackIndex].clips.push_back(newClip);

    // Process through voice-to-instrument if track has an instrument assigned.
    // FX clips are never converted — they're samples, not voice to translate.
    if (tracks[selectedTrackIndex].instrumentName != "Voice" && !newClip.isFxClip) {
        processClipForInstrument(selectedTrackIndex, tracks[selectedTrackIndex].clips.size() - 1);
    }

    // Rebuild player tracks
    if (playing || recording) {
        rebuildPlayerTracksInPlace();
    } else {
        player.clearTracks();
        for (const auto& track : tracks) {
            auto rendered = track.renderToBuffer();
            if (!rendered.empty()) {
                player.addTrack(rendered);
            }
        }
    }

    // Update UI
    updateTrackLanes();
    updateTrackContainerSize();

    // Restore the exact pre-insert viewport position (captured at the top). This
    // keeps the view from snapping back to 0s when the lane/container rebuilds
    // reset the scroll.
    trackViewport.setViewPosition(keepScrollX, keepScrollY);
    controlsViewport.setViewPosition(0, keepScrollY); // keep controls' vertical in sync

    // Re-assert one message loop later, in case a deferred relayout/repaint nudges
    // the scroll after this function returns. Runs near-instantly (before the user
    // can scroll), so it can only undo an unwanted programmatic jump.
    juce::Component::SafePointer<MainComponent> safeThis(this);
    juce::MessageManager::callAsync([safeThis, keepScrollX, keepScrollY]() {
        if (auto* self = safeThis.getComponent()) {
            self->trackViewport.setViewPosition(keepScrollX, keepScrollY);
            self->controlsViewport.setViewPosition(0, keepScrollY);
        }
    });

    statusLabel->setText("Added: " + name, juce::dontSendNotification);
    statusLabel->setColour(juce::Label::textColourId, getAccentColor());
}

void MainComponent::onImportClip() {
    if (selectedTrackIndex < 0 || selectedTrackIndex >= static_cast<int>(tracks.size())) {
        juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon,
            "Import Error", "Please select a track first to import audio to.");
        return;
    }

    auto chooser = std::make_shared<juce::FileChooser>("Import Audio Clip",
                              juce::File::getSpecialLocation(juce::File::userMusicDirectory),
                              "*.wav;*.aiff;*.mp3;*.flac;*.ogg");

    chooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
        [this, chooser](const juce::FileChooser& fc) {
            if (fc.getResults().isEmpty()) return;

            juce::File file = fc.getResult();
            std::vector<float> samples = loadAudioFileToMono44k(file);
            if (samples.empty()) {
                juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon,
                    "Import Error", "Could not read the audio file. Unsupported format.");
                return;
            }
            insertClipFromSamples(std::move(samples), file.getFileNameWithoutExtension());
        });
}

// Resolve a bundled resource by relative path. Mirrors the font loader: try the
// macOS .app bundle Resources first, then the dev working-directory fallbacks.
juce::File MainComponent::resolveResourceFile(const juce::String& relPath) {
    juce::File f;
#if JUCE_MAC
    f = juce::File::getSpecialLocation(juce::File::currentApplicationFile)
            .getChildFile("Contents/Resources/" + relPath);
    if (f.existsAsFile()) return f;
#endif
#if JUCE_WINDOWS
    // Installed layout: resources/ sits next to Sonora.exe (staged by the CMake
    // Windows SonoraResources target and the installer). cwd is not the install dir.
    f = juce::File::getSpecialLocation(juce::File::currentApplicationFile)
            .getParentDirectory().getChildFile("resources/" + relPath);
    if (f.existsAsFile()) return f;
#endif
    f = juce::File::getCurrentWorkingDirectory().getChildFile("resources/" + relPath);
    if (f.existsAsFile()) return f;
    f = juce::File::getCurrentWorkingDirectory().getChildFile("build/resources/" + relPath);
    return f; // caller checks existsAsFile()
}

// Directory variant of resolveResourceFile (checks isDirectory instead of existsAsFile).
juce::File MainComponent::resolveResourceDir(const juce::String& relPath) {
    juce::File f;
#if JUCE_MAC
    f = juce::File::getSpecialLocation(juce::File::currentApplicationFile)
            .getChildFile("Contents/Resources/" + relPath);
    if (f.isDirectory()) return f;
#endif
#if JUCE_WINDOWS
    // Installed layout: resources/ sits next to Sonora.exe (see resolveResourceFile).
    f = juce::File::getSpecialLocation(juce::File::currentApplicationFile)
            .getParentDirectory().getChildFile("resources/" + relPath);
    if (f.isDirectory()) return f;
#endif
    f = juce::File::getCurrentWorkingDirectory().getChildFile("resources/" + relPath);
    if (f.isDirectory()) return f;
    f = juce::File::getCurrentWorkingDirectory().getChildFile("build/resources/" + relPath);
    return f; // caller checks isDirectory()
}

void MainComponent::onExportAudio() {
    if (recording || playing) return;
    
    // Find the total length across all tracks
    int totalLength = 0;
    for (const auto& track : tracks) {
        totalLength = std::max(totalLength, track.getTotalLength());
    }
    
    if (totalLength == 0) {
        juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon,
            "Export Error", "No audio to export. Record or import some audio first.");
        return;
    }
    
    auto chooser = std::make_shared<juce::FileChooser>("Export Audio",
                              juce::File::getSpecialLocation(juce::File::userMusicDirectory).getChildFile("export.wav"),
                              "*.wav");
    
    chooser->launchAsync(juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles,
        [this, chooser, totalLength](const juce::FileChooser& fc) {
            if (fc.getResults().isEmpty()) return;
            
            juce::File file = fc.getResult();
            
            // Mix all tracks together (stereo, with per-clip effects baked in)
            std::vector<float> mixL(totalLength, 0.0f);
            std::vector<float> mixR(totalLength, 0.0f);

            // Check for solo tracks
            bool anySolo = false;
            for (const auto& track : tracks) {
                if (track.solo && !track.clips.empty()) {
                    anySolo = true;
                    break;
                }
            }

            // Mix tracks
            for (const auto& track : tracks) {
                if (track.muted) continue;
                if (anySolo && !track.solo) continue;

                auto rendered = track.renderToBuffer();
                const size_t n = std::min(rendered.size(), mixL.size());
                for (size_t i = 0; i < n; i++) {
                    mixL[i] += rendered.left[i]  * track.volume;
                    mixR[i] += rendered.right[i] * track.volume;
                }
            }

            // Soft-clip the summed mix with the exact curve the playback callback uses
            // (audio/SoftClip.h), so the export matches what was monitored and one hot
            // peak never changes the level of the rest of the song.
            for (int i = 0; i < totalLength; i++) {
                mixL[i] = softClipSample(mixL[i]);
                mixR[i] = softClipSample(mixR[i]);
            }

            // Write stereo WAV file
            file.deleteFile();
            std::unique_ptr<juce::OutputStream> outStream(file.createOutputStream());

            if (outStream) {
                juce::WavAudioFormat wavFormat;
                using Opts = juce::AudioFormatWriterOptions;
                std::unique_ptr<juce::AudioFormatWriter> writer(
                    wavFormat.createWriterFor(outStream, Opts{}.withSampleRate(44100.0)
                                                               .withNumChannels(2)
                                                               .withBitsPerSample(24)));

                if (writer) {
                    const float* channels[2] = { mixL.data(), mixR.data() };
                    writer->writeFromFloatArrays(channels, 2, static_cast<int>(mixL.size()));
                    writer->flush();

                    statusLabel->setText("Exported: " + file.getFileName(), juce::dontSendNotification);
                    statusLabel->setColour(juce::Label::textColourId, customAccentColor);
                }
            }
        });
}

void MainComponent::importAudioFile(const juce::File& audioFile) {
    if (!audioFile.existsAsFile()) return;

    // If a background project-audio decode is running, the import would race
    // on tracks. For new empty projects the thread isn't joinable (no-op). For
    // existing projects: cancel + finish decoding inline so the import sees a
    // coherent state.
    if (audioLoading.load()) {
        joinAudioLoadThread();
        if (audioLoading.exchange(false)) {
            // Decode any clips the cancelled thread didn't finish (a decoded clip has
            // its pending fields cleared — decodeClipAudio must run at most once per
            // clip). Decode now also promotes the cached instrument audio and
            // finalizes the stretch/wet/display caches per clip.
            auto& pm = ProjectManager::getInstance();
            for (auto& track : tracks) {
                for (auto& clip : track.clips) {
                    if (clip.pendingAudioFile.existsAsFile()
                        || !clip.pendingAudioBase64.isEmpty()) {
                        pm.decodeClipAudio(clip, track.instrumentName);
                    }
                }
            }
            finishProjectLoad();
        }
    }

    std::unique_ptr<juce::AudioFormatReader> reader(formatManager.createReaderFor(audioFile));

    if (reader) {
        // Read audio data
        int numSamples = static_cast<int>(reader->lengthInSamples);
        juce::AudioBuffer<float> buffer(static_cast<int>(reader->numChannels), numSamples);
        reader->read(&buffer, 0, numSamples, 0, true, true);

        // Convert to mono
        std::vector<float> audioData(numSamples);
        if (reader->numChannels == 1) {
            const float* data = buffer.getReadPointer(0);
            for (int i = 0; i < numSamples; i++) {
                audioData[i] = data[i];
            }
        } else {
            // Mix to mono
            const float* left = buffer.getReadPointer(0);
            const float* right = buffer.getReadPointer(1);
            for (int i = 0; i < numSamples; i++) {
                audioData[i] = (left[i] + right[i]) * 0.5f;
            }
        }

        // Resample if needed (target is 44100 Hz); resampleAudio is anti-aliased windowed sinc.
        if (reader->sampleRate != 44100.0) {
            audioData = resampleAudio(audioData, reader->sampleRate, 44100.0);
        }

        // Create a new clip at position 0 on the first track
        AudioClip newClip;
        newClip.clipId = makeClipId();
        newClip.startPosition = 0;
        newClip.data = std::move(audioData);
        newClip.color = customAccentColor;
        newClip.originalData = newClip.data;
        newClip.originalStartPosition = newClip.startPosition;

        // Imported clip is referenced to the current project tempo (plays 1x there).
        newClip.baseTempo = bpm;
        newClip.clipTempo = bpm;
        newClip.applyTempoToSpeed();

        // Add to first track
        if (!tracks.empty()) {
            // Trim existing clips that overlap the dropped clip
            handleClipCollisions(0, newClip);
            tracks[0].clips.push_back(newClip);

            // Process through voice-to-instrument if track has an instrument assigned
            if (tracks[0].instrumentName != "Voice") {
                processClipForInstrument(0, tracks[0].clips.size() - 1);
            }

            // Update UI
            updateTrackLanes();
            updateTrackContainerSize();

            // Rebuild player with the new audio
            player.clearTracks();
            playbackTrackMapping.clear();
            for (size_t i = 0; i < tracks.size(); i++) {
                auto rendered = tracks[i].renderToBuffer();
                if (!rendered.empty()) {
                    size_t playerTrackIndex = player.addTrack(rendered);
                    playbackTrackMapping[i] = playerTrackIndex;
                }
            }

            statusLabel->setText("Imported: " + audioFile.getFileName(), juce::dontSendNotification);
            statusLabel->setColour(juce::Label::textColourId, getAccentColor());
        }
    } else {
        statusLabel->setText("Could not import audio file", juce::dontSendNotification);
        statusLabel->setColour(juce::Label::textColourId, DAWColors::warning);
    }
}
