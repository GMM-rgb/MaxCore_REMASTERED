_ENV.WindowService = EngineCore:LoadService("WindowService")
_ENV.RunnerService = EngineCore:LoadService("RunnerService")
local <const> game = assert(WindowService:CreateWindow(nil, nil, nil, { renderer = "auto" }), "failed to create game")

RunnerService.RenderStepped:Connect(function(dt)
    if not game:IsRunning() then RunnerService._native:shutdown() end
    game:RenderScene3D(); game:StepPhysics(dt); game:ClearCanvas()
end, { whenRunning = "allow", reentrant = true })

pcall(function() RunnerService:KeepAlive() end)
