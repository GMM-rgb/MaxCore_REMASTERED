local InstanceTyper <const> = require("instance_type")
local AnimatorModule = setmetatable({}, nil)
local GameObjectModule = require("services.sub_modules.game_object")
AnimatorModule.Runtime = EngineCore:LoadService("RunnerService")
---@alias TweenStyles { In: 0, Out: 1, InOut: 2 }
AnimatorModule.TweenStyles = { In = 0, Out = 1, InOut = 2 }
InstanceTyper.SetType(AnimatorModule, "AnimatorUtility")

---@class AnimationInfo
---@field speed number
---@field props table<string>
---@field style TweenStyles

---@type table<integer, fun(u: number): number>
local TweenEasingMethods = {
    [AnimatorModule.TweenStyles.In] = function(u)
        return u * u
    end,
    [AnimatorModule.TweenStyles.Out] = function(u)
        return 1 - (1 - u) * (1 - u)
    end,
    [AnimatorModule.TweenStyles.InOut] = function(u)
        if u < 0.5 then
            return 2 * u * u
        else
            return 1 - ((-2 * u + 2) * (-2 * u + 2)) / 2
        end
    end
}

local function clamp(x, min, max)
    if x < min then return min
    elseif x > max then return max end
    return x
end

---@param start_val number|Vector
---@param end_val number|Vector
---@param elapsed_time number
---@param duration number
---@param ease_fn fun(u: number): number
local function tween_value(start_val, end_val, elapsed_time, duration, ease_fn)
    if duration <= 0 then return end_val end
    local u = clamp(elapsed_time / duration, 0, 1)
    local shaped <const> = ease_fn(u)
    return start_val + (end_val - start_val) * shaped
end

---@param duration number
---@param properties string[]
---@param style TweenStyles
---@param object GameObject
---@return AnimationInfo
function AnimatorModule.AnimationInfo(duration, properties, style, object)
    local info = {}

    for key, _ in next, getmetatable(GameObjectModule.GameObject.new()) --[=[@as { string: any }]=] do
        if table.find(key) and getmetatable(object)[key] ~= nil then table.insert(info["props"], key) end
    end

    if type(duration) == "number" then
        info["speed"] = duration
    end

    if AnimatorModule.TweenStyles[style] then
        info["style"] = style
    end

    return info --- @as AnimationInfo
end

---@param object GameObject
---@return self
function AnimatorModule.Create(object, info)
    local self = setmetatable({}, AnimatorModule)
    self.Instance = assert(object, "no object given")
    self.Info = info
    return self
end

function AnimatorModule:Play()
    local con = self.Runtime.Heartbeat:Connect(function(dt)
        
    end)
end

return AnimatorModule
