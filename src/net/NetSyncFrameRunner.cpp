/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "NetSyncFrameRunner.h"

#include "NDS.h"

#include <algorithm>
#include <system_error>

namespace melonDS
{
namespace
{
constexpr u64 SliceCycles = 4288;
}

NetSyncFrameRunner::NetSyncFrameRunner(NDS& primary, NDS& replica)
    : Primary(primary), Replica(replica)
{
}

NetSyncFrameRunner::~NetSyncFrameRunner()
{
    Stop();
}

bool NetSyncFrameRunner::Start()
{
    try
    {
        Worker = std::thread(&NetSyncFrameRunner::RunReplica, this);
        return true;
    }
    catch (const std::system_error&)
    {
        return false;
    }
}

void NetSyncFrameRunner::Stop()
{
    if (!Worker.joinable())
        return;
    {
        std::lock_guard lock(FrameMutex);
        Stopping = true;
    }
    FrameReady.notify_one();
    Worker.join();
}

void NetSyncFrameRunner::WaitFor(const std::atomic<u64>& progress, u64 target)
{
    while (progress.load(std::memory_order_acquire) < target)
    {
#if defined(__aarch64__) || defined(__arm__)
        asm volatile("yield");
#elif defined(__x86_64__) || defined(__i386__)
        __builtin_ia32_pause();
#else
        std::this_thread::yield();
#endif
    }
}

bool NetSyncFrameRunner::AdvanceFrame(int visible, u32& scanlines)
{
    if (!Worker.joinable() || !Primary.IsRunning() || !Replica.IsRunning())
        return false;

    Primary.BeginFrame();
    if (!OpenReplicaFrame)
    {
        Replica.BeginFrame();
        OpenReplicaFrame = true;
    }

    auto target = std::min(Primary.GetSysTimestamp(), Replica.GetSysTimestamp());
    FrameActive.store(true, std::memory_order_relaxed);
    {
        std::lock_guard lock(FrameMutex);
        FrameStart = target;
        LastSlice.store(0, std::memory_order_relaxed);
        ++RequestedFrame;
    }
    FrameReady.notify_one();

    bool finished;
    u32 primaryScanlines = 263;
    do
    {
        ++PrimarySlice;
        target += SliceCycles;
        finished = Primary.RunSlice(target) || !Primary.IsRunning();
        if (finished)
        {
            primaryScanlines = Primary.EndFrame();
            LastSlice.store(PrimarySlice, std::memory_order_release);
        }
        PrimaryDone.store(PrimarySlice, std::memory_order_release);
    } while (!finished);
    WaitFor(CompletedFrame, RequestedFrame);
    FrameActive.store(false, std::memory_order_relaxed);
    scanlines = visible == 0 ? primaryScanlines : ReplicaScanlines;
    return Primary.IsRunning() && Replica.IsRunning();
}

void NetSyncFrameRunner::RunReplica()
{
    MPInterface::SetThreadInterface(this);
    u64 frame = 0;
    for (;;)
    {
        u64 target;
        {
            std::unique_lock lock(FrameMutex);
            FrameReady.wait(lock, [&] { return Stopping || RequestedFrame != frame; });
            if (Stopping)
                break;
            target = FrameStart;
            frame = RequestedFrame;
        }
        ReplicaScanlines = 263;
        for (;;)
        {
            // Stay at most one slice ahead of the primary. The primary can
            // reach its frame boundary before the replica's next slice.
            WaitFor(PrimaryDone, ReplicaSlice);
            const u64 end = LastSlice.load(std::memory_order_acquire);
            if (end && ReplicaSlice >= end)
                break;
            ++ReplicaSlice;
            target += SliceCycles;
            if (Replica.IsRunning() && Replica.RunSlice(target) && Replica.IsRunning())
            {
                ReplicaScanlines = Replica.EndFrame();
                Replica.BeginFrame();
                Replica.RunSlice(target);
            }
            ReplicaDone.store(ReplicaSlice, std::memory_order_release);
        }
        CompletedFrame.store(frame, std::memory_order_release);
    }
    MPInterface::SetThreadInterface(nullptr);
}

void NetSyncFrameRunner::OrderRadio(int inst)
{
    if (!FrameActive.load(std::memory_order_relaxed))
        return;
    if (inst == 0)
        WaitFor(ReplicaDone, PrimarySlice - 1);
    else
        WaitFor(PrimaryDone, ReplicaSlice);
}

void NetSyncFrameRunner::Begin(int inst) { OrderRadio(inst); DeterministicMP::Begin(inst); }
void NetSyncFrameRunner::End(int inst) { OrderRadio(inst); DeterministicMP::End(inst); }
int NetSyncFrameRunner::SendPacket(int inst, u8* data, int len, u64 timestamp) {
    OrderRadio(inst); return DeterministicMP::SendPacket(inst, data, len, timestamp);
}
int NetSyncFrameRunner::RecvPacket(int inst, u8* data, u64* timestamp) {
    OrderRadio(inst); return DeterministicMP::RecvPacket(inst, data, timestamp);
}
int NetSyncFrameRunner::SendCmd(int inst, u8* data, int len, u64 timestamp) {
    OrderRadio(inst); return DeterministicMP::SendCmd(inst, data, len, timestamp);
}
int NetSyncFrameRunner::SendReply(int inst, u8* data, int len, u64 timestamp, u16 aid) {
    OrderRadio(inst); return DeterministicMP::SendReply(inst, data, len, timestamp, aid);
}
int NetSyncFrameRunner::SendAck(int inst, u8* data, int len, u64 timestamp) {
    OrderRadio(inst); return DeterministicMP::SendAck(inst, data, len, timestamp);
}
int NetSyncFrameRunner::RecvHostPacket(int inst, u8* data, u64* timestamp) {
    OrderRadio(inst); return DeterministicMP::RecvHostPacket(inst, data, timestamp);
}
u16 NetSyncFrameRunner::RecvReplies(int inst, u8* data, u64 timestamp, u16 aidmask) {
    OrderRadio(inst); return DeterministicMP::RecvReplies(inst, data, timestamp, aidmask);
}
}
