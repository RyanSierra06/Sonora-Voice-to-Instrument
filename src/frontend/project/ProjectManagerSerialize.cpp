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

juce::String ProjectManager::serializeProjectToJson(const std::vector<TrackInfo>& tracks,
                                                    int playheadPosition,
                                                    float bpm,
                                                    int timeSignatureNum,
                                                    int timeSignatureDenom,
                                                    double& outMaxDuration) {
    juce::DynamicObject* projectData = new juce::DynamicObject();
    projectData->setProperty("version", 1);
    projectData->setProperty("sampleRate", 44100);
    projectData->setProperty("playheadPosition", playheadPosition);
    projectData->setProperty("bpm", bpm);
    projectData->setProperty("timeSignatureNum", timeSignatureNum);
    projectData->setProperty("timeSignatureDenom", timeSignatureDenom);

    juce::Array<juce::var> trackArray;
    double maxDuration = 0.0;

    for (const auto& track : tracks) {
        juce::DynamicObject* trackObj = new juce::DynamicObject();
        trackObj->setProperty("name", juce::String(track.name));
        trackObj->setProperty("muted", track.muted);
        trackObj->setProperty("solo", track.solo);
        trackObj->setProperty("volume", track.volume);
        trackObj->setProperty("instrumentName", juce::String(track.instrumentName));

        juce::Array<juce::var> clipArray;
        for (const auto& clip : track.clips) {
            juce::DynamicObject* clipObj = new juce::DynamicObject();
            clipObj->setProperty("startPosition", clip.startPosition);
            clipObj->setProperty("originalStartPosition", clip.originalStartPosition);
            clipObj->setProperty("color", static_cast<int>(clip.color.getARGB()));

            // Audio lives in binary sidecar files (audio/<audioFileId>.f32), written
            // separately by writeClipAudioFiles. The JSON records only the id + sample
            // counts - no base64. This is what keeps project.sonora tiny and load fast.
            clipObj->setProperty("audioFileId", juce::String(clip.audioFileId));

            if (!clip.pendingAudioBase64.isEmpty()) {
                // Edge: clip still mid-load (not yet decoded) at save time. Saves are
                // gated on projectShellReady so this shouldn't happen, but preserve the
                // stashed base64 verbatim if it does so nothing is lost.
                clipObj->setProperty("audioData", clip.pendingAudioBase64);
                clipObj->setProperty("sampleCount", clip.pendingSampleCount);
                if (!clip.pendingOriginalAudioBase64.isEmpty()
                    && clip.pendingOriginalSampleCount > 0) {
                    clipObj->setProperty("originalAudioData", clip.pendingOriginalAudioBase64);
                    clipObj->setProperty("originalSampleCount", clip.pendingOriginalSampleCount);
                    clipObj->setProperty("dataSrcOffset", clip.pendingDataSrcOffset);
                } else if (clip.pendingVisibleLength > 0) {
                    clipObj->setProperty("visibleOffset", clip.pendingVisibleOffset);
                    clipObj->setProperty("visibleLength", clip.pendingVisibleLength);
                }
            } else {
                // PRIMARY audio = the VISIBLE (possibly chopped) data. sampleCount lets
                // the loader read exactly that many floats from <id>.f32.
                clipObj->setProperty("sampleCount", static_cast<int>(clip.data.size()));

                // Full original recorded separately whenever it diverges from the visible
                // audio — a trim window (sizes differ) OR a same-length content swap from
                // conversion / autotune / normalize. Recording originalSampleCount is what
                // makes the loader set pendingOriginalFile and restore the raw voice from
                // <id>.orig.f32 (instead of falling back to originalData = data). For an
                // untrimmed clip dataSrcOffset is 0, so the window decode is a no-op.
                if (!clip.originalData.empty() && clip.originalData != clip.data) {
                    clipObj->setProperty("originalSampleCount",
                                         static_cast<int>(clip.originalData.size()));
                    clipObj->setProperty("dataSrcOffset", clip.dataSrcOffset);
                }
            }

            // Cached converted instrument audio (audio/<id>.inst.f32). Only persist a
            // finished conversion - never Queued/Processing.
            if (!clip.pendingInstrumentBase64.isEmpty()
                && clip.pendingInstrumentSampleCount > 0) {
                clipObj->setProperty("instrumentData", clip.pendingInstrumentBase64);
                clipObj->setProperty("instrumentSampleCount", clip.pendingInstrumentSampleCount);
                clipObj->setProperty("convertedInstrument", clip.pendingConvertedInstrument);
            } else if (!clip.instrumentData.empty() && !clip.convertedInstrument.empty()
                && clip.instrumentProcessingState == AudioClip::InstrumentProcessingState::Done) {
                clipObj->setProperty("instrumentSampleCount", static_cast<int>(clip.instrumentData.size()));
                clipObj->setProperty("convertedInstrument", juce::String(clip.convertedInstrument));
            }

            // Rendered wet effect audio (audio/<id>.fxl.f32 / .fxr.f32) so the clip
            // loads fully-effected with no re-render. fxRenderedKey (a 64-bit hash of
            // dry+effects) is stored as a string and validated against fxKey() on load.
            // Wet buffers are RENDER-length (== data.size() at normal speed). A
            // stretched clip's wet is only persisted when its stretch buffer is too
            // (below) — fxKey folds speedIsHQ, so without the buffer the saved wet
            // could never re-validate on load.
            if (clip.fxRenderedKey != 0
                && clip.fxLeft.size() == static_cast<size_t>(clip.getRenderLength())
                && clip.fxRight.size() == clip.fxLeft.size()
                && (clip.isSpeedNormal() || clip.isSpeedBufferCurrent())) {
                clipObj->setProperty("fxRenderedKey",
                                     juce::String(static_cast<juce::int64>(clip.fxRenderedKey)));
                clipObj->setProperty("fxSampleCount", static_cast<int>(clip.fxLeft.size()));
            }

            // FULL-TAKE wet cache (audio/<id>.fxsl.f32 / .fxsr.f32) for TRIMMED clips,
            // so a cut/trimmed clip reloads extend-ready and the post-load full-take
            // heal render (which used to visibly snap the waveform right after reveal)
            // never fires. Untrimmed clips skip this: the adopt shortcut in
            // requestClipEffectRender rebuilds fxSrc from the window wet for free. No
            // track context here, so validate against both possible sources; the load
            // re-validates with the real track instrument and drops a mismatch.
            if (clip.isSpeedNormal() && !clip.normalizeRequested && clip.fxSrcKey != 0
                && !clip.fxSrcLeft.empty() && clip.fxSrcLeft.size() == clip.fxSrcRight.size()
                && (clip.fxSrcValidFor(clip.instrumentData) || clip.fxSrcValidFor(clip.originalData))
                && (clip.dataSrcOffset > 0 || clip.data.size() != clip.fxSrcLeft.size())) {
                clipObj->setProperty("fxSrcKey",
                                     juce::String(static_cast<juce::int64>(clip.fxSrcKey)));
                clipObj->setProperty("fxSrcSampleCount", static_cast<int>(clip.fxSrcLeft.size()));
            }

            // Cached time-stretch buffer (audio/<id>.spd.f32) so a stretched clip
            // reloads with the exact playback buffer (and speedIsHQ key state) it was
            // saved with — no post-load rebuild, and its persisted wet re-validates.
            if (!clip.isSpeedNormal() && clip.isSpeedBufferCurrent()) {
                clipObj->setProperty("spdSampleCount", static_cast<int>(clip.speedData.size()));
                clipObj->setProperty("speedIsHQ", clip.speedIsHQ);
            }

            // Save per-clip key (auto-tune) state + the key the cache was built with,
            // so reopening preserves the clip's key and doesn't trigger a re-conversion.
            clipObj->setProperty("clipKeyRoot", clip.clipKeyRoot);
            clipObj->setProperty("clipScale", clip.clipScale);
            clipObj->setProperty("convertedKeyRoot", clip.convertedKeyRoot);
            clipObj->setProperty("convertedScale", clip.convertedScale);
            // FX clip flag + transpose anchor. The transpose itself rides along in the
            // generic effects array (a PitchShiftEffect); these let the Key dropdown
            // re-anchor/re-display and keep the clip exempt from instrument conversion.
            clipObj->setProperty("isFxClip", clip.isFxClip);
            clipObj->setProperty("fxBaseKeyRoot", clip.fxBaseKeyRoot);
            clipObj->setProperty("fxLabel", juce::String(clip.fxLabel));
            // Whether the user normalized this clip — so a key change after reopening
            // re-bakes the loudness normalize on the freshly re-converted audio.
            clipObj->setProperty("normalizeRequested", clip.normalizeRequested);


            // Save volume envelope (crescendo/decrescendo). Offsets are base samples
            // relative to data[0].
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

            // Save fades. Anchored in the ABSOLUTE base domain (like the volume envelope), so a cut/trim
            // re-windows them with no shift. fadeInSamples/fadeOutSamples are still written as derived
            // spans so an OLDER build can still show the fade; legacy rigid/offset stay 0/false.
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

            // Save the per-note editor's note list. Offsets are base samples (original-
            // audio domain), like the volume envelope. ed/dp let a manual pitch edit
            // survive a reload and a later re-detection / key change.
            if (!clip.detectedNotes.empty()) {
                juce::Array<juce::var> noteArray;
                for (const auto& n : clip.detectedNotes) {
                    juce::DynamicObject* nt = new juce::DynamicObject();
                    nt->setProperty("s", n.startOffset);
                    nt->setProperty("e", n.endOffset);
                    nt->setProperty("p", n.midiPitch);
                    nt->setProperty("v", n.velocity);
                    nt->setProperty("dp", n.detectedPitch);
                    nt->setProperty("rp", n.rawPitch);
                    nt->setProperty("ed", n.edited);
                    noteArray.add(juce::var(nt));
                }
                clipObj->setProperty("detectedNotes", noteArray);
            }
            // Global per-clip octave/semitone transpose for the note editor. Saved at clip
            // level (not per-note) so it persists even when detectedNotes is empty.
            if (clip.noteOctaveShift != 0)
                clipObj->setProperty("nos", clip.noteOctaveShift);
            if (clip.noteSemitoneShift != 0)
                clipObj->setProperty("nss", clip.noteSemitoneShift);

            // Save per-clip tempo (BPM time-stretch). playbackSpeed is derived
            // (clipTempo/baseTempo) and kept for back-compat. speedData is not saved.
            clipObj->setProperty("baseTempo", static_cast<double>(clip.baseTempo));
            clipObj->setProperty("clipTempo", static_cast<double>(clip.clipTempo));
            clipObj->setProperty("playbackSpeed", static_cast<double>(clip.playbackSpeed));

            // Save effects
            juce::Array<juce::var> effectsArray;
            for (const auto& effect : clip.effects) {
                if (effect) {
                    juce::DynamicObject* effectObj = new juce::DynamicObject();
                    effectObj->setProperty("type", effect->getName().c_str());
                    effectObj->setProperty("enabled", effect->enabled);

                    juce::XmlElement effectXml("Effect");
                    effect->saveState(&effectXml);
                    effectObj->setProperty("state", effectXml.toString());

                    effectsArray.add(juce::var(effectObj));
                }
            }
            clipObj->setProperty("effects", effectsArray);

            clipArray.add(juce::var(clipObj));

            // Track max duration
            double clipEnd = static_cast<double>(clip.getEndPosition()) / 44100.0;
            maxDuration = std::max(maxDuration, clipEnd);
        }
        trackObj->setProperty("clips", clipArray);
        trackArray.add(juce::var(trackObj));
    }
    projectData->setProperty("tracks", trackArray);

    outMaxDuration = maxDuration;
    return juce::JSON::toString(juce::var(projectData));
}

void ProjectManager::updateCachedMetadataAfterSave(const Project& project,
                                                   const std::vector<TrackInfo>& tracks,
                                                   float bpm,
                                                   int timeSignatureNum,
                                                   int timeSignatureDenom,
                                                   double maxDuration) {
    for (auto& cachedProject : cachedProjects) {
        if (cachedProject.projectFolder == project.projectFolder) {
            cachedProject.modifiedDate = juce::Time::getCurrentTime();
            cachedProject.bpm = bpm;
            cachedProject.timeSignatureNum = timeSignatureNum;
            cachedProject.timeSignatureDenom = timeSignatureDenom;
            cachedProject.trackCount = static_cast<int>(tracks.size());
            cachedProject.durationSeconds = maxDuration;
            cachedProject.saveMetadata();
            break;
        }
    }
}

bool ProjectManager::saveProjectData(const Project& project,
                                      const std::vector<TrackInfo>& tracks,
                                      int playheadPosition,
                                      float bpm,
                                      int timeSignatureNum,
                                      int timeSignatureDenom) {
    double maxDuration = 0.0;
    // Write clip audio to binary sidecar files first, then the (small) JSON that
    // references them. Caller assigns/de-dupes clip ids via ensureClipAudioIds.
    writeClipAudioFiles(project.projectFolder, tracks);
    juce::String json = serializeProjectToJson(tracks, playheadPosition, bpm,
                                                timeSignatureNum, timeSignatureDenom,
                                                maxDuration);
    bool success = project.projectFile.replaceWithText(json);
    if (success) {
        noteProjectJsonWritten(project.projectFile, json);
        updateCachedMetadataAfterSave(project, tracks, bpm, timeSignatureNum,
                                      timeSignatureDenom, maxDuration);
    }
    return success;
}

void ProjectManager::enqueueAsyncSave(PendingSave job) {
    const juce::String folderKey = job.projectFile.getParentDirectory().getFullPathName();
    {
        std::lock_guard<std::mutex> lk(saveMutex);
        inFlightFolders.insert(folderKey);
    }

    savePool.addJob([this, job = std::move(job), folderKey]() mutable {
        // 1. Write JSON (replaceWithText is atomic via temp file + rename on JUCE).
        if (job.projectFile.replaceWithText(job.json))
            noteProjectJsonWritten(job.projectFile, job.json);

        // 2. Write thumbnail PNG (delete-then-write to avoid stale tail bytes).
        if (job.thumbnail.isValid()) {
            job.thumbnailFile.deleteFile();
            juce::PNGImageFormat png;
            juce::FileOutputStream stream(job.thumbnailFile);
            if (stream.openedOk()) {
                png.writeImageToStream(job.thumbnail, stream);
                stream.flush();
            }
        }

        // 3. Mark done and notify on message thread.
        {
            std::lock_guard<std::mutex> lk(saveMutex);
            inFlightFolders.erase(folderKey);
            saveDoneCv.notify_all();
        }

        juce::File savedFolder = job.projectFile.getParentDirectory();
        juce::MessageManager::callAsync([this, savedFolder]() {
            if (onProjectSaved) onProjectSaved(savedFolder);
        });
    });
}

void ProjectManager::enqueueFullAsyncSave(PendingFullSave job) {
    const juce::String folderKey = job.project.projectFile.getParentDirectory().getFullPathName();
    {
        std::lock_guard<std::mutex> lk(saveMutex);
        inFlightFolders.insert(folderKey);
    }

    savePool.addJob([this, job = std::move(job), folderKey]() mutable {
        // 1. Write clip audio to binary sidecar files (fast raw float writes) and
        //    sweep orphans. Clip ids were assigned on the live tracks before this
        //    snapshot, so the JSON refs below match the files written here.
        writeClipAudioFiles(job.project.projectFolder, job.tracks);

        // 2. Serialize JSON (small now - audio lives in the sidecar files).
        double maxDuration = 0.0;
        juce::String json = serializeProjectToJson(
            job.tracks, job.playheadPosition, job.bpm,
            job.timeSignatureNum, job.timeSignatureDenom, maxDuration);

        // 3. Atomic write of project.sonora.
        if (job.project.projectFile.replaceWithText(json))
            noteProjectJsonWritten(job.project.projectFile, json);

        // 3. Write thumbnail PNG (delete-then-write to avoid stale tail bytes).
        if (job.thumbnail.isValid()) {
            job.project.thumbnailFile.deleteFile();
            juce::PNGImageFormat png;
            juce::FileOutputStream stream(job.project.thumbnailFile);
            if (stream.openedOk()) {
                png.writeImageToStream(job.thumbnail, stream);
                stream.flush();
            }
        }

        // Sidecar metadata (.metadata.json) is written synchronously by
        // updateCachedMetadataAfterSave on the message thread before this job
        // runs, since the cached fields (modifiedDate, bpm, trackCount, etc.)
        // only exist on the cached entry. Writing again from projectCopy here
        // would overwrite the fresh data with stale load-time fields.

        // Refresh the decoded-audio cache (off the message thread) with this
        // just-saved snapshot so reopening the project is instant AND fresh.
        // showEditor waits for pending saves before opening, so an immediate
        // reopen sees this updated entry.
        putCachedProjectAudio(job.project.projectFolder, job.tracks,
                              job.playheadPosition, job.bpm,
                              job.timeSignatureNum, job.timeSignatureDenom);

        // 4. Mark done and notify.
        {
            std::lock_guard<std::mutex> lk(saveMutex);
            inFlightFolders.erase(folderKey);
            saveDoneCv.notify_all();
        }

        juce::File savedFolder = job.project.projectFile.getParentDirectory();
        juce::MessageManager::callAsync([this, savedFolder]() {
            if (onProjectSaved) onProjectSaved(savedFolder);
        });
    });
}

double ProjectManager::computeMaxDurationFromTracks(const std::vector<TrackInfo>& tracks) {
    double maxDuration = 0.0;
    for (const auto& track : tracks) {
        for (const auto& clip : track.clips) {
            double clipEnd = static_cast<double>(clip.getEndPosition()) / 44100.0;
            if (clipEnd > maxDuration) maxDuration = clipEnd;
        }
    }
    return maxDuration;
}

const Project* ProjectManager::findProjectByName(const std::string& name) const {
    for (const auto& p : cachedProjects) {
        if (p.name == name) return &p;
    }
    return nullptr;
}

void ProjectManager::waitForPendingSaves(int timeoutMs) {
    std::unique_lock<std::mutex> lk(saveMutex);
    saveDoneCv.wait_for(lk, std::chrono::milliseconds(timeoutMs),
                        [this] { return inFlightFolders.empty(); });
}

bool ProjectManager::hasPendingSaveFor(const juce::File& projectFolder) const {
    std::lock_guard<std::mutex> lk(saveMutex);
    return inFlightFolders.count(projectFolder.getFullPathName()) > 0;
}
