brookesia_app = {}

local ui
local title, error_text
local entry, accumulator, pending, entering, replace_entry, failed, expr_preview

local op_symbols = { add = "+", sub = "−", mul = "×", div = "÷" }

local function call_ui(name, params)
    local reply = brookesia.call_function(ui, name, params or "{}")
    assert(type(reply) == "string" and reply:match('"success"%s*:%s*true'), tostring(reply))
    return reply
end

local function reset()
    entry, accumulator, pending, entering, replace_entry, failed, expr_preview = "0", nil, nil, false, false, false, ""
end

local operations = {
    add = function(left, right) return left + right end,
    sub = function(left, right) return left - right end,
    mul = function(left, right) return left * right end,
    div = function(left, right) return left / right end,
}

local function format_num(number)
    if number == 0 then return "0" end
    for precision = 9, 1, -1 do
        local formatted = string.format("%." .. precision .. "g", number)
        if #formatted <= 10 then
            return formatted
        end
    end
    return tostring(number)
end

local function show_number(number)
    if number ~= number or math.abs(number) == math.huge then
        reset()
        failed = true
        return
    end
    entry = format_num(number)
end

local function update_preview()
    if failed then
        expr_preview = ""
    elseif pending and accumulator then
        expr_preview = format_num(accumulator) .. " " .. op_symbols[pending]
    end
end

local function input(id)
    if id == "clear" then
        reset()
    elseif id == "dot" or id:match("^%d$") then
        if not entering or replace_entry then
            entry, entering, replace_entry, failed = "0", true, false, false
            if not pending then expr_preview = "" end
        end
        if id == "dot" then
            if not entry:find("%.") and #entry < 10 then
                entry = entry .. "."
            end
        elseif entry == "0" or entry == "-0" then
            entry = entry:sub(1, -2) .. id
        elseif #entry < 10 then
            entry = entry .. id
        end
    elseif not failed then
        if id == "delete" and entering and not replace_entry then
            entry = entry:sub(1, -2)
            if entry == "" or entry == "-" then
                entry = "0"
            end
        elseif id == "percent" and (entering or not pending) then
            local number = tonumber(entry) / 100
            if pending == "add" or pending == "sub" then
                number = accumulator * number
            end
            show_number(number)
            entering = not failed and pending ~= nil
            replace_entry = true
        elseif id == "equals" or operations[id] then
            local number = tonumber(entry) + 0.0
            if pending and entering then
                if id == "equals" then
                    expr_preview = format_num(accumulator) .. " " .. op_symbols[pending] .. " " .. entry .. " ="
                end
                number = operations[pending](accumulator, number)
                show_number(number)
            end
            if not failed and (id ~= "equals" or entering) then
                if id == "equals" then
                    pending = nil
                else
                    pending = id
                    expr_preview = format_num(number) .. " " .. op_symbols[pending]
                end
                accumulator, entering = number, false
            end
        end
    end
    if pending then update_preview() end
    call_ui("SetText", string.format('{"Values":{"value":"%s","sub_value":"%s"}}',
        failed and error_text or entry, expr_preview))
end

function brookesia_app.on_start()
    local system = assert(brookesia.start_service("WatchSystem"))
    local controls = brookesia.call_function(system, "GetControls", "{}")
    local chinese = controls:match('"language"%s*:%s*"zh%-CN"')
    title = chinese and "计算器" or "Calculator"
    error_text = chinese and "运算错误" or "Error"
    reset()
    ui = assert(brookesia.start_service("WatchUI"))
    assert(brookesia.subscribe_event(ui, "ActionReady"))
    -- Chord-adaptive 4-4-4-4-3 circular keypad matching ETOS v1.0 blueprint 09
    call_ui("ShowPage", string.format([[
        {"Page":{"title":"%s","sub_value":"","value":"0","keypad":[
          [{"id":"clear","title":"C","style":"muted"},{"id":"div","title":"÷","style":"op"},{"id":"mul","title":"×","style":"op"},{"id":"delete","icon":"backspace","style":"muted"}],
          [{"id":"7","title":"7"},{"id":"8","title":"8"},{"id":"9","title":"9"},{"id":"sub","title":"−","style":"op"}],
          [{"id":"4","title":"4"},{"id":"5","title":"5"},{"id":"6","title":"6"},{"id":"add","title":"+","style":"op"}],
          [{"id":"1","title":"1"},{"id":"2","title":"2"},{"id":"3","title":"3"},{"id":"percent","title":"%%","style":"op"}],
          [{"id":"0","title":"0"},{"id":"dot","title":"."},{"id":"equals","title":"=","style":"accent"}]
        ]}}
    ]], title))
    return true
end

function brookesia_app.on_event(service, event)
    if service ~= "WatchUI" or event ~= "ActionReady" then
        return
    end
    while true do
        local id = assert(call_ui("TakeAction"):match('"data"%s*:%s*"([%w%$._%-]*)"'))
        if id == "" then
            return
        end
        input(id)
    end
end
