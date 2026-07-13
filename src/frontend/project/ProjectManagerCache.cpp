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

struct ProjectAudioCacheEntry {
    std::vector<TrackInfo> tracks;   // fully decoded
    int playheadPosition = 0;
    float bpm = 120.0f;
    int timeSignatureNum = 4;
    int timeSignatureDenom = 4;
    size_t bytes = 0;
    uint64_t lastUsed = 0;
};

ProjectManager::~ProjectManager() = default;  // here so shared_ptr<entry> destructs complete

static size_t computeTracksAudioBytes(const std::vector<TrackInfo>& tracks) {
    size_t total = 0;
    for (const auto& t : tracks)
        for (const auto& c : t.clips)
            total += (c.data.size() + c.originalData.size() + c.instrumentData.size()
                      + c.fxLeft.size() + c.fxRight.size() + c.fxDisplay.size()
                      + c.fxSrcLeft.size() + c.fxSrcRight.size() + c.fxSrcDisplay.size()
                      + c.speedData.size())
                     * sizeof(float);
    return total;
}

bool ProjectManager::getCachedProjectAudio(const juce::File& projectFolder,
                                           std::vector<TrackInfo>& outTracks,
                                           int& outPlayheadPosition, float& outBpm,
                                           int& outTimeSignatureNum, int& outTimeSignatureDenom) {
    std::lock_guard<std::mutex> lk(audioCacheMutex);
    auto it = audioCache.find(projectFolder.getFullPathName());
    if (it == audioCache.end()) return false;
    auto& e = *it->second;
    outTracks = e.tracks;                 // deep copy - cache keeps its pristine copy
    outPlayheadPosition = e.playheadPosition;
    outBpm = e.bpm;
    outTimeSignatureNum = e.timeSignatureNum;
    outTimeSignatureDenom = e.timeSignatureDenom;
    e.lastUsed = ++audioCacheClock;
    return true;
}

void ProjectManager::putCachedProjectAudio(const juce::File& projectFolder,
                                           const std::vector<TrackInfo>& tracks,
                                           int playheadPosition, float bpm,
                                           int timeSignatureNum, int timeSignatureDenom) {
    auto entry = std::make_shared<ProjectAudioCacheEntry>();
    entry->tracks = tracks;               // deep copy
    entry->playheadPosition = playheadPosition;
    entry->bpm = bpm;
    entry->timeSignatureNum = timeSignatureNum;
    entry->timeSignatureDenom = timeSignatureDenom;
    entry->bytes = computeTracksAudioBytes(entry->tracks);

    const juce::String key = projectFolder.getFullPathName();

    std::lock_guard<std::mutex> lk(audioCacheMutex);
    entry->lastUsed = ++audioCacheClock;

    auto it = audioCache.find(key);
    if (it != audioCache.end()) {
        audioCacheBytes -= it->second->bytes;
        it->second = entry;
    } else {
        audioCache.emplace(key, entry);
    }
    audioCacheBytes += entry->bytes;

    // Evict least-recently-used until under budget (keep the just-inserted one).
    while (audioCacheBytes > kAudioCacheBudgetBytes && audioCache.size() > 1) {
        auto victim = audioCache.end();
        uint64_t oldest = std::numeric_limits<uint64_t>::max();
        for (auto i = audioCache.begin(); i != audioCache.end(); ++i) {
            if (i->first == key) continue;
            if (i->second->lastUsed < oldest) { oldest = i->second->lastUsed; victim = i; }
        }
        if (victim == audioCache.end()) break;
        audioCacheBytes -= victim->second->bytes;
        audioCache.erase(victim);
    }
}

void ProjectManager::invalidateProjectCache(const juce::File& projectFolder) {
    std::lock_guard<std::mutex> lk(audioCacheMutex);
    auto it = audioCache.find(projectFolder.getFullPathName());
    if (it != audioCache.end()) {
        audioCacheBytes -= it->second->bytes;
        audioCache.erase(it);
    }
}

void ProjectManager::clearProjectCache() {
    std::lock_guard<std::mutex> lk(audioCacheMutex);
    audioCache.clear();
    audioCacheBytes = 0;
}

void ProjectManager::stopPreloading() {
    preloadCancelled.store(true);
    preloadPool.removeAllJobs(false, 2000);  // drop queued; running jobs bail between clips
}

void ProjectManager::preloadProjectsAsync() {
    preloadCancelled.store(false);

    // Snapshot the project list on the message thread (already most-recent first).
    std::vector<Project> projects = cachedProjects;

    for (const auto& project : projects) {
        const juce::String key = project.projectFolder.getFullPathName();

        // Skip if already cached or already being decoded by another worker.
        {
            std::lock_guard<std::mutex> lk(audioCacheMutex);
            if (audioCache.count(key) > 0) continue;
            if (preloadInFlight.count(key) > 0) continue;
            preloadInFlight.insert(key);
        }

        preloadPool.addJob([this, project, key]() {
            // Skip projects mid-save (file could be torn) and honor shutdown.
            if (!preloadCancelled.load() && !hasPendingSaveFor(project.projectFolder)) {
                std::vector<TrackInfo> tracks;
                int playhead = 0; float bpm = 120.0f; int tsNum = 4, tsDenom = 4;
                if (loadProjectMetadataOnly(project, tracks, playhead, bpm, tsNum, tsDenom)) {
                    bool aborted = false;
                    for (auto& track : tracks) {
                        for (auto& clip : track.clips) {
                            if (preloadCancelled.load()) { aborted = true; break; }
                            // Decodes AND finalizes (instrument promotion, stretch/wet/
                            // display caches) — cached clips are reveal-ready as-is.
                            decodeClipAudio(clip, track.instrumentName);
                        }
                        if (aborted) break;
                    }
                    if (!aborted)
                        putCachedProjectAudio(project.projectFolder, tracks,
                                              playhead, bpm, tsNum, tsDenom);
                }
            }
            std::lock_guard<std::mutex> lk(audioCacheMutex);
            preloadInFlight.erase(key);
        });
    }
}

void ProjectManager::generateThumbnail(Project& project, const std::vector<TrackInfo>& tracks) {
    const int width = 200;
    const int height = 100;
    const int trackHeight = height / std::max(1, static_cast<int>(tracks.size()));

    juce::Image thumbnail(juce::Image::ARGB, width, height, true);
    juce::Graphics g(thumbnail);

    // Background
    g.fillAll(juce::Colour(0xff1e1e1e));

    // Find max length across all tracks
    int maxLength = 0;
    for (const auto& track : tracks) {
        maxLength = std::max(maxLength, track.getTotalLength());
    }

    if (maxLength == 0) {
        // Empty project - draw placeholder
        g.setColour(juce::Colour(0xff3d3d3d));
        g.drawRect(0, 0, width, height, 1);
    } else {
        const float pixelsPerSample = static_cast<float>(width) / static_cast<float>(maxLength);

        // Draw each track
        for (size_t trackIdx = 0; trackIdx < tracks.size(); trackIdx++) {
            const auto& track = tracks[trackIdx];
            int y = static_cast<int>(trackIdx) * trackHeight;

            // Track separator
            g.setColour(juce::Colour(0xff2d2d2d));
            g.drawHorizontalLine(y, 0.0f, static_cast<float>(width));

            // Draw clips
            g.setColour(juce::Colour(0xff4a9eff).withAlpha(0.8f));
            for (const auto& clip : track.clips) {
                int clipX = static_cast<int>(clip.startPosition * pixelsPerSample);
                int clipWidth = std::max(1, static_cast<int>(clip.data.size() * pixelsPerSample));

                // Draw simplified waveform
                g.fillRect(clipX, y + 2, clipWidth, trackHeight - 4);
            }
        }
    }

    // Save thumbnail
    juce::PNGImageFormat pngFormat;
    juce::FileOutputStream stream(project.thumbnailFile);
    if (stream.openedOk()) {
        pngFormat.writeImageToStream(thumbnail, stream);
    }

    project.thumbnail = thumbnail;
    project.thumbnailLoaded = true;
}

juce::Image ProjectManager::loadThumbnail(const Project& project) {
    if (project.thumbnailFile.existsAsFile()) {
        return juce::ImageFileFormat::loadFrom(project.thumbnailFile);
    }
    return juce::Image();
}
