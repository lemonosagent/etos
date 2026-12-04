#pragma once

#include "system_apps.hpp"
#include <atomic>
#include <expected>
#include <optional>
#include <mutex>

namespace esp_brookesia::system::core { class System; }
#include <vector>

namespace watch::app_slots {
inline constexpr unsigned per_page = 4;
inline constexpr unsigned pages = 4;
inline constexpr unsigned total = pages * per_page;
inline constexpr unsigned native_tiles = system_apps::native.size();
inline constexpr unsigned built_in = native_tiles + system_apps::bundled.size();
static_assert(built_in < total);
inline constexpr unsigned extensions = total - built_in;

constexpr unsigned removals_for_new(unsigned installed_extensions)
{
    return installed_extensions < extensions ? 0 : installed_extensions - extensions + 1;
}

// Package installs may start only after the boot scan has restored the installed set.
inline std::atomic_bool indexed{false};
inline std::atomic_bool launch_ready{false};
inline std::atomic_bool defer_storage_init{false};
inline std::atomic_bool roster_dirty{false};
inline std::mutex transaction_mutex;
void sync_roster(const esp_brookesia::system::core::System &system);
using Ids = std::vector<std::string>;
std::expected<std::optional<Ids>, std::string> read_roster();
bool save_roster(const Ids &ids);
std::optional<Ids> load_boot_cache(std::string_view mount_point, std::string_view root_path, const Ids &expected_roster);
std::optional<std::string> cached_boot_file(std::string_view path);
void clear_boot_cache();
void invalidate_boot_cache(std::string_view mount_point);
bool save_boot_cache(std::string_view mount_point, const Ids &ids);
std::string full_message(unsigned installed_extensions);
}
