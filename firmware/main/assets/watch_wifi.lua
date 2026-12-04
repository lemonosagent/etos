local wifi = {}
local wait
local timer

local function call(service, method, params)
    local raw = brookesia.call_function(service, method, params or "{}")
    return type(raw) == "string" and watch_json.decode(raw) or {}
end

function wifi.pending()
    return wait ~= nil
end

function wifi.cancel()
    if not wait then return end
    local current = wait
    wait = nil
    call(timer, "Stop", string.format('{"TimerId":%d}', current.id))
end

function wifi.request(system, ready, failed)
    if wait then
        wait.ready, wait.failed = ready, failed
        return
    end
    local status = call(system, "GetWiFiState")
    if status.data and status.data.connected then
        ready()
    elseif not status.success or not call(system, "RequestWiFiConnection").success then
        failed("failed")
    else
        timer = timer or brookesia.start_service("SystemTimer")
        local reply = timer and call(timer, "StartPeriodic", '{"Name":"watch_wifi","IntervalMs":500}') or {}
        if reply.success and reply.data then
            wait = {system=system, id=reply.data, ready=ready, failed=failed, checks=0}
        else
            failed("failed")
        end
    end
end

function wifi.on_timer(name)
    if name ~= "watch_wifi" then return false end
    if not wait then return true end
    local current = wait
    local result = call(current.system, "GetWiFiState")
    local status = result.data or {}
    local state = status.state or "failed"
    current.checks = current.checks + 1
    current.connecting = current.connecting or status.connecting
    local terminal = state == "no_saved_network" or state == "hotspot" or state == "busy"
        or (current.connecting and not status.connecting)
    if status.connected or terminal or not result.success or current.checks >= 24 then
        wifi.cancel()
        if status.connected then
            current.ready()
        else
            current.failed(status.connecting and "timeout" or state)
        end
    end
    return true
end

local messages = {
    connecting = {"正在连接 Wi-Fi…", "Connecting to Wi-Fi…"},
    no_saved_network = {"请在设置中连接并保存 Wi-Fi", "Connect and save Wi-Fi in Settings"},
    authentication_failed = {"Wi-Fi 密码有误，请在设置中检查", "Check the Wi-Fi password in Settings"},
    busy = {"Wi-Fi 正忙，请检查无线设置", "Wi-Fi is busy. Check wireless settings"},
    hotspot = {"手表热点已开启，请检查无线设置", "Watch hotspot is active. Check wireless settings"},
    timeout = {"连接 Wi-Fi 超时", "Wi-Fi connection timed out"},
    failed = {"无法连接 Wi-Fi，请检查无线设置", "Could not connect to Wi-Fi. Check Settings"},
}

function wifi.message(state, zh)
    return (messages[state] or messages.failed)[zh and 1 or 2]
end

return wifi
