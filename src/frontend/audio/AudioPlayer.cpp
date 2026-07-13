#include "audio/AudioPlayer.hpp"
#include "audio/SoftClip.h"
#include <iostream>
#include <algorithm>
#include <cmath>

AudioPlayer::AudioPlayer()
    : stream(nullptr), metronomeStream(nullptr), previewStream(nullptr), playing(false), playbackPosition(0), maxLength(0), sampleRate(44100.0), selectedOutputDevice(-1) { // -1 = use default device
}

AudioPlayer::~AudioPlayer() {
    cleanup();
}

bool AudioPlayer::initialize() {
    // PortAudio initialization is handled globally by MainComponent
    // This avoids conflicts when both recorder and player are active simultaneously
    return true;
}

void AudioPlayer::cleanup() {
    stopPlayback();
    stopMetronome();
    closePreview();  // silence + tear down the persistent preview stream
    if (stream != nullptr) {
        Pa_CloseStream(stream);
        stream = nullptr;
    }
    if (metronomeStream != nullptr) {
        Pa_CloseStream(metronomeStream);
        metronomeStream = nullptr;
    }
    // PortAudio termination is handled globally by MainComponent
}

size_t AudioPlayer::addTrack(const StereoBuffer& trackData, float volume, bool muted) {
    std::lock_guard<std::mutex> lock(tracksMutex);
    auto track = std::make_unique<PlaybackTrack>();
    track->data = trackData;
    track->volume.store(volume);
    track->muted.store(muted);
    tracks.push_back(std::move(track));
    maxLength = std::max(maxLength.load(), static_cast<unsigned long>(trackData.size()));
    return tracks.size() - 1;
}

void AudioPlayer::clearTracks() {
    std::lock_guard<std::mutex> lock(tracksMutex);
    tracks.clear();
    maxLength = 0;
    playbackPosition = 0;
}

void AudioPlayer::replaceTrackData(size_t trackIndex, StereoBuffer data) {
    std::lock_guard<std::mutex> lock(tracksMutex);
    if (trackIndex >= tracks.size()) return;
    tracks[trackIndex]->data = std::move(data);
    // Recompute overall length; leave playbackPosition untouched so playback continues
    // seamlessly (no reset/gap) — used for in-place tempo updates during playback.
    unsigned long m = 0;
    for (auto& t : tracks) {
        m = std::max(m, static_cast<unsigned long>(t->data.size()));
    }
    maxLength = m;
}

void AudioPlayer::replaceAllTracks(std::vector<PlayerTrackInit> newTracks) {
    // Build the new PlaybackTracks and their max length BEFORE locking, so the audio
    // thread keeps mixing the old buffers while the message thread prepares the swap.
    std::vector<std::unique_ptr<PlaybackTrack>> built;
    built.reserve(newTracks.size());
    unsigned long newMax = 0;
    for (auto& init : newTracks) {
        newMax = std::max(newMax, static_cast<unsigned long>(init.data.size()));
        auto track = std::make_unique<PlaybackTrack>();
        track->data = std::move(init.data);
        track->volume.store(init.volume);
        track->muted.store(init.muted);
        built.push_back(std::move(track));
    }

    std::vector<std::unique_ptr<PlaybackTrack>> old;
    {
        std::lock_guard<std::mutex> lock(tracksMutex);
        old = std::move(tracks);
        tracks = std::move(built);
        maxLength = newMax;
        // Clamp instead of resetting so playback continues from where it was. When the
        // new project is empty (newMax == 0) leave the position alone: the callback
        // returns paComplete and the transport stops cleanly.
        unsigned long pos = playbackPosition.load();
        if (newMax > 0 && pos >= newMax) {
            playbackPosition = newMax - 1;
        }
    }
    // `old` frees its (potentially large) buffers here, outside the lock, so the
    // audio thread never contends on the deallocation.
}

void AudioPlayer::setTrackVolume(size_t trackIndex, float volume) {
    std::lock_guard<std::mutex> lock(tracksMutex);
    if (trackIndex < tracks.size()) {
        tracks[trackIndex]->volume.store(volume);
    }
}

void AudioPlayer::setTrackMuted(size_t trackIndex, bool muted) {
    std::lock_guard<std::mutex> lock(tracksMutex);
    if (trackIndex < tracks.size()) {
        tracks[trackIndex]->muted.store(muted);
    }
}

size_t AudioPlayer::getTrackCount() const {
    std::lock_guard<std::mutex> lock(tracksMutex);
    return tracks.size();
}

bool AudioPlayer::startPlayback() {
    if (playing) {
        return false;
    }

    if (maxLength == 0) {
        return false;
    }
    
    PaError err;
    PaStreamParameters outputParameters;

    // Use selected device if set, otherwise use default
    if (selectedOutputDevice >= 0) {
        outputParameters.device = selectedOutputDevice;
    } else {
        outputParameters.device = Pa_GetDefaultOutputDevice();
    }

    if (outputParameters.device == paNoDevice) {
        std::cerr << "Error: No output device available." << std::endl;
        return false;
    }
    
    outputParameters.channelCount = 2; // Stereo
    outputParameters.sampleFormat = paFloat32;
    const PaDeviceInfo* deviceInfo = Pa_GetDeviceInfo(outputParameters.device);
    if (deviceInfo == nullptr) {
        std::cerr << "Error: Could not get device info for output device." << std::endl;
        return false;
    }
    outputParameters.suggestedLatency = deviceInfo->defaultLowOutputLatency;
    outputParameters.hostApiSpecificStreamInfo = nullptr;

    err = Pa_OpenStream(
        &stream,
        nullptr,
        &outputParameters,
        sampleRate,
        512, // framesPerBuffer
        paClipOff,
        audioCallback,
        this
    );
    
    if (err != paNoError) {
        std::cerr << "PortAudio error: " << Pa_GetErrorText(err) << std::endl;
        return false;
    }
    
    playing = true;
    err = Pa_StartStream(stream);
    if (err != paNoError) {
        std::cerr << "PortAudio error: " << Pa_GetErrorText(err) << std::endl;
        playing = false;
        return false;
    }
    
    return true;
}

bool AudioPlayer::isPlaying() const {
    // Check both the flag and the actual stream state
    if (!playing) {
        return false;
    }
    // If we think we're playing, verify the stream is actually active
    if (stream != nullptr) {
        PaError streamActive = Pa_IsStreamActive(stream);
        return streamActive == 1;
    }
    return false;
}

void AudioPlayer::stopPlayback() {
    if (!playing) {
        return;
    }
    
    playing = false;
    
    if (stream != nullptr) {
        PaError err = Pa_StopStream(stream);
        if (err != paNoError) {
            std::cerr << "PortAudio error: " << Pa_GetErrorText(err) << std::endl;
        }
        
        err = Pa_CloseStream(stream);
        if (err != paNoError) {
            std::cerr << "PortAudio error: " << Pa_GetErrorText(err) << std::endl;
        }
        stream = nullptr;
    }
    
    playbackPosition = 0;
}

int AudioPlayer::audioCallback(const void* inputBuffer, void* outputBuffer,
                              unsigned long framesPerBuffer,
                              const PaStreamCallbackTimeInfo* timeInfo,
                              PaStreamCallbackFlags statusFlags,
                              void* userData) {
    AudioPlayer* player = static_cast<AudioPlayer*>(userData);

    // Interleaved stereo output: [L0, R0, L1, R1, ...].
    float* output = static_cast<float*>(outputBuffer);
    const unsigned long outSamples = framesPerBuffer * 2;

    std::unique_lock<std::mutex> lock(player->tracksMutex, std::try_to_lock);
    if (!lock.owns_lock()) {
        // Cannot acquire lock - output silence to avoid blocking audio thread
        for (unsigned long i = 0; i < outSamples; i++) {
            output[i] = 0.0f;
        }
        player->playbackPosition += framesPerBuffer;
        if (player->playbackPosition >= player->maxLength) {
            return paComplete;
        }
        return paContinue;
    }

    // Clear output buffer
    for (unsigned long i = 0; i < outSamples; i++) {
        output[i] = 0.0f;
    }

    unsigned long pos = player->playbackPosition;

    // Mix each (already effect-baked, stereo) track into the output.
    for (const auto& track : player->tracks) {
        if (track->muted.load()) continue;

        const float volume = track->volume.load();
        const auto& L = track->data.left;
        const auto& R = track->data.right;
        const size_t n = L.size();

        for (unsigned long i = 0; i < framesPerBuffer; i++) {
            const size_t idx = pos + i;
            if (idx < n) {
                output[2 * i]     += L[idx] * volume;
                output[2 * i + 1] += R[idx] * volume;
            }
        }
    }

    // Soft-clip the summed mix to ±1.0 (audio/SoftClip.h): unity below the knee, then
    // a smooth tanh knee, so stacked tracks that sum past full scale saturate gently
    // instead of crackling. Samples at or below the knee pass through bit-exact.
    for (unsigned long i = 0; i < outSamples; i++) {
        output[i] = softClipSample(output[i]);
    }

    player->playbackPosition += framesPerBuffer;

    if (player->playbackPosition >= player->maxLength) {
        return paComplete;
    }

    return paContinue;
}

std::vector<std::pair<int, std::string>> AudioPlayer::getAvailableOutputDevices() {
    std::vector<std::pair<int, std::string>> devices;

    int numDevices = Pa_GetDeviceCount();
    if (numDevices < 0) {
        std::cerr << "Error getting device count: " << Pa_GetErrorText(numDevices) << std::endl;
        return devices;
    }

    for (int i = 0; i < numDevices; i++) {
        const PaDeviceInfo* deviceInfo = Pa_GetDeviceInfo(i);
        if (deviceInfo != nullptr && deviceInfo->maxOutputChannels > 0) {
            // This device supports output
            devices.push_back({i, deviceInfo->name});
        }
    }

    return devices;
}

void AudioPlayer::setOutputDevice(int deviceIndex) {
    if (playing) {
        std::cerr << "Cannot change output device while playing" << std::endl;
        return;
    }

    // Close existing stream if open
    if (stream != nullptr) {
        Pa_CloseStream(stream);
        stream = nullptr;
    }

    selectedOutputDevice = deviceIndex;
}

bool AudioPlayer::startMetronome() {
    // Check if we think we're running but the stream has actually stopped
    if (metronomeRunning && metronomeStream != nullptr) {
        PaError streamActive = Pa_IsStreamActive(metronomeStream);
        if (streamActive == 1) {
            return true; // Stream is actually running, nothing to do
        }
        // Stream has stopped unexpectedly - clean up and restart
        Pa_CloseStream(metronomeStream);
        metronomeStream = nullptr;
        metronomeRunning = false;
    }

    // If we still think we're running but stream is null, reset state
    if (metronomeRunning) {
        metronomeRunning = false;
    }

    // Close any existing stream before opening a new one
    if (metronomeStream != nullptr) {
        Pa_StopStream(metronomeStream);
        Pa_CloseStream(metronomeStream);
        metronomeStream = nullptr;
    }

    PaError err;
    PaStreamParameters outputParameters;

    // Use selected device if set, otherwise use default
    if (selectedOutputDevice >= 0) {
        outputParameters.device = selectedOutputDevice;
    } else {
        outputParameters.device = Pa_GetDefaultOutputDevice();
    }

    if (outputParameters.device == paNoDevice) {
        std::cerr << "Error: No output device available for metronome." << std::endl;
        return false;
    }

    outputParameters.channelCount = 1; // Mono
    outputParameters.sampleFormat = paFloat32;
    const PaDeviceInfo* deviceInfo = Pa_GetDeviceInfo(outputParameters.device);
    if (deviceInfo == nullptr) {
        std::cerr << "Error: Could not get device info for metronome output device." << std::endl;
        return false;
    }
    outputParameters.suggestedLatency = deviceInfo->defaultLowOutputLatency;
    outputParameters.hostApiSpecificStreamInfo = nullptr;

    err = Pa_OpenStream(
        &metronomeStream,
        nullptr,
        &outputParameters,
        sampleRate,
        512, // framesPerBuffer
        paClipOff,
        metronomeCallback,
        this
    );

    if (err != paNoError) {
        std::cerr << "PortAudio error (metronome): " << Pa_GetErrorText(err) << std::endl;
        return false;
    }

    // Set metronomeRunning BEFORE starting the stream to avoid race condition
    // where callback is invoked before the flag is set
    metronomePosition = 0;
    metronomeRunning = true;

    err = Pa_StartStream(metronomeStream);
    if (err != paNoError) {
        std::cerr << "PortAudio error (metronome): " << Pa_GetErrorText(err) << std::endl;
        metronomeRunning = false;
        Pa_CloseStream(metronomeStream);
        metronomeStream = nullptr;
        return false;
    }

    return true;
}

void AudioPlayer::stopMetronome() {
    if (!metronomeRunning) {
        return;
    }

    metronomeRunning = false;

    if (metronomeStream != nullptr) {
        PaError err = Pa_StopStream(metronomeStream);
        if (err != paNoError) {
            std::cerr << "PortAudio error (metronome stop): " << Pa_GetErrorText(err) << std::endl;
        }

        err = Pa_CloseStream(metronomeStream);
        if (err != paNoError) {
            std::cerr << "PortAudio error (metronome close): " << Pa_GetErrorText(err) << std::endl;
        }
        metronomeStream = nullptr;
    }

    metronomePosition = 0;
}

bool AudioPlayer::isMetronomeRunning() const {
    // Check both the flag and the actual stream state
    if (!metronomeRunning) {
        return false;
    }
    // If we think we're running, verify the stream is actually active
    if (metronomeStream != nullptr) {
        PaError streamActive = Pa_IsStreamActive(metronomeStream);
        return streamActive == 1;
    }
    return false;
}

int AudioPlayer::metronomeCallback(const void* inputBuffer, void* outputBuffer,
                                   unsigned long framesPerBuffer,
                                   const PaStreamCallbackTimeInfo* timeInfo,
                                   PaStreamCallbackFlags statusFlags,
                                   void* userData) {
    AudioPlayer* player = static_cast<AudioPlayer*>(userData);
    float* output = static_cast<float*>(outputBuffer);

    if (!player->metronomeRunning.load()) {
        // Fill with silence but keep stream alive for reuse
        for (unsigned long i = 0; i < framesPerBuffer; i++) {
            output[i] = 0.0f;
        }
        return paContinue;
    }

    float currentBpm = player->bpm.load();
    float metroVolume = player->metronomeVolume.load();
    int beatsPerBar = player->beatsPerBar.load();
    int beatUnit = player->beatUnit.load();

    // Safety: ensure values are valid
    if (beatsPerBar < 1) beatsPerBar = 4;
    if (beatUnit < 1) beatUnit = 4;

    // Determine if this is a compound time signature (6/8, 9/8, 12/8)
    // Compound time: numerator divisible by 3 (and >= 6) with denominator of 8
    bool isCompoundTime = (beatUnit == 8) && (beatsPerBar >= 6) && (beatsPerBar % 3 == 0);

    // Calculate samples per click
    // For simple time (4/4, 3/4, etc.): BPM refers to the beat unit (quarter note)
    // For compound time (6/8, 9/8, 12/8): BPM refers to the dotted quarter (pulse),
    // so each eighth note click = pulse duration / 3
    double samplesPerClick;
    int clicksPerBar;
    int accentInterval; // How many clicks between accented beats

    if (isCompoundTime) {
        // Compound time: BPM refers to dotted quarter notes (pulses)
        // Each pulse contains 3 eighth notes (clicks)
        double samplesPerPulse = (60.0 / currentBpm) * 44100.0;
        samplesPerClick = samplesPerPulse / 3.0;
        clicksPerBar = beatsPerBar; // e.g., 6 clicks for 6/8
        accentInterval = 3; // Accent every 3 clicks (on each pulse)
    } else {
        // Simple time: BPM refers to the beat unit
        // Adjust for beat unit (quarter note = 4, eighth note = 8, etc.)
        double beatMultiplier = 4.0 / static_cast<double>(beatUnit);
        samplesPerClick = (60.0 / currentBpm) * 44100.0 * beatMultiplier;
        clicksPerBar = beatsPerBar;
        accentInterval = beatsPerBar; // Only accent first beat of bar
    }

    unsigned long pos = player->metronomePosition.load();

    for (unsigned long i = 0; i < framesPerBuffer; i++) {
        double currentSample = static_cast<double>(pos + i);
        int currentClick = static_cast<int>(currentSample / samplesPerClick);
        double clickSampleStart = currentClick * samplesPerClick;
        int sampleInClick = static_cast<int>(currentSample - clickSampleStart);

        // Generate click sound for first ~50ms of each beat (2200 samples at 44100Hz)
        if (sampleInClick < 2200) {
            // Determine if this is an accented beat
            // For compound time: accent every 3rd click (beats 0, 3, 6, 9...)
            // For simple time: accent first beat of bar (beat 0)
            int clickInBar = currentClick % clicksPerBar;
            bool isAccent = (clickInBar % accentInterval == 0);

            // Higher pitch for accented beats, lower for others
            float frequency = isAccent ? 1000.0f : 800.0f;
            // Exponential decay envelope for a sharp click sound
            float envelope = expf(-static_cast<float>(sampleInClick) / 400.0f);
            // Generate sine wave click
            float click = sinf(2.0f * 3.14159265f * frequency * static_cast<float>(sampleInClick) / 44100.0f);
            click *= envelope * metroVolume;
            output[i] = click;
        } else {
            output[i] = 0.0f;
        }
    }

    player->metronomePosition.store(pos + framesPerBuffer);

    return paContinue;
}

// ---------------------------------------------------------------------------
// One-shot preview stream (independent of transport playback & metronome).
// Mirrors the metronome stream lifecycle: its own PortAudio stream, position,
// and volume, so auditioning a library clip never advances the playhead or
// touches the track mix.
// ---------------------------------------------------------------------------
void AudioPlayer::previewClip(const std::vector<float>& monoSamples, float volume) {
    if (monoSamples.empty()) return;

    // Swap in the new clip (cheap, under the lock). The callback picks it up next cycle.
    previewVolume = volume;
    {
        std::lock_guard<std::mutex> lock(previewMutex);
        previewData = monoSamples;
        previewPosition = 0;
        previewPlaying = true;
    }

    // Open the preview stream ONCE and keep it alive. Re-previewing reuses it (just the
    // buffer swap above) — no per-click Pa_OpenStream/Pa_CloseStream churn on the UI thread.
    if (previewStream != nullptr)
        return;

    PaStreamParameters outputParameters;
    outputParameters.device = (selectedOutputDevice >= 0) ? selectedOutputDevice
                                                          : Pa_GetDefaultOutputDevice();
    if (outputParameters.device == paNoDevice) {
        std::cerr << "Error: No output device available for preview." << std::endl;
        previewPlaying = false;
        return;
    }

    outputParameters.channelCount = 2; // Stereo (mono upmixed in callback)
    outputParameters.sampleFormat = paFloat32;
    const PaDeviceInfo* deviceInfo = Pa_GetDeviceInfo(outputParameters.device);
    if (deviceInfo == nullptr) {
        std::cerr << "Error: Could not get device info for preview output device." << std::endl;
        previewPlaying = false;
        return;
    }
    outputParameters.suggestedLatency = deviceInfo->defaultLowOutputLatency;
    outputParameters.hostApiSpecificStreamInfo = nullptr;

    PaError err = Pa_OpenStream(&previewStream, nullptr, &outputParameters, sampleRate,
                                512, paClipOff, previewCallback, this);
    if (err != paNoError) {
        std::cerr << "PortAudio error (preview open): " << Pa_GetErrorText(err) << std::endl;
        previewStream = nullptr;
        previewPlaying = false;
        return;
    }

    err = Pa_StartStream(previewStream);
    if (err != paNoError) {
        std::cerr << "PortAudio error (preview start): " << Pa_GetErrorText(err) << std::endl;
        previewPlaying = false;
        Pa_CloseStream(previewStream);
        previewStream = nullptr;
    }
}

void AudioPlayer::previewClipCrossfade(const std::vector<float>& monoSamples, float volume,
                                       int xfSamples) {
    if (monoSamples.empty()) return;

    previewVolume = volume;
    {
        std::lock_guard<std::mutex> lock(previewMutex);
        // Snapshot whatever is currently playing into the crossfade slot so the callback can
        // fade it out under the incoming note (no hard cut). If nothing was playing, no fade.
        if (previewPlaying.load() && previewPosition.load() < previewData.size()) {
            previewPrevData = previewData;                         // outgoing
            previewPrevPos  = previewPosition.load();
            previewXfTotal = previewXfRemaining =
                std::max(0, std::min(xfSamples, static_cast<int>(monoSamples.size())));
        } else {
            previewPrevData.clear();
            previewXfTotal = previewXfRemaining = 0;
        }
        previewData = monoSamples;                                // incoming
        previewPosition = 0;
        previewPlaying = true;
    }

    // Reuse the persistent preview stream (opened lazily by previewClip); open it here if needed.
    if (previewStream == nullptr)
        previewClip(monoSamples, volume);  // opens the stream; re-swaps the same buffer (cheap)
}

void AudioPlayer::stopPreview() {
    // Just silence — keep the stream open so the next preview is an instant buffer swap.
    previewPlaying = false;
    previewPosition = 0;
    std::lock_guard<std::mutex> lock(previewMutex);
    previewPrevData.clear();
    previewXfRemaining = previewXfTotal = 0;
}

void AudioPlayer::closePreview() {
    // Silence AND tear down the stream (panel close / app shutdown).
    previewPlaying = false;
    if (previewStream != nullptr) {
        PaError err = Pa_StopStream(previewStream);
        if (err != paNoError)
            std::cerr << "PortAudio error (preview stop): " << Pa_GetErrorText(err) << std::endl;
        err = Pa_CloseStream(previewStream);
        if (err != paNoError)
            std::cerr << "PortAudio error (preview close): " << Pa_GetErrorText(err) << std::endl;
        previewStream = nullptr;
    }
    previewPosition = 0;
}

bool AudioPlayer::isPreviewPlaying() const {
    if (!previewPlaying) {
        return false;
    }
    if (previewStream != nullptr) {
        PaError streamActive = Pa_IsStreamActive(previewStream);
        return streamActive == 1;
    }
    return false;
}

int AudioPlayer::previewCallback(const void* inputBuffer, void* outputBuffer,
                                 unsigned long framesPerBuffer,
                                 const PaStreamCallbackTimeInfo* timeInfo,
                                 PaStreamCallbackFlags statusFlags,
                                 void* userData) {
    AudioPlayer* player = static_cast<AudioPlayer*>(userData);
    float* output = static_cast<float*>(outputBuffer);
    const unsigned long outSamples = framesPerBuffer * 2; // interleaved stereo

    // The stream is PERSISTENT: always return paContinue and just output silence when idle,
    // so the next preview reuses this stream (no open/close churn). closePreview() tears it down.
    auto silence = [&] { for (unsigned long i = 0; i < outSamples; i++) output[i] = 0.0f; };

    if (!player->previewPlaying.load()) { silence(); return paContinue; }

    std::unique_lock<std::mutex> lock(player->previewMutex, std::try_to_lock);
    if (!lock.owns_lock()) { silence(); return paContinue; }

    const float vol = player->previewVolume.load();
    const std::vector<float>& data = player->previewData;
    const unsigned long n = static_cast<unsigned long>(data.size());
    unsigned long pos = player->previewPosition.load();

    // Crossfade slot (guarded by previewMutex, which we hold here): the outgoing note fades out
    // under the incoming one for the first previewXfRemaining samples.
    const std::vector<float>& prev = player->previewPrevData;
    const unsigned long pn = static_cast<unsigned long>(prev.size());
    unsigned long ppos = player->previewPrevPos;
    int xfRem = player->previewXfRemaining;
    const int xfTot = player->previewXfTotal;

    for (unsigned long i = 0; i < framesPerBuffer; i++) {
        float cur = (pos + i < n) ? data[pos + i] : 0.0f;
        float s;
        if (xfRem > 0 && xfTot > 0) {
            const float t = 1.0f - static_cast<float>(xfRem) / static_cast<float>(xfTot);
            const float po = (ppos < pn) ? prev[ppos] : 0.0f;
            s = cur * std::sqrt(t) + po * std::sqrt(1.0f - t); // equal-power in/out
            ++ppos;
            --xfRem;
        } else {
            s = cur;
        }
        s *= vol;
        output[2 * i]     = s; // L
        output[2 * i + 1] = s; // R (mono upmix)
    }

    pos += framesPerBuffer;
    player->previewPosition.store(pos);
    player->previewPrevPos = ppos;
    player->previewXfRemaining = xfRem;

    if (pos >= n)
        player->previewPlaying.store(false); // clip finished — go idle but keep the stream alive

    return paContinue;
}
