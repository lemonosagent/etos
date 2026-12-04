#pragma once

#include <cstddef>
#include <expected>
#include <new>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace watch {

inline constexpr char app_memory_error[] = "Out of memory";
inline constexpr char wait_for_app_memory[] = "App launch is waiting for memory";
inline constexpr std::size_t app_psram_headroom = 640 * 1024;

inline bool is_app_memory_error(std::string_view error)
{
    return error == wait_for_app_memory || error.contains(app_memory_error) ||
           error.contains("out of memory") || error.contains("not enough memory") ||
           error.contains("Not enough memory") || error.contains("bad_alloc") ||
           error.contains("bad allocation");
}

enum class AppTaskFailure { Memory, Exception };

template<class Fn>
auto try_app_task(Fn &&fn) -> std::expected<std::invoke_result_t<Fn>, AppTaskFailure>
{
    try {
        return std::expected<std::invoke_result_t<Fn>, AppTaskFailure>(std::in_place, std::forward<Fn>(fn)());
    } catch (const std::bad_alloc &) {
        return std::unexpected(AppTaskFailure::Memory);
    } catch (...) {
        return std::unexpected(AppTaskFailure::Exception);
    }
}

template<class Result>
Result app_task_failed(AppTaskFailure failure, Result fallback)
{
    if constexpr (std::is_constructible_v<Result, std::unexpected<std::string>>) {
        // Keep these messages small enough for the target's inline string storage.
        return std::unexpected(std::string(failure == AppTaskFailure::Memory ? app_memory_error : "App task failed"));
    }
    return fallback;
}

template<class Fn>
auto run_app_operation(Fn &&fn) -> std::invoke_result_t<Fn>
{
    using Result = std::invoke_result_t<Fn>;
    try {
        return std::forward<Fn>(fn)();
    } catch (const std::bad_alloc &) {
        return app_task_failed(AppTaskFailure::Memory, Result{});
    } catch (...) {
        return app_task_failed(AppTaskFailure::Exception, Result{});
    }
}

} // namespace watch
