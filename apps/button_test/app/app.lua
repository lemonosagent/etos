brookesia_app = {}

local labels = {
    en = {
        title = "Button Test", status = "Press BOOT or PWR",
        pressed = "PRESSED", released = "RELEASED", reset = "Reset count",
    },
    zh = {
        title = "按键测试", status = "点按实体键测试",
        pressed = "已按下", released = "已松开", reset = "清零计数",
    },
}

local text, ui, hw
local boot_was, pwr_was = false, false
local boot_cnt, pwr_cnt = 0, 0

local function call(svc, fn, params)
    local reply = brookesia.call_function(svc, fn, params or "{}")
    assert(type(reply) == "string" and reply:match('"success"%s*:%s*true'), fn .. ": " .. tostring(reply))
    return reply
end

local function render_rows(boot_down, pwr_down)
    local b_txt = string.format("BOOT  %s (%d)", boot_down and text.pressed or text.released, boot_cnt)
    local p_txt = string.format("PWR   %s (%d)", pwr_down and text.pressed or text.released, pwr_cnt)
    call(ui, "Update", string.format(
        '{"Patch":{"values":{"boot":"%s","pwr":"%s"},"selected_row":"%s"}}',
        b_txt, p_txt, boot_down and "boot" or (pwr_down and "pwr" or "")))
end

function brookesia_app.on_start()
    local sys = assert(brookesia.start_service("WatchSystem"))
    local ctrl = call(sys, "GetControls")
    text = ctrl:match('"language"%s*:%s*"zh%-CN"') and labels.zh or labels.en
    ui = assert(brookesia.start_service("WatchUI"))
    hw = assert(brookesia.start_service("WatchHardware"))
    assert(brookesia.subscribe_event(ui, "ActionReady"))
    call(ui, "ShowPage", string.format([[
      {"Page":{"title":"%s","status":"%s",
        "buttons":[{"id":"reset","title":"%s"}],
        "rows":[
          {"id":"boot","title":"BOOT  %s (0)","subtitle":"GPIO 0"},
          {"id":"pwr","title":"PWR   %s (0)","subtitle":"GPIO 3"}
        ]}}
    ]], text.title, text.status, text.reset, text.released, text.released))
    local timer = assert(brookesia.start_service("SystemTimer"))
    call(timer, "StartPeriodic", '{"Name":"scan","IntervalMs":60}')
    return true
end

function brookesia_app.on_event(service, event)
    if service ~= "WatchUI" or event ~= "ActionReady" then return end
    while true do
        local id = assert(call(ui, "TakeAction"):match('"data"%s*:%s*"([%w%$._%-]*)"'))
        if id == "" then return end
        if id == "reset" then
            boot_cnt, pwr_cnt = 0, 0
            render_rows(boot_was, pwr_was)
        end
    end
end

function brookesia_app.on_timer(_, name)
    if name ~= "scan" then return end
    local raw = call(hw, "ReadButtons")
    local b = raw:match('"boot_pressed"%s*:%s*true') ~= nil
    local p = raw:match('"power_pressed"%s*:%s*true') ~= nil
    if b ~= boot_was or p ~= pwr_was then
        if b and not boot_was then boot_cnt = boot_cnt + 1 end
        if p and not pwr_was then pwr_cnt = pwr_cnt + 1 end
        boot_was, pwr_was = b, p
        render_rows(b, p)
    end
end
