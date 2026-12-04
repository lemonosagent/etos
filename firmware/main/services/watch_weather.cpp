#include "watch_weather.hpp"
#include "app_config.hpp"
#include "app_failure.hpp"
#include "qweather.hpp"
#include "settings.hpp"
#include "worker_task.hpp"
#include "brookesia/system_core/system.hpp"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_timer.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <ctime>
#include <memory>
#include <mutex>
#include <optional>
#include <sys/stat.h>

namespace watch {
namespace service = esp_brookesia::service;
namespace json = boost::json;
namespace {
constexpr char app_id[] = "watch.app.weather";
constexpr size_t max_body = 48 * 1024;
constexpr int64_t second = 1000000;
constexpr int64_t refresh_interval = 30 * 60;
constexpr int64_t retry_interval = 5 * 60;
constexpr int64_t forecast_lifetime = 3 * 60 * 60;
constexpr size_t max_cache_bytes = 8192;
constexpr int cache_version = 1;

struct Config {
    std::string region, host, key;
    bool operator==(const Config &) const = default;
};

struct Entry {
    bool loaded = false;
    int64_t retry_at = 0;
    int64_t updated_at_us = 0;
    int64_t saved_at = 0;
    std::optional<weather::Place> place;
    json::object data;
    uint32_t generation = 0;
    std::string error;
};

struct Cache {
    std::mutex mutex;
    bool updating_chinese = false;
    std::optional<unsigned> revision;
    Config config;
    std::array<Entry, 2> entries;
    uint32_t generation = 0;
} cache;

const char *cache_path(bool chinese)
{
    return chinese ? "/littlefs/system/weather-cache-zh.json" : "/littlefs/system/weather-cache-en.json";
}

std::string_view string_field(const json::object &object, const char *key)
{
    const auto *value = object.if_contains(key);
    return value && value->is_string() ? std::string_view(value->as_string()) : std::string_view{};
}

void load_entry(Entry &entry, bool chinese)
{
    if (entry.loaded) return;
    entry.loaded = true;
    if (cache.config.region.empty() || cache.config.host.empty()) return;
    std::unique_ptr<FILE, decltype(&std::fclose)> file(std::fopen(cache_path(chinese), "rb"), std::fclose);
    if (!file) return;
    std::string bytes(max_cache_bytes + 1, '\0');
    bytes.resize(std::fread(bytes.data(), 1, bytes.size(), file.get()));
    if (std::ferror(file.get()) || bytes.empty() || bytes.size() > max_cache_bytes) return;
    boost::system::error_code error;
    auto parsed = json::parse(bytes, error);
    if (error || !parsed.is_object()) return;
    auto &record = parsed.as_object();
    auto *version = record.if_contains("version");
    auto *saved_at = record.if_contains("saved_at");
    auto *data = record.if_contains("data");
    if (!version || !version->is_int64() || version->as_int64() != cache_version ||
            !saved_at || !saved_at->is_int64() || !data || !data->is_object() ||
            string_field(record, "region") != cache.config.region || string_field(record, "host") != cache.config.host) {
        return;
    }
    auto &weather_data = data->as_object();
    if (string_field(weather_data, "temperature").empty() || string_field(weather_data, "condition").empty() ||
            !std::ranges::all_of(weather_data, [](const auto &field) { return field.value().is_string(); })) return;
    entry.data = std::move(weather_data);
    entry.saved_at = saved_at->as_int64();
    entry.generation = ++cache.generation;
}

void save_entry(const Entry &entry, bool chinese)
{
    const auto bytes = json::serialize(json::object{{"version", cache_version}, {"region", cache.config.region},
        {"host", cache.config.host}, {"saved_at", entry.saved_at}, {"data", entry.data}});
    if (bytes.size() > max_cache_bytes) return;
    const auto *path = cache_path(chinese);
    const auto temporary = std::string(path) + ".tmp";
    mkdir("/littlefs/system", 0755);
    auto *file = std::fopen(temporary.c_str(), "wb");
    if (!file) return;
    const bool written = std::fwrite(bytes.data(), 1, bytes.size(), file) == bytes.size();
    const bool closed = std::fclose(file) == 0;
    if (!written || !closed || std::rename(temporary.c_str(), path) != 0) std::remove(temporary.c_str());
}

bool sync_config_locked()
{
    const auto revision = app_config::revision.load();
    if (cache.revision == revision) return true;
    auto region = app_config::read(app_id, "region");
    auto host = app_config::read(app_id, "api_host");
    auto key = app_config::read(app_id, "api_key");
    if (!region || !host || !key || app_config::revision.load() != revision) return false;
    auto normalized_host = weather::host_name(*host);
    Config next{std::move(*region), normalized_host.empty() ? std::move(*host) : std::move(normalized_host),
                std::move(*key)};
    if (cache.config.region != next.region || cache.config.host != next.host) {
        cache.entries = {};
    } else if (cache.config.key != next.key) {
        for (auto &entry : cache.entries) {
            entry.error.clear();
            entry.retry_at = 0;
        }
    }
    cache.config = std::move(next);
    cache.revision = revision;
    return true;
}

weather::Document get(const std::string &host, const std::string &key, const std::string &path)
{
    std::string url = "https://" + host + path;
    esp_http_client_config_t cfg{};
    cfg.url = url.c_str();
    cfg.crt_bundle_attach = esp_crt_bundle_attach;
    cfg.timeout_ms = 6000;
    cfg.disable_auto_redirect = true;
    auto *client = esp_http_client_init(&cfg);
    if (!client) return std::unexpected("memory");
    std::unique_ptr<esp_http_client, decltype(&esp_http_client_cleanup)> cleanup(client, esp_http_client_cleanup);
    if (esp_http_client_set_header(client, "X-QW-Api-Key", key.c_str()) != ESP_OK ||
        esp_http_client_set_header(client, "Accept-Encoding", "gzip") != ESP_OK ||
        esp_http_client_open(client, 0) != ESP_OK) return std::unexpected("network");
    auto length = esp_http_client_fetch_headers(client);
    if (length < 0) return std::unexpected("network");
    int status = esp_http_client_get_status_code(client);
    if (status != 200) return std::unexpected(weather::status_error(status));
    if (length > static_cast<int64_t>(max_body)) return std::unexpected("response");
    std::string body;
    if (length) body.reserve(length);
    char buf[768];
    const auto deadline = esp_timer_get_time() + 12 * second;
    for (;;) {
        int n = esp_http_client_read(client, buf, sizeof(buf));
        if (n < 0 || esp_timer_get_time() >= deadline) return std::unexpected("network");
        if (n == 0) break;
        if (body.size() + n > max_body) return std::unexpected("response");
        body.append(buf, n);
    }
    if (!esp_http_client_is_complete_data_received(client)) return std::unexpected("network");
    cleanup.reset();
    return weather::decode(body);
}

using Observation = std::expected<json::object, std::string>;
Observation fetch_with_credentials(const std::string &raw_region, const std::string &raw_host,
                                   const std::string &key, bool chinese, std::optional<weather::Place> &place,
                                   bool include_forecast = true)
{
    if (raw_region.empty() || raw_host.empty() || key.empty()) return std::unexpected("settings");
    std::string host = weather::host_name(raw_host);
    if (host.empty()) return std::unexpected("host");
    if (key.size() > 128 || !std::all_of(key.begin(), key.end(), [](unsigned char c) {
        return c > 32 && c < 127;
    })) return std::unexpected("auth");

    if (!wifi_station_online()) return std::unexpected("network");
    const std::string lang = chinese ? "zh" : "en";
    const bool legacy = weather::is_legacy_host(host);
    if (!place) {
        const std::string geo_host = legacy ? std::string("geoapi.qweather.com") : host;
        const std::string geo_path = legacy
            ? ("/v2/city/lookup?number=1&lang=" + lang + "&location=" + weather::query_value(raw_region))
            : ("/geo/v2/city/lookup?number=1&lang=" + lang + "&location=" + weather::query_value(raw_region));
        auto geo = get(geo_host, key, geo_path);
        if (!geo) return std::unexpected(geo.error());
        auto resolved = weather::place(*geo);
        if (!resolved) return std::unexpected(resolved.error());
        place = std::move(*resolved);
    }
    auto attach_daily = [&](json::object &obs) {
        if (!include_forecast) return;
        const std::string loc = !place->id.empty() ? place->id : weather::query_value(raw_region);
        if (legacy) {
            if (auto d = get(host, key, "/v7/weather/3d?location=" + loc + "&lang=" + lang)) {
                weather::merge_daily_v7(*d, obs);
            }
            if (auto h = get(host, key, "/v7/weather/24h?location=" + loc + "&lang=" + lang)) {
                weather::merge_hourly_v7(*h, obs);
            }
            return;
        }
        if (auto d = get(host, key, "/weather/v1/daily/" + place->path + "?days=3&localTime=true&lang=" + lang)) {
            weather::merge_daily_v1(*d, obs);
        }
        if (!obs.contains("temp_max") && !place->id.empty()) {
            if (auto d = get(host, key, "/v7/weather/3d?location=" + place->id + "&lang=" + lang)) {
                weather::merge_daily_v7(*d, obs);
            }
        }
        if (auto h = get(host, key, "/weather/v1/hourly/24h/" + place->path + "?localTime=true&lang=" + lang)) {
            weather::merge_hourly_v1(*h, obs);
        }
        if (!obs.contains("h0_temp") && !place->id.empty()) {
            if (auto h = get(host, key, "/v7/weather/24h?location=" + place->id + "&lang=" + lang)) {
                weather::merge_hourly_v7(*h, obs);
            }
        }
    };
    if (legacy) {
        const std::string loc = !place->id.empty() ? place->id : weather::query_value(raw_region);
        auto doc = get(host, key, "/v7/weather/now?location=" + loc + "&lang=" + lang);
        if (!doc) return std::unexpected(doc.error());
        auto obs = weather::observation_v7(*doc, *place);
        if (obs) attach_daily(*obs);
        return obs;
    }
    auto doc = get(host, key, "/weather/v1/current/" + place->path + "?localTime=true&lang=" + lang);
    if (doc) {
        if (auto obs = weather::observation(*doc, *place)) {
            attach_daily(*obs);
            return obs;
        }
    }
    if (!place->id.empty()) {
        auto v7 = get(host, key, "/v7/weather/now?location=" + place->id + "&lang=" + lang);
        if (v7) {
            auto obs = weather::observation_v7(*v7, *place);
            if (obs) attach_daily(*obs);
            return obs;
        }
        return std::unexpected(v7.error());
    }
    return std::unexpected(doc ? "response" : doc.error());
}

void refresh()
{
    Config config;
    bool chinese;
    std::optional<weather::Place> place;
    {
        std::lock_guard lock(cache.mutex);
        config = cache.config;
        chinese = cache.updating_chinese;
        place = cache.entries[chinese].place;
    }
    auto result = fetch_with_credentials(config.region, config.host, config.key, chinese, place);
    std::lock_guard lock(cache.mutex);
    if (!sync_config_locked() || cache.config != config) return;
    auto &entry = cache.entries[chinese];
    entry.place = std::move(place);
    if (result) {
        entry.loaded = true;
        entry.data = std::move(*result);
        entry.updated_at_us = esp_timer_get_time();
        entry.saved_at = std::time(nullptr);
        entry.generation = ++cache.generation;
        entry.error.clear();
        entry.retry_at = 0;
        save_entry(entry, chinese);
    } else {
        entry.error = result.error();
        const bool longer_backoff = entry.error == "limit" || entry.error == "quota" ||
                                    entry.error == "auth" || entry.error == "host";
        entry.retry_at = esp_timer_get_time() + (longer_backoff ? refresh_interval : retry_interval) * second;
    }
}

bool recent(const Entry &entry, int64_t now_us, int64_t now, int64_t lifetime)
{
    constexpr int64_t min_valid_time = 1704067200; // 2024-01-01 UTC
    if (entry.updated_at_us != 0) return now_us - entry.updated_at_us < lifetime * second;
    return entry.saved_at >= min_valid_time && now >= entry.saved_at && now - entry.saved_at < lifetime;
}

struct View {
    const Entry &entry;
    std::string_view state;
    bool recent_forecast;
    bool configured;
};

View current_locked(bool chinese, bool online, bool force = false)
{
    const bool read_config = sync_config_locked();
    auto &entry = cache.entries[chinese];
    load_entry(entry, chinese);
    auto &other = cache.entries[!chinese];
    if (entry.data.empty()) load_entry(other, !chinese);
    const auto &display = entry.data.empty() && !other.data.empty() ? other : entry;
    const auto now_us = esp_timer_get_time();
    const auto now = std::time(nullptr);
    const bool fresh = recent(entry, now_us, now, refresh_interval);
    const bool configured = !cache.config.region.empty() && !cache.config.host.empty() && !cache.config.key.empty();
    const bool force_allowed = force && (entry.updated_at_us == 0 || now_us - entry.updated_at_us >= 5 * second);
    const bool due = read_config && configured && online && (force_allowed || (!fresh && now_us >= entry.retry_at));
    bool busy = worker_task_pending(WorkerTask::Weather);
    if (due && !busy) {
        cache.updating_chinese = chinese;
        busy = start_worker_task(WorkerTask::Weather, "weather", 12288, 4, [](void *) {
            const auto result = try_app_task([] { refresh(); return true; });
            if (result) return;
            std::lock_guard lock(cache.mutex);
            auto &entry = cache.entries[cache.updating_chinese];
            entry.error = result.error() == AppTaskFailure::Memory ? "memory" : "response";
            entry.retry_at = esp_timer_get_time() + retry_interval * second;
        }, nullptr);
        if (!busy) {
            entry.error = "memory";
            entry.retry_at = now_us + retry_interval * second;
        }
    }
    std::string_view state = "loading";
    if (due && busy) state = "loading";
    else if (!display.data.empty()) state = read_config && configured && online && fresh ? "ready" : "cached";
    else if (!read_config) state = "storage";
    else if (!configured) state = "settings";
    else if (!online) state = "network";
    else if (!entry.error.empty()) state = entry.error;
    return {display, state, recent(display, now_us, now, forecast_lifetime), read_config && configured};
}

json::object current(bool chinese, bool force = false)
{
    const bool online = wifi_station_online();
    std::lock_guard lock(cache.mutex);
    const auto view = current_locked(chinese, online, force);
    auto out = view.entry.data;
    out["state"] = view.state;
    out["forecast_current"] = view.recent_forecast ? "yes" : "no";
    out["configured"] = view.configured ? "yes" : "no";
    return out;
}
}
namespace weather {
Summary cached_summary(bool chinese, bool trigger_refresh)
{
    std::lock_guard lock(cache.mutex);
    const auto view = current_locked(chinese, trigger_refresh);
    const auto &data = view.entry.data;
    Summary s;
    s.generation = view.entry.generation;
    s.city = string_field(data, "city");
    s.condition = string_field(data, "condition");
    s.temp = string_field(data, "temperature");
    if (view.recent_forecast) {
        s.temp_min = string_field(data, "temp_min");
        s.temp_max = string_field(data, "temp_max");
        s.uv = string_field(data, "uv");
    }
    s.icon = string_field(data, "icon");
    s.feels = string_field(data, "feels");
    s.humidity = string_field(data, "humidity");
    s.wind_scale = string_field(data, "wind_scale");
    s.wind = string_field(data, "wind");
    s.ready = !s.temp.empty();
    return s;
}

std::expected<json::object, std::string> test_config(
    std::string_view region, std::string_view api_host, std::string_view api_key, bool chinese)
{
    std::optional<Place> place;
    return fetch_with_credentials(std::string(region), std::string(api_host), std::string(api_key), chinese, place, false);
}
}
WatchWeatherService::WatchWeatherService(esp_brookesia::system::core::System &system)
    : ServiceBase({.name="WatchWeather", .description="QWeather current observations", .version="1.0.1"}),
      system_(system) {}
std::vector<service::FunctionSchema> WatchWeatherService::get_function_schemas()
{
    return {{.name="GetCurrent", .description="Get cached observations or start a weather update",
        .parameters={
            {.name="Language", .type=service::FunctionValueType::String},
            {.name="Force", .type=service::FunctionValueType::Boolean, .default_value=false},
        },
        .require_scheduler=false, .return_value=service::FunctionReturnSchema{.type=service::FunctionValueType::Object}}};
}
WatchWeatherService::FunctionHandlerMap WatchWeatherService::get_function_handlers()
{
    return {[this](service::FunctionParameterMap &&params) -> service::FunctionResult {
        auto owner = system_.get_current_runtime_app_owner();
        if (owner) for (const auto &app : system_.list_apps()) {
            if (app.app_id != *owner || app.manifest.id != app_id) continue;
            auto it = params.find("Language");
            auto lang = it == params.end() ? nullptr : std::get_if<std::string>(&it->second);
            auto fit = params.find("Force");
            auto force = fit == params.end() ? nullptr : std::get_if<bool>(&fit->second);
            return {.success=true, .data=current(lang && *lang == "zh", force && *force)};
        }
        return {.error_message="Weather app required"};
    }};
}
}
