#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace watch {

// Keep whole UTF-8 characters and make invalid input safe for JSON and LVGL.
inline std::string utf8_text(std::string_view input, size_t limit)
{
    std::string out;
    out.reserve(input.size() < limit ? input.size() : limit);
    for (size_t offset = 0; offset < input.size() && out.size() < limit;) {
        const auto first = static_cast<uint8_t>(input[offset]);
        const size_t width = first < 0x80 ? 1 : first >= 0xc2 && first <= 0xdf ? 2 :
                             first >= 0xe0 && first <= 0xef ? 3 : first >= 0xf0 && first <= 0xf4 ? 4 : 0;
        if (!width) {
            out.push_back('?');
            ++offset;
            continue;
        }
        if (input.size() - offset < width || limit - out.size() < width) break;
        uint32_t codepoint = first & (0x7fu >> (width == 1 ? 0 : width));
        bool valid = true;
        for (size_t i = 1; i < width; ++i) {
            const auto next = static_cast<uint8_t>(input[offset + i]);
            valid &= (next & 0xc0) == 0x80;
            codepoint = (codepoint << 6) | (next & 0x3f);
        }
        constexpr uint32_t minimum[]{0, 0, 0x80, 0x800, 0x10000};
        valid &= codepoint >= minimum[width] && codepoint <= 0x10ffff &&
                 !(codepoint >= 0xd800 && codepoint <= 0xdfff) && codepoint != 0;
        if (!valid) {
            out.push_back('?');
            ++offset;
            continue;
        }
        out.append(input.substr(offset, width));
        offset += width;
    }
    return out;
}

} // namespace watch
