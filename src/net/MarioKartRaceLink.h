/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "net/MultiplayerRoom.h"

namespace melonDS {
class NDS;
namespace MarioKartRaceLink {
// Negotiate a common frame only after both DS instances satisfy this test.
// 0 and 1 are the emulated parent and child, independent of the visible seat.
bool Ready(NDS& ds, unsigned seat);
// Compare the game clocks, both players' physical positions and speeds before offering the handoff.
bool Aligned(NDS& parent, NDS& child);
// Runs once on the visible DS at that agreed frame, after joining the core runner.
bool Begin(NDS& ds, unsigned seat);
// After Apply on the first committed ordinal, advance exactly one game tick,
// including any partially executed hardware frame left open by the replica.
bool AdvanceFirstFrame(NDS& ds, unsigned seat, u32& lines);
// The two genuine control words at the handoff seed the ordered network queue.
bool InitialControls(NDS& ds, std::array<u32, 2>& words);
// Sample after the game has completed its frame; only changes need transmission.
bool OutgoingControl(NDS& ds, u32& word);
// Returns false when the virtual session can no longer continue. A parked DS
// is at the start of the race, so it cannot be resumed to repair a lost room.
bool Apply(NDS& ds, const std::array<MultiplayerRoom::FrameInput, 2>& inputs,
           const std::array<u32, 2>& controlWords);
}
}
