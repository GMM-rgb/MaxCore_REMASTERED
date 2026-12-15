_G.WindowService = EngineCore:LoadService("WindowService")
_G.StorageService = EngineCore:LoadService("StorageService")
_G.RunnerService = EngineCore:LoadService("RunnerService")
_G.InputService = EngineCore:LoadService("InputService")
local random = EngineCore.RandomClass.new()
local OperatingSystem = EngineCore.PlatformUtils.get_os_name()
local __root = OperatingSystem == "Windows" and "C:/" or "/" -- others are Linux based
local __dir <const> = StorageService:GetBaseDirectory() or __root
local ProgramIconSource = StorageService:GetFile("../../resources/logic_sandbox_icon.png")
local paths = require("utils.native_paths"); package.cpath = paths.Apply({__dir .. "/modules"})
local window = assert(WindowService:CreateWindow("Logic Sandbox", 600, 400, { renderer = "auto" }))
local wdx, wdy = window:GetDimensions()
local wpos = (Vector2.new(WindowService:GetDisplayResolution()) / 2) - Vector2.new(wdx, wdy) / 2
_ENV.LogicInstancing = require("games.logic_sandbox.modules.logic_instancer")
_ENV.MenuHandler = require("games.logic_sandbox.modules.menu_configure")
local events = { running = EngineCore.Event.new("running-status-check") }
local StableAliasingQaulity = WindowService:GetMaxAliasingQuality()
local AliasingQaulity = window:SetAliasingQuality("2d", StableAliasingQaulity)
EngineCore.ColorPrint("SUCCESS", window:GetRenderer().description)
window:SetIcon({ default = true }, ProgramIconSource:GetPath())
window:SetPosition(wpos.x, wpos.y); window:SetFullscreen(true)
local pworld = assert(window:CreatePhysicsWorld())
local cube = window:CreateCube(0, 0, 0)
window:BindPhysics(cube)
cube.Wireframe = "solid"

window:CreateCube(0, -0.5, 0)

local cam = window:CreateCamera(0, 0, -1, 70, 0.1, 100)
window:SetActiveCamera(assert(cam))

local EngineVersionLabel = window:CreateText("ENGINE VERSION:\t" .. VERSION, 0, 0, 1.5, 255, 255, 255, WindowService:GetMaxTextQuality())
local MenuHandle = MenuHandler.InterfaceMenu.new(window:GetId())

---@param ok boolean
events.running:Connect(function(ok)
    if not ok then
        MenuHandle:Destroy()
        RunnerService:Destroy()
    end
end)

RunnerService.Heartbeat:Connect(function(dt)
    wdx, wdy = window:GetDimensions()
    window:StepPhysics(dt)
end, { whenRunning = "skip" })

RunnerService.RenderStepped:Connect(function(dt, wait)
    events.running:Fire(window:IsRunning())
    random:SetSeed(os.time())

    window:SwapBuffers()
    window:ClearCanvas(0, 0, 0)
    window:RenderAll()

    local mx, my = window:GetMousePosition()
    if not (mx and my) then return end
    local mpos = Vector2.new(mx, my)
end, { whenRunning = "replace", yieldable = true })

RunnerService:KeepAlive()
