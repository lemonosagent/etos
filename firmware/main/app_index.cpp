#include "app_index.hpp"
#include "app_slots.hpp"
#include "web_app_install.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <dirent.h>
#include <filesystem>
#include <sys/stat.h>

#include "brookesia/service_helper/system/storage.hpp"
#include "brookesia/system_core.hpp"
#include "brookesia/system_core/package.hpp"
#include "esp_log.h"
#include "esp_timer.h"

namespace watch::app_index {

namespace core = esp_brookesia::system::core;
namespace fs = std::filesystem;
using Storage = esp_brookesia::service::helper::Storage;
static constexpr char TAG[] = "Watch";
static constexpr uint32_t RECOVERY_FS_TIMEOUT_MS = 5000;

static bool safe_name(std::string_view name)
{
    return !name.empty() && name != "." && name != ".." &&
           name.find('/') == std::string_view::npos && name.find('\\') == std::string_view::npos;
}

static bool recover_interrupted_installs(const std::string &root_apps, const std::string &mount_point)
{
    bool recovered_any = false;
    // Remove any orphaned web-install staging package left by a power loss or crash.
    (void)std::remove(watch::web_app_install::staging_file);

    const fs::path app_root(root_apps);
    const fs::path installing_root = app_root / ".installing";
    auto entries = Storage::fs_list(installing_root.generic_string(), RECOVERY_FS_TIMEOUT_MS);
    if (!entries) {
        return false;
    }
    for (const auto &entry : *entries) {
        if (entry.info.type != Storage::FileType::Directory || !safe_name(entry.name)) {
            continue;
        }
        const fs::path staging_dir = installing_root / entry.name;
        const auto committed = Storage::fs_stat((staging_dir / "committed").generic_string(), RECOVERY_FS_TIMEOUT_MS);
        const auto previous = Storage::fs_stat((staging_dir / "previous").generic_string(), RECOVERY_FS_TIMEOUT_MS);
        if (!committed || !previous) {
            ESP_LOGW(TAG, "Keep staging directory that cannot be checked: %s", staging_dir.c_str());
            continue;
        }
        bool removable = false;
        if (!previous->exists) {
            removable = true;
        } else {
            const fs::path previous_dir = staging_dir / "previous";
            auto target_info = Storage::fs_stat((staging_dir / "target").generic_string(), RECOVERY_FS_TIMEOUT_MS);
            std::optional<std::string> target;
            if (target_info && target_info->exists && target_info->type == Storage::FileType::File && target_info->size <= 255) {
                auto text = Storage::fs_read_text((staging_dir / "target").generic_string(), RECOVERY_FS_TIMEOUT_MS);
                if (text && safe_name(*text) && entry.name.starts_with(*text + "-")) {
                    target = std::move(*text);
                }
            }
            auto prev_manifest = target ? core::read_unpacked_app_manifest(previous_dir.generic_string(), "core")
                                        : std::expected<core::AppManifest, std::string>(std::unexpected("missing target"));
            auto tx_matches = [&](const fs::path &install_dir) {
                const auto tx_path = (install_dir / ".install-transaction").generic_string();
                auto tx_info = Storage::fs_stat(tx_path, RECOVERY_FS_TIMEOUT_MS);
                if (!tx_info || !tx_info->exists || tx_info->type != Storage::FileType::File || tx_info->size > 512) {
                    return false;
                }
                auto tx = Storage::fs_read_text(tx_path, RECOVERY_FS_TIMEOUT_MS);
                return tx && *tx == entry.name;
            };
            if (!target || !prev_manifest || prev_manifest->id != *target) {
                ESP_LOGW(TAG, "Keep unverified staging backup: %s", previous_dir.c_str());
            } else if (committed->exists) {
                const fs::path install_dir = app_root / *target;
                auto target_manifest = Storage::fs_stat((install_dir / "manifest.json").generic_string(), RECOVERY_FS_TIMEOUT_MS);
                if (tx_matches(install_dir) && target_manifest && target_manifest->exists) {
                    removable = true;
                }
            } else {
                const fs::path install_dir = app_root / *target;
                auto install_stat = Storage::fs_stat(install_dir.generic_string(), RECOVERY_FS_TIMEOUT_MS);
                if (install_stat) {
                    bool target_clear = !install_stat->exists;
                    if (install_stat->exists && tx_matches(install_dir)) {
                        const fs::path rejected_dir = staging_dir / "rejected";
                        auto rej_stat = Storage::fs_stat(rejected_dir.generic_string(), RECOVERY_FS_TIMEOUT_MS);
                        if (rej_stat && !rej_stat->exists &&
                                Storage::fs_rename(install_dir.generic_string(), rejected_dir.generic_string(), RECOVERY_FS_TIMEOUT_MS)) {
                            target_clear = true;
                        }
                    }
                    if (target_clear &&
                            Storage::fs_rename(previous_dir.generic_string(), install_dir.generic_string(), RECOVERY_FS_TIMEOUT_MS)) {
                        ESP_LOGW(TAG, "Restored %s %s after an unfinished update",
                                 prev_manifest->id.c_str(), prev_manifest->version.c_str());
                        removable = true;
                        recovered_any = true;
                    }
                }
            }
        }
        if (removable) {
            if (Storage::fs_remove(staging_dir.generic_string(), RECOVERY_FS_TIMEOUT_MS)) {
                recovered_any = true;
            } else {
                ESP_LOGW(TAG, "Failed to remove finished staging directory: %s", staging_dir.c_str());
            }
        }
    }
    if (recovered_any) {
        app_slots::invalidate_boot_cache(mount_point);
    }
    return recovered_any;
}

void register_bundled(core::System &system)
{
    app_slots::defer_storage_init.store(true);
    for (const auto id : watch::system_apps::bundled) {
        auto manifest = core::read_unpacked_app_manifest(watch::system_apps::directory(id), "core");
        if (!manifest || manifest->id != id) {
            ESP_LOGE(TAG, "Invalid firmware manifest for %s", id.data());
            continue;
        }
        auto installed = system.install_runtime_app(*manifest);
        if (!installed) ESP_LOGE(TAG, "System app %s: %s", id.data(), installed.error().c_str());
    }
    app_slots::defer_storage_init.store(false);
}

static bool index_installed_apps(core::System &sys, Progress progress)
{
    const int64_t t0 = esp_timer_get_time();
    const auto volume = sys.get_storage_layout().internal;
    if (!volume.available || volume.mount_point.empty() || volume.root_path.empty()) {
        return false;
    }

    struct BootScanGuard {
        BootScanGuard() { app_slots::defer_storage_init.store(true); }
        ~BootScanGuard() {
            app_slots::defer_storage_init.store(false);
            app_slots::clear_boot_cache();
        }
    } guard;

    const std::string mount_apps = volume.mount_point + "/apps";
    const std::string root_apps = volume.root_path + "/apps";
    recover_interrupted_installs(root_apps, volume.mount_point);
    auto already_registered = [&sys] {
        app_slots::Ids ids;
        for (const auto &app : sys.list_apps()) {
            if (app.manifest.kind == core::AppKind::Runtime && !watch::system_apps::reserved(app.manifest.id)) {
                ids.push_back(app.manifest.id);
            }
        }
        return ids;
    };
    auto registered_ids = already_registered();
    const auto roster = app_slots::read_roster();
    if (!roster) ESP_LOGE(TAG, "App index: %s", roster.error().c_str());

    std::vector<std::string> names;
    DIR *dir = opendir(mount_apps.c_str());
    if (!dir && errno != ENOENT) {
        ESP_LOGE(TAG, "Cannot open installed application directory: %d", errno);
        return false;
    }
    if (dir) {
        for (;;) {
            errno = 0;
            const auto *entry = readdir(dir);
            if (!entry) {
                const int error = errno;
                closedir(dir);
                if (error) {
                    ESP_LOGE(TAG, "Cannot finish reading installed application directory: %d", error);
                    return false;
                }
                break;
            }
            const std::string_view name(entry->d_name);
            if (name.empty() || name.front() == '.' || watch::system_apps::reserved(name)) {
                continue;
            }
            struct stat st{};
            const std::string manifest_path = mount_apps + "/" + std::string(name) + "/manifest.json";
            if (stat(manifest_path.c_str(), &st) == 0) {
                if (S_ISREG(st.st_mode)) names.emplace_back(name);
            } else if (errno != ENOENT && errno != ENOTDIR) {
                ESP_LOGW(TAG, "Cannot inspect manifest for %s: %d", entry->d_name, errno);
                closedir(dir);
                return false;
            }
        }
    }
    std::sort(names.begin(), names.end());

    // Fast path: single-file boot cache (/littlefs/system/app_index.bin) matching NVS roster.
    if (roster && *roster && **roster == names) {
        if (auto cached_ids = app_slots::load_boot_cache(volume.mount_point, volume.root_path, **roster)) {
            unsigned registered = 0;
            bool cache_ok = true;
            for (const auto &name : *cached_ids) {
                auto manifest = core::read_unpacked_app_manifest(root_apps + "/" + name, "core");
                if (!manifest || manifest->id != name || watch::system_apps::reserved(manifest->id)) {
                    cache_ok = false;
                    break;
                }
                if (std::ranges::find(registered_ids, name) != registered_ids.end() ||
                        sys.install_runtime_app(*manifest)) {
                    ++registered;
                    if (progress) {
                        progress(registered, cached_ids->size());
                    }
                } else {
                    cache_ok = false;
                    break;
                }
            }
            if (cache_ok && registered == cached_ids->size()) {
                ESP_LOGI(TAG, "Boot cache indexed %u app manifests in %ld ms",
                         registered, static_cast<long>((esp_timer_get_time() - t0) / 1000));
                return true;
            }
            app_slots::clear_boot_cache();
            registered_ids = already_registered();
        }
    }
    const bool restore_existing = !roster || !roster->has_value();
    auto known = [&](const std::string &name) {
        return roster && *roster && std::ranges::find(**roster, name) != (**roster).end();
    };
    std::stable_partition(names.begin(), names.end(), known);
    auto restored = std::move(registered_ids);
    bool registration_failed = false;
    for (const auto &name : names) {
        if (std::ranges::find(restored, name) != restored.end()) continue;
        // A missing roster is the first boot after upgrade. Preserve all existing apps.
        // Later boots restore known IDs first, then admit newly copied directories only into free slots.
        if (restored.size() >= app_slots::extensions && !restore_existing && !known(name)) {
            ESP_LOGW(TAG, "App limit reached; skipping unregistered directory %s", name.c_str());
            continue;
        }
        auto manifest = core::read_unpacked_app_manifest(root_apps + "/" + name, "core");
        if (!manifest || manifest->id != name || watch::system_apps::reserved(manifest->id)) {
            ESP_LOGW(TAG, "Skip unreadable or invalid application manifest: %s", name.c_str());
            registration_failed |= known(name);
            continue;
        }
        auto res = sys.install_runtime_app(*manifest);
        if (!res) {
            ESP_LOGW(TAG, "Cannot register %s: %s", name.c_str(), res.error().c_str());
            registration_failed = true;
            continue;
        }
        restored.push_back(name);
        if (progress) progress(std::min(restored.size(), names.size()), names.size());
    }
    std::sort(restored.begin(), restored.end());
    if (registration_failed) {
        // Keep the previous roster. A damaged package must not lock out USB repair.
        app_slots::invalidate_boot_cache(volume.mount_point);
        ESP_LOGW(TAG, "Application index is incomplete; boot continues with readable applications");
    } else {
        if ((!roster || !*roster || **roster != restored) && !app_slots::save_roster(restored)) {
            ESP_LOGE(TAG, "Cannot persist application roster");
        }
        if (!app_slots::save_boot_cache(volume.mount_point, restored)) {
            app_slots::invalidate_boot_cache(volume.mount_point);
            ESP_LOGW(TAG, "Cannot persist boot app index cache");
        }
    }
    ESP_LOGI(TAG, "Full scan indexed %u/%u app manifests in %ld ms",
             static_cast<unsigned>(restored.size()), static_cast<unsigned>(names.size()),
             static_cast<long>((esp_timer_get_time() - t0) / 1000));
    return true;
}

void register_installed(core::System &system, Progress progress)
{
    if (!app_slots::indexed.load() && index_installed_apps(system, progress)) {
        app_slots::indexed.store(true);
    }
}

} // namespace watch::app_index
