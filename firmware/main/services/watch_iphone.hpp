#pragma once
#include <mutex>
#include "brookesia/service_manager/service/base.hpp"
namespace esp_brookesia::system::core {
class System;
}
namespace watch {
class WatchIPhoneService final : public esp_brookesia::service::ServiceBase {
  public:
    explicit WatchIPhoneService(esp_brookesia::system::core::System &system);
    bool close(std::string_view id);
    void release_foreground(std::string_view id, bool allow_background);
    std::string background_owner();
    bool stop_for_sleep();

  private:
    esp_brookesia::system::core::System &system_;
    std::mutex lifecycle_;
    std::string active_;
    std::string hotspot_release_owner_;
    bool station_release_pending_ = false;
    bool computer_ = false;
    bool foreground_ = false;
    bool background_requested_ = false;
    bool background_allowed_ = false;
    unsigned config_revision_ = 0;
    void refresh_permission();
    bool finish_pending_cleanup_locked();
    bool stop_receiver();
    std::string caller();
    std::vector<esp_brookesia::service::FunctionSchema> get_function_schemas() override;
    FunctionHandlerMap get_function_handlers() override;
};
} // namespace watch
