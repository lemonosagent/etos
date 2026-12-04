brookesia_app = {}
local wifi = require("watch_wifi")
local ui, files, sys, zh, transferring
local quote = watch_json.quote

local function call(service, method, params)
    local raw = brookesia.call_function(service, method, params or "{}")
    return type(raw) == "string" and watch_json.decode(raw) or {}
end

local function toast(text, kind)
    call(ui, "ShowToast", '{"Kind":"' .. kind .. '","Text":' .. quote(text) .. '}')
end

local function stop_transfer()
    wifi.cancel()
    if transferring then
        call(files, "HttpServerControl", '{"Action":"stop"}')
        call(sys, "SetKeepAwake", '{"Enabled":false}')
        transferring = false
    end
    return true
end

local function gallery()
    stop_transfer()
    call(ui, "ShowPage", '{"Page":{"template":"photos","title":' .. quote(zh and "照片" or "Photos") .. '}}')
    return true
end

local function upload(allow_wifi_request)
    local reply = call(files, "HttpServerControl", '{"Action":"start"}')
    if allow_wifi_request and reply.error == "Connect Wi-Fi first" then
        wifi.request(sys, function() upload(false) end, function(reason)
            toast(wifi.message(reason, zh), "error")
        end)
        if wifi.pending() then toast(wifi.message("connecting", zh), "info") end
        return
    end
    local transfer = reply.data
    local valid = type(transfer) == "table" and transfer.running == true
        and type(transfer.url) == "string" and transfer.url ~= ""
        and type(transfer.pair_code) == "string" and transfer.pair_code ~= ""
    if not valid then
        if type(transfer) == "table" and transfer.running == true then
            call(files, "HttpServerControl", '{"Action":"stop"}')
        end
        local err = reply.error or ""
        local msg = err == "Close application configuration first"
                and (zh and "请先关闭应用管理" or "Close App Manager first")
            or err == "File transfer is in use"
                and (zh and "文件传输正被占用" or "File transfer in use")
            or (zh and "无法开启传输" or "Transfer unavailable")
        toast(msg, "error")
        return
    end
    local shown = call(ui, "ShowPage", string.format(
        '{"Page":{"template":"reader","can_back":true,"title":%s,"status":%s,"rows":[{"id":"url","title":%s,"subtitle":%s},{"id":"code","title":%s,"subtitle":%s}],"buttons":[{"id":"done","title":%s,"primary":true}]}}',
        quote(zh and "导入照片" or "Import photos"), quote(zh and "在同一 Wi-Fi 打开网页" or "Open on the same Wi-Fi"),
        quote(zh and "浏览器地址" or "Browser address"), quote(transfer.url .. "/#photos"),
        quote(zh and "配对码" or "Pairing code"), quote(transfer.pair_code),
        quote(zh and "查看照片" or "View photos")))
    if not shown.success then
        call(files, "HttpServerControl", '{"Action":"stop"}')
        toast(zh and "无法显示传输页" or "Could not show transfer page", "error")
        return
    end
    transferring = true
    call(sys, "SetKeepAwake", '{"Enabled":true}')
end

function brookesia_app.on_start()
    ui = assert(brookesia.start_service("WatchUI"))
    files = assert(brookesia.start_service("WatchFiles"))
    sys = assert(brookesia.start_service("WatchSystem"))
    local ctrl = call(sys, "GetControls").data
    zh = type(ctrl) == "table" and ctrl.language == "zh-CN"
    assert(brookesia.subscribe_event(ui, "ActionReady"))
    return gallery()
end

function brookesia_app.on_timer(_, name)
    wifi.on_timer(name)
end

function brookesia_app.on_event(service, event)
    if service ~= "WatchUI" or event ~= "ActionReady" then return end
    while true do
        local id = call(ui, "TakeAction").data
        if not id or id == "" then return end
        if id == "import" and not wifi.pending() then upload(true)
        elseif id == "done" or id == "$back" then gallery() end
    end
end

brookesia_app.on_pause = stop_transfer
brookesia_app.on_resume = gallery
brookesia_app.on_stop = stop_transfer
