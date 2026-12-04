brookesia_app = {}

local ui, hw, unavailable_txt
local last_bx, last_by, last_ok, last_val, last_st
local tick_n = 0

local function call(svc, fn, params)
    local reply = brookesia.call_function(svc, fn, params or "{}")
    assert(type(reply) == "string" and reply:match('"success"%s*:%s*true'), fn .. ": " .. tostring(reply))
    return reply
end

local function num(raw, key)
    return tonumber(raw:match('"' .. key .. '"%s*:%s*([%-0-9.eE+]+)')) or 0
end

function brookesia_app.on_start()
    local sys = assert(brookesia.start_service("WatchSystem"))
    local ctrl = call(sys, "GetControls")
    local zh = ctrl:match('"language"%s*:%s*"zh%-CN"') ~= nil
    unavailable_txt = zh and "传感器未就绪" or "IMU unavailable"
    ui = assert(brookesia.start_service("WatchUI"))
    hw = assert(brookesia.start_service("WatchHardware"))
    call(ui, "ShowPage", string.format(
        '{"Page":{"template":"level","title":"%s","value":"0.0°","status":"X 0.0°  Y 0.0°"}}',
        zh and "水平仪" or "Level"))
    local timer = assert(brookesia.start_service("SystemTimer"))
    call(timer, "StartPeriodic", '{"Name":"imu","IntervalMs":28}')
    return true
end

function brookesia_app.on_timer(_, name)
    if name ~= "imu" then return end
    local raw = call(hw, "ReadImu")
    if not raw:match('"ok"%s*:%s*true') then
        if last_st ~= unavailable_txt then
            last_st = unavailable_txt
            call(ui, "Update", string.format('{"Patch":{"values":{"status":"%s"}}}', unavailable_txt))
        end
        return
    end
    local pitch = num(raw, "pitch")
    local roll = num(raw, "roll")
    local tilt = num(raw, "tilt")
    local bx = math.max(-100, math.min(100, math.floor(roll * 100 / 30 + 0.5)))
    local by = math.max(-100, math.min(100, math.floor(pitch * 100 / 30 + 0.5)))
    local ok = tilt <= 2.0
    tick_n = tick_n + 1
    local update_text = (tick_n % 3 == 1)
    local val = update_text and string.format("%.1f°", tilt) or last_val
    local st = update_text and string.format("X %.1f°  Y %.1f°", roll, pitch) or last_st
    if bx == last_bx and by == last_by and ok == last_ok and val == last_val and st == last_st then
        return
    end
    last_bx, last_by, last_ok = bx, by, ok
    if update_text and (val ~= last_val or st ~= last_st) then
        last_val, last_st = val, st
        call(ui, "Update", string.format(
            '{"Patch":{"bubble_x":%d,"bubble_y":%d,"level_ok":%s,"values":{"value":"%s","status":"%s"}}}',
            bx, by, ok and "true" or "false", val, st))
    else
        call(ui, "Update", string.format(
            '{"Patch":{"bubble_x":%d,"bubble_y":%d,"level_ok":%s}}',
            bx, by, ok and "true" or "false"))
    end
end
