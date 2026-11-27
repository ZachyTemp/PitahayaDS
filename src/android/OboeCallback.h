#ifndef MELONDS_OBOECALLBACK_H
#define MELONDS_OBOECALLBACK_H

#include <oboe/Oboe.h>
#include <atomic>
#include <cstdint>
#include <fstream>
#include "MelonInstance.h"

class OboeCallback : public oboe::AudioStreamCallback {
private:
    int _volume;
    void (*onErrorCallback)(void);
    std::ostream* _recordingStream;
    // State is owned by the only output callback and is never touched by the producer.
    static constexpr int edgeFrames = 48; // 1 ms at the configured 48 kHz
    bool priming = true;
    bool startedPlayback = false;
    int edgeRemaining = 0;
    std::int16_t edgeOrigin[2]{};
    std::int16_t lastOutput[2]{};
    std::atomic<std::uint64_t> requestedFrames{0};
    std::atomic<std::uint64_t> missingFrames{0};
    std::atomic<std::uint64_t> primingFrames{0};
    std::atomic<std::uint64_t> shortReads{0};
    void countOutput(int requested, int actual, bool waitedForPrime);

public:
    std::weak_ptr<MelonDSAndroid::MelonInstance> activeInstance;
    void logOutputStatistics() const;

    OboeCallback(int volume, void (*onErrorCallback)(void)) : OboeCallback(volume, onErrorCallback, nullptr) { };
    OboeCallback(int volume, void (*onErrorCallback)(void), std::ostream* recordingStream);
    oboe::DataCallbackResult onAudioReady(oboe::AudioStream *stream, void *audioData, int32_t numFrames) override;
    void onErrorAfterClose(oboe::AudioStream* stream, oboe::Result result) override;

};


#endif //MELONDS_OBOECALLBACK_H
