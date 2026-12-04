#pragma once

#include <cstdint>
#include <expected>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace watch::storage {

struct Capacity {
    uint64_t total_bytes;
    uint64_t used_bytes;
    uint64_t free_bytes;
};

std::filesystem::path app_data_path(const std::filesystem::path &volume_root, std::string_view id);
std::expected<void, std::string> migrate_legacy_data(
    const std::filesystem::path &volume_root, std::string_view id);

std::expected<Capacity, std::string> capacity(const std::string &mount_point);
std::expected<unsigned, std::string> clear_uninstalled(
    const std::filesystem::path &volume_root, const std::vector<std::string> &installed_ids);

} // namespace watch::storage
