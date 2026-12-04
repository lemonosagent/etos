#include "config_portal.hpp"
#include "app_config.hpp"
#include "app_failure.hpp"
#include "web_app_install.hpp"
#include "watch_weather.hpp"
#include "worker_task.hpp"
#include "brookesia/system_core/system.hpp"
#include "esp_random.h"
#include "esp_littlefs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_timer.h"
#include <algorithm>
#include <cstdio>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <string_view>
#include <vector>

extern const unsigned char config_html_start[] asm("_binary_config_html_start");
extern const unsigned char config_html_end[] asm("_binary_config_html_end");

namespace watch::config_portal {
namespace {
namespace json = boost::json;
namespace core = esp_brookesia::system::core;
struct PortalContext {
    core::System *system;
    const std::atomic_bool *stopping;
};
PortalContext portal;
std::mutex portal_mutex;
std::string pin;
unsigned failures;
struct WeatherTest {
    std::string id;
    std::string region;
    std::string host;
    std::string key;
    std::optional<std::expected<json::object, std::string>> result;
};
std::shared_ptr<WeatherTest> weather_test;
struct InstallJob {
    char id[9];
    core::System *system;
    bool replace;
    std::optional<std::expected<json::object, std::string>> result;
};
std::optional<InstallJob> install_job;
constexpr unsigned max_failures = 8;

esp_err_t json_response(httpd_req_t *r, const char *status, std::string_view body)
{
    httpd_resp_set_status(r, status);
    httpd_resp_set_type(r, "application/json");
    httpd_resp_set_hdr(r, "Cache-Control", "no-store");
    return httpd_resp_send(r, body.data(), body.size());
}

esp_err_t response(httpd_req_t *r, const char *status, const json::object &value)
{
    return json_response(r, status, json::serialize(value));
}

esp_err_t install_unavailable(httpd_req_t *r)
{
    return json_response(r, "503 Service Unavailable",
        R"({"error":"内存不足，请关闭其它应用后重试"})");
}

esp_err_t pending_response(httpd_req_t *r, const char *id)
{
    char body[40];
    std::snprintf(body, sizeof body, R"({"pending":true,"id":"%.8s"})", id);
    return json_response(r, "202 Accepted", body);
}

bool authorized(httpd_req_t *r)
{
    std::lock_guard lock(portal_mutex);
    char input[5]{};
    if (pin.empty() || failures >= max_failures ||
            httpd_req_get_hdr_value_str(r, "X-Watch-Code", input, sizeof(input)) != ESP_OK)
        return false;
    if (pin == input) return true;
    ++failures;
    return false;
}
const char *weather_error_zh(std::string_view code)
{
    if (code == "settings") return "请先完整填写 Token、API Host 和城市";
    if (code == "host") return "API Host 域名无效（需为 *.qweatherapi.com 或 *.qweather.com）";
    if (code == "auth") return "API Key（Token）无效或无权限，请检查后重试";
    if (code == "quota") return "API 额度已用尽或订阅过期";
    if (code == "no_data") return "未找到该城市或无天气数据，请尝试输入城市名/拼音/LocationID";
    if (code == "limit") return "请求过于频繁，请稍后再试";
    if (code == "network") return "网络请求失败，请检查手表 Wi-Fi 及 API Host 是否可达";
    if (code == "memory") return "内存不足，请稍后重试";
    if (code == "response") return "和风天气返回数据异常，请核对 API Host 是否与控制台一致";
    return "和风天气接口测试失败";
}

bool read_json_body(httpd_req_t *r, json::value &out)
{
    if (!r->content_len) {
        response(r, "400 Bad Request", {{"error","请求内容为空"}});
        return false;
    }
    if (r->content_len > 4096) {
        response(r, "413 Content Too Large", {{"error","内容过长"}});
        return false;
    }
    std::string body(r->content_len, '\0');
    size_t at = 0;
    const int64_t deadline = esp_timer_get_time() + 5000000;
    while (at < body.size() && !portal.stopping->load() && esp_timer_get_time() < deadline) {
        int n = httpd_req_recv(r, body.data()+at, body.size()-at);
        if (n == HTTPD_SOCK_ERR_TIMEOUT) continue;
        if (n <= 0) break;
        at += n;
    }
    if (at != body.size()) {
        response(r, "408 Request Timeout", {{"error","未收到完整请求"}});
        return false;
    }
    boost::system::error_code ec;
    out = json::parse(body, ec);
    if (ec || !out.is_object()) {
        response(r, "400 Bad Request", {{"error","请求格式无效"}});
        return false;
    }
    return true;
}

std::string string_field(const json::object &values, const char *name)
{
    const auto *value = values.if_contains(name);
    return value && value->is_string() ? std::string(value->as_string()) : std::string{};
}

esp_err_t api_weather_test(httpd_req_t *r) try
{
    if (!authorized(r)) {
        response(r, "403 Forbidden", {{"error", "配对码无效或尝试次数已达上限"}});
        return ESP_FAIL;
    }
    if (r->method == HTTP_GET) {
        char query[32]{}, id[12]{};
        if (httpd_req_get_url_query_str(r, query, sizeof(query)) != ESP_OK ||
                httpd_query_key_value(query, "id", id, sizeof(id)) != ESP_OK) {
            return response(r, "400 Bad Request", {{"error", "缺少测试编号"}});
        }
        std::optional<std::expected<json::object, std::string>> result;
        bool found = false;
        {
            std::lock_guard lock(portal_mutex);
            found = weather_test && weather_test->id == id;
            if (found) result = weather_test->result;
        }
        if (!found) return response(r, "404 Not Found", {{"error", "测试已结束，请重新测试"}});
        if (!result) return pending_response(r, id);
        if (!*result) {
            const auto &error = result->error();
            return response(r, "400 Bad Request", {{"ok", false}, {"code", error}, {"error", weather_error_zh(error)}});
        }
        auto out = std::move(**result);
        out["ok"] = true;
        return response(r, "200 OK", out);
    }

    json::value data;
    if (!read_json_body(r, data)) return ESP_FAIL;
    const auto &values = data.as_object();
    auto job = std::make_shared<WeatherTest>();
    job->key = string_field(values, "api_key");
    job->host = string_field(values, "api_host");
    job->region = string_field(values, "region");
    if (job->key.empty()) {
        if (auto saved = app_config::read("watch.app.weather", "api_key")) job->key = std::move(*saved);
    }
    char id[9]{};
    std::snprintf(id, sizeof(id), "%08lx", static_cast<unsigned long>(esp_random()));
    job->id = id;
    if (worker_task_pending(WorkerTask::WeatherTest)) {
        return response(r, "409 Conflict", {{"error", "已有天气测试在运行"}});
    }
    auto *argument = new (std::nothrow) std::shared_ptr<WeatherTest>(job);
    if (!argument) {
        return json_response(r, "503 Service Unavailable", R"({"error":"内存不足，请重试"})");
    }
    std::unique_lock lock(portal_mutex);
    if (!start_worker_task(WorkerTask::WeatherTest, "weather_test", 16384, 4, [](void *arg) {
            std::unique_ptr<std::shared_ptr<WeatherTest>> owner(static_cast<std::shared_ptr<WeatherTest> *>(arg));
            auto &current = **owner;
            auto result = run_app_operation([&] {
                return weather::test_config(current.region, current.host, current.key, true);
            });
            if (!result && result.error() == app_memory_error) result = std::unexpected("memory");
            std::lock_guard lock(portal_mutex);
            current.key.clear();
            if (*owner == weather_test) current.result = std::move(result);
        }, argument)) {
        lock.unlock();
        delete argument;
        return json_response(r, "503 Service Unavailable", R"({"error":"内存不足，请重试"})");
    }
    weather_test = job;
    lock.unlock();
    return pending_response(r, job->id.c_str());
} catch (const std::bad_alloc &) {
    return json_response(r, "503 Service Unavailable", R"({"error":"内存不足，请重试"})");
}

json::object app_summary(const core::AppManifest &app)
{
    return {{"id", app.id}, {"name", core::resolve_app_display_name(app, "zh-CN")}, {"version", app.version}};
}

esp_err_t install_status(httpd_req_t *r) try
{
    char query[32]{}, id[12]{};
    if (httpd_req_get_url_query_str(r, query, sizeof(query)) != ESP_OK ||
            httpd_query_key_value(query, "id", id, sizeof(id)) != ESP_OK) {
        return response(r, "400 Bad Request", {{"error", "缺少安装编号"}});
    }
    std::optional<std::expected<json::object, std::string>> result;
    bool found;
    {
        std::lock_guard lock(portal_mutex);
        found = install_job && std::string_view(install_job->id) == id;
        if (found) result = install_job->result;
    }
    if (!found) return response(r, "404 Not Found", {{"error", "安装记录已失效，请查看已安装应用"}});
    if (!result) return pending_response(r, id);
    if (!*result) {
        if (result->error() == app_memory_error) return install_unavailable(r);
        return response(r, "422 Unprocessable Content", {{"error", result->error()}});
    }
    return response(r, "200 OK", std::move(**result));
} catch (const std::bad_alloc &) {
    return install_unavailable(r);
}

void install_package(void *arg)
{
    {
        auto &job = *static_cast<InstallJob *>(arg);
        std::expected<json::object, std::string> result;
        try {
            auto installed = job.system->install_runtime_app_package(web_app_install::staging_file, job.replace);
            if (!installed) {
                result = std::unexpected(std::move(installed.error()));
            } else if (auto app = job.system->get_app(*installed)) {
                result = json::object{{"ok", true}, {"app", app_summary(app->manifest)}};
            } else {
                result = json::object{{"ok", true}};
            }
        } catch (const std::bad_alloc &) {
            result = std::unexpected(app_memory_error);
        } catch (...) {
            result = std::unexpected("Install failed");
        }
        std::remove(web_app_install::staging_file);
        std::lock_guard lock(portal_mutex);
        job.result = std::move(result);
    }
    vTaskDelete(nullptr);
}

esp_err_t api_install(httpd_req_t *r) try
{
    if (!authorized(r)) {
        response(r, "403 Forbidden", {{"error", "配对码无效或尝试次数已达上限"}});
        return ESP_FAIL;
    }
    if (r->method == HTTP_GET) return install_status(r);

    auto reject = [&](const char *status, const char *error) {
        response(r, status, {{"error", error}});
        return ESP_FAIL;
    };
    if (!r->content_len || r->content_len > web_app_install::max_upload_bytes) {
        return reject("413 Content Too Large", "安装包大小须在 1 字节至 512 KiB 之间");
    }
    bool busy;
    {
        std::lock_guard lock(portal_mutex);
        busy = install_job && !install_job->result;
    }
    if (busy) return reject("409 Conflict", "已有安装正在进行");

    char replace[2]{};
    const bool replace_existing = httpd_req_get_hdr_value_str(r, "X-Replace-App", replace, sizeof(replace)) == ESP_OK &&
                                  replace[0] == '1';
    size_t total = 0, used = 0;
    if (esp_littlefs_info("littlefs_data", &total, &used) != ESP_OK || used > total ||
            r->content_len > total - used) {
        return reject("507 Insufficient Storage", "手表存储空间不足");
    }

    // Only the HTTP server receives uploads. The worker owns the staging file until
    // it removes it and publishes a result, even if the portal closes meanwhile.
    FILE *file = std::fopen(web_app_install::staging_file, "wb");
    if (!file) return reject("507 Insufficient Storage", "无法创建临时安装文件");
    char buffer[2048];
    size_t remaining = r->content_len;
    const int64_t deadline = esp_timer_get_time() + 30000000;
    bool write_failed = false;
    while (remaining && !portal.stopping->load() && esp_timer_get_time() < deadline) {
        const int received = httpd_req_recv(r, buffer, std::min(remaining, sizeof(buffer)));
        if (received == HTTPD_SOCK_ERR_TIMEOUT) continue;
        if (received <= 0) break;
        if (std::fwrite(buffer, 1, received, file) != static_cast<size_t>(received)) {
            write_failed = true;
            break;
        }
        remaining -= received;
    }
    if (std::fclose(file) != 0) write_failed = true;
    if (write_failed || remaining || portal.stopping->load()) {
        std::remove(web_app_install::staging_file);
        if (write_failed) return reject("507 Insufficient Storage", "写入安装文件失败，请检查剩余空间");
        return reject("408 Request Timeout", "安装包上传中断，请重试");
    }

    InstallJob job{{}, portal.system, replace_existing, {}};
    std::snprintf(job.id, sizeof job.id, "%08lx", static_cast<unsigned long>(esp_random()));
    InstallJob *pending;
    {
        std::lock_guard lock(portal_mutex);
        // The worker owns the single preallocated record until it publishes a result.
        pending = &install_job.emplace(job);
    }
    // The installer writes flash and must run with an internal task stack.
    if (xTaskCreate(install_package, "app_install", 16384, pending, 4, nullptr) != pdPASS) {
        std::remove(web_app_install::staging_file);
        {
            std::lock_guard lock(portal_mutex);
            install_job.reset();
        }
        return install_unavailable(r);
    }
    return pending_response(r, job.id);
} catch (...) {
    (void)install_unavailable(r);
    return ESP_FAIL;
}

esp_err_t api(httpd_req_t *r) try
{
    if (!authorized(r)) {
        response(r, "403 Forbidden", {{"error", "配对码无效或尝试次数已达上限"}});
        return ESP_FAIL;
    }
    if (r->method == HTTP_GET) {
        json::array installed;
        std::vector<std::string_view> ids;
        const auto apps = portal.system->list_apps();
        for (const auto &app : apps) {
            if (!app.manifest.visible) continue;
            installed.push_back(app_summary(app.manifest));
            ids.push_back(app.manifest.id);
        }
        return response(r, "200 OK", {{"apps", app_config::catalog(ids)}, {"installed", std::move(installed)}});
    }
    json::value data;
    if (!read_json_body(r, data)) return ESP_FAIL;
    auto &o = data.as_object();
    auto a = o.if_contains("app");
    if (a && a->is_string()) {
        const std::string_view id = a->as_string();
        if (std::ranges::none_of(portal.system->list_apps(), [id](const auto &app) {
                return app.manifest.visible && app.manifest.id == id;
            })) {
            return response(r, "404 Not Found", {{"error", "应用未安装或不可配置"}});
        }
        if (auto *fields = o.if_contains("fields"); fields && fields->is_object()) {
            auto saved = app_config::write_fields(id, fields->as_object());
            if (!saved) return response(r, "400 Bad Request", {{"error",saved.error()}});
            return response(r, "200 OK", {{"ok",true}});
        }
        auto k = o.if_contains("key"), v = o.if_contains("value");
        if (k && v && k->is_string() && v->is_string()) {
            auto saved = app_config::write(id, k->as_string(), v->as_string());
            if (saved) return response(r, "200 OK", {{"ok",true}});
            return response(r, "400 Bad Request", {{"error",saved.error()}});
        }
    }
    return response(r, "400 Bad Request", {{"error","请求格式无效"}});
} catch (...) {
    (void)json_response(r, "503 Service Unavailable", R"({"error":"内存不足，请重试"})");
    return ESP_FAIL;
}
}

esp_err_t register_routes(httpd_handle_t server, core::System &system, const std::atomic_bool &stopping)
{
    char code[5];
    snprintf(code, sizeof(code), "%04lu", static_cast<unsigned long>(esp_random() % 10000));
    {
        std::lock_guard lock(portal_mutex);
        pin = code;
        failures = 0;
        weather_test.reset();
        if (!install_job || install_job->result) std::remove(web_app_install::staging_file);
    }
    portal = {&system, &stopping};

    const httpd_uri_t routes[] = {
        {.uri="/", .method=HTTP_GET, .handler=[](httpd_req_t *r) {
            httpd_resp_set_type(r, "text/html; charset=utf-8");
            httpd_resp_set_hdr(r, "Cache-Control", "no-store");
            httpd_resp_set_hdr(r, "X-Frame-Options", "DENY");
            return httpd_resp_send(r, reinterpret_cast<const char *>(config_html_start), config_html_end-config_html_start);
        }, .user_ctx=nullptr},
        {.uri="/api/settings", .method=HTTP_GET, .handler=api, .user_ctx=nullptr},
        {.uri="/api/settings", .method=HTTP_POST, .handler=api, .user_ctx=nullptr},
        {.uri="/api/weather/test", .method=HTTP_GET, .handler=api_weather_test, .user_ctx=nullptr},
        {.uri="/api/weather/test", .method=HTTP_POST, .handler=api_weather_test, .user_ctx=nullptr},
        {.uri="/api/install", .method=HTTP_GET, .handler=api_install, .user_ctx=nullptr},
        {.uri="/api/install", .method=HTTP_POST, .handler=api_install, .user_ctx=nullptr},
    };
    for (const auto &route : routes) if (httpd_register_uri_handler(server, &route) != ESP_OK) return ESP_FAIL;
    return ESP_OK;
}
void close()
{
    std::lock_guard lock(portal_mutex);
    pin.clear();
    weather_test.reset();
}

std::string code()
{
    std::lock_guard lock(portal_mutex);
    return pin;
}

bool install_running()
{
    std::lock_guard lock(portal_mutex);
    return install_job && !install_job->result;
}
}
