#ifndef AUDIO_PLAYER_HPP
#define AUDIO_PLAYER_HPP

#include <vector>
#include <memory>
#include <mutex>
#include <atomic>
#include <array>
#include <portaudio.h>
#include <juce_audio_basics/juce_audio_basics.h>
#include "fx/EffectSystem.h"

struct PlaybackTrack {
    // Stereo audio. Effects are baked per-clip into this buffer upstream
    // (renderToBuffer → pedalboard), so the player has no live effect chain.
    StereoBuffer data;
    std::atomic<float> volume{1.0f};
    std::atomic<bool> muted{false};
};

class AudioPlayer {
public:
    AudioPlayer();
    ~AudioPlayer();
    
    bool initialize();
    void cleanup();
    
    // Add track and return its index
    size_t addTrack(const StereoBuffer& trackData, float volume = 1.0f, bool muted = false);
    void clearTracks();

    // Swap a single track's audio buffer in place WITHOUT resetting playbackPosition.
    // Used for seamless tempo updates during playback (no clear/re-add gap).
    void replaceTrackData(size_t trackIndex, StereoBuffer data);

    // Atomically swap the ENTIRE track set with no clear window: the old tracks keep
    // playing until the swap lands, playbackPosition is preserved (clamped if the
    // project shrank), and maxLength is updated under the same brief lock. Used so
    // structural edits during playback never gap to silence or stop the transport.
    struct PlayerTrackInit {
        StereoBuffer data;
        float volume = 1.0f;
        bool muted = false;
    };
    void replaceAllTracks(std::vector<PlayerTrackInit> newTracks);

    // Real-time volume/mute control
    void setTrackVolume(size_t trackIndex, float volume);
    void setTrackMuted(size_t trackIndex, bool muted);

    bool startPlayback();
    void stopPlayback();
    bool isPlaying() const;
    
    void setPosition(unsigned long position) { playbackPosition = position; }
    unsigned long getPosition() const { return playbackPosition; }
    unsigned long getMaxLength() const { return maxLength; }
    
    double getSampleRate() const { return sampleRate; }
    
    size_t getTrackCount() const;

    // Device selection
    static std::vector<std::pair<int, std::string>> getAvailableOutputDevices();
    void setOutputDevice(int deviceIndex);
    int getOutputDevice() const { return selectedOutputDevice; }

    // Metronome control (independent of playback)
    bool startMetronome();
    void stopMetronome();
    void setBPM(float newBpm) { bpm = newBpm; }
    void setMetronomeVolume(float vol) { metronomeVolume = vol; }
    void setTimeSignature(int numerator, int denominator) { beatsPerBar = numerator; beatUnit = denominator; }
    bool isMetronomeRunning() const;
    float getBPM() const { return bpm; }
    int getBeatsPerBar() const { return beatsPerBar; }
    int getBeatUnit() const { return beatUnit; }

    // Count-in support: the metronome's sample counter (advances in metronomeCallback)
    // and the realign hook for resetting beat 0 to "now" without reopening the stream.
    unsigned long getMetronomePosition() const { return metronomePosition; }
    void resetMetronomeCount() { metronomePosition = 0; }

    // Phase-lock the click grid to the timeline: set the counter so the metronome's
    // beat 0 corresponds to sample 0 of the song (clicks then fall on the ruler grid).
    void setMetronomePosition(unsigned long p) { metronomePosition = p; }

    // Samples per metronome click (one counted beat), matching metronomeCallback's math
    // for both simple and compound meters. Used to time a DAW-style count-in.
    double getSamplesPerBeat() const {
        double currentBpm = bpm.load();
        if (currentBpm < 1.0) currentBpm = 120.0;
        int n = beatsPerBar.load();
        int unit = beatUnit.load();
        if (n < 1) n = 4;
        if (unit < 1) unit = 4;
        const bool isCompound = (unit == 8) && (n >= 6) && (n % 3 == 0);
        if (isCompound) {
            // BPM is the dotted-quarter pulse; each pulse is 3 eighth-note clicks
            return ((60.0 / currentBpm) * 44100.0) / 3.0;
        }
        const double beatMultiplier = 4.0 / static_cast<double>(unit);
        return (60.0 / currentBpm) * 44100.0 * beatMultiplier;
    }

    // One-shot preview (independent PERSISTENT stream — does NOT touch transport/playback state).
    // The stream is opened once on first preview and kept alive; previewing another clip is a cheap
    // buffer swap (no per-click PortAudio open/close, which froze the UI thread and crashed CoreAudio).
    // Used to audition library clips in the FX browser before adding them.
    void previewClip(const std::vector<float>& monoSamples, float volume = 0.9f);

    // Like previewClip, but crossfades from whatever is currently playing into the new buffer over
    // xfSamples (equal-power) instead of hard-cutting. Used by the note editor so moving between
    // notes is one smooth stream, not a stop/start on every pitch.
    void previewClipCrossfade(const std::vector<float>& monoSamples, float volume, int xfSamples);
    void stopPreview();    // silence the preview (keeps the stream open for instant reuse)
    void closePreview();   // silence AND close the stream (call on panel close / app shutdown)
    bool isPreviewPlaying() const;

private:
    static int audioCallback(const void* inputBuffer, void* outputBuffer,
                            unsigned long framesPerBuffer,
                            const PaStreamCallbackTimeInfo* timeInfo,
                            PaStreamCallbackFlags statusFlags,
                            void* userData);

    static int metronomeCallback(const void* inputBuffer, void* outputBuffer,
                                 unsigned long framesPerBuffer,
                                 const PaStreamCallbackTimeInfo* timeInfo,
                                 PaStreamCallbackFlags statusFlags,
                                 void* userData);

    static int previewCallback(const void* inputBuffer, void* outputBuffer,
                               unsigned long framesPerBuffer,
                               const PaStreamCallbackTimeInfo* timeInfo,
                               PaStreamCallbackFlags statusFlags,
                               void* userData);

    PaStream* stream;
    PaStream* metronomeStream;
    PaStream* previewStream;
    std::vector<std::unique_ptr<PlaybackTrack>> tracks;
    mutable std::mutex tracksMutex;
    std::atomic<bool> playing;
    std::atomic<unsigned long> playbackPosition;
    // Atomic: the audio callback reads it without tracksMutex on the try-lock-failure path.
    std::atomic<unsigned long> maxLength;
    double sampleRate;
    int selectedOutputDevice;  // PortAudio device index (-1 = use default)

    // Metronome state (independent stream)
    std::atomic<bool> metronomeRunning{false};
    std::atomic<unsigned long> metronomePosition{0};
    std::atomic<float> bpm{120.0f};
    std::atomic<float> metronomeVolume{0.7f};
    std::atomic<int> beatsPerBar{4};  // Time signature numerator (e.g., 4 in 4/4)
    std::atomic<int> beatUnit{4};      // Time signature denominator (e.g., 4 in 4/4)

    // Preview state (independent stream — one-shot clip audition)
    std::vector<float> previewData;          // mono samples, copied under previewMutex
    mutable std::mutex previewMutex;
    std::atomic<bool> previewPlaying{false};
    std::atomic<unsigned long> previewPosition{0};
    std::atomic<float> previewVolume{0.9f};

    // Crossfade slot: the note that was playing when a new one started, faded out under the
    // incoming note over previewXfRemaining samples. Guarded by previewMutex (read in callback).
    std::vector<float> previewPrevData;
    unsigned long previewPrevPos = 0;
    int previewXfRemaining = 0;               // samples left in the current crossfade (0 = none)
    int previewXfTotal = 0;                   // crossfade length, for the fade ratio
};

#endif // AUDIO_PLAYER_HPP

