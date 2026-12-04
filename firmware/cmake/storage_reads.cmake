# GUI preloads use Storage.FsReadText even for binary image assets. Size the
# buffer through the open file so a large LittleFS directory is searched once.
idf_component_get_property(storage_dir espressif__brookesia_service_storage COMPONENT_DIR)
idf_component_get_property(core_target espressif__brookesia_service_storage COMPONENT_LIB)
set(storage_service "${storage_dir}/src/service_storage.cpp")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${storage_service}")
file(READ "${storage_service}" contents)
set(contents "#include \"freertos/FreeRTOS.h\"\n#include \"freertos/task.h\"\n${contents}")
watch_replace_core_text(
    [[    std::string result;
    std::error_code size_error;
    const auto expected_size = std::filesystem::file_size(path, size_error);
    if (!size_error) {
        if (expected_size > static_cast<uintmax_t>(result.max_size())) {
            return std::unexpected("Storage FS text file is too large: " + path.generic_string());
        }
        result.reserve(static_cast<size_t>(expected_size));
    }
    while (input) {
        input.read(reinterpret_cast<char *>(chunk.data()), static_cast<std::streamsize>(chunk.size()));
        const auto bytes_read = input.gcount();
        if (bytes_read > 0) {
            result.append(reinterpret_cast<char *>(chunk.data()), static_cast<size_t>(bytes_read));
        }
    }]]
    [[    std::string result;
    if (input.seekg(0, std::ios::end)) {
        const auto expected_size = input.tellg();
        if (!input.seekg(0, std::ios::beg)) {
            return std::unexpected("Failed to rewind file: " + path.generic_string());
        }
        if (expected_size >= 0) {
            if (static_cast<uintmax_t>(expected_size) > result.max_size()) {
                return std::unexpected("Storage FS text file is too large: " + path.generic_string());
            }
            result.reserve(static_cast<size_t>(expected_size));
        }
    } else {
        input.clear();
    }
    // A sequence of small image reads can otherwise keep the scheduler's
    // idle task from running between assets.
    vTaskDelay(1);
    constexpr size_t yield_interval = 64 * 1024;
    size_t bytes_since_yield = 0;
    while (input) {
        input.read(reinterpret_cast<char *>(chunk.data()), static_cast<std::streamsize>(chunk.size()));
        const auto bytes_read = input.gcount();
        if (bytes_read > 0) {
            const auto count = static_cast<size_t>(bytes_read);
            result.append(reinterpret_cast<char *>(chunk.data()), count);
            bytes_since_yield += count;
            if (bytes_since_yield >= yield_interval) {
                vTaskDelay(1);
                bytes_since_yield = 0;
            }
        }
    }]]
)
watch_use_core_source("${storage_service}" service_storage.cpp)
