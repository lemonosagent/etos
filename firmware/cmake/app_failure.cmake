# Keep synchronous callers and lifecycle cleanup running when an app task throws.
set(core_impl "${core_dir}/src/private/system/impl.hpp")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${core_impl}")
file(READ "${core_impl}" contents)
set(contents "#include \"app_failure.hpp\"\n${contents}")
watch_replace_core_text([[extern thread_local lib_utils::TaskSchedulerGroup current_system_task_group;]]
    [[extern thread_local std::string_view current_system_task_group;]])
watch_replace_core_text([[    {
        if (is_current_task_domain(group) || !task_scheduler_ || !task_scheduler_->is_running()) {
            return fn();
        }]]
    [[    try
    {
        if (is_current_task_domain(group) || !task_scheduler_ || !task_scheduler_->is_running()) {
            return watch::run_app_operation(std::forward<Fn>(fn));
        }]])
watch_replace_core_text([[        auto result_promise = std::make_shared<boost::promise<Result>>();
        auto result_future = result_promise->get_future();
        auto task = [result_promise, fn = std::forward<Fn>(fn)]() mutable {
            result_promise->set_value(fn());
        };
        if (!task_scheduler_->post(std::move(task), nullptr, group)) {
            return std::move(post_error_result);
        }
        return result_future.get();
    }]]
    [[        auto result_promise = std::make_shared<boost::promise<Result>>();
        auto result_future = result_promise->get_future();
        // Only the queued task owns the promise. If dispatch drops the job,
        // the caller receives a broken promise instead of waiting forever.
        auto task = [promise = std::move(result_promise), fn = std::forward<Fn>(fn)]() mutable {
            promise->set_value(watch::run_app_operation(fn));
        };
        if (!task_scheduler_->post(std::move(task), nullptr, group)) {
            return std::move(post_error_result);
        }
        return result_future.get();
    }
    catch (const std::bad_alloc &) {
        return watch::app_task_failed(watch::AppTaskFailure::Memory, std::move(post_error_result));
    }
    catch (...) {
        return watch::app_task_failed(watch::AppTaskFailure::Exception, std::move(post_error_result));
    }]])
set(core_private_headers "${CMAKE_CURRENT_BINARY_DIR}/watch_system_core/include")
file(CONFIGURE OUTPUT "${core_private_headers}/private/system/impl.hpp" CONTENT "${contents}" @ONLY)
target_include_directories("${core_target}" BEFORE PRIVATE "${core_private_headers}")

set(core_task "${core_dir}/src/system/task.cpp")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${core_task}")
file(READ "${core_task}" contents)
watch_replace_core_text([[thread_local lib_utils::TaskScheduler::Group current_system_task_group;]]
    [[thread_local std::string_view current_system_task_group;]])
watch_replace_core_text([[System::Impl::make_task_group_config(
    const lib_utils::TaskScheduler::Group &group,]]
    [[System::Impl::make_task_group_config(
    const lib_utils::TaskScheduler::Group &,]])
watch_replace_core_text([[        [this, group, use_gui_thread_guard, use_gui_runtime_gate, use_app_callback_gate](
            const lib_utils::TaskScheduler::Group &,]]
    [[        [this, use_gui_thread_guard, use_gui_runtime_gate, use_app_callback_gate](
            const lib_utils::TaskScheduler::Group &group,]])
watch_replace_core_text([[        current_system_task_group.clear();]]
    [[        current_system_task_group = {};]])
watch_use_core_source("${core_task}" task.cpp)

# Apply to the manager already loaded by retain_app_data.cmake.
function(watch_guard_app_manager)
    watch_replace_core_text([[    MessageDialogOptions options{
        .text = "Failed to " + std::string(action) + " " + get_lifecycle_app_name(info),]]
        [[    // Recovery and retry reporting are handled by the shell for memory pressure.
    if (watch::is_app_memory_error(error)) return;
    MessageDialogOptions options{
        .text = "Failed to " + std::string(action) + " " + get_lifecycle_app_name(info),]])
    watch_replace_core_text([[    auto prepare_start_result = on_prepare_app_start(app_id);]]
        [[    auto prepare_start_result = watch::run_app_operation([&] { return on_prepare_app_start(app_id); });]])
    watch_replace_core_text([[    auto transition_result = impl_->show_app_launch_transition(record, options);]]
        [[    auto transition_result = watch::run_app_operation([&] {
        return impl_->show_app_launch_transition(record, options);
    });]])
    watch_replace_core_text([[    if (!gui_prepare_result) {
        {
            std::lock_guard lock(impl_->app_records_mutex_);
            record.info.state = AppState::Error;
            record.info.last_error = gui_prepare_result.error();
        }
        on_app_start_failed(record.info, gui_prepare_result.error());
        show_lifecycle_error_dialog(*this, record.info, "start", LIFECYCLE_ON_START, gui_prepare_result.error());
        return gui_prepare_result;
    }

    std::expected<void, std::string> start_result = {};
    if (record.info.manifest.kind == AppKind::Native) {]]
        [[    auto start_result = watch::run_app_operation([&]() -> std::expected<void, std::string> {
    if (!gui_prepare_result) return std::move(gui_prepare_result);
    std::expected<void, std::string> start_result;
    if (record.info.manifest.kind == AppKind::Native) {]])
    watch_replace_core_text([[    if (!start_result) {
        impl_->cleanup_app_transient_resources(record);]]
        [[    return start_result;
    });

    if (!start_result) {
        impl_->cleanup_app_transient_resources(record);]])
    watch_replace_core_text([[    auto hook_result = on_app_started(record.info);]]
        [[    auto hook_result = watch::run_app_operation([&] { return on_app_started(record.info); });]])
    watch_replace_core_text([[    std::expected<void, std::string> stop_result = {};]]
        [[    auto stop_result = watch::run_app_operation([&]() -> std::expected<void, std::string> {
    std::expected<void, std::string> stop_result;]])
    watch_replace_core_text([[        record.runtime_started = false;
    }
    auto cleanup_result = impl_->run_task_sync]]
        [[    }
    return stop_result;
    });
    record.runtime_started = false;
    auto cleanup_result = impl_->run_task_sync]])
    set(contents "${contents}" PARENT_SCOPE)
endfunction()
