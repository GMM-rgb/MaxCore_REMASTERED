---@class InterfaceMenu
---@field window WindowObject
---@field new fun(winid: integer): self
---@field Toggle fun(self: self, visible: boolean): nil
---@field Destroy fun(): nil
---@field elements { ["buttons"]: ButtonObject[], ["static"]: GameObject[] }
local InterfaceMenu = {}
---@class ButtonObject
local ButtonOjbect = {}
ButtonOjbect.__index = ButtonOjbect
InterfaceMenu.__index = InterfaceMenu

---@param self InterfaceMenu
---@param config table
local function CreateMenuInterface(self, config)
    local padding, scaler = 10, 10

    ---@param title TextObject
    ---@param container RectObject
    local function setup_title(title, container)
        local nx = container.Position.x + container.Size.w / scaler - padding
        local ny = container.Position.y + container.Size.h / scaler
        title:SetPosition(Vector2.new(nx, ny))
    end
    
    local wdx, wdy = self.window:GetDimensions()
    local title_container = self.window:CreateRect(wdx - (85 * 2), 5, 80, 40, 255, 255, 255) -- incorperate a theme based color system
    local title_label = self.window:CreateText("Logic Sandbox\nv0.1.0", title_container.Position.x, title_container.Position.y, 2.0, 145, 145, 145)
    local width, height, lines = self.window:MeasureText(title_label.Text, { size = title_label.FontSize, font = 0 }); assert(width and type(height) == "number", height)
    title_container.Size.w, title_container.Size.h = width * scaler + padding, height * scaler + padding
    title_label:SetAlign("center"); setup_title(title_label, title_container)

    local con = assert(_G.RunnerService, "no runtime service in environment").Stepped:Connect(function(dt)
        wdx, wdy = self.window:GetDimensions() -- update the dimension(s) on every backend update

        local nvector = Vector2.new(wdx - (85 * 2), 5)
        title_container:SetPosition(nvector)

        setup_title(title_label, title_container)
        
        io.stdout:write(1 / dt, "\n")
    end, { whenRunning = "replace" }); RunnerService._native:drain(os.time(), #RunnerService._ready)

    self.Destroy = function()
        con:disconnect()
    end

    for index, object in next, { title_container, title_label } do
        table.insert(self.elements["static"], index, object)
    end
end

function InterfaceMenu.new(winid)
    assert(_G.WindowService and winid ~= nil)
    local self = setmetatable({}, InterfaceMenu)
    self.window = assert(_G.WindowService:GetWindow(winid))
    self.elements = { ["static"] = {}, ["buttons"] = {} }
    CreateMenuInterface(self, {})
    return self
end

function InterfaceMenu:Toggle(visible)
    for _, v in next, self.elements do
        for _, element in ipairs(v) do
            if EngineCore.typeof(element) == "GameObject" then
                element.Visible = visible
            end
        end
    end
end

return {
    InterfaceMenu = InterfaceMenu
}
