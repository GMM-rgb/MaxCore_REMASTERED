_ENV.StorageService = EngineCore:LoadService("StorageService")
_G.VscodeSettings = StorageService:GetFile("./.vscode/settings.json")
local result <const>, signal <const> = os.execute("which cmake")
local contents = assert(VscodeSettings:Read())
local time = VscodeSettings:GetModifiedTime()
local format = os.date("%Y-%m-%d %H:%M:%S", time)
print(format, EngineCore.PlatformUtils.get_info().os)


