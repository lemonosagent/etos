#include "app_slots.hpp"
#include "nvs.h"
#include "esp_log.h"
#include "brookesia/system_core.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <sys/stat.h>
#include <unordered_map>

namespace watch::app_slots {
namespace {
constexpr char key[] = "ids";
constexpr char cache_magic[4] = {'W', 'A', 'I', '1'};
constexpr size_t max_cache_bytes = 256 * 1024;
constexpr size_t max_entry_bytes = 32 * 1024;

struct Store {
    nvs_handle_t handle{};
    ~Store() { if (handle) nvs_close(handle); }
};

std::mutex boot_cache_mutex;
std::unordered_map<std::string, std::string> boot_cache_files;

bool read_file_posix(const std::string &path, std::string &out, size_t limit)
{
    FILE *f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    std::fseek(f, 0, SEEK_END);
    long sz = std::ftell(f);
    if (sz < 0 || static_cast<size_t>(sz) > limit) {
        std::fclose(f);
        return false;
    }
    std::fseek(f, 0, SEEK_SET);
    out.resize(static_cast<size_t>(sz));
    const bool ok = sz == 0 || std::fread(out.data(), 1, static_cast<size_t>(sz), f) == static_cast<size_t>(sz);
    std::fclose(f);
    return ok;
}

void write_u32(std::string &buf, uint32_t v)
{
    char raw[4];
    std::memcpy(raw, &v, 4);
    buf.append(raw, 4);
}

bool read_u32(const std::string &buf, size_t &off, uint32_t &out)
{
    if (off + 4 > buf.size()) return false;
    std::memcpy(&out, buf.data() + off, 4);
    off += 4;
    return true;
}

bool read_blob(const std::string &buf, size_t &off, size_t limit, std::string &out)
{
    uint32_t len = 0;
    if (!read_u32(buf, off, len) || len > limit || off + len > buf.size()) return false;
    out.assign(buf.data() + off, len);
    off += len;
    return true;
}
} // namespace

std::expected<std::optional<Ids>, std::string> read_roster()
{
    Store store;
    auto rc = nvs_open("watch_apps", NVS_READONLY, &store.handle);
    if (rc == ESP_ERR_NVS_NOT_FOUND) return std::nullopt;
    size_t size = 0;
    if (rc == ESP_OK) rc = nvs_get_blob(store.handle, key, nullptr, &size);
    if (rc == ESP_ERR_NVS_NOT_FOUND) return std::nullopt;
    if (rc != ESP_OK || !size) return std::unexpected("Cannot read application roster");
    std::string bytes(size, '\0');
    if (nvs_get_blob(store.handle, key, bytes.data(), &size) != ESP_OK || bytes.back() != '\0')
        return std::unexpected("Invalid application roster");
    Ids ids;
    for (size_t start = 0; start < bytes.size();) {
        const auto end = bytes.find('\0', start);
        if (end > start) ids.emplace_back(bytes, start, end - start);
        start = end + 1;
    }
    return ids;
}

bool save_roster(const Ids &ids)
{
    std::string bytes;
    for (const auto &id : ids) {
        bytes.append(id);
        bytes.push_back('\0');
    }
    if (bytes.empty()) bytes.push_back('\0');
    Store store;
    return nvs_open("watch_apps", NVS_READWRITE, &store.handle) == ESP_OK &&
           nvs_set_blob(store.handle, key, bytes.data(), bytes.size()) == ESP_OK &&
           nvs_commit(store.handle) == ESP_OK;
}

std::optional<Ids> load_boot_cache(std::string_view mount_point, std::string_view root_path, const Ids &expected_roster)
{
    const std::string cache_path = std::string(mount_point) + "/system/app_index.bin";
    std::string raw;
    if (!read_file_posix(cache_path, raw, max_cache_bytes) || raw.size() < 8) {
        return std::nullopt;
    }
    if (std::memcmp(raw.data(), cache_magic, 4) != 0) {
        return std::nullopt;
    }
    size_t off = 4;
    uint32_t count = 0;
    if (!read_u32(raw, off, count) || count > 32) {
        return std::nullopt;
    }
    Ids ids;
    ids.reserve(count);
    std::unordered_map<std::string, std::string> files;
    files.reserve(count * 2);
    const std::string prefix = std::string(root_path) + "/apps/";
    for (uint32_t i = 0; i < count; ++i) {
        std::string id, manifest, profile;
        if (!read_blob(raw, off, 128, id) || id.empty() ||
                !read_blob(raw, off, max_entry_bytes, manifest) || manifest.empty() ||
                !read_blob(raw, off, max_entry_bytes, profile)) {
            return std::nullopt;
        }
        ids.push_back(id);
        files.emplace(prefix + id + "/manifest.json", std::move(manifest));
        if (!profile.empty()) {
            files.emplace(prefix + id + "/res/profile.json", std::move(profile));
        }
    }
    if (off != raw.size()) {
        return std::nullopt;
    }
    Ids sorted_ids = ids;
    std::sort(sorted_ids.begin(), sorted_ids.end());
    Ids sorted_expected = expected_roster;
    std::sort(sorted_expected.begin(), sorted_expected.end());
    if (sorted_ids != sorted_expected) {
        return std::nullopt;
    }
    {
        std::lock_guard lock(boot_cache_mutex);
        boot_cache_files = std::move(files);
    }
    return ids;
}

std::optional<std::string> cached_boot_file(std::string_view path)
{
    std::lock_guard lock(boot_cache_mutex);
    if (boot_cache_files.empty()) return std::nullopt;
    auto it = boot_cache_files.find(std::string(path));
    if (it == boot_cache_files.end()) return std::nullopt;
    return it->second;
}

void clear_boot_cache()
{
    std::lock_guard lock(boot_cache_mutex);
    boot_cache_files.clear();
}

void invalidate_boot_cache(std::string_view mount_point)
{
    if (!mount_point.empty()) std::remove((std::string(mount_point) + "/system/app_index.bin").c_str());
}

bool save_boot_cache(std::string_view mount_point, const Ids &ids)
{
    if (mount_point.empty()) return false;
    const std::string sys_dir = std::string(mount_point) + "/system";
    mkdir(sys_dir.c_str(), 0755);
    const std::string apps_dir = std::string(mount_point) + "/apps/";

    std::string out;
    out.reserve(4096);
    out.append(cache_magic, 4);
    write_u32(out, static_cast<uint32_t>(ids.size()));

    for (const auto &id : ids) {
        std::string manifest, profile;
        if (!read_file_posix(apps_dir + id + "/manifest.json", manifest, max_entry_bytes) || manifest.empty()) {
            return false;
        }
        if (!read_file_posix(apps_dir + id + "/res/profile.json", profile, max_entry_bytes)) {
            profile.clear();
        }
        write_u32(out, static_cast<uint32_t>(id.size()));
        out.append(id);
        write_u32(out, static_cast<uint32_t>(manifest.size()));
        out.append(manifest);
        write_u32(out, static_cast<uint32_t>(profile.size()));
        out.append(profile);
    }

    const std::string tmp_path = sys_dir + "/app_index.tmp";
    const std::string dst_path = sys_dir + "/app_index.bin";
    FILE *f = std::fopen(tmp_path.c_str(), "wb");
    if (!f) return false;
    const bool wrote = std::fwrite(out.data(), 1, out.size(), f) == out.size();
    const bool closed = std::fclose(f) == 0;
    if (!wrote || !closed) {
        std::remove(tmp_path.c_str());
        return false;
    }
    if (std::rename(tmp_path.c_str(), dst_path.c_str()) == 0) return true;
    std::remove(tmp_path.c_str());
    return false;
}

// Called with transaction_mutex held after the package manager has committed.
void sync_roster(const esp_brookesia::system::core::System &system)
{
    Ids ids;
    for (const auto &app : system.list_apps()) {
        if (app.manifest.kind == esp_brookesia::system::core::AppKind::Runtime && !system_apps::reserved(app.manifest.id))
            ids.push_back(app.manifest.id);
    }
    std::sort(ids.begin(), ids.end());
    const auto previous = read_roster();
    if (!previous || !*previous || **previous != ids) {
        if (!save_roster(ids)) ESP_LOGE("AppSlots", "Cannot save application roster");
    }
    const auto volume = system.get_storage_layout().internal;
    if (volume.available && !volume.mount_point.empty()) {
        if (!save_boot_cache(volume.mount_point, ids)) {
            invalidate_boot_cache(volume.mount_point);
            ESP_LOGW("AppSlots", "Cannot refresh boot app index cache");
        }
    }
}

std::string full_message(unsigned used)
{
    return "应用名额已满，请先卸载 " + std::to_string(removals_for_new(used)) +
           " 个扩展应用。 App limit reached (" + std::to_string(total) +
           " total). Remove " + std::to_string(removals_for_new(used)) + " from Settings > App list.";
}
} // namespace watch::app_slots
