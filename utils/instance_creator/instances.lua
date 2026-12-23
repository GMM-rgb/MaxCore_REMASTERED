---@generic T
---@class InstanceLib
---@field private __index self
---@field public object GameObject<T>
local InstanceLib = {}
InstanceLib.__index = InstanceLib

---@alias Instances
---| "CameraObject"
---| "LightObject"
---| "TextureSetObject"
---| "PolygonObject"
---| "ImageObject"
---| "FontObject"
---| "WindowObject"
---| "CubeObject"
---| "MeshObject"
---| "CircleObject"

---@param class Instances
function InstanceLib.new(class)
    assert(_ENV.WindowService, "couldn't find a window service")

    local self = setmetatable({}, InstanceLib)
    local window = assert(_ENV.WindowService:GetWindow())

    for _, name in next, _ENV.WindowService.objectTypes do
        if type(class) == "string" and name == class then
            local v, _ = class:gsub("Object", "\0")
            self.object = window["Create" .. tostring(v)]()
        end
    end

    return self
end

return InstanceLib
