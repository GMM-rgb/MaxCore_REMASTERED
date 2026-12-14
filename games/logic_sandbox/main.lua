_G.WindowService = EngineCore:LoadService("WindowService")
_G.StorageService = EngineCore:LoadService("StorageService")
_G.RunnerService = EngineCore:LoadService("RunnerService")
local OperatingSystem = EngineCore.PlatformUtils.get_os_name()
local RootDirectory = OperatingSystem == "Windows" and "C:/" or "/"
local __dir <const> = StorageService:GetBaseDirectory() or RootDirectory
local ProgramIconSource = StorageService:GetFile("../../resources/logic_sandbox_icon.png")
local paths = require("utils.native_paths"); package.cpath = paths.Apply({__dir .. "/modules"})
local window = assert(WindowService:CreateWindow("Logic Sandbox", 600, 400, { renderer = "auto" }))
_ENV.LogicInstancing = require("games.logic_sandbox.modules.logic_instancer")
window:SetIcon({ default = true }, ProgramIconSource:GetPath())

RunnerService.RenderStepped:Connect(function(dt)
    window:ClearCanvas()
    window:RenderScene2D()
    print("OK")
end)

window:CreateCircle(20, 20, 10, true)

RunnerService.Stepped:Connect(function(dt)
    if not window:IsRunning() then RunnerService:Destroy() end
end)

RunnerService:KeepAlive()
