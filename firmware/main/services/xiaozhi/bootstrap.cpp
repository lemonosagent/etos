#include "bootstrap.hpp"

#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_mac.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "settings.hpp"
#include <memory>
#include <stdexcept>

namespace watch::xiaozhi {
namespace {
constexpr char endpoint[] = "https://api.tenclass.net/xiaozhi/ota/";
constexpr char cache_key[] = "connection_v1";
constexpr size_t max_cache_size = 8192;
constexpr char board[] = "esp32-s3-touch-amoled-1.75c";

std::string client_id()
{
    nvs_handle_t handle;
    if (nvs_open("xiaozhi", NVS_READWRITE, &handle) != ESP_OK) return {};
    char uuid[37]{};
    size_t size = sizeof(uuid);
    auto result = nvs_get_str(handle, "uuid", uuid, &size);
    if (result == ESP_ERR_NVS_NOT_FOUND) {
        uint8_t b[16];
        esp_fill_random(b, sizeof(b));
        b[6] = (b[6] & 15) | 0x40;
        b[8] = (b[8] & 63) | 0x80;
        snprintf(uuid, sizeof(uuid), "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
                 b[0],b[1],b[2],b[3],b[4],b[5],b[6],b[7],b[8],b[9],b[10],b[11],b[12],b[13],b[14],b[15]);
        result = nvs_set_str(handle, "uuid", uuid);
        if (result == ESP_OK) result = nvs_commit(handle);
    }
    nvs_close(handle);
    if (result != ESP_OK || strlen(uuid) != 36) return {};
    return uuid;
}

json::object transport_config(const json::object &config)
{
    const auto &mqtt = object(config, "mqtt");
    const bool use_mqtt = !field(mqtt, "endpoint").empty();
    const auto &source = use_mqtt ? mqtt : object(config, "websocket");
    if (!use_mqtt && !field(source, "url").starts_with("wss://")) return {};
    json::object selected;
    auto copy = [&](const char *key) {
        if (const auto *value = source.if_contains(key)) selected[key] = *value;
    };
    if (use_mqtt) {
        for (auto key : {"endpoint", "client_id", "username", "password", "publish_topic", "keepalive"}) copy(key);
    } else {
        for (auto key : {"url", "token", "version"}) copy(key);
    }
    return {{use_mqtt ? "mqtt" : "websocket", std::move(selected)}};
}

void forget_connection()
{
    nvs_handle_t handle;
    if (nvs_open("xiaozhi", NVS_READWRITE, &handle) != ESP_OK) return;
    if (nvs_erase_key(handle, cache_key) == ESP_OK) nvs_commit(handle);
    nvs_close(handle);
}

struct Response { int status = 0; std::string body; };
Response post(const Connection &device, bool activate, const std::string &body, const std::atomic_bool &cancelled)
{
    if (cancelled) return {};
    const std::string url = std::string(endpoint) + (activate ? "activate" : "");
    const std::string agent = std::string(board) + "/" + esp_app_get_description()->version;
    esp_http_client_config_t cfg{};
    cfg.url = url.c_str();
    cfg.method = HTTP_METHOD_POST;
    cfg.user_agent = agent.c_str();
    cfg.timeout_ms = activate ? 8000 : 6000;
    cfg.disable_auto_redirect = true;
    cfg.crt_bundle_attach = esp_crt_bundle_attach;
    auto client = esp_http_client_init(&cfg);
    std::unique_ptr<esp_http_client, decltype(&esp_http_client_cleanup)> cleanup(client, esp_http_client_cleanup);
    if (!client || esp_http_client_set_header(client, "Device-Id", device.mac.c_str()) != ESP_OK ||
        esp_http_client_set_header(client, "Client-Id", device.uuid.c_str()) != ESP_OK ||
        esp_http_client_set_header(client, "Activation-Version", "1") != ESP_OK ||
        esp_http_client_set_header(client, "Accept-Language", "zh-CN") != ESP_OK ||
        esp_http_client_set_header(client, "Content-Type", "application/json") != ESP_OK ||
        esp_http_client_open(client, body.size()) != ESP_OK ||
        esp_http_client_write(client, body.data(), body.size()) != static_cast<int>(body.size()) ||
        esp_http_client_fetch_headers(client) < 0) return {};
    Response response{esp_http_client_get_status_code(client), {}};
    if (activate) return response;
    char buf[768];
    const auto deadline = esp_timer_get_time() + 12000000;
    for (;;) {
        if (cancelled) return {};
        const int n = esp_http_client_read(client, buf, sizeof(buf));
        if (n < 0 || esp_timer_get_time() >= deadline || response.body.size() + n > 16384)
            return {};
        if (!n) break;
        response.body.append(buf, n);
    }
    if (!esp_http_client_is_complete_data_received(client)) return {};
    return response;
}
}

std::expected<Connection, const char *> device_identity()
{
    if (!wifi_station_online()) return std::unexpected("wifi");
    uint8_t b[6];
    if (esp_read_mac(b, ESP_MAC_WIFI_STA) != ESP_OK) return std::unexpected("identity");
    char mac[18];
    snprintf(mac, sizeof(mac), "%02x:%02x:%02x:%02x:%02x:%02x", b[0],b[1],b[2],b[3],b[4],b[5]);
    Connection device{mac, client_id(), {}};
    if (device.uuid.empty()) return std::unexpected("identity");
    return device;
}

bool load_saved_connection(Connection &device)
{
    nvs_handle_t handle;
    if (nvs_open("xiaozhi", NVS_READONLY, &handle) != ESP_OK) return false;
    size_t size = 0;
    auto result = nvs_get_blob(handle, cache_key, nullptr, &size);
    std::string data;
    if (result == ESP_OK && size && size <= max_cache_size) {
        data.resize(size);
        result = nvs_get_blob(handle, cache_key, data.data(), &size);
    }
    nvs_close(handle);
    if (result != ESP_OK || data.empty()) return false;
    boost::system::error_code ec;
    auto doc = json::parse(data, ec);
    if (ec || !doc.is_object()) return false;
    const auto &record = doc.as_object();
    if (field(record, "mac") != device.mac || field(record, "uuid") != device.uuid) return false;
    device.config = transport_config(object(record, "config"));
    return !device.config.empty();
}

bool save_connection(const Connection &device)
{
    auto data = json::serialize(json::object{{"mac", device.mac}, {"uuid", device.uuid}, {"config", device.config}});
    if (data.size() > max_cache_size) return false;
    nvs_handle_t handle;
    if (nvs_open("xiaozhi", NVS_READWRITE, &handle) != ESP_OK) return false;
    const bool ok = nvs_set_blob(handle, cache_key, data.data(), data.size()) == ESP_OK && nvs_commit(handle) == ESP_OK;
    nvs_close(handle);
    return ok;
}

std::expected<void, const char *> bootstrap(Connection &device, const std::atomic_bool &cancelled,
                                            const std::function<void(std::string)> &show_code)
{
    const auto &mac = device.mac;
    const json::object request{
        {"version", 2}, {"mac_address", mac}, {"uuid", device.uuid}, {"language", "zh-CN"},
        {"chip_model_name", "esp32s3"}, {"application", {{"name", "watch"}, {"version", esp_app_get_description()->version}}},
        {"board", {{"type", board}, {"name", board}, {"mac", mac}}},
        {"protocol", {{"features", {{"mcp", false}, {"udp_probe", false}, {"aec", false}}}}}
    };
    const auto deadline = esp_timer_get_time() + 300000000;
    while (!cancelled && esp_timer_get_time() < deadline) {
        auto response = post(device, false, json::serialize(request), cancelled);
        boost::system::error_code ec;
        if (!response.status) return std::unexpected("network");
        auto doc = json::parse(response.body, ec);
        if (response.status != 200 || ec || !doc.is_object()) return std::unexpected("configuration");
        auto &config = doc.as_object();
        auto &activation = object(config, "activation");
        if (activation.empty()) {
            device.config = transport_config(config);
            if (device.config.empty()) return std::unexpected("configuration");
            return {};
        }
        auto code = field(activation, "code");
        if (code.empty() || code.size() > 16 || code.find_first_not_of("0123456789") != code.npos)
            return std::unexpected("activation");
        forget_connection();
        if (cancelled) break;
        show_code(code);
        bool bound = false;
        while (!cancelled && esp_timer_get_time() < deadline) {
            for (int i = 0; i < 30 && !cancelled; ++i) vTaskDelay(pdMS_TO_TICKS(100));
            if (cancelled) break;
            if (!wifi_station_online()) return std::unexpected("wifi");
            // Older servers with code-only activation report binding on the next configuration query.
            if (field(activation, "challenge").empty()) break;
            const int status = post(device, true, "{}", cancelled).status;
            if (status == 200) { bound = true; break; }
            if (status != 0 && status != 202) return std::unexpected("activation");
        }
        if (bound) show_code("");
    }
    return std::unexpected("activation");
}
}
