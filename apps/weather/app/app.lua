brookesia_app = {}
local wifi = require("watch_wifi")
local en = {
    title="Weather", feels="Feels like", humidity="Humidity", wind="Wind", forecast="3-Day Forecast",
    uv="UV Index", pressure="Pressure", visibility="Visibility", sun="Sunrise / Sunset",
    today="Today", tomorrow="Tomorrow", forecast_unavailable="Forecast unavailable", source="QWeather", refresh="Refresh",
    loading="Updating weather…",
    settings="Open App Management → Weather. Enter a region, API Host and API Key.",
    host="Check the API Host in App Management.", auth="Check your API Key and project permissions.",
    quota="Check your QWeather account balance.", limit="Too many requests. Try again later.",
    no_data="No data for this region. Try a city name or LocationID.", network="Check Wi-Fi and the watch time.",
    response="Incomplete weather data.", provider="Weather service unavailable.", storage="Cannot read settings.",
    memory="Low memory. Close another app and retry."
}
local zh = {
    title="天气", feels="体感", humidity="湿度", wind="风力", forecast="未来3天",
    uv="紫外线", pressure="气压", visibility="能见度", sun="日出 / 日落",
    today="今天", tomorrow="明天", day3="后天", forecast_unavailable="暂无预报", source="和风天气 · QWeather", refresh="刷新",
    loading="正在更新天气…",
    settings="请在「应用管理 → 天气」填写地区、API Host 和 API Key。",
    host="请在应用管理中核对 API Host。", auth="请检查密钥和项目权限。",
    quota="请检查和风天气账户余额。", limit="请求频繁，请稍后重试。",
    no_data="该地区暂无数据，请核对城市名或 LocationID。", network="请检查无线网络和手表时间。",
    response="天气数据不完整。", provider="天气服务暂时不可用。", storage="无法读取配置。",
    memory="可用内存不足，请关闭其他应用后重试。"
}
local ui, weather, timer, system, lang, t
local polling, poll_interval, last_page

local function call(service, name, args)
    local result = brookesia.call_function(service, name, args or "{}")
    if type(result) ~= "string" or not result:match('"success"%s*:%s*true') then
        error("Weather: " .. name)
    end
    return result
end

-- The service returns a flat object of strings. Keep their JSON quoting intact
-- so city names and source credits pass losslessly to the page renderer.
local function fields(reply)
    local _, pos = reply:find('"data"%s*:%s*{')
    local data = {}
    while pos do
        local start, tail, key = reply:find('%s*"([%w_]+)"%s*:%s*"', pos + 1)
        if start ~= pos + 1 then break end
        local i = tail + 1
        while i <= #reply do
            local c = reply:byte(i)
            if c == 34 then break end
            i = i + (c == 92 and 2 or 1)
        end
        if i > #reply then break end
        data[key] = reply:sub(tail, i)
        local _, comma = reply:find("^%s*,", i + 1)
        pos = comma
    end
    return data
end

local function literal(s) return '"' .. s .. '"' end -- fixed translations only
local function non_empty(v) return v and v ~= '""' end

local function format_scale(raw)
    if not non_empty(raw) then return nil end
    local s = raw:sub(2, -2)
    if lang == "zh" then
        return '"' .. s .. '级"'
    end
    return '"Lv.' .. s .. '"'
end

local function render(d, state)
    local parts = {}
    local function put(k, v)
        if non_empty(v) then parts[#parts+1] = '"' .. k .. '":' .. v end
    end
    local has_forecast = d.forecast_current ~= '"no"'
    put("city", d.city or literal(t.title))
    put("area", d.area)
    put("observed", d.observed)
    if state ~= "ready" and not non_empty(d.temperature) then
        local notice = wifi.pending() and wifi.message("connecting", lang == "zh") or (t[state] or t.provider)
        put("notice", literal(notice))
    end
    put("temp", d.temperature)
    if has_forecast then
        put("temp_min", d.temp_min)
        put("temp_max", d.temp_max)
    end
    put("condition", d.condition)
    put("icon", d.icon)
    put("feels", d.feels)
    put("humidity", d.humidity)
    put("wind", d.wind)
    put("wind_dir", d.wind_dir)
    put("wind_scale", format_scale(d.wind_scale))
    put("pressure", d.pressure)
    put("visibility", d.visibility)
    if has_forecast then
        put("uv", d.uv)
        put("sunrise", d.sunrise)
        put("sunset", d.sunset)
    end
    put("feels_label", literal(t.feels))
    put("humidity_label", literal(t.humidity))
    put("wind_label", literal(t.wind))
    put("forecast_label", literal(t.forecast))
    put("uv_label", literal(t.uv))
    put("pressure_label", literal(t.pressure))
    put("visibility_label", literal(t.visibility))
    put("sun_label", literal(t.sun))
    put("refresh_label", literal(t.refresh))
    put("source_label", literal(t.source))
    put("tomorrow_label", literal(t.tomorrow))
    put("forecast_unavailable", literal(t.forecast_unavailable))

    local fc = {}
    for i = 0, 2 do
        local p = "day" .. i .. "_"
        if has_forecast and non_empty(d[p .. "min"]) and non_empty(d[p .. "max"]) then
            local relative_label = (i == 0 and literal(t.today))
                     or (i == 1 and literal(t.tomorrow))
                     or (i == 2 and t.day3 and literal(t.day3))
            local lbl = (state == "ready" and relative_label) or d[p .. "date"] or literal("")
            local icon = non_empty(d[p .. "icon"]) and d[p .. "icon"] or '""'
            fc[#fc+1] = '{"label":' .. lbl .. ',"icon":' .. icon ..
                        ',"min":' .. d[p .. "min"] .. ',"max":' .. d[p .. "max"] .. '}'
        end
    end
    if #fc > 0 then
        parts[#parts+1] = '"forecast":[' .. table.concat(fc, ",") .. ']'
    end
    if has_forecast then
        local tomorrow = {}
        for _, key in ipairs({"date", "icon", "min", "max", "condition", "humidity", "uv"}) do
            local value = d["day1_" .. key]
            if non_empty(value) then tomorrow[#tomorrow+1] = '"' .. key .. '":' .. value end
        end
        if #tomorrow > 0 then
            parts[#parts+1] = '"tomorrow":{' .. table.concat(tomorrow, ",") .. '}'
        end
    end

    local hr = {}
    for i = 0, 11 do
        local p = "h" .. i .. "_"
        if has_forecast and non_empty(d[p .. "temp"]) then
            local h = non_empty(d[p .. "hour"]) and d[p .. "hour"] or '""'
            local ic = non_empty(d[p .. "icon"]) and d[p .. "icon"] or '""'
            hr[#hr+1] = '{"hour":' .. h .. ',"temp":' .. d[p .. "temp"] .. ',"icon":' .. ic .. '}'
        end
    end
    if #hr > 0 then
        parts[#parts+1] = '"hourly":[' .. table.concat(hr, ",") .. ']'
    end

    local credits = {}
    for i = 1, 8 do
        if non_empty(d["source" .. i]) then credits[#credits+1] = d["source" .. i] end
    end
    if #credits > 0 then
        parts[#parts+1] = '"credits":[' .. table.concat(credits, ",") .. ']'
    end

    local page = '{"Page":{"template":"weather","title":' .. (d.city or literal(t.title)) ..
                 ',"weather":{' .. table.concat(parts, ",") .. '}}}'
    if last_page ~= page then call(ui, "ShowPage", page); last_page = page end
end

local function update(force)
    local args = force and ('{"Language":"' .. lang .. '","Force":true}') or ('{"Language":"' .. lang .. '"}')
    local ok, reply = pcall(call, weather, "GetCurrent", args)
    local d = ok and fields(reply) or {}
    local state = d.state and d.state:match('^"([a-z_]+)"$') or "provider"
    render(d, state)
    local interval = state == "loading" and 700 or 30000
    if not polling or interval ~= poll_interval then
        if polling then pcall(call, timer, "Stop", string.format('{"TimerId":%d}', polling)) end
        local ok_t, treply = pcall(call, timer, "StartPeriodic", string.format('{"Name":"weather","IntervalMs":%d}', interval))
        if ok_t then
            polling = tonumber(treply:match('"data"%s*:%s*([%d.eE+%-]+)')) or false
            poll_interval = interval
        else
            polling = false
        end
    end
    return d, state
end

local function refresh(force)
    local d, state = update(force)
    if d.configured ~= '"yes"' or (state ~= "network" and state ~= "cached" and not force) or wifi.pending() then return end
    if state == "loading" then return end
    wifi.request(system, function() update(force) end, function(reason)
        update(false)
        pcall(call, ui, "ShowToast", '{"Kind":"error","Text":' .. watch_json.quote(wifi.message(reason, lang == "zh")) .. '}')
    end)
    if wifi.pending() then render(d, state) end
end

function brookesia_app.on_start()
    system = assert(brookesia.start_service("WatchSystem"))
    local chinese = call(system, "GetControls"):match('"language"%s*:%s*"zh%-CN"')
    t, lang = chinese and zh or en, chinese and "zh" or "en"
    ui = assert(brookesia.start_service("WatchUI"))
    weather = assert(brookesia.start_service("WatchWeather"))
    timer = assert(brookesia.start_service("SystemTimer"))
    assert(brookesia.subscribe_event(ui, "ActionReady"))
    last_page, polling = nil, false
    refresh()
    return true
end
function brookesia_app.on_timer(_, name)
    if wifi.on_timer(name) then return end
    if name == "weather" and polling then update() end
end
function brookesia_app.on_event(service, event)
    if service ~= "WatchUI" or event ~= "ActionReady" then return end
    while true do
        local id = call(ui, "TakeAction"):match('"data"%s*:%s*"([%w_$.-]*)"')
        if not id or id == "" then return end
        if id == "refresh" then refresh(true) end
    end
end
function brookesia_app.on_stop()
    wifi.cancel()
    if polling then pcall(call, timer, "Stop", string.format('{"TimerId":%d}', polling)) end
    polling, last_page = false, nil
    return true
end
