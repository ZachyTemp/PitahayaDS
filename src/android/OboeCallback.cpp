#include "OboeCallback.h"
#include "types.h"
#include "Platform.h"
#include <algorithm>
#include <cstring>

using namespace melonDS;

OboeCallback::OboeCallback(int volume, void (*onErrorCallback)(void), std::ostream* recordingStream)
    : _volume(volume), onErrorCallback(onErrorCallback), _recordingStream(recordingStream) {}

oboe::DataCallbackResult
OboeCallback::onAudioReady(oboe::AudioStream *stream, void *audioData, int32_t numFrames) {
    if (numFrames <= 0) return oboe::DataCallbackResult::Continue;
    auto *out = static_cast<s16*>(audioData);
    auto currentInstance = activeInstance.lock();
    // Build an initial reserve, but after a shortage resume as soon as one
    // callback (at most a guest frame) is queued instead of adding another gap.
    constexpr int guestFrameSamples = 800;
    const int primeTarget = std::min<int>(numFrames, guestFrameSamples)
                         + (startedPlayback ? 0 : guestFrameSamples);
    bool waiting = priming && (!currentInstance || currentInstance->queuedAudioFrames() < primeTarget);
    if (priming && !waiting) {
        priming = false;
        startedPlayback = true;
        edgeRemaining = edgeFrames;
        std::copy_n(lastOutput, 2, edgeOrigin);
    }

    int actual = currentInstance && !waiting ? currentInstance->readAudioOutput(out, numFrames) : 0;
    if (currentInstance) countOutput(numFrames, actual, waiting);
    if (_volume < 256) {
        for (int i = 0; i < actual * 2; i++)
            out[i] = (static_cast<s32>(out[i]) * _volume) >> 8;
    }

    const int rising = std::min(actual, edgeRemaining);
    for (int i = 0; i < rising; ++i) {
        --edgeRemaining;
        for (int c = 0; c < 2; ++c) {
            out[2*i+c] = (edgeOrigin[c] * edgeRemaining + out[2*i+c] * (edgeFrames-edgeRemaining)) / edgeFrames;
        }
    }
    if (actual > 0) std::copy_n(out + 2*(actual-1), 2, lastOutput);

    if (actual < numFrames) {
        if (!priming) {
            priming = true;
            edgeRemaining = edgeFrames;
            std::copy_n(lastOutput, 2, edgeOrigin);
        }
        const int falling = std::min<int>(numFrames - actual, edgeRemaining);
        for (int i = actual; i < actual + falling; ++i) {
            --edgeRemaining;
            for (int c = 0; c < 2; ++c)
                out[2*i+c] = edgeOrigin[c] * edgeRemaining / edgeFrames;
        }
        std::fill(out + 2*(actual + falling), out + 2*numFrames, 0);
        std::copy_n(out + 2*(numFrames-1), 2, lastOutput);
    }

    if (_recordingStream) [[unlikely]]
        _recordingStream->write(reinterpret_cast<char*>(audioData), numFrames * sizeof(s16) * 2);
    return oboe::DataCallbackResult::Continue;
}

void OboeCallback::onErrorAfterClose(oboe::AudioStream* stream, oboe::Result result)
{
    if (result == oboe::Result::ErrorDisconnected && onErrorCallback != nullptr) {
        onErrorCallback();
    }
}

void OboeCallback::countOutput(int requested, int actual, bool waitedForPrime)
{
    requestedFrames.fetch_add(requested, std::memory_order_relaxed);
    if (actual == requested) return;
    missingFrames.fetch_add(requested - actual, std::memory_order_relaxed);
    if (waitedForPrime)
        primingFrames.fetch_add(requested, std::memory_order_relaxed);
    else
        shortReads.fetch_add(1, std::memory_order_relaxed);
}

void OboeCallback::logOutputStatistics() const
{
    using namespace std;
    Platform::Log(Platform::Info, "AudioFIFO requested=%llu missing=%llu priming=%llu shortReads=%llu",
        static_cast<unsigned long long>(requestedFrames.load(memory_order_relaxed)),
        static_cast<unsigned long long>(missingFrames.load(memory_order_relaxed)),
        static_cast<unsigned long long>(primingFrames.load(memory_order_relaxed)),
        static_cast<unsigned long long>(shortReads.load(memory_order_relaxed)));
}
