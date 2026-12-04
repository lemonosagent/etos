# Adapt the pinned System Core storage paths in the build directory. Installation
# and uninstall continue through the upstream package manager.
idf_component_get_property(core_dir espressif__brookesia_system_core COMPONENT_DIR)
idf_component_get_property(core_target espressif__brookesia_system_core COMPONENT_LIB)
set(core_storage "${core_dir}/src/system/storage.cpp")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${core_storage}")
file(READ "${core_storage}" contents)
set(contents "#include \"app_storage.hpp\"\n${contents}")

function(watch_replace_core_text old new)
    string(FIND "${contents}" "${old}" offset)
    if(offset EQUAL -1)
        message(FATAL_ERROR "Review watch integration for updated System Core source")
    endif()
    string(REPLACE "${old}" "${new}" updated "${contents}")
    set(contents "${updated}" PARENT_SCOPE)
endfunction()

watch_replace_core_text(
    [[const auto root = (std::filesystem::path(volume.root_path) / DIR_APPS / std::string(manifest_id)).lexically_normal();]]
    [[const auto root = watch::storage::app_data_path(volume.root_path, manifest_id).lexically_normal();]]
)

foreach(kind DIR_CACHE DIR_DATA DIR_FILES)
    watch_replace_core_text(
        "return root / DIR_APPS / std::string(manifest_id) / ${kind};"
        "return watch::storage::app_data_path(root, manifest_id) / ${kind};"
    )
endforeach()

watch_replace_core_text(
    [[    if (paths.internal.available) {
        for (const auto &dir : {]]
    [[    if (paths.internal.available) {
        auto migrated = watch::storage::migrate_legacy_data(storage_layout_.internal.root_path, manifest_id);
        if (!migrated) {
            return std::unexpected("Failed to migrate app data: " + migrated.error());
        }
        for (const auto &dir : {]]
)
watch_replace_core_text(
    [[        if (dirs.available) {
            for (const auto &dir : {]]
    [[        if (dirs.available) {
            auto migrated = watch::storage::migrate_legacy_data(volume.root_path, manifest_id);
            if (!migrated) {
                return std::unexpected("Failed to migrate app data: " + migrated.error());
            }
            for (const auto &dir : {]]
)

function(watch_use_core_source original filename)
    set(generated "${CMAKE_CURRENT_BINARY_DIR}/watch_system_core/${filename}")
    file(CONFIGURE OUTPUT "${generated}" CONTENT "${contents}" @ONLY)
    get_target_property(core_sources "${core_target}" SOURCES)
    list(FIND core_sources "${original}" source_index)
    if(source_index EQUAL -1)
        message(FATAL_ERROR "System Core source missing from target: ${original}")
    endif()
    list(REMOVE_AT core_sources ${source_index})
    list(APPEND core_sources "${generated}")
    set_property(TARGET "${core_target}" PROPERTY SOURCES "${core_sources}")
endfunction()

watch_use_core_source("${core_storage}" storage.cpp)
target_include_directories("${core_target}" PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../main")
include("${CMAKE_CURRENT_LIST_DIR}/app_failure.cmake")

# Keep the installed manifest, but close the VM after stop and GUI cleanup.
set(core_manager "${core_dir}/src/app/manager.cpp")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${core_manager}")
file(READ "${core_manager}" contents)
set(contents "#include <new>
#include \"system_apps.hpp\"
#include \"app_slots.hpp\"
namespace watch::ui { void set_scroll_cache_active(bool active); }
${contents}")
watch_replace_core_text(
    [[    manifest.kind = AppKind::Native;]]
    [[    if (watch::system_apps::reserved(manifest.id)) return std::unexpected("Reserved system application");
    manifest.kind = AppKind::Native;]]
)
watch_replace_core_text(
    [[    if (manifest.id.empty()) {
        return std::unexpected("Runtime app manifest id is empty");]]
    [[    if (watch::system_apps::reserved(manifest.id) &&
            (manifest.id == watch::system_apps::settings || manifest.app_path != watch::system_apps::directory(manifest.id))) {
        return std::unexpected("Reserved system application");
    }
    if (manifest.id.empty()) {
        return std::unexpected("Runtime app manifest id is empty");]]
)
watch_replace_core_text(
    [[    auto storage_result = impl_->ensure_app_storage_paths(manifest.id);
    if (!storage_result) {
        return std::unexpected(storage_result.error());
    }]]
    [[    if (!watch::app_slots::defer_storage_init.load()) {
        auto storage_result = impl_->ensure_app_storage_paths(manifest.id);
        if (!storage_result) {
            return std::unexpected(storage_result.error());
        }
    }]]
)
watch_replace_core_text(
    [[    if (record.info.manifest.kind == AppKind::Runtime) {
        const auto service_failures = detail::evaluate_service_requirements(]]
    [[    if (record.info.manifest.kind == AppKind::Runtime) {
        if (!watch::app_slots::launch_ready.load()) {
            return std::unexpected("Watch is starting; retry once the watch face appears");
        }
        if (auto storage_result = impl_->ensure_app_storage_paths(record.info.manifest.id); !storage_result) {
            record.info.last_error = storage_result.error();
            on_app_start_failed(record.info, storage_result.error());
            return std::unexpected(storage_result.error());
        }
        const auto service_failures = detail::evaluate_service_requirements(]]
)
watch_replace_core_text(
    [[    std::filesystem::path runtime_app_path;]]
    [[    if (watch::system_apps::reserved(record.info.manifest.id)) {
        return std::unexpected("System applications cannot be uninstalled");
    }
    std::filesystem::path runtime_app_path;]]
)
# The GUI task holds the LVGL lock while dropping the list snapshots.
# Report allocation failure to the caller before the scheduler discards it.
watch_replace_core_text(
    [[    auto gui_prepare_result = impl_->run_task_sync<std::expected<void, std::string>>(
                                  SYSTEM_GUI_TASK_GROUP,
    [this, &record]() -> std::expected<void, std::string> {]]
    [[    const auto prepare_gui = [this, &record]() -> std::expected<void, std::string> {]]
)
watch_replace_core_text(
    [[        log_gui_profile("total", gui_profile_started_at);
        return {};
    },
    std::unexpected("Failed to post app GUI prepare task")
                              );]]
    [[        log_gui_profile("total", gui_profile_started_at);
        return {};
    };
    auto gui_prepare_result = impl_->run_task_sync<std::expected<void, std::string>>(
        SYSTEM_GUI_TASK_GROUP,
        [this, &record, &prepare_gui]() -> std::expected<void, std::string> {
            try {
                watch::ui::set_scroll_cache_active(false);
                return prepare_gui();
            } catch (const std::bad_alloc &) {
                try {
                    if (impl_->unload_gui(record)) {
                        impl_->unregister_app_gui_resources(record);
                    }
                } catch (const std::bad_alloc &) {
                    // A cleanup allocation must not keep the caller waiting.
                }
                return std::unexpected("Out of memory");
            }
        },
        std::unexpected("Failed to post app GUI prepare task")
    );]]
)
# Uninstalling a live app must run its uninstall hook in the same VM after stop.
watch_replace_core_text(
    [[using SteadyClock = std::chrono::steady_clock;]]
    [[thread_local const AppInfo *uninstalling_app = nullptr;
using SteadyClock = std::chrono::steady_clock;]]
)
watch_replace_core_text(
    [[        auto stop_result = stop_app(app_id);]]
    [[        const auto previous = std::exchange(uninstalling_app, &record.info);
        lib_utils::FunctionGuard restore([previous] { uninstalling_app = previous; });
        auto stop_result = stop_app(app_id);]]
)
# A previously stopped or never-started app has no VM. Load its entry to resolve
# the optional uninstall hook without invoking the foreground on_start lifecycle
# callback, skipping when an in-place upgrade has already moved the directory.
watch_replace_core_text(
    [[        auto lifecycle_result = impl_->call_runtime_lifecycle(record, LIFECYCLE_ON_UNINSTALL);]]
    [[        std::expected<void, std::string> lifecycle_result;
        if ((record.info.state == AppState::Stopped || record.info.state == AppState::Installed) &&
                !record.runtime_loaded) {
            auto dir_info = service::helper::Storage::fs_stat(record.info.manifest.app_path, 2000);
            if (dir_info && dir_info->exists) {
                lifecycle_result = impl_->ensure_runtime_loaded(record);
                if (lifecycle_result) {
                    lifecycle_result = impl_->runtime_->start_app(*record.runtime_app_id);
                }
            }
        }
        if (lifecycle_result && record.runtime_loaded) {
            lifecycle_result = impl_->call_runtime_lifecycle(record, LIFECYCLE_ON_UNINSTALL);
        }]]
)
watch_replace_core_text(
    [[        BROOKESIA_LOGE("App GUI cleanup failed; GSP resources stay owned: %1%", cleanup_result.error());
        return cleanup_result;]]
    [[        if (record.info.manifest.kind == AppKind::Runtime) {
            impl_->unload_runtime(record);
        }
        {
            std::lock_guard lock(impl_->app_records_mutex_);
            if (impl_->active_app_id_ == app_id) {
                impl_->active_app_id_ = INVALID_APP_ID;
            }
        }
        on_app_stop_failed(record.info, cleanup_result.error());
        BROOKESIA_LOGE("App GUI cleanup failed; GSP resources stay owned: %1%", cleanup_result.error());
        return cleanup_result;]]
)
watch_replace_core_text(
    [[    if (!stop_result) {
        record.info.state = AppState::Error;]]
    [[    if (record.info.manifest.kind == AppKind::Runtime &&
            (uninstalling_app != &record.info || !stop_result)) {
        impl_->unload_runtime(record);
    }
    if (!stop_result) {
        record.info.state = AppState::Error;]]
)
include("${CMAKE_CURRENT_LIST_DIR}/app_state.cmake")

set(core_package "${core_dir}/src/app/package.cpp")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${core_package}")
file(READ "${core_package}" contents)
set(contents "#include \"system_apps.hpp\"
#include \"app_slots.hpp\"
#include \"web_app_install.hpp\"
${contents}")
watch_replace_core_text(
    [[    auto result = service::helper::Storage::fs_read_text(path.generic_string(), STORAGE_FS_TIMEOUT_MS);]]
    [[    if (path.native().starts_with(watch::system_apps::root)) {
        auto file = watch::system_apps::resource(path.native());
        if (!file) return std::unexpected("Unknown firmware resource");
        return std::string(*file);
    }
    if (auto cached = watch::app_slots::cached_boot_file(path.native())) {
        return std::move(*cached);
    }
    auto result = service::helper::Storage::fs_read_text(path.generic_string(), STORAGE_FS_TIMEOUT_MS);]]
)
watch_replace_core_text(
    [[parse_central_directory(const std::vector<uint8_t> &zip_data)]]
    [[parse_central_directory(const std::vector<uint8_t> &zip_data, bool web_upload)]]
)
watch_replace_core_text(
    [[    size_t cursor = static_cast<size_t>(central_dir_offset);]]
    [[    if (central_dir_offset > eocd || central_dir_size > eocd - central_dir_offset ||
            total_entries > central_dir_size / 46) {
        return std::unexpected("Invalid ZIP central directory size");
    }
    if (web_upload && total_entries > watch::web_app_install::max_entries) {
        return std::unexpected("Web package contains more than 128 entries");
    }
    const size_t directory_end = central_dir_offset + central_dir_size;
    size_t expanded_size = 0;
    bool seen_manifest = false;
    size_t cursor = static_cast<size_t>(central_dir_offset);]]
)
watch_replace_core_text(
    [[check_range(cursor, 46, zip_data.size())]]
    [[check_range(cursor, 46, directory_end)]]
)
watch_replace_core_text(
    [[check_range(file_name_offset, static_cast<size_t>(file_name_len), zip_data.size())]]
    [[check_range(file_name_offset, static_cast<size_t>(file_name_len), directory_end)]]
)
watch_replace_core_text(
    [[        if (!check_range(cursor, advance, zip_data.size())) {]]
    [[        if (!entry.is_directory && entry.name == APP_MANIFEST_FILE) {
            if (seen_manifest) {
                return std::unexpected("Package contains duplicate manifest.json");
            }
            seen_manifest = true;
        }
        if (web_upload) {
            const size_t entry_size = entry.compression_method == ZIP_METHOD_STORE
                                      ? entry.compressed_size : entry.uncompressed_size;
            if (entry.name == APP_MANIFEST_FILE && entry_size > 16 * 1024) {
                return std::unexpected("Web package manifest exceeds 16 KiB");
            }
            if (entry_size > watch::web_app_install::max_entry_bytes ||
                    entry_size > watch::web_app_install::max_expanded_bytes - expanded_size) {
                return std::unexpected("Web package exceeds the decompressed size limit");
            }
            expanded_size += entry_size;
        }
        if (!check_range(cursor, advance, directory_end)) {]]
)
watch_replace_core_text(
    [[parse_central_directory(*zip_data)]]
    [[parse_central_directory(*zip_data, package_path == watch::web_app_install::staging_file)]]
)
watch_replace_core_text(
    [[    warn_unknown_manifest_fields(root, "json", std::array<std::string_view, 4> {
        "package",
        "runtime",
        "services",
        "gui",
    });]]
    [[    warn_unknown_manifest_fields(root, "json", std::array<std::string_view, 6> {
        "package",
        "runtime",
        "services",
        "gui",
        "settings",
        "standby_faces",
    });]]
)
watch_replace_core_text(
    [[    warn_unknown_manifest_fields(**runtime, "runtime", std::array<std::string_view, 4> {
        "type",
        "entry",
        "resource_dir",
        "arguments",
    });]]
    [[    warn_unknown_manifest_fields(**runtime, "runtime", std::array<std::string_view, 6> {
        "type",
        "entry",
        "resource_dir",
        "arguments",
        "launcher_icon",
        "launch_memory",
    });]]
)
watch_replace_core_text(
    [[    auto runtime_type = parse_backend_type(*runtime_type_string);]]
    [[    auto launch_memory = get_optional_string(**runtime, "runtime", "launch_memory", "normal");
    if (!launch_memory) {
        return std::unexpected(launch_memory.error());
    }
    if (*launch_memory != "normal" && *launch_memory != "high") {
        return std::unexpected("manifest.runtime.launch_memory must be normal or high");
    }
    auto launcher_icon = get_optional_string(**runtime, "runtime", "launcher_icon");
    if (!launcher_icon) {
        return std::unexpected(launcher_icon.error());
    }
    if (!launcher_icon->empty() &&
            (!is_safe_relative_path(*launcher_icon) || fs::path(*launcher_icon).extension() != ".png")) {
        return std::unexpected("manifest.runtime.launcher_icon must be a package-relative .png path");
    }
    auto runtime_type = parse_backend_type(*runtime_type_string);]]
)
watch_replace_core_text(
    [[    manifest.resource_dir = *resource_dir;]]
    [[    manifest.resource_dir = *resource_dir;
    manifest.icon_path = std::move(*launcher_icon);]]
)
watch_use_core_source("${core_package}" package.cpp)

set(core_install "${core_dir}/src/app/app.cpp")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${core_install}")
file(READ "${core_install}" contents)
set(contents "#include \"app_slots.hpp\"
#include <mutex>
${contents}")
watch_replace_core_text(
    [[    auto installed = find_app_by_manifest_id(*this, package_manifest->id);]]
    [[    if (watch::system_apps::reserved(package_manifest->id)) {
        return std::unexpected("System applications can only be updated with firmware");
    }
    if (!watch::app_slots::indexed.load()) return std::unexpected("Application index not ready; retry installation");
    std::unique_lock transaction(watch::app_slots::transaction_mutex, std::try_to_lock);
    if (!transaction.owns_lock()) return std::unexpected("Another app installation is in progress; retry");
    struct RosterSyncGuard {
        const System &sys;
        ~RosterSyncGuard() {
            if (watch::app_slots::roster_dirty.exchange(false) && watch::app_slots::indexed.load()) {
                watch::app_slots::sync_roster(sys);
            }
        }
    } roster_guard{*this};
    auto installed = find_app_by_manifest_id(*this, package_manifest->id);
    if (!installed) {
        unsigned extensions = 0;
        for (const auto &app : list_apps()) {
            if (app.manifest.kind == AppKind::Runtime && !watch::system_apps::reserved(app.manifest.id)) ++extensions;
        }
        if (watch::app_slots::removals_for_new(extensions)) {
            return std::unexpected(watch::app_slots::full_message(extensions));
        }
    }]]
)
watch_replace_core_text(
    [[    cleanup_staging();
    return *install_result;]]
    [[    cleanup_staging();
    watch::app_slots::roster_dirty.store(false);
    watch::app_slots::sync_roster(*this);
    return *install_result;]]
)
watch_use_core_source("${core_install}" app.cpp)

include("${CMAKE_CURRENT_LIST_DIR}/lua_resources.cmake")

# send_json already loops on short writes. ESP-IDF's Serial/JTAG driver queues
# each write as one ring-buffer item, including when a reply spans many packets.
idf_component_get_property(usb_dir espressif__brookesia_service_usb COMPONENT_DIR)
idf_component_get_property(core_target espressif__brookesia_service_usb COMPONENT_LIB)
set(usb_transport "${usb_dir}/src/transport_serial_jtag.cpp")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${usb_transport}")
file(READ "${usb_transport}" contents)
watch_replace_core_text(
    [[return usb_serial_jtag_write_bytes(buffer, size, pdMS_TO_TICKS(timeout_ms));]]
    [[constexpr size_t packet_bytes = 64;
        const size_t chunk = size < packet_bytes ? size : packet_bytes;
        return usb_serial_jtag_write_bytes(buffer, chunk, pdMS_TO_TICKS(timeout_ms));]]
)
watch_use_core_source("${usb_transport}" transport_serial_jtag.cpp)

set(usb_service "${usb_dir}/src/service_usb.cpp")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${usb_service}")
file(READ "${usb_service}" contents)
watch_replace_core_text([[#include <unordered_set>]] [[#include "usb_request_history.hpp"]])
watch_replace_core_text([[std::unordered_set<uint32_t> request_ids_;]] [[watch::UsbRequestHistory request_ids_;]])
watch_replace_core_text([[request_ids_.insert(static_cast<uint32_t>(*request_id)).second]]
                        [[request_ids_.remember(static_cast<uint32_t>(*request_id))]])
watch_use_core_source("${usb_service}" service_usb.cpp)
target_include_directories("${core_target}" PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../main")

include("${CMAKE_CURRENT_LIST_DIR}/storage_reads.cmake")
