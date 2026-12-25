#include <math.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "lua.h"
#include "lauxlib.h"
#include "lvector.h"

#define VECTOR2_METATABLE "MaxCore.Vector2"
#define VECTOR3_METATABLE "MaxCore.Vector3"
#define REGION3_METATABLE "MaxCore.Region3"

typedef enum VectorOperation {
    VECTOR_ADD = 0,
    VECTOR_SUB = 1,
    VECTOR_MULT = 2,
    VECTOR_DIV = 3,
} VectorOperation;

/* Internal helpers */

static MaxCoreVector *Vector_Check(lua_State *L, int Index, const char *Metatable) {
    return (MaxCoreVector *)luaL_checkudata(L, Index, Metatable);
}

static MaxCoreVector *Vector_Test(lua_State *L, int Index, int *Dimensions) {
    MaxCoreVector *V = (MaxCoreVector *)luaL_testudata(L, Index, VECTOR2_METATABLE);

    if (V) {
        if (Dimensions) *Dimensions = 2;
        return V;
    }

    V = (MaxCoreVector *)luaL_testudata(L, Index, VECTOR3_METATABLE);

    if (V) {
        if (Dimensions) *Dimensions = 3;
        return V;
    }

    if (Dimensions) *Dimensions = 0;
    return NULL;
}

static MaxCoreVector *Vector_Push(lua_State *L, const char *Metatable, lua_Number X, lua_Number Y, lua_Number Z) {
    MaxCoreVector *Result = (MaxCoreVector *)lua_newuserdatauv(L, sizeof(MaxCoreVector), 0);
    Result->x = X;
    Result->y = Y;
    Result->z = Z;
    luaL_setmetatable(L, Metatable);
    return Result;
}

static MaxCoreRegion *Region_Push(lua_State *L, MaxCoreVector min, MaxCoreVector max, MaxCoreVector *Size, MaxCoreVector Position) {
    MaxCoreRegion *R = (MaxCoreRegion *)lua_newuserdatauv(L, sizeof(MaxCoreRegion), 0);
    R->min = min;
    R->max = max;
    R->Position = Position;
    R->Size = Size;
    luaL_setmetatable(L, REGION3_METATABLE);
    return R;
}

static int MaxCore_IndexMetatable(lua_State *L, int ObjIndex, const char *Key) {
    if (luaL_getmetafield(L, ObjIndex, Key) == LUA_TNIL) {
        lua_pushnil(L);
    }
    return 1;
}

/* Shared arithmetic */

static void Vector_ReadOperand(
    lua_State *L,
    int Index,
    const char *Metatable,
    lua_Number *X,
    lua_Number *Y,
    lua_Number *Z,
    const int useState, /* Everything after only used when this is OFF. */
    lua_Number Scaler,
    MaxCoreVector *V
) {
    V = useState ? (MaxCoreVector *)luaL_testudata(L, Index, Metatable) : V;

    if (V) {
        *X = V->x;
        *Y = V->y;
        *Z = V->z;
        return;
    }

    /* Reject vectors with incompatible dimensions. */
    if (useState &&
        (luaL_testudata(L, Index, VECTOR2_METATABLE) ||
         luaL_testudata(L, Index, VECTOR3_METATABLE))) {
        luaL_argerror(L, Index, "incompatible vector dimensions");
    }

    /* A standalone number is broadcast to every component. */
    lua_Number Scalar = useState ? luaL_checknumber(L, Index) : Scaler;

    *X = Scalar;
    *Y = Scalar;
    *Z = Scalar;
}

static MaxCoreVector *Vector_Operate_Wrapper(
    lua_State *L,
    VectorOperation Operation,
    const char *M,
    int Dimensions,
    double AX,
    double AY,
    double AZ,
    double BX,
    double BY,
    double BZ
) {
    lua_Number X = 0, Y = 0, Z = 0;

    switch (Operation) {
        case VECTOR_ADD:
            X = AX + BX;
            Y = AY + BY;
            if (Dimensions == 3) Z = AZ + BZ;
            break;

        case VECTOR_SUB:
            X = AX - BX;
            Y = AY - BY;
            if (Dimensions == 3) Z = AZ - BZ;
            break;

        case VECTOR_MULT:
            X = AX * BX;
            Y = AY * BY;
            if (Dimensions == 3) Z = AZ * BZ;
            break;

        case VECTOR_DIV:
            X = AX / BX;
            Y = AY / BY;
            if (Dimensions == 3) Z = AZ / BZ;
            break;

        default:
            luaL_error(L, "unknown vector operation");
            return NULL;
    }

    return Vector_Push(L, M, X, Y, Z);
}

static int Vector_Operate(
    lua_State *L,
    const char *Metatable,
    VectorOperation Operation,
    int Dimensions
) {
    lua_Number AX = 0, AY = 0, AZ = 0;
    lua_Number BX = 0, BY = 0, BZ = 0;

    Vector_ReadOperand(L, 1, Metatable, &AX, &AY, &AZ, 1, 0, NULL);
    Vector_ReadOperand(L, 2, Metatable, &BX, &BY, &BZ, 1, 0, NULL);

    Vector_Operate_Wrapper(L, Operation, Metatable, Dimensions, AX, AY, AZ, BX, BY, BZ);
    return 1;
}

static int Vector2_Add(lua_State *L) { return Vector_Operate(L, VECTOR2_METATABLE, VECTOR_ADD, 2); }
static int Vector2_Sub(lua_State *L) { return Vector_Operate(L, VECTOR2_METATABLE, VECTOR_SUB, 2); }
static int Vector2_Mult(lua_State *L) { return Vector_Operate(L, VECTOR2_METATABLE, VECTOR_MULT, 2); }
static int Vector2_Div(lua_State *L) { return Vector_Operate(L, VECTOR2_METATABLE, VECTOR_DIV, 2); }
static int Vector3_Add(lua_State *L) { return Vector_Operate(L, VECTOR3_METATABLE, VECTOR_ADD, 3); }
static int Vector3_Sub(lua_State *L) { return Vector_Operate(L, VECTOR3_METATABLE, VECTOR_SUB, 3); }
static int Vector3_Mult(lua_State *L) { return Vector_Operate(L, VECTOR3_METATABLE, VECTOR_MULT, 3); }
static int Vector3_Div(lua_State *L) { return Vector_Operate(L, VECTOR3_METATABLE, VECTOR_DIV, 3); }

/* Unary negation */

static int Vector2_Unm(lua_State *L) {
    MaxCoreVector *A = Vector_Check(L, 1, VECTOR2_METATABLE);
    Vector_Push(L, VECTOR2_METATABLE, -A->x, -A->y, 0);
    return 1;
}

static int Vector3_Unm(lua_State *L) {
    MaxCoreVector *A = Vector_Check(L, 1, VECTOR3_METATABLE);
    Vector_Push(L, VECTOR3_METATABLE, -A->x, -A->y, -A->z);
    return 1;
}

/* Equality */

static int Vector_Eq(lua_State *L) {
    int DimensionsA = 0;
    int DimensionsB = 0;

    MaxCoreVector *A = Vector_Test(L, 1, &DimensionsA);
    MaxCoreVector *B = Vector_Test(L, 2, &DimensionsB);

    /* Vector compared against a number. */
    if (A && lua_type(L, 2) == LUA_TNUMBER) {
        lua_Number Scalar = lua_tonumber(L, 2);

        lua_pushboolean(L,
            A->x == Scalar &&
            A->y == Scalar &&
            (DimensionsA == 2 || A->z == Scalar)
        );
        return 1;
    }

    /* Number compared against a vector. */
    if (B && lua_type(L, 1) == LUA_TNUMBER) {
        lua_Number Scalar = lua_tonumber(L, 1);

        lua_pushboolean(L,
            B->x == Scalar &&
            B->y == Scalar &&
            (DimensionsB == 2 || B->z == Scalar)
        );
        return 1;
    }

    /* Reject invalid operands and incompatible vector dimensions. */
    if (!A || !B || DimensionsA != DimensionsB) {
        lua_pushboolean(L, 0);
        return 1;
    }

    int Equal = A->x == B->x && A->y == B->y;

    if (DimensionsA == 3)
        Equal = Equal && A->z == B->z;

    lua_pushboolean(L, Equal);
    return 1;
}

/* Explicit scalar comparison */

static int Vector2_IsUniform(lua_State *L) {
    MaxCoreVector *V = Vector_Check(L, 1, VECTOR2_METATABLE);
    lua_Number Scalar = luaL_checknumber(L, 2);

    lua_pushboolean(L, V->x == Scalar && V->y == Scalar);
    return 1;
}

static int Vector3_IsUniform(lua_State *L) {
    MaxCoreVector *V = Vector_Check(L, 1, VECTOR3_METATABLE);
    lua_Number Scalar = luaL_checknumber(L, 2);

    lua_pushboolean(L, V->x == Scalar && V->y == Scalar && V->z == Scalar);
    return 1;
}

/* Magnitude and Unit */

static lua_Number Vector2_Magnitude(MaxCoreVector *V) { return sqrt(V->x * V->x + V->y * V->y); }
static lua_Number Vector3_Magnitude(MaxCoreVector *V) { return sqrt(V->x * V->x + V->y * V->y + V->z * V->z); }

static int Vector2_Unit(lua_State *L) {
    MaxCoreVector *V = Vector_Check(L, 1, VECTOR2_METATABLE);
    lua_Number Magnitude = Vector2_Magnitude(V);
    if (Magnitude == 0) Vector_Push(L, VECTOR2_METATABLE, 0, 0, 0);
    else Vector_Push(L, VECTOR2_METATABLE, V->x / Magnitude, V->y / Magnitude, 0);
    return 1;
}

static int Vector3_Unit(lua_State *L) {
    MaxCoreVector *V = Vector_Check(L, 1, VECTOR3_METATABLE);
    lua_Number Magnitude = Vector3_Magnitude(V);
    if (Magnitude == 0) Vector_Push(L, VECTOR3_METATABLE, 0, 0, 0);
    else Vector_Push(L, VECTOR3_METATABLE, V->x / Magnitude, V->y / Magnitude, V->z / Magnitude);
    return 1;
}

/* Dot product */

static int Vector2_Dot(lua_State *L) {
    MaxCoreVector *A = Vector_Check(L, 1, VECTOR2_METATABLE);
    MaxCoreVector *B = Vector_Check(L, 2, VECTOR2_METATABLE);
    lua_pushnumber(L, A->x * B->x + A->y * B->y);
    return 1;
}

static int Vector3_Dot(lua_State *L) {
    MaxCoreVector *A = Vector_Check(L, 1, VECTOR3_METATABLE);
    MaxCoreVector *B = Vector_Check(L, 2, VECTOR3_METATABLE);
    lua_pushnumber(L, A->x * B->x + A->y * B->y + A->z * B->z);
    return 1;
}

/* Cross product */

static int Vector_Cross(lua_State *L) {
    int DimensionsA = 0;
    int DimensionsB = 0;

    MaxCoreVector *A = Vector_Test(L, 1, &DimensionsA);
    MaxCoreVector *B = Vector_Test(L, 2, &DimensionsB);

    if (!A) return luaL_argerror(L, 1, "expected Vector2 or Vector3");
    if (!B) return luaL_argerror(L, 2, "expected Vector2 or Vector3");

    if (DimensionsA != DimensionsB)
        return luaL_argerror(L, 2, "incompatible vector dimensions");

    if (DimensionsA == 2) {
        lua_pushnumber(L, A->x * B->y - A->y * B->x);
        return 1;
    }

    Vector_Push(
        L,
        VECTOR3_METATABLE,
        A->y * B->z - A->z * B->y,
        A->z * B->x - A->x * B->z,
        A->x * B->y - A->y * B->x
    );

    return 1;
}

/* Math modification */

typedef lua_Number (*VectorMathFunction)(lua_Number);

static lua_Number Vector_CeilNumber(lua_Number Value) {
    return (lua_Number)ceil((double)Value);
}

static lua_Number Vector_FloorNumber(lua_Number Value) {
    return (lua_Number)floor((double)Value);
}

static MaxCoreRegion *Region_ExpandGrid_Internal(lua_State *L, unsigned int resolution) {
    if (resolution == 0) {
        luaL_error(L, "resolution must be a positive number");
    }

    MaxCoreRegion *self = (MaxCoreRegion *)luaL_checkudata(L, 1, REGION3_METATABLE);
    MaxCoreVector center = self->Position;

    MaxCoreVector *half = Vector_Operate_Wrapper(
        L, VECTOR_MULT, VECTOR3_METATABLE, 3,
        self->Size ? self->Size->x : 0,
        self->Size ? self->Size->y : 0,
        self->Size ? self->Size->z : 0,
        0.5, 0.5, 0.5
    );

    MaxCoreVector *nmin = Vector_Push(
        L, VECTOR3_METATABLE,
        floor((center.x - half->x) / resolution) * resolution,
        floor((center.y - half->y) / resolution) * resolution,
        floor((center.z - half->z) / resolution) * resolution
    );

    MaxCoreVector *nmax = Vector_Push(
        L, VECTOR3_METATABLE,
        ceil((center.x + half->x) / resolution) * resolution,
        ceil((center.y + half->y) / resolution) * resolution,
        ceil((center.z + half->z) / resolution) * resolution
    );

    return Region_Push(L, *nmin, *nmax, self->Size, self->Position);
}

static int Region_ExpandGrid(lua_State *L) {
    unsigned int resolution = (unsigned int)luaL_checkinteger(L, 2);
    if (resolution == 0) return luaL_argerror(L, 2, "resolution must be a positive number");
    Region_ExpandGrid_Internal(L, resolution);
    return 1;
}

static int Vector_ApplyMath(lua_State *L, VectorMathFunction Operation) {
    int Dimensions = 0;
    MaxCoreVector *V = Vector_Test(L, 1, &Dimensions);

    if (!V)
        return luaL_argerror(L, 1, "expected Vector2 or Vector3");

    Vector_Push(
        L,
        Dimensions == 2 ? VECTOR2_METATABLE : VECTOR3_METATABLE,
        Operation(V->x),
        Operation(V->y),
        Dimensions == 3 ? Operation(V->z) : 0
    );

    lua_pushboolean(L, 1);
    return 2;
}

static int Vector_Ceil(lua_State *L) {
    return Vector_ApplyMath(L, Vector_CeilNumber);
}

static int Vector_Floor(lua_State *L) {
    return Vector_ApplyMath(L, Vector_FloorNumber);
}

/* Property access */

static int Vector2_Index(lua_State *L) {
    MaxCoreVector *V = Vector_Check(L, 1, VECTOR2_METATABLE);
    const char *Key = luaL_checkstring(L, 2);

    if (strcmp(Key, "X") == 0 || strcmp(Key, "x") == 0) { lua_pushnumber(L, V->x); return 1; }
    if (strcmp(Key, "Y") == 0 || strcmp(Key, "y") == 0) { lua_pushnumber(L, V->y); return 1; }
    if (strcmp(Key, "Magnitude") == 0) { lua_pushnumber(L, Vector2_Magnitude(V)); return 1; }
    if (strcmp(Key, "Unit") == 0) return Vector2_Unit(L);
    if (strcmp(Key, "Dot") == 0) { lua_pushcfunction(L, Vector2_Dot); return 1; }
    if (strcmp(Key, "Cross") == 0) { lua_pushcfunction(L, Vector_Cross); return 1; }
    if (strcmp(Key, "Ceil") == 0) { lua_pushcfunction(L, Vector_Ceil); return 1; }
    if (strcmp(Key, "Floor") == 0) { lua_pushcfunction(L, Vector_Floor); return 1; }
    if (strcmp(Key, "IsUniform") == 0) { lua_pushcfunction(L, Vector2_IsUniform); return 1; }

    return MaxCore_IndexMetatable(L, 1, Key);
}

static int Vector3_Index(lua_State *L) {
    MaxCoreVector *V = Vector_Check(L, 1, VECTOR3_METATABLE);
    const char *Key = luaL_checkstring(L, 2);

    if (strcmp(Key, "X") == 0 || strcmp(Key, "x") == 0) { lua_pushnumber(L, V->x); return 1; }
    if (strcmp(Key, "Y") == 0 || strcmp(Key, "y") == 0) { lua_pushnumber(L, V->y); return 1; }
    if (strcmp(Key, "Z") == 0 || strcmp(Key, "z") == 0) { lua_pushnumber(L, V->z); return 1; }
    if (strcmp(Key, "Magnitude") == 0) { lua_pushnumber(L, Vector3_Magnitude(V)); return 1; }
    if (strcmp(Key, "Unit") == 0) return Vector3_Unit(L);
    if (strcmp(Key, "Dot") == 0) { lua_pushcfunction(L, Vector3_Dot); return 1; }
    if (strcmp(Key, "Cross") == 0) { lua_pushcfunction(L, Vector_Cross); return 1; }
    if (strcmp(Key, "Ceil") == 0) { lua_pushcfunction(L, Vector_Ceil); return 1; }
    if (strcmp(Key, "Floor") == 0) { lua_pushcfunction(L, Vector_Floor); return 1; }
    if (strcmp(Key, "IsUniform") == 0) { lua_pushcfunction(L, Vector3_IsUniform); return 1; }

    return MaxCore_IndexMetatable(L, 1, Key);
}

static int Region3_Index(lua_State *L) {
    MaxCoreRegion *R = (MaxCoreRegion *)luaL_checkudata(L, 1, REGION3_METATABLE);
    const char *K = luaL_checkstring(L, 2);

    /* Bounds */
    if (strcmp(K, "Min") == 0 || strcmp(K, "min") == 0) {
        Vector_Push(L, VECTOR3_METATABLE, R->min.x, R->min.y, R->min.z);
        return 1;
    }

    if (strcmp(K, "Max") == 0 || strcmp(K, "max") == 0) {
        Vector_Push(L, VECTOR3_METATABLE, R->max.x, R->max.y, R->max.z);
        return 1;
    }

    /* Center and dimensions */
    if (strcmp(K, "Position") == 0) {
        Vector_Push(L, VECTOR3_METATABLE, R->Position.x, R->Position.y, R->Position.z);
        return 1;
    }

    if (strcmp(K, "Size") == 0) {
        if (!R->Size) {
            lua_pushnil(L);
            return 1;
        }

        Vector_Push(L, VECTOR3_METATABLE, R->Size->x, R->Size->y, R->Size->z);
        return 1;
    }

    /* Methods */
    if (strcmp(K, "ExpandGrid") == 0) {
        lua_pushcfunction(L, Region_ExpandGrid);
        return 1;
    }

    return MaxCore_IndexMetatable(L, 1, K);
}

/* Mutable component assignment */

static int Vector2_NewIndex(lua_State *L) {
    MaxCoreVector *V = Vector_Check(L, 1, VECTOR2_METATABLE);
    const char *Key = luaL_checkstring(L, 2);

    if (strcmp(Key, "X") == 0 || strcmp(Key, "x") == 0) V->x = luaL_checknumber(L, 3);
    else if (strcmp(Key, "Y") == 0 || strcmp(Key, "y") == 0) V->y = luaL_checknumber(L, 3);
    else return luaL_error(L, "Vector2 has no writable property '%s'", Key);

    return 0;
}

static int Vector3_NewIndex(lua_State *L) {
    MaxCoreVector *V = Vector_Check(L, 1, VECTOR3_METATABLE);
    const char *Key = luaL_checkstring(L, 2);

    if (strcmp(Key, "X") == 0 || strcmp(Key, "x") == 0) V->x = luaL_checknumber(L, 3);
    else if (strcmp(Key, "Y") == 0 || strcmp(Key, "y") == 0) V->y = luaL_checknumber(L, 3);
    else if (strcmp(Key, "Z") == 0 || strcmp(Key, "z") == 0) V->z = luaL_checknumber(L, 3);
    else return luaL_error(L, "Vector3 has no writable property '%s'", Key);

    return 0;
}

static int Region3_NewIndex(lua_State *L) {
    MaxCoreRegion *R = (MaxCoreRegion *)luaL_checkudata(L, 1, REGION3_METATABLE);
    const char *K = luaL_checkstring(L, 2);

    luaL_checkudata(L, 3, VECTOR3_METATABLE);

    if (strcmp(K, "min") == 0) R->min = *Vector_Check(L, 3, VECTOR3_METATABLE);
    else if (strcmp(K, "max") == 0) R->max = *Vector_Check(L, 3, VECTOR3_METATABLE);
    else if (strcmp(K, "Position") == 0) R->Position = *Vector_Check(L, 3, VECTOR3_METATABLE);
    else if (strcmp(K, "Size") == 0) R->Size = Vector_Check(L, 3, VECTOR3_METATABLE);

    return 0;
}

/* String conversion */

static const char *Vector_ToString(MaxCoreVector *V, const char *M, unsigned int Dimensions) {
    static char buf[128];
    snprintf(buf, sizeof(buf),
        Dimensions >= 3 ? "Vector%u(%g, %g, %g)" : "Vector%u(%g, %g)",
        Dimensions, (double)V->x, (double)V->y, (double)V->z);
    return buf;
}

// static int Vector2_ToString(lua_State *L) {
//     const char *metatable = VECTOR2_METATABLE;
//     MaxCoreVector *V = Vector_Check(L, 1, metatable);
//     lua_pushstring(L, Vector_ToString(V, metatable, 2));
//     return 1;
// }

// static int Vector3_ToString(lua_State *L) {
//     const char *metatable = VECTOR3_METATABLE;
//     MaxCoreVector *V = Vector_Check(L, 1, metatable);
//     lua_pushstring(L, Vector_ToString(V, metatable, 3));
//     return 1;
// }

static int Vector_LuaToString(lua_State *L) {
    const char *metatable = lua_tostring(L, lua_upvalueindex(1));
    unsigned int dimensions = (unsigned int)lua_tointeger(L, lua_upvalueindex(2));

    MaxCoreVector *V = Vector_Check(L, 1, metatable);
    const char *S = Vector_ToString(V, metatable, dimensions);
    lua_pushstring(L, S);
    return 1;
}

static int Region3_ToString(lua_State *L) {
    MaxCoreRegion *R = (MaxCoreRegion *)luaL_checkudata(L, 1U, REGION3_METATABLE);
    const char *strmin = Vector_ToString(&R->min, VECTOR3_METATABLE, 3U), *strmax = Vector_ToString(&R->max, VECTOR3_METATABLE, 3U);
    char buf[128] = "\0"; snprintf(buf, sizeof(buf), "Region3(%s, %s)", strmin, strmax);
    lua_pushstring(L, buf);
    return 1;
}

/* Constructors */

static int Vector2_New(lua_State *L) {
    lua_Number X = luaL_checknumber(L, 1);
    lua_Number Y = luaL_checknumber(L, 2);
    Vector_Push(L, VECTOR2_METATABLE, X, Y, 0);
    return 1;
}

static int Vector3_New(lua_State *L) {
    lua_Number X = luaL_checknumber(L, 1);
    lua_Number Y = luaL_checknumber(L, 2);
    lua_Number Z = luaL_checknumber(L, 3);
    Vector_Push(L, VECTOR3_METATABLE, X, Y, Z);
    return 1;
}

static int Region3_New(lua_State *L) {
    MaxCoreVector *min = Vector_Check(L, 1, VECTOR3_METATABLE);
    MaxCoreVector *max = Vector_Check(L, 2, VECTOR3_METATABLE);

    MaxCoreVector *center = Vector_Push(
        L, VECTOR3_METATABLE,
        (min->x + max->x) * 0.5,
        (min->y + max->y) * 0.5,
        (min->z + max->z) * 0.5
    );

    MaxCoreVector *size = Vector_Push(
        L, VECTOR3_METATABLE,
        max->x - min->x,
        max->y - min->y,
        max->z - min->z
    );

    Region_Push(L, *min, *max, size, *center);
    return 1;
}

/* Registration */

static void Vector_RegisterMetatable(
    lua_State *L,
    const char *Metatable,
    unsigned int Dimensions,
    lua_CFunction Index,
    lua_CFunction NewIndex,
    lua_CFunction Add,
    lua_CFunction Mult,
    lua_CFunction Div,
    lua_CFunction Sub,
    lua_CFunction Unm,
    lua_CFunction Eq,
    lua_CFunction ToString
) {
    luaL_newmetatable(L, Metatable);

    lua_pushstring(L, Metatable); lua_setfield(L, -2, "__max_type");
    lua_pushcfunction(L, Index); lua_setfield(L, -2, "__index");
    lua_pushcfunction(L, NewIndex); lua_setfield(L, -2, "__newindex");
    lua_pushcfunction(L, Add); lua_setfield(L, -2, "__add");
    lua_pushcfunction(L, Sub); lua_setfield(L, -2, "__sub");
    lua_pushcfunction(L, Mult); lua_setfield(L, -2, "__mul");
    lua_pushcfunction(L, Div); lua_setfield(L, -2, "__div");
    lua_pushcfunction(L, Unm); lua_setfield(L, -2, "__unm");
    lua_pushcfunction(L, Eq); lua_setfield(L, -2, "__eq");

    lua_pushstring(L, Metatable);
    lua_pushinteger(L, (lua_Integer)Dimensions);
    lua_pushcclosure(L, ToString, 2);
    lua_setfield(L, -2, "__tostring");

    lua_pop(L, 1);
}

static void Vector_ShareEquality(lua_State *L) {
    luaL_getmetatable(L, VECTOR2_METATABLE);
    lua_getfield(L, -1, "__eq");
    luaL_getmetatable(L, VECTOR3_METATABLE);

    lua_pushvalue(L, -2);
    lua_setfield(L, -2, "__eq");

    lua_pop(L, 3);
}

static void Vector_RegisterLibrary(lua_State *L, const char *Name, lua_CFunction Constructor) {
    lua_newtable(L);
    lua_pushcfunction(L, Constructor);
    lua_setfield(L, -2, "new");
    lua_setglobal(L, Name);
}

/* Public registration */

LUAMOD_API void Vector_Register(lua_State *L) {
    Vector_RegisterMetatable(L, VECTOR2_METATABLE, 2, Vector2_Index, Vector2_NewIndex, Vector2_Add, Vector2_Mult, Vector2_Div, Vector2_Sub, Vector2_Unm, Vector_Eq, Vector_LuaToString);
    Vector_RegisterMetatable(L, VECTOR3_METATABLE, 3, Vector3_Index, Vector3_NewIndex, Vector3_Add, Vector3_Mult, Vector3_Div, Vector3_Sub, Vector3_Unm, Vector_Eq, Vector_LuaToString);

    Vector_ShareEquality(L);

    Vector_RegisterLibrary(L, "Vector2", Vector2_New);
    Vector_RegisterLibrary(L, "Vector3", Vector3_New);
    Vector_RegisterLibrary(L, "Region3", Region3_New);
}
