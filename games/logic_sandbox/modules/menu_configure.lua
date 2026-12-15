---@class InterfaceMenu
---@field window WindowObject
---@field new fun(winid: integer): self
---@field Toggle fun(self: self, visible: boolean): nil
---@field elements { ["buttons"]: ButtonObject[], ["static"]: GameObject[] }
local InterfaceMenu = {}
---@class ButtonObject
local ButtonOjbect = {}
ButtonOjbect.__index = ButtonOjbect
InterfaceMenu.__index = InterfaceMenu

---@param self InterfaceMenu
---@param config table
local function CreateMenuInterface(self, config)
    local padding = 10
    local wdx, wdy = self.window:GetDimensions()
    local title_container = self.window:CreateRect(wdx / 2 + 80, 5, 80, 40, 255, 255, 255) -- incorperate a theme based color system
    local title_label = self.window:CreateText("Logic Sandbox\nv0.1", title_container.Position.x, title_container.Position.y, 2.0, 145, 145, 145)
    local width, height, lines = self.window:MeasureText(title_label.Text, { size = title_label.FontSize, font = 0 }); assert(width and type(height) == "number", height)
    title_container.Size.w, title_container.Size.h = width * 10 + padding, height * 10 + padding
    title_label:SetPosition(Vector2.new(title_container.Position.x + title_container.Size.w / 10 - padding, title_container.Size.h / 2))
    title_label:SetAlign("center")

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
