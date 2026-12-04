#include "system_apps.hpp"
#include "app_config.hpp"
#include "nvs.h"
#include "iphone_bridge.h"
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <sys/stat.h>

namespace watch::app_config {
namespace json = boost::json;
std::atomic<unsigned> revision{0};
namespace {
std::mutex storage_lock;
constexpr size_t max_store = 8192;
constexpr std::string_view standby_key = "standby_mode";
bool identifier(std::string_view s, size_t limit)
{
    return !s.empty() && s.size() <= limit && s.front() != '.' &&
        s.find("..") == s.npos && std::all_of(s.begin(), s.end(), [](char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                   (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
        });
}
std::string_view string_field(const json::object &o, const char *k)
{
    const auto *v = o.if_contains(k);
    return v && v->is_string() ? std::string_view(v->as_string()) : std::string_view{};
}
struct Handle {
    nvs_handle_t h{};
    ~Handle() { if (h) nvs_close(h); }
};
std::expected<json::object, std::string> load(nvs_handle_t h)
{
    size_t n = 0;
    auto err = nvs_get_blob(h, "values", nullptr, &n);
    if (err == ESP_ERR_NVS_NOT_FOUND) return json::object{};
    if (err != ESP_OK || !n || n > max_store) return std::unexpected("Cannot read configuration");
    std::string data(n, '\0');
    if (nvs_get_blob(h, "values", data.data(), &n) != ESP_OK) return std::unexpected("Cannot read configuration");
    boost::system::error_code ec;
    auto v = json::parse(data, ec);
    if (ec || !v.is_object()) return std::unexpected("Invalid configuration store");
    return std::move(v.as_object());
}
std::expected<void, std::string> save(nvs_handle_t h, const json::object &obj)
{
    auto data = json::serialize(obj);
    if (data.size() > max_store) return std::unexpected("Configuration storage full");
    if (nvs_set_blob(h, "values", data.data(), data.size()) != ESP_OK || nvs_commit(h) != ESP_OK)
        return std::unexpected("Configuration save failed");
    ++revision;
    return {};
}

std::optional<json::object> load_manifest(std::string_view app, size_t max_size = SIZE_MAX)
{
    if (!identifier(app, 96)) return std::nullopt;
    std::string data;
    if (system_apps::reserved(app)) {
        auto source = system_apps::resource(system_apps::directory(app) + "/manifest.json");
        if (!source) return std::nullopt;
        data.assign(*source);
    } else {
        const auto path = "/littlefs/apps/" + std::string(app) + "/manifest.json";
        struct stat info{};
        if (stat(path.c_str(), &info) || !S_ISREG(info.st_mode) ||
                info.st_size <= 0 || static_cast<size_t>(info.st_size) > max_size) {
            return std::nullopt;
        }
        data.resize(info.st_size);
        FILE *f = fopen(path.c_str(), "rb");
        if (!f) return std::nullopt;
        const size_t n = fread(data.data(), 1, data.size(), f);
        fclose(f);
        if (n != data.size()) return std::nullopt;
    }
    boost::system::error_code ec;
    auto manifest = json::parse(data, ec);
    if (ec || !manifest.is_object()) return std::nullopt;
    const auto *package = manifest.as_object().if_contains("package");
    if (!package || !package->is_object() || string_field(package->as_object(), "id") != app) {
        return std::nullopt;
    }
    return std::move(manifest.as_object());
}

json::array fields(std::string_view app, std::string *name = nullptr)
{
    json::array result;
    if (app == "watch.app.iphone") return result;
    const auto manifest = load_manifest(app, 16 * 1024);
    if (!manifest) return result;
    const auto *package = manifest->if_contains("package");
    const auto *settings = manifest->if_contains("settings");
    if (!settings || !settings->is_object()) return {};
    if (name) {
        auto names = package->as_object().if_contains("name");
        if (names && names->is_object()) {
            *name = string_field(names->as_object(), "zh-CN");
            if (name->empty()) *name = string_field(names->as_object(), "en");
        } else if (names && names->is_string()) {
            *name = names->as_string();
        }
    }
    auto *list = settings->as_object().if_contains("fields");
    if (!list || !list->is_array() || list->as_array().size() > 16) return result;
    for (const auto &entry : list->as_array()) {
        if (!entry.is_object()) return {};
        const auto &o = entry.as_object();
        auto key = string_field(o, "key"), label = string_field(o, "label"), type = string_field(o, "type");
        // Ignore the old Bluetooth field while preserving the app's other settings.
        if (key == "bluetooth" && type == "bluetooth") continue;
        const bool valid_type = key == standby_key ? type == "standby" : type == "secret" || type == "text";
        if (!identifier(key, 48) || label.empty() || label.size() > 96 || !valid_type) return {};
        for (const auto &other : result) if (string_field(other.as_object(), "key") == key) return {};
        result.push_back(json::object{{"key", key}, {"label", label}, {"type", type}});
    }
    return result;
}
} // namespace

bool requests_high_launch_memory(std::string_view app)
{
    const auto manifest = load_manifest(app, 16 * 1024);
    const auto *runtime = manifest ? manifest->if_contains("runtime") : nullptr;
    return runtime && runtime->is_object() && string_field(runtime->as_object(), "launch_memory") == "high";
}

bool declared(std::string_view app, std::string_view key)
{
    for (const auto &v : fields(app)) if (string_field(v.as_object(), "key") == key) return true;
    return false;
}

Value read(std::string_view app, std::string_view key)
{
    if (!identifier(app, 96) || !identifier(key, 48)) return std::unexpected("Invalid setting");
    std::lock_guard lock(storage_lock);
    Handle h;
    auto err = nvs_open("app_config", NVS_READONLY, &h.h);
    auto unset_value = [&]() -> std::string {
        if (system_apps::is_espagent(app) && key == "relay_address") {
            char address[16];
            iphone_legacy_relay_address(address);
            return address;
        }
        return {};
    };
    if (err == ESP_ERR_NVS_NOT_FOUND) return unset_value();
    if (err != ESP_OK) return std::unexpected("Cannot open configuration");
    auto obj = load(h.h);
    if (!obj) return std::unexpected(obj.error());
    auto *v = obj->if_contains(std::string(app) + "/" + std::string(key));
    if (!v && app == system_apps::espagent && (key == "relay_address" || key == standby_key)) {
        v = obj->if_contains(std::string(system_apps::legacy_espmirror) + "/" + std::string(key));
    }
    if (!v) return unset_value();
    if (v->is_null()) return std::string{};
    if (!v->is_string()) return std::unexpected("Invalid configuration value");
    return std::string(v->as_string());
}

std::optional<StandbyMode> configured_standby(std::string_view app)
{
    const auto value = read(app, standby_key);
    if (!value) return StandbyMode::Default;
    if (!value->empty() && !declared(app, standby_key)) return StandbyMode::Default;
    if (*value == "dimmed") return StandbyMode::Dimmed;
    if (*value == "background") return StandbyMode::Background;
    if (*value == "sleep") return StandbyMode::Default;
    return std::nullopt;
}

std::expected<void, std::string> write(std::string_view app, std::string_view key, std::string_view value)
{
    return write_fields(app, json::object{{key, value}});
}

std::expected<void, std::string> write_fields(std::string_view app, const json::object &values)
{
    const auto schema = fields(app);
    if (values.empty() || values.size() > schema.size()) return std::unexpected("Invalid settings");
    for (const auto &field : values) {
        const auto *value = field.value().if_string();
        if (!value || value->size() > 512 || std::any_of(value->begin(), value->end(),
                [](unsigned char c) { return c < 32 || c == 127; }) ||
                std::ranges::none_of(schema, [&](const auto &entry) {
                    return string_field(entry.as_object(), "key") == field.key();
                })) {
            return std::unexpected("Invalid setting or value");
        }
        if (system_apps::is_espagent(app) && field.key() == "relay_address" && !value->empty()) {
            iphone_relay_endpoint_t endpoint;
            if (!iphone_parse_relay_endpoint(value->c_str(), &endpoint))
                return std::unexpected("请输入接收电脑的 IPv4 地址，可附加 1–65535 的端口");
        }
        if (field.key() == standby_key && !value->empty() && *value != "sleep" &&
                *value != "dimmed" && *value != "background") {
            return std::unexpected("Invalid standby mode");
        }
    }
    std::lock_guard lock(storage_lock);
    Handle h;
    if (nvs_open("app_config", NVS_READWRITE, &h.h) != ESP_OK) return std::unexpected("Cannot open configuration");
    auto loaded = load(h.h);
    // Recover from a corrupt or oversized store on write instead of permanently locking out saves.
    json::object obj = loaded ? std::move(*loaded) : json::object{};
    for (const auto &field : values) {
        const auto path = std::string(app) + "/" + std::string(field.key());
        if (field.value().as_string().empty()) {
            // Only keep a null tombstone for legacy-imported credentials; erase other cleared fields to save NVS space.
            if (path == "watch.app.nomi/deepseek_token" || path == "watch.app.weather/api_key") {
                obj[path] = nullptr;
            } else {
                obj.erase(path);
            }
        } else {
            obj[path] = field.value();
        }
    }
    return save(h.h, obj);
}

void erase_app(std::string_view app)
{
    if (!identifier(app, 96)) return;
    std::lock_guard lock(storage_lock);
    Handle h;
    if (nvs_open("app_config", NVS_READWRITE, &h.h) != ESP_OK) return;
    auto loaded = load(h.h);
    if (!loaded) return;
    const std::string prefix = std::string(app) + "/";
    bool changed = false;
    for (auto it = loaded->begin(); it != loaded->end();) {
        if (it->key().starts_with(prefix)) {
            it = loaded->erase(it);
            changed = true;
        } else {
            ++it;
        }
    }
    if (changed) {
        (void)save(h.h, *loaded);
    }
}

bool import_nvs_string(std::string_view app, std::string_view key, const char *old_namespace, const char *old_key)
{
    std::lock_guard lock(storage_lock);
    Handle old, dest;
    auto err = nvs_open(old_namespace, NVS_READWRITE, &old.h);
    if (err != ESP_OK) return false;
    size_t len = 0;
    err = nvs_get_str(old.h, old_key, nullptr, &len);
    if (err == ESP_ERR_NVS_NOT_FOUND) return true;
    if (err != ESP_OK || !len || len > 513 || nvs_open("app_config", NVS_READWRITE, &dest.h) != ESP_OK) return false;
    auto obj = load(dest.h);
    if (!obj) return false;
    const auto path = std::string(app) + "/" + std::string(key);
    if (!obj->contains(path)) {
        std::string value(len, '\0');
        if (nvs_get_str(old.h, old_key, value.data(), &len) != ESP_OK) return false;
        value.resize(len-1);
        (*obj)[path] = value;
        if (!save(dest.h, *obj)) return false;
    }
    return nvs_erase_key(old.h, old_key) == ESP_OK && nvs_commit(old.h) == ESP_OK;
}

json::array catalog(std::span<const std::string_view> installed_ids)
{
    std::expected<json::object, std::string> store = json::object{};
    {
        std::lock_guard lock(storage_lock);
        Handle h;
        const auto err = nvs_open("app_config", NVS_READONLY, &h.h);
        if (err == ESP_OK) {
            store = load(h.h);
        } else if (err != ESP_ERR_NVS_NOT_FOUND) {
            store = std::unexpected("Cannot open configuration");
        }
    }
    json::array apps;
    for (auto id : installed_ids) {
        std::string name;
        auto list = fields(id, &name);
        if (list.empty()) continue;
        for (auto &f : list) {
            auto &o = f.as_object();
            if (!store) { o["error"] = true; continue; }
            const auto key = string_field(o, "key");
            const auto path = std::string(id) + "/" + std::string(key);
            std::string value;
            if (const auto *entry = store->if_contains(path)) {
                if (entry->is_string()) {
                    value = std::string(entry->as_string());
                } else if (!entry->is_null()) {
                    o["error"] = true;
                    continue;
                }
            }
            o["configured"] = !value.empty();
            if (string_field(o, "type") != "secret") o["value"] = std::move(value);
        }
        apps.push_back(json::object{{"app", id}, {"name", name.empty() ? id : std::string_view(name)}, {"fields", std::move(list)}});
    }
    return apps;
}
}
