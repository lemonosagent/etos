brookesia_app = {}

function brookesia_app.on_start()
    local sys = assert(brookesia.start_service("WatchSystem"))
    local ctrl = brookesia.call_function(sys, "GetControls", "{}")
    local zh = type(ctrl) == "string" and ctrl:match('"language"%s*:%s*"zh%-CN"') ~= nil
    local ui = assert(brookesia.start_service("WatchUI"))
    local hint = zh and "点按切换对比度" or "Tap to switch"
    brookesia.call_function(ui, "ShowPage", string.format(
        '{"Page":{"template":"crosshair","value":"%s"}}', hint))
    return true
end
