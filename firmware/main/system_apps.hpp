#pragma once

#include <array>
#include <algorithm>
#include <optional>
#include <string>
#include <string_view>

namespace watch::system_apps {
inline constexpr std::string_view settings = "watch.app.settings";
inline constexpr std::string_view clock = "watch.app.clock";
inline constexpr std::string_view espagent = "watch.app.espagent";
inline constexpr std::string_view legacy_espmirror = "watch.app.espmirror";
inline constexpr std::array native{settings, clock};
inline constexpr std::array<std::string_view, 3> bundled{"watch.app.files", "watch.app.config", "watch.app.photos"};
inline constexpr std::array<std::string_view, 8> launcher_order{
    settings, "watch.app.config", "watch.app.files", clock,
    "watch.app.weather", "watch.app.photos", espagent, "watch.app.xiaozhi",
};

constexpr bool is_espagent(std::string_view id)
{
    return id == espagent || id == legacy_espmirror;
}

constexpr auto launcher_priority(std::string_view id)
{
    return std::ranges::find(launcher_order, id) - launcher_order.begin();
}

// A firmware resource name, outside the mounted storage volumes.
inline constexpr std::string_view root = "/system-apps/";
inline bool reserved(std::string_view id)
{
    return std::ranges::find(native, id) != native.end() || std::ranges::find(bundled, id) != bundled.end();
}
inline std::string directory(std::string_view id) { return std::string(root) + std::string(id); }
std::optional<std::string_view> resource(std::string_view path);
}
