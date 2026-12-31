#pragma once

#include <cstddef>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <vector>

#include <SDL3/SDL_audio.h>

class AudioBackend {
public:
    static AudioBackend& Instance();

    bool Init(uint32_t sampleRate, uint32_t channels);
    void Shutdown();

    // Wii AI DMA frames are big-endian and ordered right, left. SDL expects
    // native-endian interleaved left, right samples.
    bool PushWiiAiSamplesBE16(const uint8_t* data, size_t bytes);
    bool PushSamplesLE16(const int16_t* samples, size_t sampleCount);

    // Applied to the final host output, covering both AX and direct AI DMA.
    void SetMasterVolume(float volume);
    void SetMuted(bool muted);
    // Mutes output without touching the user's persisted mute setting.
    void SetSilenced(bool silenced);
    bool Silenced() const { return m_silenced; }
    // mkw100: how fast the sound comes against the clock while a race is recorded (race_recorder.cpp), 0 otherwise.
    // A race below full speed makes its sound slower too: it is played slower and deeper to fit, and not at all when
    // that is too slow to listen to.
    void SetPace(float pace);

private:
    AudioBackend() = default;
    ~AudioBackend() = default;
    AudioBackend(const AudioBackend&) = delete;
    AudioBackend& operator=(const AudioBackend&) = delete;

    bool EnsureInitializedLocked(uint32_t sampleRate, uint32_t channels);
    bool QueueHasCapacityLocked(int incomingBytes);
    uint32_t QueueLimitBytesLocked() const;
    float EffectiveGainLocked() const;
    void ApplyGainLocked();
    void FollowPaceLocked();
    float LivePaceLocked(float queuedMs);

    mutable std::mutex m_mutex;
    SDL_AudioStream* m_stream = nullptr;
    SDL_AudioSpec m_spec{};
    uint32_t m_sampleRate = 0;
    uint32_t m_channels = 0;
    bool m_initialized = false;
    bool m_audioSubsystemReady = false;
    float m_masterVolume = 1.0f;
    bool m_muted = false;
    bool m_silenced = false;
    float m_pace = 0.0f;
    float m_playedPace = 1.0f;  // as set on the stream
    float m_queuedMs = 0.0f;    // smoothed, while there is a pace; negative: not known yet
    bool m_tooSlow = false;
    // Live play: the least that was queued since m_leastSince, and whether too much of it is played a little faster now.
    float m_leastMs = -1.0f;
    std::chrono::steady_clock::time_point m_leastSince{};
    bool m_catchingUp = false;
    bool m_reportedDroppedBlock = false;
    std::vector<int16_t> m_convertBuffer;
};
