#pragma once

#include <cstddef>

namespace esp_brookesia::system::core { class System; }

namespace watch::app_index {
using Progress = void (*)(std::size_t completed, std::size_t total);

void register_bundled(esp_brookesia::system::core::System &system);
void register_installed(esp_brookesia::system::core::System &system, Progress progress = nullptr);
}
