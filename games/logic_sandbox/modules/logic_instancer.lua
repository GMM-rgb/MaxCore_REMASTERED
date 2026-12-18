---@class LogicInstancer
---@field private __index LogicInstancer
---@field public CreateLogicPanel fun(winid: integer, x: number, y: number): self, GameObject?
local LogicInstancer = {}
LogicInstancer.__index = LogicInstancer

function LogicInstancer.CreateLogicPanel(winid, x, y)
    assert(_G.WindowService, "no window service loaded")
    local WindowObject <const> = assert(WindowService:GetWindow(winid))
    local self = setmetatable({}, LogicInstancer)

    local corner = EngineCore.PseudoStylesClass.new("corner", 8)
    local panel = WindowObject:CreateRect()
    panel = panel:ApplyStyle(corner)

    panel.Changed:Connect(function()
        if panel.Visible ~= true then
            panel:Destroy() -- cleanup from C++ backend
        end
    end)

    local PanelModel = WindowObject:CreateMesh()

    PanelModel.Vertices = {
        { 0, 0, 0 }, {}
    }

    return self, panel
end

return LogicInstancer
