#pragma once

#include <memory>
#include <string>
#include "locale.hpp"
#include "lvgl.h"

namespace watch {
struct PhotoLoad;

class PhotoGallery {
public:
    PhotoGallery(lv_obj_t *parent, bool chinese);
    ~PhotoGallery();
    lv_obj_t *import_button() const { return upload_; }
    void poll();
    static bool load_work_pending();

private:
    void request(int direction);
    void show_controls(bool show);
    void set_caption(const char *text);
    void update_standby_button();

    Language language_;
    bool controls_visible_ = true;
    bool pending_ = true;
    int direction_ = 0;
    size_t count_ = 0;
    std::string current_;
    lv_obj_t *root_ = nullptr;
    lv_obj_t *image_, *caption_pill_, *caption_, *message_, *previous_, *next_, *upload_, *set_default_, *set_default_label_;
    lv_image_dsc_t descriptor_{};
    std::shared_ptr<PhotoLoad> loading_, displayed_;
};
}
