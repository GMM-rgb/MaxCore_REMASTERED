_ENV.RuntimeService = EngineCore:LoadService("RunnerService")

local connection, job = RuntimeService:Spawn("Stepped", function(wait, join)
    local WorldOrigin = Vector3.new(0, 5, 10)
    RuntimeService._log(WorldOrigin + Vector3.new(10, 10, -12))
    local throttle = wait(); print(throttle)
end)

RuntimeService._native:pending(job.seq)
RuntimeService:KeepAlive()
