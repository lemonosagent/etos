#pragma once
#include "brookesia/service_manager/service/base.hpp"

namespace esp_brookesia::system::core { class System; }
namespace watch {
class WatchXiaozhiService final : public esp_brookesia::service::ServiceBase {
public:
    explicit WatchXiaozhiService(esp_brookesia::system::core::System &system);
    void cancel();
private:
    esp_brookesia::system::core::System &system_;
    std::vector<esp_brookesia::service::FunctionSchema> get_function_schemas() override;
    FunctionHandlerMap get_function_handlers() override;
    bool owns_app();
};
}
