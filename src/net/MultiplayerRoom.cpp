/*
 * Copyright 2016-2025 melonDS team
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Two-peer Android adapter for the melonDS LAN protocol (see net/LAN.cpp).
 */
#include "MultiplayerRoom.h"
#include "RoomStun.h"
#include "Platform.h"
#include <enet/enet.h>
#include "xxhash/xxhash.h"
#include <algorithm>
#include <utility>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#ifdef __ANDROID__
#include <poll.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <unistd.h>
#endif

namespace melonDS::MultiplayerRoom {
namespace {
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
constexpr u32 Magic = 0x4946494E;     // NIFI
constexpr u32 RoomMagic = 0x504E414C; // LANP
constexpr u32 Version = 1;
constexpr u32 NetSyncVersion = 9;
constexpr size_t MaxFrame = 2048;
constexpr size_t ProofSize = 32;
constexpr u16 OnlineDiscoveryPort = 7064;
constexpr std::array<u8, 5> PunchMarker{0xff, 0xff, 'P', 'H', 1};
constexpr size_t PunchSize = PunchMarker.size() + 1 + sizeof(u64);
constexpr char SyncPrefix[] = "NetSync:";
constexpr u8 SyncBoot = 6, SyncTimeline = 7, SyncRequestInput = 8, SyncGuestInput = 9;
constexpr u8 SyncPackedBoot = 10;
constexpr u8 SyncKartReady = 11, SyncKartControl = 12, SyncKartTimeline = 13;
constexpr u8 SyncConfirmedOffer = 14, SyncConfirmedInputs = 15, SyncRequestConfirmed = 16;
constexpr u8 ConfirmedRaceFlag = 0x40;
constexpr size_t PackedHeaderSize = 17;
// The final four bytes of each lobby player record are reserved in protocol v9.
constexpr u32 PackedSaveCapability = 0x31534450;
constexpr u32 MarioKartRaceLinkCapability = 0x314b4d50;
constexpr u32 InputBufferLimit = 180;
constexpr size_t InputHistoryDepth = 6, RecoveryBatchLimit = 32;
constexpr size_t InputHeaderSize = 5, InputSampleSize = 5;
constexpr size_t GuestKeyCount = 12;
constexpr size_t GuestProgressOffset = InputHeaderSize + InputSampleSize + GuestKeyCount;
constexpr size_t GuestSampleSize = GuestProgressOffset + sizeof(u32);
constexpr size_t TimelineSampleSize = 2 * InputSampleSize + sizeof(u32);
constexpr size_t KartTimelineSampleSize = TimelineSampleSize + 2 * sizeof(u32);
constexpr auto InputRecoveryGrace = 24ms;
constexpr auto InputSamplePeriod = 16714us;
constexpr auto GuestProgressSpacing = 6ms;
constexpr auto InputRepeatSpacing = 7ms;
constexpr size_t PlayerRecordSize = 52; // original LAN::Player wire layout
constexpr u8 Init = 1, Info = 2, List = 3, Connect = 4, Disconnect = 5;
static_assert(sizeof(MPPacketHeader) == 24);

struct Frame {
    u32 type;
    u64 timestamp;
    Clock::time_point arrival;
    std::vector<u8> bytes;
};

struct TimelineInput {
    u32 ordinal = 0;
    std::array<FrameInput, 2> players{};
    u32 guestSequence = 0;
    bool startKartRaceLink = false;
    std::array<u32, 2> kartControls{};
    u8 confirmedTiming = 0;
};

struct ConfirmedInput {
    u32 ordinal = 0;
    FrameInput input{};
    u32 kartControl = 0;
    Clock::time_point accelerationPressed{};
};

struct GuestInput {
    u32 sequence = 0;
    Clock::time_point accelerationStarted{};
};

enum class State { Idle, Prepared, Hosting, Connecting, Joined };

void write32(u8 *dest, u32 value) {
    std::memcpy(dest, &value, sizeof(value));
}
u32 read32(const u8 *source) {
    u32 result;
    std::memcpy(&result, source, sizeof(result));
    return result;
}

std::vector<u8> bootMessage(u64 hash, const u8* save, u32 length, bool allowPacked) {
    std::vector<u8> result(9 + length);
    std::memcpy(result.data() + 1, &hash, sizeof hash);
    if (allowPacked && length >= 512) {
        ENetBuffer raw{};
        raw.data = const_cast<u8*>(save);
        raw.dataLength = length;
        if (auto* coder = enet_range_coder_create()) {
            const size_t packed = enet_range_coder_compress(coder, &raw, 1, length,
                result.data() + PackedHeaderSize, result.size() - PackedHeaderSize);
            enet_range_coder_destroy(coder);
            if (packed && PackedHeaderSize + packed < result.size()) {
                result[0] = SyncPackedBoot;
                write32(result.data() + 9, length);
                write32(result.data() + 13, enet_crc32(&raw, 1));
                result.resize(PackedHeaderSize + packed);
                return result;
            }
        }
    }
    result[0] = SyncBoot;
    if (length)
        std::memcpy(result.data() + 9, save, length);
    return result;
}

void writeName(u8 *dest, const std::string &name) {
    std::memcpy(dest, name.data(), std::min<size_t>(31, name.size()));
}
std::string readName(const u8 *bytes) {
    size_t len = 0;
    while (len < 31 && bytes[len] != 0)
        ++len;
    return std::string(reinterpret_cast<const char *>(bytes), len);
}
bool resolve(ENetAddress &address, const std::string &name, int port, bool any) {
    if (port < (any ? 0 : 1) || port > 65535)
        return false;
    address.port = static_cast<enet_uint16>(port);
    if (any && (name.empty() || name == "0.0.0.0")) {
        address.host = ENET_HOST_ANY;
        return true;
    }
    return !name.empty() && enet_address_set_host(&address, name.c_str()) == 0;
}

class Room final : public MPInterface {
  public:
    Room() : initialized(enet_initialize() == 0), worker(&Room::work, this) {}
    ~Room() override {
        {
            std::lock_guard lock(mutex);
            shutdown = true;
            clear();
        }
        changed.notify_all();
        worker.join();
        if (initialized)
            enet_deinitialize();
    }
    bool startHost(const std::string &bind, int port, const std::string &name, bool prepared, const std::string &proofs) {
        ENetAddress address{};
        const bool sync = proofs.rfind(SyncPrefix, 0) == 0;
        const std::string auth = sync ? proofs.substr(sizeof(SyncPrefix) - 1) : proofs;
        if (!auth.empty() && auth.size() != 2 * ProofSize)
            return false;
        if (!prepared && !resolve(address, bind, port, true))
            return false;
        std::lock_guard lock(mutex);
        if (!open(address, prepared))
            return false;
        role = State::Hosting;
        id = 0;
        ownName = name;
        roomProofs = auth;
        frameSync = sync;
        if (sync) {
            host->maximumPacketSize = MaxBootSave + 9;
            host->maximumWaitingData = MaxBootSave + 128 * 1024;
        }
        internetSocket = internetSocket || !auth.empty();
        changed.notify_all();
        return true;
    }
    bool startClient(const std::string &target, int port, const std::string &name, bool prepared, const std::string &proofs, bool followHost = false) {
        ENetAddress address{};
        const bool sync = proofs.rfind(SyncPrefix, 0) == 0;
        const std::string auth = sync ? proofs.substr(sizeof(SyncPrefix) - 1) : proofs;
        if (!auth.empty() && auth.size() != 2 * ProofSize)
            return false;
        if (!resolve(address, target, port, false))
            return false;
        std::unique_lock lock(mutex);
        if (!open(ENetAddress{ENET_HOST_ANY, 0}, prepared))
            return false;
        peer = enet_host_connect(host, &address, 2, 0);
        if (!peer) {
            clear();
            return false;
        }

        ownName = name;
        roomProofs = auth;
        frameSync = sync;
        if (sync) {
            host->maximumPacketSize = MaxBootSave + 9;
            host->maximumWaitingData = MaxBootSave + 128 * 1024;
        }
        internetSocket = internetSocket || !auth.empty();
        role = State::Connecting;
        followLocalHost = followHost && !prepared && auth.empty();
        if (!auth.empty())
            beginPunch(address);
        const auto generation = serial;
        changed.notify_all();
        changed.wait_for(lock, auth.empty() ? 5s : 14s, [&] { return serial != generation || role != State::Connecting; });
        if (serial != generation)
            return false;
        if (role == State::Joined)
            return true;
        clear();
        return false;
    }
    std::string prepare(const std::string &bind, int port, const std::string &stun, int stunPort) {
        ENetAddress local{}, server{};
        if (!resolve(local, bind, port, true) || !resolve(server, stun, stunPort, false))
            return {};
        std::unique_lock lock(mutex);
        if (!open(local, false))
            return {};
        role = State::Prepared;
        internetSocket = true;
        const auto generation = serial;
        auto binding = Stun::NewRequest();
        if (!binding) {
            clear();
            return {};
        }
        const auto end = Clock::now() + 2400ms;
        auto nextSend = Clock::now();
        do {
            if (Clock::now() >= nextSend) {
                ENetBuffer buf{};
                buf.data = binding->data();
                buf.dataLength = binding->size();
                enet_socket_send(host->socket, &server, &buf, 1);
                nextSend += 400ms;
            }
            for (int i = 0; i < 8; ++i) {
                std::array<u8, 1024> bytes{};
                ENetBuffer buf{};
                buf.data = bytes.data();
                buf.dataLength = bytes.size();
                ENetAddress from{};
                int size = enet_socket_receive(host->socket, &from, &buf, 1);
                if (size <= 0)
                    break;
                if (from.host != server.host || from.port != server.port)
                    continue;
                auto found = Stun::MappedEndpoint(bytes.data(), size, *binding);
                if (!found.empty()) {
                    Platform::Log(Platform::LogLevel::Debug, "NetSync local UDP port %u\n", unsigned(host->address.port));
                    return found;
                }
            }
            changed.wait_for(lock, 12ms,
                             [&] { return serial != generation || role != State::Prepared; });
            if (serial != generation || role != State::Prepared)
                return {};
        } while (Clock::now() < end);
        clear();
        return {};
    }
    bool punch(const std::string &target, int port) {
        ENetAddress dest{};
        if (!resolve(dest, target, port, false))
            return false;
        std::lock_guard lock(mutex);
        if (role != State::Hosting)
            return false;
        beginPunch(dest);
        changed.notify_all();
        return true;
    }
    void stopRoom() {
        std::lock_guard lock(mutex);
        clear();
    }
    std::vector<std::string> names() {
        std::lock_guard lock(mutex);
        if (role == State::Hosting)
            return announced ? std::vector<std::string>{ownName, remoteName}
                             : std::vector<std::string>{ownName};
        if (role == State::Joined)
            return {remoteName, ownName};
        return {};
    }
    bool active() {
        std::lock_guard lock(mutex);
        return role == State::Hosting || role == State::Joined;
    }
    int playerId() {
        std::lock_guard lock(mutex);
        return role == State::Hosting || role == State::Joined ? id : -1;
    }

    bool syncEnabled() {
        std::lock_guard lock(mutex);
        return frameSync && !syncFailed && (role == State::Hosting || role == State::Joined);
    }
    bool hasMarioKartRaceLinkPeer() {
        std::lock_guard lock(mutex);
        return announced && frameSync && !syncFailed && marioKartRaceLinkPeer;
    }
    void offerKartRaceLink(u32 frame, u32 control) {
        std::lock_guard lock(mutex);
        if (!marioKartRaceLinkPeer || !announced || syncFailed || kartRaceStarted || frame != nextInputFrame)
            return;
        if (id == 0) {
            hostRaceReadyOrdinal = frame + 1;
        } else if (!lastRaceOfferOrdinal || frame + 1 - lastRaceOfferOrdinal >= 60) {
            // Older peers ignore this versioned offer and continue with host-owned input.
            if (!lastRaceOfferOrdinal) {
                const std::array<u8, 2> offer{SyncConfirmedOffer, 1};
                if (!sendRaw(0, offer.data(), offer.size(), ENET_PACKET_FLAG_RELIABLE))
                    return;
            }
            std::array<u8, 9> msg{SyncKartReady};
            write32(msg.data() + 5, control);
            write32(msg.data() + 1, frame + 1);
            if (sendRaw(0, msg.data(), msg.size(), ENET_PACKET_FLAG_RELIABLE)) {
                lastRaceOfferOrdinal = frame + 1;
                lastKartControl = control;
            }
        }
    }

    void setInputReader(FrameInputReader reader, void* context) {
        std::lock_guard lock(mutex);
        inputReader = reader;
        inputContext = context;
    }

    u32 guestPlaybackBacklog() const {
        return guestBacklog.load(std::memory_order_relaxed);
    }
    bool guestUsesHostClock() const {
        return hostClockActive.load(std::memory_order_relaxed);
    }

    void sendLocalInputChanged(FrameInput input) {
        std::lock_guard lock(mutex);
        if (confirmedTiming) {
            pendingLocalKeys |= lastEvent.keys & ~input.keys;
            if ((lastEvent.keys & 1) && !(input.keys & 1))
                localAccelerationPressed = Clock::now();
            if (input.touching && !lastEvent.touching)
                pendingLocalTouch = input;
            lastEvent = input;
            return;
        }
        if (id != 1 || !announced || !frameSync || syncFailed || !localRomHash || localRomHash != remoteRomHash)
            return;
        if (input.keys == transmittedGuestInput.keys && input.touching == transmittedGuestInput.touching &&
            (!input.touching || (input.x == transmittedGuestInput.x && input.y == transmittedGuestInput.y)))
            return;
        transmitGuestInput(input);
    }

    bool consumeGuestPlaybackStart() {
        std::lock_guard lock(mutex);
        return std::exchange(guestPlaybackStarted, false);
    }

    bool exchangeBootSave(u64 romHash, const u8* save, u32 length, std::vector<u8>& remote) {
        std::unique_lock lock(mutex);
        if (!announced || !frameSync || syncFailed || length > MaxBootSave || (length && !save))
            return false;
        const auto generation = syncGeneration;
        if (!localRomHash) {
            auto message = bootMessage(romHash, save, length, packedSave);
            if (!sendRaw(0, message.data(), message.size(), ENET_PACKET_FLAG_RELIABLE))
                return false;
            Platform::Log(Platform::LogLevel::Info, "NetSync save exchange: %u bytes, %u on wire (%s)\n",
                length, static_cast<unsigned>(message.size()), message[0] == SyncPackedBoot ? "packed" : "raw");
            localRomHash = romHash;
        }
        if (!changed.wait_for(lock, 10s, [&] {
                return remoteRomHash || !announced || syncFailed || generation != syncGeneration;
            }) || !announced || syncFailed || generation != syncGeneration)
            return false;
        if (remoteRomHash != romHash || remoteBootSave.size() != length) {
            failNetSync("NetSync needs the same ROM and save type on both devices");
            return false;
        }
        remote = std::move(remoteBootSave);
        return true;
    }

    bool exchangeInput(u32 frame, u64 romHash, FrameInput local, std::array<FrameInput, 2> &inputs,
                       u64* guestPressNs, bool* startKartRaceLink, u32 localKartControl, std::array<u32, 2>* kartControls) {
        if (startKartRaceLink)
            *startKartRaceLink = false;
        if (guestPressNs)
            *guestPressNs = 0;
        std::unique_lock lock(mutex);
        if (!announced || !frameSync || syncFailed || frame != nextInputFrame)
            return false;
        const auto generation = syncGeneration;
        const auto interrupted = [&] { return !announced || syncFailed || syncGeneration != generation; };
        if (!localRomHash) {
            std::array<u8, 9> message{SyncBoot};
            std::memcpy(message.data() + 1, &romHash, sizeof romHash);
            if (!sendRaw(0, message.data(), message.size(), ENET_PACKET_FLAG_RELIABLE))
                return false;
            localRomHash = romHash;
        }
        if (!changed.wait_for(lock, 500ms, [&] { return remoteRomHash || interrupted(); }) || interrupted())
            return false;
        if (localRomHash != remoteRomHash) {
            failNetSync("NetSync requires identical ROMs on both devices");
            return false;
        }
        const u32 ordinal = frame + 1;
        if (confirmedTiming)
            return exchangeConfirmed(lock, ordinal, local, localKartControl, inputs, kartControls, guestPressNs);
        if (id == 0) {
            // Keep the guest close enough to the live race to react. Include
            // time for input and timeline packets to travel in both directions.
            const auto canAdvance = [&] {
                const auto travelFrames = (std::min(peer->roundTripTime, 200u) + 16) / 17;
                return frame - guestPlaybackFrame < travelFrames + 2;
            };
            if (!canAdvance()) {
                const auto started = Clock::now();
                const bool ready = changed.wait_until(lock, started + 150ms, [&] { return interrupted() || canAdvance(); });
                recordWait(inputWait, started, !ready);
                if (!ready || interrupted())
                    return false;
            }
            // Read local controls after the wait so the host also uses current inputs.
            auto current = inputReader ? inputReader(inputContext) : local;
            current.keys &= 0xfff;
            current.y = std::min<u8>(current.y, 191);
            const auto now = Clock::now();
            const bool guestActive = guestSequenceReceived && now - lastGuestSampleReceived < 300ms;
            inputs = {current, guestActive ? latestGuestInput : FrameInput{}};
            if (guestActive)
                inputs[1].keys &= ~guestPressed;
            guestPressed = 0;
            // The host records the handoff in the same ordered, recoverable
            // timeline as player input. Both peers switch on the same frame.
            const bool startRace = startKartRaceLink && !kartRaceStarted && hostRaceReadyOrdinal == ordinal &&
                guestRaceReadyOrdinal && guestRaceReadyOrdinal <= ordinal && ordinal - guestRaceReadyOrdinal < InputBufferLimit;
            if (startRace) {
                kartRaceStarted = *startKartRaceLink = true;
                if (peerConfirmedOffer) {
                    const u32 rtt = measuredRaceRtt();
                    const u8 lead = rtt <= 22 ? 0 : std::clamp((rtt + 16) / 34, 1u, 8u);
                    confirmedTiming = ConfirmedRaceFlag | (lead << 1);
                    Platform::Log(Platform::LogLevel::Info, "Confirmed race input: %u frame lead, RTT %u ms\n", lead, rtt);
                }
            }
            if (kartRaceStarted && !pendingKartControls.empty()) {
                lastKartControl = pendingKartControls.front();
                pendingKartControls.pop_front();
            }
            const std::array<u32, 2> words{localKartControl, lastKartControl};
            if (kartControls)
                *kartControls = words;
            timeline[ordinal % InputBufferLimit] = {ordinal, inputs, guestActive ? guestSequenceReceived : 0, startRace, words, confirmedTiming};
            newestTimeline = ordinal;
            lastTimelineSentAt = now;
            if (frame == 0)
                Platform::Log(Platform::LogLevel::Info, "NetSync host: immediate local input\n");
            if (!(current.keys & 1) && !wasAccelerating)
                Platform::Log(Platform::LogLevel::Debug, "NetSync host acceleration applied on the current frame\n");
            wasAccelerating = !(current.keys & 1);
            sendTimeline(ordinal, InputHistoryDepth, false);
        } else {
            // Short menu or finish commands can change back on the very next frame.
            // Preserve every transition on ENet's ordered channel. Gameplay input
            // continues on the ordinary low-latency channel independently.
            if (kartRaceStarted && lastKartControl != localKartControl) {
                std::array<u8, 5> msg{SyncKartControl};
                write32(msg.data() + 1, localKartControl);
                if (!sendRaw(0, msg.data(), msg.size(), ENET_PACKET_FLAG_RELIABLE)) {
                    failNetSync("Could not send a Mario Kart control change");
                    return false;
                }
                lastKartControl = localKartControl;
            }
            if (!inputReader && frame != lastGuestFallbackFrame) {
                transmitGuestInput(local);
                lastGuestFallbackFrame = frame;
            }
            if (!presentationDelay) {
                // Start with the first frame. Holding several completed frames
                // adds the same delay to every input returned by the host.
                presentationDelay = 1;
                Platform::Log(Platform::LogLevel::Info, "NetSync guest: %u frames of playback buffer (RTT %u ms)\n",
                              presentationDelay, peer->roundTripTime);
            }
            const auto started = Clock::now();
            // Recover the first ordinal the same way as subsequent frames.
            // The host may have sent it while this peer was still loading.
            const auto &packet = timeline[ordinal % InputBufferLimit];
            if (packet.ordinal != ordinal) {
                const auto ready = [&] { return interrupted() || packet.ordinal == ordinal; };
                changed.wait_until(lock, started + InputRecoveryGrace, [&] {
                    return ready() || newestTimeline > ordinal;
                });
                if (!ready()) {
                    std::array<u8, InputHeaderSize> request{SyncRequestInput};
                    write32(request.data() + 1, ordinal);
                    sendRaw(0, request.data(), request.size(), ENET_PACKET_FLAG_RELIABLE);
                    ++inputRequests;
                }
                const bool received = changed.wait_until(lock, started + 500ms, ready);
                recordWait(inputWait, started, !received);
                if (!received || interrupted())
                    return false;
            }
            inputs = packet.players;
            if (kartControls)
                *kartControls = packet.kartControls;
            if (packet.startKartRaceLink && startKartRaceLink) {
                kartRaceStarted = *startKartRaceLink = true;
                confirmedTiming = packet.confirmedTiming;
                if (confirmedTiming)
                    hostClockActive.store(false, std::memory_order_relaxed);
            }
            const u32 bufferedFrames = newestTimeline - ordinal;
            // Keep a single frame of jitter tolerance and drain the rest.
            guestBacklog.store(bufferedFrames > 1 ? bufferedFrames - 1 : 0, std::memory_order_relaxed);
            if (frame == 0) {
                guestPlaybackStarted = true;
                hostClockActive.store(true, std::memory_order_relaxed);
            }
            const bool accelerating = !(inputs[1].keys & 1);
            if (accelerating && !wasAccelerating && packet.guestSequence) {
                const auto &sample = guestSamples[packet.guestSequence % InputBufferLimit];
                if (sample.sequence == packet.guestSequence && sample.accelerationStarted != Clock::time_point{}) {
                    if (guestPressNs)
                        *guestPressNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
                            sample.accelerationStarted.time_since_epoch()).count();
                    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - sample.accelerationStarted);
                    Platform::Log(Platform::LogLevel::Debug, "NetSync guest acceleration applied after %llu ms (%u timeline frames queued)\n",
                                  static_cast<unsigned long long>(elapsed.count()), bufferedFrames);
                }
            }
            wasAccelerating = accelerating;
        }
        nextInputFrame = ordinal;
        if (id == 1 && inputReader && Clock::now() - lastGuestSampleSent >= GuestProgressSpacing) {
            // Tell the host immediately when there is room for another frame.
            // The worker still reports input periodically when playback stalls.
            transmitGuestInput(inputReader(inputContext));
            nextGuestSample = Clock::now() + InputSamplePeriod;
        }
        return true;
    }

    void Process() override {} // The lobby must also run while the game is closed or paused.
    void Begin(int) override {
        std::lock_guard lock(mutex);
        lostGameHost.store(false, std::memory_order_relaxed);
        radio = true;
        if (announced)
            sendControl(Connect);
    }
    void End(int) override {
        std::lock_guard lock(mutex);
        radio = false;
        if (announced)
            sendControl(Disconnect);
        frames.clear();
        replies.clear();
        guestOfPeer = false;
        lostGameHost.store(false, std::memory_order_relaxed);
        changed.notify_all();
    }
    int SendPacket(int, u8 *data, int n, u64 ts) override {
        return send(0, data, n, ts);
    }
    int SendCmd(int, u8 *data, int n, u64 ts) override {
        return send(1, data, n, ts);
    }
    int SendReply(int, u8 *data, int n, u64 ts, u16 aid) override {
        return send(2u | (u32(aid) << 16), data, n, ts);
    }
    int SendAck(int, u8 *data, int n, u64 ts) override {
        return send(3, data, n, ts);
    }
    int RecvPacket(int, u8 *data, u64 *ts) override {
        return receive(data, ts, false);
    }
    int RecvHostPacket(int, u8 *data, u64 *ts) override {
        return receive(data, ts, true);
    }
    u16 RecvReplies(int, u8 *dest, u64 ts, u16 mask) override {
        if (!live.load(std::memory_order_acquire) || !mask)
            return 0;
        std::unique_lock lock(mutex);
        const auto deadline = Clock::now() + receiveWindow();
        while (radio && announced && remoteRadio) {
            prune(replies);
            while (!replies.empty()) {
                Frame f = std::move(replies.front());
                replies.pop_front();
                if (ts > f.timestamp && ts - f.timestamp > 32)
                    continue;
                const unsigned aid = f.type >> 16;
                if (f.bytes.empty())
                    return 0;
                if (!(mask & (1u << aid)))
                    continue;
                std::memcpy(dest + (aid - 1) * 1024, f.bytes.data(), f.bytes.size());
                return static_cast<u16>(1u << aid); // Rooms have exactly two peers.
            }
            const auto started = Clock::now();
            const bool timedOut = changed.wait_until(lock, deadline) == std::cv_status::timeout;
            recordWait(replyWait, started, timedOut);
            if (timedOut)
                break;
        }
        return 0;
    }

  private:
    struct WaitStats {
        u64 elapsed = 0;
        unsigned timeouts = 0;
    };
    void recordWait(WaitStats &stats, Clock::time_point started, bool timeout) {
        stats.elapsed += std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - started).count();
        stats.timeouts += timeout;
    }
    void reportWaits() {
        if (!announced || (!radio && !frameSync) || Clock::now() < nextReport)
            return;
        const auto rtt = peer ? peer->roundTripTime : 0;
        if (frameSync) {
            if (localRomHash && remoteRomHash)
                Platform::Log(Platform::LogLevel::Info,
                    "NetSync %s: RTT %u ms, last 5s waiting %llu ms (%u timeouts, %u input requests)\n",
                    id == 0 ? "host" : "guest", rtt,
                    static_cast<unsigned long long>(inputWait.elapsed / 1000), inputWait.timeouts, inputRequests);
            inputWait = {};
            inputRequests = 0;
            nextReport = Clock::now() + 5s;
            return;
        }
        Platform::Log(Platform::LogLevel::Info,
            "%s radio %s: RTT %u ms; last 5s waiting host=%llu ms (%u timeouts), replies=%llu ms (%u timeouts)\n",
            internetSocket ? "Online" : "Same Wi-Fi", id == 0 ? "host" : "guest", rtt,
            static_cast<unsigned long long>(hostWait.elapsed / 1000), hostWait.timeouts,
            static_cast<unsigned long long>(replyWait.elapsed / 1000), replyWait.timeouts);
        hostWait = {};
        replyWait = {};
        nextReport = Clock::now() + 5s;
    }
    std::chrono::milliseconds receiveWindow() const {
        unsigned delay = internetSocket ? 100 : 0;
        if (peer && peer->lastReceiveTime &&
            (!internetSocket || peer->roundTripTime < ENET_PEER_DEFAULT_ROUND_TRIP_TIME)) {
            const unsigned estimate = std::min(200u, peer->roundTripTime) +
                                      2 * std::min(50u, peer->roundTripTimeVariance);
            // Preserve room for a full round trip and mobile-network jitter.
            delay = internetSocket ? std::max(40u, estimate + 16) : estimate + 8;
        }
        return std::chrono::milliseconds(std::max(RecvTimeout, static_cast<int>(std::min(delay, 200u))));
    }
    void prune(std::deque<Frame> &q) {
        if (q.empty())
            return;
        const auto now = Clock::now();
        const auto ordinaryLimit = now - std::max(50ms, receiveWindow());
        while (!q.empty()) {
            const auto &frame = q.front();
            auto limit = ordinaryLimit;
            if (frame.type == 0 && frame.bytes.size() >= 36) {
                // The DS host sleeps between beacons. A single authentication or
                // association request must survive until its next receive window.
                const unsigned subtype = frame.bytes[12] & 0xfc;
                if (subtype == 0x00 || subtype == 0x10 || subtype == 0x20 ||
                    subtype == 0x30 || subtype == 0xb0)
                    limit = now - 1500ms;
            }
            if (frame.arrival >= limit)
                break;
            q.pop_front();
        }
    }
    int receive(u8 *data, u64 *ts, bool wait) {
        if (!live.load(std::memory_order_acquire))
            return wait && lostGameHost.exchange(false, std::memory_order_relaxed) ? -1 : 0;
        std::unique_lock lock(mutex);
        prune(frames);
        if (wait && radio && announced && frames.empty()) {
            const auto started = Clock::now();
            const bool received = changed.wait_for(lock, receiveWindow(), [&] {
                return !frames.empty() || !announced || !radio ||
                       lostGameHost.load(std::memory_order_relaxed) || (guestOfPeer && !remoteRadio);
            });
            recordWait(hostWait, started, !received);
            prune(frames);
        }
        if (frames.empty()) {
            if (wait && (lostGameHost.exchange(false, std::memory_order_relaxed) ||
                         (guestOfPeer && (!announced || !remoteRadio)))) {
                guestOfPeer = false;
                return -1;
            }
            return 0;
        }
        Frame f = std::move(frames.front());
        frames.pop_front();
        if (f.type == 1)
            guestOfPeer = true;
        std::memcpy(data, f.bytes.data(), f.bytes.size());
        *ts = f.timestamp;
        return static_cast<int>(f.bytes.size());
    }
    bool sendRaw(int channel, const u8 *data, size_t len, enet_uint32 flags) {
        if (!peer)
            return false;
        auto *packet = enet_packet_create(data, len, flags);
        if (!packet)
            return false;
        if (enet_peer_send(peer, channel, packet) < 0) {
            enet_packet_destroy(packet);
            return false;
        }
        enet_host_flush(host);
        return true;
    }
    int send(u32 type, const u8 *data, int n, u64 ts) {
        if (!live.load(std::memory_order_acquire) || n < 0 || n > static_cast<int>(MaxFrame) ||
            (n && !data))
            return 0;
        if ((type & 0xffff) == 2 && (n > 1024 || (n && ((type >> 16) < 1 || (type >> 16) > 15))))
            return 0;
        std::lock_guard lock(mutex);
        if (!announced || !radio)
            return 0;
        std::array<u8, sizeof(MPPacketHeader) + MaxFrame> buf;
        const MPPacketHeader h{Magic, static_cast<u32>(id), type, static_cast<u32>(n), ts};
        std::memcpy(buf.data(), &h, sizeof h);
        if (n)
            std::memcpy(buf.data() + sizeof h, data, n);
        return sendRaw(1, buf.data(), sizeof h + n, ENET_PACKET_FLAG_UNSEQUENCED) ? n : 0;
    }
    void sendControl(u8 cmd) {
        sendRaw(0, &cmd, 1, ENET_PACKET_FLAG_RELIABLE);
    }
    bool open(const ENetAddress &local, bool prepared) {
        if (prepared)
            return host && role == State::Prepared;
        clear();
        if (!initialized)
            return false;
        host = enet_host_create(&local, 1, 2, 0, 0);
        if (!host)
            return false;
        host->intercept = [](ENetHost* transport, ENetEvent*) {
            return workerRoom->receivePunch(*transport);
        };
        host->maximumPacketSize = 4096;
        host->maximumWaitingData = 128 * 1024;
        return true;
    }
    void clear() {
        ++serial;
        if (guestOfPeer)
            lostGameHost.store(true, std::memory_order_relaxed);
        live.store(false, std::memory_order_release);
        if (peer)
            enet_peer_disconnect_now(peer, 0);
        if (host)
            enet_host_destroy(host);
        host = nullptr;
        peer = nullptr;
        role = State::Idle;
        announced = false;
        remoteRadio = false;
        frames.clear();
        replies.clear();
        id = -1;
        roomProofs.clear();
        frameSync = false;
        resetSyncInputs();
        guestOfPeer = false;
        internetSocket = false;
        punchUntil = {};
        discoveredAddress = {};
        usedDiscoveredAddress = false;
        followLocalHost = false;
        hostWait = {};
        replyWait = {};
        changed.notify_all();
    }
    void beginPunch(ENetAddress address) {
        punchDest = address;
        nextPunch = Clock::now();
        punchUntil = nextPunch + (role == State::Connecting ? 14s : 3s);
    }
    void sendLocalDiscovery() {
        sendPunch(ENetAddress{ENET_HOST_BROADCAST, OnlineDiscoveryPort}, 0);
#ifdef __ANDROID__
        ifaddrs* interfaces = nullptr;
        if (getifaddrs(&interfaces) != 0)
            return;
        for (const auto* entry = interfaces; entry; entry = entry->ifa_next) {
            if (!entry->ifa_broadaddr || entry->ifa_broadaddr->sa_family != AF_INET ||
                (entry->ifa_flags & (IFF_UP | IFF_BROADCAST)) != (IFF_UP | IFF_BROADCAST))
                continue;
            const auto* address = reinterpret_cast<const sockaddr_in*>(entry->ifa_broadaddr);
            if (address->sin_addr.s_addr)
                sendPunch(ENetAddress{address->sin_addr.s_addr, OnlineDiscoveryPort}, 0);
        }
        freeifaddrs(interfaces);
#endif
    }
    u64 punchTag() const {
        // A room marker only. The actual ENet handshake still checks both proofs.
        return XXH64(roomProofs.data(), roomProofs.size(), 0x5049544148415941ULL);
    }
    void sendPunch(const ENetAddress& destination, u8 reply) {
        if (roomProofs.empty())
            return;
        std::array<u8, PunchSize> bytes{};
        std::copy(PunchMarker.begin(), PunchMarker.end(), bytes.begin());
        bytes[PunchMarker.size()] = reply;
        const u64 tag = punchTag();
        std::memcpy(bytes.data() + PunchMarker.size() + 1, &tag, sizeof tag);
        ENetBuffer packet{};
        packet.data = bytes.data();
        packet.dataLength = bytes.size();
        enet_socket_send(host->socket, &destination, &packet, 1);
    }
    int receivePunch(const ENetHost& transport) {
        const auto* packet = transport.receivedData;
        if (transport.receivedDataLength != PunchSize ||
            !std::equal(PunchMarker.begin(), PunchMarker.end(), packet))
            return 0;
        if (roomProofs.empty() || announced || (role != State::Hosting && role != State::Connecting))
            return 1;
        u64 tag;
        std::memcpy(&tag, packet + PunchMarker.size() + 1, sizeof tag);
        const u8 reply = packet[PunchMarker.size()];
        if (reply > 1 || tag != punchTag())
            return 1;
        if (!reply)
            sendPunch(transport.receivedAddress, 1);
        if (role == State::Connecting && peer && !usedDiscoveredAddress) {
            const auto& from = transport.receivedAddress;
            if (from.host != peer->address.host || from.port != peer->address.port)
                discoveredAddress = from;
        }
        return 1;
    }
    inline static thread_local Room* workerRoom = nullptr;
    void work() {
        workerRoom = this;
        std::unique_lock lock(mutex);
#ifdef __ANDROID__
        int socketReader = -1;
        u64 socketGeneration = 0;
#endif
        while (!shutdown) {
#ifdef __ANDROID__
            if (socketGeneration != serial) {
                if (socketReader >= 0)
                    close(socketReader);
                socketReader = -1;
                socketGeneration = serial;
            }
#endif
            if (!host || role == State::Prepared) {
                changed.wait(lock, [&] { return shutdown || (host && role != State::Prepared); });
                continue;
            }
            if (Clock::now() < punchUntil && Clock::now() >= nextPunch) {
                sendPunch(punchDest, 0);
                if (role == State::Connecting && !usedDiscoveredAddress)
                    sendLocalDiscovery();
                nextPunch = Clock::now() + 100ms;
            }
            ENetEvent event{};
            for (int i = 0; host && i < 64 && enet_host_service(host, &event, 0) > 0; ++i)
                process(event);
            // Retry from the same UDP socket after seeing where the other device
            // actually sent from. This also handles same-Wi-Fi NAT hairpinning.
            if (role == State::Connecting && peer && discoveredAddress.port && !usedDiscoveredAddress) {
                enet_peer_reset(peer);
                peer = enet_host_connect(host, &discoveredAddress, 2, 0);
                usedDiscoveredAddress = true;
                if (!peer) {
                    clear();
                    continue;
                }
                beginPunch(discoveredAddress);
            }
            if (role == State::Hosting && peer && !roomProofs.empty() &&
                !announced && Clock::now() >= handshakeDeadline)
                rejectGuest();
            pumpSyncInputs();
            reportWaits();
#ifdef __ANDROID__
            if (host && announced && (radio || frameSync)) {
                // A duplicate keeps the descriptor valid while the room can be
                // closed or replaced by another thread. Only ENet reads it.
                if (socketReader < 0)
                    socketReader = dup(host->socket);
                if (socketReader >= 0) {
                    pollfd incoming{socketReader, POLLIN, 0};
                    lock.unlock();
                    const int ready = poll(&incoming, 1, 5);
                    lock.lock();
                    if (ready >= 0)
                        continue;
                }
            }
#elif defined(_WIN32)
            if (host && announced && (radio || frameSync)) {
                const auto socket = host->socket;
                enet_uint32 condition = ENET_SOCKET_WAIT_RECEIVE;
                lock.unlock();
                const int ready = enet_socket_wait(socket, &condition, 2);
                lock.lock();
                if (ready == 0)
                    continue;
            }
#endif
            changed.wait_for(lock, announced && (radio || frameSync) ? 1ms : 5ms);
        }
#ifdef __ANDROID__
        if (socketReader >= 0)
            close(socketReader);
#endif
    }
    void process(const ENetEvent &e) {
        if (e.type == ENET_EVENT_TYPE_CONNECT) {
            if (role == State::Hosting) {
                peer = e.peer;
                handshakeDeadline = Clock::now() + 5s;
                std::array<u8, 11 + ProofSize> msg{Init};
                write32(msg.data() + 1, RoomMagic);
                write32(msg.data() + 5, roomVersion());
                msg[9] = 1;
                msg[10] = 2;
                if (!roomProofs.empty())
                    std::memcpy(msg.data() + 11, roomProofs.data(), ProofSize);
                sendRaw(0, msg.data(), 11 + proofLength(), ENET_PACKET_FLAG_RELIABLE);
            }
            // Keep wireless frames from being discarded solely because RTT varies over Wi-Fi.
            enet_peer_throttle_configure(e.peer, ENET_PEER_PACKET_THROTTLE_INTERVAL,
                                         ENET_PEER_PACKET_THROTTLE_SCALE, 0);
            return;
        }
        if (e.type == ENET_EVENT_TYPE_DISCONNECT && e.peer == peer) {
            if (role != State::Hosting) {
                clear();
                return;
            }
            peer = nullptr;
            resetSyncInputs();
            if (guestOfPeer)
                lostGameHost.store(true, std::memory_order_relaxed);
            guestOfPeer = false;
            announced = false;
            remoteRadio = false;
            live.store(false, std::memory_order_release);
            frames.clear();
            replies.clear();
            changed.notify_all();
            return;
        }
        if (e.type != ENET_EVENT_TYPE_RECEIVE)
            return;
        const auto* d = e.packet->data;
        const size_t n = e.packet->dataLength;
        const bool bootSave = announced && frameSync && e.channelID == 0 &&
                              n >= 9 && n <= MaxBootSave + 9 &&
                              (d[0] == SyncBoot || (packedSave && d[0] == SyncPackedBoot));
        if (e.peer == peer && n && (n <= 4096 || bootSave)) {
            if (e.channelID == 0)
                control(d, n);
            else if (e.channelID == 1 && announced) {
                if (frameSync && (d[0] == SyncTimeline || d[0] == SyncKartTimeline || d[0] == SyncConfirmedOffer || d[0] == SyncConfirmedInputs || d[0] == SyncGuestInput))
                    syncControl(d, n);
                else if (radio)
                    incoming(d, n);
            }
        }
        enet_packet_destroy(e.packet);
    }
    void resetSyncInputs() {
        ++syncGeneration;
        roundTripCount = probeSequence = 0;
        nextRaceProbe = {};
        peerConfirmedOffer = false;
        confirmedTiming = 0;
        localOrdinals = {};
        remoteOrdinals = {};
        lastEvent = pendingLocalTouch = {};
        pendingLocalKeys = 0;
        lastLocalOrdinal = repeatedOrdinal = 0;
        lastOrdinalSentAt = nextOrdinalRecovery = localAccelerationPressed = {};
        packedSave = false;
        marioKartRaceLinkPeer = false;
        kartRaceStarted = false;
        hostRaceReadyOrdinal = guestRaceReadyOrdinal = lastRaceOfferOrdinal = lastKartControl = 0;
        pendingKartControls.clear();
        localRomHash = remoteRomHash = 0;
        remoteBootSave.clear();
        nextInputFrame = newestTimeline = 0;
        lastTimelineRepeated = guestSequenceReceived = guestSequenceSent = 0;
        guestPlaybackFrame = 0;
        lastGuestFallbackFrame = UINT32_MAX;
        presentationDelay = 0;
        syncFailed = wasAccelerating = guestPlaybackStarted = false;
        guestBacklog.store(0, std::memory_order_relaxed);
        hostClockActive.store(false, std::memory_order_relaxed);
        timeline = {};
        guestSamples = {};
        latestGuestInput = transmittedGuestInput = {};
        transmittedPresses = receivedPresses = {};
        guestPressed = 0;
        guestAccelerationStarted = {};
        nextGuestSample = lastGuestSampleSent = lastTimelineSentAt = lastGuestSampleReceived = nextRecovery = {};
        inputWait = {};
        inputRequests = 0;
    }
    u32 roomVersion() const {
        return frameSync ? NetSyncVersion : Version;
    }

    void failNetSync(const char* reason) {
        Platform::Log(Platform::LogLevel::Error, "%s\n", reason);
        syncFailed = true;
        hostClockActive.store(false, std::memory_order_relaxed);
        changed.notify_all();
        enet_peer_disconnect_later(peer, 0);
    }

    static void writeInput(u8* bytes, FrameInput input) {
        input.keys &= 0xfff;
        std::memcpy(bytes, &input.keys, sizeof input.keys);
        bytes[2] = input.x;
        bytes[3] = std::min<u8>(input.y, 191);
        bytes[4] = input.touching;
    }

    static FrameInput readInput(const u8* bytes) {
        FrameInput input{};
        std::memcpy(&input.keys, bytes, sizeof input.keys);
        input.keys &= 0xfff;
        input.x = bytes[2];
        input.y = std::min<u8>(bytes[3], 191);
        input.touching = (bytes[4] & 1) != 0;
        return input;
    }

    void transmitGuestInput(FrameInput input) {
        std::array<u8, GuestSampleSize> message{SyncGuestInput};
        const u32 sequence = guestSequenceSent + 1;
        write32(message.data() + 1, sequence);
        writeInput(message.data() + InputHeaderSize, input);
        // Every sample repeats the latest press counters. A release that
        // overtakes, or replaces, a lost press still carries that press.
        auto presses = transmittedPresses;
        const u16 changedToDown = transmittedGuestInput.keys & ~input.keys;
        for (size_t i = 0; i < presses.size(); ++i)
            presses[i] += (changedToDown >> i) & 1;
        std::copy(presses.begin(), presses.end(), message.begin() + InputHeaderSize + InputSampleSize);
        write32(message.data() + GuestProgressOffset, nextInputFrame);
        if (sendRaw(1, message.data(), message.size(), ENET_PACKET_FLAG_UNSEQUENCED)) {
            guestSequenceSent = sequence;
            transmittedPresses = presses;
            lastGuestSampleSent = Clock::now();
            if (!(input.keys & 1) && (transmittedGuestInput.keys & 1))
                guestAccelerationStarted = lastGuestSampleSent;
            transmittedGuestInput = input;
            guestSamples[sequence % InputBufferLimit] = {sequence, guestAccelerationStarted};
        }
    }

    void pumpSyncInputs() {
        if (!announced || !frameSync || syncFailed || !localRomHash || localRomHash != remoteRomHash)
            return;
        const auto now = Clock::now();
        if (id == 0 && peerConfirmedOffer && !kartRaceStarted && roundTripCount < menuRoundTrips.size() && now >= nextRaceProbe) {
            const u32 sequence = ++probeSequence;
            probeTimes[sequence % probeTimes.size()] = now;
            std::array<u8, 6> probe{SyncConfirmedOffer, 2};
            write32(probe.data() + 2, sequence);
            sendRaw(1, probe.data(), probe.size(), ENET_PACKET_FLAG_UNSEQUENCED);
            nextRaceProbe = now + 70ms;
        }
        if (confirmedTiming && lastLocalOrdinal) {
            const auto interval = repeatedOrdinal == lastLocalOrdinal ? 40ms : InputRepeatSpacing;
            if (now - lastOrdinalSentAt >= interval) {
                sendConfirmed(lastLocalOrdinal, InputHistoryDepth, false);
                repeatedOrdinal = lastLocalOrdinal;
            }
            return;
        }
        if (id == 1 && inputReader && now >= nextGuestSample) {
            transmitGuestInput(inputReader(inputContext));
            nextGuestSample = std::max(nextGuestSample + InputSamplePeriod, now + 12ms);
        }
        if (id == 0 && newestTimeline > lastTimelineRepeated && now - lastTimelineSentAt >= InputRepeatSpacing &&
            sendTimeline(newestTimeline, InputHistoryDepth, false))
            lastTimelineRepeated = newestTimeline;
    }

    u32 measuredRaceRtt() const {
        // A short round trip during the lobby samples the transport independently
        // of guest frame pacing. The same host clock timestamps both directions.
        const size_t count = std::min<size_t>(roundTripCount, menuRoundTrips.size());
        if (!count)
            return std::min(peer->roundTripTime, 270u);
        auto samples = menuRoundTrips;
        std::nth_element(samples.begin(), samples.begin() + count / 4, samples.begin() + count);
        return samples[count / 4];
    }

    bool exchangeConfirmed(std::unique_lock<std::mutex>& lock, u32 ordinal, FrameInput local, u32 control,
                           std::array<FrameInput, 2>& inputs, std::array<u32, 2>* kartControls, u64* guestPressNs) {
        const u32 target = ordinal + ((confirmedTiming >> 1) & 15);
        if (lastLocalOrdinal < target) {
            auto sample = inputReader ? inputReader(inputContext) : local;
            if (!(sample.keys & 1) && (lastEvent.keys & 1))
                localAccelerationPressed = Clock::now();
            lastEvent = sample;
            sample.keys = (sample.keys & 0xfff) & ~std::exchange(pendingLocalKeys, u16(0));
            if (!sample.touching && pendingLocalTouch.touching) {
                sample.x = pendingLocalTouch.x;
                sample.y = pendingLocalTouch.y;
                sample.touching = true;
            }
            pendingLocalTouch = {};
            sample.y = std::min<u8>(sample.y, 191);
            // Prime the first few ordinals once. Each later frame commits exactly one new sample.
            for (u32 next = std::max(ordinal, lastLocalOrdinal + 1); next <= target; ++next)
                localOrdinals[next % InputBufferLimit] = {next, sample, control, localAccelerationPressed};
            lastLocalOrdinal = target;
            sendConfirmed(target, InputHistoryDepth, false);
        }
        auto& remote = remoteOrdinals[ordinal % InputBufferLimit];
        if (remote.ordinal != ordinal) {
            const auto generation = syncGeneration;
            const auto interrupted = [&] { return !announced || syncFailed || syncGeneration != generation; };
            const auto ready = [&] { return interrupted() || remote.ordinal == ordinal; };
            const auto start = Clock::now();
            if (!changed.wait_until(lock, start + InputRecoveryGrace, ready)) {
                std::array<u8, 5> request{SyncRequestConfirmed};
                write32(request.data() + 1, ordinal);
                sendRaw(0, request.data(), request.size(), ENET_PACKET_FLAG_RELIABLE);
                ++inputRequests;
            }
            const bool received = changed.wait_until(lock, start + 500ms, ready);
            recordWait(inputWait, start, !received);
            if (!received || interrupted())
                return false;
        }
        const auto& own = localOrdinals[ordinal % InputBufferLimit];
        inputs[id] = own.input;
        inputs[1-id] = remote.input;
        if (id == 1) {
            const bool accelerating = !(own.input.keys & 1);
            if (guestPressNs && accelerating && !wasAccelerating && own.accelerationPressed != Clock::time_point{})
                *guestPressNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
                    own.accelerationPressed.time_since_epoch()).count();
            wasAccelerating = accelerating;
        }
        if (kartControls) {
            (*kartControls)[id] = own.kartControl;
            (*kartControls)[1-id] = remote.kartControl;
        }
        nextInputFrame = ordinal;
        guestBacklog.store(0, std::memory_order_relaxed);
        return true;
    }

    void sendConfirmed(u32 newest, size_t count, bool reliable) {
        constexpr size_t stride = InputSampleSize + sizeof(u32);
        std::array<u8, InputHeaderSize + RecoveryBatchLimit * stride> message{SyncConfirmedInputs};
        write32(message.data() + 1, newest);
        size_t size = InputHeaderSize;
        for (size_t i = 0; i < count && i < newest; ++i) {
            const u32 ordinal = newest - static_cast<u32>(i);
            const auto& sample = localOrdinals[ordinal % InputBufferLimit];
            if (sample.ordinal != ordinal)
                break;
            writeInput(message.data() + size, sample.input);
            write32(message.data() + size + InputSampleSize, sample.kartControl);
            size += stride;
        }
        if (size > InputHeaderSize)
            sendRaw(reliable ? 0 : 1, message.data(), size, reliable ? ENET_PACKET_FLAG_RELIABLE : ENET_PACKET_FLAG_UNSEQUENCED);
        lastOrdinalSentAt = Clock::now();
    }

    void receiveConfirmed(const u8* bytes, size_t size) {
        constexpr size_t stride = InputSampleSize + sizeof(u32);
        if (!marioKartRaceLinkPeer || (!confirmedTiming && !(id == 1 && lastRaceOfferOrdinal)) ||
            size <= InputHeaderSize || size > InputHeaderSize + RecoveryBatchLimit * stride ||
            (size - InputHeaderSize) % stride)
            return;
        const u32 newest = read32(bytes + 1);
        for (size_t offset = InputHeaderSize; offset < size; offset += stride) {
            const auto index = static_cast<u32>((offset - InputHeaderSize) / stride);
            if (newest <= index)
                break;
            const u32 ordinal = newest - index;
            if (ordinal <= nextInputFrame || ordinal - nextInputFrame > InputBufferLimit)
                continue;
            auto& sample = remoteOrdinals[ordinal % InputBufferLimit];
            if (sample.ordinal != ordinal)
                sample = {ordinal, readInput(bytes + offset), read32(bytes + offset + InputSampleSize)};
        }
        changed.notify_all();
    }

    bool sendTimeline(u32 newest, size_t count, bool reliable) {
        std::array<u8, InputHeaderSize + RecoveryBatchLimit * KartTimelineSampleSize> message;
        message[0] = kartRaceStarted ? SyncKartTimeline : SyncTimeline;
        write32(message.data() + 1, newest);
        size_t size = InputHeaderSize;
        for (size_t i = 0; i < count && i < newest; ++i) {
            const u32 ordinal = newest - static_cast<u32>(i);
            const auto &packet = timeline[ordinal % InputBufferLimit];
            if (packet.ordinal != ordinal)
                break;
            writeInput(message.data() + size, packet.players[0]);
            if (packet.startKartRaceLink)
                message[size + 4] |= 0x80 | packet.confirmedTiming;
            writeInput(message.data() + size + InputSampleSize, packet.players[1]);
            write32(message.data() + size + 2 * InputSampleSize, packet.guestSequence);
            if (kartRaceStarted) {
                write32(message.data() + size + TimelineSampleSize, packet.kartControls[0]);
                write32(message.data() + size + TimelineSampleSize + 4, packet.kartControls[1]);
            }
            size += kartRaceStarted ? KartTimelineSampleSize : TimelineSampleSize;
        }
        return size > InputHeaderSize && sendRaw(reliable ? 0 : 1, message.data(), size,
            reliable ? ENET_PACKET_FLAG_RELIABLE : ENET_PACKET_FLAG_UNSEQUENCED);
    }

    void receiveTimeline(const u8* bytes, size_t size) {
        const bool withKart = bytes[0] == SyncKartTimeline;
        const auto stride = withKart ? KartTimelineSampleSize : TimelineSampleSize;
        if ((withKart && !marioKartRaceLinkPeer) || size <= InputHeaderSize ||
            size > InputHeaderSize + RecoveryBatchLimit * stride || (size - InputHeaderSize) % stride)
            return;
        const u32 newest = read32(bytes + 1);
        bool received = false;
        for (size_t offset = InputHeaderSize; offset < size; offset += stride) {
            const auto index = static_cast<u32>((offset - InputHeaderSize) / stride);
            if (newest <= index)
                break;
            const u32 ordinal = newest - index;
            if (ordinal <= nextInputFrame || ordinal - nextInputFrame > InputBufferLimit)
                continue;
            auto &packet = timeline[ordinal % InputBufferLimit];
            if (packet.ordinal == ordinal)
                continue;
            packet = {ordinal, {readInput(bytes + offset), readInput(bytes + offset + InputSampleSize)},
                      read32(bytes + offset + 2 * InputSampleSize),
                      marioKartRaceLinkPeer && bool(bytes[offset + 4] & 0x80)};
            const u8 timing = bytes[offset + 4] & 0x5e;
            if (packet.startKartRaceLink && (timing & ConfirmedRaceFlag) && ((timing >> 1) & 15) <= 8)
                packet.confirmedTiming = timing;
            if (withKart)
                packet.kartControls = {read32(bytes + offset + TimelineSampleSize), read32(bytes + offset + TimelineSampleSize + 4)};
            newestTimeline = std::max(newestTimeline, ordinal);
            received = true;
        }
        if (received)
            changed.notify_all();
    }

    void syncControl(const u8* bytes, size_t size) {
        if (bytes[0] == SyncPackedBoot && packedSave && !remoteRomHash) {
            if (size <= PackedHeaderSize || size > MaxBootSave + 9)
                return failNetSync("Invalid packed NetSync save");
            const u32 length = read32(bytes + 9);
            if (!length || length > MaxBootSave)
                return failNetSync("Invalid NetSync save length");
            std::vector<u8> data(length);
            auto* coder = enet_range_coder_create();
            if (!coder)
                return failNetSync("Could not open the packed NetSync save");
            const auto decoded = enet_range_coder_decompress(coder, bytes + PackedHeaderSize,
                size - PackedHeaderSize, data.data(), length);
            enet_range_coder_destroy(coder);
            ENetBuffer raw{};
            raw.data = data.data();
            raw.dataLength = length;
            if (decoded != length || enet_crc32(&raw, 1) != read32(bytes + 13))
                return failNetSync("NetSync save integrity check failed");
            remoteBootSave = std::move(data);
            std::memcpy(&remoteRomHash, bytes + 1, sizeof remoteRomHash);
            changed.notify_all();
            return;
        }
        if (bytes[0] == SyncBoot && size >= 9 && size <= MaxBootSave + 9 && !remoteRomHash) {
            std::memcpy(&remoteRomHash, bytes + 1, sizeof remoteRomHash);
            remoteBootSave.assign(bytes + 9, bytes + size);
            changed.notify_all();
            return;
        }
        if (bytes[0] == SyncConfirmedOffer && marioKartRaceLinkPeer && !kartRaceStarted) {
            if (id == 0 && size == 2 && bytes[1] == 1) {
                peerConfirmedOffer = true;
            } else if (size == 6 && bytes[1] == 2 && id == 1) {
                std::array<u8, 6> reply{SyncConfirmedOffer, 3};
                write32(reply.data() + 2, read32(bytes + 2));
                sendRaw(1, reply.data(), reply.size(), ENET_PACKET_FLAG_UNSEQUENCED);
            } else if (size == 6 && bytes[1] == 3 && id == 0 && roundTripCount < menuRoundTrips.size()) {
                const u32 sequence = read32(bytes + 2);
                if (sequence && sequence <= probeSequence && probeSequence - sequence < probeTimes.size()) {
                    auto& sent = probeTimes[sequence % probeTimes.size()];
                    if (sent != Clock::time_point{}) {
                        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - sent).count();
                        menuRoundTrips[roundTripCount++] = std::clamp<long long>(ms, 1, 270);
                        sent = {};
                    }
                }
            }
            return;
        }
        if (!localRomHash || localRomHash != remoteRomHash || syncFailed)
            return;
        if (bytes[0] == SyncConfirmedInputs) {
            receiveConfirmed(bytes, size);
            return;
        }
        if (bytes[0] == SyncRequestConfirmed && confirmedTiming && size == InputHeaderSize && Clock::now() >= nextOrdinalRecovery) {
            const u32 ordinal = read32(bytes + 1);
            if (ordinal && ordinal <= lastLocalOrdinal && lastLocalOrdinal - ordinal < InputBufferLimit) {
                const auto count = std::min(RecoveryBatchLimit, size_t(lastLocalOrdinal - ordinal + 1));
                sendConfirmed(ordinal + static_cast<u32>(count) - 1, count, true);
                nextOrdinalRecovery = Clock::now() + 3ms;
            }
            return;
        }
        if (bytes[0] == SyncKartReady && marioKartRaceLinkPeer && id == 0 && !kartRaceStarted && size == 9) {
            const auto offered = read32(bytes + 1);
            if (offered && offered <= nextInputFrame + 1 && offered >= guestRaceReadyOrdinal) {
                guestRaceReadyOrdinal = offered;
                lastKartControl = read32(bytes + 5);
            }
        } else if (bytes[0] == SyncKartControl && id == 0 && kartRaceStarted && size == 5) {
            if (pendingKartControls.size() >= InputBufferLimit)
                return failNetSync("Mario Kart control changes exceeded the recovery window");
            pendingKartControls.push_back(read32(bytes + 1));
        } else if ((bytes[0] == SyncTimeline || bytes[0] == SyncKartTimeline) && id == 1)
            receiveTimeline(bytes, size);
        else if (bytes[0] == SyncGuestInput && id == 0 && size == GuestSampleSize) {
            const u32 sequence = read32(bytes + 1);
            if (sequence > guestSequenceReceived) {
                guestSequenceReceived = sequence;
                const auto* presses = bytes + InputHeaderSize + InputSampleSize;
                for (size_t i = 0; i < receivedPresses.size(); ++i) {
                    if (presses[i] != receivedPresses[i])
                        guestPressed |= 1u << i;
                    receivedPresses[i] = presses[i];
                }
                latestGuestInput = readInput(bytes + InputHeaderSize);
                lastGuestSampleReceived = Clock::now();
                const auto played = read32(bytes + GuestProgressOffset);
                if (played > guestPlaybackFrame && played <= newestTimeline) {
                    guestPlaybackFrame = played;
                    changed.notify_all();
                }
            }
        } else if (bytes[0] == SyncRequestInput && id == 0 && size == InputHeaderSize && Clock::now() >= nextRecovery) {
            const u32 requested = read32(bytes + 1);
            if (!requested || requested > newestTimeline)
                return;
            if (newestTimeline - requested >= InputBufferLimit) {
                failNetSync("NetSync guest lost too much of the timeline to catch up");
                return;
            }
            const auto count = std::min(RecoveryBatchLimit, size_t(newestTimeline - requested + 1));
            nextRecovery = Clock::now() + 3ms;
            sendTimeline(requested + static_cast<u32>(count) - 1, count, true);
        }
    }

    size_t proofLength() const {
        return roomProofs.empty() ? 0 : ProofSize;
    }
    bool matchesProof(const u8 *message, size_t offset) const {
        unsigned difference = 0;
        for (size_t i = 0; i < proofLength(); ++i)
            difference |= message[i] ^ static_cast<u8>(roomProofs[offset + i]);
        return difference == 0;
    }
    void rejectGuest() {
        enet_peer_disconnect_now(peer, 0);
        peer = nullptr;
    }
    void control(const u8 *d, size_t n) {
        if (!roomProofs.empty()) {
            if (role == State::Connecting && d[0] == Init &&
                (n != 11 + ProofSize || !matchesProof(d + 11, 0))) {
                clear();
                return;
            }
            if (role == State::Hosting && !announced && d[0] == Info &&
                (n != 9 + PlayerRecordSize + ProofSize || !matchesProof(d + 9 + PlayerRecordSize, ProofSize))) {
                rejectGuest();
                return;
            }
        }
        if (followLocalHost && role == State::Connecting && d[0] == Init &&
            n == 11 && read32(d + 1) == RoomMagic) {
            const auto remoteVersion = read32(d + 5);
            if (remoteVersion == Version || remoteVersion == NetSyncVersion) {
                frameSync = remoteVersion == NetSyncVersion;
                if (frameSync) {
                    host->maximumPacketSize = MaxBootSave + 9;
                    host->maximumWaitingData = MaxBootSave + 128 * 1024;
                }
            }
        }
        if (frameSync && role == State::Connecting && d[0] == Init && n == 11 + proofLength() &&
            read32(d + 1) == RoomMagic && read32(d + 5) != roomVersion()) {
            Platform::Log(Platform::LogLevel::Error, "NetSync requires compatible PitahayaDS versions on both devices\n");
            clear();
            return;
        }
        if (role == State::Connecting && d[0] == Init && n == 11 + proofLength() && read32(d + 1) == RoomMagic &&
            read32(d + 5) == roomVersion() && d[9] > 0 && d[9] < 16 && d[10] > d[9] && d[10] <= 16) {
            id = d[9];
            std::array<u8, 9 + PlayerRecordSize + ProofSize> msg{};
            msg[0] = Info;
            write32(msg.data() + 1, RoomMagic);
            write32(msg.data() + 5, roomVersion());
            write32(msg.data() + 9, id);
            writeName(msg.data() + 13, ownName);
            write32(msg.data() + 45, 3);
            if (frameSync) {
                write32(msg.data() + 9 + 44, MarioKartRaceLinkCapability);
                write32(msg.data() + 9 + 48, PackedSaveCapability);
            }
            if (!roomProofs.empty())
                std::memcpy(msg.data() + 9 + PlayerRecordSize, roomProofs.data() + ProofSize, ProofSize);
            sendRaw(0, msg.data(), 9 + PlayerRecordSize + proofLength(), ENET_PACKET_FLAG_RELIABLE);
        } else if (role == State::Hosting && !announced && d[0] == Info && n == 9 + PlayerRecordSize + proofLength() &&
                   read32(d + 1) == RoomMagic && read32(d + 5) == roomVersion() && read32(d + 9) == 1) {
            remoteName = readName(d + 13);
            std::array<u8, 2 + 16 * PlayerRecordSize> msg{};
            msg[0] = List;
            msg[1] = 2;
            u8 *local = msg.data() + 2;
            u8 *remote = local + PlayerRecordSize;
            writeName(local + 4, ownName);
            write32(local + 36, 2);
            write32(local + 40, 0x0100007f);
            packedSave = frameSync && read32(d + 9 + 48) == PackedSaveCapability;
            marioKartRaceLinkPeer = frameSync && read32(d + 9 + 44) == MarioKartRaceLinkCapability;
            if (marioKartRaceLinkPeer)
                write32(local + 44, MarioKartRaceLinkCapability);
            if (packedSave)
                write32(local + 48, PackedSaveCapability);
            write32(remote, 1);
            writeName(remote + 4, remoteName);
            write32(remote + 36, 1);
            write32(remote + 40, peer->address.host);
            sendRaw(0, msg.data(), msg.size(), ENET_PACKET_FLAG_RELIABLE);
            ready();
        } else if (role == State::Connecting && id > 0 && d[0] == List &&
                   n == 2 + 16 * PlayerRecordSize && d[1] == 2 && read32(d + 2 + 36) == 2 &&
                   read32(d + 2 + id * PlayerRecordSize) == static_cast<u32>(id)) {
            remoteName = readName(d + 6);
            packedSave = frameSync && read32(d + 2 + 48) == PackedSaveCapability;
            marioKartRaceLinkPeer = frameSync && read32(d + 2 + 44) == MarioKartRaceLinkCapability;
            role = State::Joined;
            ready();
        } else if (frameSync && announced && (d[0] == SyncBoot || d[0] == SyncPackedBoot || d[0] == SyncTimeline ||
                                              d[0] == SyncRequestInput || d[0] == SyncKartReady ||
                                              d[0] == SyncKartControl || d[0] == SyncKartTimeline ||
                                              d[0] == SyncConfirmedOffer || d[0] == SyncConfirmedInputs || d[0] == SyncRequestConfirmed)) {
            syncControl(d, n);
        } else if (announced && n == 1 && (d[0] == Connect || d[0] == Disconnect)) {
            remoteRadio = d[0] == Connect;
            if (!remoteRadio && guestOfPeer) {
                lostGameHost.store(true, std::memory_order_relaxed);
                guestOfPeer = false;
            }
            changed.notify_all();
        }
    }
    void ready() {
        announced = true;
        if (id == 1 && marioKartRaceLinkPeer) {
            const std::array<u8, 2> offer{SyncConfirmedOffer, 1};
            sendRaw(0, offer.data(), offer.size(), ENET_PACKET_FLAG_RELIABLE);
        }
        if (internetSocket)
            enet_peer_ping_interval(peer, 250);
        nextReport = Clock::now() + 5s;
        punchUntil = {};
        live.store(true, std::memory_order_release);
        if (radio)
            sendControl(Connect);
        changed.notify_all();
    }
    void incoming(const u8 *data, size_t n) {
        if (n < sizeof(MPPacketHeader))
            return;
        MPPacketHeader hdr;
        std::memcpy(&hdr, data, sizeof hdr);
        const unsigned kind = hdr.Type & 0xffff, aid = hdr.Type >> 16;
        if (hdr.Magic != Magic || hdr.SenderID != (id == 0 ? 1u : 0u) || hdr.Length != n - sizeof hdr ||
            hdr.Length > MaxFrame || kind > 3 || (kind != 2 && aid))
            return;
        if (kind == 2) {
            if (hdr.Length > 1024 || aid > 15 || (hdr.Length && !aid))
                return;
        } else if (hdr.Length < 36)
            return;
        const u8 *body = data + sizeof hdr;
        if (hdr.Length && (hdr.Length < 36 || (body[10] | (body[11] << 8)) != hdr.Length - 12))
            return;
        auto &queue = kind == 2 ? replies : frames;
        prune(queue);
        if (queue.size() >= 128)
            queue.pop_front();
        queue.push_back(Frame{hdr.Type, hdr.Timestamp, Clock::now(), {body, body + hdr.Length}});
        changed.notify_all();
    }
    std::mutex mutex;
    std::condition_variable changed;
    bool shutdown = false, initialized = false, radio = false, remoteRadio = false, announced = false,
         internetSocket = false, guestOfPeer = false;
    std::atomic<bool> live{false};
    std::atomic<bool> lostGameHost{false};
    u64 serial = 0;
    State role = State::Idle;
    int id = -1;
    ENetHost *host = nullptr;
    ENetPeer *peer = nullptr;
    ENetAddress punchDest{}, discoveredAddress{};
    bool usedDiscoveredAddress = false, followLocalHost = false;
    Clock::time_point punchUntil{}, nextPunch{}, nextReport{};
    WaitStats hostWait{}, replyWait{}, inputWait{};
    std::string ownName, remoteName, roomProofs;
    bool frameSync = false, syncFailed = false;
    bool packedSave = false;
    bool marioKartRaceLinkPeer = false;
    bool kartRaceStarted = false;
    std::array<u32, 8> menuRoundTrips{};
    std::array<Clock::time_point, 8> probeTimes{};
    u32 roundTripCount = 0, probeSequence = 0;
    Clock::time_point nextRaceProbe{};
    bool peerConfirmedOffer = false;
    u8 confirmedTiming = 0;
    std::array<ConfirmedInput, InputBufferLimit> localOrdinals{}, remoteOrdinals{};
    FrameInput lastEvent{}, pendingLocalTouch{};
    u16 pendingLocalKeys = 0;
    u32 lastLocalOrdinal = 0, repeatedOrdinal = 0;
    Clock::time_point lastOrdinalSentAt{}, nextOrdinalRecovery{}, localAccelerationPressed{};
    u32 lastKartControl = 0;
    std::deque<u32> pendingKartControls;
    u32 hostRaceReadyOrdinal = 0, guestRaceReadyOrdinal = 0, lastRaceOfferOrdinal = 0;
    static constexpr size_t MaxBootSave = 1024 * 1024;
    std::vector<u8> remoteBootSave;
    u64 localRomHash = 0, remoteRomHash = 0, syncGeneration = 0;
    u32 nextInputFrame = 0, newestTimeline = 0, lastTimelineRepeated = 0;
    u32 guestPlaybackFrame = 0;
    u32 guestSequenceReceived = 0, guestSequenceSent = 0, lastGuestFallbackFrame = UINT32_MAX;
    u32 presentationDelay = 0;
    unsigned inputRequests = 0;
    Clock::time_point nextGuestSample{}, lastGuestSampleSent{}, lastTimelineSentAt{}, lastGuestSampleReceived{}, nextRecovery{};
    FrameInput latestGuestInput{}, transmittedGuestInput{};
    std::array<u8, GuestKeyCount> transmittedPresses{}, receivedPresses{};
    u16 guestPressed = 0;
    Clock::time_point guestAccelerationStarted{};
    std::array<TimelineInput, InputBufferLimit> timeline{};
    std::array<GuestInput, InputBufferLimit> guestSamples{};
    bool wasAccelerating = false, guestPlaybackStarted = false;
    std::atomic<u32> guestBacklog{0};
    std::atomic_bool hostClockActive{false};
    FrameInputReader inputReader = nullptr;
    void* inputContext = nullptr;
    Clock::time_point handshakeDeadline{};
    std::deque<Frame> frames, replies;
    std::thread worker;
};
Room &room() {
    static Room singleton;
    return singleton;
}
} // namespace
bool FrameSyncEnabled() {
    return room().syncEnabled();
}

bool GuestUsesHostClock() {
    return room().guestUsesHostClock();
}

bool HasMarioKartRaceLinkPeer() {
    return room().hasMarioKartRaceLinkPeer();
}
void OfferMarioKartRaceLink(u32 frame, u32 control) {
    room().offerKartRaceLink(frame, control);
}

u32 GuestPlaybackBacklog() {
    return room().guestPlaybackBacklog();
}

bool ConsumeGuestPlaybackStart() {
    return room().consumeGuestPlaybackStart();
}

void SetFrameInputReader(FrameInputReader reader, void* context) {
    room().setInputReader(reader, context);
}

void SendLocalInputChanged(FrameInput input) {
    room().sendLocalInputChanged(input);
}
void SendGuestInputChanged(FrameInput input) {
    SendLocalInputChanged(input);
}

bool ExchangeBootSave(u64 romHash, const u8* save, u32 length, std::vector<u8>& remote) {
    return room().exchangeBootSave(romHash, save, length, remote);
}
bool ExchangeFrameInput(u32 frame, u64 romHash, FrameInput local, std::array<FrameInput, 2> &inputs,
                        u64* guestPressNs, bool* startKartRaceLink, u32 localKartControl, std::array<u32, 2>* kartControls) {
    return room().exchangeInput(frame, romHash, local, inputs, guestPressNs, startKartRaceLink, localKartControl, kartControls);
}

MPInterface &Interface() {
    return room();
}
bool Host(const std::string &b, int p, const std::string &n, const std::string &proofs) {
    return room().startHost(b, p, n, false, proofs);
}
bool JoinLocal(const std::string &a, int p, const std::string &n) {
    return room().startClient(a, p, n, false, {}, true);
}
bool Join(const std::string &a, int p, const std::string &n, const std::string &proofs) {
    return room().startClient(a, p, n, false, proofs);
}
std::string PrepareInternet(const std::string &b, int p, const std::string &s, int t) {
    return room().prepare(b, p, s, t);
}
bool HostPrepared(const std::string &n, const std::string &proofs) {
    return room().startHost({}, 0, n, true, proofs);
}
bool JoinPrepared(const std::string &a, int p, const std::string &n, const std::string &proofs) {
    return room().startClient(a, p, n, true, proofs);
}
bool Punch(const std::string &a, int p) {
    return room().punch(a, p);
}
void Stop() {
    room().stopRoom();
}
std::vector<std::string> Peers() {
    return room().names();
}
bool IsConnected() {
    return room().active();
}
int LocalPlayerId() {
    return room().playerId();
}
} // namespace melonDS::MultiplayerRoom
