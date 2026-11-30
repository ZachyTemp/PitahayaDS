/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <array>
#include <cstdint>
#include <cstddef>
#include <optional>
#include <string>
namespace melonDS::MultiplayerRoom::Stun {
using Request = std::array<std::uint8_t, 20>;
std::optional<Request> NewRequest();
std::string MappedEndpoint(const std::uint8_t *bytes, std::size_t length, const Request &request);
} // namespace melonDS::MultiplayerRoom::Stun
