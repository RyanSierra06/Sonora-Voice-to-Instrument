#ifndef AUDIO_RECORDER_HPP
#define AUDIO_RECORDER_HPP

#include <vector>
#include <mutex>
#include <atomic>
#include <portaudio.h>

class AudioRecorder {
public:
    AudioRecorder();
    ~AudioRecorder();

    bool initialize();
    void cleanup();

    // Request microphone permission by briefly opening a stream (call at startup)
    static void requestMicrophonePermission();

    // True if requestMicrophonePermission already initialized PortAudio and
    // left it active. Lets MainComponent skip a redundant Pa_Initialize at
    // startup (saves 50-200 ms on macOS).
    static bool wasPortAudioPreInitialized();

    bool startRecording();
    void stopRecording();
    bool isRecording() const { return recording; }

    std::vector<float> getRecordedData() const;
    void clearRecordedData();
    size_t getRecordedSampleCount() const { return writePosition.load(std::memory_order_acquire); }

    // Get current recording buffer for real-time visualization
    std::vector<float> getCurrentBuffer() const;
    float getInputLevel() const { return inputLevel.load(std::memory_order_relaxed); }

    double getSampleRate() const { return sampleRate; }

    // Device selection
    static int getDefaultInputDeviceIndex();
    static std::vector<std::pair<int, std::string>> getAvailableInputDevices();
    void setInputDevice(int deviceIndex);
    int getInputDevice() const { return selectedInputDevice; }

    // Input monitoring (hear yourself while recording)
    void setMonitoringEnabled(bool enabled);
    bool isMonitoringEnabled() const { return monitoringEnabled; }
    void setMonitoringOutputDevice(int deviceIndex);
    void setMonitoringVolume(float volume) { monitoringVolume = volume; }

    // Playback during recording (overdub) - hear existing tracks while recording
    void setPlaybackData(const std::vector<float>& data, unsigned long startPosition = 0);
    void clearPlaybackData();
    void setPlaybackVolume(float volume) { playbackVolume = volume; }

private:
    static int audioCallback(const void* inputBuffer, void* outputBuffer,
                            unsigned long framesPerBuffer,
                            const PaStreamCallbackTimeInfo* timeInfo,
                            PaStreamCallbackFlags statusFlags,
                            void* userData);

    PaStream* stream;
    std::vector<float> recordedData;  // Pre-allocated to maxFrames
    std::atomic<size_t> writePosition{0};  // Lock-free write index (audio thread only)
    mutable std::mutex dataMutex;  // Only used for playback data now
    std::atomic<bool> recording;
    double sampleRate;
    unsigned int maxFrames;
    int selectedInputDevice;  // PortAudio device index (-1 = use default)
    int inputChannelCount{1};
    std::atomic<float> inputLevel{0.0f};

    // Monitoring support
    std::atomic<bool> monitoringEnabled{true};  // Default to enabled
    std::atomic<float> monitoringVolume{1.0f};
    int monitoringOutputDevice{-1};  // -1 = use default output device

    // Playback during recording (overdub support)
    std::vector<float> playbackData;
    std::atomic<unsigned long> playbackPosition{0};
    std::atomic<float> playbackVolume{1.0f};
    mutable std::mutex playbackMutex;
    bool hasPlaybackData{false};
};

#endif // AUDIO_RECORDER_HPP
