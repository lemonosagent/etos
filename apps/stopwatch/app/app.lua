brookesia_app = {}

local ui, clock, zh
local page = "main"
local running, start_ms, elapsed_ms = false, 0, 0
local laps = {}
local lap_count = 0

local function call(svc, fn, params)
    local reply = brookesia.call_function(svc, fn, params or "{}")
    assert(type(reply) == "string" and reply:match('"success"%s*:%s*true'), fn .. ": " .. tostring(reply))
    return reply
end

local function uptime_ms()
    return assert(tonumber(call(clock, "UptimeMs"):match('"data"%s*:%s*([0-9.eE+%-]+)')))
end

local function total_ms()
    return running and (elapsed_ms + (uptime_ms() - start_ms)) or elapsed_ms
end

local function fmt_sw(ms)
    local tenths = math.floor(ms / 100) % 10
    local secs = math.floor(ms / 1000) % 60
    local mins = math.floor(ms / 60000)
    if mins > 0 then
        return string.format("%02d:%02d", mins, secs)
    end
    return string.format("%02d.%d", secs, tenths)
end

local function show_main()
    page = "main"
    local ms = total_ms()
    local pct = math.floor((ms % 60000) * 100 / 60000)
    local st = #laps > 0 and string.format("%s %d · %s", zh and "计次" or "Lap", lap_count, laps[1])
               or (running and (zh and "计时中" or "Running") or (zh and "准备就绪" or "Ready"))
    call(ui, "ShowPage", string.format([[
      {"Page":{
        "template":"ring",
        "title":"%s",
        "ring":{"percent":%d,"color":"warn"},
        "value":"%s",
        "status":"%s",
        "actions":[
          {"id":"reset","icon":"reset"},
          {"id":"toggle","icon":"%s","primary":true},
          {"id":"lap","icon":"list"}
        ]
      }}
    ]], zh and "秒表" or "Stopwatch", pct, fmt_sw(ms), st, running and "pause" or "play"))
end

local function show_laps()
    page = "laps"
    local rows = {}
    for i, t in ipairs(laps) do
        rows[i] = string.format('{"id":"lap-%d","title":"#%d","value":"%s"}', i, lap_count - i + 1, t)
    end
    if #rows == 0 then
        rows[1] = string.format('{"id":"empty","title":"%s"}', zh and "暂无计次" or "No laps yet")
    end
    call(ui, "ShowPage", string.format(
        '{"Page":{"title":"%s","can_back":true,"rows":[%s]}}',
        zh and "计次记录" or "Laps", table.concat(rows, ",")))
end

local function refresh_main()
    if page ~= "main" then return end
    local ms = total_ms()
    local pct = math.floor((ms % 60000) * 100 / 60000)
    local st = #laps > 0 and string.format("%s %d · %s", zh and "计次" or "Lap", lap_count, laps[1])
               or (running and (zh and "计时中" or "Running") or (zh and "准备就绪" or "Ready"))
    call(ui, "Update", string.format(
        '{"Patch":{"values":{"value":"%s","status":"%s"},"ring_percent":%d,"action_icons":{"toggle":"%s"}}}',
        fmt_sw(ms), st, pct, running and "pause" or "play"))
end

function brookesia_app.on_start()
    local sys = assert(brookesia.start_service("WatchSystem"))
    local ctrl = call(sys, "GetControls")
    zh = ctrl:match('"language"%s*:%s*"zh%-CN"') ~= nil
    ui = assert(brookesia.start_service("WatchUI"))
    clock = assert(brookesia.start_service("WatchClock"))
    assert(brookesia.subscribe_event(ui, "ActionReady"))
    show_main()
    local timer = assert(brookesia.start_service("SystemTimer"))
    call(timer, "StartPeriodic", '{"Name":"sw","IntervalMs":100}')
    return true
end

function brookesia_app.on_event(service, event)
    if service ~= "WatchUI" or event ~= "ActionReady" then return end
    while true do
        local id = assert(call(ui, "TakeAction"):match('"data"%s*:%s*"([%w%$._%-]*)"'))
        if id == "" then return end
        if page == "laps" then
            if id == "$back" then show_main() end
        elseif id == "toggle" then
            if running then
                elapsed_ms = total_ms()
                running = false
            else
                start_ms = uptime_ms()
                running = true
            end
            refresh_main()
        elseif id == "reset" then
            running, elapsed_ms, laps, lap_count = false, 0, {}, 0
            refresh_main()
        elseif id == "lap" then
            if running then
                lap_count = lap_count + 1
                table.insert(laps, 1, fmt_sw(total_ms()))
                if #laps > 15 then table.remove(laps) end
                pcall(call, ui, "ShowToast", string.format('{"Text":"%s #%d","Kind":"info"}', zh and "已计次" or "Lap", lap_count))
                refresh_main()
            else
                show_laps()
            end
        end
    end
end

function brookesia_app.on_timer(_, name)
    if name == "sw" and running then refresh_main() end
end
