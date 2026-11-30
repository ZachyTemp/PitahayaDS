/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "RoomStun.h"
#include <cstdio>
#include <cstring>
#include <random>
namespace melonDS::MultiplayerRoom::Stun {
std::optional<Request> NewRequest() {
    // RFC 8489 Binding request with a fresh 96-bit transaction ID.
    Request request{0, 1, 0, 0, 0x21, 0x12, 0xa4, 0x42};
#ifdef _WIN32
    std::random_device random;
    for (size_t i = 8; i < request.size(); ++i)
        request[i] = static_cast<std::uint8_t>(random());
#else
    auto *random = std::fopen("/dev/urandom", "rb");
    if (!random)
        return {};
    auto count = std::fread(request.data() + 8, 1, 12, random);
    std::fclose(random);
    if (count != 12)
        return {};
#endif
    return request;
}
std::string MappedEndpoint(const std::uint8_t *bytes, size_t length, const Request &request) {
    auto u16 = [](const std::uint8_t *b) -> unsigned { return (b[0] << 8) | b[1]; };
    if (length < 20 || u16(bytes) != 0x0101 || u16(bytes + 2) != length - 20 ||
        std::memcmp(bytes + 4, request.data() + 4, 16))
        return {};
    for (size_t pos = 20; pos + 4 <= length;) {
        unsigned type = u16(bytes + pos), size = u16(bytes + pos + 2);
        pos += 4;
        size_t padded = (size + 3u) & ~3u;
        if (padded > length - pos)
            return {};
        if ((type == 0x20 || type == 1) && size == 8 && bytes[pos + 1] == 1) {
            unsigned port = u16(bytes + pos + 2) ^ (type == 0x20 ? 0x2112u : 0u);
            if (!port)
                return {};
            unsigned addr[4];
            for (int i = 0; i < 4; ++i)
                addr[i] = bytes[pos + 4 + i] ^ (type == 0x20 ? request[4 + i] : 0u);
            char endpoint[32];
            std::snprintf(endpoint, sizeof(endpoint), "%u.%u.%u.%u:%u", addr[0], addr[1], addr[2],
                          addr[3], port);
            return endpoint;
        }
        pos += padded;
    }
    return {};
}
} // namespace melonDS::MultiplayerRoom::Stun
