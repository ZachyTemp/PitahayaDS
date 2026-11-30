/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "MarioKartRaceLink.h"
#include "NDS.h"
#include "NDSCart.h"
#include <cstring>

namespace melonDS::MarioKartRaceLink {
namespace {
// Mario Kart DS USA. Validate both the title's live data and the SDK machine
// code as modifications and other revisions can keep the same cartridge ID.
constexpr u32 ConnectionPointer = 0x0217a9e0;
constexpr u32 KartCount = 0x0217acf4;
constexpr u32 RaceSetupPointer = 0x021759a0;
constexpr u32 RaceProgressPointer = 0x021755fc;
constexpr u32 KartsPointer = 0x0217acf8;
constexpr u32 WmStepDataSharing = 0x02144c6c;
constexpr u32 WmDispatchCallback = 0x02142658;
constexpr u32 WmReleaseCallback = 0x02142914;
constexpr u32 WmStepPrologue[] = {
    0xe92d4ff0, 0xe24dd00c, 0xe1a0a000, 0xe1a09001, 0xe1a08002, 0xebfff788
};
constexpr u32 BothSeats = 3;
constexpr size_t SeatCount = 2;
struct Sharing {
    u32 work, info, received, outgoing;
};

bool MainRam(u32 address, u32 bytes) {
    return (address & 3) == 0 && address >= 0x02000000 && address <= 0x02400000 - bytes;
}

bool ReadSharing(NDS& ds, Sharing& s) {
    s.work = ds.ARM9Read32(ConnectionPointer);
    if (!MainRam(s.work, 0x1610)) return false;
    s.info = ds.ARM9Read32(s.work + 0x15bc);
    s.received = ds.ARM9Read32(s.work + 0x15c0);
    s.outgoing = ds.ARM9Read32(s.work + 0x15c4);
    return MainRam(s.info, 0x820) && MainRam(s.received, 0x200) && MainRam(s.outgoing, 8);
}
}

bool Ready(NDS& ds, unsigned seat) {
    const auto cart = ds.GetNDSCart();
    if (seat >= SeatCount || !cart || std::memcmp(cart->GetHeader().GameCode, "AMCE", 4)) return false;
    Sharing s;
    const u32 setup = ds.ARM9Read32(RaceSetupPointer);
    if (!MainRam(setup, 0x68) || ds.ARM9Read32(setup + 8) != 3) return false; // VS race
    const u32 race = ds.ARM9Read32(RaceProgressPointer);
    // Wireless declares the race synchronized during the flyover. Let the
    // game complete the actual start handshake before switching its radio.
    if (!MainRam(race, 0x12c) || ds.ARM9Read32(race + 4) != 1 ||
        ds.ARM9Read32(race) < 2 || ds.ARM9Read16(race + 0xe) != 0) return false;
    if (!ReadSharing(ds, s) || ds.ARM9Read32(s.work) != seat + 1 ||
        ds.ARM9Read32(s.work + 4) != 9 || ds.ARM9Read8(s.work + 0x15f6) != BothSeats ||
        ds.ARM9Read16(KartCount) != SeatCount || ds.ARM9Read16(s.info + 0x810) != 8 ||
        ds.ARM9Read16(s.info + 0x81c) != 1 || (ds.ARM9Read16(s.info + 0x80e) & BothSeats) != BothSeats ||
        (ds.ARM9Read16(s.received) & BothSeats) != BothSeats ||
        (ds.ARM9Read16(s.received + 2) & BothSeats) != BothSeats) return false;
    for (unsigned i = 0; i < sizeof WmStepPrologue / sizeof *WmStepPrologue; ++i)
        if (ds.ARM9Read32(WmStepDataSharing + i * 4) != WmStepPrologue[i]) return false;
    return ds.ARM9Read32(WmDispatchCallback) == 0xe1d900b0 &&
           ds.ARM9Read32(WmDispatchCallback + 4) == 0xe350002a &&
           ds.ARM9Read32(WmReleaseCallback) == 0xe59f0050;
}

bool Aligned(NDS& parent, NDS& child) {
    const auto pose = [](NDS& ds, std::array<u32, 10>& result) {
        const u32 setup = ds.ARM9Read32(RaceSetupPointer);
        const u32 race = ds.ARM9Read32(RaceProgressPointer);
        const u32 karts = ds.ARM9Read32(KartsPointer);
        if (!MainRam(setup, 0x68) || !MainRam(race, 0x14) || !MainRam(karts, 2 * 0x5a8)) return false;
        result[0] = ds.ARM9Read32(setup + 0x5c); // Both consoles received the same race seed.
        result[1] = ds.ARM9Read32(race); // Elapsed game frames, including a stationary grid.
        for (unsigned i = 0; i < SeatCount; ++i) {
            const u32 kart = karts + i * 0x5a8;
            const u32 position = ds.ARM9Read32(kart + 0x508);
            if (!MainRam(position, 12)) return false;
            for (unsigned axis = 0; axis < 3; ++axis)
                result[2 + i * 4 + axis] = ds.ARM9Read32(position + axis * 4);
            result[5 + i * 4] = ds.ARM9Read32(kart + 0x2a8);
        }
        return true;
    };
    std::array<u32, 10> parentPose, childPose;
    return pose(parent, parentPose) && pose(child, childPose) && parentPose == childPose;
}

bool Begin(NDS& ds, unsigned seat) {
    if (!Ready(ds, seat)) return false;
    // The dataset is now supplied by Apply. Return WM_ERRCODE_SUCCESS and
    // acknowledge any hardware callback already in flight without dispatching
    // a disconnected-station callback for the second, parked DS.
    ds.ARM9Write32(WmStepDataSharing, 0xe3a00000);      // mov r0,#0
    ds.ARM9Write32(WmStepDataSharing + 4, 0xe12fff1e);  // bx lr
    ds.ARM9Write32(WmDispatchCallback, 0xea000000 | ((WmReleaseCallback - WmDispatchCallback - 8) / 4));
    ds.CancelEvent(Event_Wifi);
    return true;
}

bool AdvanceFirstFrame(NDS& ds, unsigned seat, u32& lines) {
    const u32 race = ds.ARM9Read32(RaceProgressPointer);
    if (!MainRam(race, 0x14) || !ds.IsRunning()) return false;
    const u32 before = ds.ARM9Read32(race);
    if (seat == 0) {
        lines = ds.RunFrame();
    } else if (seat == 1) {
        // The runner leaves the second DS partway through a hardware frame.
        // Depending on its phase, the race update inside that frame can have
        // run already, even though the two games entered with the same clock.
        while (ds.IsRunning() && !ds.RunSlice(UINT64_MAX)) {}
        if (!ds.IsRunning()) return false;
        lines = ds.EndFrame();
        if (ds.ARM9Read32(race) == before) lines = ds.RunFrame();
    } else return false;
    const u32 after = ds.ARM9Read32(race);
    if (after != before + 1)
        Platform::Log(Platform::LogLevel::Error, "Mario Kart transition seat %u advanced from game tick %u to %u\n", seat, before, after);
    return ds.IsRunning() && lines && after == before + 1;
}

bool InitialControls(NDS& ds, std::array<u32, 2>& words) {
    Sharing s;
    if (!ReadSharing(ds, s)) return false;
    for (unsigned i = 0; i < SeatCount; ++i) words[i] = ds.ARM9Read32(s.received + 8 + i * 8);
    return true;
}

bool OutgoingControl(NDS& ds, u32& word) {
    Sharing s;
    if (!ReadSharing(ds, s)) return false;
    word = ds.ARM9Read32(s.outgoing + 4);
    return true;
}

bool Apply(NDS& ds, const std::array<MultiplayerRoom::FrameInput, 2>& inputs,
           const std::array<u32, 2>& controlWords) {
    Sharing s;
    if (!ReadSharing(ds, s)) return false;
    const u32 state = ds.ARM9Read32(s.work + 4);
    // 7 = loading/synchronizing, 8 = menus, 9 = racing. The game keeps the
    // same data-sharing record format throughout all three states.
    if (state < 7 || state > 9 || ds.ARM9Read8(s.work + 0x15f6) != BothSeats) return false;
    const u16 write = ds.ARM9Read16(s.info + 0x808);
    if (write >= 4 || ds.ARM9Read16(s.info + 0x810) != 8) return false;
    ds.CancelEvent(Event_Wifi);
    ds.ARM9Write32(s.received, BothSeats | (BothSeats << 16));
    for (unsigned i = 0; i < SeatCount; ++i) {
        const auto& input = inputs[i];
        const u16 keys = ~input.keys & 0x0fff;
        const u16 touch = input.touching ? (static_cast<u16>(input.x) << 8) | input.y : 0xffff;
        ds.ARM9Write32(s.received + 4 + i * 8, keys | (static_cast<u32>(touch) << 16));
        ds.ARM9Write32(s.received + 8 + i * 8, controlWords[i]);
    }
    ds.ARM9Write16(s.info + write * 0x200 + 2, BothSeats);
    return true;
}
}
