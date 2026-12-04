brookesia_app = {}

local tracks = {
    {0, "Neon Drift", "00:36"},
    {1, "Starlight", "00:40"},
    {2, "Rainy Lo-Fi", "00:44"},
    {3, "8-Bit Pulse", "00:32"},
}

local sys, ui, hw, files, zh
local page = "main"
local playing, track_idx, title, elapsed, duration, percent = false, 0, "Neon Drift", 0, 36, 0
local wav_mode = false
local file_path = ""
local wav_files = {}
local library_page = 1
local wav_per_page = 16
local pending_playback

local function call(svc, fn, params)
    local reply = brookesia.call_function(svc, fn, params or "{}")
    assert(type(reply) == "string" and reply:match('"success"%s*:%s*true'), fn .. ": " .. tostring(reply))
    return reply
end

local function json_esc(text, limit)
    return watch_json.quote(text or "", limit):sub(2, -2)
end

local function sync_bg()
    if playing then
        pcall(call, sys, "SetBackgroundTask", string.format(
            '{"Kind":"audio","Label":"%s","Color":"purple"}', json_esc(title, 110)))
    else
        pcall(call, sys, "ClearBackgroundTask", '{"Kind":"audio"}')
    end
end

local function parse_status(raw)
    local data = (watch_json.decode(raw) or {}).data or {}
    playing = data.playing == true
    wav_mode = data.wav_mode == true
    file_path = data.file_path or ""
    track_idx = data.track or 0
    title = data.title or "Neon Drift"
    elapsed = data.elapsed or 0
    duration = data.duration or 36
    percent = data.percent or 0
end

local function fmt_time(s)
    return string.format("%02d:%02d", math.floor(s / 60), s % 60)
end

local function show_main()
    page = "main"
    local icon = playing and "pause" or "play"
    local status_str = string.format("%s · %s",
        playing and (zh and "播放中" or "Playing") or (zh and "已暂停" or "Paused"),
        fmt_time(duration))
    call(ui, "ShowPage", string.format([[
      {"Page":{
        "template":"ring",
        "segments":[
          {"id":"tab-play","title":"%s","active":true},
          {"id":"tab-lib","title":"%s","active":false}
        ],
        "ring":{"percent":%d,"color":"purple"},
        "value":"%s",
        "dots":{"total":4,"filled":%d},
        "sub_value":"%s",
        "status":"%s",
        "actions":[
          {"id":"prev","icon":"prev"},
          {"id":"toggle","icon":"%s","primary":true},
          {"id":"next","icon":"next"}
        ]
      }}
    ]],
    zh and "播放" or "Now",
    zh and "曲库" or "Library",
    percent,
    fmt_time(elapsed),
    wav_mode and 4 or (track_idx + 1),
    json_esc(title, 110),
    status_str,
    icon))
end

local function show_library(page_number)
    page = "lib"
    if not page_number then wav_files = {} end
    if files and not page_number then
        local ok, raw = pcall(call, files, "List", '{"Path":"music","Kind":"audio"}')
        if ok then
            local data = (watch_json.decode(raw) or {}).data or {}
            for _, item in ipairs(data.entries or {}) do
                if item.type == "file" and item.name:lower():match("%.wav$") then
                    wav_files[#wav_files + 1] = {name = item.name, fs_path = item.fs_path}
                end
            end
        end
    end

    local pages = math.max(1, math.ceil(#wav_files / wav_per_page))
    library_page = math.max(1, math.min(page_number or 1, pages))
    local rows = {}
    local first = (library_page - 1) * wav_per_page + 1
    for i = first, math.min(#wav_files, first + wav_per_page - 1) do
        local wf = wav_files[i]
        local sel = (wav_mode and file_path == wf.fs_path) and "true" or "false"
        rows[#rows + 1] = string.format(
            '{"id":"wav-%d","title":"%s","subtitle":"%s","icon":"audio","selected":%s,"action":true}',
            i, json_esc(wf.name, 160), zh and "本地 WAV" or "Local WAV", sel)
    end
    for _, tr in ipairs(tracks) do
        local idx = tr[1]
        local sel = (not wav_mode and track_idx == idx) and "true" or "false"
        rows[#rows + 1] = string.format(
            '{"id":"synth-%d","title":"%s","subtitle":"%s · %s","icon":"audio","selected":%s,"action":true}',
            idx, tr[2], zh and "合成" or "Synth", tr[3], sel)
    end

    local status = ""
    local buttons = {}
    if pages > 1 then
        status = string.format(zh and '"status":"第 %d / %d 页",' or '"status":"Page %d of %d",', library_page, pages)
        if library_page > 1 then
            buttons[#buttons + 1] = zh and '{"id":"lib-prev","title":"上一页"}' or '{"id":"lib-prev","title":"Previous"}'
        end
        if library_page < pages then
            buttons[#buttons + 1] = zh and '{"id":"lib-next","title":"下一页"}' or '{"id":"lib-next","title":"Next"}'
        end
    end
    call(ui, "ShowPage", string.format(
        '{"Page":{"template":"reader","title":"%s","can_back":true,%s"rows":[%s],"buttons":[%s]}}',
        zh and "曲库" or "Library", status,
        table.concat(rows, ","), table.concat(buttons, ",")))

end

local function refresh_main()
    if page ~= "main" then return end
    local icon = playing and "pause" or "play"
    local status_str = string.format("%s · %s",
        playing and (zh and "播放中" or "Playing") or (zh and "已暂停" or "Paused"),
        fmt_time(duration))
    call(ui, "Update", string.format(
        '{"Patch":{"values":{"value":"%s","sub_value":"%s","status":"%s"},"ring_percent":%d,"dots_filled":%d,"action_icons":{"toggle":"%s"}}}',
        fmt_time(elapsed), json_esc(title, 110), status_str, percent, wav_mode and 4 or (track_idx + 1), icon))
end

local function request_playback(params, render, wav)
    if pending_playback then return end
    local function play()
        local ok, status = pcall(call, hw, "MusicControl", params)
        if ok then
            parse_status(status)
            sync_bg()
            render()
        else
            local message = wav and (zh and "无法播放此 WAV" or "Cannot play this WAV")
                or (zh and "无法开始播放" or "Cannot start playback")
            pcall(call, ui, "ShowToast", string.format('{"Text":"%s","Kind":"error"}', message))
        end
    end
    local reply = call(sys, "RequestBackground", '{"Kind":"audio"}')
    if reply:match('"granted"%s*:%s*true') then play() else pending_playback = play end
end

function brookesia_app.on_start()
    sys = assert(brookesia.start_service("WatchSystem"))
    local ctrl = call(sys, "GetControls")
    zh = ctrl:match('"language"%s*:%s*"zh%-CN"') ~= nil
    ui = assert(brookesia.start_service("WatchUI"))
    hw = assert(brookesia.start_service("WatchHardware"))
    local ok, svc = pcall(brookesia.start_service, "WatchFiles")
    if ok then files = svc end
    assert(brookesia.subscribe_event(ui, "ActionReady"))
    assert(brookesia.subscribe_event(sys, "BackgroundDecision"))
    parse_status(call(hw, "MusicStatus"))
    sync_bg()
    show_main()
    local timer = assert(brookesia.start_service("SystemTimer"))
    call(timer, "StartPeriodic", '{"Name":"tick","IntervalMs":500}')
    return true
end

function brookesia_app.on_event(service, event, items)
    if service == "WatchSystem" and event == "BackgroundDecision" then
        if pending_playback and items:match('"owner"%s*:%s*"watch%.app%.music"') then
            local play = pending_playback
            pending_playback = nil
            if items:match('"proceed"%s*:%s*true') then play() end
        end
        return
    end
    if service ~= "WatchUI" or event ~= "ActionReady" then return end
    while true do
        local id = assert(call(ui, "TakeAction"):match('"data"%s*:%s*"([%w%$._%-]*)"'))
        if id == "" then return end
        if id == "tab-lib" then
            show_library()
        elseif id == "lib-prev" or id == "lib-next" then
            show_library(library_page + (id == "lib-prev" and -1 or 1))
        elseif id == "$back" or id == "tab-play" then
            pcall(function() parse_status(call(hw, "MusicStatus")) end)
            sync_bg()
            show_main()
        elseif id == "toggle" then
            if playing then
                parse_status(call(hw, "MusicControl", '{"Action":"pause"}'))
                sync_bg()
                refresh_main()
            else
                request_playback('{"Action":"play"}', refresh_main)
            end
        elseif id == "prev" or id == "next" then
            if pending_playback then return end
            local ok, status = pcall(call, hw, "MusicControl", '{"Action":"' .. id .. '"}')
            if ok then
                parse_status(status)
                sync_bg()
                refresh_main()
            else
                pcall(call, ui, "ShowToast", string.format('{"Text":"%s","Kind":"error"}',
                    zh and "音频正被其他应用占用" or "Audio owned by another app"))
            end
        else
            local widx = tonumber(id:match("^wav%-(%d+)$"))
            local sidx = tonumber(id:match("^synth%-(%d+)$"))
            if widx and wav_files[widx] then
                request_playback(string.format('{"Action":"play_file","Path":"%s"}',
                    json_esc(wav_files[widx].fs_path)), show_main, true)
            elseif sidx then
                request_playback(string.format('{"Action":"select","Track":%d}', sidx), show_main)
            end
        end
    end
end

function brookesia_app.on_timer(_, name)
    if name == "tick" and playing then
        local old_title, old_playing = title, playing
        local ok, status = pcall(call, hw, "MusicStatus")
        if not ok then return end
        parse_status(status)
        if title ~= old_title or playing ~= old_playing then
            sync_bg()
        end
        if page == "main" then
            refresh_main()
        end
    end
end

function brookesia_app.on_stop()
    pcall(function() parse_status(call(hw, "MusicStatus")) end)
    sync_bg()
    return true
end
