brookesia_app = {}
local wifi = require("watch_wifi")
local files, ui, sys, zh, running
local quote = watch_json.quote

local function call(service, method, params)
    local raw = brookesia.call_function(service, method, params or "{}")
    return type(raw) == "string" and watch_json.decode(raw) or {}
end

local function toast(text)
    call(ui, "ShowToast", '{"Kind":"error","Text":' .. quote(text) .. '}')
end

local function show(data)
    local has_addr = type(data) == "table" and type(data.url) == "string" and data.url ~= ""
    running = type(data) == "table" and data.running == true and has_addr
    local waiting = wifi.pending()
    call(sys, "SetKeepAwake", running and '{"Enabled":true}' or '{"Enabled":false}')
    local rows = ""
    if running then
        rows = string.format(
            '{"id":"url","title":%s,"subtitle":%s},{"id":"code","title":%s,"subtitle":%s}',
            quote(zh and "浏览器打开" or "Open in browser"), quote(data.url or ""),
            quote(zh and "配对码" or "Pairing code"), quote(data.code or ""))
    end
    local status = waiting and wifi.message("connecting", zh)
        or (zh and "在浏览器安装和配置应用" or "Install and configure apps in your browser")
    local button = waiting and (zh and "取消" or "Cancel")
        or (running and (zh and "关闭管理" or "Stop") or (zh and "开启管理" or "Start"))
    call(ui, "ShowPage", string.format(
        '{"Page":{"template":"reader","title":%s,"status":%s,"buttons":[{"id":"toggle","title":%s,"primary":true}],"rows":[%s]}}',
        quote(zh and "应用管理" or "App Manager"), quote(running and "" or status), quote(button), rows))
end

local function portal(action)
    return call(files, "ConfigPortal", '{"Action":"' .. action .. '"}')
end

local function start(allow_wifi_request)
    local reply = portal("start")
    if reply.success then
        show(reply.data)
    elseif allow_wifi_request and reply.error == "Connect Wi-Fi first" then
        wifi.request(sys, function() start(false) end, function(reason)
            show()
            toast(wifi.message(reason, zh))
        end)
        if wifi.pending() then show() end
    else
        show(portal("status").data)
        local reason = reply.error == "Connect Wi-Fi first" and wifi.message("failed", zh)
            or (reply.error == "Stop file transfer first" and (zh and "请先关闭文件传输" or "Stop file transfer first"))
            or (zh and "管理页面启动失败" or "App management unavailable")
        toast(reason)
    end
end

function brookesia_app.on_start()
    files = assert(brookesia.start_service("WatchFiles"))
    ui = assert(brookesia.start_service("WatchUI"))
    sys = assert(brookesia.start_service("WatchSystem"))
    local ctrl = call(sys, "GetControls").data
    zh = type(ctrl) == "table" and ctrl.language == "zh-CN"
    assert(brookesia.subscribe_event(ui, "ActionReady"))
    start(true)
    return true
end

function brookesia_app.on_timer(_, name)
    wifi.on_timer(name)
end

function brookesia_app.on_event(service, event)
    if service ~= "WatchUI" or event ~= "ActionReady" then return end
    while true do
        local action = call(ui, "TakeAction").data
        if not action or action == "" then return end
        if action == "toggle" then
            if wifi.pending() then
                wifi.cancel()
                show()
            elseif running then
                local reply = portal("stop")
                if not reply.success then toast(zh and "无法关闭管理服务" or "Could not stop App Management") end
                show(reply.data or portal("status").data)
            else
                start(true)
            end
        end
    end
end

local function stop()
    wifi.cancel()
    portal("stop")
    call(sys, "SetKeepAwake", '{"Enabled":false}')
    running = false
    return true
end

brookesia_app.on_pause = stop
brookesia_app.on_stop = stop

function brookesia_app.on_resume()
    show(portal("status").data)
    return true
end
