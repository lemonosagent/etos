#pragma once

#include "shell_state.hpp"

namespace watch::app {

class ClockService final : public service::ServiceBase {
public:
    explicit ClockService(core::System &system);
    std::vector<service::FunctionSchema> get_function_schemas() override;
    FunctionHandlerMap get_function_handlers() override;

private:
    core::System &system_;
};

class WatchSystemService final : public service::ServiceBase {
public:
    explicit WatchSystemService(core::System &system);
    std::vector<service::FunctionSchema> get_function_schemas() override;
    FunctionHandlerMap get_function_handlers() override;
    std::vector<service::EventSchema> get_event_schemas() override;
    void send_button(size_t index);
    void send_background_decision(const std::string &owner, bool proceed);

private:
    enum class BluetoothAction { Request, State, Scan, Connect, Disconnect, Release };
    service::FunctionResult bluetooth_control(BluetoothAction action, const service::FunctionParameterMap &params);
    static std::string str_arg(const service::FunctionParameterMap &params, const char *key, std::string_view def = {});
    static int64_t num_arg(const service::FunctionParameterMap &params, const char *key, int64_t def = 0);
    std::string current_owner_manifest() const;
    service::FunctionResult set_background_task(const service::FunctionParameterMap &params);
    service::FunctionResult clear_background_task(const service::FunctionParameterMap &params);
    service::FunctionResult get_background_task(const service::FunctionParameterMap &params);
    static service::FunctionResult enqueue(const UiEvent &event);
    static service::FunctionResult set_level(const service::FunctionParameterMap &params, Action action, int min);

    core::System &system_;
};

class DiagnosticsService final : public service::ServiceBase {
public:
    DiagnosticsService();
    std::vector<service::FunctionSchema> get_function_schemas() override;
    FunctionHandlerMap get_function_handlers() override;
};

} // namespace watch::app
