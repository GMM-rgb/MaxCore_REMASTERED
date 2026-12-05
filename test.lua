
_ENV.RuntimeService = EngineCore:LoadService("RunnerService")
_ENV.InputService = EngineCore:LoadService("InputService")

---@class MessageConfig
---@field msg string
---@field delay? number Delay after sending; defaults to wait()

---@type {[integer]: MessageConfig}
local <const> messages = {
    { msg = "[initializing .csharp]", delay = 0.1 },
    { msg = "[initialization complete]" },
    { msg = "[loading runtime components...]", delay = 0.45 },
    { msg = "[runtime components loaded successfully]" },
    { msg = "[checking system status...]", delay = 0.65 },
    { msg = "[system status = OK]" },
    { msg = "[checking workspace integrity...]", delay = 0.65 },
    { msg = "[no workspace problems detected]" },
    { msg = "[retrieving version information...]", delay = 0.45 },
    { msg = "[version " .. VERSION .. "]" },
    { msg = "[starting game automation...]", delay = 0.75 },
    { msg = "[automation engine ready]", delay = 1 },
}

local connection, job = RuntimeService:Spawn("Stepped", function(wait, join)
    local WorldOrigin = Vector3.new(0, 5, 10)
    RuntimeService._log(WorldOrigin + Vector3.new(10, 10, -12))
end)

RuntimeService.Stepped:Connect(function(dt, wait, join)
    dt = wait(); InputService:Update()
end, { yieldable = true, safe = true })

InputService:BindAction("write-message", "down", function(name, state, key)
    if state == "Pressed" then
        RuntimeService:Spawn("Heartbeat", function(wait, join)
            while InputService:IsKeyDown(key) do
                wait()
            end

            for _, config in ipairs(messages) do
                -- Open chat.
                InputService:SimulateKey("/", true)
                InputService:SimulateKey("/", false)
                wait()

                -- Type the message.
                for _, char in ipairs(config.msg:split()) do
                    InputService:SimulateKey(char, true)
                    wait()
                    InputService:SimulateKey(char, false)
                end

                -- Send the message.
                InputService:SimulateKey("return", true)
                InputService:SimulateKey("return", false)

                -- Apply configured delay.
                if config.delay ~= nil then
                    wait(config.delay)
                else
                    wait()
                end
            end
        end)
    end
end)

InputService:BindAction("exit-program", "escape", function(name, state, key)
    if state ~= nil and state == "Pressed" then
        os.exit(true, true)
    end
end)

RuntimeService._native:drain()
RuntimeService:KeepAlive()
