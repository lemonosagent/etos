#pragma once
#include <atomic>
#include <string>
#include "esp_http_server.h"

namespace esp_brookesia::system::core { class System; }

namespace watch::config_portal {
// Start/stop are serialized by the shared listener's lifecycle mutex. HTTP
// handlers run on the listener task; credentials live until stop has joined it.
esp_err_t register_routes(httpd_handle_t server, esp_brookesia::system::core::System &system,
                          const std::atomic_bool &stopping);
void close();
std::string code();
bool install_running();
}
