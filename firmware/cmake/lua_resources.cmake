# Profile each production VM with its original allocator. Keep the patch
# version-checked like the System Core adaptations above.
idf_component_get_property(lua_dir espressif__brookesia_runtime_lua COMPONENT_DIR)
idf_component_get_property(core_target espressif__brookesia_runtime_lua COMPONENT_LIB)
idf_component_get_property(lua_json_boost espressif__esp-boost COMPONENT_LIB)
target_link_libraries("${core_target}" PRIVATE "${lua_json_boost}")
set(lua_backend "${lua_dir}/src/backend.cpp")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${lua_backend}")
file(READ "${lua_backend}" contents)
watch_replace_core_text([[namespace esp_brookesia::runtime::lua {]]
    [[#include "lua_profile.hpp"
#include "lua_json.hpp"
#include "system_apps.hpp"

extern "C" const char watch_wifi_lua[] asm("_binary_watch_wifi_lua_start");

namespace esp_brookesia::runtime::lua {]])
watch_replace_core_text([[        lua_State *state = nullptr;]]
    [[        std::unique_ptr<watch::LuaProfile> profile;
        lua_State *state = nullptr;]])
watch_replace_core_text([[    lua_State *state = luaL_newstate();
    if (state == nullptr) {
        BROOKESIA_LOGE("Lua app load failed: create state failed, id(%1%)", id);
        return std::unexpected("Failed to create Lua state");
    }
    luaL_openlibs(state);

    Impl::AppRecord record;
    record.id = id;
    record.config = config;
    record.native_modules = impl_->native_modules_;
    record.state = state;
    record.app_state = AppState::Loaded;
    register_native_modules(state, record.native_modules);
    impl_->apps_.emplace(id, std::move(record));]]
    [[    Impl::AppRecord record;
    auto profile = std::make_unique<watch::LuaProfile>();
    std::unique_ptr<lua_State, decltype(&lua_close)> vm(luaL_newstate(), lua_close);
    if (!vm) return std::unexpected(watch::app_memory_error);
    profile->attach(vm.get());
    record.id = id;
    record.config = config;
    record.native_modules = impl_->native_modules_;
    record.state = vm.get();
    record.app_state = AppState::Loaded;
    lua_pushcfunction(vm.get(), [](lua_State *state) {
        auto &modules = *static_cast<std::vector<NativeModule> *>(lua_touserdata(state, 1));
        luaL_openlibs(state);
        watch::lua_json::install(state);
        lua_getglobal(state, "package");
        lua_getfield(state, -1, "preload");
        lua_pushcfunction(state, [](lua_State *vm) -> int {
            if (luaL_loadstring(vm, watch_wifi_lua) != LUA_OK) return lua_error(vm);
            lua_call(vm, 0, 1);
            return 1;
        });
        lua_setfield(state, -2, "watch_wifi");
        lua_pop(state, 2);
        register_native_modules(state, modules);
        return 0;
    });
    lua_pushlightuserdata(vm.get(), &record.native_modules);
    if (profile->run(vm.get(), 1, 0, "bootstrap") != LUA_OK) {
        return std::unexpected(watch::app_memory_error);
    }
    auto inserted = impl_->apps_.emplace(id, std::move(record));
    inserted.first->second.profile = std::move(profile);
    vm.release();]])
watch_replace_core_text([[    lua_close(it->second.state);]]
    [[    const auto &profile = *it->second.profile;
    BROOKESIA_LOGI("Lua profile: app(%1%) peak_bytes(%2%) longest_call(%3%) elapsed_us(%4%)",
                   it->second.config.app_path, profile.peak_bytes, profile.longest_call, profile.longest_us);
    lua_close(it->second.state);]])
watch_replace_core_text([[    if (luaL_dofile(it->second.state, entry_path.c_str()) != LUA_OK) {]]
    [[    lua_pushcfunction(it->second.state, [](lua_State *state) -> int {
        const char *path = static_cast<const char *>(lua_touserdata(state, 1));
        int loaded;
        if (std::string_view(path).starts_with(watch::system_apps::root)) {
            auto script = watch::system_apps::resource(path);
            if (!script) return luaL_error(state, "Unknown firmware entry");
            loaded = luaL_loadbufferx(state, script->data(), script->size(), path, "t");
        } else {
            loaded = luaL_loadfile(state, path);
        }
        if (loaded != LUA_OK) {
            return lua_error(state);
        }
        lua_call(state, 0, 0);
        return 0;
    });
    lua_pushlightuserdata(it->second.state, const_cast<char *>(entry_path.c_str()));
    const int status = it->second.profile->run(it->second.state, 1, 0, "entry");
    if (it->second.profile->exceeded(status)) {
        if (status != LUA_OK) lua_pop(it->second.state, 1);
        it->second.app_state = AppState::Error;
        return std::unexpected(watch::LuaProfile::limit_error);
    }
    if (status != LUA_OK) {]])
watch_replace_core_text([[    lua_getglobal(state, std::string(module_name).c_str());
    if (!lua_istable(state, -1)) {
        lua_pop(state, 1);
        BROOKESIA_LOGW("Lua function call failed: id(%1%), module(%2%) not found", id, module_name);
        return std::unexpected("Lua module not found");
    }
    lua_getfield(state, -1, std::string(function_name).c_str());
    lua_remove(state, -2);
    if (!lua_isfunction(state, -1)) {
        lua_pop(state, 1);
        BROOKESIA_LOGW(
            "Lua function call failed: id(%1%), module(%2%), function(%3%) not found",
            id, module_name, function_name
        );
        return std::unexpected("Lua function not found");
    }
    for (const auto &arg : args) {
        push_native_value(state, arg);
    }
    if (lua_pcall(state, static_cast<int>(args.size()), 1, 0) != LUA_OK) {]]
    [[    const int status = it->second.profile->call(state, module_name, function_name, static_cast<int>(args.size()),
        [&args](lua_State *L) {
            for (const auto &arg : args) push_native_value(L, arg);
        });
    if (it->second.profile->exceeded(status)) {
        lua_pop(state, 1);
        return std::unexpected(watch::LuaProfile::limit_error);
    }
    if (status != LUA_OK) {]])
# Lua errors use longjmp. Protect native result conversion so an allocation
# failure unwinds the C++ argument/result objects before propagating to Lua.
watch_replace_core_text([[    NativeArgs args;
    const int argc = lua_gettop(state);]]
    [[    if (!lua_checkstack(state, 3)) return luaL_error(state, "Lua result stack exhausted");
    auto converted = watch::try_app_task([&] {
    NativeArgs args;
    const int argc = lua_gettop(state);]])
watch_replace_core_text([[    if (!result) {
        return luaL_error(state, "%s", result.error().c_str());
    }
    push_native_value(state, result.value());
    return 1;]]
    [[    if (result) {
        lua_pushcfunction(state, [](lua_State *L) -> int {
            push_native_value(L, *static_cast<const NativeValue *>(lua_touserdata(L, 1)));
            return 1;
        });
        lua_pushlightuserdata(state, &result.value());
    } else {
        lua_pushcfunction(state, [](lua_State *L) -> int {
            const char *error = static_cast<const char *>(lua_touserdata(L, 1));
            return luaL_error(L, "%s", error);
        });
        lua_pushlightuserdata(state, const_cast<char *>(result.error().c_str()));
    }
    return lua_pcall(state, 1, 1, 0);
    });
    if (!converted) return watch::LuaProfile::raise_native_error(state, converted.error());
    return *converted != LUA_OK ? lua_error(state) : 1;]])
watch_replace_core_text([[std::string error = lua_tostring(it->second.state, -1);]]
    [[std::string error = lua_type(it->second.state, -1) == LUA_TSTRING ?
                            lua_tostring(it->second.state, -1) : "Lua entry returned a non-string error";]])
watch_replace_core_text([[std::string error = lua_tostring(state, -1);]]
    [[std::string error = lua_type(state, -1) == LUA_TSTRING ?
                            lua_tostring(state, -1) : "Lua callback returned a non-string error";]])
watch_use_core_source("${lua_backend}" backend.cpp)
target_include_directories("${core_target}" PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../main")

# Reserve the runtime manager's records before loading a VM. Otherwise an
# allocation failure after backend load can leave a VM with no owning app ID.
idf_component_get_property(runtime_dir espressif__brookesia_runtime_manager COMPONENT_DIR)
idf_component_get_property(core_target espressif__brookesia_runtime_manager COMPONENT_LIB)
set(runtime_manager "${runtime_dir}/src/runtime.cpp")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${runtime_manager}")
file(READ "${runtime_manager}" contents)
set(contents "#include \"app_failure.hpp\"\n${contents}")
watch_replace_core_text([[    backend.value()->set_native_modules(impl_->function_bridge_->get_modules_for_app(id));
    auto result = backend.value()->load_app(id, config);]]
    [[    const BackendType backend_type = backend.value()->get_type();
    auto result = watch::run_app_operation([&]() -> std::expected<void, std::string> {
        backend.value()->set_native_modules(impl_->function_bridge_->get_modules_for_app(id));
        RuntimeApp app;
        app.id = id;
        app.config = config;
        app.state = AppState::Loaded;
        impl_->apps_.emplace(id, std::move(app));
        impl_->app_backend_types_.emplace(id, backend_type);
        return backend.value()->load_app(id, config);
    });]])
watch_replace_core_text([[    if (!result) {
        BROOKESIA_LOGE(
            "Load app failed: id(%1%), type(%2%), path(%3%), error(%4%)",]]
    [[    if (!result) {
        impl_->apps_.erase(id);
        impl_->app_backend_types_.erase(id);
        BROOKESIA_LOGE(
            "Load app failed: id(%1%), type(%2%), path(%3%), error(%4%)",]])
watch_replace_core_text([[    const BackendType backend_type = backend.value()->get_type();
    RuntimeApp app;
    app.id = id;
    app.config = config;
    app.state = AppState::Loaded;
    impl_->apps_.emplace(id, std::move(app));
    impl_->app_backend_types_.emplace(id, backend_type);
]] [[]])
watch_use_core_source("${runtime_manager}" runtime_manager.cpp)
target_include_directories("${core_target}" PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../main")

# Close a running app after a budget violation once its Lua stack unwinds.
# A queued close for an old VM must not stop a relaunched instance.
idf_component_get_property(core_target espressif__brookesia_system_core COMPONENT_LIB)
set(core_runtime "${core_dir}/src/runtime/runtime.cpp")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${core_runtime}")
file(READ "${core_runtime}" contents)
watch_replace_core_text([[    auto result = runtime_->call_function(*record.runtime_app_id, APP_MODULE_NAME, function_name, args);]]
    [[    auto result = watch::run_app_operation([&] {
        return runtime_->call_function(*record.runtime_app_id, APP_MODULE_NAME, function_name, args);
    });]])
watch_replace_core_text([[        if (is_missing_runtime_function_error(result.error())) {]]
    [[        if ((result.error() == "Watch Lua resource budget exceeded" || result.error() == watch::app_memory_error) &&
                (record.info.state == AppState::Running || record.info.state == AppState::Paused) &&
                function_name != LIFECYCLE_ON_STOP) {
            auto posted = post_task(SYSTEM_APP_TASK_GROUP,
                [this, id = record.info.app_id, vm = record.runtime_app_id] {
                    auto current = get_record(id);
                    if (current && (*current)->runtime_app_id == vm &&
                        ((*current)->info.state == AppState::Running || (*current)->info.state == AppState::Paused)) {
                        auto closed = owner_.stop_app(id);
                        if (!closed) {
                            BROOKESIA_LOGW("App cleanup failed: %1%", closed.error());
                        }
                    }
                }, false);
            if (!posted) {
                BROOKESIA_LOGW("Failed to schedule app cleanup: %1%", posted.error());
            }
        }
        if (is_missing_runtime_function_error(result.error())) {]])
watch_use_core_source("${core_runtime}" runtime.cpp)
