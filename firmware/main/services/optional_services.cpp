// Keep core cleanup and settings callers valid without advertising or linking
// disabled native services. app_main only registers enabled services.
#include "sdkconfig.h"
#include "watch_iphone.hpp"
#include "watch_weather.hpp"
#include "watch_xiaozhi.hpp"

namespace watch {

#if !CONFIG_WATCH_FEATURE_IPHONE
WatchIPhoneService::WatchIPhoneService(esp_brookesia::system::core::System &system)
    : ServiceBase({.name = "WatchIPhone", .description = "", .version = "1.0.5"}), system_(system) {}
bool WatchIPhoneService::close(std::string_view) { return true; }
void WatchIPhoneService::release_foreground(std::string_view, bool) {}
std::string WatchIPhoneService::background_owner() { return {}; }
bool WatchIPhoneService::stop_for_sleep() { return true; }
std::vector<esp_brookesia::service::FunctionSchema> WatchIPhoneService::get_function_schemas() { return {}; }
WatchIPhoneService::FunctionHandlerMap WatchIPhoneService::get_function_handlers() { return {}; }
#endif

#if !CONFIG_WATCH_FEATURE_XIAOZHI
WatchXiaozhiService::WatchXiaozhiService(esp_brookesia::system::core::System &system)
    : ServiceBase({.name = "WatchXiaozhi", .description = "", .version = "1.0.4"}), system_(system) {}
void WatchXiaozhiService::cancel() {}
std::vector<esp_brookesia::service::FunctionSchema> WatchXiaozhiService::get_function_schemas() { return {}; }
WatchXiaozhiService::FunctionHandlerMap WatchXiaozhiService::get_function_handlers() { return {}; }
#endif

#if !CONFIG_WATCH_FEATURE_WEATHER
WatchWeatherService::WatchWeatherService(esp_brookesia::system::core::System &system)
    : ServiceBase({.name = "WatchWeather", .description = "", .version = "1.0.0"}), system_(system) {}
std::vector<esp_brookesia::service::FunctionSchema> WatchWeatherService::get_function_schemas() { return {}; }
WatchWeatherService::FunctionHandlerMap WatchWeatherService::get_function_handlers() { return {}; }
namespace weather {
Summary cached_summary(bool, bool) { return {}; }
std::expected<boost::json::object, std::string> test_config(
    std::string_view, std::string_view, std::string_view, bool)
{
    return std::unexpected("Weather is not included in this firmware");
}
} // namespace weather
#endif

} // namespace watch
