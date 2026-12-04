brookesia_app = {}

local labels = {
    en = {
        phases = {"Focus", "Short", "Long"},
        full_phases = {"Focus", "Short break", "Long break"},
        running = "Running", paused = "Paused", ready = "Ready", done = "done",
        switching = "Switching background activity",
        settings = "Durations", tune = "Adjust minutes",
        save = "Save", saved = "Saved", save_error = "Could not save", min = " min",
        pick_after_pause = "Pause before switching",
        picked_after = "Next: ",
    },
    zh = {
        phases = {"专注", "短休", "长休"},
        full_phases = {"专注", "短休息", "长休息"},
        running = "进行中", paused = "已暂停", ready = "准备就绪", done = "完成",
        switching = "正在切换后台活动",
        settings = "时长设置", tune = "调整分钟",
        save = "保存", saved = "已保存", save_error = "保存失败", min = " 分钟",
        pick_after_pause = "暂停后再切换",
        picked_after = "下一阶段：",
    },
}
local phase_colors = {"accent", "info", "purple"}
local text
local system, ui, clock, storage
local duration_file = '{"Kind":"AppData","RelativePath":"durations.txt"}'
local staged_file = '{"Kind":"AppData","RelativePath":"durations.tmp"}'
local minutes, phase, focus_count
local deadline, remaining, displayed
local background_pending = false
local page, editing_phase, draft, custom_status

local function call(service, name, params)
    local reply = brookesia.call_function(service, name, params or "{}")
    assert(type(reply) == "string" and reply:match('"success"%s*:%s*true'), name .. ": " .. tostring(reply))
    return reply
end

local function load_minutes()
    local stat = call(storage, "StorageStat", '{"Location":' .. duration_file .. '}')
    if not stat:match('"exists"%s*:%s*true') then return end
    local raw = call(storage, "StorageRead", '{"Location":' .. duration_file .. '}')
    local a, b, c = raw:match('"data"%s*:%s*"(%d%d?),(%d%d?),(%d%d?)"')
    if a and tonumber(a) > 0 and tonumber(b) > 0 and tonumber(c) > 0 then
        return {tonumber(a), tonumber(b), tonumber(c)}
    end
end

local function save_minutes(updated)
    call(storage, "StorageWrite", string.format('{"Location":%s,"Data":"%d,%d,%d"}',
        staged_file, updated[1], updated[2], updated[3]))
    call(storage, "StorageRename", '{"From":' .. staged_file .. ',"To":' .. duration_file .. '}')
end

local function uptime_ms()
    return assert(tonumber(call(clock, "UptimeMs"):match('"data"%s*:%s*([0-9.eE+%-]+)')))
end

local function formatted(ms)
    local seconds = math.ceil(ms / 1000)
    return string.format("%02d:%02d", math.floor(seconds / 60), seconds % 60)
end

local function full_duration()
    return minutes[phase] * 60000
end

local function ring_percent()
    local total = full_duration()
    if total <= 0 then return 0 end
    return math.max(0, math.min(100, math.floor(remaining * 100 / total + 0.5)))
end

local function status_text()
    if background_pending then return text.switching end
    if custom_status then return custom_status end
    local state = deadline and text.running or (remaining < full_duration() and text.paused or text.ready)
    return text.full_phases[phase] .. " · " .. state
end

local function filled_dots()
    if phase == 3 and focus_count > 0 and focus_count % 4 == 0 then
        return 4
    end
    return focus_count % 4
end

local function show_main()
    page = "main"
    displayed = formatted(remaining)
    local segs = {}
    for i = 1, 3 do
        segs[i] = string.format('{"id":"seg-%d","title":"%s","active":%s}',
            i, text.phases[i], i == phase and "true" or "false")
    end
    local icon = deadline and "pause" or "play"
    call(ui, "ShowPage", string.format([[
      {"Page":{
        "template":"ring",
        "ring":{"percent":%d,"color":"%s"},
        "segments":[%s],
        "value":"%s",
        "dots":{"total":4,"filled":%d},
        "status":"%s",
        "actions":[
          {"id":"reset","icon":"reset"},
          {"id":"toggle","icon":"%s","primary":true},
          {"id":"durations","icon":"settings"}
        ]
      }}
    ]], ring_percent(), phase_colors[phase], table.concat(segs, ","), displayed, filled_dots(), status_text(), icon))
end

local function refresh_main()
    if page ~= "main" then return end
    displayed = formatted(remaining)
    local icon = deadline and "pause" or "play"
    call(ui, "Update", string.format(
        '{"Patch":{"values":{"value":"%s","status":"%s"},"ring_percent":%d,"ring_color":"%s","dots_filled":%d,"active_segment":"seg-%d","action_icons":{"toggle":"%s"}}}',
        displayed, status_text(), ring_percent(), phase_colors[phase], filled_dots(), phase, icon))
end

local function show_durations()
    page = "durations"
    local rows = {}
    for i, name in ipairs(text.full_phases) do
        rows[i] = string.format('{"id":"phase-%d","title":"%s","value":"%d%s","action":true}',
            i, name, minutes[i], text.min)
    end
    call(ui, "ShowPage", string.format('{"Page":{"title":"%s","can_back":true,"rows":[%s]}}',
        text.settings, table.concat(rows, ",")))
end

local function show_editor(selected)
    page = "editor"
    editing_phase, draft = selected, minutes[selected]
    call(ui, "ShowPage", string.format([[
      {"Page":{"title":"%s","can_back":true,"value":"%d","status":"%s",
        "buttons":[{"id":"minus","title":"−"},{"id":"plus","title":"+"}],
        "rows":[{"id":"save","title":"%s","action":true}]}}
    ]], text.full_phases[selected], draft, text.tune, text.save))
end

local function reset_phase()
    deadline, remaining, custom_status = nil, full_duration(), nil
end

local function timer_state()
    return call(system, "GetBackgroundTask", '{"Kind":"timer"}')
end

local function arm_timer()
    call(system, "SetBackgroundTask", string.format(
        '{"Kind":"timer","Label":"%s","Phase":"%d:%d","RemainingMs":%d,"DurationMs":%d,"DoneText":"%s %s","Color":"%s"}',
        text.phases[phase], phase, focus_count, remaining, full_duration(), text.full_phases[phase], text.done, phase_colors[phase]))
    deadline = assert(tonumber(timer_state():match('"deadline_ms"%s*:%s*(%d+)')))
end

local function clear_timer()
    call(system, "ClearBackgroundTask", '{"Kind":"timer"}')
end

local function finish_phase()
    if phase == 1 then
        focus_count = focus_count + 1
        phase = focus_count % 4 == 0 and 3 or 2
    else
        phase = 1
    end
    reset_phase()
    custom_status = text.picked_after .. text.full_phases[phase]
end

local function on_tap(id)
    if background_pending then return end
    if page == "main" then
        if id == "toggle" then
            custom_status = nil
            if deadline then
                local ok_s, st = pcall(timer_state)
                local srv_rem = ok_s and tonumber(st:match('"remaining_ms"%s*:%s*(%d+)'))
                remaining = srv_rem or (deadline - uptime_ms())
                deadline = nil
                if remaining <= 0 then
                    finish_phase()
                    pcall(clear_timer)
                else
                    clear_timer()
                end
            else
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
                        text == labels.zh and "无法启动番茄钟" or "Could not start timer"))
                end
            end
            refresh_main()
        elseif id == "reset" then
            clear_timer()
            reset_phase()
            refresh_main()
        elseif id == "durations" then
            if deadline then
                pcall(call, ui, "ShowToast", string.format('{"Text":"%s","Kind":"warn"}', text.pick_after_pause))
            else
                show_durations()
            end
        else
            local seg = tonumber(id:match("^seg%-([123])$"))
            if seg and seg ~= phase then
                if deadline then
                    pcall(call, ui, "ShowToast", string.format('{"Text":"%s","Kind":"warn"}', text.pick_after_pause))
                else
                    clear_timer()
                    phase = seg
                    reset_phase()
                    refresh_main()
                end
            end
        end
    elseif page == "durations" then
        if id == "$back" then
            show_main()
        else
            local selected = tonumber(id:match("^phase%-([123])$"))
            if selected then
                show_editor(selected)
            end
        end
    elseif page == "editor" then
        if id == "$back" then
            show_durations()
        elseif id == "minus" or id == "plus" then
            draft = math.max(1, math.min(99, draft + (id == "plus" and 1 or -1)))
            call(ui, "SetText", string.format('{"Values":{"value":"%d","status":"%s"}}', draft, text.tune))
        elseif id == "save" then
            if draft ~= minutes[editing_phase] then
                local updated = {minutes[1], minutes[2], minutes[3]}
                updated[editing_phase] = draft
                if not pcall(save_minutes, updated) then
                    pcall(call, ui, "ShowToast", string.format('{"Text":"%s","Kind":"error"}', text.save_error))
                    return
                end
                minutes = updated
                if editing_phase == phase then
                    clear_timer()
                    reset_phase()
                end
                pcall(call, ui, "ShowToast", string.format('{"Text":"%s","Kind":"success"}', text.saved))
            end
            show_durations()
        end
    end
end

function brookesia_app.on_start()
    system = assert(brookesia.start_service("WatchSystem"))
    local controls = call(system, "GetControls")
    text = controls:match('"language"%s*:%s*"zh%-CN"') and labels.zh or labels.en
    ui = assert(brookesia.start_service("WatchUI"))
    clock = assert(brookesia.start_service("WatchClock"))
    storage = assert(brookesia.start_service("SystemCore"))
    local ok, saved = pcall(load_minutes)
    minutes = ok and saved or {25, 5, 15}
    phase, focus_count = 1, 0
    reset_phase()

    local state = timer_state()
    local saved_phase, saved_count = state:match('"phase"%s*:%s*"([123]):(%d+)"')
    saved_phase = saved_phase or state:match('"phase"%s*:%s*"([123])"')
    if saved_phase then
        phase, focus_count = tonumber(saved_phase), tonumber(saved_count) or 0
        remaining = assert(tonumber(state:match('"remaining_ms"%s*:%s*(%d+)')))
        if remaining > 0 then
            deadline = assert(tonumber(state:match('"deadline_ms"%s*:%s*(%d+)')))
        else
            finish_phase()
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
        if background_pending and items:match('"owner"%s*:%s*"watch%.app%.pomodoro"') then
            background_pending = false
            if items:match('"proceed"%s*:%s*true') then
                if not pcall(arm_timer) then
                    deadline = nil
                    pcall(call, ui, "ShowToast", string.format('{"Text":"%s","Kind":"error"}',
                        text == labels.zh and "无法启动番茄钟" or "Could not start timer"))
                end
            else
                pcall(call, ui, "ShowToast", string.format('{"Text":"%s","Kind":"error"}',
                    text == labels.zh and "后台任务槽被占用" or "Background slot busy"))
            end
            refresh_main()
        end
        return
    end
    if service ~= "WatchUI" or event ~= "ActionReady" then
        return
    end
    while true do
        local id = assert(call(ui, "TakeAction"):match('"data"%s*:%s*"([%w%$._%-]*)"'))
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
        remaining = srv_rem or (deadline - uptime_ms())
        if remaining <= 0 then
            finish_phase()
            refresh_main()
        elseif formatted(remaining) ~= displayed then
            refresh_main()
        end
    end
end

function brookesia_app.on_stop()
    if not deadline and custom_status then
        pcall(clear_timer)
    end
    return true
end
