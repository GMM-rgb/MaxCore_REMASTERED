#ifndef MAXCORE_LVECTOR_H
#define MAXCORE_LVECTOR_H

#define ARG_COUNT_(_1, _2, _3, _4, _5, N, ...) N
#define ARG_COUNT(...) ARG_COUNT_(__VA_ARGS__, 5, 4, 3, 2, 1, 0)
#define foo(...) foo_impl(ARG_COUNT(__VA_ARGS__), __VA_ARGS__)

#define VECTOR2_METATABLE "MaxCore.Vector2"
#define VECTOR3_METATABLE "MaxCore.Vector3"
#define REGION3_METATABLE "MaxCore.Region3"
#define CFRAME_METATABLE "CFrame.Data"

#include "lua.h"

/*
** MaxCore vector userdata.
**
** Vector2 uses X and Y.
** Vector3 uses X, Y and Z.
*/
typedef struct MaxCoreVector {
    lua_Number x;
    lua_Number y;
    lua_Number z;
} MaxCoreVector;

typedef struct MaxCoreRegion {
    MaxCoreVector min;
    MaxCoreVector max;
    MaxCoreVector Position;
    MaxCoreVector *Size;
} MaxCoreRegion;

/*
** CFrame userdata.
** Stores position, look direction (forward -Z), right (+X), up (+Y),
** and an optional cyclic rotation CFrame reference.
*/
typedef struct CFrame {
    MaxCoreVector Position;
    MaxCoreVector LookVector;
    MaxCoreVector RightVector;
    MaxCoreVector UpVector;
    MaxCoreVector XVector;
    MaxCoreVector YVector;
    MaxCoreVector ZVector;
    struct CFrame *Rotation;
} CFrame;

/* Register Vector2 and Vector3 into the Lua state. */
LUAMOD_API void Vector_Register(lua_State *L);

#endif
