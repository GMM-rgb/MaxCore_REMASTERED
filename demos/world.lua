---@alias ChildrenEventDictionary { ["event"]: Event, ["connection"]: EventConnection }
local GraphicService = EngineCore:LoadService("WindowService")
local RuntimeService = EngineCore:LoadService("RunnerService")
local StorageService = EngineCore:LoadService("StorageService")
local SoundService = EngineCore:LoadService("SoundService")
local InputService = EngineCore:LoadService("InputService")
local <const> GameWindow = GraphicService:CreateWindow("my world", 1680, 1080, { renderer = "auto" })
assert(GameWindow, "game window failed to be instanced, insufficent perms!")
assert(RuntimeService:HasNative(), "native runtime scheduler is not available!")
local HalfDimensions = (Vector2.new(GraphicService:GetDisplayResolution()) / 2):Ceil()
GameWindow:SetDimensions(HalfDimensions.x, HalfDimensions.y) -- adjust to the device on the fly.
local ToolbarBorder = EngineCore.PseudoStylesClass.new("border", 150, 150, 150, 3)
local ToolbarRound = EngineCore.PseudoStylesClass.new("corner", 8)
local ShutdownEvent = EngineCore.Event.new("shutdown-program")
local GamePhysicsWorld = assert(GameWindow:CreatePhysicsWorld())
local EffectivePhysics = GamePhysicsWorld:SetAutoQuality(true)
local renderer = GameWindow:GetRenderer() or {}
local wdx, wdy = GameWindow:GetDimensions()
local toolbar_padding = 10

local InventoryLayout = {
    Padding = Vector2.new(toolbar_padding, toolbar_padding),

    -- Button dimensions relative to the toolbar's available content area.
    ButtonScale = 1.0,

    -- Image dimensions relative to the inventory button's available area.
    ImageScale = 0.65,

    -- Image dimension constraints.
    MinImageSize = 16,
    MaxImageSize = 64,
}

InputService:BindAction("escape-fullscreen", "escape", function (_, state, key)
    if key == "escape" and state == "Pressed" then GameWindow:SetFullscreen(false) end
end)

InputService:BindAction("enter-fullscreen", "f11", function (_, state, key)
    if key == "f11" and state == "Pressed" then GameWindow:SetFullscreen(true) end
end)

GameWindow:SetAliasingQuality("2d", GraphicService:GetMaxAliasingQuality())
GameWindow:SetIcon("./resources/app_default.png", { scope = "window" })
EngineCore.ColorPrint("INFO", renderer.description, "NAME:\t" .. renderer.name:upper())
local CambriaFontDataFile = StorageService:GetFile("../fonts/cambria.ttf")
local CambiraFont = GameWindow:LoadFontData(assert(CambriaFontDataFile:Read()))

local SceneLight = GameWindow:CreateLight(10, -10, 10, 0.45, 0.9)
local MainCamera = GameWindow:CreateCamera(2.5 / 2, 0.75, -4, 90, 0.1, 100)

assert(SceneLight, "game light isn't available!")
assert(MainCamera, "main camera wasn't created correctly!")

GameWindow:SetActiveLight(SceneLight)
GameWindow:SetActiveCamera(MainCamera)

local Terrain = GameWindow:CreateMesh()
local BackpackIconId, BackpackWidth, BackpackHeight = GameWindow:LoadImage("./resources/backpack-icon.png")

assert(type(BackpackWidth) == "number", "image failed to load:" .. tostring(BackpackWidth))
assert(type(BackpackHeight) == "number", "image height failed to load")

local TestCube = GameWindow:CreateCube(2.5, 2, -2.5, 0.5)
local TestCubeHull = assert(GameWindow:BindPhysics(TestCube))
local ShapeBox = Vector3.new(TestCube:GetScale()) / 2
TestCubeHull:SetShapeBox(ShapeBox.X, ShapeBox.Y, ShapeBox.Z)
TestCubeHull:SetOrientation(math.rad(45), 2, 2, 0)
TestCubeHull:SetCollidesWith(GraphicService.PhysicsGroups.Default)
TestCube:SetFillMode("solid")

InputService:BindAction("force-cube", "g", function(_, state, _)
    if state == "Pressed" then TestCubeHull:ApplyImpulse(0, 10, 0) end
end)

local PseudoStyles <const> = EngineCore.PseudoStylesClass
local WoodPlankPath = StorageService:GetFile("../resources/textures/wood_planks.png"):GetPath()
local WoodPlanksImageId = assert(GameWindow:LoadImage(WoodPlankPath))
local WoodPlanksImage = GameWindow:CreateImageObject(WoodPlanksImageId)
local TextureStyle = PseudoStyles.new("texture", WoodPlanksImage.ImageId, PseudoStyles.Face.All)
WoodPlanksImage.Visible, TestCube = false, TestCube:ApplyStyle(TextureStyle)

Terrain:SetVertices({
    { 0, 0,  0 }, -- Vertex 1
    { 0, 0, -5 }, -- Vertex 2
    { 5, 0, -5 }, -- Vertex 3
    { 5, 0,  0 }, -- Vertex 4
})

Terrain:SetFaces({
    { 1, 2, 3 },
    { 1, 3, 4 },
})

local TerrainHull = assert(GameWindow:BindPhysics(Terrain))
TerrainHull:SetGroup(GraphicService.PhysicsGroups.Default)

-- Terrain configurations
Terrain:SetFillMode("wireframe")
TerrainHull:SetShapeBox(5, 0.01, 5)
TerrainHull:SetStatic(true)

local CubeConfiguration = {
    { ["size"] = Vector3.new(1, 1, 1) },
    { ["size"] = Vector3.new(2, 1.5, 0.45) }
}

---@param config table<integer, { ["size"]: Vector3 }>
local function spawn_cubes(config)
    for _, CubeData in next, config do
        local CubeSize = CubeData["size"]
        local cube = GameWindow:CreateCube()
        cube:SetPosition(Vector3.new(2.5, 2, 2.5))
        cube:SetScale(CubeSize.x, CubeSize.y, CubeSize.z)
        local hull = assert(GameWindow:BindPhysics(cube), "binding physics failed")
        local random = EngineCore.RandomClass.new(os.time())
        local half = Vector3.new(cube:GetScale()) / 2
        hull:SetShapeBox(half.x, half.y, half.z)
        cube:SetFillMode("solid")
        hull:SetMass(1)

        hull:ApplyTorque(10, 0, 0)

        -- ---@param other PhysicsBody?
        -- hull.Collided:Connect(function(other)
        --     local x, y, z =
        --     random:NextInteger(-1, 1) * 5,
        --     random:NextInteger(-1, 1) * 5,
        --     random:NextInteger(-1, 1) * 5
        --     hull:ApplyForce(x, y, z)
        -- end)

        GameWindow:RenderObject(cube) -- start rendering
    end
end

local ToolbarInterface = GameWindow:CreateRect(0, 0, 200, 100, 210, 210, 210)
ToolbarInterface = ToolbarInterface:ApplyStyle(ToolbarBorder)
ToolbarInterface = ToolbarInterface:ApplyStyle(ToolbarRound)
ToolbarInterface["items"] = {} --- @type RectObject[]

local InventoryButton = GameWindow:CreateRect(0, 0)
InventoryButton = InventoryButton:ApplyStyle(ToolbarBorder)
InventoryButton = InventoryButton:ApplyStyle(ToolbarRound)

local ControlsText = GameWindow:CreateText("W A S D - MOVE, left / right - LOOK", nil, nil, 5)
ControlsText:SetFont(CambiraFont)

local BackpackImage = GameWindow:CreateImageObject(assert(BackpackIconId))

local function update_inventory_button()
    local ToolbarX, ToolbarY = ToolbarInterface:GetPosition()
    local ToolbarSize = ToolbarInterface.Size
    local Padding = InventoryLayout.Padding

    -- Calculate the available content area inside the toolbar.
    local AvailableWidth = math.max(0, ToolbarSize.w - Padding.x * 2)
    local AvailableHeight = math.max(0, ToolbarSize.h - Padding.y * 2)

    -- Allocate the inventory button's dimensions from its parent.
    local ButtonHeight = AvailableHeight * InventoryLayout.ButtonScale
    local ButtonWidth = math.min(AvailableWidth, ButtonHeight)

    InventoryButton.Size.w = ButtonWidth
    InventoryButton.Size.h = ButtonHeight

    InventoryButton:SetPosition(
        Vector2.new(ToolbarX, ToolbarY) + Padding
    )

    -- Calculate the available dimensions for the backpack image.
    local ImageAvailableWidth = ButtonWidth * InventoryLayout.ImageScale
    local ImageAvailableHeight = ButtonHeight * InventoryLayout.ImageScale

    -- Preserve the original image aspect ratio while fitting its allocated area.
    local ImageScale = math.min(
        ImageAvailableWidth / BackpackWidth,
        ImageAvailableHeight / BackpackHeight
    )

    -- Apply the maximum image dimension constraint.
    ImageScale = math.min(
        ImageScale,
        InventoryLayout.MaxImageSize / math.max(BackpackWidth, BackpackHeight)
    )

    local BackpackImageWidth = BackpackWidth * ImageScale
    local BackpackImageHeight = BackpackHeight * ImageScale

    -- Center the backpack image horizontally and vertically inside its button.
    local pos_x, pos_y = InventoryButton:GetPosition()
    local BackpackPosition = Vector2.new(pos_x, pos_y)

    BackpackImage:SetSize(BackpackImageWidth, BackpackImageHeight)

    BackpackImage:SetPosition(
        BackpackPosition + Vector2.new(
            (ButtonWidth - BackpackImageWidth) / 2,
            (ButtonHeight - BackpackImageHeight) / 2
        )
    )
end

---@return nil
local function update_toolbar_position()
    -- Resize the toolbar before calculating its horizontal position.
    ToolbarInterface.Size.w = wdx - 20

    local toolbar_pos_x = (wdx / 2) - (ToolbarInterface.Size.w / 2)
    local toolbar_pos_y = wdy - ToolbarInterface.Size.h - 10

    ToolbarInterface:SetPosition(Vector2.new(toolbar_pos_x, toolbar_pos_y))
    update_inventory_button()
end

local InterfaceConnection, InterfaceJob = RuntimeService.RenderStepped:Connect(function(dt)
    if not GameWindow:IsRunning() then ShutdownEvent:Fire(); return end

    wdx, wdy = GameWindow:GetDimensions()

    local paddingX, paddingY = 15, 15
    local maxAllowedWidth = wdx - (paddingX * 2)

    local baseWidth, baseHeight = GameWindow:MeasureText(ControlsText.Text, { font = CambiraFont })
    local scale = math.min(5, maxAllowedWidth / baseWidth)

    local twidth = baseWidth * scale
    local theight = baseHeight * scale

    local finalX = wdx - twidth - paddingX
    local finalY = paddingY

    ControlsText:SetPosition(Vector2.new(finalX, finalY))

    -- local paddingX, paddingY = 15, 15
    -- local baseWidth, baseHeight = GameWindow:MeasureText(ControlsText.Text, { font = CambiraFont })

    -- print("Window dimensions:", wdx, wdy)
    -- print("Measured text:", baseWidth, baseHeight)
    -- print("Measured text x10:", baseWidth * 10, baseHeight * 10)

    -- ControlsText:SetPosition(Vector2.new(paddingX, paddingY))

    GameWindow:RenderScene2D()
    GameWindow:RenderScene3D()
    update_toolbar_position()
end, { key = "interface-rendering", safe = true, whenRunning = "replace" })

RuntimeService.RenderStepped:Connect(function(dt, wait, join)
    GameWindow:SwapBuffers() GameWindow:ClearCanvas(); InputService:UpdateAll()
    local <const> mem_info = EngineCore.PlatformUtils.get_memory_info()
    -- print("USED MEMORY:\t", mem_info["total_mb"] - mem_info["available_mb"] .. " MB")
end, { key = "main-rendering", whenRunning = "skip", yieldable = true, safe = true })

local MovementConfiguration = {
    ["w"] = Vector3.new(0, 0, 1),
    ["s"] = Vector3.new(0, 0, -1),
    ["a"] = Vector3.new(-1, 0, 0),
    ["d"] = Vector3.new(1, 0, 0)
}

local MOVEMENT_SPEED = 2
local TURN_SPEED = 1.57

local function turn_camera(direction)
    MainCamera:SetRotation(direction.x, direction.y, direction.z)
end

RuntimeService.Stepped:Connect(function(dt, wait)
    local moveDirection = Vector3.new(0, 0, 0)

    for key, vector in pairs(MovementConfiguration) do
        if InputService and InputService:IsKeyDown(key) then
            moveDirection = moveDirection + vector
        end
    end

    GameWindow:StepPhysics(dt)
    -- EngineCore.ColorPrint("DEBUG", TestCubeHull:GetOrientation())
    InputService:SetGlobalInput(GameWindow:IsFocused())
    local currentRotation = Vector3.new(MainCamera:GetRotation())
    local rotationChange = Vector3.new(0, 0, 0)

    if InputService:IsKeyDown("left") then
        rotationChange = rotationChange + Vector3.new(0, TURN_SPEED * dt, 0)
    elseif InputService:IsKeyDown("right") then
        rotationChange = rotationChange - Vector3.new(0, TURN_SPEED * dt, 0)
    end

    local newRotation = currentRotation + rotationChange
    turn_camera(newRotation)

    if moveDirection.Magnitude and moveDirection.Magnitude > 0 then
        moveDirection = moveDirection.Unit
        local yaw = newRotation.y

        local rotatedX = moveDirection.x * math.cos(yaw) - moveDirection.z * math.sin(yaw)
        local rotatedZ = moveDirection.x * math.sin(yaw) + moveDirection.z * math.cos(yaw)
        local worldMove = Vector3.new(rotatedX, moveDirection.y, rotatedZ)

        local scalar = (MOVEMENT_SPEED * dt) --- @as number
        local currentPos = Vector3.new(MainCamera:GetPosition())
        local displacement = Vector3.new(worldMove.x * scalar, worldMove.y * scalar, worldMove.z * scalar)
        local newPosition = currentPos + displacement
        MainCamera:SetPosition(newPosition.x, newPosition.y, newPosition.z)
    end
end, { yieldable = true })

pcall(function(...)
    spawn_cubes(CubeConfiguration)
end)

ShutdownEvent:Connect(function()
    RuntimeService._native:shutdown()
    io:flush(); os.exit(true)
end); RuntimeService:KeepAlive()
