brookesia_app = {}

local labels = {
    en = {
        title = "Timer", presets_title = "Presets",
        ready = "Ready", running = "Running", paused = "Paused", done = "Done",
        switching = "Switching background activity",
        saved = "Preset saved", save_err = "Could not save",
        sec = " seconds", min1 = "1 minute", mins = " minutes",
    },
    zh = {
        title = "倒计时", presets_title = "预设时长",
        ready = "准备就绪", running = "计时中", paused = "已暂停", done = "计时结束",
        switching = "正在切换后台活动",
        saved = "已保存预设", save_err = "保存失败",
        sec = " 秒", min1 = "1 分钟", mins = " 分钟",
    },
}
local text
local presets = {30, 60, 120, 180, 300, 600, 900, 1200}
local preset_set = {}
for _, s in ipairs(presets) do preset_set[s] = true end

local preset_file = '{"Kind":"AppData","RelativePath":"preset.txt"}'
local staged_file = '{"Kind":"AppData","RelativePath":"preset.tmp"}'
local duration_seconds = 120
local saved_seconds
local remaining_ms
local deadline
local background_pending = false
local displayed
local page = "main"
local system, ui, clock, storage

local function call(service, name, params)
    local reply = brookesia.call_function(service, name, params or "{}")
    if type(reply) ~= "string" or not reply:match('"success"%s*:%s*true') then
        error(name .. ": " .. tostring(reply))
    end
    return reply
end

local function timer_state()
    return call(system, "GetBackgroundTask", '{"Kind":"timer"}')
end

local function arm_timer()
    call(system, "SetBackgroundTask", string.format(
        '{"Kind":"timer","Label":"%s","RemainingMs":%d,"DurationMs":%d,"DoneText":"%s","Color":"accent"}',
        text.title, remaining_ms, duration_seconds * 1000, text.done))
    deadline = assert(tonumber(timer_state():match('"deadline_ms"%s*:%s*(%d+)')))
end

local function clear_timer()
    call(system, "ClearBackgroundTask", '{"Kind":"timer"}')
    deadline = nil
end

local function load_preset()
    local stat = call(storage, "StorageStat", '{"Location":' .. preset_file .. '}')
    if stat:match('"exists"%s*:%s*true') then
        local data = call(storage, "StorageRead", '{"Location":' .. preset_file .. '}')
        return tonumber(data:match('"data"%s*:%s*"(%d+)"'))
    end
end

local function save_preset(seconds)
    call(storage, "StorageWrite", string.format('{"Location":%s,"Data":"%d"}', staged_file, seconds))
    call(storage, "StorageRename", '{"From":' .. staged_file .. ',"To":' .. preset_file .. '}')
end

local function uptime_ms()
    return assert(tonumber(call(clock, "UptimeMs"):match('"data"%s*:%s*([0-9.eE+%-]+)')))
end

local function formatted(seconds)
    return string.format("%02d:%02d", math.floor(seconds / 60), seconds % 60)
end

local function preset_label(s)
    if s < 60 then return tostring(s) .. text.sec end
    if s == 60 then return text.min1 end
    return tostring(math.floor(s / 60)) .. text.mins
end

local function ring_percent()
    local total = duration_seconds * 1000
    if total <= 0 then return 0 end
    return math.max(0, math.min(100, math.floor(remaining_ms * 100 / total + 0.5)))
end

local function current_status()
    if background_pending then return text.switching end
    if deadline then return text.running end
    if remaining_ms == 0 then return text.done end
    if remaining_ms < duration_seconds * 1000 then return text.paused end
    return text.ready
end

local function show_main()
    page = "main"
    local seconds = math.ceil(remaining_ms / 1000)
    displayed = seconds
    local icon = deadline and "pause" or "play"
    call(ui, "ShowPage", string.format([[
        {"Page":{
          "template":"ring",
          "title":"%s",
          "ring":{"percent":%d,"color":"accent"},
          "value":"%s",
          "status":"%s",
          "actions":[
            {"id":"reset","icon":"reset"},
            {"id":"toggle","icon":"%s","primary":true},
            {"id":"presets","icon":"list"}
          ]
        }}
    ]], text.title, ring_percent(), formatted(seconds), current_status(), icon))
end

local function show_presets()
    page = "presets"
    local rows = {}
    for _, s in ipairs(presets) do
        rows[#rows + 1] = string.format(
            '{"id":"preset-%d","title":"%s","selected":%s,"action":true}',
            s, preset_label(s), s == duration_seconds and "true" or "false")
    end
    call(ui, "ShowPage", string.format(
        '{"Page":{"title":"%s","can_back":true,"rows":[%s]}}',
        text.presets_title, table.concat(rows, ",")))
end

local function refresh_main(force)
    if page ~= "main" then return end
    local seconds = math.ceil(remaining_ms / 1000)
    if not force and displayed == seconds then return end
    displayed = seconds
    local icon = deadline and "pause" or "play"
    call(ui, "Update", string.format(
        '{"Patch":{"values":{"value":"%s","status":"%s"},"ring_percent":%d,"action_icons":{"toggle":"%s"}}}',
        formatted(seconds), current_status(), ring_percent(), icon))
end

local function on_tap(id)
    if background_pending then return end
    if page == "presets" then
        if id == "$back" then
            show_main()
            return
        end
        local seconds = tonumber(id:match("^preset%-(%d+)$"))
        if seconds and preset_set[seconds] then
            if not deadline or seconds ~= duration_seconds then
                clear_timer()
                duration_seconds = seconds
                remaining_ms = seconds * 1000
            end
            if saved_seconds ~= seconds then
                if pcall(save_preset, seconds) then
                    saved_seconds = seconds
                    pcall(call, ui, "ShowToast", string.format('{"Text":"%s","Kind":"success"}', text.saved))
                else
                    pcall(call, ui, "ShowToast", string.format('{"Text":"%s","Kind":"error"}', text.save_err))
                end
            end
            show_main()
        end
        return
    end

    if id == "reset" then
        clear_timer()
        remaining_ms = duration_seconds * 1000
        refresh_main(true)
    elseif id == "presets" then
        show_presets()
    elseif id == "toggle" then
        if deadline then
            local ok_s, st = pcall(timer_state)
            local srv_rem = ok_s and tonumber(st:match('"remaining_ms"%s*:%s*(%d+)'))
            remaining_ms = srv_rem or math.max(0, deadline - uptime_ms())
            if remaining_ms > 0 then clear_timer() else deadline = nil end
        else
            if remaining_ms == 0 then
                remaining_ms = duration_seconds * 1000
            end
            local ok_r, reply = pcall(call, system, "RequestBackground", '{"Kind":"timer"}')
            if ok_r and reply:match('"granted"%s*:%s*true') then
                if not pcall(arm_timer) then
                    deadline = nil
                    pcall(call, ui, "ShowToast", string.format('{"Text":"%s","Kind":"error"}',
                        text == labels.zh and "后台任务槽被占用" or "Background slot busy"))
                end
            elseif ok_r then
                background_pending = true
            else
                pcall(call, ui, "ShowToast", string.format('{"Text":"%s","Kind":"error"}',
                    text == labels.zh and "无法启动计时" or "Could not start timer"))
            end
        end
        refresh_main(true)
    end
end

function brookesia_app.on_start()
    system = assert(brookesia.start_service("WatchSystem"))
    local controls = call(system, "GetControls")
    text = controls:match('"language"%s*:%s*"zh%-CN"') and labels.zh or labels.en

    ui = assert(brookesia.start_service("WatchUI"))
    clock = assert(brookesia.start_service("WatchClock"))
    storage = assert(brookesia.start_service("SystemCore"))
    local ok, seconds = pcall(load_preset)
    if ok and seconds and preset_set[seconds] then
        duration_seconds = seconds
        saved_seconds = seconds
    end
    remaining_ms = duration_seconds * 1000

    local state = timer_state()
    local duration_ms = tonumber(state:match('"duration_ms"%s*:%s*(%d+)'))
    if duration_ms and duration_ms > 0 then
        duration_seconds = math.floor(duration_ms / 1000)
        remaining_ms = assert(tonumber(state:match('"remaining_ms"%s*:%s*(%d+)')))
        if remaining_ms > 0 then
            deadline = assert(tonumber(state:match('"deadline_ms"%s*:%s*(%d+)')))
        else
            pcall(clear_timer)
        end
    end

    assert(brookesia.subscribe_event(ui, "ActionReady"))
    assert(brookesia.subscribe_event(system, "BackgroundDecision"))
    show_main()
    local timer = assert(brookesia.start_service("SystemTimer"))
    call(timer, "StartPeriodic", '{"Name":"refresh","IntervalMs":250}')
    return true
end

function brookesia_app.on_event(service, event, items)
    if service == "WatchSystem" and event == "BackgroundDecision" then
        if background_pending and items:match('"owner"%s*:%s*"watch%.app%.timer"') then
            background_pending = false
            if items:match('"proceed"%s*:%s*true') then
                if not pcall(arm_timer) then
                    deadline = nil
                    pcall(call, ui, "ShowToast", string.format('{"Text":"%s","Kind":"error"}',
                        text == labels.zh and "无法启动计时" or "Could not start timer"))
                end
            else
                pcall(call, ui, "ShowToast", string.format('{"Text":"%s","Kind":"error"}',
                    text == labels.zh and "后台任务槽被占用" or "Background slot busy"))
            end
            refresh_main(true)
        end
        return
    end
    if service ~= "WatchUI" or event ~= "ActionReady" then
        return
    end
    while true do
        local raw = call(ui, "TakeAction")
        local id = assert(raw:match('"data"%s*:%s*"([%w%$._%-]*)"'))
        if id == "" then
            return
        end
        on_tap(id)
    end
end

function brookesia_app.on_timer(_, name)
    if name == "refresh" and deadline then
        local ok_s, st = pcall(timer_state)
        local srv_rem = ok_s and tonumber(st:match('"remaining_ms"%s*:%s*(%d+)'))
        remaining_ms = srv_rem or math.max(0, deadline - uptime_ms())
        if remaining_ms == 0 then
            deadline = nil
            if page == "main" then refresh_main(true) else show_main() end
        else
            refresh_main(false)
        end
    end
end

function brookesia_app.on_stop()
    if not deadline and remaining_ms == 0 then
        pcall(clear_timer)
    end
    return true
end
