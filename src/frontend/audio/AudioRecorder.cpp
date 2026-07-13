#include "audio/AudioRecorder.hpp"
#include "app/MicrophonePermission.h"
#include <iostream>
#include <algorithm>
#include <cmath>
#include <cstring>

AudioRecorder::AudioRecorder()
    : stream(nullptr), recording(false), sampleRate(44100.0), maxFrames(44100 * 600), selectedInputDevice(-1),
      monitoringEnabled(true), monitoringVolume(1.0f), monitoringOutputDevice(-1) { // 10 minutes max, -1 = use default device
    recordedData.resize(maxFrames, 0.0f);  // Pre-allocate for lock-free writing
}

AudioRecorder::~AudioRecorder() {
    cleanup();
}

bool AudioRecorder::initialize() {
    // PortAudio initialization is handled globally by MainComponent
    // This avoids conflicts when both recorder and player are active simultaneously
    return true;
}

namespace {
    bool s_portaudioPreInitialized = false;
}

bool AudioRecorder::wasPortAudioPreInitialized() {
    return s_portaudioPreInitialized;
}

void AudioRecorder::requestMicrophonePermission() {
    const bool granted = MicrophonePermission::requestAccess();
    if (!granted) {
        std::cerr << "Microphone permission denied by macOS." << std::endl;
        return;
    }

    // Initialize PortAudio - leave it initialized so MainComponent's ctor
    // doesn't have to pay the init cost again.
    PaError err = Pa_Initialize();
    if (err != paNoError) {
        return;
    }
    s_portaudioPreInitialized = true;

    // Try to open an input stream - this triggers the macOS permission dialog
    PaStreamParameters inputParameters;
    inputParameters.device = Pa_GetDefaultInputDevice();
    if (inputParameters.device != paNoDevice) {
        inputParameters.channelCount = 1;
        inputParameters.sampleFormat = paFloat32;
        const PaDeviceInfo* deviceInfo = Pa_GetDeviceInfo(inputParameters.device);
        if (deviceInfo == nullptr) {
            return;
        }
        inputParameters.suggestedLatency = deviceInfo->defaultLowInputLatency;
        inputParameters.hostApiSpecificStreamInfo = nullptr;

        PaStream* testStream = nullptr;
        err = Pa_OpenStream(
            &testStream,
            &inputParameters,
            nullptr,
            deviceInfo->defaultSampleRate > 0.0 ? deviceInfo->defaultSampleRate : 44100.0,
            512,
            paClipOff,
            nullptr,  // No callback needed
            nullptr
        );

        if (err == paNoError && testStream != nullptr) {
            Pa_StartStream(testStream);
            Pa_StopStream(testStream);
            Pa_CloseStream(testStream);
        }
    }
    // Intentionally do NOT call Pa_Terminate here - MainComponent will reuse
    // the initialized state and Pa_Terminate at app shutdown.
}

void AudioRecorder::cleanup() {
    stopRecording();
    if (stream != nullptr) {
        Pa_CloseStream(stream);
        stream = nullptr;
    }
    // Don't terminate PortAudio here - let AudioPlayer handle it
    // or use a shared manager
}

bool AudioRecorder::startRecording() {
    if (recording) {
        return false;
    }
    
    // If stream is already open, just start it (much faster than opening a new stream)
    if (stream != nullptr) {
        PaError err = Pa_IsStreamActive(stream);
        if (err == 1) {
            // Stream is already active
            return false;
        }

        // Clear recorded data before starting (lock-free)
        writePosition.store(0, std::memory_order_release);
        inputLevel.store(0.0f, std::memory_order_relaxed);

        recording = true;
        err = Pa_StartStream(stream);
        if (err != paNoError) {
            std::cerr << "PortAudio error starting stream: " << Pa_GetErrorText(err) << std::endl;
            recording = false;
            return false;
        }

        return true;
    }
    
    // Stream not open yet - open it now (first time only)
    PaError err;
    PaStreamParameters inputParameters;
    PaStreamParameters outputParameters;
    PaStreamParameters* outputParamsPtr = nullptr;

    int inputDevice = selectedInputDevice;
    int deviceCount = Pa_GetDeviceCount();

    if (inputDevice >= 0) {
        if (deviceCount <= 0 || inputDevice >= deviceCount) {
            std::cerr << "Warning: selected input device is no longer available, falling back to default input."
                      << std::endl;
            inputDevice = -1;
        } else {
            const PaDeviceInfo* selectedInfo = Pa_GetDeviceInfo(inputDevice);
            if (selectedInfo == nullptr || selectedInfo->maxInputChannels <= 0) {
                std::cerr << "Warning: selected input device has no usable input channels, falling back to default input."
                          << std::endl;
                inputDevice = -1;
            }
        }
    }

    if (inputDevice < 0) {
        inputDevice = Pa_GetDefaultInputDevice();
        if (inputDevice == paNoDevice) {
            auto availableDevices = getAvailableInputDevices();
            if (!availableDevices.empty()) {
                inputDevice = availableDevices.front().first;
                std::cerr << "Warning: default input device unavailable, falling back to first available input device."
                          << std::endl;
            }
        }
    }

    inputParameters.device = inputDevice;

    if (inputParameters.device == paNoDevice) {
        std::cerr << "Error: No input device available." << std::endl;
        return false;
    }

    const PaDeviceInfo* inputDeviceInfo = Pa_GetDeviceInfo(inputParameters.device);
    if (inputDeviceInfo == nullptr) {
        std::cerr << "Error: Could not get device info for input device." << std::endl;
        return false;
    }

    inputParameters.sampleFormat = paFloat32;
    inputParameters.suggestedLatency = inputDeviceInfo->defaultLowInputLatency;
    inputParameters.hostApiSpecificStreamInfo = nullptr;

    // Only open an output side when we actually need monitoring or overdub playback.
    bool needsOutputStream = monitoringEnabled.load(std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lock(playbackMutex);
        needsOutputStream = needsOutputStream || hasPlaybackData;
    }

    if (needsOutputStream) {
        if (monitoringOutputDevice >= 0) {
            outputParameters.device = monitoringOutputDevice;
        } else {
            outputParameters.device = Pa_GetDefaultOutputDevice();
        }

        if (outputParameters.device != paNoDevice) {
            outputParameters.channelCount = 1; // Mono
            outputParameters.sampleFormat = paFloat32;
            const PaDeviceInfo* outputDeviceInfo = Pa_GetDeviceInfo(outputParameters.device);
            if (outputDeviceInfo == nullptr) {
                std::cerr << "Error: Could not get device info for monitoring output device." << std::endl;
                // Continue without output monitoring rather than failing entirely
            } else {
                outputParameters.suggestedLatency = outputDeviceInfo->defaultLowOutputLatency;
                outputParameters.hostApiSpecificStreamInfo = nullptr;
                outputParamsPtr = &outputParameters;
            }
        }
    }

    const int maxInputChannels = std::max(1, inputDeviceInfo->maxInputChannels);
    const int stereoChannels = std::min(2, maxInputChannels);
    const double deviceDefaultSampleRate = inputDeviceInfo->defaultSampleRate > 0.0
        ? inputDeviceInfo->defaultSampleRate
        : 44100.0;
    const std::vector<double> candidateSampleRates = {
        44100.0,
        48000.0,
        deviceDefaultSampleRate
    };
    bool streamOpened = false;
    int openedChannelCount = 1;
    double openedSampleRate = 44100.0;
    auto tryOpenStream = [&](int attemptChannels, double attemptSampleRate) {
        inputParameters.channelCount = attemptChannels;

        err = Pa_OpenStream(
            &stream,
            &inputParameters,
            outputParamsPtr,  // Enable output for monitoring
            attemptSampleRate,
            128, // framesPerBuffer - reduced from 512 for lower latency
            paClipOff,
            audioCallback,
            this
        );

        if (err == paNoError) {
            openedChannelCount = attemptChannels;
            openedSampleRate = attemptSampleRate;
            return true;
        }

        stream = nullptr;
        return false;
    };

    for (double rate : candidateSampleRates) {
        if (rate <= 0.0) continue;
        if (tryOpenStream(maxInputChannels, rate)
            || (stereoChannels != maxInputChannels && tryOpenStream(stereoChannels, rate))
            || (1 != stereoChannels && 1 != maxInputChannels && tryOpenStream(1, rate))) {
            streamOpened = true;
            break;
        }
    }

    if (!streamOpened) {
        std::cerr << "PortAudio error opening stream: " << Pa_GetErrorText(err) << std::endl;
        return false;
    }

    inputChannelCount = openedChannelCount;
    sampleRate = openedSampleRate;
    if (const PaStreamInfo* streamInfo = Pa_GetStreamInfo(stream)) {
        if (streamInfo->sampleRate > 0.0) {
            sampleRate = streamInfo->sampleRate;
        }
    }

    std::cerr << "Recording input device: " << inputDeviceInfo->name
              << " channels=" << inputChannelCount
              << " sampleRate=" << sampleRate
              << std::endl;

    // Clear recorded data before starting (lock-free)
    writePosition.store(0, std::memory_order_release);
    inputLevel.store(0.0f, std::memory_order_relaxed);

    recording = true;
    err = Pa_StartStream(stream);
    if (err != paNoError) {
        std::cerr << "PortAudio error starting stream: " << Pa_GetErrorText(err) << std::endl;
        recording = false;
        Pa_CloseStream(stream);
        stream = nullptr;
        return false;
    }
    
    return true;
}

void AudioRecorder::stopRecording() {
    if (!recording) {
        return;
    }
    
    recording = false;
    inputLevel.store(0.0f, std::memory_order_relaxed);
    
    if (stream != nullptr) {
        // Just stop the stream, but keep it open for faster restart
        // Only close the stream in cleanup() to avoid delay on next start
        PaError err = Pa_StopStream(stream);
        if (err != paNoError) {
            std::cerr << "PortAudio error stopping stream: " << Pa_GetErrorText(err) << std::endl;
        }
        // Don't close stream here - keep it open for faster restart
    }
}

std::vector<float> AudioRecorder::getRecordedData() const {
    size_t pos = writePosition.load(std::memory_order_acquire);
    return std::vector<float>(recordedData.begin(), recordedData.begin() + pos);
}

void AudioRecorder::clearRecordedData() {
    writePosition.store(0, std::memory_order_release);
}

std::vector<float> AudioRecorder::getCurrentBuffer() const {
    size_t pos = writePosition.load(std::memory_order_acquire);
    return std::vector<float>(recordedData.begin(), recordedData.begin() + pos);
}

int AudioRecorder::audioCallback(const void* inputBuffer, void* outputBuffer,
                                 unsigned long framesPerBuffer,
                                 const PaStreamCallbackTimeInfo* timeInfo,
                                 PaStreamCallbackFlags statusFlags,
                                 void* userData) {
    AudioRecorder* recorder = static_cast<AudioRecorder*>(userData);

    if (!recorder->recording) {
        // Clear output buffer if monitoring
        if (outputBuffer != nullptr) {
            float* output = static_cast<float*>(outputBuffer);
            for (unsigned long i = 0; i < framesPerBuffer; i++) {
                output[i] = 0.0f;
            }
        }
        return paContinue;
    }

    const float* input = static_cast<const float*>(inputBuffer);

    // Guard against null input buffer (can happen on device errors)
    if (input == nullptr) {
        recorder->inputLevel.store(0.0f, std::memory_order_relaxed);
        if (outputBuffer != nullptr) {
            float* output = static_cast<float*>(outputBuffer);
            for (unsigned long i = 0; i < framesPerBuffer; i++) {
                output[i] = 0.0f;
            }
        }
        return paContinue;
    }

    const int channelCount = std::max(1, recorder->inputChannelCount);
    float blockPeak = 0.0f;

    const float previousLevel = recorder->inputLevel.load(std::memory_order_relaxed);

    // Record the input data (lock-free: only audio thread writes to this region)
    {
        size_t pos = recorder->writePosition.load(std::memory_order_relaxed);
        if (pos + framesPerBuffer <= recorder->maxFrames) {
            for (unsigned long i = 0; i < framesPerBuffer; ++i) {
                float selectedSample = input[i * channelCount];
                float maxMagnitude = std::abs(selectedSample);

                for (int channel = 1; channel < channelCount; ++channel) {
                    const float candidate = input[i * channelCount + channel];
                    const float magnitude = std::abs(candidate);
                    if (magnitude > maxMagnitude) {
                        selectedSample = candidate;
                        maxMagnitude = magnitude;
                    }
                }

                recorder->recordedData[pos + i] = selectedSample;
                blockPeak = std::max(blockPeak, maxMagnitude);
            }
            recorder->writePosition.store(pos + framesPerBuffer, std::memory_order_release);
        } else {
            for (unsigned long i = 0; i < framesPerBuffer; ++i) {
                float maxMagnitude = std::abs(input[i * channelCount]);
                for (int channel = 1; channel < channelCount; ++channel) {
                    maxMagnitude = std::max(maxMagnitude, std::abs(input[i * channelCount + channel]));
                }
                blockPeak = std::max(blockPeak, maxMagnitude);
            }
        }
    }

    recorder->inputLevel.store(std::max(blockPeak, previousLevel * 0.92f), std::memory_order_relaxed);

    // Output: mix monitoring (mic input) + playback (existing tracks)
    if (outputBuffer != nullptr) {
        float* output = static_cast<float*>(outputBuffer);
        float monitorVol = recorder->monitoringEnabled ? recorder->monitoringVolume.load() : 0.0f;
        float playbackVol = recorder->playbackVolume.load();

        // Get playback position
        unsigned long playPos = recorder->playbackPosition.load();

        // Mix monitoring + playback
        {
            std::lock_guard<std::mutex> lock(recorder->playbackMutex);
            for (unsigned long i = 0; i < framesPerBuffer; i++) {
                float selectedSample = input[i * channelCount];

                for (int channel = 1; channel < channelCount; ++channel) {
                    const float candidate = input[i * channelCount + channel];
                    if (std::abs(candidate) > std::abs(selectedSample)) {
                        selectedSample = candidate;
                    }
                }

                float sample = 0.0f;

                // Add monitoring (mic input)
                sample += selectedSample * monitorVol;

                // Add playback of existing tracks
                if (playPos + i < recorder->playbackData.size()) {
                    sample += recorder->playbackData[playPos + i] * playbackVol;
                }

                // Soft clip to prevent harsh distortion
                if (sample > 1.0f) sample = 1.0f;
                else if (sample < -1.0f) sample = -1.0f;

                output[i] = sample;
            }
        }

        // Advance playback position
        recorder->playbackPosition.fetch_add(framesPerBuffer);
    }

    return paContinue;
}

std::vector<std::pair<int, std::string>> AudioRecorder::getAvailableInputDevices() {
    std::vector<std::pair<int, std::string>> devices;

    int numDevices = Pa_GetDeviceCount();
    if (numDevices < 0) {
        std::cerr << "Error getting device count: " << Pa_GetErrorText(numDevices) << std::endl;
        return devices;
    }

    for (int i = 0; i < numDevices; i++) {
        const PaDeviceInfo* deviceInfo = Pa_GetDeviceInfo(i);
        if (deviceInfo != nullptr && deviceInfo->maxInputChannels > 0) {
            // This device supports input
            devices.push_back({i, deviceInfo->name});
        }
    }

    return devices;
}

int AudioRecorder::getDefaultInputDeviceIndex() {
    int deviceIndex = Pa_GetDefaultInputDevice();
    return deviceIndex == paNoDevice ? -1 : deviceIndex;
}

void AudioRecorder::setInputDevice(int deviceIndex) {
    if (recording) {
        std::cerr << "Cannot change input device while recording" << std::endl;
        return;
    }

    // Close existing stream if open
    if (stream != nullptr) {
        Pa_CloseStream(stream);
        stream = nullptr;
    }

    selectedInputDevice = deviceIndex;
}

void AudioRecorder::setMonitoringEnabled(bool enabled) {
    // If recording, we can toggle monitoring on/off without reopening stream
    // The callback will just output silence when disabled
    monitoringEnabled = enabled;

    // If not recording, close stream so it reopens with/without output next time
    if (!recording && stream != nullptr) {
        Pa_CloseStream(stream);
        stream = nullptr;
    }
}

void AudioRecorder::setMonitoringOutputDevice(int deviceIndex) {
    if (recording) {
        std::cerr << "Cannot change monitoring output device while recording" << std::endl;
        return;
    }

    // Close existing stream if open so it reopens with new output device
    if (stream != nullptr) {
        Pa_CloseStream(stream);
        stream = nullptr;
    }

    monitoringOutputDevice = deviceIndex;
}

void AudioRecorder::setPlaybackData(const std::vector<float>& data, unsigned long startPosition) {
    std::lock_guard<std::mutex> lock(playbackMutex);
    playbackData = data;
    playbackPosition = startPosition;
    hasPlaybackData = !data.empty();
}

void AudioRecorder::clearPlaybackData() {
    std::lock_guard<std::mutex> lock(playbackMutex);
    playbackData.clear();
    playbackPosition = 0;
    hasPlaybackData = false;
}
