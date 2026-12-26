
---@meta

---@generic T
---@param t T[]
---@param start_even? boolean
---@return fun(tbl: T[], i: integer): integer, T iterator
---@return T[] state
---@return integer initial_index
function kpairs(t, start_even) end

---@type MaxCore
_G.EngineCore = dofile("max_core.lua")

---Options accepted by `os.native_execute`.
---@class NativeExecuteOptions
---@field wait? boolean Wait for completion. Defaults to `true`.
---@field cwd? string Working directory for the new process. Supported on Windows and on macOS/glibc-based POSIX builds that provide the required spawn working-directory API.
---@field inherit_stdio? boolean Inherit the caller's standard input/output/error handles. Defaults to `false` on Windows and `true` on POSIX.
---@field detached? boolean Start in a separate process group. On Windows this also detaches the process from the parent's console; on POSIX it creates a new process group, not a new login session.
---@field return_pid? boolean With `wait = false`, return the new process ID instead of `true`.
---@field window? "hidden"|"inherit"|"normal"|"minimized"|"maximized"|"new_console" Windows only. Startup window/console behavior. Defaults to `"hidden"`.
---@field priority? "idle"|"below_normal"|"normal"|"above_normal"|"high" Windows only. Requested process priority class; defaults to `"normal"`.

---Launch a native process directly, without invoking a command shell.
---
---The command is a command-line string. Quote paths and arguments containing spaces.
---On POSIX, the command is tokenized into argv; shell expansion, pipes, redirection,
---globbing, and environment-variable expansion are not performed.
---
---Legacy form: `os.native_execute(command, false)` launches asynchronously.
---@param command string Executable and its arguments as a command-line string.
---@param options? NativeExecuteOptions|boolean Options table, or a legacy boolean controlling `wait`.
---@return integer|boolean|nil result Exit code when waiting; `true` when launched asynchronously; or PID when `return_pid = true`.
---@return integer? os_error On failure, the numeric operating-system error code.
function os.native_execute(command, options) end

---Reverses an array in-place.
---@generic T
---@param t T[] The array to be reversed.
---@return T[] # The same array table, reversed.
function table.reverse(t) end

---Finds an element in the table and returns the index.
---@nodiscard
---@generic T
---@param t T[]
---@param v any
---@return integer
function table.find(t, v) end

---Execute a command using the legacy system command interface.
---Deprecated: use `os.native_execute()` instead for configurable native process execution.
---@deprecated Use os.native_execute() instead.
---@param command? string Command to execute using the system command interface.
---@return boolean|integer|nil success Exit status or success indicator, depending on the platform and Lua implementation.
function os.execute(command) end

---@param str string
---@param delimiter? string
---@return string[]
function string.split(str, delimiter) end

---@type string
_G.VERSION = string.char(0)

---@alias ProgramTarget string|integer
---@class monitorlib
---@field get_args fun(target: ProgramTarget): table
---@field is_alive fun(target: integer): boolean
_G.monitor = {}

---@class CFrameData
---@field private __index self
---Properties
---@field Position Vector3
---@field LookVector Vector3
---@field RightVector Vector3
---@field UpVector Vector3
---@field XVector Vector3
---@field YVector Vector3
---@field ZVector Vector3
---@field X Vector3
---@field Y Vector3
---@field Z Vector3
---@field x Vector3
---@field y Vector3
---@field z Vector3
---@field Rotation self
---Methods
---@field Inverse fun(self: self): self
---@field ToWorldSpace fun(self: self, other: self): self
---@field ToObjectSpace fun(self: self, other: self): self
---@field PointToWorldSpace fun(self: self, point: Vector3): self
---@field PointToObjectSpace fun(self: self, point: Vector3): self
---@field VectorToWorldSpace fun(self: self, target: Vector3): self
---@field VectorToObjectSpace fun(self: self, target: Vector3): self
---@field Lerp fun(self: self, target: self, alpha: number): self

---@class CFrame
---@field new fun(center: Vector3?, look: Vector3?): CFrameData
---@field new fun(x: number?, y: number?, z: number?, lx: number?, ly: number?, lz: number?): CFrameData
---@field new fun(x: number?, y: number?, z: number?): CFrameData
_G.CFrame = {}

----------------------------------------------------------------
-- Vector (Generic Base)
----------------------------------------------------------------

---@class Vector<T>
---@field Magnitude number
---@field Unit T
---@field Dot fun(self: T, other: T): number
---@field Cross fun(self: T, other: T): number|T
---@field Ceil fun(self: T): T, ok: boolean
---@field Floor fun(self: T): T, ok: boolean
---@field IsUniform fun(self: T, scalar: number): boolean

----------------------------------------------------------------
-- Vector2
----------------------------------------------------------------

---@class Vector2 : Vector<Vector2>
---@field X number
---@field Y number
---@field x number
---@field y number
---@operator add(Vector2|number): Vector2
---@operator sub(Vector2|number): Vector2
---@operator div(Vector2|number): Vector2
---@operator mul(Vector2|number): Vector2
---@operator unm: Vector2

---@class vtwlib
---@field new fun(x: number, y: number): Vector2

---@type vtwlib
Vector2 = {
    new = function(x, y) end
}

----------------------------------------------------------------
-- Vector3
----------------------------------------------------------------

---@class Vector3 : Vector<Vector3>
---@field X number
---@field Y number
---@field Z number
---@field x number
---@field y number
---@field z number
-- -@field Cross fun(self: Vector3, other: Vector3): Vector3
---@operator add(Vector3|number): Vector3
---@operator sub(Vector3|number): Vector3
---@operator div(Vector3|number): Vector3
---@operator mul(Vector3|number): Vector3
---@operator unm: Vector3

---@class vthlib
---@field new fun(x: number, y: number, z: number): Vector3

---@type vthlib
Vector3 = {
    new = function(x, y, z) end
}
