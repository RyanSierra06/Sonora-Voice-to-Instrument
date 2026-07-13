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

// ---- Sidecar write-skip ledger ----
// Saves used to rewrite EVERY clip's sidecars (up to 8 files per clip) on EVERY save,
// making auto-save and quit-save disk-bound on large projects. The ledger remembers a
// full-content hash of what we last wrote to (or fully read from) each sidecar path;
// a save skips the write only when the buffer's hash+size match AND the on-disk file
// still has the exact size and mtime we recorded — anything unexpected forces a write.
// Keyed purely by content, so entries never need invalidation.
namespace {

struct SidecarRecord {
    uint64_t hash = 0;
    juce::int64 bytes = 0;
    juce::int64 mtimeMs = 0;
};

std::mutex sidecarLedgerMutex;
std::unordered_map<std::string, SidecarRecord> sidecarLedger;

// Full-content 64-bit hash: FNV-style multiply over 8-byte lanes with a splitmix64
// finalizer. Runs at memory bandwidth (far cheaper than the disk write it can skip).
// NOT AudioClip::fingerprintOf — that samples 6 elements and a collision here would
// silently skip a needed write.
uint64_t hashBytes(const void* dataPtr, size_t n) {
    const auto* p = static_cast<const uint8_t*>(dataPtr);
    uint64_t h = 1469598103934665603ULL ^ static_cast<uint64_t>(n);
    while (n >= 8) {
        uint64_t k;
        std::memcpy(&k, p, 8);
        h = (h ^ k) * 1099511628211ULL;
        p += 8;
        n -= 8;
    }
    if (n > 0) {
        uint64_t k = 0;
        std::memcpy(&k, p, n);
        h = (h ^ k) * 1099511628211ULL;
    }
    h ^= h >> 30; h *= 0xbf58476d1ce4e5b9ULL;
    h ^= h >> 27; h *= 0x94d049bb133111ebULL;
    h ^= h >> 31;
    return h;
}

uint64_t hashFloatBytes(const std::vector<float>& data) {
    return hashBytes(data.data(), data.size() * sizeof(float));
}

// Same idea for the project.sonora JSON: hash of the IN-MEMORY string we last wrote,
// plus the on-disk size/mtime observed right after our own write. quickSaveOnQuit
// consults this to skip the final inline JSON+thumbnail when nothing changed.
std::mutex jsonLedgerMutex;
std::unordered_map<std::string, SidecarRecord> jsonLedger;

uint64_t hashJsonString(const juce::String& json) {
    return hashBytes(json.toRawUTF8(), json.getNumBytesAsUTF8());
}

void ledgerRecord(const juce::File& file, uint64_t hash, juce::int64 bytes) {
    const SidecarRecord rec { hash, bytes, file.getLastModificationTime().toMilliseconds() };
    std::lock_guard<std::mutex> lock(sidecarLedgerMutex);
    sidecarLedger[file.getFullPathName().toStdString()] = rec;
}

// Record a sidecar we just READ so the first save after a load can skip it too.
// Only when the buffer is the file's complete content (a read truncated by the JSON's
// expectedSampleCount doesn't match the file and must not be recorded).
void ledgerRecordLoaded(const juce::File& file, const std::vector<float>& data) {
    const auto bytes = static_cast<juce::int64>(data.size() * sizeof(float));
    if (!file.existsAsFile() || file.getSize() != bytes) return;
    ledgerRecord(file, hashFloatBytes(data), bytes);
}

// writeRawFloats, skipped when the ledger proves the identical bytes are already on
// disk. Returns writeRawFloats' result (true on skip). The skip test is content hash
// + size + our own recorded mtime; no dirty flags or heuristics.
bool writeRawFloatsIfChanged(const juce::File& file, const std::vector<float>& data,
                             int& skippedCount) {
    const uint64_t h = hashFloatBytes(data);
    const auto bytes = static_cast<juce::int64>(data.size() * sizeof(float));
    SidecarRecord rec;
    bool found = false;
    {
        std::lock_guard<std::mutex> lock(sidecarLedgerMutex);
        auto it = sidecarLedger.find(file.getFullPathName().toStdString());
        if (it != sidecarLedger.end()) { rec = it->second; found = true; }
    }
    if (found && rec.hash == h && rec.bytes == bytes
        && file.existsAsFile() && file.getSize() == bytes
        && file.getLastModificationTime().toMilliseconds() == rec.mtimeMs) {
        ++skippedCount;
        return true;
    }
    if (!ProjectManager::writeRawFloats(file, data)) return false;
    ledgerRecord(file, h, bytes);
    return true;
}

} // namespace

void ProjectManager::noteProjectJsonWritten(const juce::File& file, const juce::String& json) {
    const SidecarRecord rec { hashJsonString(json), file.getSize(),
                              file.getLastModificationTime().toMilliseconds() };
    std::lock_guard<std::mutex> lock(jsonLedgerMutex);
    jsonLedger[file.getFullPathName().toStdString()] = rec;
}

bool ProjectManager::projectJsonUnchanged(const juce::File& file, const juce::String& json) {
    SidecarRecord rec;
    {
        std::lock_guard<std::mutex> lock(jsonLedgerMutex);
        const auto it = jsonLedger.find(file.getFullPathName().toStdString());
        if (it == jsonLedger.end()) return false;
        rec = it->second;
    }
    return rec.hash == hashJsonString(json)
        && file.existsAsFile()
        && file.getSize() == rec.bytes
        && file.getLastModificationTime().toMilliseconds() == rec.mtimeMs;
}

void ProjectManager::decodeClipAudio(AudioClip& clip, const std::string& trackInstrumentName) {
    // ---- Raw voice/visible audio: binary sidecar (fast) or legacy base64 ----
    if (clip.pendingAudioFile.existsAsFile()) {
        readRawFloats(clip.pendingAudioFile, clip.data, clip.pendingSampleCount);
        ledgerRecordLoaded(clip.pendingAudioFile, clip.data);
        clip.pendingAudioFile = juce::File();
    } else if (!clip.pendingAudioBase64.isEmpty()) {
        juce::MemoryBlock audioBlock;
        if (audioBlock.fromBase64Encoding(clip.pendingAudioBase64) && clip.pendingSampleCount > 0) {
            clip.data.resize(clip.pendingSampleCount);
            memcpy(clip.data.data(), audioBlock.getData(),
                   std::min(audioBlock.getSize(),
                            static_cast<size_t>(clip.pendingSampleCount) * sizeof(float)));
        }
        clip.pendingAudioBase64 = juce::String();  // free the base64 string
    }
    clip.pendingSampleCount = 0;

    // ---- Cached instrument audio: binary sidecar or legacy base64 ----
    if (clip.pendingInstrumentFile.existsAsFile()) {
        if (readRawFloats(clip.pendingInstrumentFile, clip.instrumentData,
                          clip.pendingInstrumentSampleCount)
            && !clip.instrumentData.empty()) {
            clip.convertedInstrument = clip.pendingConvertedInstrument.toStdString();
            clip.instrumentProcessingState = AudioClip::InstrumentProcessingState::Done;
            ledgerRecordLoaded(clip.pendingInstrumentFile, clip.instrumentData);
        }
        clip.pendingInstrumentFile = juce::File();
        clip.pendingConvertedInstrument = juce::String();
    } else if (!clip.pendingInstrumentBase64.isEmpty()) {
        juce::MemoryBlock instBlock;
        if (instBlock.fromBase64Encoding(clip.pendingInstrumentBase64)
            && clip.pendingInstrumentSampleCount > 0) {
            clip.instrumentData.resize(clip.pendingInstrumentSampleCount);
            memcpy(clip.instrumentData.data(), instBlock.getData(),
                   std::min(instBlock.getSize(),
                            static_cast<size_t>(clip.pendingInstrumentSampleCount) * sizeof(float)));
            clip.convertedInstrument = clip.pendingConvertedInstrument.toStdString();
            clip.instrumentProcessingState = AudioClip::InstrumentProcessingState::Done;
        }
        clip.pendingInstrumentBase64 = juce::String();
        clip.pendingConvertedInstrument = juce::String();
    }
    clip.pendingInstrumentSampleCount = 0;

    // ---- Full original audio (kept for drag-out un-trim and voice-to-instrument
    // conversion). clip.data already holds the VISIBLE audio decoded above. ----
    if (clip.pendingOriginalFile.existsAsFile()) {
        // NEW binary format: full original stored separately.
        if (!readRawFloats(clip.pendingOriginalFile, clip.originalData,
                           clip.pendingOriginalSampleCount)
            || clip.originalData.empty()) {
            clip.originalData = clip.data;  // read failed - degrade to untrimmed
        } else {
            ledgerRecordLoaded(clip.pendingOriginalFile, clip.originalData);
        }
        clip.dataSrcOffset = clip.pendingDataSrcOffset;
        clip.pendingOriginalFile = juce::File();
    } else if (!clip.pendingOriginalAudioBase64.isEmpty() && clip.pendingOriginalSampleCount > 0) {
        // LEGACY base64 format: data is the visible chop; original stored separately.
        juce::MemoryBlock ob;
        if (ob.fromBase64Encoding(clip.pendingOriginalAudioBase64)) {
            clip.originalData.resize(clip.pendingOriginalSampleCount);
            memcpy(clip.originalData.data(), ob.getData(),
                   std::min(ob.getSize(),
                            static_cast<size_t>(clip.pendingOriginalSampleCount) * sizeof(float)));
        } else {
            clip.originalData = clip.data;  // decode failed - degrade to untrimmed
        }
        clip.dataSrcOffset = clip.pendingDataSrcOffset;
        clip.pendingOriginalAudioBase64 = juce::String();
    } else if (clip.pendingVisibleLength > 0) {
        // LEGACY format: audioData was the FULL original plus visibleOffset/visibleLength.
        // Reproduce the chop, but CLAMP to valid bounds so a stale/overflowing offset from an
        // old buggy save can't discard the trim and balloon the clip back to full length.
        clip.originalData = clip.data;
        const int sz  = static_cast<int>(clip.originalData.size());
        const int off = std::clamp(clip.pendingVisibleOffset, 0, std::max(0, sz - 1));
        const int len = std::clamp(clip.pendingVisibleLength, 1, sz - off);
        clip.data = std::vector<float>(clip.originalData.begin() + off,
                                       clip.originalData.begin() + off + len);
        clip.dataSrcOffset = off;
    } else {
        // Untrimmed clip: the visible data IS the full original.
        clip.originalData = clip.data;
        clip.dataSrcOffset = 0;
    }
    clip.pendingOriginalSampleCount = 0;
    clip.pendingDataSrcOffset = 0;
    clip.pendingVisibleOffset = 0;
    clip.pendingVisibleLength = 0;

    // ---- Promote cached instrument output to clip.data when it matches the track's
    // instrument (previously a separate per-track loop at every decode call site).
    // Runs BEFORE the stretch/wet/display stages so every cache below keys on the
    // FINAL dry audio. Keeps the restored trim window so a chopped instrument clip
    // doesn't re-expand when its cache is promoted on load. ----
    if (!clip.instrumentData.empty()
        && clip.convertedInstrument == trackInstrumentName
        && trackInstrumentName != "Voice") {
        clip.resourceDataKeepingTrim(clip.instrumentData);
    }

    // ---- Cached time-stretch buffer (.spd.f32). Restore BEFORE the wet/display
    // stages so getPlaybackData() serves the exact buffer the wet was rendered on
    // and fxKey() folds the saved speedIsHQ — without this a stretched clip's
    // persisted wet could never re-validate and would re-render (visibly reshaping
    // the waveform) right after the project reveals. ----
    if (clip.pendingSpeedFile.existsAsFile()) {
        if (readRawFloats(clip.pendingSpeedFile, clip.speedData, clip.pendingSpeedSampleCount)
            && !clip.isSpeedNormal()
            && static_cast<int>(clip.speedData.size()) == clip.getRenderLength()) {
            clip.speedCacheBaseLen = static_cast<int>(clip.data.size());
            clip.speedCacheSpeed   = clip.playbackSpeed;
            clip.speedCacheDataFP  = clip.dataFingerprint();
            clip.speedIsHQ         = clip.pendingSpeedIsHQ;
            ledgerRecordLoaded(clip.pendingSpeedFile, clip.speedData);
        } else {
            clip.invalidateSpeedBuffer();  // corrupt/mismatched -> lazy rebuild (today's path)
        }
        clip.pendingSpeedFile = juce::File();
    }
    clip.pendingSpeedSampleCount = 0;
    clip.pendingSpeedIsHQ = false;

    // ---- Rendered wet effect audio (stereo). Read AFTER clip.data is finalized
    // so the size matches. clip.fxCurrent() validates fxRenderedKey vs the freshly
    // loaded data+effects, so a stale wet is ignored and re-rendered as before. ----
    if (clip.pendingFxLeftFile.existsAsFile() && clip.pendingFxRightFile.existsAsFile()) {
        const bool okL = readRawFloats(clip.pendingFxLeftFile, clip.fxLeft, clip.pendingFxSampleCount);
        const bool okR = readRawFloats(clip.pendingFxRightFile, clip.fxRight, clip.pendingFxSampleCount);
        if (okL && okR && !clip.fxLeft.empty()
            && clip.fxLeft.size() == clip.fxRight.size()) {
            clip.fxRenderedKey = clip.pendingFxRenderedKey;
            ledgerRecordLoaded(clip.pendingFxLeftFile, clip.fxLeft);
            ledgerRecordLoaded(clip.pendingFxRightFile, clip.fxRight);
        } else {
            clip.fxLeft.clear();
            clip.fxRight.clear();
        }
    }
    clip.pendingFxLeftFile = juce::File();
    clip.pendingFxRightFile = juce::File();
    clip.pendingFxSampleCount = 0;
    clip.pendingFxRenderedKey = 0;

    // ---- Full-take wet cache (.fxsl/.fxsr, trimmed clips only). Restoring it makes
    // the post-load requestClipEffectRender a NO-OP (fxSrcValidFor -> fxCurrent ->
    // early return): no heal render, so nothing can reshape the clip after reveal. ----
    if (clip.pendingFxSrcLeftFile.existsAsFile() && clip.pendingFxSrcRightFile.existsAsFile()) {
        const bool okL = readRawFloats(clip.pendingFxSrcLeftFile,  clip.fxSrcLeft,  clip.pendingFxSrcSampleCount);
        const bool okR = readRawFloats(clip.pendingFxSrcRightFile, clip.fxSrcRight, clip.pendingFxSrcSampleCount);
        if (!(okL && okR && !clip.fxSrcLeft.empty()
              && clip.fxSrcLeft.size() == clip.fxSrcRight.size())) {
            clip.clearFxSrc();
        } else {
            clip.fxSrcKey = clip.pendingFxSrcKey;
            ledgerRecordLoaded(clip.pendingFxSrcLeftFile,  clip.fxSrcLeft);
            ledgerRecordLoaded(clip.pendingFxSrcRightFile, clip.fxSrcRight);
        }
    }
    clip.pendingFxSrcLeftFile = juce::File();
    clip.pendingFxSrcRightFile = juce::File();
    clip.pendingFxSrcSampleCount = 0;
    clip.pendingFxSrcKey = 0;

    // ---- Finalize the wet DISPLAY so the FIRST paint already shows the steady-state
    // shape. For a trimmed, normal-speed, non-normalized clip the steady state is a
    // WINDOW of the full-take light render (what onJobComplete produces); a render of
    // the window alone differs across the whole clip (renderChain's decimation follows
    // input length), so the old window-only render here made the post-load full-take
    // render visibly snap the waveform — worst under fades at a cut edge. ----
    if (clip.hasActiveEffects() && (!clip.fxLeft.empty() || clip.fxSrcKey != 0)) {
        const std::vector<float>& full = AudioClip::extendableSource(clip, trackInstrumentName);
        // Validate the loaded full-take cache; a stale/corrupt cache degrades to the
        // post-load heal render exactly as before this cache was persisted.
        if (clip.fxSrcKey != 0 && !clip.fxSrcValidFor(full))
            clip.clearFxSrc();

        const bool fullTakePath = clip.isSpeedNormal() && clip.hasOriginalState()
                               && !clip.normalizeRequested;
        const bool trimmed = clip.dataSrcOffset > 0 || clip.data.size() != full.size();

        // Light kPreviewBudget render (same path live preview + commit use) so the loaded
        // shape already matches what dragging/re-rendering will show. The played audio
        // (fxLeft/fxRight) stays the full-quality loaded render.
        auto lightRender = [&clip](const std::vector<float>& dry) {
            return cppfx::renderDisplayMono(dry, clip.effectsJson().toStdString(), 44100);
        };

        if (fullTakePath && clip.fxSrcKey != 0) {
            // Full-take cache restored: recompute its display and window wet+display from
            // the take (mirrors onJobComplete's full-take path byte-for-byte). Sets
            // fxRenderedKey current -> no render job fires on load.
            std::vector<float> disp = lightRender(full);
            if (disp.size() == full.size()) {
                clip.fxSrcDisplay = std::move(disp);
            } else {
                const size_t n = clip.fxSrcLeft.size();
                clip.fxSrcDisplay.resize(n);
                for (size_t i = 0; i < n; ++i)
                    clip.fxSrcDisplay[i] = 0.5f * (clip.fxSrcLeft[i] + clip.fxSrcRight[i]);
            }
            clip.windowFxFromSrc(clip.dataSrcOffset, static_cast<int>(clip.data.size()));
        } else if (!clip.fxLeft.empty()) {
            bool displaySet = false;
            if (fullTakePath && trimmed) {
                // Legacy save (no persisted full-take cache): the post-load heal will
                // render the FULL take, so window the display from a full-take light
                // render NOW — when the heal lands its (identical, deterministic)
                // display windows to the same samples and nothing moves on screen.
                std::vector<float> disp = lightRender(full);
                const size_t end = static_cast<size_t>(clip.dataSrcOffset) + clip.data.size();
                if (disp.size() == full.size() && end <= disp.size()) {
                    clip.fxDisplay.assign(disp.begin() + clip.dataSrcOffset,
                                          disp.begin() + static_cast<long>(end));
                    displaySet = true;
                }
            }
            if (!displaySet) {
                // Window path IS the steady state here (untrimmed / stretched /
                // normalized / no original): render on the playback buffer, falling
                // back to the full-res mono sum if the light render yields nothing
                // (e.g. only non-C++ effects active).
                std::vector<float> disp = lightRender(clip.getPlaybackData());
                if (disp.size() == static_cast<size_t>(clip.getRenderLength())) {
                    clip.fxDisplay = std::move(disp);
                } else {
                    const size_t n = clip.fxLeft.size();
                    clip.fxDisplay.resize(n);
                    for (size_t i = 0; i < n; ++i)
                        clip.fxDisplay[i] = 0.5f * (clip.fxLeft[i] + clip.fxRight[i]);
                }
            }
        }
    }

    // Data + dataSrcOffset are now finalized: rebuild legacy (old-project) fades into base anchors so
    // they sit on the same audio they were saved against. New projects already loaded their anchors, but
    // still normalize them so a project saved with a sub-8px slanted sliver loads as a clean rest (the
    // legacy path normalizes via clampFades inside rebuildFadeAnchorsFromLegacy).
    if (!clip.fadeAnchorsLoaded) clip.rebuildFadeAnchorsFromLegacy();
    else                          clip.collapseTinyFades();
}

void ProjectManager::ensureClipAudioIds(std::vector<TrackInfo>& tracks) {
    std::unordered_set<std::string> used;
    for (auto& track : tracks) {
        for (auto& clip : track.clips) {
            // Empty id (new/imported/migrated clip) or a collision (a copy that
            // inherited another clip's id) gets a fresh unique id. The collision
            // check guarantees no two live clips ever share sidecar files even if
            // a copy site forgot to clear the id.
            if (clip.audioFileId.empty() || used.count(clip.audioFileId) > 0) {
                clip.audioFileId = juce::Uuid().toString().toStdString();
            }
            used.insert(clip.audioFileId);
        }
    }
}

bool ProjectManager::writeRawFloats(const juce::File& file, const std::vector<float>& data) {
    file.deleteFile();  // fresh file so a shorter write can't leave stale tail bytes
    juce::FileOutputStream stream(file);
    if (!stream.openedOk()) return false;
    if (!data.empty()) {
        if (!stream.write(data.data(), data.size() * sizeof(float))) return false;
    }
    stream.flush();
    return true;
}

bool ProjectManager::readRawFloats(const juce::File& file, std::vector<float>& out,
                                   int expectedSampleCount) {
    if (!file.existsAsFile()) return false;
    juce::FileInputStream stream(file);
    if (!stream.openedOk()) return false;

    const int samplesInFile =
        static_cast<int>(file.getSize() / static_cast<juce::int64>(sizeof(float)));
    const int n = (expectedSampleCount > 0)
                      ? std::min(expectedSampleCount, samplesInFile)
                      : samplesInFile;
    if (n <= 0) { out.clear(); return true; }

    out.resize(n);
    const int wanted = n * static_cast<int>(sizeof(float));
    const int got = stream.read(out.data(), wanted);
    if (got < wanted) out.resize(std::max(0, got) / static_cast<int>(sizeof(float)));
    return true;
}

void ProjectManager::writeClipAudioFiles(const juce::File& projectFolder,
                                         const std::vector<TrackInfo>& tracks) {
    juce::File audioDir = projectFolder.getChildFile("audio");
    audioDir.createDirectory();

    std::unordered_set<std::string> referenced;
    int skipped = 0;

    for (const auto& track : tracks) {
        for (const auto& clip : track.clips) {
            if (clip.audioFileId.empty()) continue;  // ensureClipAudioIds runs first
            const juce::String id(clip.audioFileId);

            // Visible (possibly trimmed) audio - always referenced; write skipped when
            // the ledger proves identical bytes are already on disk (same for all the
            // sidecars below — `referenced` bookkeeping is unconditional either way,
            // so the orphan sweep is unaffected by skips).
            writeRawFloatsIfChanged(audioDir.getChildFile(id + ".f32"), clip.data, skipped);
            referenced.insert((id + ".f32").toStdString());

            // Full original raw voice - written whenever it DIVERGES from the visible
            // audio for ANY reason: a trim window (sizes differ) OR a same-length content
            // swap from conversion / autotune / normalize. operator!= compares size first,
            // then element-wise, so it covers both in one cheap check (negligible next to
            // the write below). This guarantees the pristine voice survives save/reload so
            // re-conversions always translate from the raw input and never compound.
            if (!clip.originalData.empty() && clip.originalData != clip.data) {
                writeRawFloatsIfChanged(audioDir.getChildFile(id + ".orig.f32"), clip.originalData, skipped);
                referenced.insert((id + ".orig.f32").toStdString());
            }

            // Cached instrument audio - only a finished conversion.
            if (!clip.instrumentData.empty() && !clip.convertedInstrument.empty()
                && clip.instrumentProcessingState == AudioClip::InstrumentProcessingState::Done) {
                writeRawFloatsIfChanged(audioDir.getChildFile(id + ".inst.f32"), clip.instrumentData, skipped);
                referenced.insert((id + ".inst.f32").toStdString());
            }

            // Rendered wet effect audio (stereo) - so the clip loads fully-effected
            // with no re-render. Only when a valid wet matches the current dry. The
            // wet is RENDER-length; for a stretched clip it's only useful alongside
            // the persisted stretch buffer below (fxKey folds speedIsHQ). Gates must
            // mirror serializeProjectToJson exactly.
            if (clip.fxRenderedKey != 0
                && clip.fxLeft.size() == static_cast<size_t>(clip.getRenderLength())
                && clip.fxRight.size() == clip.fxLeft.size()
                && (clip.isSpeedNormal() || clip.isSpeedBufferCurrent())) {
                writeRawFloatsIfChanged(audioDir.getChildFile(id + ".fxl.f32"), clip.fxLeft, skipped);
                writeRawFloatsIfChanged(audioDir.getChildFile(id + ".fxr.f32"), clip.fxRight, skipped);
                referenced.insert((id + ".fxl.f32").toStdString());
                referenced.insert((id + ".fxr.f32").toStdString());
            }

            // Full-take wet cache (stereo, trimmed clips only) - so a cut/trimmed clip
            // reloads extend-ready with no post-load heal render (the render that used
            // to visibly snap the waveform after reveal). Gates mirror the JSON side.
            if (clip.isSpeedNormal() && !clip.normalizeRequested && clip.fxSrcKey != 0
                && !clip.fxSrcLeft.empty() && clip.fxSrcLeft.size() == clip.fxSrcRight.size()
                && (clip.fxSrcValidFor(clip.instrumentData) || clip.fxSrcValidFor(clip.originalData))
                && (clip.dataSrcOffset > 0 || clip.data.size() != clip.fxSrcLeft.size())) {
                writeRawFloatsIfChanged(audioDir.getChildFile(id + ".fxsl.f32"), clip.fxSrcLeft, skipped);
                writeRawFloatsIfChanged(audioDir.getChildFile(id + ".fxsr.f32"), clip.fxSrcRight, skipped);
                referenced.insert((id + ".fxsl.f32").toStdString());
                referenced.insert((id + ".fxsr.f32").toStdString());
            }

            // Cached time-stretch buffer - so a stretched clip reloads with the exact
            // buffer (and speedIsHQ key state) it was saved with. Mirrors the JSON side.
            if (!clip.isSpeedNormal() && clip.isSpeedBufferCurrent()) {
                writeRawFloatsIfChanged(audioDir.getChildFile(id + ".spd.f32"), clip.speedData, skipped);
                referenced.insert((id + ".spd.f32").toStdString());
            }
        }
    }

    const int written = static_cast<int>(referenced.size()) - skipped;
    juce::Logger::writeToLog("[Save] sidecars: " + juce::String(written) + " written, "
                             + juce::String(skipped) + " skipped (unchanged)");

    // Sweep orphans: any .f32 not referenced by a current clip (deleted clips,
    // un-trimmed clips whose .orig is gone, cleared instrument caches, etc.).
    for (const auto& entry : juce::RangedDirectoryIterator(audioDir, false, "*.f32",
                                                           juce::File::findFiles)) {
        juce::File f = entry.getFile();
        if (referenced.count(f.getFileName().toStdString()) == 0) {
            f.deleteFile();
        }
    }
}
