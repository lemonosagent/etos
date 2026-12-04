brookesia_app = {}
local wifi = require("watch_wifi")

local ui, sys, ai, hw
local zh, page, last_face, last_error
local tap_ticks, ticks = 0, 0
local last_motion, dizzy_until = nil, 0
local start_on_open = true
local state = {}
local q = watch_json.quote
local expressions = { checking="idle", connecting="idle", activation="thinking", error="confused", closing="idle" }
local moods = { happy="happy", laughing="happy", funny="wink", sad="sad", angry="angry", crying="sad",
    neutral="speaking", loving="love", surprised="surprised", shocked="surprised", thinking="thinking", confused="confused",
    sleepy="sleep", embarrassed="shy", confident="wink", excited="excited", relaxed="speaking" }

local function tr(cn, en) return zh and cn or en end
local function call(svc, method, args)
    local res = watch_json.decode(brookesia.call_function(svc, method, args or "{}"))
    assert(res and res.success, method)
    return res.data
end

local function toast(text)
    call(ui, "ShowToast", '{"Text":' .. q(text) .. ',"Kind":"info"}')
end

local function start_session()
    if wifi.pending() then return end
    wifi.request(sys, function() pcall(call, ai, "StartAuto") end, function(reason)
        toast(wifi.message(reason, zh))
    end)
    if wifi.pending() then toast(wifi.message("connecting", zh)) end
end

local function avatar()
    page, last_face = "avatar", nil
    last_motion, dizzy_until = nil, 0
    call(ui, "ShowPage", '{"Page":{"template":"avatar","expression":"idle","auto_blink":true}}')
end

local function details()
    page = "details"
    local function row(id, label, text)
        return '{"id":' .. q(id) .. ',"title":' .. q(label) .. ',"subtitle":' .. q(text or "", 160) .. '}'
    end
    call(ui, "ShowPage", '{"Page":{"template":"reader","can_back":true,"title":' ..
        q(tr("本轮对话","Current turn")) .. ',"rows":[' ..
        row("stt", tr("我说","You"), state.transcript) .. ',' ..
        row("reply", tr("ET助手","ET Assistant"), state.reply) .. ']}}')
end

local function refresh()
    local old = state
    state = call(ai, "GetState")
    -- A previous launch may still be releasing its HTTP or audio session.
    if start_on_open and state.phase ~= "closing" then
        start_on_open = false
        start_session()
        state = call(ai, "GetState")
    end
    local ph = state.phase
    if ph == "activation" then
        if page ~= "activation" or old.detail ~= state.detail then
            page, tap_ticks = "activation", 0
            call(ui, "ShowPage", '{"Page":{"template":"list","title":' .. q(tr("绑定 ET助手","Bind ET Assistant")) ..
                ',"value":' .. q(state.detail) .. ',"status":' ..
                q(tr("在 xiaozhi.me 添加设备","Add device at xiaozhi.me")) .. '}}')
        end
    else
        if page == "activation" then avatar() end
        if page == "details" and (state.transcript ~= old.transcript or state.reply ~= old.reply) then details() end
        if page == "avatar" then
            local face = wifi.pending() and "thinking" or expressions[ph] or ph
            if ph == "speaking" then face = moods[state.emotion] or face end
            local imu_ok, imu = pcall(call, hw, "ReadImu")
            if not imu_ok then imu = nil end
            local motion = imu and imu.ok and imu.ax and imu.ay and imu.az and imu
            if ph == "idle" or ph == "listening" or ph == "thinking" or ph == "speaking" then
                if motion and last_motion then
                    local delta = math.abs(motion.ax - last_motion.ax) + math.abs(motion.ay - last_motion.ay)
                                + math.abs(motion.az - last_motion.az)
                    if delta > 1.75 then dizzy_until = ticks + 23 end
                end
                last_motion = motion
                if ticks < dizzy_until then face = "dizzy" end
            else
                last_motion, dizzy_until = nil, 0
            end
            local patch = '"expression":' .. q(face) .. ',"audio_level":' .. tostring(state.level or 0)
            if imu and imu.ok then
                local function gaze(angle) return math.max(-100, math.min(100, math.floor((angle or 0) * 2))) end
                patch = patch .. ',"gaze_x":' .. gaze(imu.roll) .. ',"gaze_y":' .. gaze(imu.pitch)
            end
            if patch ~= last_face then call(ui, "Update", '{"Patch":{' .. patch .. '}}'); last_face = patch end
        end
    end
    local error_code = ph == "error" and state.detail or nil
    if error_code and error_code ~= last_error then
        if error_code == "wifi" then toast(tr("请先连接 Wi-Fi", "Connect to Wi-Fi first"))
        elseif error_code == "busy" then toast(tr("语音通道正忙，请稍后重试", "Voice channel busy"))
        elseif error_code == "speaker" then toast(tr("扬声器不可用", "Speaker unavailable"))
        elseif error_code == "microphone" then toast(tr("麦克风不可用", "Microphone unavailable"))
        elseif error_code == "configuration" then toast(tr("服务配置异常，轻触重试", "Service error, tap to retry"))
        elseif error_code == "network" or error_code == "transport" then
            toast(tr("检查网络后轻触重试", "Check Wi-Fi, then tap"))
        end
    end
    last_error = error_code
end

function brookesia_app.on_start()
    ui = assert(brookesia.start_service("WatchUI"))
    sys = assert(brookesia.start_service("WatchSystem"))
    ai = assert(brookesia.start_service("WatchXiaozhi"))
    hw = assert(brookesia.start_service("WatchHardware"))
    zh = call(sys, "GetControls").language == "zh-CN"
    start_on_open = true
    call(sys, "SetKeepAwake", '{"Enabled":true}')
    call(sys, "SetBottomMode", '{"Mode":"hidden"}')
    assert(brookesia.subscribe_event(ui, "ActionReady"))
    avatar()
    refresh()
    local timer = assert(brookesia.start_service("SystemTimer"))
    call(timer, "StartPeriodic", '{"Name":"sync","IntervalMs":100}')
    return true
end

function brookesia_app.on_event(service, event)
    if service ~= "WatchUI" or event ~= "ActionReady" then return end
    while true do
        local action = call(ui, "TakeAction")
        if not action or action == "" then break end
        if action == "$back" and page == "details" then avatar()
        elseif action == "tap" and page == "avatar" then
            if tap_ticks > 0 then tap_ticks = 0; details() else tap_ticks = 3 end
        end
    end
end

function brookesia_app.on_timer(_, name)
    if wifi.on_timer(name) then return end
    if name ~= "sync" then return end
    ticks = ticks + 1
    if tap_ticks > 0 then
        tap_ticks = tap_ticks - 1
        if tap_ticks == 0 and page == "avatar" then
            if state.phase == "idle" or state.phase == "error" then
                last_error = nil
                start_session()
            elseif state.phase ~= "closing" then pcall(call, ai, "Tap") end
        end
    end
    refresh()
end

function brookesia_app.on_stop()
    wifi.cancel()
    return true
end
