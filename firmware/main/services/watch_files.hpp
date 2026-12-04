#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "brookesia/service_manager/service/base.hpp"

namespace esp_brookesia::system::core { class System; }

namespace watch {

class WatchFilesService final : public esp_brookesia::service::ServiceBase {
public:
    explicit WatchFilesService(esp_brookesia::system::core::System &system);
    ~WatchFilesService() override;

    void on_app_stopped(std::string_view manifest);
    bool server_running() const;

private:
    using Params = esp_brookesia::service::FunctionParameterMap;
    using Result = esp_brookesia::service::FunctionResult;

    std::vector<esp_brookesia::service::FunctionSchema> get_function_schemas() override;
    FunctionHandlerMap get_function_handlers() override;

    Result list_dir(const Params &params);
    Result resolve_path(const Params &params);
    Result read_text(const Params &params);
    Result make_dir(const Params &params);
    Result delete_entry(const Params &params);
    Result http_control(const Params &params);
    Result http_status();
    Result config_control(const Params &params);
    Result read_setting(const Params &params);
    std::string caller_manifest() const;
    esp_brookesia::system::core::System &system_;
};

} // namespace watch
