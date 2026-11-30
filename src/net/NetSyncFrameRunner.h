/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include "DeterministicMP.h"

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace melonDS
{
class NDS;

// Runs two synchronized consoles. Radio operations retain primary-then-replica
// ordering within each emulated time slice, even when the CPU work overlaps.
class NetSyncFrameRunner final : public DeterministicMP
{
public:
    NetSyncFrameRunner(NDS& primary, NDS& replica);
    ~NetSyncFrameRunner() override;
    bool Start();
    void Stop();
    bool AdvanceFrame(int visible, u32& scanlines);

    void Begin(int inst) override;
    void End(int inst) override;
    int SendPacket(int inst, u8* data, int len, u64 timestamp) override;
    int RecvPacket(int inst, u8* data, u64* timestamp) override;
    int SendCmd(int inst, u8* data, int len, u64 timestamp) override;
    int SendReply(int inst, u8* data, int len, u64 timestamp, u16 aid) override;
    int SendAck(int inst, u8* data, int len, u64 timestamp) override;
    int RecvHostPacket(int inst, u8* data, u64* timestamp) override;
    u16 RecvReplies(int inst, u8* data, u64 timestamp, u16 aidmask) override;

private:
    static void WaitFor(const std::atomic<u64>& progress, u64 target);
    void OrderRadio(int inst);
    void RunReplica();

    NDS& Primary;
    NDS& Replica;
    bool OpenReplicaFrame = false;
    std::atomic<bool> FrameActive{false};
    alignas(64) std::atomic<u64> PrimaryDone{0};
    alignas(64) std::atomic<u64> ReplicaDone{0};
    // Keep frequently written progress counters on separate cache lines.
    alignas(64) u64 PrimarySlice = 0;
    alignas(64) u64 ReplicaSlice = 0;
    alignas(64) std::atomic<u64> LastSlice{0};
    alignas(64) std::atomic<u64> CompletedFrame{0};
    std::mutex FrameMutex;
    std::condition_variable FrameReady;
    bool Stopping = false;
    u64 RequestedFrame = 0;
    u64 FrameStart = 0;
    u32 ReplicaScanlines = 263;
    std::thread Worker;
};
}
