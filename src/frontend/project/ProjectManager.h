#pragma once

#include <juce_core/juce_core.h>
#include <juce_graphics/juce_graphics.h>
#include "project/Project.h"
#include "common/ColorPalette.h"
#include <vector>
#include <functional>
#include <memory>
#include <mutex>
#include <condition_variable>
#include <unordered_set>
#include <unordered_map>
#include <atomic>

// Forward declaration
struct TrackInfo;
struct AudioClip;
struct ProjectAudioCacheEntry;  // defined in ProjectManager.cpp (holds decoded tracks)

class ProjectManager {
public:
    static ProjectManager& getInstance();

    // Directory management
    juce::File getProjectsDirectory() const;
    juce::File getTrashDirectory() const;
    void ensureProjectsDirectoryExists();
    void ensureTrashDirectoryExists();

    // Project discovery
    std::vector<Project> discoverProjects();
    void refreshProjectList();
    const std::vector<Project>& getCachedProjects() const { return cachedProjects; }

    // CRUD operations
    Project createNewProject(const std::string& name,
                            const juce::Colour& initialAccentColor = SonoraColors::defaultAccent);
    bool deleteProject(const Project& project);  // Moves to trash
    bool renameProject(Project& project, const std::string& newName);
    bool duplicateProject(const Project& source, const std::string& newName);

    // Trash operations
    bool moveToTrash(const Project& project);
    bool restoreFromTrash(const Project& project);
    bool permanentlyDeleteProject(const Project& project);
    void emptyTrash();
    void cleanupOldTrashedProjects();  // Removes projects older than 30 days
    std::vector<Project> discoverTrashedProjects();
    void refreshTrashList();
    const std::vector<Project>& getCachedTrashedProjects() const { return cachedTrashedProjects; }

    static constexpr int TRASH_RETENTION_DAYS = 30;

    // Check if project name already exists
    bool projectNameExists(const std::string& name) const;

    // Generate unique project name
    std::string generateUniqueProjectName(const std::string& baseName) const;

    // Save/Load project data (the actual audio content)
    bool saveProjectData(const Project& project,
                         const std::vector<TrackInfo>& tracks,
                         int playheadPosition,
                         float bpm,
                         int timeSignatureNum,
                         int timeSignatureDenom);

    // Compute JSON string for the project (CPU only, safe on any thread).
    juce::String serializeProjectToJson(const std::vector<TrackInfo>& tracks,
                                        int playheadPosition,
                                        float bpm,
                                        int timeSignatureNum,
                                        int timeSignatureDenom,
                                        double& outMaxDuration);

    // Update in-memory cached metadata and write the .metadata.json sidecar.
    // Must be called on the message thread.
    void updateCachedMetadataAfterSave(const Project& project,
                                       const std::vector<TrackInfo>& tracks,
                                       float bpm,
                                       int timeSignatureNum,
                                       int timeSignatureDenom,
                                       double maxDuration);

    bool loadProjectData(const Project& project,
                         std::vector<TrackInfo>& outTracks,
                         int& outPlayheadPosition,
                         float& outBpm,
                         int& outTimeSignatureNum,
                         int& outTimeSignatureDenom);

    // Load all of a project's structure (tracks, clips, effects, fades, color, etc.)
    // EXCEPT clip audio data, which is left base64-encoded in clip.pendingAudioBase64
    // / pendingInstrumentBase64 for later off-thread decoding via decodeClipAudio.
    bool loadProjectMetadataOnly(const Project& project,
                                 std::vector<TrackInfo>& outTracks,
                                 int& outPlayheadPosition,
                                 float& outBpm,
                                 int& outTimeSignatureNum,
                                 int& outTimeSignatureDenom);

    // Decode one clip's pending audio (binary sidecar file if present, else
    // legacy base64) into clip.data / originalData / instrumentData, then FINALIZE
    // the clip to its steady state: promote the cached instrument audio when it
    // matches the track's instrument, restore the stretch buffer and wet caches,
    // and compute the wet display exactly as the render pipeline would — so the
    // first paint after a project load already shows the final waveform and no
    // post-load render can reshape it. Safe to call from any thread (operates only
    // on the passed AudioClip); must be called at most ONCE per loaded clip.
    void decodeClipAudio(AudioClip& clip, const std::string& trackInstrumentName);

    // ---- Binary sidecar audio (clip audio stored as raw float32 files in the
    //      project's audio/ subfolder, instead of base64 inside project.sonora) ----

    // Assign a fresh unique audioFileId to any clip whose id is empty OR collides
    // with one already used in this pass. Run on the LIVE tracks before snapshot.
    static void ensureClipAudioIds(std::vector<TrackInfo>& tracks);

    // Write each clip's audio (data + .orig when trimmed + .inst when converted)
    // to projectFolder/audio/<audioFileId>.f32, then delete orphaned files no
    // longer referenced by any clip. Run on a worker thread (does file I/O).
    static void writeClipAudioFiles(const juce::File& projectFolder,
                                    const std::vector<TrackInfo>& tracks);

    // Raw little-endian float32 I/O helpers.
    static bool writeRawFloats(const juce::File& file, const std::vector<float>& data);
    static bool readRawFloats(const juce::File& file, std::vector<float>& out,
                              int expectedSampleCount);

    // ---- Project-JSON write ledger (quit fast path) ----
    // Record a successful project.sonora write / test whether this exact JSON is what
    // we last wrote there (content hash + on-disk size/mtime recorded at our write).
    // Lets quickSaveOnQuit skip the final inline JSON+thumbnail when nothing changed;
    // any doubt (no record, mismatch, touched file) reports "changed" -> full write.
    static void noteProjectJsonWritten(const juce::File& file, const juce::String& json);
    static bool projectJsonUnchanged(const juce::File& file, const juce::String& json);

    // ---- Async save subsystem ----
    struct PendingSave {
        juce::File projectFile;
        juce::File thumbnailFile;
        juce::String json;        // pre-serialized on the message thread
        juce::Image thumbnail;    // ref-counted; safe to hand to worker
    };

    // Enqueue a save job. Returns immediately; work happens on a background worker.
    // When the write completes, onProjectSaved (if set) fires on the message thread.
    void enqueueAsyncSave(PendingSave job);

    // Heavier async save where serialization (base64 encoding included) also
    // happens on the worker. Caller hands over an owned track snapshot so the
    // message thread can return immediately. Used to keep editor->home
    // transitions visually instant.
    struct PendingFullSave {
        Project project;                       // value copy (small; thumbnail Image is ref-counted)
        std::vector<TrackInfo> tracks;         // owned snapshot - serializer reads this
        int playheadPosition = 0;
        float bpm = 120.0f;
        int timeSignatureNum = 4;
        int timeSignatureDenom = 4;
        juce::Image thumbnail;                 // captured on msg thread
    };

    void enqueueFullAsyncSave(PendingFullSave job);

    // Best-effort block until all enqueued save jobs have completed (or timeout).
    void waitForPendingSaves(int timeoutMs);

    // True if a save for this project's folder is currently queued or running.
    bool hasPendingSaveFor(const juce::File& projectFolder) const;

    // Cheap duration walk - sums clip start+length to seconds. No encoding.
    static double computeMaxDurationFromTracks(const std::vector<TrackInfo>& tracks);

    // ---- Decoded-audio preload cache (for INSTANT project opens) ----
    // While the home screen is up, preloadProjectsAsync() decodes projects into
    // an in-memory cache so a click can build the editor synchronously with no
    // background decode and no empty/"Loading" screen.

    // Copy the cached decoded tracks for a project into the out params. Returns
    // false (cache miss) if not present. Bumps the entry's LRU recency on hit.
    bool getCachedProjectAudio(const juce::File& projectFolder,
                               std::vector<TrackInfo>& outTracks,
                               int& outPlayheadPosition, float& outBpm,
                               int& outTimeSignatureNum, int& outTimeSignatureDenom);

    // Store (deep copy of) a project's fully decoded tracks. Evicts least-
    // recently-used entries if the total exceeds the byte budget.
    void putCachedProjectAudio(const juce::File& projectFolder,
                               const std::vector<TrackInfo>& tracks,
                               int playheadPosition, float bpm,
                               int timeSignatureNum, int timeSignatureDenom);

    void invalidateProjectCache(const juce::File& projectFolder);
    void clearProjectCache();

    // Kick off background decoding of all known projects (most-recent first)
    // into the cache. Idempotent: already-cached / in-flight / mid-save projects
    // are skipped. Call on the message thread when the home screen is shown.
    void preloadProjectsAsync();

    // Stop background preloading promptly (call on app shutdown so quit stays
    // fast): signals running jobs to bail between clips and drops queued ones.
    void stopPreloading();

    // Look up a project in the cached list by name. Returns nullptr if missing.
    const Project* findProjectByName(const std::string& name) const;

    // Thumbnail management
    void generateThumbnail(Project& project, const std::vector<TrackInfo>& tracks);
    juce::Image loadThumbnail(const Project& project);

    // Sorting
    enum class SortOrder { ByDateModified, ByDateCreated, ByName };
    void sortProjects(SortOrder order);
    void sortTrashedProjects(SortOrder order);
    SortOrder getCurrentSortOrder() const { return currentSortOrder; }
    SortOrder getCurrentTrashSortOrder() const { return currentTrashSortOrder; }

    // Callbacks
    std::function<void()> onProjectListChanged;

    // Fires on the message thread after an async save completes.
    // Receives the project's folder so listeners can match it to a card.
    std::function<void(const juce::File& projectFolder)> onProjectSaved;

private:
    ProjectManager() = default;
    ~ProjectManager();  // defined in .cpp (cache entry type is complete there)
    ProjectManager(const ProjectManager&) = delete;
    ProjectManager& operator=(const ProjectManager&) = delete;

    // ---- Preload cache state ----
    std::unordered_map<juce::String, std::shared_ptr<ProjectAudioCacheEntry>> audioCache;
    mutable std::mutex audioCacheMutex;
    std::unordered_set<juce::String> preloadInFlight;  // folders a worker is decoding
    uint64_t audioCacheClock = 0;                       // monotonic LRU stamp
    size_t audioCacheBytes = 0;                         // total bytes currently cached
    static constexpr size_t kAudioCacheBudgetBytes = (size_t)1536 * 1024 * 1024;  // ~1.5 GB
    std::atomic<bool> preloadCancelled { false };
    juce::ThreadPool preloadPool { 2 };

    std::vector<Project> cachedProjects;
    std::vector<Project> cachedTrashedProjects;
    SortOrder currentSortOrder = SortOrder::ByDateModified;
    SortOrder currentTrashSortOrder = SortOrder::ByDateModified;

    // Async-save infrastructure. Single worker thread = strict FIFO + no file races.
    juce::ThreadPool savePool { 1 };
    mutable std::mutex saveMutex;
    std::unordered_set<juce::String> inFlightFolders;
    std::condition_variable saveDoneCv;
};
