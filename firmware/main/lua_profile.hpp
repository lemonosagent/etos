#pragma once

#include "app_failure.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

// Included by the pinned Lua backend after its Lua API headers.
namespace watch {

struct LuaProfile {
    using Clock = std::chrono::steady_clock;
    // Keep headroom for native UI, audio and networking. Only charge work
    // executed inside a protected Lua invocation, never time spent waiting on I/O.
    static constexpr size_t memory_limit = 1024 * 1024;
    static constexpr int hook_interval = 4096;
    static constexpr int max_hook_calls = 1024;
    static constexpr char limit_error[] = "Watch Lua resource budget exceeded";
    int hook_calls = 0;
    bool running = false;
    bool memory_denied = false;

    lua_Alloc allocator = nullptr;
    void *allocator_context = nullptr;
    size_t current_bytes = 0;
    size_t peak_bytes = 0;
    int64_t longest_us = 0;
    char longest_call[32]{};

    void attach(lua_State *state)
    {
        allocator = lua_getallocf(state, &allocator_context);
        current_bytes = static_cast<size_t>(lua_gc(state, LUA_GCCOUNT)) * 1024 + lua_gc(state, LUA_GCCOUNTB);
        peak_bytes = current_bytes;
        lua_setallocf(state, allocate, this);
    }

    static void *allocate(void *context, void *pointer, size_t old_size, size_t new_size)
    {
        auto &profile = *static_cast<LuaProfile *>(context);
        const size_t previous = pointer ? old_size : 0;
        if (profile.running && new_size > previous &&
                new_size - previous > memory_limit - std::min(memory_limit, profile.current_bytes)) {
            profile.memory_denied = true;
            return nullptr;
        }
        void *result = profile.allocator(profile.allocator_context, pointer, old_size, new_size);
        if (result || !new_size) {
            // Lua passes a type tag as old_size for fresh allocations.
            profile.current_bytes -= std::min(profile.current_bytes, previous);
            profile.current_bytes += new_size;
            profile.peak_bytes = std::max(profile.peak_bytes, profile.current_bytes);
        }
        return result;
    }

    static void check_instructions(lua_State *state, lua_Debug *)
    {
        void *context = nullptr;
        lua_getallocf(state, &context);
        auto &profile = *static_cast<LuaProfile *>(context);
        if (profile.running && ++profile.hook_calls >= max_hook_calls) {
            luaL_error(state, "%s", limit_error);
        }
    }

    // Convert a native allocation failure only after C++ objects and the catch
    // handler have unwound. Lua errors unwind through C with longjmp.
    static int raise_native_error(lua_State *state, AppTaskFailure failure)
    {
        if (failure == AppTaskFailure::Memory) {
            void *context = nullptr;
            lua_getallocf(state, &context);
            static_cast<LuaProfile *>(context)->memory_denied = true;
            return luaL_error(state, "%s", app_memory_error);
        }
        return luaL_error(state, "Native call failed");
    }

    int run(lua_State *state, int arguments, int results, std::string_view name)
    {
        if (running) {
            // A nested call belongs to the same invocation and shares its budget.
            return lua_pcall(state, arguments, results, 0);
        }
        const auto started = Clock::now();
        // Hooks may already be installed by an application debugger.
        const auto previous_hook = lua_gethook(state);
        const int mask = lua_gethookmask(state), count = lua_gethookcount(state);
        hook_calls = 0;
        memory_denied = false;
        running = true;
        lua_sethook(state, check_instructions, LUA_MASKCOUNT, hook_interval);
        const int status = lua_pcall(state, arguments, results, 0);
        lua_sethook(state, previous_hook, mask, count);
        running = false;
        record(name, started);
        return status;
    }

    template<class PushArgs>
    int call(lua_State *state, std::string_view module, std::string_view function, int argc, const PushArgs &push)
    {
        struct Invocation {
            std::string module, function;
            int argc;
            const PushArgs &push;
        } invocation{std::string(module), std::string(function), argc, push};
        // Resolve the function and marshal arguments inside the protected call:
        // these operations can allocate or invoke Lua metamethods.
        lua_pushcfunction(state, [](lua_State *L) -> int {
            auto &ctx = *static_cast<Invocation *>(lua_touserdata(L, 1));
            if (!lua_checkstack(L, ctx.argc + 3)) {
                return luaL_error(L, "Lua argument stack exhausted");
            }
            lua_getglobal(L, ctx.module.c_str());
            if (!lua_istable(L, -1)) return luaL_error(L, "Lua module not found");
            lua_getfield(L, -1, ctx.function.c_str());
            if (!lua_isfunction(L, -1)) return luaL_error(L, "Lua function not found");
            ctx.push(L);
            lua_call(L, ctx.argc, 1);
            return 1;
        });
        lua_pushlightuserdata(state, &invocation);
        return run(state, 1, 1, function);
    }

    bool exceeded(int status) const
    {
        return status == LUA_ERRMEM || hook_calls >= max_hook_calls || (memory_denied && status != LUA_OK);
    }

    void record(std::string_view name, Clock::time_point start)
    {
        const auto us = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - start).count();
        if (us > longest_us) {
            longest_us = us;
            const auto length = name.copy(longest_call, sizeof(longest_call) - 1);
            longest_call[length] = '\0';
        }
    }
};

} // namespace watch
