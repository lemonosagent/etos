#include "shell_state.hpp"

#include <array>

namespace watch::app {

constexpr uint32_t KEY_COLOR = ui::SURFACE_1;

lv_obj_t *keyboard_key(lv_obj_t *parent, const char *title, int width, int x, int y, uint32_t color)
{
    auto *key = button(parent, title, color);
    place(key, width, 48, x, y);
    lv_obj_set_style_radius(key, 13, LV_PART_MAIN);
    lv_obj_set_style_pad_all(key, 0, LV_PART_MAIN);
    lv_obj_set_style_bg_color(key, lv_color_hex(ui::SURFACE_2), LV_STATE_PRESSED);
    lv_obj_remove_flag(key, LV_OBJ_FLAG_CLICK_FOCUSABLE);
    lv_obj_set_ext_click_area(key, 2);
    return key;
}

void PasswordKeyboard::create(lv_obj_t *parent)
{
    field = lv_textarea_create(parent);
    lv_obj_remove_flag(field, LV_OBJ_FLAG_GESTURE_BUBBLE);
    place(field, 270, 50, -30, 112);
    lv_textarea_set_one_line(field, true);
    lv_obj_set_scrollbar_mode(field, LV_SCROLLBAR_MODE_OFF);
    lv_textarea_set_password_show_time(field, 0);
    lv_textarea_set_max_length(field, 64);
    lv_obj_set_style_text_font(field, ui_font(ui::FONT_BODY), LV_PART_MAIN);
    lv_obj_set_style_text_color(field, lv_color_hex(FOREGROUND), LV_PART_MAIN);
    lv_obj_set_style_text_color(field, lv_color_hex(MUTED), LV_PART_TEXTAREA_PLACEHOLDER);
    lv_obj_set_style_bg_color(field, lv_color_hex(SURFACE), LV_PART_MAIN);
    lv_obj_set_style_border_color(field, lv_color_hex(KEY_CONTROL), LV_PART_MAIN);
    lv_obj_set_style_border_width(field, 1, LV_PART_MAIN);
    lv_obj_set_style_radius(field, 14, LV_PART_MAIN);
    lv_obj_set_style_pad_hor(field, 13, LV_PART_MAIN);
    lv_obj_set_style_pad_ver(field, 11, LV_PART_MAIN);

    visibility = keyboard_key(parent, LV_SYMBOL_EYE_OPEN, 51, 134, 112, KEY_CONTROL);
    lv_obj_set_height(visibility, 50);
    lv_obj_add_event_cb(visibility, [](lv_event_t *event) {
        auto &keyboard = *static_cast<PasswordKeyboard *>(lv_event_get_user_data(event));
        keyboard.set_masked(!lv_textarea_get_password_mode(keyboard.field));
    }, LV_EVENT_SHORT_CLICKED, this);

    hint = label(parent, "", ui::FONT_BODY, ui::SEMANTIC_WARN);
    lv_obj_set_width(hint, 356);
    lv_obj_set_style_text_align(hint, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_align(hint, LV_ALIGN_TOP_MID, 0, 166);
    lv_obj_add_event_cb(field, [](lv_event_t *event) {
        auto &keyboard = *static_cast<PasswordKeyboard *>(lv_event_get_user_data(event));
        text_if_changed(keyboard.hint, "");
    }, LV_EVENT_VALUE_CHANGED, this);

    constexpr int key_width = 39;
    constexpr int key_pitch = 44;
    constexpr std::array row_lengths{10, 9, 7};
    size_t index = 0;
    for (size_t row = 0; row < row_lengths.size(); ++row) {
        for (int column = 0; column < row_lengths[row]; ++column) {
            const int x = column * key_pitch - (row_lengths[row] - 1) * key_pitch / 2;
            auto *key = keyboard_key(parent, "", key_width, x, 194 + static_cast<int>(row) * 57, KEY_COLOR);
            key_labels[index++] = lv_obj_get_child(key, 0);
            lv_obj_add_event_cb(key, [](lv_event_t *event) {
                auto &keyboard = *static_cast<PasswordKeyboard *>(lv_event_get_user_data(event));
                auto *caption = lv_obj_get_child(lv_event_get_target_obj(event), 0);
                lv_textarea_add_char(keyboard.field, static_cast<unsigned char>(lv_label_get_text(caption)[0]));
            }, LV_EVENT_SHORT_CLICKED, this);
        }
    }

    shift = keyboard_key(parent, LV_SYMBOL_UP, 52, -178, 308, KEY_CONTROL);
    lv_obj_add_event_cb(shift, [](lv_event_t *event) {
        auto &keyboard = *static_cast<PasswordKeyboard *>(lv_event_get_user_data(event));
        switch (keyboard.page) {
        case KeyboardPage::Lowercase: keyboard.set_page(KeyboardPage::Uppercase); break;
        case KeyboardPage::Uppercase: keyboard.set_page(KeyboardPage::Lowercase); break;
        case KeyboardPage::Numbers: keyboard.set_page(KeyboardPage::Symbols); break;
        case KeyboardPage::Symbols: keyboard.set_page(KeyboardPage::Numbers); break;
        }
    }, LV_EVENT_SHORT_CLICKED, this);

    auto *erase = keyboard_key(parent, LV_SYMBOL_BACKSPACE, 52, 178, 308, KEY_CONTROL);
    const auto erase_character = [](lv_event_t *event) {
        auto &keyboard = *static_cast<PasswordKeyboard *>(lv_event_get_user_data(event));
        lv_textarea_delete_char(keyboard.field);
    };
    lv_obj_add_event_cb(erase, erase_character, LV_EVENT_SHORT_CLICKED, this);
    lv_obj_add_event_cb(erase, erase_character, LV_EVENT_LONG_PRESSED, this);
    lv_obj_add_event_cb(erase, erase_character, LV_EVENT_LONG_PRESSED_REPEAT, this);
    mode = keyboard_key(parent, "123", 59, -105, 368, KEY_CONTROL);
    lv_obj_add_event_cb(mode, [](lv_event_t *event) {
        auto &keyboard = *static_cast<PasswordKeyboard *>(lv_event_get_user_data(event));
        const bool alphabet = keyboard.page == KeyboardPage::Lowercase || keyboard.page == KeyboardPage::Uppercase;
        keyboard.set_page(alphabet ? KeyboardPage::Numbers : KeyboardPage::Lowercase);
    }, LV_EVENT_SHORT_CLICKED, this);
    auto *space = keyboard_key(parent, "", 82, -29, 368, KEY_COLOR);
    bind_locale(lv_obj_get_child(space, 0), words::space);
    lv_obj_add_event_cb(space, [](lv_event_t *event) {
        auto &keyboard = *static_cast<PasswordKeyboard *>(lv_event_get_user_data(event));
        lv_textarea_add_char(keyboard.field, ' ');
    }, LV_EVENT_SHORT_CLICKED, this);
    auto *join = keyboard_key(parent, "", 116, 76, 368, ACCENT);
    submit = lv_obj_get_child(join, 0);
    bind_action(join, LV_EVENT_SHORT_CLICKED, {Action::Join});
    reset();
}

void PasswordKeyboard::set_page(KeyboardPage next)
{
    constexpr std::array<std::string_view, 4> characters{
        "qwertyuiop" "asdfghjkl" "zxcvbnm",
        "QWERTYUIOP" "ASDFGHJKL" "ZXCVBNM",
        "1234567890" "@#%&*+-_=" ".,!?/:$",
        "1234567890" "\"'();<>[]" "\\^\x60{|}~",
    };
    page = next;
    const auto glyphs = characters[static_cast<size_t>(page)];
    for (size_t i = 0; i < key_labels.size(); ++i) {
        const char caption[]{glyphs[i], '\0'};
        lv_label_set_text(key_labels[i], caption);
    }
    const bool alphabet = page == KeyboardPage::Lowercase || page == KeyboardPage::Uppercase;
    const char *shift_caption = LV_SYMBOL_UP;
    if (page == KeyboardPage::Numbers) {
        shift_caption = "#+=";
    } else if (page == KeyboardPage::Symbols) {
        shift_caption = "123";
    }
    lv_label_set_text(lv_obj_get_child(shift, 0), shift_caption);
    lv_obj_set_style_text_color(lv_obj_get_child(shift, 0),
                                lv_color_hex(page == KeyboardPage::Uppercase ? ACCENT : FOREGROUND), LV_PART_MAIN);
    lv_label_set_text(lv_obj_get_child(mode, 0), alphabet ? "123" : "ABC");
}

void PasswordKeyboard::set_masked(bool masked)
{
    lv_textarea_set_password_mode(field, masked);
    auto *icon = lv_obj_get_child(visibility, 0);
    lv_label_set_text(icon, masked ? LV_SYMBOL_EYE_OPEN : LV_SYMBOL_EYE_CLOSE);
    lv_obj_set_style_text_color(icon, lv_color_hex(masked ? FOREGROUND : ACCENT), LV_PART_MAIN);
}

void PasswordKeyboard::reset()
{
    lv_textarea_set_text(field, "");
    text_if_changed(hint, "");
    set_masked(true);
    set_page(KeyboardPage::Lowercase);
}

} // namespace watch::app
