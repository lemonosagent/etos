brookesia_app = {}

local sys, ui, hw, err_txt
local in_error = false

local function call(svc, fn, params)
    local reply = brookesia.call_function(svc, fn, params or "{}")
    assert(type(reply) == "string" and reply:match('"success"%s*:%s*true'), fn .. ": " .. tostring(reply))
    return reply
end

function brookesia_app.on_start()
    sys = assert(brookesia.start_service("WatchSystem"))
    local ctrl = call(sys, "GetControls")
    local zh = ctrl:match('"language"%s*:%s*"zh%-CN"') ~= nil
    err_txt = zh and "麦克风不可用" or "Mic unavailable"
    in_error = false
    ui = assert(brookesia.start_service("WatchUI"))
    hw = assert(brookesia.start_service("WatchHardware"))
    pcall(call, sys, "SetKeepAwake", '{"Enabled":true}')
    call(ui, "ShowPage", string.format(
        '{"Page":{"template":"spectrum","title":"%s","value":"MIC1 -64 dBFS","status":"MIC2 -64 dBFS"}}',
        zh and "麦克风频谱" or "Mic Test"))
    local timer = assert(brookesia.start_service("SystemTimer"))
    call(timer, "StartPeriodic", '{"Name":"mic","IntervalMs":90}')
    return true
end

function brookesia_app.on_timer(_, name)
    if name ~= "mic" then return end
    local ok, raw = pcall(call, hw, "ReadMicSpectrum")
    if not ok or not raw:match('"ok"%s*:%s*true') then
        if not in_error then
            in_error = true
            pcall(call, ui, "Update", string.format(
                '{"Patch":{"bars1":[],"bars2":[],"values":{"value":"%s","status":""}}}', err_txt))
        end
        return
    end
    in_error = false
    local db1 = tonumber(raw:match('"mic1_db"%s*:%s*(%-?%d+)')) or -64
    local db2 = tonumber(raw:match('"mic2_db"%s*:%s*(%-?%d+)')) or -64
    local b1 = raw:match('"bars1"%s*:%s*(%[[0-9,%s]+%])') or "[]"
    local b2 = raw:match('"bars2"%s*:%s*(%[[0-9,%s]+%])') or "[]"
    pcall(call, ui, "Update", string.format(
        '{"Patch":{"bars1":%s,"bars2":%s,"values":{"value":"MIC1 %d dBFS OK","status":"MIC2 %d dBFS OK"}}}',
        b1, b2, db1, db2))
end

function brookesia_app.on_stop()
    if sys then pcall(call, sys, "SetKeepAwake", '{"Enabled":false}') end
    return true
end
