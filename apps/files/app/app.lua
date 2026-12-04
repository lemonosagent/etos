brookesia_app = {}
local wifi = require("watch_wifi")

local sys, ui, files, hw, zh
local view = "dir"       -- "dir" | "file" | "http"
local cur_path = ""
local parent_path = ""
local entries = {}
local selected_entry = nil
local http_running = false
local http_url = ""
local http_code = ""
local http_uploaded = 0
local http_last = ""

local function call(svc, fn, params)
    local reply = brookesia.call_function(svc, fn, params or "{}")
    assert(type(reply) == "string" and reply:match('"success"%s*:%s*true'), fn .. ": " .. tostring(reply))
    return reply
end

local function json_esc(text, limit)
    return watch_json.quote(text or "", limit):sub(2, -2)
end

local function fmt_size(b)
    b = tonumber(b) or 0
    if b < 1024 then
        return string.format("%d B", b)
    elseif b < 1048576 then
        return string.format("%.1f KB", b / 1024)
    else
        return string.format("%.2f MB", b / 1048576)
    end
end

local function icon_for_kind(kind)
    if kind == "dir" then return "folder" end
    if kind == "audio" then return "audio" end
    if kind == "image" then return "image" end
    return "file"
end

local function parse_entries(raw)
    local data = (watch_json.decode(raw) or {}).data or {}
    cur_path = data.path or ""
    parent_path = data.parent or ""
    entries = data.entries or {}
    return data.used_bytes or 0, data.free_bytes or 0
end

local function parse_http(raw)
    local data = (watch_json.decode(raw) or {}).data or {}
    http_running = data.running == true
    http_url = data.url or ""
    http_code = data.pair_code or ""
    http_uploaded = data.uploaded_count or 0
    http_last = data.last_uploaded or ""
end

local function show_dir(path)
    wifi.cancel()
    view = "dir"
    local params = path == "" and '{"Path":"","Kind":"dir"}'
        or string.format('{"Path":"%s"}', json_esc(path))
    local ok, raw = pcall(call, files, "List", params)
    if not ok then
        pcall(call, ui, "ShowToast", string.format('{"Text":"%s","Kind":"error"}', zh and "无法打开目录" or "Failed"))
        return
    end
    local used_b, free_b = parse_entries(raw)
    pcall(function() parse_http(call(files, "HttpServerStatus")) end)

    local title = cur_path:match("[^/]+$") or (zh and "文件管理" or "Files")
    local cap_str = zh
        and string.format("已用 %s · 空闲 %s", fmt_size(used_b), fmt_size(free_b))
        or string.format("Used %s · Free %s", fmt_size(used_b), fmt_size(free_b))
    local rows = {}
    for i = 1, math.min(#entries, 18) do
        local e = entries[i]
        if e.type == "dir" then
            rows[#rows + 1] = string.format('{"id":"item-%d","title":"%s","icon":"folder","action":true}', i, json_esc(e.name, 160))
        else
            rows[#rows + 1] = string.format(
                '{"id":"item-%d","title":"%s","subtitle":"%s","icon":"%s","action":true}',
                i, json_esc(e.name, 160), fmt_size(e.size), icon_for_kind(e.kind))
        end
    end
    if #rows == 0 then
        rows[#rows + 1] = string.format(
            '{"id":"empty","title":"%s","subtitle":"%s","icon":"folder"}',
            zh and "当前目录为空" or "Folder is empty",
            zh and "点击上方「网页传输」从电脑浏览器上传文件" or "Tap HTTP Transfer to upload files")
    end

    local http_btn = http_running
        and (zh and "传输中" or "HTTP ON")
        or (zh and "网页传输" or "HTTP")

    call(ui, "ShowPage", string.format(
        '{"Page":{"template":"reader","title":"%s","can_back":%s,"status":"%s","buttons":[{"id":"open-http","title":"%s","primary":true}],"rows":[%s]}}',
        json_esc(title, 160),
        cur_path ~= "" and "true" or "false",
        json_esc(cap_str),
        json_esc(http_btn),
        table.concat(rows, ",")
    ))
end

local function control_http(action)
    if action == "start" or (action == "toggle" and not http_running) then
        pcall(function() parse_http(call(files, "HttpServerStatus")) end)
        if http_url == "" then
            pcall(call, ui, "ShowToast", string.format('{"Text":"%s","Kind":"error"}',
                zh and "请先连接 Wi-Fi 再开启服务" or "Connect Wi-Fi first"))
            return false
        end
    end
    local ok, reply = pcall(call, files, "HttpServerControl", '{"Action":"' .. action .. '"}')
    if ok then
        parse_http(reply)
        pcall(call, sys, "SetKeepAwake", http_running and '{"Enabled":true}' or '{"Enabled":false}')
    else
        local msg = tostring(reply or "")
        local text = msg:match("Connect Wi%-Fi") and (zh and "请先连接 Wi-Fi 再开启服务" or "Connect Wi-Fi first")
            or msg:match("Close application configuration") and (zh and "请先关闭应用管理" or "Close App Manager first")
            or msg:match("File transfer is in use") and (zh and "文件传输正被其他应用占用" or "File transfer in use")
            or (zh and "文件传输操作失败，请重试" or "File transfer failed. Try again.")
        pcall(call, ui, "ShowToast", string.format('{"Text":"%s","Kind":"error"}', json_esc(text)))
    end
    return ok
end

local function show_http_page()
    view = "http"
    pcall(function() parse_http(call(files, "HttpServerStatus")) end)
    local addr = http_url ~= "" and http_url or (zh and "请先连接 Wi-Fi" or "Connect Wi-Fi first")
    local st = http_running
        and (zh and string.format("已开启 · 已传 %d 个文件", http_uploaded)
                or string.format("Server ON · %d uploaded", http_uploaded))
        or (zh and "已关闭" or "Server off")
    local waiting = wifi.pending()
    if waiting then st = wifi.message("connecting", zh) end

    local rows = {
        string.format('{"id":"http-url","title":"%s","subtitle":"%s","icon":"wifi"}',
            json_esc(addr),
            zh and "电脑浏览器打开此地址即可上传与查看列表" or "Open in PC browser to upload & view files"),
        string.format('{"id":"http-root","title":"%s","subtitle":"%s","icon":"folder"}',
            zh and "系统保留目录" or "System Folders",
            "/littlefs/{pictures,documents,music}"),
    }
    if http_running and http_code ~= "" then
        rows[#rows + 1] = string.format('{"id":"http-pin","title":"%s","subtitle":"%s","icon":"wifi"}',
            (zh and "配对码 " or "Pairing code ") .. http_code,
            zh and "在网页输入此码后传输文件" or "Enter this code in the browser")
    end
    if http_last ~= "" then
        rows[#rows + 1] = string.format('{"id":"http-last","title":"%s","subtitle":"%s","icon":"upload"}',
            zh and "最近上传文件" or "Last Uploaded",
            json_esc("/littlefs/" .. http_last, 160))
    end

    local toggle_title = waiting and (zh and "取消" or "Cancel")
        or (http_running and (zh and "关闭服务" or "Stop HTTP") or (zh and "开启服务" or "Start HTTP"))

    call(ui, "ShowPage", string.format(
        '{"Page":{"template":"reader","title":"%s","can_back":true,"status":"%s","buttons":[{"id":"toggle-http","title":"%s","primary":%s},{"id":"back-dir","title":"%s"}],"rows":[%s]}}',
        zh and "网页传输" or "HTTP Transfer",
        json_esc(st),
        json_esc(toggle_title),
        not http_running and "true" or "false",
        zh and "文件列表" or "File List",
        table.concat(rows, ",")
    ))
end

local function start_transfer()
    pcall(function() parse_http(call(files, "HttpServerStatus")) end)
    if http_url ~= "" then
        control_http("start")
    else
        wifi.request(sys, function()
            control_http("start")
            show_http_page()
        end, function(reason)
            show_http_page()
            pcall(call, ui, "ShowToast", '{"Kind":"error","Text":' .. watch_json.quote(wifi.message(reason, zh)) .. '}')
        end)
    end
end

local function show_file_detail(e)
    view = "file"
    selected_entry = e
    local rows = {
        string.format('{"id":"info-path","title":"%s","subtitle":"%s","icon":"%s"}',
            zh and "应用访问地址 (VFS)" or "App VFS Path",
            json_esc(e.fs_path, 160),
            icon_for_kind(e.kind)),
        string.format('{"id":"info-size","title":"%s","subtitle":"%s · %s","icon":"file"}',
            zh and "文件大小与类型" or "Size & Type",
            json_esc(fmt_size(e.size)),
            json_esc(e.kind)),
    }

    if e.kind == "text" then
        local ok, raw = pcall(call, files, "ReadText",
            string.format('{"Path":"%s","MaxBytes":180}', json_esc(e.rel_path)))
        if ok then
            local data = (watch_json.decode(raw) or {}).data or {}
            local txt = data.text or ""
            if txt ~= "" then
                rows[#rows + 1] = string.format(
                    '{"id":"info-preview","title":"%s","subtitle":"%s","icon":"edit"}',
                    zh and "文本内容预览" or "Text Preview",
                    json_esc(txt, 96))
            end
        end
    end

    local btns = {}
    if e.name:lower():match("%.wav$") then
        btns[#btns + 1] = string.format('{"id":"play-wav","title":"%s","primary":true}',
            zh and "播放音频" or "Play WAV")
    end
    btns[#btns + 1] = string.format('{"id":"del-file","title":"%s"}',
        zh and "删除文件" or "Delete")

    call(ui, "ShowPage", string.format(
        '{"Page":{"template":"reader","title":"%s","can_back":true,"status":"%s","buttons":[%s],"rows":[%s]}}',
        json_esc(e.name, 160),
        json_esc(fmt_size(e.size)),
        table.concat(btns, ","),
        table.concat(rows, ",")
    ))
end

function brookesia_app.on_start()
    sys = assert(brookesia.start_service("WatchSystem"))
    local ctrl = call(sys, "GetControls")
    zh = ctrl:match('"language"%s*:%s*"zh%-CN"') ~= nil
    ui = assert(brookesia.start_service("WatchUI"))
    files = assert(brookesia.start_service("WatchFiles"))
    hw = assert(brookesia.start_service("WatchHardware"))
    assert(brookesia.subscribe_event(ui, "ActionReady"))
    show_dir("")
    local timer = assert(brookesia.start_service("SystemTimer"))
    call(timer, "StartPeriodic", '{"Name":"poll","IntervalMs":1500}')
    return true
end

function brookesia_app.on_event(service, event)
    if service ~= "WatchUI" or event ~= "ActionReady" then return end
    while true do
        local id = assert(call(ui, "TakeAction"):match('"data"%s*:%s*"([%w%$._%-]*)"'))
        if id == "" then return end

        if id == "$back" or id == "back-dir" then
            if view == "file" or view == "http" then
                show_dir(cur_path)
            elseif cur_path ~= "" then
                show_dir(parent_path)
            end
        elseif id == "open-http" then
            if not http_running then
                start_transfer()
            end
            show_http_page()
        elseif id == "toggle-http" then
            if wifi.pending() then
                wifi.cancel()
            elseif not http_running then
                start_transfer()
            elseif control_http("stop") then
                pcall(call, ui, "ShowToast", string.format('{"Text":"%s","Kind":"%s"}',
                    zh and "HTTP 传输已关闭" or "HTTP Stopped", "info"))
            end
            show_http_page()
        elseif id == "play-wav" and selected_entry then
            local ok, err = pcall(call, hw, "MusicControl", string.format(
                '{"Action":"play_file","Path":"%s"}', json_esc(selected_entry.fs_path)))
            local err_text = tostring(err or "")
            local busy = err_text:find("background", 1, true) ~= nil or err_text:find("owned by another", 1, true) ~= nil
            local msg = ok and (zh and "正在播放" or "Playing")
                or (busy and (zh and "请先结束当前后台任务" or "Stop background activity first")
                    or (zh and "无法播放此 WAV" or "Cannot play this WAV"))
            pcall(call, ui, "ShowToast", string.format('{"Text":"%s","Kind":"%s"}',
                json_esc(msg), ok and "success" or "error"))
        elseif id == "del-file" and selected_entry then
            local ok = pcall(call, files, "Delete", string.format(
                '{"Path":"%s"}', json_esc(selected_entry.rel_path)))
            pcall(call, ui, "ShowToast", string.format('{"Text":"%s","Kind":"%s"}',
                ok and (zh and "已删除" or "Deleted") or (zh and "删除失败" or "Delete failed"),
                ok and "info" or "error"))
            show_dir(cur_path)
        else
            local idx = tonumber(id:match("^item%-(%d+)$"))
            if idx and entries[idx] then
                local e = entries[idx]
                if e.type == "dir" then
                    show_dir(e.rel_path)
                else
                    show_file_detail(e)
                end
            end
        end
    end
end

function brookesia_app.on_timer(_, name)
    if wifi.on_timer(name) then return end
    if name == "poll" and http_running then
        local prev_cnt = http_uploaded
        pcall(function() parse_http(call(files, "HttpServerStatus")) end)
        if http_uploaded ~= prev_cnt then
            if view == "http" then
                show_http_page()
            elseif view == "dir" then
                show_dir(cur_path)
            end
        end
    end
end

local function stop()
    wifi.cancel()
    pcall(call, sys, "SetKeepAwake", '{"Enabled":false}')
    if http_running then control_http("stop") end
    return true
end

brookesia_app.on_pause = stop
brookesia_app.on_stop = stop

function brookesia_app.on_resume()
    if view == "http" then show_http_page() end
    return true
end
