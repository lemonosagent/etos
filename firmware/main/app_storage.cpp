#include "app_storage.hpp"
#include "app_slots.hpp"
#include "system_apps.hpp"

#include <algorithm>
#include <mutex>

#include "brookesia/service_helper/system/storage.hpp"
#include "esp_log.h"

namespace watch::storage {
namespace {
using Storage = esp_brookesia::service::helper::Storage;
constexpr uint32_t TIMEOUT_MS = 5000;
constexpr char TAG[] = "AppStorage";

std::mutex storage_mutex;

std::filesystem::path app_data_root(const std::filesystem::path &volume_root)
{
    return volume_root / "system" / "app-data";
}

bool safe_name(std::string_view name)
{
    return !name.empty() && name != "." && name != ".." &&
           name.find_first_of("/\\") == std::string_view::npos;
}

} // namespace

std::filesystem::path app_data_path(const std::filesystem::path &volume_root, std::string_view id)
{
    return app_data_root(volume_root) / std::string(id);
}

std::expected<void, std::string> migrate_legacy_data(const std::filesystem::path &volume_root, std::string_view id)
{
    if (!volume_root.is_absolute() || !safe_name(id)) {
        return std::unexpected("Invalid application storage path");
    }
    std::lock_guard lock(storage_mutex);
    const auto old_root = volume_root / "apps" / std::string(id);
    const auto new_root = app_data_path(volume_root, id);
    for (const char *name : {"data", "files", "cache"}) {
        const auto old_dir = (old_root / name).generic_string();
        auto old_info = Storage::fs_stat(old_dir, TIMEOUT_MS);
        if (!old_info) {
            return std::unexpected(old_info.error());
        }
        if (!old_info->exists || old_info->type != Storage::FileType::Directory) {
            continue;
        }
        if (auto created = Storage::fs_mkdir(new_root.generic_string(), TIMEOUT_MS); !created) {
            return created;
        }
        const auto new_dir = (new_root / name).generic_string();
        auto new_info = Storage::fs_stat(new_dir, TIMEOUT_MS);
        if (!new_info) {
            return std::unexpected(new_info.error());
        }
        if (!new_info->exists) {
            auto moved = Storage::fs_rename(old_dir, new_dir, TIMEOUT_MS);
            if (!moved) {
                return moved;
            }
            continue;
        }
        // Retained files take precedence over defaults bundled in a newly installed package.
        auto merged = Storage::fs_copy_tree(old_dir, new_dir, false, TIMEOUT_MS);
        if (!merged) {
            return merged;
        }
        auto removed = Storage::fs_remove(old_dir, TIMEOUT_MS);
        if (!removed) {
            return removed;
        }
    }
    if (id == system_apps::espagent) {
        const auto data = (new_root / "data").generic_string();
        const auto current = Storage::fs_stat(data, TIMEOUT_MS);
        if (!current) return std::unexpected(current.error());
        if (current->exists) return {};

        const auto previous = (app_data_path(volume_root, system_apps::legacy_espmirror) / "data").generic_string();
        const auto source = Storage::fs_stat(previous, TIMEOUT_MS);
        if (!source) return std::unexpected(source.error());
        if (!source->exists || source->type != Storage::FileType::Directory) return {};

        const auto staged = (new_root / ".espmirror-data").generic_string();
        const auto partial = Storage::fs_stat(staged, TIMEOUT_MS);
        if (!partial) return std::unexpected(partial.error());
        if (partial->exists) {
            if (auto removed = Storage::fs_remove(staged, TIMEOUT_MS); !removed) return removed;
        }
        if (auto copied = Storage::fs_copy_tree(previous, staged, false, TIMEOUT_MS); !copied) return copied;
        return Storage::fs_rename(staged, data, TIMEOUT_MS);
    }
    return {};
}

std::expected<Capacity, std::string> capacity(const std::string &mount_point)
{
    auto response = Storage::call_function_sync<boost::json::object>(
        Storage::FunctionId::GetFileSystemCapacity, mount_point,
        esp_brookesia::service::helper::Timeout(TIMEOUT_MS));
    if (!response) {
        return std::unexpected(response.error());
    }
    Storage::FileSystemCapacity value{};
    if (!BROOKESIA_DESCRIBE_FROM_JSON(*response, value)) {
        return std::unexpected("Invalid storage capacity");
    }
    return Capacity{value.total_bytes, value.used_bytes, value.free_bytes};
}

std::expected<unsigned, std::string> clear_uninstalled(
    const std::filesystem::path &volume_root, const std::vector<std::string> &installed_ids)
{
    if (!volume_root.is_absolute()) {
        return std::unexpected("Storage volume unavailable");
    }
    std::unique_lock transaction(app_slots::transaction_mutex, std::try_to_lock);
    if (!transaction.owns_lock()) {
        return std::unexpected("Another app installation is in progress; retry");
    }
    std::lock_guard lock(storage_mutex);
    const auto root = app_data_root(volume_root);
    auto info = Storage::fs_stat(root.generic_string(), TIMEOUT_MS);
    if (!info) {
        return std::unexpected(info.error());
    }
    if (!info->exists) {
        return 0;
    }
    auto entries = Storage::fs_list(root.generic_string(), TIMEOUT_MS);
    if (!entries) {
        return std::unexpected(entries.error());
    }
    std::vector<std::string> staging_names;
    if (auto staged = Storage::fs_list((volume_root / "apps" / ".installing").generic_string(), TIMEOUT_MS)) {
        for (const auto &s : *staged) {
            staging_names.push_back(s.name);
        }
    }
    const bool espagent_installed =
        std::find(installed_ids.begin(), installed_ids.end(), system_apps::espagent) != installed_ids.end();
    bool preserve_legacy_espmirror = false;
    if (espagent_installed) {
        auto espagent_data = Storage::fs_stat(
            (app_data_path(volume_root, system_apps::espagent) / "data").generic_string(), TIMEOUT_MS);
        // Preserve legacy espmirror data until deferred migration to espagent has succeeded.
        preserve_legacy_espmirror = !espagent_data || !espagent_data->exists;
    }
    unsigned removed_count = 0;
    bool failed = false;
    for (const auto &entry : *entries) {
        if (entry.info.type != Storage::FileType::Directory || !safe_name(entry.name) ||
                std::find(installed_ids.begin(), installed_ids.end(), entry.name) != installed_ids.end()) {
            continue;
        }
        if (preserve_legacy_espmirror && entry.name == system_apps::legacy_espmirror) {
            continue;
        }
        const std::string staging_prefix = entry.name + "-";
        if (std::any_of(staging_names.begin(), staging_names.end(),
                        [&](const std::string &s) { return s.starts_with(staging_prefix); })) {
            continue;
        }
        // The package can be on disk before its runtime registration completes.
        auto package = Storage::fs_stat(
            (volume_root / "apps" / entry.name / "manifest.json").generic_string(), TIMEOUT_MS);
        if (!package) {
            failed = true;
            continue;
        }
        if (package->exists) {
            continue;
        }
        auto removed = Storage::fs_remove((root / entry.name).generic_string(), TIMEOUT_MS);
        if (removed) {
            ++removed_count;
        } else {
            ESP_LOGW(TAG, "App residue cleanup failed: %s", removed.error().c_str());
            failed = true;
        }
    }
    if (failed) {
        return std::unexpected("Some application residue could not be removed");
    }
    return removed_count;
}
} // namespace watch::storage
