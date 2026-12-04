#pragma once
#include "boost/json.hpp"
#include "brookesia/service_manager/service/base.hpp"
#include <expected>
#include <string>
#include <string_view>

namespace esp_brookesia::system::core { class System; }

namespace watch {
namespace weather {
struct Summary {
    bool ready = false;
    uint32_t generation = 0;
    std::string city;
    std::string condition;
    std::string temp;
    std::string temp_min;
    std::string temp_max;
    std::string icon;
    std::string feels;
    std::string humidity;
    std::string uv;
    std::string wind_scale;
    std::string wind;
};
Summary cached_summary(bool chinese, bool trigger_refresh = true);
std::expected<boost::json::object, std::string> test_config(
    std::string_view region, std::string_view api_host, std::string_view api_key, bool chinese = true);
}
class WatchWeatherService final : public esp_brookesia::service::ServiceBase {
public:
    explicit WatchWeatherService(esp_brookesia::system::core::System &system);
private:
    esp_brookesia::system::core::System &system_;
    std::vector<esp_brookesia::service::FunctionSchema> get_function_schemas() override;
    FunctionHandlerMap get_function_handlers() override;
};
}
