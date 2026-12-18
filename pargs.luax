local storage = EngineCore:LoadService("StorageService")

---@param process table
local function display_args(process, name)
    local log = assert(storage:CreateFile({
        path = "./dump/" .. name .. ".log"
    }))

    for _, sub in next, process do
        for index, parameter in next, sub do
            local c = assert(log:Read())
            log:Write(c .. "\n" .. index .. "\t" .. parameter)
        end
    end
end

storage:SetDebug(true)
io.stdout:write("PROGRAM:\t")
local selected = io.read() or nil
local v = monitor.get_args(selected)
display_args(v, selected)
