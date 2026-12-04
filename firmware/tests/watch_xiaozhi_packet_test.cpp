#include "../main/services/xiaozhi/audio_packet.hpp"
#include <cassert>
#include <string>

using namespace watch::xiaozhi;
using namespace std::string_literals;

int main()
{
    const auto payload = "\x14\x52"s;
    for (int version = 1; version <= 3; ++version) {
        std::string data(ws_header_size(version), '\0');
        data += payload;
        write_ws_header(data.data(), version, payload.size(), 0x01020304u);
        if (version == 2) assert(data == "\0\2\0\0\0\0\0\0\1\2\3\4\0\0\0\2"s + payload);
        if (version == 3) assert(data == "\0\0\0\2"s + payload);
        assert(valid_ws_audio(data, version));
        assert(!valid_ws_audio("", version));
        if (version == 1) continue;
        data[version == 2 ? 3 : 0] = 1;
        assert(!valid_ws_audio(data, version));
        data[version == 2 ? 3 : 0] = 0;
        data.pop_back();
        assert(!valid_ws_audio(data, version));
    }
    std::array<uint8_t,16> nonce{1,0,0,0,10,11,12,13};
    std::string data(16, '\0');
    data += payload;
    write_udp_header(data.data(), nonce, payload.size(), 60, 257);
    assert(data == "\1\0\0\2\x0a\x0b\x0c\x0d\0\0\0\x3c\0\0\1\1"s + payload);
    assert(udp_audio_sequence(data, 256) == 257);
    assert(!udp_audio_sequence(data, 257));
    assert(!udp_audio_sequence(data, 258));
    data.pop_back();
    assert(!udp_audio_sequence(data, 0));
    assert(!udp_audio_sequence("", 0));
}
