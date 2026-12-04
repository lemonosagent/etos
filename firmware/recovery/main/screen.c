#include "screen.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "driver/i2c_master.h"
#include "driver/spi_master.h"
#include "esp_heap_caps.h"
#include "esp_lcd_co5300.h"
#include "esp_lcd_io_i2c.h"
#include "esp_lcd_io_spi.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_touch_cst9217.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

enum { WIDTH = 466, HEIGHT = 466, BAND_HEIGHT = 16 };
static esp_lcd_panel_handle_t panel;
static esp_lcd_touch_handle_t touch;
static SemaphoreHandle_t transfer_done;
static uint16_t *pixels;
static int band_y;
static int band_end;
static bool pressed = true;

static const uint8_t font[][7] = {
    ['A' - ' '] = {14,17,17,31,17,17,17}, ['B' - ' '] = {30,17,17,30,17,17,30},
    ['C' - ' '] = {14,17,16,16,16,17,14}, ['D' - ' '] = {30,17,17,17,17,17,30},
    ['E' - ' '] = {31,16,16,30,16,16,31}, ['F' - ' '] = {31,16,16,30,16,16,16},
    ['G' - ' '] = {14,17,16,23,17,17,15}, ['H' - ' '] = {17,17,17,31,17,17,17},
    ['I' - ' '] = {31,4,4,4,4,4,31},      ['J' - ' '] = {7,2,2,2,2,18,12},
    ['K' - ' '] = {17,18,20,24,20,18,17}, ['L' - ' '] = {16,16,16,16,16,16,31},
    ['M' - ' '] = {17,27,21,21,17,17,17}, ['N' - ' '] = {17,25,21,19,17,17,17},
    ['O' - ' '] = {14,17,17,17,17,17,14}, ['P' - ' '] = {30,17,17,30,16,16,16},
    ['Q' - ' '] = {14,17,17,17,21,18,13}, ['R' - ' '] = {30,17,17,30,20,18,17},
    ['S' - ' '] = {15,16,16,14,1,1,30},   ['T' - ' '] = {31,4,4,4,4,4,4},
    ['U' - ' '] = {17,17,17,17,17,17,14}, ['V' - ' '] = {17,17,17,17,17,10,4},
    ['W' - ' '] = {17,17,17,21,21,21,10}, ['X' - ' '] = {17,17,10,4,10,17,17},
    ['Y' - ' '] = {17,17,10,4,4,4,4},     ['Z' - ' '] = {31,1,2,4,8,16,31},
    ['0' - ' '] = {14,17,19,21,25,17,14}, ['1' - ' '] = {4,12,4,4,4,4,14},
    ['2' - ' '] = {14,17,1,2,4,8,31},     ['3' - ' '] = {30,1,1,14,1,1,30},
    ['4' - ' '] = {2,6,10,18,31,2,2},     ['5' - ' '] = {31,16,16,30,1,1,30},
    ['6' - ' '] = {14,16,16,30,17,17,14}, ['7' - ' '] = {31,1,2,4,8,8,8},
    ['8' - ' '] = {14,17,17,14,17,17,14}, ['9' - ' '] = {14,17,17,15,1,1,14},
    ['%' - ' '] = {25,25,2,4,8,19,19},
    ['-' - ' '] = {0,0,0,31,0,0,0}, ['.' - ' '] = {0,0,0,0,0,12,12},
    ['_' - ' '] = {0,0,0,0,0,0,31},
    ['a' - ' '] = {0,0,14,1,15,17,15}, ['b' - ' '] = {16,16,30,17,17,17,30},
    ['c' - ' '] = {0,0,14,16,16,17,14}, ['d' - ' '] = {1,1,15,17,17,17,15},
    ['e' - ' '] = {0,0,14,17,31,16,14}, ['f' - ' '] = {6,9,8,28,8,8,8},
    ['g' - ' '] = {0,15,17,17,15,1,14}, ['h' - ' '] = {16,16,30,17,17,17,17},
    ['i' - ' '] = {4,0,12,4,4,4,14}, ['j' - ' '] = {2,0,6,2,2,18,12},
    ['k' - ' '] = {16,16,18,20,24,20,18}, ['l' - ' '] = {12,4,4,4,4,4,14},
    ['m' - ' '] = {0,0,26,21,21,21,21}, ['n' - ' '] = {0,0,30,17,17,17,17},
    ['o' - ' '] = {0,0,14,17,17,17,14}, ['p' - ' '] = {0,30,17,17,30,16,16},
    ['q' - ' '] = {0,15,17,17,15,1,1}, ['r' - ' '] = {0,0,22,25,16,16,16},
    ['s' - ' '] = {0,0,15,16,14,1,30}, ['t' - ' '] = {8,8,28,8,8,9,6},
    ['u' - ' '] = {0,0,17,17,17,19,13}, ['v' - ' '] = {0,0,17,17,17,10,4},
    ['w' - ' '] = {0,0,17,17,21,21,10}, ['x' - ' '] = {0,0,17,10,4,10,17},
    ['y' - ' '] = {0,17,17,17,15,1,14}, ['z' - ' '] = {0,0,31,2,4,8,31},
};

static bool IRAM_ATTR color_done(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *event, void *context)
{
    (void)io;
    (void)event;
    BaseType_t awake = pdFALSE;
    xSemaphoreGiveFromISR(context, &awake);
    return awake == pdTRUE;
}

static void init_touch(void)
{
    if (touch) {
        return;
    }
    const i2c_master_bus_config_t bus_config = {
        .i2c_port = 0, .sda_io_num = 15, .scl_io_num = 14,
        .clk_source = I2C_CLK_SRC_DEFAULT, .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    i2c_master_bus_handle_t bus = NULL;
    if (i2c_new_master_bus(&bus_config, &bus) != ESP_OK) {
        return;
    }
    esp_lcd_panel_io_i2c_config_t io_config = ESP_LCD_TOUCH_IO_I2C_CST9217_CONFIG();
    io_config.scl_speed_hz = 400000;
    esp_lcd_panel_io_handle_t io = NULL;
    if (esp_lcd_new_panel_io_i2c(bus, &io_config, &io) != ESP_OK) {
        i2c_del_master_bus(bus);
        return;
    }
    const esp_lcd_touch_config_t touch_config = {
        .x_max = WIDTH, .y_max = HEIGHT, .rst_gpio_num = 2, .int_gpio_num = 11,
        .flags = {.mirror_x = true, .mirror_y = true},
    };
    if (esp_lcd_touch_new_i2c_cst9217(io, &touch_config, &touch) != ESP_OK) {
        esp_lcd_panel_io_del(io);
        i2c_del_master_bus(bus);
        touch = NULL;
    }
}

bool recovery_touch_held(void)
{
    init_touch();
    if (!touch) {
        return false;
    }
    for (int sample = 0; sample < 3; ++sample) {
        esp_lcd_touch_point_data_t point;
        uint8_t count = 0;
        if (esp_lcd_touch_read_data(touch) != ESP_OK ||
            esp_lcd_touch_get_data(touch, &point, &count, 1) != ESP_OK ||
            !count || point.x < 80 || point.x > 386 || point.y < 80 || point.y > 386) {
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(35));
    }
    return true;
}

bool recovery_screen_init(void)
{
    transfer_done = xSemaphoreCreateBinary();
    pixels = heap_caps_malloc(WIDTH * BAND_HEIGHT * sizeof(*pixels), MALLOC_CAP_DMA);
    if (!transfer_done || !pixels) {
        return false;
    }
    const spi_bus_config_t bus = CO5300_PANEL_BUS_QSPI_CONFIG(38, 4, 5, 6, 7,
                                                             WIDTH * BAND_HEIGHT * sizeof(*pixels));
    if (spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO) != ESP_OK) {
        return false;
    }
    const esp_lcd_panel_io_spi_config_t io_config = CO5300_PANEL_IO_QSPI_CONFIG(12, color_done, transfer_done);
    esp_lcd_panel_io_handle_t io;
    if (esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)SPI2_HOST, &io_config, &io) != ESP_OK) {
        return false;
    }
    const co5300_vendor_config_t vendor = {.flags.use_qspi_interface = true};
    const esp_lcd_panel_dev_config_t config = {
        .reset_gpio_num = 1, .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16, .vendor_config = (void *)&vendor,
    };
    if (esp_lcd_new_panel_co5300(io, &config, &panel) != ESP_OK ||
        esp_lcd_panel_reset(panel) != ESP_OK || esp_lcd_panel_init(panel) != ESP_OK ||
        esp_lcd_panel_disp_on_off(panel, true) != ESP_OK) {
        panel = NULL;
        return false;
    }
    esp_lcd_panel_co5300_set_brightness(panel, 40);
    init_touch();
    return true;
}

bool recovery_screen_ready(void)
{
    return panel != NULL;
}

bool recovery_touch_ready(void)
{
    return touch != NULL;
}

static void rectangle(int x, int y, int width, int height, uint16_t rgb)
{
    const int top = y > band_y ? y : band_y;
    const int bottom = y + height < band_end ? y + height : band_end;
    const uint16_t color = __builtin_bswap16(rgb);
    for (int row = top; row < bottom; row++) {
        for (int column = x; column < x + width; column++) {
            pixels[(row - band_y) * WIDTH + column] = color;
        }
    }
}

static void centered(const char *text, int y, int scale, uint16_t color)
{
    const int width = (int)strlen(text) * 6 * scale - scale;
    int x = (WIDTH - width) / 2;
    if (x < 0 || y + 7 * scale <= band_y || y >= band_end) {
        return;
    }
    for (; *text; text++, x += 6 * scale) {
        if (*text < ' ' || *text > 'z') {
            continue;
        }
        const uint8_t *glyph = font[*text - ' '];
        for (int row = 0; row < 7; row++) {
            for (int column = 0; column < 5; column++) {
                if (glyph[row] & (1 << (4 - column))) {
                    rectangle(x + scale * column, y + scale * row, scale, scale, color);
                }
            }
        }
    }
}

void recovery_screen_draw(const recovery_slot_display_t slots[2], const char *message,
                          int progress, int selection, int preferred)
{
    if (!panel) {
        return;
    }
    char title[2][30], state[2][36], footer[36];
    for (int i = 0; i < 2; ++i) {
        snprintf(title[i], sizeof(title[i]), "%c  %s", 'A' + i, slots[i].name);
        snprintf(state[i], sizeof(state[i]), "%s%s", slots[i].state, preferred == i ? "  DEFAULT" : "");
    }
    if (progress >= 0) {
        snprintf(footer, sizeof(footer), "%s %d%%", message, progress);
    } else {
        snprintf(footer, sizeof(footer), "%s", message);
    }

    for (band_y = 0; band_y < HEIGHT; band_y += BAND_HEIGHT) {
        band_end = band_y + BAND_HEIGHT < HEIGHT ? band_y + BAND_HEIGHT : HEIGHT;
        rectangle(0, band_y, WIDTH, band_end - band_y, 0x0863);
        centered("ETOS RECOVERY", 86, 4, 0xffff);
        for (int i = 0; i < 2; ++i) {
            const int top = 144 + 82 * i;
            const int scale = strlen(title[i]) <= 19 ? 3 : 2;
            rectangle(58, top, 350, 66, selection == i ? 0x2472 : 0x1927);
            centered(title[i], top + (scale == 3 ? 11 : 14), scale, 0xffff);
            centered(state[i], top + 41, 2, 0xbdf7);
        }
        if (selection >= 0) {
            rectangle(78, 310, 310, 51, 0x67fd);
        }
        centered(footer, 324, 3, selection >= 0 ? 0x0863 : 0x67fd);
        if (progress >= 0) {
            rectangle(98, 361, 270, 6, 0x1927);
            rectangle(98, 361, 270 * progress / 100, 6, 0x67fd);
        } else if (touch && strcmp(message, "CONNECT USB") == 0) {
            centered("TAP A SYSTEM TO START", 368, 2, 0xbdf7);
        } else if (strcmp(message, "SHARED STORAGE ERROR") == 0) {
            centered("BACK UP VIA USB", 368, 2, 0xbdf7);
        }
        if (esp_lcd_panel_draw_bitmap(panel, 0, band_y, WIDTH, band_end, pixels) != ESP_OK ||
            xSemaphoreTake(transfer_done, pdMS_TO_TICKS(150)) != pdTRUE) {
            panel = NULL;
            return;
        }
    }
}

int recovery_screen_poll(void)
{
    if (!touch || !panel || esp_lcd_touch_read_data(touch) != ESP_OK) {
        return -1;
    }
    esp_lcd_touch_point_data_t point;
    uint8_t count = 0;
    if (esp_lcd_touch_get_data(touch, &point, &count, 1) != ESP_OK) {
        return -1;
    }
    const bool tap = count && !pressed;
    pressed = count != 0;
    if (tap && point.x >= 58 && point.x < 408) {
        if (point.y >= 144 && point.y < 210) {
            return 0;
        }
        if (point.y >= 226 && point.y < 292) {
            return 1;
        }
        if (point.x >= 78 && point.x < 388 && point.y >= 310 && point.y < 361) {
            return RECOVERY_TOUCH_CONFIRM;
        }
    }
    return -1;
}
