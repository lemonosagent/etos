#pragma once
#include <atomic>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include "boost/json.hpp"
#include "watch_power.hpp"

namespace watch::app_config {
extern std::atomic<unsigned> revision;
using Value = std::expected<std::string, std::string>;
Value read(std::string_view app, std::string_view key);
std::expected<void, std::string> write(std::string_view app, std::string_view key, std::string_view value);
std::expected<void, std::string> write_fields(std::string_view app, const boost::json::object &values);
bool import_nvs_string(std::string_view app, std::string_view key, const char *old_namespace, const char *old_key);
boost::json::array catalog(std::span<const std::string_view> installed_ids);
bool declared(std::string_view app, std::string_view key);
bool requests_high_launch_memory(std::string_view app);
std::optional<StandbyMode> configured_standby(std::string_view app);
void erase_app(std::string_view app);
}
