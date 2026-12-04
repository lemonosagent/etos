#pragma once

#include "lvgl.h"
#include <string_view>

namespace watch::ui {

enum class LauncherIcon {
    Settings, AppManagement, Files, Standby, Photos,
};

struct LauncherArtwork {
    LauncherIcon icon;
    uint32_t color;
    uint32_t highlight;
};

const LauncherArtwork *launcher_artwork(std::string_view manifest_id);
void draw_launcher_icon(lv_layer_t *layer, const lv_area_t &bounds, const LauncherArtwork &artwork);
bool mount_launcher_image(lv_obj_t *parent, const char *path);

} // namespace watch::ui
