brookesia_app = {}
local wifi = require("watch_wifi")
local auto_wifi_requested = false

local sys, ui, hw, storage
local has_native_ai = false
local zh = true
local page = "avatar"

-- Persistent state file in SystemCore AppData
local state_file  = '{"Kind":"AppData","RelativePath":"nomi_agent.txt"}'
local staged_file = '{"Kind":"AppData","RelativePath":"nomi_agent.tmp"}'

-- Persisted user preferences & companion stats
local persona_idx = 1       -- 1: ENFP, 2: INTJ, 3: ISFP, 4: DJ
local voice_idx = 1         -- 1: stella (女声), 2: tide (男声)
local auto_vad = true       -- true: auto silence endpoint, false: tap to finish
local total_turns = 0       -- total agent interactions (drives Affinity Level)

-- Runtime agent state machine: "idle" | "listening" | "thinking" | "speaking" | "locked"
local agent_phase = "idle"
local current_expr = "idle"
local target_reply_expr = "happy"
local phase_ticks = 0
local idle_ticks = 0
local dizzy_ticks = 0
local prev_expr_before_dizzy = nil
local pending_single_tap_ticks = 0

-- VAD & Acoustic feature tracking during "listening"
local vad_voice_detected = false
local vad_silence_ticks = 0
local vad_total_ticks = 0
local vad_speech_ticks = 0
local vad_bursts = 0
local vad_was_loud = false
local vad_peak_db = -64
local idle_voice_hits = 0
local barge_voice_hits = 0

-- IMU & audio tracking
local last_gx, last_gy = 0, 0
local last_ax, last_ay, last_az = nil, nil, nil
local tick_n = 0
local turn_cursor = 0

-- Agent memory (recent turn & history log)
local last_user_text = ""
local last_reply_text = ""
local last_tool_text = ""
local pending_intent = nil
local last_native_reply = 0
local speaking_native = false
local history_log = {} -- up to 5 recent turns: {u, r, mood}

local FACES = {
    {key = "idle",      zh = "待机呼吸",   en = "Idle"},
    {key = "listening", zh = "倾听唤醒",   en = "Listening"},
    {key = "thinking",  zh = "思考推理",   en = "Thinking"},
    {key = "speaking",  zh = "语音回复",   en = "Speaking"},
    {key = "happy",     zh = "开心大笑",   en = "Happy"},
    {key = "excited",   zh = "惊喜星星眼", en = "Excited"},
    {key = "shy",       zh = "害羞脸红",   en = "Shy"},
    {key = "wink",      zh = "俏皮眨眼",   en = "Wink"},
    {key = "sad",       zh = "委屈巴巴",   en = "Sad"},
    {key = "angry",     zh = "生气鼓嘴",   en = "Angry"},
    {key = "surprised", zh = "惊讶哇塞",   en = "Surprised"},
    {key = "confused",  zh = "疑惑歪头",   en = "Confused"},
    {key = "sleep",     zh = "休眠晚安",   en = "Sleep"},
    {key = "music",     zh = "音乐律动",   en = "Music"},
    {key = "love",      zh = "喜欢比心",   en = "Love"},
    {key = "dizzy",     zh = "摇晃晕眩",   en = "Dizzy"},
}

local VALID_MOODS = {}
for _, f in ipairs(FACES) do VALID_MOODS[f.key] = true end

-- 4 NOMI Persona Hats (智能帽子人格模式)
local PERSONAS = {
    {
        id = "enfp",
        zh = "ENFP · 活力伙伴",
        en = "ENFP · Energetic",
        desc_zh = "热情开朗 · 爱笑话与互动",
        desc_en = "Playful, warm & cheerful",
        idle_mood = "wink",
        greet_zh = "Hi，我是活力满满的 ET助手",
        greet_en = "Hi! Energetic ET Assistant here",
        replies = {
            {mood = "happy",   zh = "[mood:happy]收到啦，今天也要开开心心哦",           en = "[mood:happy]Got it! Keep smiling today"},
            {mood = "wink",    zh = "[mood:wink]手表为什么不怕冷？因为有表带呀",        en = "[mood:wink]Why are watches calm? Good timing"},
            {mood = "excited", zh = "[mood:excited]太棒啦，交给我来搞定吧",             en = "[mood:excited]Awesome, leave it to me"},
            {mood = "love",    zh = "[mood:love]最喜欢和你聊天啦，给你比心",            en = "[mood:love]Love chatting with you"},
        },
    },
    {
        id = "intj",
        zh = "INTJ · 极客助理",
        en = "INTJ · Tactical",
        desc_zh = "冷静高效 · 专注计时与状态",
        desc_en = "Concise, focused & tactical",
        idle_mood = "thinking",
        greet_zh = "ET助手极客模式就绪",
        greet_en = "ET Assistant tactical mode ready",
        replies = {
            {mood = "excited",   zh = "[mood:excited]系统运行稳定，随时准备执行指令",   en = "[mood:excited]Systems nominal, ready to act"},
            {mood = "thinking",  zh = "[mood:thinking]建议开启 5 分钟专注计时提升效率", en = "[mood:thinking]Try a 5m focus timer"},
            {mood = "surprised", zh = "[mood:surprised]传感器与双麦链路响应正常",       en = "[mood:surprised]Sensors and dual-mic OK"},
            {mood = "happy",     zh = "[mood:happy]指令已记录，算力状态良好",           en = "[mood:happy]Logged. Performance optimal"},
        },
    },
    {
        id = "isfp",
        zh = "ISFP · 治愈萌宠",
        en = "ISFP · Gentle Pet",
        desc_zh = "温柔害羞 · 关心休息与护眼",
        desc_en = "Gentle, shy & comforting",
        idle_mood = "shy",
        greet_zh = "我会一直安静陪着你哦",
        greet_en = "I'll stay right by your side",
        replies = {
            {mood = "shy",   zh = "[mood:shy]听你跟我说话，心里暖暖的",                 en = "[mood:shy]Your voice makes me happy"},
            {mood = "love",  zh = "[mood:love]给你一个温柔的抱抱，别太累啦",            en = "[mood:love]Sending you a warm hug"},
            {mood = "sad",   zh = "[mood:sad]工作太久的话，记得让我调暗屏幕休息哦",      en = "[mood:sad]Remember to rest your eyes"},
            {mood = "sleep", zh = "[mood:sleep]深呼吸放松一下，我陪你慢下来",           en = "[mood:sleep]Take a slow breath with me"},
        },
    },
    {
        id = "dj",
        zh = "DJ · 律动大师",
        en = "DJ · Groove Master",
        desc_zh = "车载蹦迪 · 随音乐节拍摇摆",
        desc_en = "Grooves to music & rhythm",
        idle_mood = "music",
        greet_zh = "ET助手 DJ 就位，随时开躁",
        greet_en = "ET Assistant is ready to DJ",
        replies = {
            {mood = "music",   zh = "[mood:music]检测到好节奏，快点开 DJ 技能一起摇",   en = "[mood:music]Great rhythm! Let's groove"},
            {mood = "excited", zh = "[mood:excited]舞台灯光就绪，今天你就是主场",       en = "[mood:excited]Stage lights on for you"},
            {mood = "wink",    zh = "[mood:wink]这段声波曲线太酷了，再来一段",          en = "[mood:wink]Cool sound wave, keep going"},
            {mood = "happy",   zh = "[mood:happy]节拍满分，随时为你播放合成律动",       en = "[mood:happy]Perfect beat! Ready to play"},
        },
    },
}

local VOICES = {
    {id = "stella", zh = "Stella · 海星女声", en = "Stella · Female"},
    {id = "tide",   zh = "Tide · 暗潮男声",   en = "Tide · Male"},
}

local function call(svc, fn, params)
    local reply = brookesia.call_function(svc, fn, params or "{}")
    assert(type(reply) == "string" and reply:match('"success"%s*:%s*true'), fn .. ": " .. tostring(reply))
    return reply
end

local function try_call(svc, fn, params)
    if not svc then return nil end
    local ok, reply = pcall(brookesia.call_function, svc, fn, params or "{}")
    if ok and type(reply) == "string" and reply:match('"success"%s*:%s*true') then
        return reply
    end
    return nil
end

local last_json, last_data
local function json_data(raw)
    if raw ~= last_json or last_data == nil then
        last_json = raw
        last_data = (watch_json.decode(raw) or {}).data or {}
    end
    return last_data
end

local function num(raw, key, default)
    return tonumber(json_data(raw)[key]) or default or 0
end

local function str(raw, key, default)
    local value = json_data(raw)[key]
    return type(value) == "string" and value or default or ""
end

local function face_name(key)
    for _, f in ipairs(FACES) do
        if f.key == key then
            return zh and f.zh or f.en
        end
    end
    return key
end

local function affinity_level()
    return math.min(99, 1 + math.floor(total_turns / 3))
end

local function push_history(u, r, mood)
    table.insert(history_log, 1, {u = u, r = r, mood = mood})
    while #history_log > 5 do
        table.remove(history_log)
    end
end

-- ============================================================================
-- Persistent Storage (SystemCore AppData)
-- ============================================================================
local function load_state()
    if not storage then return end
    local stat = try_call(storage, "StorageStat", '{"Location":' .. state_file .. '}')
    if not stat or not stat:match('"exists"%s*:%s*true') then return end
    local raw = try_call(storage, "StorageRead", '{"Location":' .. state_file .. '}')
    if not raw then return end
    local p, v, vad, t, m = raw:match('"data"%s*:%s*"(%d+),(%d+),(%d+),(%d+),([%w_]+)"')
    if p then
        persona_idx = math.max(1, math.min(#PERSONAS, tonumber(p) or 1))
        voice_idx = math.max(1, math.min(#VOICES, tonumber(v) or 1))
        auto_vad = (tonumber(vad) or 1) == 1
        total_turns = math.max(0, tonumber(t) or 0)
        if m and VALID_MOODS[m] then
            current_expr = m
        end
    end
end

local function save_state()
    if not storage then return end
    local payload = string.format("%d,%d,%d,%d,%s",
        persona_idx, voice_idx, auto_vad and 1 or 0, total_turns, current_expr)
    local ok = try_call(storage, "StorageWrite",
        string.format('{"Location":%s,"Data":"%s"}', staged_file, payload))
    if ok then
        try_call(storage, "StorageRename", '{"From":' .. staged_file .. ',"To":' .. state_file .. '}')
    end
end

local function sync_ai_config()
    if has_native_ai then
        try_call(hw, "AiSetConfig", string.format(
            '{"Voice":"%s","Persona":"%s"}',
            VOICES[voice_idx].id, PERSONAS[persona_idx].id))
    end
end

-- ============================================================================
-- Display Helpers
-- ============================================================================
local function default_top_text()
    if last_reply_text ~= "" then
        return last_reply_text
    end
    local p = PERSONAS[persona_idx]
    return zh and p.greet_zh or p.greet_en
end

local function default_bottom_text()
    if agent_phase == "locked" then
        return zh and ("已锁定: " .. face_name(current_expr) .. " · 轻触对话")
                   or ("Locked: " .. face_name(current_expr))
    end
    local p = PERSONAS[persona_idx]
    local p_short = p.id:upper()
    return zh and string.format("%s Lv.%d · 轻触说话 · 双击菜单", p_short, affinity_level())
               or string.format("%s Lv.%d · Tap talk · 2x menu", p_short, affinity_level())
end

local function show_avatar_page(expr_key)
    page = "avatar"
    current_expr = expr_key or current_expr
    call(ui, "ShowPage", string.format(
        '{"Page":{"template":"avatar","expression":"%s","auto_blink":true}}',
        current_expr))
end

local function update_avatar(expr_key, _top_txt, _bot_txt, extra_patch)
    if page ~= "avatar" then return end
    current_expr = expr_key or current_expr
    local extra = extra_patch and ("," .. extra_patch) or ""
    call(ui, "Update", string.format(
        '{"Patch":{"expression":"%s"%s}}',
        current_expr, extra))
end

-- ============================================================================
-- Local Device Skills (Tool Execution Engine)
-- ============================================================================
local function run_device_tool(tool_spec)
    if not tool_spec or tool_spec == "" then return nil, nil end

    -- Support both shorthand IDs ("music_play") and LLM parameterized tags ("brightness=80")
    local key, val = tool_spec:match("^([%w_]+)=([%w_]+)$")
    if key == "brightness" then
        local pct = math.max(5, math.min(100, tonumber(val) or 70))
        try_call(sys, "SetBrightness", string.format('{"Percent":%d}', pct))
        last_tool_text = string.format(zh and "亮度已调至 %d%%" or "Brightness %d%%", pct)
        try_call(ui, "ShowToast", string.format('{"Text":"%s","Kind":"info"}', last_tool_text))
        return (pct <= 35 and "sleep" or "happy"),
               string.format(zh and "已帮你把屏幕亮度调到 %d%% 啦" or "Brightness set to %d%%.", pct)
    elseif key == "volume" then
        local pct = math.max(0, math.min(100, tonumber(val) or 50))
        try_call(sys, "SetVolume", string.format('{"Percent":%d}', pct))
        last_tool_text = string.format(zh and "音量已调至 %d%%" or "Volume %d%%", pct)
        try_call(ui, "ShowToast", string.format('{"Text":"%s","Kind":"info"}', last_tool_text))
        return "wink", string.format(zh and "扬声器音量已设为 %d%%" or "Speaker volume set to %d%%.", pct)
    elseif key == "music" then
        tool_spec = (val == "stop" or val == "pause") and "music_stop" or "music_play"
    elseif key == "timer" then
        if val == "stop" or val == "clear" then
            tool_spec = "timer_clear"
        else
            local sec = math.max(10, tonumber(val) or 300)
            local ms = sec * 1000
            local mins = math.max(1, math.floor(sec / 60 + 0.5))
            local started = try_call(sys, "SetBackgroundTask", string.format(
                '{"Kind":"timer","Label":"%s","RemainingMs":%d,"DurationMs":%d,"DoneText":"%s","Color":"accent"}',
                zh and "ET助手计时" or "ET Timer", ms, ms, zh and "计时到啦" or "Timer Done"))
            if not started then return "sad", zh and "后台正忙，计时没有启动" or "Background is busy. The timer did not start." end
            last_tool_text = string.format(zh and "已挂起 %d 分钟计时" or "%dm timer started", mins)
            try_call(ui, "ShowToast", string.format('{"Text":"%s","Kind":"success"}', last_tool_text))
            return "excited", string.format(zh and "%d 分钟倒计时已挂到表盘啦" or "%d-min timer pinned!", mins)
        end
    elseif key == "sensor" then
        tool_spec = "sensor_check"
    end

    if tool_spec == "music_play" then
        if not try_call(hw, "MusicControl", '{"Action":"play"}') or
                not try_call(sys, "SetBackgroundTask", '{"Kind":"audio","Label":"ET DJ","Color":"purple"}') then
            return "sad", zh and "后台正忙，音乐没有启动" or "Background is busy. Music did not start."
        end
        last_tool_text = zh and "已开启音乐律动" or "Music started"
        try_call(ui, "ShowToast", string.format('{"Text":"%s","Kind":"success"}', last_tool_text))
        return "music", zh and "来啦，一起随音乐摇摆吧" or "Let's groove to the music!"

    elseif tool_spec == "music_stop" then
        if not try_call(hw, "MusicControl", '{"Action":"stop"}') then
            return "sad", zh and "音乐由其他应用播放" or "Another app is playing music."
        end
        try_call(sys, "ClearBackgroundTask", '{"Kind":"audio"}')
        last_tool_text = zh and "已停止音乐" or "Music stopped"
        try_call(ui, "ShowToast", string.format('{"Text":"%s","Kind":"info"}', last_tool_text))
        return "wink", zh and "好的，音乐已安静收起" or "Music paused for you."

    elseif tool_spec == "timer_5m" then
        return run_device_tool("timer=300")

    elseif tool_spec == "timer_clear" then
        try_call(sys, "ClearBackgroundTask", '{"Kind":"timer"}')
        last_tool_text = zh and "已取消后台计时" or "Timer cleared"
        try_call(ui, "ShowToast", string.format('{"Text":"%s","Kind":"info"}', last_tool_text))
        return "happy", zh and "好的，倒计时已经取消" or "Timer cleared!"

    elseif tool_spec == "dim_screen" then
        return run_device_tool("brightness=25")

    elseif tool_spec == "bright_screen" then
        return run_device_tool("brightness=80")

    elseif tool_spec == "vol_mute" then
        return run_device_tool("volume=0")

    elseif tool_spec == "vol_normal" then
        return run_device_tool("volume=60")

    elseif tool_spec == "sensor_check" then
        local imu = call(hw, "ReadImu")
        local tilt = num(imu, "tilt", 0)
        local mic = call(hw, "ReadMicSpectrum")
        local db = num(mic, "mic1_db", -60)
        last_tool_text = string.format("倾角 %.1f° · %d dBFS", tilt, db)
        return "surprised", string.format(zh and "当前倾角 %.1f°，音量 %d dBFS" or "Tilt %.1f°, Mic %d dBFS", tilt, db)
    end
    return nil, nil
end

-- ============================================================================
-- Structured Tag Parser: [mood:xxx] and [tool:xxx=yyy]
-- ============================================================================
local function parse_agent_output(raw_text, default_mood)
    local text = raw_text or ""
    local mood = default_mood or "happy"
    local tool = nil

    local tag_mood = text:match("%[mood:([%w_]+)%]")
    if tag_mood and VALID_MOODS[tag_mood] then
        mood = tag_mood
    end
    local tag_tool = text:match("%[tool:([%w_=%-]+)%]")
    if tag_tool then
        tool = tag_tool
    end

    local clean = text:gsub("%[mood:[%w_]+%]", ""):gsub("%[tool:[%w_=%-]+%]", "")
    clean = clean:match("^%s*(.-)%s*$") or ""
    return mood, tool, clean
end

-- ============================================================================
-- Agent State Transitions (Listening -> Thinking -> Speaking -> Idle)
-- ============================================================================
local function cloud_ready()
    if not has_native_ai then return true end
    local state = try_call(hw, "AiGetState", "{}") or ""
    if state:match('"has_key"%s*:%s*true') then return true end
    try_call(ui, "ShowToast", zh and '{"Text":"请在应用管理中填写 DeepSeek Token","Kind":"error"}'
        or '{"Text":"Set DeepSeek Token in App Management","Kind":"error"}')
    return false
end

local function cloud_wifi(ready)
    wifi.request(sys, ready, function(reason)
        try_call(ui, "ShowToast", '{"Kind":"error","Text":' .. watch_json.quote(wifi.message(reason, zh)) .. '}')
    end)
    if wifi.pending() then
        try_call(ui, "ShowToast", '{"Kind":"info","Text":' .. watch_json.quote(wifi.message("connecting", zh)) .. '}')
    end
end

local function begin_listening()
    if has_native_ai and not try_call(hw, "AiStartListening", '{"MaxSeconds":10}') then return end

    pending_intent = nil
    dizzy_ticks = 0
    prev_expr_before_dizzy = nil
    agent_phase = "listening"
    phase_ticks = 0
    idle_ticks = 0
    vad_voice_detected = false
    vad_silence_ticks = 0
    vad_total_ticks = 0
    vad_speech_ticks = 0
    vad_bursts = 0
    vad_was_loud = false
    vad_peak_db = -64

    local top = zh and "正在倾听，请说话..." or "Listening, speak now..."
    local bot = auto_vad and (zh and "说完自动识别 · 轻触立即发送" or "Auto VAD · Tap to send")
                          or (zh and "手动模式 · 说完请轻触屏幕" or "Manual · Tap when done")
    if page ~= "avatar" then
        show_avatar_page("listening", top, bot)
    else
        update_avatar("listening", top, bot)
    end
end

local function start_listening()
    if not cloud_ready() then return end
    if has_native_ai then cloud_wifi(begin_listening) else begin_listening() end
end

local function begin_thinking(intent)
    if has_native_ai then
        if intent and intent.prompt then
            if not try_call(hw, "AiSendPrompt", string.format(
                '{"Text":%s,"Persona":"%s"}', watch_json.quote(intent.prompt, 192), PERSONAS[persona_idx].id)) then
                return
            end
        else
            try_call(hw, "AiStopListening", "{}")
        end
    end
    agent_phase = "thinking"
    phase_ticks = 0
    idle_ticks = 0
    pending_intent = intent

    local top = zh and "正在思考推理..." or "Thinking..."
    local bot = intent and intent.label or (zh and "ET助手分析中" or "Agent reasoning...")
    if page ~= "avatar" then
        show_avatar_page("thinking", top, bot)
    else
    if page == "avatar" then update_avatar("thinking", top, bot) else show_avatar_page("thinking") end
    end
end

local function enter_thinking(intent)
    if intent and has_native_ai then
        if cloud_ready() then cloud_wifi(function() begin_thinking(intent) end) end
    else
        begin_thinking(intent)
    end
end

local function deliver_reply(user_label, raw_reply, fallback_mood, explicit_tool, native)
    pending_intent = nil

    speaking_native = native == true
    local mood, parsed_tool, clean_text = parse_agent_output(raw_reply, fallback_mood)
    local tool_to_run = explicit_tool or parsed_tool

    if tool_to_run then
        local tmood, treply = run_device_tool(tool_to_run)
        if tmood then mood = tmood end
        if clean_text == "" and treply then clean_text = treply end
    end
    if clean_text == "" then
        clean_text = zh and "好的，已经为你处理好啦" or "Done!"
    end

    total_turns = total_turns + 1
    last_user_text = user_label or (zh and "语音指令" or "Voice Turn")
    last_reply_text = clean_text
    target_reply_expr = mood
    push_history(last_user_text, last_reply_text, mood)
    save_state()

    agent_phase = "speaking"
    phase_ticks = 0
    idle_ticks = 0

    local bot = zh and string.format("情绪: %s · 亲密度 Lv.%d", face_name(mood), affinity_level())
                    or string.format("Mood: %s · Lv.%d", face_name(mood), affinity_level())
    local speak_face = (mood == "music" or mood == "love" or mood == "excited" or mood == "shy") and mood or "speaking"
    update_avatar(speak_face, clean_text, bot, '"audio_level":68')
end

local function deliver_native_reply(raw)
    local sequence = num(raw, "reply_sequence", 0)
    if sequence == 0 or sequence == last_native_reply then return false end
    local reply = str(raw, "raw_reply", "")
    if reply == "" then reply = str(raw, "reply_text", "") end
    if reply == "" then return false end
    last_native_reply = sequence
    local user = str(raw, "user_text", "")
    local mood = str(raw, "mood", "happy")
    local tool = str(raw, "tool", "")
    deliver_reply(user ~= "" and user or nil, reply, mood, tool ~= "" and tool or nil, true)
    return true
end

local function finish_local_thinking()
    local intent = pending_intent
    pending_intent = nil


    if intent and intent.tool then
        deliver_reply(intent.label, intent.reply or "", "happy", intent.tool)
        return
    end
    if intent and intent.reply then
        deliver_reply(intent.label, intent.reply, intent.mood or "happy", nil)
        return
    end

    -- Acoustic analysis of recorded voice turn
    if not vad_voice_detected and vad_peak_db < -43 then
        last_user_text = zh and "(未检测到清晰人声)" or "(No speech detected)"
        last_reply_text = zh and "好像没听清，轻触屏幕再说一次吧" or "Didn't catch that, tap to try again."
        target_reply_expr = "confused"
        agent_phase = "speaking"
        phase_ticks = 0
        update_avatar("confused", last_reply_text, default_bottom_text(), '"audio_level":0')
        return
    end

    -- Choose response from active Persona Hat based on speech cadence & energy
    local p = PERSONAS[persona_idx]
    turn_cursor = (turn_cursor % #p.replies) + 1
    local item = p.replies[turn_cursor]
    local dur_s = string.format("%.1fs", vad_speech_ticks * 0.065)
    local u_label = string.format(zh and "语音 %s (%d dBFS)" or "Voice %s (%d dBFS)", dur_s, vad_peak_db)

    -- High-energy enthusiastic speech automatically triggers excited/music if in DJ/ENFP mode
    if vad_peak_db > -20 and vad_bursts >= 3 and (p.id == "dj" or p.id == "enfp") then
        deliver_reply(u_label,
            zh and "[mood:excited]感受到你的满满热情啦，太有活力了" or "[mood:excited]Love your high energy!",
            "excited", nil)
        return
    end

    deliver_reply(u_label, zh and item.zh or item.en, item.mood, nil)
end

-- ============================================================================
-- Multi-Page Secondary Menus (can_back: true, Dual-Track Navigation)
-- ============================================================================
local function show_menu_page()
    page = "menu"
    agent_phase = "idle"
    local p = PERSONAS[persona_idx]
    local rows = {
        string.format('{"id":"m_talk","title":"%s","subtitle":"%s","action":true}',
            zh and "立即语音对话" or "Start Voice Chat",
            auto_vad and (zh and "停顿后自动发送" or "Auto-send after a pause")
                     or (zh and "轻触确认发送" or "Tap to send")),
        string.format('{"id":"m_prompts","title":"%s","subtitle":"%s","action":true}',
            zh and "快捷对话指令" or "Quick Prompts",
            zh and "笑话 · 夸奖 · 比心 · 安慰 · 晚安" or "Jokes, praise, love & comfort"),
        string.format('{"id":"m_skills","title":"%s","subtitle":"%s","action":true}',
            zh and "设备控制技能" or "Device Skills",
            zh and "车载 DJ · 专注计时 · 亮度 · 音量" or "DJ music, timer, brightness"),
        string.format('{"id":"m_persona","title":"%s","subtitle":"%s","action":true}',
            zh and "ET助手人格" or "Persona Hats",
            zh and p.zh or p.en),
        string.format('{"id":"m_gallery","title":"%s","subtitle":"%s","action":true}',
            zh and "表情图鉴" or "Expressions",
            zh and ("当前: " .. face_name(current_expr)) or ("Current: " .. face_name(current_expr))),
        string.format('{"id":"m_settings","title":"%s","subtitle":"%s","action":true}',
            zh and "语音与断句设置" or "Voice & VAD Settings",
            string.format("%s · VAD %s", zh and VOICES[voice_idx].zh or VOICES[voice_idx].en,
                          auto_vad and (zh and "开启" or "ON") or (zh and "手动" or "OFF"))),
        string.format('{"id":"m_status","title":"%s","subtitle":"%s","action":true}',
            zh and "智能体记忆与状态" or "Memory & Status",
            string.format(zh and "亲密度 Lv.%d · 累计 %d 轮对话" or "Affinity Lv.%d · %d turns",
                          affinity_level(), total_turns)),
    }
    call(ui, "ShowPage", string.format(
        '{"Page":{"template":"reader","title":"%s","can_back":true,"rows":[%s]}}',
        zh and "ET助手" or "ET Assistant", table.concat(rows, ",")))
end

local function show_prompts_page()
    page = "prompts"
    local rows = {
        string.format('{"id":"p_joke","title":"%s","subtitle":"%s","action":true}',
            zh and "讲个冷笑话" or "Tell a Joke", zh and "俏皮眨眼" or "Wink"),
        string.format('{"id":"p_praise","title":"%s","subtitle":"%s","action":true}',
            zh and "夸夸你好可爱" or "You're So Cute", zh and "害羞脸红" or "Blush"),
        string.format('{"id":"p_love","title":"%s","subtitle":"%s","action":true}',
            zh and "给你比个心" or "Send a Heart", zh and "喜欢比心" or "Heart eyes"),
        string.format('{"id":"p_happy","title":"%s","subtitle":"%s","action":true}',
            zh and "今天超开心" or "Great Day Today", zh and "开心大笑" or "Laugh"),
        string.format('{"id":"p_excited","title":"%s","subtitle":"%s","action":true}',
            zh and "分享一个好消息" or "Big Good News", zh and "惊喜星星眼" or "Star eyes"),
        string.format('{"id":"p_tired","title":"%s","subtitle":"%s","action":true}',
            zh and "今天工作好累" or "Feeling Tired", zh and "委屈安慰" or "Comfort"),
        string.format('{"id":"p_angry","title":"%s","subtitle":"%s","action":true}',
            zh and "假装生气鼓嘴" or "Act Angry", zh and "气鼓鼓" or "Pout"),
        string.format('{"id":"p_night","title":"%s","subtitle":"%s","action":true}',
            zh and "准备睡觉晚安" or "Goodnight Sleep", zh and "困倦" or "Sleepy"),
    }
    call(ui, "ShowPage", string.format(
        '{"Page":{"title":"%s","can_back":true,"rows":[%s]}}',
        zh and "快捷对话指令" or "Quick Prompts", table.concat(rows, ",")))
end

local function show_skills_page()
    page = "skills"
    local rows = {
        string.format('{"id":"s_music_play","title":"%s","subtitle":"%s","action":true}',
            zh and "开启车载 DJ 蹦迪" or "Start DJ Music Mode",
            zh and "后台播放音乐" or "Play music in background"),
        string.format('{"id":"s_music_stop","title":"%s","subtitle":"%s","action":true}',
            zh and "停止音乐播放" or "Stop Music",
            zh and "结束后台音乐" or "End background playback"),
        string.format('{"id":"s_timer_5m","title":"%s","subtitle":"%s","action":true}',
            zh and "定 5 分钟专注计时" or "Start 5-Min Timer",
            zh and "在表盘显示倒计时" or "Show timer on watch face"),
        string.format('{"id":"s_timer_clear","title":"%s","subtitle":"%s","action":true}',
            zh and "取消后台倒计时" or "Clear Timer",
            zh and "结束后台计时" or "Cancel active timer"),
        string.format('{"id":"s_sensor","title":"%s","subtitle":"%s","action":true}',
            zh and "自检姿态与环境分贝" or "Check IMU & Mic",
            zh and "读取倾角与麦克风音量" or "Read tilt angle and mic level"),
        string.format('{"id":"s_dim","title":"%s","subtitle":"%s","action":true}',
            zh and "夜间亮度" or "Night brightness", "25%"),
        string.format('{"id":"s_bright","title":"%s","subtitle":"%s","action":true}',
            zh and "日间亮度" or "Day brightness", "80%"),
        string.format('{"id":"s_mute","title":"%s","subtitle":"%s","action":true}',
            zh and "扬声器静音" or "Mute speaker", "0%"),
        string.format('{"id":"s_unmute","title":"%s","subtitle":"%s","action":true}',
            zh and "恢复外放音量" or "Restore volume", "60%"),
    }
    call(ui, "ShowPage", string.format(
        '{"Page":{"template":"reader","title":"%s","can_back":true,"rows":[%s]}}',
        zh and "设备控制技能" or "Device Skills", table.concat(rows, ",")))
end

local function show_persona_page()
    page = "persona"
    local rows = {}
    for i, p in ipairs(PERSONAS) do
        rows[i] = string.format(
            '{"id":"per_%d","title":"%s","subtitle":"%s","selected":%s,"action":true}',
            i, zh and p.zh or p.en, zh and p.desc_zh or p.desc_en,
            (i == persona_idx) and "true" or "false")
    end
    call(ui, "ShowPage", string.format(
        '{"Page":{"template":"reader","title":"%s","can_back":true,"rows":[%s]}}',
        zh and "智能帽子人格" or "Persona Hats", table.concat(rows, ",")))
end

local function show_gallery_page()
    page = "gallery"
    local rows = {}
    for i, f in ipairs(FACES) do
        rows[i] = string.format('{"id":"face_%s","title":"%02d · %s","selected":%s,"action":true}',
            f.key, i, zh and f.zh or f.en, (f.key == current_expr) and "true" or "false")
    end
    call(ui, "ShowPage", string.format(
        '{"Page":{"title":"%s","can_back":true,"rows":[%s]}}',
        zh and "表情图鉴" or "Expressions", table.concat(rows, ",")))
end

local function show_settings_page()
    page = "settings"
    local rows = {
        string.format('{"id":"cfg_vad","title":"%s","subtitle":"%s","selected":%s,"action":true}',
            zh and "自动断句" or "Auto-send",
            auto_vad and (zh and "已开启：说完停顿 0.9s 自动发送" or "ON: 0.9s pause auto-sends")
                     or (zh and "已关闭：说完需轻触屏幕发送" or "OFF: Tap screen when done"),
            auto_vad and "true" or "false"),
        string.format('{"id":"cfg_v1","title":"%s","subtitle":"%s","selected":%s,"action":true}',
            zh and VOICES[1].zh or VOICES[1].en,
            zh and "DeepSeek TTS 默认灵动女声" or "DeepSeek TTS default female",
            (voice_idx == 1) and "true" or "false"),
        string.format('{"id":"cfg_v2","title":"%s","subtitle":"%s","selected":%s,"action":true}',
            zh and VOICES[2].zh or VOICES[2].en,
            zh and "DeepSeek TTS 沉稳磁性男声" or "DeepSeek TTS calm male",
            (voice_idx == 2) and "true" or "false"),
    }
    call(ui, "ShowPage", string.format(
        '{"Page":{"template":"reader","title":"%s","can_back":true,"rows":[%s]}}',
        zh and "语音与断句设置" or "Voice & VAD", table.concat(rows, ",")))
end

local function show_status_page()
    page = "status"
    local state = try_call(hw, "AiGetState", "{}") or ""
    local has_key = state:match('"has_key"%s*:%s*true')
    local mode_val = has_native_ai and (zh and "DeepSeek 云端直连" or "DeepSeek Cloud")
                                   or (zh and "本地表情与设备控制" or "Local expressions & device controls")
    local rows = {
        string.format('{"id":"st_mode","title":"%s","subtitle":"%s"}',
            zh and "运行引擎" or "Engine Mode", mode_val),
        string.format('{"id":"st_key","title":"%s","subtitle":"%s"}',
            "DeepSeek Token", has_key and (zh and "已配置" or "Configured") or (zh and "请打开应用管理" or "Open App Management")),
        string.format('{"id":"st_lv","title":"%s","value":"Lv.%d (%d)"}',
            zh and "亲密度等级" or "Affinity Level", affinity_level(), total_turns),
        string.format('{"id":"st_per","title":"%s","value":"%s"}',
            zh and "当前帽子" or "Active Hat", PERSONAS[persona_idx].id:upper()),
        string.format('{"id":"st_tool","title":"%s","subtitle":"%s"}',
            zh and "最近技能调用" or "Last Skill",
            last_tool_text ~= "" and last_tool_text or (zh and "暂无技能调用" or "None")),
    }
    for i, h in ipairs(history_log) do
        local title = "[" .. face_name(h.mood) .. "] " .. h.u
        rows[#rows + 1] = string.format('{"id":"h_%d","title":%s,"subtitle":%s}',
            i, watch_json.quote(title, 160), watch_json.quote(h.r, 160))
    end
    call(ui, "ShowPage", string.format(
        '{"Page":{"template":"reader","title":"%s","can_back":true,"rows":[%s]}}',
        zh and "记忆与状态" or "Memory", table.concat(rows, ",")))
end

-- ============================================================================
-- Touch & Action Dispatcher
-- ============================================================================
local PROMPT_MAP = {
    p_joke    = {id = "joke",    label = "讲个冷笑话",     mood = "wink",    zh = "[mood:wink]手表为什么不怕冷？因为有表带呀",     en = "[mood:wink]Why are watches calm? Good timing"},
    p_praise  = {id = "praise",  label = "夸夸你好可爱",   mood = "shy",     zh = "[mood:shy]被你夸得我脸都红啦",                 en = "[mood:shy]Aww, you're making me blush"},
    p_love    = {id = "love",    label = "给你比个心",     mood = "love",    zh = "[mood:love]给你发射满屏的小心心",               en = "[mood:love]Sending you lots of love"},
    p_happy   = {id = "happy",   label = "今天超开心",     mood = "happy",   zh = "[mood:happy]太棒啦，我也要跟着你一起笑",         en = "[mood:happy]Yay, sharing your happiness"},
    p_excited = {id = "excited", label = "分享一个好消息", mood = "excited", zh = "[mood:excited]哇塞，眼睛都亮起小星星啦",         en = "[mood:excited]Whoa, stars in my eyes"},
    p_tired   = {id = "tired",   label = "今天工作好累",   mood = "sad",     zh = "[mood:sad]辛苦啦，摸摸头，好好休息一下吧",       en = "[mood:sad]You worked hard, take a rest"},
    p_angry   = {id = "angry",   label = "假装生气鼓嘴",   mood = "angry",   zh = "[mood:angry]哼，再逗我就要鼓起脸颊了",           en = "[mood:angry]Hmph, don't tease me"},
    p_night   = {id = "night",   label = "准备睡觉晚安",   mood = "sleep",   zh = "[mood:sleep]晚安好梦，我也调成低功耗休息啦",     en = "[mood:sleep]Goodnight, sweet dreams"},
}

local SKILL_MAP = {
    s_music_play  = {id = "music_play",  label = "开启车载 DJ 蹦迪", tool = "music_play"},
    s_music_stop  = {id = "music_stop",  label = "停止音乐播放",     tool = "music_stop"},
    s_timer_5m    = {id = "timer_5m",    label = "定 5 分钟专注计时", tool = "timer_5m"},
    s_timer_clear = {id = "timer_clear", label = "取消后台倒计时",   tool = "timer_clear"},
    s_sensor      = {id = "sensor",      label = "自检姿态与分贝",   tool = "sensor_check"},
    s_dim         = {id = "dim",         label = "夜间护眼亮度",     tool = "dim_screen"},
    s_bright      = {id = "bright",      label = "日间明亮模式",     tool = "bright_screen"},
    s_mute        = {id = "mute",        label = "扬声器静音",       tool = "vol_mute"},
    s_unmute      = {id = "unmute",      label = "恢复标准音量",     tool = "vol_normal"},
}

local function on_avatar_single_tap()
    if agent_phase == "listening" then
        enter_thinking(nil)
    elseif agent_phase == "speaking" then
        agent_phase = "idle"
        if has_native_ai then try_call(hw, "AiCancel", "{}") end
        update_avatar(target_reply_expr, last_reply_text, default_bottom_text(), '"audio_level":0')
    else
        start_listening()
    end
end

local function handle_action(act)
    if page == "avatar" then
        if act == "tap" then
            if pending_single_tap_ticks > 0 then
                pending_single_tap_ticks = 0
                wifi.cancel()
                if has_native_ai then try_call(hw, "AiCancel", "{}") end
                if agent_phase ~= "locked" then agent_phase = "idle" end
                pending_intent = nil

                show_menu_page()
            else
                pending_single_tap_ticks = 6
            end
        end
        return
    end

    if page == "menu" then
        if act == "$back" then
            show_avatar_page(current_expr, default_top_text(), default_bottom_text())
        elseif act == "m_talk" then
            start_listening()
        elseif act == "m_prompts" then
            show_prompts_page()
        elseif act == "m_skills" then
            show_skills_page()
        elseif act == "m_persona" then
            show_persona_page()
        elseif act == "m_gallery" then
            show_gallery_page()
        elseif act == "m_settings" then
            show_settings_page()
        elseif act == "m_status" then
            show_status_page()
        end
        return
    end

    if page == "prompts" then
        if act == "$back" then
            wifi.cancel()
            show_menu_page()
            return
        end
        local p = PROMPT_MAP[act]
        if p then
            enter_thinking({
                id = p.id,
                label = p.label,
                prompt = p.label,
                mood = p.mood,
                reply = zh and p.zh or p.en,
            })
        end
        return
    end

    if page == "skills" then
        if act == "$back" then
            show_menu_page()
            return
        end
        local s = SKILL_MAP[act]
        if s then
            show_avatar_page(current_expr)
            deliver_reply(s.label, "", "happy", s.tool)
        end
        return
    end

    if page == "persona" then
        if act == "$back" then
            show_menu_page()
            return
        end
        local pidx = tonumber(act:match("^per_(%d+)$"))
        if pidx and PERSONAS[pidx] then
            persona_idx = pidx
            local p = PERSONAS[pidx]
            current_expr = p.idle_mood
            last_reply_text = zh and p.greet_zh or p.greet_en
            save_state()
            sync_ai_config()
            try_call(ui, "ShowToast", string.format(
                '{"Text":"%s","Kind":"success"}', zh and ("已戴上: " .. p.zh) or ("Hat: " .. p.en)))
            show_avatar_page(current_expr, last_reply_text, default_bottom_text())
        end
        return
    end

    if page == "gallery" then
        if act == "$back" then
            show_menu_page()
            return
        end
        local fkey = act:match("^face_(.+)$")
        if fkey and VALID_MOODS[fkey] then
            agent_phase = "locked"
            current_expr = fkey
            last_reply_text = zh and ("展示表情: " .. face_name(fkey)) or ("Showing: " .. face_name(fkey))
            save_state()
            show_avatar_page(fkey, last_reply_text, default_bottom_text())
        end
        return
    end

    if page == "settings" then
        if act == "$back" then
            show_menu_page()
            return
        end
        if act == "cfg_vad" then
            auto_vad = not auto_vad
            save_state()
            show_settings_page()
        elseif act == "cfg_v1" or act == "cfg_v2" then
            voice_idx = (act == "cfg_v1") and 1 or 2
            save_state()
            sync_ai_config()
            show_settings_page()
        end
        return
    end

    if page == "status" then
        if act == "$back" then
            show_menu_page()
        end
        return
    end
end

local function drain_actions()
    while true do
        local raw = call(ui, "TakeAction")
        local act = raw:match('"data"%s*:%s*"([^"]*)"')
        if not act or act == "" then break end
        handle_action(act)
    end
end

-- ============================================================================
-- App Lifecycle & 65ms Real-Time Agent Loop
-- ============================================================================
function brookesia_app.on_start()
    auto_wifi_requested = false
    sys = assert(brookesia.start_service("WatchSystem"))
    local ctrl = call(sys, "GetControls")
    zh = ctrl:match('"language"%s*:%s*"zh%-CN"') ~= nil
    try_call(sys, "SetKeepAwake", '{"Enabled":true}')
    try_call(sys, "SetBottomMode", '{"Mode":"hidden"}')

    ui = assert(brookesia.start_service("WatchUI"))
    hw = assert(brookesia.start_service("WatchHardware"))

    local ok_s, s_svc = pcall(brookesia.start_service, "SystemCore")
    if ok_s then storage = s_svc end

    load_state()

    -- Probe if firmware has WatchHardware 1.0.1 native DeepSeek AI methods
    local ai_probe = try_call(hw, "AiGetState", "{}")
    has_native_ai = ai_probe ~= nil and ai_probe:match('"ready"%s*:%s*true') ~= nil
        and ai_probe:match('"has_key"%s*:%s*true') ~= nil
    if has_native_ai then
        last_native_reply = num(ai_probe, "reply_sequence", 0)
        sync_ai_config()
    end

    assert(brookesia.subscribe_event(ui, "ActionReady"))
    pcall(brookesia.subscribe_event, sys, "Button")

    show_avatar_page(current_expr, default_top_text(), default_bottom_text())

    local timer = assert(brookesia.start_service("SystemTimer"))
    call(timer, "StartPeriodic", '{"Name":"agent_tick","IntervalMs":65}')
    return true
end

function brookesia_app.on_stop()
    wifi.cancel()
    if has_native_ai then
        try_call(hw, "AiCancel", "{}")
    end
    try_call(sys, "SetKeepAwake", '{"Enabled":false}')
    save_state()
    return true
end

function brookesia_app.on_event(service, event, items_json)
    if service == "WatchUI" and event == "ActionReady" then
        drain_actions()
    elseif service == "WatchSystem" and event == "Button" then
        if type(items_json) == "string" and items_json:match('"gesture"%s*:%s*"single"') then
            if page == "avatar" then
                show_menu_page()
            else
                show_avatar_page(current_expr, default_top_text(), default_bottom_text())
            end
        end
    end
end

function brookesia_app.on_timer(_, name)
    if wifi.on_timer(name) then return end
    if name ~= "agent_tick" then return end
    tick_n = tick_n + 1

    if pending_single_tap_ticks > 0 then
        pending_single_tap_ticks = pending_single_tap_ticks - 1
        if pending_single_tap_ticks == 0 and page == "avatar" then
            on_avatar_single_tap()
        end
    end

    if page ~= "avatar" then return end


    -- 1. IMU 2.5D Gaze + Shake-to-Dizzy
    local imu = call(hw, "ReadImu")
    local gx, gy = last_gx, last_gy
    if imu:match('"ok"%s*:%s*true') then
        local roll = num(imu, "roll")
        local pitch = num(imu, "pitch")
        local ax = num(imu, "ax")
        local ay = num(imu, "ay")
        local az = num(imu, "az")

        gx = math.max(-100, math.min(100, math.floor(roll * 100 / 38 + 0.5)))
        gy = math.max(-100, math.min(100, math.floor(pitch * 100 / 38 + 0.5)))
        if math.abs(gx) < 12 then gx = 0 end
        if math.abs(gy) < 12 then gy = 0 end

        if last_ax ~= nil and agent_phase ~= "listening" and agent_phase ~= "thinking" then
            local jerk = math.abs(ax - last_ax) + math.abs(ay - last_ay) + math.abs(az - last_az)
            if jerk > 1.75 then
                if dizzy_ticks <= 0 and current_expr ~= "dizzy" then
                    prev_expr_before_dizzy = current_expr
                    update_avatar("dizzy",
                        zh and "哇，别晃我，头好晕..." or "Whoa, so dizzy...",
                        zh and "IMU 摇晃彩蛋已触发" or "IMU shake triggered")
                end
                dizzy_ticks = 35
            end
        end
        last_ax, last_ay, last_az = ax, ay, az
    end

    if dizzy_ticks > 0 then
        dizzy_ticks = dizzy_ticks - 1
        if dizzy_ticks == 0 and prev_expr_before_dizzy ~= nil then
            local restore = prev_expr_before_dizzy
            prev_expr_before_dizzy = nil
            update_avatar(restore, default_top_text(), default_bottom_text())
        end
        return
    end

    -- 2. Agent State Machine (Hands-Free Continuous Conversation + Voice Barge-In)
    if agent_phase == "listening" then
        vad_total_ticks = vad_total_ticks + 1
        if has_native_ai then
            local ai_raw = try_call(hw, "AiGetState", "{}")
            if ai_raw then
                local ph = str(ai_raw, "phase", "listening")
                local v_act = ai_raw:match('"voice_active"%s*:%s*true') ~= nil
                if ph == "thinking" then
                    agent_phase = "thinking"
                    phase_ticks = 0
                    update_avatar("thinking")
                    return
                elseif ph == "speaking" and deliver_native_reply(ai_raw) then
                    return
                elseif ph == "error" then
                    finish_local_thinking()
                    return
                elseif ph == "listening" and not v_act and vad_voice_detected and vad_total_ticks >= 8 then
                    -- Native VAD discarded a brief (<160ms) noise transient and returned to standby
                    agent_phase = "idle"
                    vad_voice_detected = false
                    update_avatar(target_reply_expr or "idle")
                    return
                end
            end
        end

        local mic = call(hw, "ReadMicSpectrum")
        if mic:match('"ok"%s*:%s*true') then
            local db1 = num(mic, "mic1_db", -64)
            if db1 > vad_peak_db then vad_peak_db = db1 end
            local level = math.max(0, math.min(100, math.floor((db1 + 58) * 100 / 42 + 0.5)))
            local b1 = mic:match('"bars1"%s*:%s*(%[[0-9,%s]+%])')

            if db1 > -41 then
                vad_speech_ticks = vad_speech_ticks + 1
                if not vad_was_loud then
                    vad_was_loud = true
                    vad_bursts = vad_bursts + 1
                end
                if not vad_voice_detected then
                    vad_voice_detected = true
                    update_avatar("listening")
                end
                vad_silence_ticks = 0
            else
                vad_was_loud = false
                if not has_native_ai and vad_voice_detected and auto_vad then
                    vad_silence_ticks = vad_silence_ticks + 1
                    if vad_silence_ticks >= 14 then -- ~0.9s silence -> auto endpoint
                        enter_thinking(nil)
                        return
                    end
                end
            end

            last_gx, last_gy = gx, gy
            if b1 then
                call(ui, "Update", string.format(
                    '{"Patch":{"gaze_x":%d,"gaze_y":%d,"audio_level":%d,"bars1":%s}}',
                    gx, gy, level, b1))
            else
                call(ui, "Update", string.format(
                    '{"Patch":{"gaze_x":%d,"gaze_y":%d,"audio_level":%d}}',
                    gx, gy, level))
            end
        end

        if not has_native_ai and auto_vad and vad_total_ticks >= 100 then
            enter_thinking(nil)
        end
        return

    elseif agent_phase == "thinking" then
        phase_ticks = phase_ticks + 1
        if has_native_ai then
            local raw = try_call(hw, "AiGetState", "{}")
            if raw then
                local ph = str(raw, "phase", "thinking")
                local v_act = raw:match('"voice_active"%s*:%s*true') ~= nil
                if ph == "speaking" or ph == "idle" or ph == "listening" then
                    if deliver_native_reply(raw) then
                        return
                    elseif ph == "listening" then
                        -- ASR returned empty noise and firmware resumed continuous listening
                        if v_act then
                            agent_phase = "listening"
                            vad_voice_detected = true
                            vad_total_ticks = 0
                            update_avatar("listening")
                        else
                            agent_phase = "idle"
                            update_avatar(target_reply_expr or "idle")
                        end
                        return
                    elseif phase_ticks >= 25 then
                        finish_local_thinking()
                        return
                    end
                elseif ph == "error" then
                    finish_local_thinking()
                    return
                end
            end
            if phase_ticks >= 280 then -- 18s network timeout fallback
                try_call(hw, "AiCancel", "{}")
                finish_local_thinking()
            end
            return
        end
        if phase_ticks >= 15 then
            finish_local_thinking()
        end
        return

    elseif agent_phase == "speaking" then
        phase_ticks = phase_ticks + 1
        local wave = math.floor(35 + 55 * math.abs(math.sin(phase_ticks * 0.65)))
        if speaking_native then
            local raw = try_call(hw, "AiGetState", "{}")
            if raw then
                local ph = str(raw, "phase", "speaking")
                local v_act = raw:match('"voice_active"%s*:%s*true') ~= nil
                wave = num(raw, "audio_level", wave)
                -- 1) Voice Barge-In detected by firmware during TTS!
                if ph == "listening" and v_act then
                    agent_phase = "listening"
                    vad_voice_detected = true
                    vad_total_ticks = 0
                    vad_silence_ticks = 0
                    update_avatar("listening")
                    return
                end
                -- 2) TTS finished playing and firmware auto-resumed continuous standby listening
                if ph == "error" or ((ph == "idle" or (ph == "listening" and not v_act)) and phase_ticks >= 12) then
                    agent_phase = "idle"
                    update_avatar(target_reply_expr, nil, nil, '"audio_level":0')
                    return
                end
            end
        else
            -- Local fallback Voice Barge-In: speaking loudly interrupts local reply
            if phase_ticks >= 6 and (tick_n % 2 == 0) then
                local mic = call(hw, "ReadMicSpectrum")
                if mic:match('"ok"%s*:%s*true') and num(mic, "mic1_db", -64) > -26 then
                    barge_voice_hits = barge_voice_hits + 1
                    if barge_voice_hits >= 2 then
                        barge_voice_hits = 0
                        start_listening()
                        return
                    end
                else
                    barge_voice_hits = 0
                end
            end
        end
        if phase_ticks == 22 and current_expr == "speaking" and target_reply_expr ~= "speaking" then
            update_avatar(target_reply_expr, nil, nil, '"audio_level":0')
        elseif current_expr == "speaking" and (phase_ticks % 2 == 0) then
            call(ui, "Update", string.format('{"Patch":{"gaze_x":%d,"gaze_y":%d,"audio_level":%d}}', gx, gy, wave))
        end
        if (not speaking_native and phase_ticks >= 54) or phase_ticks >= 1000 then
            if speaking_native then try_call(hw, "AiCancel", "{}") end
            agent_phase = "idle"
            update_avatar(target_reply_expr, nil, nil, '"audio_level":0')
        end
        return
    end

    -- 3. Hands-Free Continuous Standby in Idle Mode (Auto Wake on Voice Onset)
    if agent_phase == "idle" then
        if has_native_ai then
            local raw = try_call(hw, "AiGetState", "{}")
            if raw then
                local ph = str(raw, "phase", "idle")
                local v_act = raw:match('"voice_active"%s*:%s*true') ~= nil
                if ph == "listening" and v_act then
                    -- User started speaking! Immediately switch face to listening
                    agent_phase = "listening"
                    vad_voice_detected = true
                    vad_total_ticks = 0
                    vad_silence_ticks = 0
                    vad_speech_ticks = 1
                    vad_peak_db = num(raw, "mic_db", -32)
                    update_avatar("listening")
                    return
                elseif ph == "thinking" then
                    agent_phase = "thinking"
                    phase_ticks = 0
                    update_avatar("thinking")
                    return
                elseif ph == "idle" and auto_vad and tick_n % 10 == 0
                        and raw:match('"has_key"%s*:%s*true') then
                    if not wifi.pending() then
                        if not auto_wifi_requested then
                            auto_wifi_requested = true
                            wifi.request(sys, function() end, function() end)
                        end
                        if not wifi.pending() then
                            try_call(hw, "AiStartListening", '{"MaxSeconds":10,"Automatic":true}')
                        end
                    end
                end
            end
        elseif auto_vad and tick_n % 2 == 0 then
            -- Local fallback hands-free voice trigger
            local mic = call(hw, "ReadMicSpectrum")
            if mic:match('"ok"%s*:%s*true') and num(mic, "mic1_db", -64) > -37 then
                idle_voice_hits = idle_voice_hits + 1
                if idle_voice_hits >= 2 then
                    idle_voice_hits = 0
                    local music = try_call(hw, "MusicStatus") or ""
                    if not music:match('"playing"%s*:%s*true') then
                        start_listening()
                        return
                    end
                end
            else
                idle_voice_hits = 0
            end
        end

        idle_ticks = idle_ticks + 1
        if idle_ticks == 280 then -- ~18s calm companionship -> briefly show persona signature mood
            local p = PERSONAS[persona_idx]
            if current_expr ~= p.idle_mood then
                update_avatar(p.idle_mood)
            end
        elseif idle_ticks >= 350 then
            idle_ticks = 0
            if current_expr ~= "idle" and current_expr ~= "music" then
                update_avatar("idle")
            end
        end
    end

    if current_expr == "music" and (tick_n % 2 == 0) then
        local mic = call(hw, "ReadMicSpectrum")
        if mic:match('"ok"%s*:%s*true') then
            local b1 = mic:match('"bars1"%s*:%s*(%[[0-9,%s]+%])')
            if b1 then
                last_gx, last_gy = gx, gy
                call(ui, "Update", string.format('{"Patch":{"gaze_x":%d,"gaze_y":%d,"bars1":%s}}', gx, gy, b1))
                return
            end
        end
    end

    if gx ~= last_gx or gy ~= last_gy then
        last_gx, last_gy = gx, gy
        call(ui, "Update", string.format('{"Patch":{"gaze_x":%d,"gaze_y":%d}}', gx, gy))
    end
end
