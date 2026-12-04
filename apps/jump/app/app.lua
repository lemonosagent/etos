brookesia_app = {}

local FRAME_MS = 32
local CHARGE_MS = 1000
local SETTLE_MS = 125
local SAVE_DELAY_MS = 550
local MIN_DISTANCE = 55
local MAX_DISTANCE = 285
local CURRENT_Y = 278
local TARGET_Y = 215
local FALL_END_Y = 432
local PLATFORM_ANCHOR_X = 108
local PLATFORM_ANCHOR_Y = 34
local PLATFORM_WIDTH = {wide = 128, mid = 112, small = 94}
local PLATFORM_HALF_DEPTH_RATIO = 0.255 -- Matches the projected top in render-jump-assets.py.
local HOPPER_WIDTH = 46
local HOPPER_HEIGHT = 64
local HOPPER_FOOT_Y = 57
local FOOT_RADIUS_X = 16
local FOOT_RADIUS_Y = 6
local FOOT_SLICES = 12

local english = {
    best = "Best", ready = "Hold, then release to jump", charging = "Release to jump",
    retry = "Tap to play again", short = "Too short", far = "Too far",
}

local best_file = '{"Kind":"AppData","RelativePath":"best.txt"}'
local staged_file = '{"Kind":"AppData","RelativePath":"best.tmp"}'
local gui, clock, storage, timers, chinese
local frame_timer, save_timer, active, retry_pressed
local score, best, saved_best
local phase, started, current, target, player_x, player_y, shadow_y, charge
local standing_x, standing_dy, settle_y
local takeoff_x, takeoff_y, landing_x, landing_y, direction, flight_ms, flight_progress, missed
local queued_press, queued_release
local last_drawn = {}

local function succeeded(reply)
    return type(reply) == "string" and reply:match('"success"%s*:%s*true')
end

local function call(service, name, params)
    local reply = brookesia.call_function(service, name, params or "{}")
    assert(succeeded(reply), name .. ": " .. tostring(reply))
    return reply
end

local function number_result(reply)
    return assert(tonumber(reply:match('"data"%s*:%s*([0-9.eE+%-]+)')))
end

local function now_ms()
    return number_result(call(clock, "UptimeMs"))
end

local function load_best()
    local stat = brookesia.call_function(storage, "StorageStat", '{"Location":' .. best_file .. '}')
    if not succeeded(stat) or not stat:match('"exists"%s*:%s*true') then return 0 end
    local reply = brookesia.call_function(storage, "StorageRead", '{"Location":' .. best_file .. '}')
    if not succeeded(reply) then return 0 end
    return math.tointeger(tonumber(reply:match('"data"%s*:%s*"(%d+)"'))) or 0
end

local function save_best()
    if saved_best == best then return end
    local write = brookesia.call_function(storage, "StorageWrite",
        string.format('{"Location":%s,"Data":"%d"}', staged_file, best))
    if succeeded(write) then
        local rename = brookesia.call_function(storage, "StorageRename",
            '{"From":' .. staged_file .. ',"To":' .. best_file .. '}')
        if succeeded(rename) then
            saved_best = best
            return
        end
    end
    brookesia.print("Orbit Hop: could not save best score")
end

local function schedule_best_save()
    if saved_best == best or save_timer then return end
    save_timer = number_result(call(timers, "StartDelayed",
        string.format('{"Name":"record","DelayMs":%d}', SAVE_DELAY_MS)))
end

local function px(value)
    return string.format("%ddp", math.floor(value + 0.5))
end

local function draw()
    local updates = {}
    local function bind(path, key, value)
        local id = path .. "." .. key
        if last_drawn[id] == value then return end
        last_drawn[id] = value
        updates[#updates + 1] = string.format('{"Path":"/orbit/%s","Key":"%s","Value":"%s"}', path, key, value)
    end

    -- The installed SystemGui's built-in font covers Latin text. Use the watch's
    -- rasterized Chinese glyphs for the game's fixed phrases.
    local function caption(path, key)
        if chinese then
            bind(path .. "_zh", "image", "zh_" .. key)
        else
            bind(path, "text", english[key])
        end
    end

    local function optional_caption(path, key)
        local visible_path = chinese and path .. "_zh" or path
        bind(visible_path, "hidden", tostring(key == nil))
        if key then caption(path, key) end
    end

    caption("best_label", "best")
    bind("score", "text", tostring(score))
    bind("best", "text", tostring(best))
    bind("world/deck", "left", px(current.x - PLATFORM_ANCHOR_X))
    bind("world/deck", "top", px(current.y - PLATFORM_ANCHOR_Y))
    bind("world/deck", "image", "deck_" .. current.size)
    bind("world/target", "left", px(target.x - PLATFORM_ANCHOR_X))
    bind("world/target", "image", "target_" .. target.size)

    local charging = phase == "charging" or (phase == "settle" and queued_press ~= nil)
    local squash = 0
    if charging then
        squash = 0.18 + 0.82 * charge * (2 - charge)
    elseif phase == "flight" then
        squash = -math.max(0, 1 - 5 * flight_progress) * (0.45 + 0.55 * charge)
    end
    local width = HOPPER_WIDTH + 12 * squash
    local height = HOPPER_HEIGHT - 20 * squash
    bind("world/hopper", "left", px(player_x - width / 2))
    bind("world/hopper", "top", px(player_y - HOPPER_FOOT_Y * height / HOPPER_HEIGHT))
    bind("world/hopper", "width", px(width))
    bind("world/hopper", "height", px(height))

    local airborne = math.max(0, shadow_y - player_y)
    local shadow_alpha = math.floor(255 - airborne * 2)
    if phase == "fall" or phase == "over" then shadow_alpha = 0 end
    bind("world/shadow", "left", px(player_x - 20 - airborne / 5))
    bind("world/shadow", "top", px(shadow_y - 7 + airborne / 4))
    bind("world/shadow", "alpha", tostring(shadow_alpha))

    local prompt, notice
    if charging then
        prompt = "charging"
    elseif phase == "ready" then
        prompt = "ready"
    elseif phase == "over" then
        prompt, notice = "retry", missed
    end
    optional_caption("caption", prompt)
    optional_caption("notice", notice)

    if #updates > 0 then
        call(gui, "SetBindings", '{"Updates":[' .. table.concat(updates, ",") .. ']}')
    end
end

local function stop_frames()
    if not frame_timer then return end
    brookesia.call_function(timers, "Stop", string.format('{"TimerId":%d}', frame_timer))
    frame_timer = nil
end

local function reset_round()
    score, charge, phase = 0, 0, "ready"
    queued_press, queued_release = nil, nil
    current = {x = 141, y = CURRENT_Y, size = "wide"}
    target = {x = 313, y = TARGET_Y, size = "mid"}
    standing_x, standing_dy = current.x, 0
    player_x, player_y, shadow_y = standing_x, current.y, current.y
    retry_pressed = false
end

local function on_platform(platform, x, y)
    local width = PLATFORM_WIDTH[platform.size]
    local half_width, half_depth = width / 2, width * PLATFORM_HALF_DEPTH_RATIO
    local dx, dy = x - platform.x, y - platform.y
    local footprint, supported = 0, 0
    -- Each equal-height slice contributes the overlap of the elliptical foot and the diamond.
    for slice = 1, FOOT_SLICES do
        local offset = (slice - 0.5) * 2 / FOOT_SLICES - 1
        local foot = FOOT_RADIUS_X * math.sqrt(1 - offset * offset)
        local deck = half_width * (1 - math.abs(dy + offset * FOOT_RADIUS_Y) / half_depth)
        if deck > 0 then
            supported = supported + math.max(0, math.min(dx + foot, deck) - math.max(dx - foot, -deck))
        end
        footprint = footprint + 2 * foot
    end
    return supported >= footprint / 2
end

local function land(at, platform)
    current = platform
    standing_x, standing_dy = landing_x, landing_y - current.y
    player_x, player_y, shadow_y = standing_x, landing_y, landing_y
    settle_y = current.y

    if platform == target then
        score = score + 1
        best = math.max(best, score)
        local reach = MAX_DISTANCE - 12
        local next_x
        if direction > 0 then
            next_x = math.random(math.max(105, math.ceil(standing_x - reach)), 164)
        else
            next_x = math.random(298, math.min(357, math.floor(standing_x + reach)))
        end
        target = {x = next_x, y = TARGET_Y, size = score >= 5 and "small" or "mid"}
    end
    phase, started, charge = "settle", at, 0
end

local function charge_amount(held_ms)
    return math.min(1, held_ms / CHARGE_MS)
end

local function launch(at, held_ms)
    charge = charge_amount(held_ms)
    takeoff_x, takeoff_y = standing_x, current.y + standing_dy
    local dx, dy = target.x - takeoff_x, target.y - takeoff_y
    direction = dx > 0 and 1 or -1
    local distance = MIN_DISTANCE + (MAX_DISTANCE - MIN_DISTANCE) * charge
    local scale = distance / math.abs(dx)
    landing_x, landing_y = takeoff_x + dx * scale, takeoff_y + dy * scale
    flight_ms = 390 + 150 * charge
    flight_progress = 0
    phase, started = "flight", at
end

local function finish_settle(at)
    local pressed_at, released_at = queued_press, queued_release
    queued_press, queued_release = nil, nil
    if released_at then
        launch(at, released_at - pressed_at)
    elseif pressed_at then
        phase, started = "charging", pressed_at
    else
        phase = "ready"
        stop_frames()
        schedule_best_save()
    end
end

local function advance(at)
    local elapsed = at - started
    if phase == "charging" then
        charge = charge_amount(elapsed)
    elseif phase == "flight" then
        local progress = math.min(1, elapsed / flight_ms)
        flight_progress = progress
        local arc = (63 + 12 * charge) * 4 * progress * (1 - progress)
        player_x = takeoff_x + (landing_x - takeoff_x) * progress
        shadow_y = takeoff_y + (landing_y - takeoff_y) * progress
        player_y = shadow_y - arc
        if progress == 1 then
            if on_platform(target, landing_x, landing_y) then
                land(at, target)
            elseif on_platform(current, landing_x, landing_y) then
                land(at, current)
            else
                missed = (landing_x - target.x) * direction < 0 and "short" or "far"
                phase, started = "fall", at
                queued_press, queued_release = nil, nil
            end
        end
    elseif phase == "fall" then
        local progress = math.min(1, elapsed / 320)
        player_x = landing_x + direction * 28 * progress
        player_y = landing_y + (FALL_END_Y - landing_y) * progress * progress
        if progress == 1 then
            phase, charge = "over", 0
            stop_frames()
            schedule_best_save()
        end
    elseif phase == "settle" then
        local progress = math.min(1, elapsed / SETTLE_MS)
        local eased = 1 - (1 - progress)^2
        current.y = settle_y + (CURRENT_Y - settle_y) * eased
        player_y = current.y + standing_dy
        shadow_y = player_y
        charge = queued_press and charge_amount((queued_release or at) - queued_press) or 0
        if progress == 1 then finish_settle(at) end
    end
end

function brookesia_app.on_start()
    gui = assert(brookesia.start_service("SystemGui"))
    storage = assert(brookesia.start_service("SystemCore"))
    timers = assert(brookesia.start_service("SystemTimer"))
    clock = assert(brookesia.start_service("WatchClock"))
    local system = assert(brookesia.start_service("WatchSystem"))
    local controls = call(system, "GetControls")
    chinese = controls:match('"language"%s*:%s*"zh%-CN"') ~= nil
    for _, action in ipairs({"press", "release", "cancel"}) do
        call(gui, "SubscribeAction", string.format('{"Action":"%s"}', action))
    end
    local images = '"deck_wide","deck_mid","deck_small","target_mid","target_small"'
    if chinese then
        images = images .. ',"zh_ready","zh_charging","zh_retry","zh_short","zh_far"'
    end
    local preload = brookesia.call_function(gui, "PreloadImages", '{"Ids":[' .. images .. ']}')
    if not succeeded(preload) then brookesia.print("Orbit Hop: could not preload game images") end
    best = load_best()
    saved_best = best
    reset_round()
    active = true
    draw()
    return true
end

function brookesia_app.on_action(action)
    if not active then return end
    if phase == "over" then
        if action == "press" then
            retry_pressed = true
        elseif action == "release" and retry_pressed then
            reset_round()
            draw()
        elseif action == "cancel" then
            retry_pressed = false
        end
        return
    end
    if action == "press" and phase == "ready" then
        phase, started = "charging", now_ms()
        frame_timer = number_result(call(timers, "StartPeriodic",
            string.format('{"Name":"orbit","IntervalMs":%d}', FRAME_MS)))
        draw()
    elseif action == "release" and phase == "charging" then
        local at = now_ms()
        launch(at, at - started)
        draw()
    elseif action == "cancel" and phase == "charging" then
        phase, charge = "ready", 0
        stop_frames()
        schedule_best_save()
        draw()
    elseif action == "press" and not queued_press and
            (phase == "settle" or (phase == "flight" and flight_progress >= 0.88)) then
        queued_press = now_ms()
    elseif action == "release" and queued_press and not queued_release then
        queued_release = now_ms()
    elseif action == "cancel" and queued_press then
        queued_press, queued_release = nil, nil
    end
end

function brookesia_app.on_timer(id, name)
    if not active then return end
    if id == frame_timer and name == "orbit" then
        advance(now_ms())
        draw()
    elseif id == save_timer and name == "record" then
        save_timer = nil
        if phase == "ready" or phase == "over" then save_best() end
    end
end

function brookesia_app.on_pause()
    active, retry_pressed = false, false
    queued_press, queued_release = nil, nil
    stop_frames()
    if save_timer then
        brookesia.call_function(timers, "Stop", string.format('{"TimerId":%d}', save_timer))
        save_timer = nil
    end
    if phase ~= "over" then
        current.y = CURRENT_Y
        phase, charge = "ready", 0
        player_x, player_y = standing_x, current.y + standing_dy
        shadow_y = player_y
    end
    save_best()
    return true
end

function brookesia_app.on_resume()
    active = true
    last_drawn = {}
    draw()
    return true
end

function brookesia_app.on_stop()
    active = false
    save_best()
    return true
end
