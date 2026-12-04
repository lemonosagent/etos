#include <cassert>
#include <cstring>

extern "C" {
#include "lua.h"
#include "lauxlib.h"
#include "lualib.h"
}

#include "../main/lua_profile.hpp"

int main()
{
    lua_State *state = luaL_newstate();
    assert(state);
    watch::LuaProfile profile;
    profile.attach(state);
    luaL_openlibs(state);
    lua_pushcfunction(state, [](lua_State *vm) {
        const auto result = watch::try_app_task([]() -> int { throw std::bad_alloc(); });
        return watch::LuaProfile::raise_native_error(vm, result.error());
    });
    lua_setglobal(state, "fail_native_allocation");

    constexpr char app[] = R"(
        app = {}
        function app.small() return 42 end
        function app.large() return string.rep("x", 1024 * 1024) end
        function app.native_oom() return fail_native_allocation() end
        function app.slow()
            local total = 0
            for i = 1, 4000000 do total = total + i end
            return total
        end
    )";
    assert(luaL_loadbuffer(state, app, std::strlen(app), "test") == LUA_OK);
    assert(profile.run(state, 0, 0, "entry") == LUA_OK);
    auto call = [&](const char *name) {
        return profile.call(state, "app", name, 0, [](lua_State *) {});
    };
    for (auto name : {"large", "slow", "native_oom"}) {
        const auto status = call(name);
        assert(status != LUA_OK && profile.exceeded(status));
        lua_pop(state, 1);
        assert(call("small") == LUA_OK && lua_tointeger(state, -1) == 42);
        lua_pop(state, 1);
        assert(lua_gettop(state) == 0);
    }
    assert(profile.exceeded(LUA_ERRMEM));
    lua_close(state);
    assert(profile.current_bytes == 0 && profile.peak_bytes <= profile.memory_limit);
}
