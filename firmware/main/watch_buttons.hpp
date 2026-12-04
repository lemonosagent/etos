#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

namespace watch {
enum class ButtonEvent : uint8_t {
    PowerSingle, PowerDouble, PowerHold, BootSingle, BootDouble, BootHold, PowerMenu,
};
inline constexpr size_t BUTTON_GESTURES = static_cast<size_t>(ButtonEvent::PowerMenu);
enum class ButtonBinding : uint8_t { None, Display, Launcher, Quick, Back, App, Count };
enum class BottomMode : uint8_t { Visible, Hidden, Disabled, Inherit };
inline constexpr std::array DEFAULT_BUTTONS{
    ButtonBinding::Display, ButtonBinding::Quick, ButtonBinding::None,
    ButtonBinding::Launcher, ButtonBinding::Back, ButtonBinding::None,
};

class ButtonGestures {
public:
    template <typename Emit>
    void sample(uint32_t now, bool power, bool boot, Emit emit)
    {
        const std::array levels{power, boot};
        if (!armed_) {
            // Ignore buttons held across boot or standby wake until both have settled at rest.
            if (power || boot || !release_seen_) {
                released_at_ = now;
                release_seen_ = !power && !boot;
            }
            armed_ = release_seen_ && (now - released_at_ >= DEBOUNCE_MS);
            return;
        }

        std::array<bool, 2> changed{};
        for (size_t i = 0; i < keys_.size(); ++i) {
            auto &key = keys_[i];
            if (key.raw != levels[i]) {
                key.raw = levels[i];
                key.raw_since = now;
            }
            if (key.down != key.raw && now - key.raw_since >= DEBOUNCE_MS) {
                key.down = key.raw;
                changed[i] = true;
            }
        }

        if (keys_[0].down && keys_[1].down) {
            if (!chord_) {
                chord_ = true;
                for (auto &key : keys_) {
                    key.click_pending = false;
                    key.second_down = false;
                }
            }
            if (!power || !boot) {
                // Wait for a stable release; never fire on a sample where either pin is up.
                return;
            }
            if (!chord_active_) {
                // Once both presses pass debounce, count from the later physical edge.
                chord_since_ = now - std::min(now - keys_[0].raw_since, now - keys_[1].raw_since);
                chord_active_ = true;
                menu_sent_ = false;
            }
            if (!menu_sent_ && now - chord_since_ >= POWER_MENU_HOLD_MS) {
                menu_sent_ = true;
                emit(ButtonEvent::PowerMenu);
            }
            return;
        }
        if (chord_) {
            chord_active_ = false;
            chord_ = keys_[0].down || keys_[1].down || power || boot;
            return;
        }

        for (size_t i = 0; i < keys_.size(); ++i) {
            auto &key = keys_[i];
            const auto event = [i](uint8_t gesture) { return static_cast<ButtonEvent>(i * 3 + gesture); };
            if (key.click_pending && !key.second_down && !key.raw &&
                    now - key.released_at >= DOUBLE_MS && !(changed[i] && !key.down)) {
                emit(event(0));
                key.click_pending = false;
            }
            if (!changed[i]) {
                continue;
            }
            if (key.down) {
                key.pressed_at = key.raw_since;
                key.second_down = key.click_pending && key.pressed_at - key.released_at < DOUBLE_MS;
                if (key.click_pending && !key.second_down) {
                    emit(event(0));
                    key.click_pending = false;
                }
            } else if (key.raw_since - key.pressed_at >= HOLD_MS) {
                if (key.second_down) {
                    emit(event(0));
                }
                key.click_pending = false;
                key.second_down = false;
                emit(event(2));
            } else if (key.second_down) {
                key.second_down = false;
                key.click_pending = false;
                emit(event(1));
            } else {
                key.click_pending = true;
                key.released_at = key.raw_since;
            }
        }
    }

private:
    static constexpr uint32_t DEBOUNCE_MS = 24;
    static constexpr uint32_t DOUBLE_MS = 280;
    static constexpr uint32_t HOLD_MS = 700;
    static constexpr uint32_t POWER_MENU_HOLD_MS = 5000;

    struct Key {
        bool raw = false;
        bool down = false;
        bool click_pending = false;
        bool second_down = false;
        uint32_t raw_since = 0;
        uint32_t pressed_at = 0;
        uint32_t released_at = 0;
    };
    std::array<Key, 2> keys_{};
    uint32_t released_at_ = 0;
    uint32_t chord_since_ = 0;
    bool release_seen_ = false;
    bool armed_ = false;
    bool chord_ = false;
    bool chord_active_ = false;
    bool menu_sent_ = false;
};
} // namespace watch
