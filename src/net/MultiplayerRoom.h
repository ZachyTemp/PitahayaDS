/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "MPInterface.h"
#include <array>
#include <string>
#include <vector>

namespace melonDS::MultiplayerRoom {
// Android adaptation of the upstream NetSync frame-input exchange.
struct FrameInput {
    u16 keys = 0x0fff;
    u8 x = 0;
    u8 y = 0;
    bool touching = false;
};
using FrameInputReader = FrameInput (*)(void* context);
bool FrameSyncEnabled();
bool GuestUsesHostClock();
bool HasMarioKartRaceLinkPeer();
void OfferMarioKartRaceLink(u32 frame, u32 control = 0);
bool ConsumeGuestPlaybackStart();
u32 GuestPlaybackBacklog();
void SetFrameInputReader(FrameInputReader reader, void* context);
void SendLocalInputChanged(FrameInput input);
void SendGuestInputChanged(FrameInput input);
bool ExchangeBootSave(u64 romHash, const u8* save, u32 length, std::vector<u8>& remote);
bool ExchangeFrameInput(u32 frame, u64 romHash, FrameInput local, std::array<FrameInput, 2> &inputs,
                        u64* guestPressNs = nullptr, bool* startKartRaceLink = nullptr,
                        u32 localKartControl = 0, std::array<u32, 2>* kartControls = nullptr);
MPInterface &Interface();
bool Host(const std::string &bindAddress, int port, const std::string &playerName, const std::string &proofs = {});
bool JoinLocal(const std::string &address, int port, const std::string &playerName);
bool Join(const std::string &address, int port, const std::string &playerName, const std::string &proofs = {});
std::string PrepareInternet(const std::string &bindAddress, int port, const std::string &stun,
                            int stunPort);
bool HostPrepared(const std::string &playerName, const std::string &proofs = {});
bool JoinPrepared(const std::string &address, int port, const std::string &playerName, const std::string &proofs = {});
bool Punch(const std::string &address, int port);
void Stop();
std::vector<std::string> Peers();
bool IsConnected();
int LocalPlayerId();
} // namespace melonDS::MultiplayerRoom
