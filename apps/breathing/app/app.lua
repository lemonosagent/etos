brookesia_app = {}

local modes = {
    { id = "m1", en = "4-7-8", zh = "4-7-8", steps = { {4, "in", "info"}, {7, "hold", "purple"}, {8, "out", "accent"} } },
    { id = "m2", en = "Box",   zh = "方块",  steps = { {4, "in", "info"}, {4, "hold", "purple"}, {4, "out", "accent"}, {4, "hold", "warn"} } },
}
local cues = {
    en = { ["in"] = "Inhale", hold = "Hold", out = "Exhale", ready = "Tap play to begin", paused = "Paused" },
    zh = { ["in"] = "深吸气", hold = "屏息", out = "慢呼气", ready = "点按开始放松", paused = "已暂停" },
}

local sys, ui, clock, zh, cue
local mode_idx, running, step_idx, step_start_ms, paused_el, cycles = 1, false, 1, 0, nil, 0
local last_patch

local function call(svc, fn, params)
    local reply = brookesia.call_function(svc, fn, params or "{}")
    assert(type(reply) == "string" and reply:match('"success"%s*:%s*true'), fn .. ": " .. tostring(reply))
    return reply
end

local function set_awake(enabled)
    if sys then
        pcall(call, sys, "SetKeepAwake", enabled and '{"Enabled":true}' or '{"Enabled":false}')
    end
end

local function uptime_ms()
    return assert(tonumber(call(clock, "UptimeMs"):match('"data"%s*:%s*([0-9.eE+%-]+)')))
end

local function current_view()
    local m = modes[mode_idx]
    local st = m.steps[step_idx]
    local dur_ms = st[1] * 1000
    if not running then
        if paused_el then
            local el = math.max(0, math.min(dur_ms, paused_el))
            local frac = el / dur_ms
            local pct = st[2] == "out" and math.floor((1 - frac) * 100) or (st[2] == "in" and math.floor(frac * 100) or 100)
            local rem = math.max(1, math.min(st[1], math.ceil((dur_ms - el) / 1000)))
            return pct, st[3], tostring(rem), cue.paused
        end
        return 0, "info", tostring(st[1]), cue.ready
    end
    local now = uptime_ms()
    local el = math.max(0, now - step_start_ms)
    while el >= dur_ms do
        el = el - dur_ms
        step_idx = step_idx + 1
        if step_idx > #m.steps then
            step_idx = 1
            cycles = cycles + 1
        end
        st = m.steps[step_idx]
        dur_ms = st[1] * 1000
    end
    step_start_ms = now - el
    local frac = math.max(0, math.min(1, el / dur_ms))
    local pct = st[2] == "out" and math.floor((1 - frac) * 100) or (st[2] == "in" and math.floor(frac * 100) or 100)
    local rem = math.max(1, math.min(st[1], math.ceil((dur_ms - el) / 1000)))
    return pct, st[3], tostring(rem), cue[st[2]]
end

local function show_main()
    local pct, col, val, status = current_view()
    local segs = {}
    for i, m in ipairs(modes) do
        segs[i] = string.format('{"id":"%s","title":"%s","active":%s}', m.id, zh and m.zh or m.en, i == mode_idx and "true" or "false")
    end
    last_patch = nil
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
          {"id":"toggle","icon":"%s","primary":true}
        ]
      }}
    ]], pct, col, table.concat(segs, ","), val, cycles % 4, status, running and "pause" or "play"))
end

local function refresh_main()
    local pct, col, val, status = current_view()
    local patch = string.format(
        '{"Patch":{"values":{"value":"%s","status":"%s"},"ring_percent":%d,"ring_color":"%s","dots_filled":%d,"active_segment":"%s","action_icons":{"toggle":"%s"}}}',
        val, status, pct, col, cycles % 4, modes[mode_idx].id, running and "pause" or "play")
    if patch ~= last_patch then
        call(ui, "Update", patch)
        last_patch = patch
    end
end

function brookesia_app.on_start()
    sys = assert(brookesia.start_service("WatchSystem"))
    local ctrl = call(sys, "GetControls")
    zh = ctrl:match('"language"%s*:%s*"zh%-CN"') ~= nil
    cue = zh and cues.zh or cues.en
    ui = assert(brookesia.start_service("WatchUI"))
    clock = assert(brookesia.start_service("WatchClock"))
    assert(brookesia.subscribe_event(ui, "ActionReady"))
    show_main()
    local timer = assert(brookesia.start_service("SystemTimer"))
    call(timer, "StartPeriodic", '{"Name":"br","IntervalMs":120}')
    return true
end

function brookesia_app.on_event(service, event)
    if service ~= "WatchUI" or event ~= "ActionReady" then return end
    while true do
        local id = assert(call(ui, "TakeAction"):match('"data"%s*:%s*"([%w%$._%-]*)"'))
        if id == "" then return end
        if id == "toggle" then
            if running then
                local st = modes[mode_idx].steps[step_idx]
                paused_el = math.max(0, math.min(st[1] * 1000, uptime_ms() - step_start_ms))
                running = false
                set_awake(false)
            else
                step_start_ms = uptime_ms() - (paused_el or 0)
                paused_el = nil
                running = true
                set_awake(true)
            end
            refresh_main()
        elseif id == "reset" then
            running, step_idx, paused_el, cycles = false, 1, nil, 0
            set_awake(false)
            refresh_main()
        elseif id == "m1" or id == "m2" then
            mode_idx = id == "m1" and 1 or 2
            running, step_idx, paused_el, cycles = false, 1, nil, 0
            set_awake(false)
            refresh_main()
        end
    end
end

function brookesia_app.on_timer(_, name)
    if name == "br" and running then refresh_main() end
end

function brookesia_app.on_stop()
    running = false
    set_awake(false)
    return true
end
