#pragma once

#include <arpa/inet.h>
#include <array>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string_view>

namespace watch::xiaozhi {
template<class T> inline void write_field(void *dst, T value) { std::memcpy(dst, &value, sizeof(value)); }
template<class T> inline T read_field(const void *src) { T n; std::memcpy(&n, src, sizeof(n)); return n; }

inline size_t ws_header_size(int version)
{
    return version == 2 ? 16 : version == 3 ? 4 : 0;
}
// The caller zero-initializes the packet, including the audio type and reserved fields.
inline void write_ws_header(char *p, int version, uint16_t size, uint32_t timestamp)
{
    if (version == 2) {
        write_field<uint16_t>(p, htons(2));
        write_field<uint32_t>(p + 8, htonl(timestamp));
        write_field<uint32_t>(p + 12, htonl(size));
    } else if (version == 3) write_field<uint16_t>(p + 2, htons(size));
}

inline bool valid_ws_audio(std::string_view data, int version)
{
    const auto size = ws_header_size(version);
    if (data.size() <= size) return false;
    const auto *p = data.data();
    if (version == 1) return true;
    if (version == 2) return ntohs(read_field<uint16_t>(p)) == 2 && read_field<uint16_t>(p + 2) == 0 &&
                             ntohl(read_field<uint32_t>(p + 12)) == data.size() - size;
    return version == 3 && p[0] == 0 && ntohs(read_field<uint16_t>(p + 2)) == data.size() - size;
}

inline void write_udp_header(char *p, const std::array<uint8_t,16> &nonce, uint16_t size,
                             uint32_t timestamp, uint32_t sequence)
{
    std::memcpy(p, nonce.data(), nonce.size());
    write_field<uint16_t>(p + 2, htons(size));
    write_field<uint32_t>(p + 8, htonl(timestamp));
    write_field<uint32_t>(p + 12, htonl(sequence));
}

inline std::optional<uint32_t> udp_audio_sequence(std::string_view data, uint32_t last)
{
    if (data.size() <= 16 || data[0] != 1 || ntohs(read_field<uint16_t>(data.data() + 2)) != data.size() - 16)
        return {};
    const auto seq = ntohl(read_field<uint32_t>(data.data() + 12));
    if (seq <= last) return {};
    return seq;
}
}
