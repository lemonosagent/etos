#pragma once

#include <cstddef>

namespace watch::web_app_install {
inline constexpr char staging_file[] = "/littlefs/.etos-web-install.bpk";
inline constexpr size_t max_upload_bytes = 512 * 1024;
inline constexpr size_t max_entries = 128;
inline constexpr size_t max_entry_bytes = 1024 * 1024;
inline constexpr size_t max_expanded_bytes = 4 * 1024 * 1024;
}
