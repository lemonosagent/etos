#pragma once

#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

#include "brookesia/service_manager/service/base.hpp"
#include "brookesia/system_core.hpp"
#include "lvgl.h"
#include "badge_player.hpp"
#include "watch_face_expr.hpp"
#include "photo_gallery.hpp"

namespace watch {

struct RuntimePage;

struct RuntimeToast {
    std::string text;
    uint32_t color;
};

class RuntimeUi final : public esp_brookesia::service::ServiceBase {
public:
    explicit RuntimeUi(esp_brookesia::system::core::System &system);

    // Called by the shell under the LVGL lock. The anchor is above the app's page.
    bool render(esp_brookesia::system::core::AppId owner, lv_obj_t *anchor, bool visible);
    // Called under the LVGL lock after stopping the outgoing app.
    bool release_for_app_start();
    void discard(esp_brookesia::system::core::AppId owner);

    // Dual-track navigation support: deliver "$back" to apps whose active page declares can_back.
    bool can_go_back(esp_brookesia::system::core::AppId owner);
    bool trigger_back(esp_brookesia::system::core::AppId owner);
    std::optional<RuntimeToast> take_toast();
    bool badge_inactive() const { return badge_ && !badge_->actively_playing(); }
    void set_dirty_notifier(std::function<void()> notifier) { on_dirty_ = std::move(notifier); }

private:
    using AppId = esp_brookesia::system::core::AppId;
    using Params = esp_brookesia::service::FunctionParameterMap;
    using Result = esp_brookesia::service::FunctionResult;

    struct AppPage {
        std::shared_ptr<const RuntimePage> page;
        std::deque<std::string> actions;
    };

    struct Row {
        lv_obj_t *root;
        lv_obj_t *subtitle;
    };

    std::vector<esp_brookesia::service::FunctionSchema> get_function_schemas() override;
    FunctionHandlerMap get_function_handlers() override;
    std::vector<esp_brookesia::service::EventSchema> get_event_schemas() override;

    Result show_page(const Params &params);
    Result set_text(const Params &params);
    Result update_page(const Params &params);
    Result show_toast(const Params &params);
    Result take_action();
    bool post_action(AppId owner, uint32_t layout, std::string_view id);
    void bind_action(lv_obj_t *object, AppId owner, uint32_t layout, const std::string &id);
    void clear_rendered_page();
    void create_page(const RuntimePage &page, AppId owner, lv_obj_t *anchor, int weather_page);
    bool create_custom_page(const RuntimePage &page, AppId owner);
    void create_weather_page(const RuntimePage &page, AppId owner, int initial_page);
    void sync_page(const RuntimePage &page);
    void sync_custom_page(const RuntimePage &page);

    esp_brookesia::system::core::System &system_;
    std::mutex mutex_;
    std::map<AppId, AppPage> pages_;
    std::optional<RuntimeToast> pending_toast_;
    uint32_t next_layout_ = 0;

    lv_obj_t *root_ = nullptr;
    lv_obj_t *ring_arc_ = nullptr;
    lv_obj_t *custom_view_ = nullptr;
    lv_obj_t *level_bubble_ = nullptr;
    std::unique_ptr<PhotoGallery> gallery_;
    std::unique_ptr<BadgePlayer> badge_;
    std::unique_ptr<expr::FaceWidget> avatar_face_;
    uint32_t last_blink_seq_ = 0;
    std::function<void()> on_dirty_;
    std::vector<lv_obj_t *> dots_;
    std::map<std::string, lv_obj_t *> segments_;
    std::map<std::string, Row> rows_;
    std::shared_ptr<const RuntimePage> rendered_;
    std::map<std::string, lv_obj_t *> labels_;
};

} // namespace watch
