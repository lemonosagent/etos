#include "qweather.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <zlib.h>

namespace watch::weather {
namespace json = boost::json;
namespace {
constexpr size_t max_json = 48 * 1024;
bool alnum(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}
const json::value *field(const json::value &doc, std::string_view path)
{
    boost::system::error_code ec;
    return doc.find_pointer(path, ec);
}
std::string string_at(const json::value &doc, std::string_view path, size_t limit = 120)
{
    auto p = field(doc, path);
    if (!p || !p->is_string()) return {};
    auto &s = p->as_string();
    return s.size() <= limit && s.find('\0') == s.npos ? std::string(s) : std::string{};
}
std::optional<double> number(const json::value *p)
{
    if (!p || !p->is_number()) return {};
    double n = p->to_number<double>();
    return std::isfinite(n) ? std::optional(n) : std::nullopt;
}
std::optional<double> coordinate(const json::value &doc, const char *path, int limit)
{
    auto s = string_at(doc, path, 32);
    if (s.empty()) return {};
    char *end;
    double v = std::strtod(s.c_str(), &end);
    if (*end || !std::isfinite(v) || std::abs(v) > limit) return {};
    return v;
}
std::string measure(const json::value &doc, std::string path, int decimals)
{
    auto n = number(field(doc, path + "/value"));
    auto unit = string_at(doc, path + "/unit", 12);
    if (!n || std::abs(*n) > 1e6 || unit.empty()) return {};
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.*f", decimals, *n);
    return buf + unit;
}
std::string icon_at(const json::value &doc, std::string_view path)
{
    auto p = field(doc, path);
    if (!p) return {};
    if (p->is_string()) {
        auto &s = p->as_string();
        return s.size() <= 16 ? std::string(s) : std::string{};
    }
    if (auto n = number(p)) {
        return std::to_string(std::lround(*n));
    }
    return {};
}
std::string humidity_percent(const json::value &doc, std::string_view path)
{
    auto n = number(field(doc, path));
    return n && *n >= 0 && *n <= 1 ? std::to_string(std::lround(*n * 100)) + "%" : "";
}
std::string short_time(std::string s)
{
    auto tpos = s.find('T');
    if (tpos != std::string::npos && tpos + 6 <= s.size()) {
        return s.substr(tpos + 1, 5);
    }
    if (s.size() >= 5 && s[2] == ':') {
        return s.substr(0, 5);
    }
    return s;
}
std::string short_date(std::string s)
{
    if (s.size() >= 10 && s[4] == '-' && s[7] == '-') {
        return s.substr(5, 5);
    }
    return s;
}
} // namespace

std::string host_name(std::string host)
{
    while (!host.empty() && (host.front() == ' ' || host.front() == '\t')) host.erase(0, 1);
    while (!host.empty() && (host.back() == ' ' || host.back() == '\t')) host.pop_back();
    if (host.starts_with("https://")) host.erase(0, 8);
    if (host.starts_with("http://")) host.erase(0, 7);
    while (!host.empty() && host.back() == '/') host.pop_back();
    for (char &c : host) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    const bool valid_domain = host.ends_with(".qweatherapi.com") || host.ends_with(".qweather.com");
    if (host.size() > 253 || !valid_domain) return {};
    size_t start = 0;
    for (size_t i = 0; i <= host.size(); ++i) {
        if (i == host.size() || host[i] == '.') {
            if (i == start || i - start > 63 || host[start] == '-' || host[i - 1] == '-') return {};
            start = i + 1;
        } else if (!alnum(host[i]) && host[i] != '-') return {};
    }
    return host;
}

bool is_legacy_host(std::string_view host)
{
    return host.ends_with(".qweather.com");
}

std::string query_value(std::string_view value)
{
    constexpr char hex[] = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : value) {
        if (alnum(c) || c == '-' || c == '_' || c == '.' || c == '~') out += c;
        else { out += '%'; out += hex[c >> 4]; out += hex[c & 15]; }
    }
    return out;
}

std::string status_error(int status)
{
    switch (status) {
    case 401: case 403: return "auth";
    case 402: return "quota";
    case 204: case 404: return "no_data";
    case 429: return "limit";
    default: return "provider";
    }
}

Document decode(std::string_view bytes)
{
    std::string plain;
    if (bytes.size() > max_json) return std::unexpected("response");
    if (bytes.starts_with("\x1f\x8b")) {
        z_stream z{};
        if (inflateInit2(&z, MAX_WBITS + 16) != Z_OK) return std::unexpected("memory");
        struct ZGuard {
            z_stream &s;
            ~ZGuard() { inflateEnd(&s); }
        } z_guard{z};
        z.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(bytes.data()));
        z.avail_in = bytes.size();
        plain.resize(max_json);
        z.next_out = reinterpret_cast<Bytef *>(plain.data());
        z.avail_out = plain.size();
        int result = inflate(&z, Z_FINISH);
        plain.resize(z.total_out);
        if (result != Z_STREAM_END) return std::unexpected("response");
        bytes = plain;
    }
    boost::system::error_code ec;
    auto doc = json::parse(bytes, ec);
    if (ec || !doc.is_object()) return std::unexpected("response");
    return doc;
}

std::expected<Place, std::string> place(const json::value &doc)
{
    auto code = string_at(doc, "/code");
    if (code != "200") return std::unexpected(status_error(std::atoi(code.c_str())));
    auto id = string_at(doc, "/location/0/id", 32);
    auto name = string_at(doc, "/location/0/name");
    if (name.empty()) return std::unexpected("no_data");
    auto lat = coordinate(doc, "/location/0/lat", 90);
    auto lon = coordinate(doc, "/location/0/lon", 180);
    if (!lat || !lon) return std::unexpected("response");
    char path[40];
    std::snprintf(path, sizeof(path), "%.2f/%.2f", *lat, *lon);
    auto area = string_at(doc, "/location/0/adm2");
    if (area == name || area.empty()) area = string_at(doc, "/location/0/adm1");
    return Place{id, name, area == name ? "" : area, path};
}

std::expected<json::object, std::string> observation(const json::value &doc, const Place &place)
{
    auto temp = measure(doc, "/temperature", 0);
    auto condition = string_at(doc, "/condition/text");
    auto when = string_at(doc, "/validTime", 40);
    if (temp.empty() || condition.empty() || when.empty()) return std::unexpected("response");
    if (when.size() > 10 && when[10] == 'T') when[10] = ' ';
    json::object out{
        {"city", place.name}, {"area", place.area}, {"temperature", temp}, {"condition", condition},
        {"icon", icon_at(doc, "/condition/icon")},
        {"feels", measure(doc, "/feelsLike", 0)}, {"wind", measure(doc, "/wind/speed", 1)},
        {"humidity", humidity_percent(doc, "/humidity")}, {"observed", when},
    };
    auto refs = field(doc, "/metadata/attributions");
    if (refs && refs->is_array()) {
        size_t index = 0;
        for (const auto &entry : refs->as_array()) {
            if (!entry.is_string() || entry.as_string().size() > 160 || index == 8) return std::unexpected("response");
            out["source" + std::to_string(++index)] = entry;
        }
    }
    return out;
}

std::expected<json::object, std::string> observation_v7(const json::value &doc, const Place &place)
{
    auto code = string_at(doc, "/code");
    if (code != "200") return std::unexpected(status_error(std::atoi(code.c_str())));
    auto temp = string_at(doc, "/now/temp", 16);
    auto condition = string_at(doc, "/now/text", 64);
    auto when = string_at(doc, "/now/obsTime", 40);
    if (temp.empty() || condition.empty()) return std::unexpected("response");
    if (when.size() > 10 && when[10] == 'T') when[10] = ' ';
    auto feels = string_at(doc, "/now/feelsLike", 16);
    auto wind = string_at(doc, "/now/windSpeed", 16);
    auto wind_dir = string_at(doc, "/now/windDir", 32);
    auto wind_scale = string_at(doc, "/now/windScale", 16);
    auto pressure = string_at(doc, "/now/pressure", 16);
    auto vis = string_at(doc, "/now/vis", 16);
    auto hum = string_at(doc, "/now/humidity", 16);
    json::object out{
        {"city", place.name},
        {"area", place.area},
        {"temperature", temp + "°C"},
        {"condition", condition},
        {"icon", icon_at(doc, "/now/icon")},
        {"feels", feels.empty() ? "" : (feels + "°C")},
        {"wind", wind.empty() ? "" : (wind + "km/h")},
        {"wind_dir", wind_dir},
        {"wind_scale", wind_scale},
        {"pressure", pressure.empty() ? "" : (pressure + "hPa")},
        {"visibility", vis.empty() ? "" : (vis + "km")},
        {"humidity", hum.empty() ? "" : (hum + "%")},
        {"observed", when},
    };
    return out;
}

void merge_daily_v7(const json::value &doc, json::object &out)
{
    if (string_at(doc, "/code") != "200") return;
    auto *arr = field(doc, "/daily");
    if (!arr || !arr->is_array()) return;
    size_t idx = 0;
    for (const auto &item : arr->as_array()) {
        if (!item.is_object() || idx >= 3) break;
        auto dmin = string_at(item, "/tempMin", 12);
        auto dmax = string_at(item, "/tempMax", 12);
        auto icon = icon_at(item, "/iconDay");
        auto date = short_date(string_at(item, "/fxDate", 24));
        if (idx == 0) {
            if (!dmin.empty()) out["temp_min"] = dmin + "°C";
            if (!dmax.empty()) out["temp_max"] = dmax + "°C";
            if (auto uv = string_at(item, "/uvIndex", 12); !uv.empty()) out["uv"] = uv;
            if (auto sr = short_time(string_at(item, "/sunrise", 24)); !sr.empty()) out["sunrise"] = sr;
            if (auto ss = short_time(string_at(item, "/sunset", 24)); !ss.empty()) out["sunset"] = ss;
        }
        const std::string p = "day" + std::to_string(idx) + "_";
        if (!date.empty()) out[p + "date"] = date;
        if (!dmin.empty()) out[p + "min"] = dmin + "°C";
        if (!dmax.empty()) out[p + "max"] = dmax + "°C";
        if (!icon.empty()) out[p + "icon"] = icon;
        if (idx == 1) {
            if (auto text = string_at(item, "/textDay"); !text.empty()) out[p + "condition"] = text;
            if (auto hum = string_at(item, "/humidity", 12); !hum.empty()) out[p + "humidity"] = hum + "%";
            if (auto uv = string_at(item, "/uvIndex", 12); !uv.empty()) out[p + "uv"] = uv;
        }
        ++idx;
    }
}

void merge_daily_v1(const json::value &doc, json::object &out)
{
    auto *arr = field(doc, "/days");
    if (!arr || !arr->is_array()) return;
    size_t idx = 0;
    for (const auto &item : arr->as_array()) {
        if (!item.is_object() || idx >= 3) break;
        auto dmin = measure(item, "/temperatureMin", 0);
        auto dmax = measure(item, "/temperatureMax", 0);
        auto icon = icon_at(item, "/daytime/condition/icon");
        if (icon.empty()) icon = icon_at(item, "/daytime/condition/code");
        auto date = short_date(string_at(item, "/forecastStart", 32));
        if (date.empty()) date = short_date(string_at(item, "/daytime/forecastStartTime", 32));
        const auto uv = number(field(item, "/uvIndexMax"));
        if (idx == 0) {
            if (!dmin.empty()) out["temp_min"] = dmin;
            if (!dmax.empty()) out["temp_max"] = dmax;
            if (uv) {
                out["uv"] = std::to_string(std::lround(*uv));
            }
            if (auto sr = short_time(string_at(item, "/sunrise", 32)); !sr.empty()) out["sunrise"] = sr;
            if (auto ss = short_time(string_at(item, "/sunset", 32)); !ss.empty()) out["sunset"] = ss;
        }
        const std::string p = "day" + std::to_string(idx) + "_";
        if (!date.empty()) out[p + "date"] = date;
        if (!dmin.empty()) out[p + "min"] = dmin;
        if (!dmax.empty()) out[p + "max"] = dmax;
        if (!icon.empty()) out[p + "icon"] = icon;
        if (idx == 1) {
            if (auto text = string_at(item, "/daytime/condition/text"); !text.empty()) out[p + "condition"] = text;
            if (auto hum = humidity_percent(item, "/daytime/humidity"); !hum.empty()) out[p + "humidity"] = hum;
            if (uv) out[p + "uv"] = std::to_string(std::lround(*uv));
        }
        ++idx;
    }
}

void merge_hourly_v7(const json::value &doc, json::object &out)
{
    if (string_at(doc, "/code") != "200") return;
    auto *arr = field(doc, "/hourly");
    if (!arr || !arr->is_array()) return;
    const auto &items = arr->as_array();
    const size_t stride = items.size() >= 24 ? 3 : std::max<size_t>(1, items.size() / 8);
    size_t idx = 0;
    for (size_t i = 0; i < items.size() && idx < 8; i += stride) {
        const auto &item = items[i];
        if (!item.is_object()) continue;
        auto fx = short_time(string_at(item, "/fxTime", 32));
        auto temp = string_at(item, "/temp", 12);
        auto icon = icon_at(item, "/icon");
        if (temp.empty()) continue;
        const std::string p = "h" + std::to_string(idx) + "_";
        out[p + "hour"] = fx.size() >= 2 ? fx.substr(0, 2) : fx;
        out[p + "temp"] = temp;
        if (!icon.empty()) out[p + "icon"] = icon;
        ++idx;
    }
}

void merge_hourly_v1(const json::value &doc, json::object &out)
{
    auto *arr = field(doc, "/hours");
    if (!arr || !arr->is_array()) return;
    const auto &items = arr->as_array();
    const size_t stride = items.size() >= 24 ? 3 : std::max<size_t>(1, items.size() / 8);
    size_t idx = 0;
    for (size_t i = 0; i < items.size() && idx < 8; i += stride) {
        const auto &item = items[i];
        if (!item.is_object()) continue;
        auto fx = short_time(string_at(item, "/forecastTime", 32));
        auto n = number(field(item, "/temperature/value"));
        auto icon = icon_at(item, "/condition/icon");
        if (!n) continue;
        const std::string p = "h" + std::to_string(idx) + "_";
        out[p + "hour"] = fx.size() >= 2 ? fx.substr(0, 2) : fx;
        out[p + "temp"] = std::to_string(std::lround(*n));
        if (!icon.empty()) out[p + "icon"] = icon;
        ++idx;
    }
}

} // namespace watch::weather
