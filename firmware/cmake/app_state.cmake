# The app task owns lifecycle callbacks. Other tasks can read app metadata
# directly, so hold the record mutex for copies and the matching writes.
# Keep callbacks, I/O and scheduler calls outside this mutex.
function(watch_lock_app_state mutex indent statements)
    string(REGEX REPLACE "\n" "\n    " nested "${statements}")
    watch_replace_core_text(
        "${indent}${statements}"
        "${indent}{\n${indent}    std::lock_guard lock(${mutex});\n${indent}    ${nested}\n${indent}}"
    )
    set(contents "${contents}" PARENT_SCOPE)
endfunction()

watch_replace_core_text(
    [[    if (record.info.state == AppState::Running) {
        return {};
    }

    if (record.info.manifest.kind == AppKind::Runtime) {]]
    [[    if (record.info.state == AppState::Starting || record.info.state == AppState::Stopping) {
        return std::unexpected("App transition already in progress");
    }
    if (record.info.state == AppState::Running || record.info.state == AppState::Paused) {
        const bool foreground = [&] {
            std::lock_guard lock(impl_->app_records_mutex_);
            return impl_->active_app_id_ == app_id;
        }();
        if (foreground) {
            if (record.info.state == AppState::Paused) return resume_app(app_id);
            return {};
        }
        // Restart an app whose old runtime is still running outside the foreground.
        if (auto stopped = stop_app(app_id); !stopped) return stopped;
    }

    if (record.info.manifest.kind == AppKind::Runtime) {]]
)
watch_replace_core_text(
    [[    auto &record = *record_result.value();
    if (record.info.manifest.kind == AppKind::Native && record.native_app && record.context) {
        auto result = record.native_app->on_resume(*record.context);]]
    [[    auto &record = *record_result.value();
    {
        std::lock_guard lock(impl_->app_records_mutex_);
        if (impl_->active_app_id_ != app_id) return std::unexpected("App is not in the foreground");
        if (record.info.state == AppState::Running) return {};
        if (record.info.state != AppState::Paused) return std::unexpected("App is not paused");
    }
    if (record.info.manifest.kind == AppKind::Native && record.native_app && record.context) {
        auto result = record.native_app->on_resume(*record.context);]]
)

watch_replace_core_text(
    [[    if (impl_->active_app_id_ == app_id) {
        impl_->active_app_id_ = INVALID_APP_ID;
    }
    auto hook_result = on_app_uninstalled(uninstalled_app);]]
    [[    auto hook_result = on_app_uninstalled(uninstalled_app);]]
)
watch_replace_core_text(
    [[    record.info.state = AppState::Stopped;
#if CONFIG_BROOKESIA_GUI_BACKEND_GSP]]
    [[#if CONFIG_BROOKESIA_GUI_BACKEND_GSP]]
)
watch_replace_core_text(
    [[    if (impl_->active_app_id_ == app_id) {
        impl_->active_app_id_ = INVALID_APP_ID;
    }
    BROOKESIA_LOGI(
        "App stopped:]]
    [[    {
        std::lock_guard lock(impl_->app_records_mutex_);
        record.info.state = AppState::Stopped;
        if (impl_->active_app_id_ == app_id) {
            impl_->active_app_id_ = INVALID_APP_ID;
        }
    }
    BROOKESIA_LOGI(
        "App stopped:]]
)

watch_replace_core_text(
    [[        record.info.state = AppState::Error;
        record.info.last_error = prepare_start_result.error();]]
    [[        {
            std::lock_guard lock(impl_->app_records_mutex_);
            if (!watch::is_app_memory_error(prepare_start_result.error())) record.info.state = AppState::Error;
            record.info.last_error = prepare_start_result.error();
        }]]
)
foreach(error gui_prepare_result start_result cleanup_result)
    watch_lock_app_state("impl_->app_records_mutex_" "        "
        "record.info.state = AppState::Error;\n        record.info.last_error = ${error}.error();")
endforeach()
watch_lock_app_state("impl_->app_records_mutex_" "    " [[record.info.state = AppState::Starting;
    record.info.last_error.clear();]])
watch_lock_app_state("impl_->app_records_mutex_" "    " [[record.info.state = AppState::Running;
    impl_->active_app_id_ = app_id;]])
watch_lock_app_state("impl_->app_records_mutex_" "    " [[record.info.state = AppState::Stopping;]])
watch_lock_app_state("impl_->app_records_mutex_" "    " [[record.info.state = AppState::Paused;]])
watch_lock_app_state("impl_->app_records_mutex_" "            " [[record.info.state = AppState::Error;
            record.info.last_error = hook_result.error();
            if (impl_->active_app_id_ == app_id) {
                impl_->active_app_id_ = INVALID_APP_ID;
            }]])
watch_lock_app_state("impl_->app_records_mutex_" "        " [[record.info.state = AppState::Error;
        record.info.last_error = stop_result.error();
        if (impl_->active_app_id_ == app_id) {
            impl_->active_app_id_ = INVALID_APP_ID;
        }]])
watch_lock_app_state("impl_->app_records_mutex_" "        " [[record.info.last_error = *error;]])
watch_lock_app_state("impl_->app_records_mutex_" "            " [[record.info.last_error = storage_result.error();]])
watch_lock_app_state("impl_->app_records_mutex_" "            " [[record.info.last_error = error;]])
watch_lock_app_state("impl_->app_records_mutex_" "                " [[(*owner)->info.last_error = shown.error();]])
watch_lock_app_state("impl_->app_records_mutex_" "            " [[(*owner)->info.last_error = show_result.error();]])

watch_replace_core_text(
    [[    const auto records = impl_->snapshot_app_records();
    apps.reserve(records.size());
    for (const auto &record : records) {]]
    [[    std::lock_guard lock(impl_->app_records_mutex_);
    apps.reserve(impl_->apps_.size());
    for (const auto &[_, record] : impl_->apps_) {]]
)
watch_replace_core_text(
    [[    auto result = impl_->get_record(app_id);
    if (!result) {
        return std::nullopt;
    }
    return result.value()->info;]]
    [[    std::lock_guard lock(impl_->app_records_mutex_);
    const auto record = impl_->apps_.find(app_id);
    return record == impl_->apps_.end() ? std::nullopt : std::optional(record->second->info);]]
)
watch_replace_core_text(
    [[    if (impl_->active_app_id_ == INVALID_APP_ID) {
        return std::nullopt;
    }
    return get_app(impl_->active_app_id_);]]
    [[    std::lock_guard lock(impl_->app_records_mutex_);
    const auto record = impl_->apps_.find(impl_->active_app_id_);
    return record == impl_->apps_.end() ? std::nullopt : std::optional(record->second->info);]]
)
watch_guard_app_manager()
watch_use_core_source("${core_manager}" manager.cpp)

set(core_gui "${core_dir}/src/system/gui.cpp")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${core_gui}")
file(READ "${core_gui}" contents)
watch_replace_core_text(
    [[    auto icon_result = register_app_icon_resource(record);
    if (!icon_result) {
        return icon_result;
    }]]
    [[    const auto &manifest = record.info.manifest;
    // The watch launcher resolves its PNG separately. An icon ID alone may
    // describe a glyph and color, so avoid discovering descriptors at boot.
    if (manifest.kind != AppKind::Runtime ||
            (!manifest.icon_path.empty() && std::filesystem::path(manifest.icon_path).extension() != ".png")) {
        auto icon_result = register_app_icon_resource(record);
        if (!icon_result) {
            return icon_result;
        }
    }]]
)
watch_replace_core_text(
    [[        apps_.erase(found);
    }
    if (active_app_id_ == app_id) {
        active_app_id_ = INVALID_APP_ID;
    }]]
    [[        apps_.erase(found);
        if (active_app_id_ == app_id) {
            active_app_id_ = INVALID_APP_ID;
        }
    }]]
)
watch_replace_core_text(
    [[        if (!record.gsp_suspended || (record.info.state != AppState::Running))]]
    [[        const bool running = [&] {
            std::lock_guard lock(impl_->app_records_mutex_);
            return record.info.state == AppState::Running;
        }();
        if (!record.gsp_suspended || !running)]]
)
watch_use_core_source("${core_gui}" gui.cpp)

set(core_lifecycle "${core_dir}/src/system/lifecycle.cpp")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${core_lifecycle}")
file(READ "${core_lifecycle}" contents)
watch_replace_core_text(
    [[        if (record.info.state == AppState::Running || record.info.state == AppState::Paused) {]]
    [[        const auto state = [&] {
            std::lock_guard lock(impl_->app_records_mutex_);
            return record.info.state;
        }();
        if (state == AppState::Running || state == AppState::Paused) {]]
)
watch_use_core_source("${core_lifecycle}" lifecycle.cpp)
