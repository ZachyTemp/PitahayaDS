#ifndef FRAMEQUEUE_H
#define FRAMEQUEUE_H

#include <array>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <optional>
#include <queue>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include "OpenGLContext.h"
#include "types.h"

using namespace melonDS;

// 9 frames should allow the emulator to run up 8x speed. This includes 8 frames ready to present, plus one frame currently being rendered to.
constexpr std::size_t FRAME_QUEUE_SIZE = 9;
constexpr int SOFTWARE_FRAME_WIDTH = 256;
constexpr int SOFTWARE_SCREEN_HEIGHT = 192;
constexpr int SOFTWARE_FRAME_HEIGHT = (SOFTWARE_SCREEN_HEIGHT + 1) * 2;

struct Frame {
    GLuint frameTexture{};
    u32 width{};
    u32 height{};
    EGLSyncKHR renderFence{};
    EGLSyncKHR presentFence{};
    std::unique_ptr<u32[]> stagedPixels;
    bool staged = false;
    bool wasPresented{};
#ifdef PITAHAYA_NETSYNC_BENCHMARK
    struct NetSyncTiming {
        u64 session = 0;
        u64 readyNs = 0;
        u64 pressNs = 0;
        u64 appliedNs = 0;
        u32 inputFrame = 0;
        u32 frameNumber = 0;
        u32 exchangeUs = 0;
        u32 computeUs = 0;
    } netSync;
#endif

    void stageSoftwareFrame(const u32* topScreen, const u32* bottomScreen);
};

class FrameQueue
{
public:
    FrameQueue();
    Frame* getRenderFrame();
    Frame* getPresentFrame(std::optional<std::chrono::time_point<std::chrono::steady_clock>> deadline);
    void validateRenderFrame(Frame* frame, int requiredWidth, int requiredHeight);
    void pushRenderedFrame(Frame* frame);
    void discardRenderedFrame(Frame* frame);
    void clear();

private:
    std::mutex frameLock;
    std::condition_variable presentFrameReadyCondition;
    std::array<Frame, FRAME_QUEUE_SIZE> frames{};
    std::queue<Frame*> freeQueue{};
    std::deque<Frame*> presentQueue{};
    Frame* previousFrame = nullptr;
};

#endif //FRAMEQUEUE_H
