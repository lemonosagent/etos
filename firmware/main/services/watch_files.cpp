#include "watch_files.hpp"
#include "utf8_text.hpp"
#include "app_storage.hpp"
#include "app_config.hpp"
#include "config_portal.hpp"
#include "settings.hpp"
#include "brookesia/system_core/system.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <condition_variable>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

#include "boost/json.hpp"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_littlefs.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

extern const unsigned char files_html_start[] asm("_binary_files_html_start");
extern const unsigned char files_html_end[] asm("_binary_files_html_end");

namespace watch {
namespace service = esp_brookesia::service;
using ValueType = service::FunctionValueType;

namespace {

constexpr char TAG[] = "WatchFiles";
constexpr char MOUNT_ROOT[] = "/littlefs";
// The synchronous HTTP server has one upload writer. Keep its staging file on
// the same LittleFS volume and outside every user-addressable path.
constexpr char UPLOAD_STAGE[] = "/littlefs/.etos-http-upload.tmp";
constexpr uint16_t HTTP_PORT = 80;
constexpr std::array<const char *, 3> DEFAULT_DIRS{
    "pictures", "documents", "music"
};

std::mutex g_fs_mutex;
std::mutex g_http_mutex;
std::atomic<bool> g_http_stopping{false};
std::condition_variable g_http_stopped;
httpd_handle_t g_httpd = nullptr;
bool g_config_mode = false; // Protected by g_http_mutex.
std::string g_transfer_owner;
std::array<char, 7> g_transfer_pin{};
std::array<char, 33> g_transfer_token{};
int64_t g_pair_retry_at = 0; // Used by the HTTP task during a transfer session.
std::atomic<uint32_t> g_uploaded_count{0};
std::string g_last_uploaded;
std::atomic<int> g_transfer_stack_margin{-1};
struct SampleTransferStack {
    ~SampleTransferStack()
    {
        g_transfer_stack_margin.store(static_cast<int>(uxTaskGetStackHighWaterMark(nullptr)));
    }
};
bool g_seeded_defaults = false;

std::string to_lower(std::string_view s)
{
    std::string out(s);
    for (char &c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

bool is_protected_top_segment(std::string_view seg)
{
    const std::string lower = to_lower(seg);
    return lower == "apps" || lower == "system";
}

bool is_default_root_dir(std::string_view rel)
{
    const std::string lower = to_lower(rel);
    for (const char *d : DEFAULT_DIRS) {
        if (lower == d) {
            return true;
        }
    }
    return false;
}

bool normalize_rel_path(std::string_view raw, bool allow_empty, std::string &out_rel)
{
    out_rel.clear();
    std::vector<std::string> segments;
    size_t i = 0;
    while (i < raw.size()) {
        while (i < raw.size() && (raw[i] == '/' || raw[i] == ' ')) {
            ++i;
        }
        if (i >= raw.size()) {
            break;
        }
        size_t j = i;
        while (j < raw.size() && raw[j] != '/') {
            const unsigned char ch = static_cast<unsigned char>(raw[j]);
            if (ch < 0x20 || ch == '\\') {
                return false;
            }
            ++j;
        }
        std::string seg(raw.substr(i, j - i));
        while (!seg.empty() && seg.back() == ' ') {
            seg.pop_back();
        }
        if (seg.empty() || seg == "." || seg == ".." || seg.front() == '.') {
            return false;
        }
        segments.push_back(std::move(seg));
        i = j;
    }

    if (segments.empty()) {
        return allow_empty;
    }
    if (is_protected_top_segment(segments.front())) {
        return false;
    }
    for (size_t k = 0; k < segments.size(); ++k) {
        if (k > 0) {
            out_rel.push_back('/');
        }
        out_rel += segments[k];
    }
    return true;
}

std::string to_fs_path(std::string_view rel)
{
    if (rel.empty()) {
        return std::string(MOUNT_ROOT);
    }
    return std::string(MOUNT_ROOT) + "/" + std::string(rel);
}

std::string parent_rel_path(std::string_view rel)
{
    const auto pos = rel.find_last_of('/');
    if (pos == std::string_view::npos) {
        return {};
    }
    return std::string(rel.substr(0, pos));
}

std::string base_name(std::string_view rel)
{
    const auto pos = rel.find_last_of('/');
    if (pos == std::string_view::npos) {
        return std::string(rel);
    }
    return std::string(rel.substr(pos + 1));
}

const char *classify_file_kind(std::string_view name)
{
    const auto dot = name.find_last_of('.');
    if (dot == std::string_view::npos) {
        return "file";
    }
    const std::string ext = to_lower(name.substr(dot));
    if (ext == ".wav" || ext == ".mp3" || ext == ".ogg" || ext == ".flac" || ext == ".m4a" || ext == ".aac") {
        return "audio";
    }
    if (ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".bmp" || ext == ".gif" ||
            ext == ".webp" || ext == ".qoi") {
        return "image";
    }
    if (ext == ".txt" || ext == ".md" || ext == ".json" || ext == ".csv" || ext == ".log" ||
            ext == ".lua" || ext == ".html" || ext == ".xml" || ext == ".ini" || ext == ".yml" || ext == ".yaml") {
        return "text";
    }
    return "file";
}

const char *guess_mime_type(std::string_view name)
{
    const auto dot = name.find_last_of('.');
    if (dot == std::string_view::npos) {
        return "application/octet-stream";
    }
    const std::string ext = to_lower(name.substr(dot));
    if (ext == ".wav") return "audio/wav";
    if (ext == ".mp3") return "audio/mpeg";
    if (ext == ".ogg") return "audio/ogg";
    if (ext == ".png") return "image/png";
    if (ext == ".jpg" || ext == ".jpeg") return "image/jpeg";
    if (ext == ".gif") return "image/gif";
    if (ext == ".webp") return "image/webp";
    if (ext == ".json") return "application/json; charset=utf-8";
    if (ext == ".txt" || ext == ".md" || ext == ".csv" || ext == ".log" || ext == ".lua") {
        return "text/plain; charset=utf-8";
    }
    return "application/octet-stream";
}

bool mkdir_recursive_locked(std::string_view rel)
{
    if (rel.empty()) {
        return true;
    }
    std::string accum = MOUNT_ROOT;
    size_t i = 0;
    while (i < rel.size()) {
        const size_t slash = rel.find('/', i);
        const std::string_view part = (slash == std::string_view::npos)
                                          ? rel.substr(i)
                                          : rel.substr(i, slash - i);
        if (!part.empty()) {
            accum.push_back('/');
            accum.append(part.data(), part.size());
            struct stat st{};
            if (stat(accum.c_str(), &st) != 0) {
                if (mkdir(accum.c_str(), 0755) != 0) {
                    return false;
                }
            } else if (!S_ISDIR(st.st_mode)) {
                return false;
            }
        }
        if (slash == std::string_view::npos) {
            break;
        }
        i = slash + 1;
    }
    return true;
}

bool remove_tree_locked(const std::string &root)
{
    std::string path = root;
    for (;;) {
        struct stat entry{};
        if (stat(path.c_str(), &entry) != 0) return false;
        if (S_ISDIR(entry.st_mode)) {
            DIR *dir = opendir(path.c_str());
            if (!dir) return false;
            std::string child;
            errno = 0;
            while (const auto *item = readdir(dir)) {
                const std::string_view name(item->d_name);
                if (name != "." && name != "..") {
                    child = name;
                    break;
                }
            }
            const int error = errno;
            closedir(dir);
            if (error) return false;
            if (!child.empty()) {
                path += '/';
                path += child;
                continue;
            }
            if (rmdir(path.c_str()) != 0) return false;
        } else if (unlink(path.c_str()) != 0) {
            return false;
        }
        if (path.size() == root.size()) return true;
        path.resize(path.find_last_of('/'));
    }
}

bool dir_is_empty_locked(const std::string &fs_path)
{
    DIR *dir = opendir(fs_path.c_str());
    if (!dir) {
        return true;
    }
    bool empty = true;
    while (const auto *e = readdir(dir)) {
        const std::string_view name(e->d_name);
        if (name != "." && name != "..") {
            empty = false;
            break;
        }
    }
    closedir(dir);
    return empty;
}

void write_seed_wav_locked(const char *fs_path)
{
    FILE *f = fopen(fs_path, "wb");
    if (!f) {
        return;
    }
    constexpr uint32_t sample_rate = 16000;
    constexpr uint32_t num_samples = 12000; // 0.75 s pleasant chime arpeggio
    constexpr uint32_t data_bytes = num_samples * sizeof(int16_t);
    constexpr uint32_t riff_size = 36 + data_bytes;
    constexpr uint16_t audio_fmt = 1;
    constexpr uint16_t channels = 1;
    constexpr uint32_t byte_rate = sample_rate * sizeof(int16_t);
    constexpr uint16_t block_align = sizeof(int16_t);
    constexpr uint16_t bits_per_sample = 16;
    constexpr uint32_t fmt_size = 16;

    fwrite("RIFF", 1, 4, f);
    fwrite(&riff_size, 4, 1, f);
    fwrite("WAVEfmt ", 1, 8, f);
    fwrite(&fmt_size, 4, 1, f);
    fwrite(&audio_fmt, 2, 1, f);
    fwrite(&channels, 2, 1, f);
    fwrite(&sample_rate, 4, 1, f);
    fwrite(&byte_rate, 4, 1, f);
    fwrite(&block_align, 2, 1, f);
    fwrite(&bits_per_sample, 2, 1, f);
    fwrite("data", 1, 4, f);
    fwrite(&data_bytes, 4, 1, f);

    constexpr std::array<float, 3> notes{523.25f, 659.25f, 783.99f}; // C5 - E5 - G5
    int16_t chunk[250];
    uint32_t written = 0;
    float phase = 0.0f;
    while (written < num_samples) {
        const uint32_t n = std::min<uint32_t>(250, num_samples - written);
        for (uint32_t i = 0; i < n; ++i) {
            const uint32_t idx = written + i;
            const size_t note_idx = std::min<size_t>(2, idx / 4000);
            const float local_t = static_cast<float>(idx % 4000) / 4000.0f;
            const float env = (local_t < 0.05f ? (local_t / 0.05f) : std::exp(-3.2f * (local_t - 0.05f)));
            const float dp = 2.0f * 3.14159265f * notes[note_idx] / static_cast<float>(sample_rate);
            chunk[i] = static_cast<int16_t>(std::sin(phase) * env * 12000.0f);
            phase += dp;
            if (phase > 6.2831853f) phase -= 6.2831853f;
        }
        fwrite(chunk, sizeof(int16_t), n, f);
        written += n;
    }
    fclose(f);
}

void ensure_defaults_locked()
{
    if (g_seeded_defaults) {
        return;
    }
    struct stat root_st{};
    if (stat(MOUNT_ROOT, &root_st) != 0 || !S_ISDIR(root_st.st_mode)) {
        return;
    }
    unlink(UPLOAD_STAGE); // Recover a partial upload left by a power loss.
    for (const char *d : DEFAULT_DIRS) {
        mkdir_recursive_locked(d);
    }
    // Clean up legacy empty download/movies folders if unused.
    for (const char *legacy : {"/littlefs/download", "/littlefs/movies"}) {
        if (dir_is_empty_locked(legacy)) {
            rmdir(legacy);
        }
    }
    if (dir_is_empty_locked("/littlefs/documents")) {
        if (FILE *f = fopen("/littlefs/documents/readme.txt", "wb")) {
            constexpr char kReadme[] =
                "ETOS Shared File Storage\n"
                "------------------------\n"
                "System Reserved Roots: /littlefs/{pictures,documents,music}\n"
                "Other watch apps can connect to WatchFiles service to query\n"
                "and resolve shared VFS file paths (/littlefs/...).\n";
            fwrite(kReadme, 1, sizeof(kReadme) - 1, f);
            fclose(f);
        }
    }
    if (dir_is_empty_locked("/littlefs/music")) {
        write_seed_wav_locked("/littlefs/music/etos_chime.wav");
    }
    g_seeded_defaults = true;
}

struct DirEntryItem {
    std::string name;
    std::string rel_path;
    std::string fs_path;
    std::string type; // "dir" | "file"
    std::string kind; // "dir" | "audio" | "image" | "text" | "file"
    uint64_t size = 0;
};

bool list_directory_locked(std::string_view rel_dir, std::string_view kind_filter,
                           std::vector<DirEntryItem> &out_entries)
{
    ensure_defaults_locked();
    out_entries.clear();
    const std::string fs_dir = to_fs_path(rel_dir);
    DIR *dir = opendir(fs_dir.c_str());
    if (!dir) {
        return false;
    }
    while (const auto *entry = readdir(dir)) {
        const std::string_view name(entry->d_name);
        if (name.empty() || name.front() == '.') {
            continue;
        }
        if (rel_dir.empty() && is_protected_top_segment(name)) {
            continue;
        }
        const std::string child_rel = rel_dir.empty()
                                          ? std::string(name)
                                          : (std::string(rel_dir) + "/" + std::string(name));
        const std::string child_fs = to_fs_path(child_rel);
        struct stat st{};
        if (stat(child_fs.c_str(), &st) != 0) {
            continue;
        }
        const bool is_dir = S_ISDIR(st.st_mode);
        const std::string kind = is_dir ? "dir" : classify_file_kind(name);
        if (!kind_filter.empty() && !is_dir && kind != kind_filter) {
            continue;
        }
        out_entries.push_back(DirEntryItem{
            .name = std::string(name),
            .rel_path = child_rel,
            .fs_path = child_fs,
            .type = is_dir ? "dir" : "file",
            .kind = kind,
            .size = is_dir ? 0ULL : static_cast<uint64_t>(st.st_size),
        });
    }
    closedir(dir);

    std::sort(out_entries.begin(), out_entries.end(), [](const DirEntryItem &a, const DirEntryItem &b) {
        if ((a.type == "dir") != (b.type == "dir")) {
            return a.type == "dir";
        }
        return a.name < b.name;
    });
    return true;
}

void get_wifi_network_info(std::string &ip_out, std::string &ssid_out)
{
    ip_out.clear();
    ssid_out.clear();
    wifi_mode_t mode{};
    if (esp_wifi_get_mode(&mode) != ESP_OK) return;
    const bool hotspot = mode == WIFI_MODE_AP;
    auto *netif = esp_netif_get_handle_from_ifkey(hotspot ? "WIFI_AP_DEF" : "WIFI_STA_DEF");
    if (!netif || !esp_netif_is_netif_up(netif)) return;

    if (hotspot) {
        wifi_config_t config{};
        if (esp_wifi_get_config(WIFI_IF_AP, &config) != ESP_OK) return;
        const auto *ssid = reinterpret_cast<const char *>(config.ap.ssid);
        const auto length = config.ap.ssid_len ? std::min<size_t>(config.ap.ssid_len, sizeof(config.ap.ssid)) :
                            strnlen(ssid, sizeof(config.ap.ssid));
        ssid_out.assign(ssid, length);
    } else {
        wifi_ap_record_t ap{};
        if (esp_wifi_sta_get_ap_info(&ap) != ESP_OK) return;
        ssid_out = reinterpret_cast<const char *>(ap.ssid);
    }
    esp_netif_ip_info_t ip_info{};
    char address[IP4ADDR_STRLEN_MAX]{};
    if (esp_netif_get_ip_info(netif, &ip_info) == ESP_OK && ip_info.ip.addr != 0 &&
            esp_ip4addr_ntoa(&ip_info.ip, address, sizeof(address))) {
        ip_out = address;
    }
}

std::string url_decode(std::string_view in)
{
    std::string out;
    out.reserve(in.size());
    for (size_t i = 0; i < in.size(); ++i) {
        if (in[i] == '+' ) {
            out.push_back(' ');
        } else if (in[i] == '%' && i + 2 < in.size()) {
            const auto hex = [](char c) -> int {
                if (c >= '0' && c <= '9') return c - '0';
                if (c >= 'a' && c <= 'f') return c - 'a' + 10;
                if (c >= 'A' && c <= 'F') return c - 'A' + 10;
                return -1;
            };
            const int hi = hex(in[i + 1]);
            const int lo = hex(in[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out.push_back(static_cast<char>((hi << 4) | lo));
                i += 2;
            } else {
                out.push_back(in[i]);
            }
        } else {
            out.push_back(in[i]);
        }
    }
    return out;
}

std::string get_query_param(httpd_req_t *req, const char *key)
{
    const size_t qlen = httpd_req_get_url_query_len(req);
    if (qlen == 0 || qlen > 1024) {
        return {};
    }
    std::string qbuf(qlen + 1, '\0');
    if (httpd_req_get_url_query_str(req, qbuf.data(), qbuf.size()) != ESP_OK) {
        return {};
    }
    char val[512]{};
    if (httpd_query_key_value(qbuf.c_str(), key, val, sizeof(val)) != ESP_OK) {
        return {};
    }
    return url_decode(val);
}

esp_err_t send_json_response(httpd_req_t *req, const boost::json::object &obj, const char *status = "200 OK")
{
    const std::string body = boost::json::serialize(obj);
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, body.c_str(), static_cast<ssize_t>(body.size()));
}

esp_err_t send_json_error(httpd_req_t *req, const boost::json::object &obj, const char *status)
{
    (void)send_json_response(req, obj, status);
    // Returning ESP_FAIL on rejected POSTs closes the socket immediately instead of
    // blocking the single-threaded HTTP server draining an unauthenticated request body.
    return req->method == HTTP_POST ? ESP_FAIL : ESP_OK;
}

esp_err_t send_http_oom(httpd_req_t *req)
{
    httpd_resp_set_status(req, "503 Service Unavailable");
    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    (void)httpd_resp_send(req, R"({"ok":false,"error":"内存不足，请稍后重试"})", HTTPD_RESP_USE_STRLEN);
    return ESP_FAIL;
}

esp_err_t handle_http_pair(httpd_req_t *req) try
{
    const auto now = esp_timer_get_time();
    if (now < g_pair_retry_at) {
        return send_json_error(req, {{"ok", false}}, "429 Too Many Requests");
    }
    std::array<char, 7> pin{};
    if (httpd_req_get_hdr_value_str(req, "X-ETOS-Pair", pin.data(), pin.size()) != ESP_OK ||
            pin != g_transfer_pin) {
        g_pair_retry_at = now + 2'000'000;
        return send_json_error(req, {{"ok", false}}, "401 Unauthorized");
    }
    const std::string cookie = std::string("etos_files=") + g_transfer_token.data() +
                               "; Path=/api; HttpOnly; SameSite=Strict";
    httpd_resp_set_hdr(req, "Set-Cookie", cookie.c_str());
    return send_json_response(req, {{"ok", true}});
} catch (...) {
    return send_http_oom(req);
}

template<esp_err_t (*Handler)(httpd_req_t *)>
esp_err_t paired_file_request(httpd_req_t *req) try
{
    std::array<char, 33> session{};
    size_t length = session.size();
    if (httpd_req_get_cookie_val(req, "etos_files", session.data(), &length) != ESP_OK ||
            session != g_transfer_token) {
        return send_json_error(req, {{"ok", false}, {"error", "请先输入手表配对码"}}, "401 Unauthorized");
    }
    if (req->method == HTTP_POST) {
        char request[2]{};
        if (httpd_req_get_hdr_value_str(req, "X-ETOS-Request", request, sizeof(request)) != ESP_OK ||
                request[0] != '1') {
            return send_json_error(req, {{"ok", false}}, "403 Forbidden");
        }
    }
    return Handler(req);
} catch (...) {
    return send_http_oom(req);
}

esp_err_t handle_http_root(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "X-Frame-Options", "DENY");
    return httpd_resp_send(req, reinterpret_cast<const char *>(files_html_start),
                           files_html_end - files_html_start);
}

// HTTP handlers must not wait for a service worker which may be stopping HTTP.
std::optional<storage::Capacity> http_capacity()
{
    size_t total = 0, used = 0;
    if (esp_littlefs_info("littlefs_data", &total, &used) != ESP_OK || used > total) {
        return std::nullopt;
    }
    return storage::Capacity{total, used, total - used};
}

esp_err_t handle_http_list(httpd_req_t *req)
{
    const std::string raw_path = get_query_param(req, "path");
    std::string rel;
    if (!normalize_rel_path(raw_path, true, rel)) {
        return send_json_response(req, {{"ok", false}, {"error", "非法目录路径"}}, "400 Bad Request");
    }
    std::vector<DirEntryItem> items;
    {
        std::lock_guard lock(g_fs_mutex);
        if (!list_directory_locked(rel, {}, items)) {
            return send_json_response(req, {{"ok", false}, {"error", "目录不存在"}}, "404 Not Found");
        }
    }
    uint64_t total_b = 0, used_b = 0, free_b = 0;
    if (auto cap = http_capacity()) {
        total_b = cap->total_bytes;
        used_b = cap->used_bytes;
        free_b = cap->free_bytes;
    }
    boost::json::array arr;
    for (const auto &it : items) {
        arr.push_back(boost::json::object{
            {"name", it.name},
            {"rel_path", it.rel_path},
            {"fs_path", it.fs_path},
            {"type", it.type},
            {"kind", it.kind},
            {"size", it.size},
        });
    }
    return send_json_response(req, {
        {"ok", true},
        {"path", rel},
        {"fs_path", to_fs_path(rel)},
        {"parent", parent_rel_path(rel)},
        {"total_bytes", total_b},
        {"used_bytes", used_b},
        {"free_bytes", free_b},
        {"entries", std::move(arr)},
    });
}

esp_err_t handle_http_download(httpd_req_t *req)
{
    SampleTransferStack sample_stack;
    const std::string raw_path = get_query_param(req, "path");
    std::string rel;
    if (!normalize_rel_path(raw_path, false, rel)) {
        return send_json_response(req, {{"ok", false}, {"error", "非法文件路径"}}, "400 Bad Request");
    }
    const std::string fs_path = to_fs_path(rel);
    struct stat st{};
    if (stat(fs_path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
        return send_json_response(req, {{"ok", false}, {"error", "文件不存在"}}, "404 Not Found");
    }
    FILE *f = fopen(fs_path.c_str(), "rb");
    if (!f) {
        return send_json_response(req, {{"ok", false}, {"error", "无法打开文件"}}, "500 Internal Server Error");
    }
    const std::string fname = base_name(rel);
    constexpr char hex[] = "0123456789ABCDEF";
    std::string disp = "attachment; filename*=UTF-8''";
    for (unsigned char c : fname) {
        disp.push_back('%');
        disp.push_back(hex[c >> 4]);
        disp.push_back(hex[c & 15]);
    }
    httpd_resp_set_type(req, guess_mime_type(fname));
    httpd_resp_set_hdr(req, "Content-Disposition", disp.c_str());

    std::array<char, 2048> buf{};
    while (true) {
        if (g_http_stopping.load()) {
            fclose(f);
            return ESP_FAIL;
        }
        const size_t n = fread(buf.data(), 1, buf.size(), f);
        if (n > 0) {
            if (httpd_resp_send_chunk(req, buf.data(), static_cast<ssize_t>(n)) != ESP_OK) {
                fclose(f);
                return ESP_FAIL;
            }
        }
        if (n < buf.size()) {
            break;
        }
    }
    fclose(f);
    return httpd_resp_send_chunk(req, nullptr, 0);
}

constexpr size_t MAX_PICTURE_UPLOAD_BYTES = 512 * 1024;
constexpr uint32_t MAX_PICTURE_DIM = 512;

bool is_picture_path(std::string_view rel)
{
    return rel == "pictures" || rel.starts_with("pictures/");
}

bool has_picture_ext(std::string_view rel)
{
    const auto dot = rel.rfind('.');
    if (dot == std::string_view::npos) return false;
    std::string ext(rel.substr(dot));
    for (char &c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return ext == ".jpg" || ext == ".jpeg" || ext == ".png";
}

// Fast header validation so oversized or progressive-JPEG photos are rejected
// cleanly at upload time instead of failing later in the Photos app.
bool validate_uploaded_picture(const char *path, size_t file_size, std::string &err_out)
{
    if (file_size == 0 || file_size > MAX_PICTURE_UPLOAD_BYTES) {
        err_out = "图片体积过大（上限 512 KB），请使用网页圆形裁剪上传";
        return false;
    }
    FILE *f = fopen(path, "rb");
    if (!f) {
        err_out = "无法校验上传的图片";
        return false;
    }
    auto close_f = [&]() {
        if (f) {
            fclose(f);
            f = nullptr;
        }
    };

    uint8_t sig[24]{};
    const size_t n0 = fread(sig, 1, sizeof(sig), f);
    if (n0 < 8) {
        close_f();
        err_out = "图片数据不完整";
        return false;
    }

    // PNG: 8-byte signature + IHDR chunk (width @ 16..19, height @ 20..23)
    static constexpr uint8_t kPngSig[8]{0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};
    if (std::memcmp(sig, kPngSig, 8) == 0) {
        close_f();
        if (n0 < 24 || std::memcmp(sig + 12, "IHDR", 4) != 0) {
            err_out = "PNG 文件头损坏";
            return false;
        }
        const uint32_t w = (uint32_t(sig[16]) << 24) | (uint32_t(sig[17]) << 16) | (uint32_t(sig[18]) << 8) | sig[19];
        const uint32_t h = (uint32_t(sig[20]) << 24) | (uint32_t(sig[21]) << 16) | (uint32_t(sig[22]) << 8) | sig[23];
        if (w == 0 || h == 0 || w > MAX_PICTURE_DIM || h > MAX_PICTURE_DIM ||
                static_cast<uint64_t>(w) * h > static_cast<uint64_t>(MAX_PICTURE_DIM) * MAX_PICTURE_DIM) {
            err_out = "图片分辨率过大（最大 512×512，推荐 466×466），请使用网页圆形裁剪";
            return false;
        }
        return true;
    }

    // JPEG: SOI (FF D8) followed by marker segments until SOF0/SOF1/SOF2
    if (sig[0] == 0xFF && sig[1] == 0xD8) {
        if (fseek(f, 2, SEEK_SET) != 0) {
            close_f();
            err_out = "无法读取 JPEG 头";
            return false;
        }
        int c = 0;
        while ((c = fgetc(f)) != EOF) {
            if (c != 0xFF) continue;
            do {
                c = fgetc(f);
            } while (c == 0xFF);
            if (c == EOF) break;
            if (c == 0xD9 || c == 0xDA) break; // EOI or SOS before SOF
            if (c == 0x01 || (c >= 0xD0 && c <= 0xD7)) continue; // standalone markers
            const int hi = fgetc(f);
            const int lo = fgetc(f);
            if (hi == EOF || lo == EOF) break;
            const uint16_t seg_len = static_cast<uint16_t>((hi << 8) | lo);
            if (seg_len < 2) break;
            if (c == 0xC2 || c == 0xC6 || c == 0xCA || c == 0xCE) {
                close_f();
                err_out = "不支持渐进式 JPEG（手表无法解码），请使用网页圆形裁剪上传";
                return false;
            }
            if (c == 0xC0 || c == 0xC1) {
                uint8_t sof[5]{};
                const bool ok_read = (seg_len >= 7 && fread(sof, 1, 5, f) == 5);
                close_f();
                if (!ok_read) {
                    err_out = "JPEG 分辨率信息损坏";
                    return false;
                }
                const uint32_t h = (uint32_t(sof[1]) << 8) | sof[2];
                const uint32_t w = (uint32_t(sof[3]) << 8) | sof[4];
                if (w == 0 || h == 0 || w > MAX_PICTURE_DIM || h > MAX_PICTURE_DIM ||
                        static_cast<uint64_t>(w) * h > static_cast<uint64_t>(MAX_PICTURE_DIM) * MAX_PICTURE_DIM) {
                    err_out = "图片分辨率过大（最大 512×512，推荐 466×466），请使用网页圆形裁剪";
                    return false;
                }
                return true;
            }
            if (fseek(f, static_cast<long>(seg_len - 2), SEEK_CUR) != 0) break;
        }
        close_f();
        err_out = "无效或不受支持的 JPEG 图片，请使用网页圆形裁剪上传";
        return false;
    }

    close_f();
    err_out = "仅支持 466×466 以内的标准 JPG / PNG 图片";
    return false;
}

esp_err_t handle_http_upload(httpd_req_t *req)
{
    SampleTransferStack sample_stack;
    const std::string raw_path = get_query_param(req, "path");
    std::string rel;
    if (!normalize_rel_path(raw_path, false, rel)) {
        return send_json_error(req, {{"ok", false}, {"error", "非法上传路径（禁止写入系统目录）"}}, "400 Bad Request");
    }
    if (httpd_req_get_hdr_value_len(req, "Transfer-Encoding") > 0) {
        return send_json_error(req, {{"ok", false}, {"error", "不支持分块传输，请携带 Content-Length"}}, "411 Length Required");
    }
    constexpr size_t MAX_GENERAL_UPLOAD_BYTES = 16 * 1024 * 1024;
    const bool pic_upload = is_picture_path(rel);
    if (pic_upload) {
        if (!has_picture_ext(rel)) {
            return send_json_error(req, {{"ok", false}, {"error", "pictures 目录仅支持 JPG / PNG 图片"}}, "400 Bad Request");
        }
        if (req->content_len == 0 || req->content_len > MAX_PICTURE_UPLOAD_BYTES) {
            return send_json_error(req, {{"ok", false}, {"error", "图片体积超过 512 KB 上限，请使用网页圆形裁剪后上传"}}, "413 Payload Too Large");
        }
    } else if (req->content_len > MAX_GENERAL_UPLOAD_BYTES) {
        return send_json_error(req, {{"ok", false}, {"error", "文件体积超过上限"}}, "413 Payload Too Large");
    }
    if (auto cap = http_capacity()) {
        if (req->content_len > 0 && static_cast<uint64_t>(req->content_len) + 8192ULL > cap->free_bytes) {
            return send_json_error(req, {{"ok", false}, {"error", "手表存储空间不足"}}, "507 Insufficient Storage");
        }
    }
    const bool create_only = get_query_param(req, "new") == "1";
    const std::string parent = parent_rel_path(rel);
    const std::string fs_path = to_fs_path(rel);
    {
        std::lock_guard lock(g_fs_mutex);
        ensure_defaults_locked();
        if (!parent.empty() && !mkdir_recursive_locked(parent)) {
            return send_json_error(req, {{"ok", false}, {"error", "无法创建父目录"}}, "500 Internal Server Error");
        }
    }

    FILE *f = fopen(UPLOAD_STAGE, "wb");
    if (!f) {
        return send_json_error(req, {{"ok", false}, {"error", "无法创建临时文件"}}, "500 Internal Server Error");
    }
    std::array<char, 2048> buf{};
    size_t total_written = 0;
    const int64_t start_time = esp_timer_get_time();
    const int64_t max_deadline = start_time + 300'000'000;
    int64_t last_progress = start_time;
    bool write_ok = true;
    while (total_written < req->content_len && !g_http_stopping.load() && esp_timer_get_time() < max_deadline) {
        const size_t chunk = std::min(buf.size(), req->content_len - total_written);
        const int n = httpd_req_recv(req, buf.data(), chunk);
        if (n == HTTPD_SOCK_ERR_TIMEOUT && esp_timer_get_time() - last_progress < 15'000'000) {
            continue;
        }
        if (n <= 0) {
            break;
        }
        if (fwrite(buf.data(), 1, n, f) != static_cast<size_t>(n)) {
            write_ok = false;
            break;
        }
        total_written += n;
        last_progress = esp_timer_get_time();
    }
    if (write_ok && total_written == req->content_len && !g_http_stopping.load()) {
        write_ok = fflush(f) == 0 && fsync(fileno(f)) == 0;
    }
    if (fclose(f) != 0) {
        write_ok = false;
    }

    if (write_ok && total_written == req->content_len && !g_http_stopping.load() && pic_upload) {
        std::string pic_err;
        if (!validate_uploaded_picture(UPLOAD_STAGE, total_written, pic_err)) {
            unlink(UPLOAD_STAGE);
            return send_json_response(req, {{"ok", false}, {"error", pic_err}}, "400 Bad Request");
        }
    }

    // Serialize the commit with stop and local file operations. Do not hold
    // either mutex during socket I/O or while joining the HTTP server.
    int commit_error = 0;
    bool cancelled;
    {
        std::scoped_lock lock(g_http_mutex, g_fs_mutex);
        cancelled = g_http_stopping.load() || total_written != req->content_len;
        if (write_ok && !cancelled) {
            struct stat existing{};
            if (create_only && stat(fs_path.c_str(), &existing) == 0) {
                commit_error = EEXIST;
            } else if (create_only && errno != ENOENT) {
                commit_error = errno;
            } else if (rename(UPLOAD_STAGE, fs_path.c_str()) == 0) {
                ++g_uploaded_count;
                g_last_uploaded = rel;
            } else {
                commit_error = errno;
            }
        }
    }
    if (!write_ok || cancelled || commit_error) {
        unlink(UPLOAD_STAGE);
        if (commit_error == EEXIST) {
            return send_json_response(req, {{"ok", false}, {"error", "同名照片已存在，请重新导入"}}, "409 Conflict");
        }
        if (commit_error == EBUSY) {
            return send_json_response(req, {{"ok", false}, {"error", "文件正在使用"}}, "409 Conflict");
        }
        if (!write_ok || commit_error) {
            return send_json_error(req, {{"ok", false}, {"error", "文件保存失败"}}, "500 Internal Server Error");
        }
        return ESP_FAIL;
    }
    if (pic_upload) {
        watch::bump_standby_photo_revision();
    }
    ESP_LOGI(TAG, "HTTP uploaded %s (%u bytes)", fs_path.c_str(), static_cast<unsigned>(total_written));
    return send_json_response(req, {
        {"ok", true},
        {"path", rel},
        {"fs_path", fs_path},
        {"size", static_cast<uint64_t>(total_written)},
    });
}

esp_err_t handle_http_mkdir(httpd_req_t *req)
{
    const std::string raw_path = get_query_param(req, "path");
    std::string rel;
    if (!normalize_rel_path(raw_path, false, rel)) {
        return send_json_error(req, {{"ok", false}, {"error", "非法文件夹名称"}}, "400 Bad Request");
    }
    bool ok = false;
    {
        std::lock_guard lock(g_fs_mutex);
        ensure_defaults_locked();
        ok = mkdir_recursive_locked(rel);
    }
    if (!ok) {
        return send_json_error(req, {{"ok", false}, {"error", "创建文件夹失败"}}, "500 Internal Server Error");
    }
    return send_json_response(req, {{"ok", true}, {"path", rel}, {"fs_path", to_fs_path(rel)}});
}

esp_err_t handle_http_delete(httpd_req_t *req)
{
    const std::string raw_path = get_query_param(req, "path");
    std::string rel;
    if (!normalize_rel_path(raw_path, false, rel)) {
        return send_json_error(req, {{"ok", false}, {"error", "非法删除路径"}}, "400 Bad Request");
    }
    if (is_default_root_dir(rel)) {
        return send_json_error(req, {{"ok", false}, {"error", "系统默认共享根目录不可直接删除"}}, "400 Bad Request");
    }
    bool ok = false;
    {
        std::lock_guard lock(g_fs_mutex);
        ok = remove_tree_locked(to_fs_path(rel));
    }
    if (!ok) {
        return send_json_error(req, {{"ok", false}, {"error", "删除失败或目标不存在"}}, "404 Not Found");
    }
    if (is_picture_path(rel)) {
        watch::bump_standby_photo_revision();
    }
    return send_json_response(req, {{"ok", true}, {"path", rel}});
}

bool stop_http_server(std::unique_lock<std::mutex> &lock)
{
    if (g_http_stopping.load()) {
        g_http_stopped.wait(lock, [] { return !g_http_stopping.load(); });
        return !g_httpd;
    }
    if (!g_httpd) {
        return true;
    }
    const auto server = g_httpd;
    g_http_stopping.store(true);
    lock.unlock();
    const auto result = httpd_stop(server);
    lock.lock();
    if (result == ESP_OK) {
        if (g_config_mode) config_portal::close();
        g_httpd = nullptr;
        g_transfer_owner.clear();
    }
    g_http_stopping.store(false);
    g_http_stopped.notify_all();
    return result == ESP_OK;
}

bool start_http_server(std::unique_lock<std::mutex> &lock, bool config_mode,
                       esp_brookesia::system::core::System &system)
{
    if (g_httpd) {
        return g_config_mode == config_mode;
    }
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    g_transfer_stack_margin.store(-1);
    config.server_port = HTTP_PORT;
    config.stack_size = config_mode ? 14336 : 8192;
    config.max_uri_handlers = 8;
    config.max_open_sockets = 4;
    config.lru_purge_enable = true;
    config.recv_wait_timeout = config_mode ? 2 : 1;
    config.send_wait_timeout = config_mode ? 10 : 3;

    g_config_mode = config_mode;
    const auto result = httpd_start(&g_httpd, &config);
    if (result != ESP_OK) {
        g_httpd = nullptr;
        return false;
    }
    if (config_mode) {
        if (config_portal::register_routes(g_httpd, system, g_http_stopping) == ESP_OK) return true;
        stop_http_server(lock);
        return false;
    }
    std::snprintf(g_transfer_pin.data(), g_transfer_pin.size(), "%06lu",
                  static_cast<unsigned long>(esp_random() % 1000000));
    std::array<uint8_t, 16> token{};
    esp_fill_random(token.data(), token.size());
    constexpr char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < token.size(); ++i) {
        g_transfer_token[2 * i] = hex[token[i] >> 4];
        g_transfer_token[2 * i + 1] = hex[token[i] & 15];
    }
    g_pair_retry_at = 0;
    const httpd_uri_t routes[] = {
        {.uri = "/api/pair",     .method = HTTP_POST, .handler = handle_http_pair,     .user_ctx = nullptr},
        {.uri = "/",             .method = HTTP_GET,  .handler = handle_http_root,     .user_ctx = nullptr},
        {.uri = "/api/list",     .method = HTTP_GET,  .handler = paired_file_request<handle_http_list>,     .user_ctx = nullptr},
        {.uri = "/api/download", .method = HTTP_GET,  .handler = paired_file_request<handle_http_download>, .user_ctx = nullptr},
        {.uri = "/api/upload",   .method = HTTP_POST, .handler = paired_file_request<handle_http_upload>,   .user_ctx = nullptr},
        {.uri = "/api/mkdir",    .method = HTTP_POST, .handler = paired_file_request<handle_http_mkdir>,    .user_ctx = nullptr},
        {.uri = "/api/delete",   .method = HTTP_POST, .handler = paired_file_request<handle_http_delete>,   .user_ctx = nullptr},
    };
    for (const auto &r : routes) {
        if (httpd_register_uri_handler(g_httpd, &r) != ESP_OK) {
            stop_http_server(lock);
            return false;
        }
    }
    ESP_LOGI(TAG, "WatchFiles HTTP server started on port %u", static_cast<unsigned>(HTTP_PORT));
    return true;
}

std::string str_param(const service::FunctionParameterMap &params, const char *name, std::string_view fallback = {})
{
    if (const auto it = params.find(name); it != params.end()) {
        if (const auto *s = std::get_if<std::string>(&it->second)) {
            return *s;
        }
    }
    return std::string(fallback);
}

int int_param(const service::FunctionParameterMap &params, const char *name, int fallback)
{
    if (const auto it = params.find(name); it != params.end()) {
        if (const auto *d = std::get_if<double>(&it->second); d && std::isfinite(*d) && *d >= 0.0 && *d <= 65536.0) {
            return static_cast<int>(std::lround(*d));
        }
    }
    return fallback;
}

} // namespace

WatchFilesService::WatchFilesService(esp_brookesia::system::core::System &system)
    : ServiceBase({
        .name = "WatchFiles",
        .description = "Cross-app shared multi-level file storage (/littlefs) and HTTP browser upload/browse server",
        .version = "1.1.1",
    }), system_(system) {}

WatchFilesService::~WatchFilesService()
{
    std::unique_lock lock(g_http_mutex);
    stop_http_server(lock);
}

void WatchFilesService::on_app_stopped(std::string_view manifest)
{
    std::unique_lock lock(g_http_mutex);
    if ((g_config_mode && manifest == "watch.app.config") ||
            (!g_config_mode && manifest == g_transfer_owner)) {
        stop_http_server(lock);
    }
}

bool WatchFilesService::server_running() const
{
    std::lock_guard lock(g_http_mutex);
    return g_httpd != nullptr;
}

std::vector<service::FunctionSchema> WatchFilesService::get_function_schemas()
{
    return {
        {.name = "List", .description = "List shared directories and files under /littlefs/<Path>",
         .parameters = {{.name = "Path", .type = ValueType::String, .default_value = std::string{""}},
                        {.name = "Kind", .type = ValueType::String, .default_value = std::string{""}}},
         .require_scheduler = false, .return_value = service::FunctionReturnSchema{.type = ValueType::Object}},
        {.name = "Resolve", .description = "Resolve a shared relative path into a VFS path (/littlefs/...) for cross-app access",
         .parameters = {{.name = "Path", .type = ValueType::String, .default_value = std::string{""}}},
         .require_scheduler = false, .return_value = service::FunctionReturnSchema{.type = ValueType::Object}},
        {.name = "ReadText", .description = "Read a UTF-8 text preview from a shared file",
         .parameters = {{.name = "Path", .type = ValueType::String},
                        {.name = "MaxBytes", .type = ValueType::Number, .default_value = 512.0}},
         .require_scheduler = false, .return_value = service::FunctionReturnSchema{.type = ValueType::Object}},
        {.name = "Mkdir", .description = "Create a folder (supports multi-level paths) in shared storage",
         .parameters = {{.name = "Path", .type = ValueType::String}},
         .require_scheduler = false, .return_value = service::FunctionReturnSchema{.type = ValueType::Object}},
        {.name = "Delete", .description = "Delete a file or folder in shared storage",
         .parameters = {{.name = "Path", .type = ValueType::String}},
         .require_scheduler = false, .return_value = service::FunctionReturnSchema{.type = ValueType::Object}},
        {.name = "HttpServerControl", .description = "Start, stop or toggle the HTTP browser file upload/list server",
         .parameters = {{.name = "Action", .type = ValueType::String, .default_value = std::string{"status"}}},
         .require_scheduler = false, .return_value = service::FunctionReturnSchema{.type = ValueType::Object}},
        {.name = "HttpServerStatus", .description = "Read HTTP upload server running state, URL and upload counters",
         .require_scheduler = false, .return_value = service::FunctionReturnSchema{.type = ValueType::Object}},
        {.name = "ConfigPortal", .description = "Control the paired application configuration page",
         .parameters = {{.name = "Action", .type = ValueType::String}},
         .require_scheduler = false, .return_value = service::FunctionReturnSchema{.type = ValueType::Object}},
        {.name = "ReadAppSetting", .description = "Read a declared setting belonging to the calling app",
         .parameters = {{.name = "Key", .type = ValueType::String}},
         .require_scheduler = false, .return_value = service::FunctionReturnSchema{.type = ValueType::String}},
    };
}

WatchFilesService::FunctionHandlerMap WatchFilesService::get_function_handlers()
{
    return {
        [this](Params &&p) { return list_dir(p); },
        [this](Params &&p) { return resolve_path(p); },
        [this](Params &&p) { return read_text(p); },
        [this](Params &&p) { return make_dir(p); },
        [this](Params &&p) { return delete_entry(p); },
        [this](Params &&p) { return http_control(p); },
        [this](Params &&) { return http_status(); },
        [this](Params &&p) { return config_control(p); },
        [this](Params &&p) { return read_setting(p); },
    };
}

WatchFilesService::Result WatchFilesService::list_dir(const Params &params)
{
    const std::string raw_path = str_param(params, "Path");
    const std::string kind_filter = str_param(params, "Kind");
    std::string rel;
    if (!normalize_rel_path(raw_path, true, rel)) {
        return {.error_message = "Invalid or protected shared path"};
    }
    std::vector<DirEntryItem> items;
    {
        std::lock_guard lock(g_fs_mutex);
        if (!list_directory_locked(rel, kind_filter, items)) {
            return {.error_message = "Directory does not exist"};
        }
    }
    uint64_t total_b = 0, used_b = 0, free_b = 0;
    if (auto cap = storage::capacity(MOUNT_ROOT)) {
        total_b = cap->total_bytes;
        used_b = cap->used_bytes;
        free_b = cap->free_bytes;
    }
    boost::json::array arr;
    for (const auto &it : items) {
        arr.push_back(boost::json::object{
            {"name", it.name},
            {"rel_path", it.rel_path},
            {"fs_path", it.fs_path},
            {"type", it.type},
            {"kind", it.kind},
            {"size", it.size},
        });
    }
    return {.success = true, .data = boost::json::object{
        {"path", rel},
        {"fs_path", to_fs_path(rel)},
        {"parent", parent_rel_path(rel)},
        {"total_bytes", total_b},
        {"used_bytes", used_b},
        {"free_bytes", free_b},
        {"entries", std::move(arr)},
    }};
}

WatchFilesService::Result WatchFilesService::resolve_path(const Params &params)
{
    const std::string raw_path = str_param(params, "Path");
    std::string rel;
    if (!normalize_rel_path(raw_path, true, rel)) {
        return {.error_message = "Invalid or protected shared path"};
    }
    {
        std::lock_guard lock(g_fs_mutex);
        ensure_defaults_locked();
    }
    const std::string fs_path = to_fs_path(rel);
    struct stat st{};
    const bool exists = (stat(fs_path.c_str(), &st) == 0);
    const bool is_dir = exists && S_ISDIR(st.st_mode);
    const std::string name = base_name(rel);
    return {.success = true, .data = boost::json::object{
        {"exists", exists},
        {"name", name},
        {"rel_path", rel},
        {"fs_path", fs_path},
        {"parent", parent_rel_path(rel)},
        {"type", exists ? (is_dir ? "dir" : "file") : "none"},
        {"kind", exists ? (is_dir ? "dir" : classify_file_kind(name)) : "none"},
        {"size", (exists && !is_dir) ? static_cast<uint64_t>(st.st_size) : 0ULL},
    }};
}

WatchFilesService::Result WatchFilesService::read_text(const Params &params)
{
    const std::string raw_path = str_param(params, "Path");
    const size_t max_bytes = static_cast<size_t>(std::clamp(int_param(params, "MaxBytes", 512), 32, 4096));
    std::string rel;
    if (!normalize_rel_path(raw_path, false, rel)) {
        return {.error_message = "Invalid or protected shared file path"};
    }
    const std::string fs_path = to_fs_path(rel);
    std::string text;
    uint64_t total_size = 0;
    {
        std::lock_guard lock(g_fs_mutex);
        struct stat st{};
        if (stat(fs_path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
            return {.error_message = "File not found"};
        }
        total_size = static_cast<uint64_t>(st.st_size);
        FILE *f = fopen(fs_path.c_str(), "rb");
        if (!f) {
            return {.error_message = "Could not open file"};
        }
        text.resize(std::min<size_t>(max_bytes, static_cast<size_t>(total_size)));
        const size_t n = fread(text.data(), 1, text.size(), f);
        fclose(f);
        text.resize(n);
    }
    for (char &c : text) {
        const unsigned char uc = static_cast<unsigned char>(c);
        if (uc < 0x20 && c != '\n' && c != '\r' && c != '\t') {
            c = '.';
        }
    }
    return {.success = true, .data = boost::json::object{
        {"rel_path", rel},
        {"fs_path", fs_path},
        {"size", total_size},
        {"text", utf8_text(text, max_bytes)},
    }};
}

WatchFilesService::Result WatchFilesService::make_dir(const Params &params)
{
    const std::string raw_path = str_param(params, "Path");
    std::string rel;
    if (!normalize_rel_path(raw_path, false, rel)) {
        return {.error_message = "Invalid folder name"};
    }
    bool ok = false;
    {
        std::lock_guard lock(g_fs_mutex);
        ensure_defaults_locked();
        ok = mkdir_recursive_locked(rel);
    }
    if (!ok) {
        return {.error_message = "Failed to create folder"};
    }
    return {.success = true, .data = boost::json::object{
        {"rel_path", rel},
        {"fs_path", to_fs_path(rel)},
    }};
}

WatchFilesService::Result WatchFilesService::delete_entry(const Params &params)
{
    const std::string raw_path = str_param(params, "Path");
    std::string rel;
    if (!normalize_rel_path(raw_path, false, rel)) {
        return {.error_message = "Invalid path"};
    }
    if (is_default_root_dir(rel)) {
        return {.error_message = "Protected default root folder cannot be deleted"};
    }
    bool ok = false;
    {
        std::lock_guard lock(g_fs_mutex);
        ok = remove_tree_locked(to_fs_path(rel));
    }
    if (!ok) {
        return {.error_message = "Failed to delete target"};
    }
    if (is_picture_path(rel)) {
        watch::bump_standby_photo_revision();
    }
    return {.success = true, .data = boost::json::object{
        {"rel_path", rel},
    }};
}

WatchFilesService::Result WatchFilesService::http_control(const Params &params)
{
    const std::string action = to_lower(str_param(params, "Action", "status"));
    auto owner = caller_manifest();
    {
        std::lock_guard lock(g_fs_mutex);
        ensure_defaults_locked();
    }
    {
        std::unique_lock lock(g_http_mutex);
        if (g_http_stopping.load()) {
            g_http_stopped.wait(lock, [] { return !g_http_stopping.load(); });
        }
        if (g_httpd && g_config_mode) {
            if (action != "stop" && action != "status") return {.error_message = "Close application configuration first"};
        } else if (g_httpd && action != "status" && owner != g_transfer_owner) {
            return {.error_message = "File transfer is in use"};
        } else if (action == "stop" || (action == "toggle" && g_httpd)) {
            if (!stop_http_server(lock)) {
                return {.error_message = "Could not stop file transfer"};
            }
        } else if (action == "start" || action == "toggle") {
            if (owner != "watch.app.files" && owner != "watch.app.photos") {
                return {.error_message = "Open Files or Photos on the watch"};
            }
            std::string ip, ssid;
            get_wifi_network_info(ip, ssid);
            if (ip.empty()) {
                return {.error_message = "Connect Wi-Fi first"};
            }
            if (!start_http_server(lock, false, system_)) {
                return {.error_message = "Could not start file transfer"};
            }
            g_transfer_owner = std::move(owner);
        }
    }
    return http_status();
}

WatchFilesService::Result WatchFilesService::http_status()
{
    bool running = false;
    std::string last_up;
    std::string pin;
    const auto owner = caller_manifest();
    {
        std::lock_guard lock(g_http_mutex);
        running = g_httpd && !g_config_mode && !g_http_stopping.load();
        last_up = g_last_uploaded;
        if (running && owner == g_transfer_owner && (owner == "watch.app.files" || owner == "watch.app.photos")) {
            pin = g_transfer_pin.data();
        }
    }
    std::string ip, ssid;
    get_wifi_network_info(ip, ssid);
    const std::string url = ip.empty() ? std::string{} : ("http://" + ip);
    uint64_t total_b = 0, used_b = 0, free_b = 0;
    if (auto cap = storage::capacity(MOUNT_ROOT)) {
        total_b = cap->total_bytes;
        used_b = cap->used_bytes;
        free_b = cap->free_bytes;
    }
    return {.success = true, .data = boost::json::object{
        {"running", running},
        {"pair_code", pin},
        {"ip", ip},
        {"ssid", ssid},
        {"port", static_cast<int>(HTTP_PORT)},
        {"url", url},
        {"transfer_stack_min_free_bytes", g_transfer_stack_margin.load()},
        {"uploaded_count", g_uploaded_count.load(std::memory_order_relaxed)},
        {"last_uploaded", last_up},
        {"total_bytes", total_b},
        {"used_bytes", used_b},
        {"free_bytes", free_b},
    }};
}

std::string WatchFilesService::caller_manifest() const
{
    auto owner = system_.get_current_runtime_app_owner();
    if (owner) {
        for (const auto &app : system_.list_apps()) if (app.app_id == *owner) return app.manifest.id;
    }
    return {};
}

WatchFilesService::Result WatchFilesService::read_setting(const Params &params)
{
    auto id = caller_manifest(), key = str_param(params, "Key");
    if (id.empty() || !app_config::declared(id, key)) return {.error_message = "No declared setting for this caller"};
    auto value = app_config::read(id, key);
    if (!value) return {.error_message = value.error()};
    return {.success = true, .data = *value};
}

WatchFilesService::Result WatchFilesService::config_control(const Params &params)
{
    if (caller_manifest() != "watch.app.config") return {.error_message = "Open App Management on the watch"};
    const auto action = str_param(params, "Action");
    std::string ip, ssid;
    get_wifi_network_info(ip, ssid);
    std::unique_lock lock(g_http_mutex);
    if (g_http_stopping.load()) {
        g_http_stopped.wait(lock, [] { return !g_http_stopping.load(); });
    }
    if (action == "start") {
        if (ip.empty()) return {.error_message = "Connect Wi-Fi first"};
        if (g_httpd && !g_config_mode) return {.error_message = "Stop file transfer first"};
        if (!start_http_server(lock, true, system_)) return {.error_message = "Cannot start configuration"};
    } else if (action == "stop") {
        if (g_config_mode && !stop_http_server(lock)) return {.error_message = "Cannot stop configuration"};
    } else if (action != "status") {
        return {.error_message = "Invalid action"};
    }
    const bool running = g_httpd && g_config_mode && !g_http_stopping.load();
    return {.success = true, .data = boost::json::object{
        {"running",running}, {"url", running && !ip.empty() ? "http://" + ip : ""},
        {"code", running ? config_portal::code() : ""},
    }};
}

} // namespace watch
