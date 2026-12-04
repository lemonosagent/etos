#pragma once
#include <boost/json.hpp>
#include <atomic>
#include <expected>
#include <functional>
#include <string>

namespace watch::xiaozhi {
namespace json = boost::json;
inline std::string field(const json::object &obj, const char *key)
{
    const auto *v = obj.if_contains(key);
    return v && v->is_string() ? std::string(v->as_string()) : "";
}
inline const json::object &object(const json::object &obj, const char *key)
{
    static const json::object empty;
    const auto *v = obj.if_contains(key);
    return v && v->is_object() ? v->as_object() : empty;
}
inline int integer(const json::object &obj, const char *key, int fallback)
{
    const auto *v = obj.if_contains(key);
    if (!v) return fallback;
    return v->is_int64() && v->as_int64() >= 0 && v->as_int64() <= INT32_MAX ?
        static_cast<int>(v->as_int64()) : -1;
}
struct Connection {
    std::string mac, uuid;
    json::object config;
};
std::expected<Connection, const char *> device_identity();
bool load_saved_connection(Connection &device);
bool save_connection(const Connection &device);
std::expected<void, const char *> bootstrap(Connection &device, const std::atomic_bool &cancelled, const std::function<void(std::string)> &show_code);
}
