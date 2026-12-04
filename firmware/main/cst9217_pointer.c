#include "esp_lcd_touch_cst9217.h"

// This board's driver reports a single contact. Give it a stable nonzero ID so
// the GUI does not split a fast stroke into two pointers based on distance.
static esp_err_t single_contact_id(esp_lcd_touch_handle_t touch, uint8_t *ids, uint8_t count)
{
    (void)touch;
    if (count != 1) return ESP_ERR_INVALID_ARG;
    ids[0] = 1;
    return ESP_OK;
}

esp_err_t __real_esp_lcd_touch_new_i2c_cst9217(esp_lcd_panel_io_handle_t io,
        const esp_lcd_touch_config_t *config, esp_lcd_touch_handle_t *out);

esp_err_t __wrap_esp_lcd_touch_new_i2c_cst9217(esp_lcd_panel_io_handle_t io,
        const esp_lcd_touch_config_t *config, esp_lcd_touch_handle_t *out)
{
    esp_err_t result = __real_esp_lcd_touch_new_i2c_cst9217(io, config, out);
    if (result == ESP_OK && !(*out)->get_track_id) (*out)->get_track_id = single_contact_id;
    return result;
}
