#pragma once

#include "lua_profile.hpp"
#include "utf8_text.hpp"

#include <limits>
#include "boost/json.hpp"

extern "C" {
#include "lauxlib.h"
#include "lua.h"
}

namespace watch::lua_json {

inline void push(lua_State *state, const boost::json::value &value)
{
    if (!lua_checkstack(state, 3)) {
        luaL_error(state, "JSON nesting exceeded Lua stack limit");
    }
    if (const auto *object = value.if_object()) {
        lua_createtable(state, 0, static_cast<int>(object->size()));
        for (const auto &member : *object) {
            lua_pushlstring(state, member.key().data(), member.key().size());
            push(state, member.value());
            lua_rawset(state, -3);
        }
    } else if (const auto *array = value.if_array()) {
        lua_createtable(state, static_cast<int>(array->size()), 0);
        lua_Integer index = 1;
        for (const auto &item : *array) {
            push(state, item);
            lua_rawseti(state, -2, index++);
        }
    } else if (const auto *text = value.if_string()) {
        lua_pushlstring(state, text->data(), text->size());
    } else if (const auto *boolean = value.if_bool()) {
        lua_pushboolean(state, *boolean);
    } else if (const auto *integer = value.if_int64()) {
        lua_pushinteger(state, static_cast<lua_Integer>(*integer));
    } else if (const auto *integer = value.if_uint64()) {
        if (*integer <= static_cast<uint64_t>(std::numeric_limits<lua_Integer>::max())) {
            lua_pushinteger(state, static_cast<lua_Integer>(*integer));
        } else {
            lua_pushnumber(state, static_cast<lua_Number>(*integer));
        }
    } else if (const auto *number = value.if_double()) {
        lua_pushnumber(state, *number);
    } else {
        lua_pushnil(state);
    }
}

inline int decode(lua_State *state)
{
    size_t length = 0;
    const char *text = luaL_checklstring(state, 1, &length);
    if (length > 64 * 1024 || !lua_checkstack(state, 40)) {
        lua_pushnil(state);
        return 1;
    }
    auto status = try_app_task([&] {
        boost::system::error_code error;
        boost::json::parse_options options;
        options.max_depth = 16;
        auto parsed = boost::json::parse({text, length}, error, {}, options);
        if (error) {
            lua_pushnil(state);
            return LUA_OK;
        }
        lua_pushcfunction(state, [](lua_State *vm) {
            push(vm, *static_cast<const boost::json::value *>(lua_touserdata(vm, 1)));
            return 1;
        });
        lua_pushlightuserdata(state, &parsed);
        return lua_pcall(state, 1, 1, 0);
    });
    if (!status) return LuaProfile::raise_native_error(state, status.error());
    if (*status != LUA_OK) return lua_error(state);
    return 1;
}

inline int quote(lua_State *state)
{
    size_t length = 0;
    const char *text = luaL_checklstring(state, 1, &length);
    const lua_Integer limit = luaL_optinteger(state, 2, 4096);
    luaL_argcheck(state, limit >= 0 && limit <= 4096, 2, "expected a limit from 0 to 4096");
    luaL_checkstack(state, 2, "could not quote JSON");
    auto status = try_app_task([&] {
        auto escaped = boost::json::serialize(boost::json::value(
            utf8_text({text, length}, static_cast<size_t>(limit))));
        lua_pushcfunction(state, [](lua_State *vm) {
            const auto &string = *static_cast<const std::string *>(lua_touserdata(vm, 1));
            lua_pushlstring(vm, string.data(), string.size());
            return 1;
        });
        lua_pushlightuserdata(state, &escaped);
        return lua_pcall(state, 1, 1, 0);
    });
    if (!status) return LuaProfile::raise_native_error(state, status.error());
    if (*status != LUA_OK) return lua_error(state);
    return 1;
}

inline void install(lua_State *state)
{
    lua_newtable(state);
    lua_pushcfunction(state, decode);
    lua_setfield(state, -2, "decode");
    lua_pushcfunction(state, quote);
    lua_setfield(state, -2, "quote");
    lua_setglobal(state, "watch_json");
}

} // namespace watch::lua_json
