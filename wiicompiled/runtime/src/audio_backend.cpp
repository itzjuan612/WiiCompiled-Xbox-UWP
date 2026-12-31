#include "audio_backend.h"

#include "runtime_log.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iostream>

#include <SDL3/SDL_init.h>

AudioBackend& AudioBackend::Instance() {
    static AudioBackend instance;
    return instance;
}

float AudioBackend::EffectiveGainLocked() const {
    return m_muted || m_silenced || m_tooSlow ? 0.0f : m_masterVolume;
}

void AudioBackend::ApplyGainLocked() {
    if (m_stream && !SDL_SetAudioStreamGain(m_stream, EffectiveGainLocked())) {
        RT_LOG(RT_TAG_AUDIO) << "SDL_SetAudioStreamGain failed: " << SDL_GetError() << std::endl;
    }
}

void AudioBackend::SetMasterVolume(float volume) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_masterVolume = std::clamp(volume, 0.0f, 1.0f);
    ApplyGainLocked();
}

void AudioBackend::SetMuted(bool muted) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_muted = muted;
    ApplyGainLocked();
}

void AudioBackend::SetSilenced(bool silenced) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_silenced = silenced;
    ApplyGainLocked();
}

void AudioBackend::SetPace(float pace) {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_pace == 0.0f) {
        m_queuedMs = -1.0f;
    }
    m_pace = pace;
    const bool tooSlow = pace != 0.0f && pace < (m_tooSlow ? 0.7f : 0.6f);
    if (tooSlow != m_tooSlow) {
        m_tooSlow = tooSlow;
        ApplyGainLocked();
    }
    if (pace == 0.0f) {
        FollowPaceLocked();
    }
}

// Live play. A hitch leaves a gap in the sound, and what was due meanwhile then comes all at once: from there on everything is heard
// that much later, up to the 120 ms the queue holds, because sound comes and goes equally fast. So when the queue never got short for a
// while, it is played 1% faster until it is. In a race full of hitches it does get short, and keeps what it needs against them.
float AudioBackend::LivePaceLocked(float queuedMs) {
    constexpr float kTooMuchMs = 45.0f, kEnoughMs = 25.0f, kFaster = 1.01f;
    const auto now = std::chrono::steady_clock::now();
    if (m_leastMs < 0.0f) {
        m_leastMs = queuedMs;
        m_leastSince = now;
    }
    m_leastMs = std::min(m_leastMs, queuedMs);
    if (m_catchingUp && queuedMs < kEnoughMs) m_catchingUp = false;
    if (now - m_leastSince >= std::chrono::seconds(3)) {
        if (m_leastMs > kTooMuchMs) m_catchingUp = true;
        m_leastMs = queuedMs;
        m_leastSince = now;
    }
    return m_catchingUp ? kFaster : 1.0f;
}

// Before each block: plays at the pace the blocks come in, a little slower while the queue is short, so that it
// neither runs dry nor fills up.
void AudioBackend::FollowPaceLocked() {
    if (!m_stream) {
        return;
    }
    constexpr float kQueueMs = 40.0f;
    float pace = 1.0f;
    const float queuedMs = static_cast<float>(SDL_GetAudioStreamQueued(m_stream)) * 1000.0f /
                           static_cast<float>(m_spec.freq * m_spec.channels * static_cast<int>(sizeof(int16_t)));
    if (m_pace == 0.0f) {
        pace = LivePaceLocked(queuedMs);
        if (pace == m_playedPace) {
            return;
        }
    } else {
        m_leastMs = -1.0f;
        m_catchingUp = false;
        m_queuedMs = m_queuedMs < 0.0f ? queuedMs : m_queuedMs + (queuedMs - m_queuedMs) * 0.05f;
        const float shortBy = std::clamp(1.0f - m_queuedMs / kQueueMs, -1.0f, 1.0f);
        const float most = m_pace > 0.97f ? 0.005f : 0.03f;  // at full speed too little to be heard
        pace = std::clamp(m_pace * (1.0f - most * shortBy), 0.1f, 1.0f);
        if (std::abs(pace - m_playedPace) < 0.002f) {
            return;
        }
    }
    if (SDL_SetAudioStreamFrequencyRatio(m_stream, pace)) {
        m_playedPace = pace;
    }
}

bool AudioBackend::EnsureInitializedLocked(uint32_t sampleRate, uint32_t channels) {
    if (m_stream && m_initialized && m_sampleRate == sampleRate && m_channels == channels) {
        return true;
    }

    if (m_stream) {
        SDL_DestroyAudioStream(m_stream);
        m_stream = nullptr;
    }

    m_initialized = false;
    m_sampleRate = 0;
    m_channels = 0;
    m_spec = {};

    if (!m_audioSubsystemReady) {
        if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
            RT_LOG(RT_TAG_AUDIO) << "SDL_InitSubSystem(SDL_INIT_AUDIO) failed: " << SDL_GetError() << std::endl;
            return false;
        }
        m_audioSubsystemReady = true;
    }

    SDL_AudioSpec spec{};
    spec.format = SDL_AUDIO_S16LE;
    spec.channels = static_cast<int>(channels);
    spec.freq = static_cast<int>(sampleRate);

    SDL_AudioStream* stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
    if (!stream) {
        RT_LOG(RT_TAG_AUDIO) << "SDL_OpenAudioDeviceStream failed: " << SDL_GetError() << std::endl;
        return false;
    }

    if (!SDL_ResumeAudioStreamDevice(stream)) {
        RT_LOG(RT_TAG_AUDIO) << "SDL_ResumeAudioStreamDevice failed: " << SDL_GetError() << std::endl;
        SDL_DestroyAudioStream(stream);
        return false;
    }

    if (!SDL_SetAudioStreamGain(stream, EffectiveGainLocked())) {
        RT_LOG(RT_TAG_AUDIO) << "SDL_SetAudioStreamGain failed: " << SDL_GetError() << std::endl;
        SDL_DestroyAudioStream(stream);
        return false;
    }

    m_stream = stream;
    m_playedPace = 1.0f;
    m_spec = spec;
    m_sampleRate = sampleRate;
    m_channels = channels;
    m_initialized = true;
    return true;
}

bool AudioBackend::Init(uint32_t sampleRate, uint32_t channels) {
    std::lock_guard<std::mutex> lock(m_mutex);
    return EnsureInitializedLocked(sampleRate, channels);
}

void AudioBackend::Shutdown() {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_stream) {
        SDL_DestroyAudioStream(m_stream);
        m_stream = nullptr;
    }
    if (m_audioSubsystemReady) {
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        m_audioSubsystemReady = false;
    }
    m_initialized = false;
    m_sampleRate = 0;
    m_channels = 0;
    m_spec = {};
    m_reportedDroppedBlock = false;
    m_convertBuffer.clear();
}

uint32_t AudioBackend::QueueLimitBytesLocked() const {
    constexpr uint32_t queueMs = 120;

    const uint64_t bytesPerSecond = static_cast<uint64_t>(m_spec.freq) *
                                    static_cast<uint64_t>(m_spec.channels) *
                                    sizeof(int16_t);
    return static_cast<uint32_t>((bytesPerSecond * queueMs) / 1000u);
}

bool AudioBackend::QueueHasCapacityLocked(int incomingBytes) {
    if (!m_stream) {
        return false;
    }
    const int queued = SDL_GetAudioStreamQueued(m_stream);
    if (queued < 0) {
        return true;
    }
    const uint32_t maxQueued = QueueLimitBytesLocked();
    if (static_cast<uint64_t>(queued) + static_cast<uint64_t>(std::max(incomingBytes, 0)) > maxQueued) {
        // Match Dolphin's FIFO overflow behavior: preserve the continuous audio
        // already queued and discard the new block.  Clearing SDL's entire
        // stream creates an audible discontinuity (the severe crackle seen when
        // VI-batched DMA briefly outran playback).
        // A drop is audible; report the first one so it is not invisible.
        if (!m_reportedDroppedBlock) {
            m_reportedDroppedBlock = true;
            RT_LOG(RT_TAG_AUDIO) << "output queue full (" << queued << "/" << maxQueued
                      << " bytes); dropping blocks to preserve continuity" << std::endl;
        }
        return false;
    }
    return true;
}

bool AudioBackend::PushWiiAiSamplesBE16(const uint8_t* data, size_t bytes) {
    if (!data || bytes == 0) {
        return false;
    }

    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_initialized || !m_stream) {
        return false;
    }

    const size_t sampleCount = bytes / sizeof(int16_t);
    if (sampleCount == 0) {
        return false;
    }

    if (m_convertBuffer.size() < sampleCount) {
        m_convertBuffer.resize(sampleCount);
    }

    const size_t frameCount = sampleCount / 2;
    for (size_t frame = 0; frame < frameCount; ++frame) {
        const size_t rightOffset = frame * 4;
        const size_t leftOffset = rightOffset + 2;
        const uint16_t right = static_cast<uint16_t>(data[rightOffset]) << 8 |
                               static_cast<uint16_t>(data[rightOffset + 1]);
        const uint16_t left = static_cast<uint16_t>(data[leftOffset]) << 8 |
                              static_cast<uint16_t>(data[leftOffset + 1]);
        m_convertBuffer[frame * 2] = static_cast<int16_t>(left);
        m_convertBuffer[frame * 2 + 1] = static_cast<int16_t>(right);
    }

    const int lenBytes = static_cast<int>(frameCount * 2 * sizeof(int16_t));
    FollowPaceLocked();
    static const bool audit = std::getenv("MKW100_TEST_AUDIO_AUDIT") != nullptr;
    if (audit) {
        using Clock = std::chrono::steady_clock;
        static auto start = Clock::now(), last = start;
        static int blocks = 0, dry = 0, silent = 0, clipped = 0;
        static double gap = 0;
        static int least = 1 << 30, most = 0;
        const auto now = Clock::now();
        gap = std::max(gap, std::chrono::duration<double, std::milli>(now - last).count());
        last = now;
        const int queued = SDL_GetAudioStreamQueued(m_stream);
        dry += queued == 0;
        least = std::min(least, queued);
        most = std::max(most, queued);
        bool quiet = true;
        for (size_t i = 0; i < frameCount * 2; ++i) {
            quiet &= m_convertBuffer[i] == 0;
            clipped += std::abs(int(m_convertBuffer[i])) >= 32767;
        }
        silent += quiet;
        ++blocks;
        if (now - start >= std::chrono::seconds(1)) {
            RT_LOGF("audio-audit", "%d blocks, %d dry, %d silent, %d clipped, %.2f ms max gap, %d queued bytes (%d to %d), played at %.3f\n",
                    blocks, dry, silent, clipped, gap, queued, least, most, m_playedPace);
            least = 1 << 30;
            most = 0;
            blocks = dry = silent = clipped = 0;
            gap = 0;
            start = now;
        }
    }
    if (!QueueHasCapacityLocked(lenBytes)) {
        return true;
    }
    if (!SDL_PutAudioStreamData(m_stream, m_convertBuffer.data(), lenBytes)) {
        RT_LOG(RT_TAG_AUDIO) << "SDL_PutAudioStreamData failed: " << SDL_GetError() << std::endl;
        return false;
    }

    return true;
}

bool AudioBackend::PushSamplesLE16(const int16_t* samples, size_t sampleCount) {
    if (!samples || sampleCount == 0) {
        return false;
    }

    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_initialized || !m_stream) {
        return false;
    }

    const int lenBytes = static_cast<int>(sampleCount * sizeof(int16_t));
    if (!QueueHasCapacityLocked(lenBytes)) {
        return true;
    }
    if (!SDL_PutAudioStreamData(m_stream, samples, lenBytes)) {
        RT_LOG(RT_TAG_AUDIO) << "SDL_PutAudioStreamData failed: " << SDL_GetError() << std::endl;
        return false;
    }

    return true;
}
