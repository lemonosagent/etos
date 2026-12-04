brookesia_app = {}

function brookesia_app.on_start()
    local ui = assert(brookesia.start_service("WatchUI"))
    brookesia.call_function(ui, "ShowPage", '{"Page":{"template":"canvas"}}')
    return true
end
