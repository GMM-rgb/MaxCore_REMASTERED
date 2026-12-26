#include <math.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "lua.h"
#include "lauxlib.h"
#include "lvector.h"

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

/* Vector3 value helpers */

static MaxCoreVector V3_Make(lua_Number x, lua_Number y, lua_Number z) {
    MaxCoreVector v = { x, y, z };
    return v;
}

static MaxCoreVector V3_Add(MaxCoreVector a, MaxCoreVector b) {
    return V3_Make(a.x + b.x, a.y + b.y, a.z + b.z);
}

static MaxCoreVector V3_Sub(MaxCoreVector a, MaxCoreVector b) {
    return V3_Make(a.x - b.x, a.y - b.y, a.z - b.z);
}

static MaxCoreVector V3_Scale(MaxCoreVector v, lua_Number s) {
    return V3_Make(v.x * s, v.y * s, v.z * s);
}

static lua_Number V3_Dot(MaxCoreVector a, MaxCoreVector b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

static MaxCoreVector V3_Cross(MaxCoreVector a, MaxCoreVector b) {
    return V3_Make(
        a.y * b.z - a.z * b.y,
        a.z * b.x - a.x * b.z,
        a.x * b.y - a.y * b.x
    );
}

static lua_Number V3_Len(MaxCoreVector v) {
    return sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
}

static MaxCoreVector V3_Norm(MaxCoreVector v) {
    lua_Number len = V3_Len(v);
    if (len == 0.0) return V3_Make(0, 0, 0);
    return V3_Scale(v, 1.0 / len);
}

static MaxCoreVector V3_Lerp(MaxCoreVector a, MaxCoreVector b, lua_Number alpha) {
    return V3_Add(V3_Scale(a, 1.0 - alpha), V3_Scale(b, alpha));
}

/* Shared arithmetic */

static void Vector_ReadOperand(
    lua_State *L,
    int Index,
    const char *Metatable,
    lua_Number *X,
    lua_Number *Y,
    lua_Number *Z,
    const int useState,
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

    if (useState &&
        (luaL_testudata(L, Index, VECTOR2_METATABLE) ||
         luaL_testudata(L, Index, VECTOR3_METATABLE))) {
        luaL_argerror(L, Index, "incompatible vector dimensions");
    }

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

/* CFrame helpers */

static CFrame *CFrame_Check(lua_State *L, int Index) {
    return (CFrame *)luaL_checkudata(L, Index, CFRAME_METATABLE);
}

static CFrame *CFrame_Test(lua_State *L, int Index) {
    return (CFrame *)luaL_testudata(L, Index, CFRAME_METATABLE);
}

static void CFrame_SyncAxes(CFrame *cf) {
    cf->XVector = cf->RightVector;
    cf->YVector = cf->UpVector;
    cf->ZVector = V3_Scale(cf->LookVector, -1.0);
}

static void CFrame_Orthonormalize(CFrame *cf) {
    MaxCoreVector look = V3_Norm(cf->LookVector);
    if (V3_Len(look) == 0.0) {
        look = V3_Make(0, 0, -1);
    }

    MaxCoreVector world_up = V3_Make(0, 1, 0);
    if (fabs(V3_Dot(look, world_up)) > 0.9999) {
        world_up = V3_Make(0, 0, -1);
    }

    MaxCoreVector right = V3_Norm(V3_Cross(look, world_up));
    MaxCoreVector up = V3_Norm(V3_Cross(right, look));

    cf->LookVector = look;
    cf->RightVector = right;
    cf->UpVector = up;
    CFrame_SyncAxes(cf);
}

static void CFrame_SetFromBasis(CFrame *cf, MaxCoreVector pos, MaxCoreVector right, MaxCoreVector up, MaxCoreVector look) {
    cf->Position = pos;
    cf->RightVector = V3_Norm(right);
    cf->UpVector = V3_Norm(up);
    cf->LookVector = V3_Norm(look);
    cf->Rotation = NULL;
    CFrame_SyncAxes(cf);
}

static CFrame *CFrame_Push(lua_State *L, MaxCoreVector pos, MaxCoreVector right, MaxCoreVector up, MaxCoreVector look, int link_self_rotation) {
    CFrame *cf = (CFrame *)lua_newuserdatauv(L, sizeof(CFrame), 0);
    CFrame_SetFromBasis(cf, pos, right, up, look);
    luaL_setmetatable(L, CFRAME_METATABLE);
    if (link_self_rotation) {
        cf->Rotation = cf;
    }
    return cf;
}

static MaxCoreVector CFrame_PointToWorld(const CFrame *cf, MaxCoreVector p) {
    MaxCoreVector wx = V3_Scale(cf->XVector, p.x);
    MaxCoreVector wy = V3_Scale(cf->YVector, p.y);
    MaxCoreVector wz = V3_Scale(cf->ZVector, p.z);
    return V3_Add(cf->Position, V3_Add(wx, V3_Add(wy, wz)));
}

static MaxCoreVector CFrame_VectorToWorld(const CFrame *cf, MaxCoreVector v) {
    MaxCoreVector wx = V3_Scale(cf->XVector, v.x);
    MaxCoreVector wy = V3_Scale(cf->YVector, v.y);
    MaxCoreVector wz = V3_Scale(cf->ZVector, v.z);
    return V3_Add(wx, V3_Add(wy, wz));
}

static MaxCoreVector CFrame_PointToObject(const CFrame *cf, MaxCoreVector p) {
    MaxCoreVector delta = V3_Sub(p, cf->Position);
    return V3_Make(
        V3_Dot(delta, cf->XVector),
        V3_Dot(delta, cf->YVector),
        V3_Dot(delta, cf->ZVector)
    );
}

static MaxCoreVector CFrame_VectorToObject(const CFrame *cf, MaxCoreVector v) {
    return V3_Make(
        V3_Dot(v, cf->XVector),
        V3_Dot(v, cf->YVector),
        V3_Dot(v, cf->ZVector)
    );
}

static void CFrame_Multiply(const CFrame *a, const CFrame *b, CFrame *out) {
    MaxCoreVector pos = CFrame_PointToWorld(a, b->Position);
    MaxCoreVector right = CFrame_VectorToWorld(a, b->RightVector);
    MaxCoreVector up = CFrame_VectorToWorld(a, b->UpVector);
    MaxCoreVector look = CFrame_VectorToWorld(a, b->LookVector);
    CFrame_SetFromBasis(out, pos, right, up, look);
}

static void CFrame_InverseStruct(const CFrame *cf, CFrame *out) {
    MaxCoreVector inv_right = V3_Make(cf->XVector.x, cf->YVector.x, cf->ZVector.x);
    MaxCoreVector inv_up    = V3_Make(cf->XVector.y, cf->YVector.y, cf->ZVector.y);
    MaxCoreVector inv_back  = V3_Make(cf->XVector.z, cf->YVector.z, cf->ZVector.z);
    MaxCoreVector inv_look  = V3_Scale(inv_back, -1.0);

    CFrame tmp;
    CFrame_SetFromBasis(&tmp, V3_Make(0, 0, 0), inv_right, inv_up, inv_look);
    tmp.Position = CFrame_VectorToWorld(&tmp, V3_Scale(cf->Position, -1.0));
    *out = tmp;
    out->Rotation = NULL;
}

/* Equality */

static int Vector_Eq(lua_State *L) {
    int DimensionsA = 0;
    int DimensionsB = 0;

    MaxCoreVector *A = Vector_Test(L, 1, &DimensionsA);
    MaxCoreVector *B = Vector_Test(L, 2, &DimensionsB);

    if (A && lua_type(L, 2) == LUA_TNUMBER) {
        lua_Number Scalar = lua_tonumber(L, 2);

        lua_pushboolean(L,
            A->x == Scalar &&
            A->y == Scalar &&
            (DimensionsA == 2 || A->z == Scalar)
        );
        return 1;
    }

    if (B && lua_type(L, 1) == LUA_TNUMBER) {
        lua_Number Scalar = lua_tonumber(L, 1);

        lua_pushboolean(L,
            B->x == Scalar &&
            B->y == Scalar &&
            (DimensionsB == 2 || B->z == Scalar)
        );
        return 1;
    }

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

/* CFrame methods & metamethods */

static int CFrame_Inverse(lua_State *L) {
    CFrame *cf = CFrame_Check(L, 1);
    CFrame inv;
    CFrame_InverseStruct(cf, &inv);
    CFrame_Push(L, inv.Position, inv.RightVector, inv.UpVector, inv.LookVector, 0);
    return 1;
}

static int CFrame_ToWorldSpace(lua_State *L) {
    CFrame *a = CFrame_Check(L, 1);
    CFrame *b = CFrame_Check(L, 2);
    CFrame out;
    CFrame_Multiply(a, b, &out);
    CFrame_Push(L, out.Position, out.RightVector, out.UpVector, out.LookVector, 0);
    return 1;
}

static int CFrame_ToObjectSpace(lua_State *L) {
    CFrame *a = CFrame_Check(L, 1);
    CFrame *b = CFrame_Check(L, 2);
    CFrame inv_a, out;
    CFrame_InverseStruct(a, &inv_a);
    CFrame_Multiply(&inv_a, b, &out);
    CFrame_Push(L, out.Position, out.RightVector, out.UpVector, out.LookVector, 0);
    return 1;
}

static int CFrame_PointToWorldSpace(lua_State *L) {
    CFrame *cf = CFrame_Check(L, 1);
    MaxCoreVector *pt = Vector_Check(L, 2, VECTOR3_METATABLE);
    MaxCoreVector res = CFrame_PointToWorld(cf, *pt);
    Vector_Push(L, VECTOR3_METATABLE, res.x, res.y, res.z);
    return 1;
}

static int CFrame_PointToObjectSpace(lua_State *L) {
    CFrame *cf = CFrame_Check(L, 1);
    MaxCoreVector *pt = Vector_Check(L, 2, VECTOR3_METATABLE);
    MaxCoreVector res = CFrame_PointToObject(cf, *pt);
    Vector_Push(L, VECTOR3_METATABLE, res.x, res.y, res.z);
    return 1;
}

static int CFrame_VectorToWorldSpace(lua_State *L) {
    CFrame *cf = CFrame_Check(L, 1);
    MaxCoreVector *v = Vector_Check(L, 2, VECTOR3_METATABLE);
    MaxCoreVector res = CFrame_VectorToWorld(cf, *v);
    Vector_Push(L, VECTOR3_METATABLE, res.x, res.y, res.z);
    return 1;
}

static int CFrame_VectorToObjectSpace(lua_State *L) {
    CFrame *cf = CFrame_Check(L, 1);
    MaxCoreVector *v = Vector_Check(L, 2, VECTOR3_METATABLE);
    MaxCoreVector res = CFrame_VectorToObject(cf, *v);
    Vector_Push(L, VECTOR3_METATABLE, res.x, res.y, res.z);
    return 1;
}

static int CFrame_Lerp(lua_State *L) {
    CFrame *a = CFrame_Check(L, 1);
    CFrame *b = CFrame_Check(L, 2);
    lua_Number alpha = luaL_checknumber(L, 3);

    MaxCoreVector pos = V3_Lerp(a->Position, b->Position, alpha);
    MaxCoreVector right = V3_Norm(V3_Lerp(a->RightVector, b->RightVector, alpha));
    MaxCoreVector up = V3_Norm(V3_Lerp(a->UpVector, b->UpVector, alpha));
    MaxCoreVector look = V3_Norm(V3_Lerp(a->LookVector, b->LookVector, alpha));

    CFrame out;
    CFrame_SetFromBasis(&out, pos, right, up, look);
    CFrame_Orthonormalize(&out);
    CFrame_Push(L, out.Position, out.RightVector, out.UpVector, out.LookVector, 0);
    return 1;
}

static int CFrame_Add(lua_State *L) {
    CFrame *cf = CFrame_Check(L, 1);
    MaxCoreVector *v = Vector_Check(L, 2, VECTOR3_METATABLE);
    MaxCoreVector pos = V3_Add(cf->Position, *v);
    CFrame_Push(L, pos, cf->RightVector, cf->UpVector, cf->LookVector, 0);
    return 1;
}

static int CFrame_Sub(lua_State *L) {
    CFrame *cf = CFrame_Check(L, 1);
    MaxCoreVector *v = Vector_Check(L, 2, VECTOR3_METATABLE);
    MaxCoreVector pos = V3_Sub(cf->Position, *v);
    CFrame_Push(L, pos, cf->RightVector, cf->UpVector, cf->LookVector, 0);
    return 1;
}

static int CFrame_Mul(lua_State *L) {
    CFrame *cf_a = CFrame_Test(L, 1);
    if (cf_a) {
        CFrame *cf_b = CFrame_Test(L, 2);
        if (cf_b) {
            CFrame out;
            CFrame_Multiply(cf_a, cf_b, &out);
            CFrame_Push(L, out.Position, out.RightVector, out.UpVector, out.LookVector, 0);
            return 1;
        }
        MaxCoreVector *v = Vector_Test(L, 2, NULL);
        if (v) {
            MaxCoreVector pt = CFrame_PointToWorld(cf_a, *v);
            Vector_Push(L, VECTOR3_METATABLE, pt.x, pt.y, pt.z);
            return 1;
        }
    }
    return luaL_error(L, "invalid operands for CFrame multiplication");
}

static int CFrame_Eq(lua_State *L) {
    CFrame *a = CFrame_Test(L, 1);
    CFrame *b = CFrame_Test(L, 2);
    if (!a || !b) {
        lua_pushboolean(L, 0);
        return 1;
    }

    int eq =
        a->Position.x == b->Position.x && a->Position.y == b->Position.y && a->Position.z == b->Position.z &&
        a->LookVector.x == b->LookVector.x && a->LookVector.y == b->LookVector.y && a->LookVector.z == b->LookVector.z &&
        a->RightVector.x == b->RightVector.x && a->RightVector.y == b->RightVector.y && a->RightVector.z == b->RightVector.z &&
        a->UpVector.x == b->UpVector.x && a->UpVector.y == b->UpVector.y && a->UpVector.z == b->UpVector.z;

    lua_pushboolean(L, eq);
    return 1;
}

static const char *Vector_ToString(MaxCoreVector *V, const char *M, unsigned int Dimensions);

static int CFrame_ToString(lua_State *L) {
    CFrame *cf = CFrame_Check(L, 1);
    char pos_buf[128];
    char buf[384];

    snprintf(pos_buf, sizeof(pos_buf), "%s", Vector_ToString(&cf->Position, VECTOR3_METATABLE, 3));
    snprintf(buf, sizeof(buf), "CFrame(%s, %s)", pos_buf, Vector_ToString(&cf->LookVector, VECTOR3_METATABLE, 3));
    lua_pushstring(L, buf);
    return 1;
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

    if (strcmp(K, "Min") == 0 || strcmp(K, "min") == 0) {
        Vector_Push(L, VECTOR3_METATABLE, R->min.x, R->min.y, R->min.z);
        return 1;
    }

    if (strcmp(K, "Max") == 0 || strcmp(K, "max") == 0) {
        Vector_Push(L, VECTOR3_METATABLE, R->max.x, R->max.y, R->max.z);
        return 1;
    }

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

    if (strcmp(K, "ExpandGrid") == 0) {
        lua_pushcfunction(L, Region_ExpandGrid);
        return 1;
    }

    return MaxCore_IndexMetatable(L, 1, K);
}

static int CFrame_Index(lua_State *L) {
    CFrame *cf = CFrame_Check(L, 1);
    const char *key = luaL_checkstring(L, 2);

    if (strcmp(key, "Position") == 0 || strcmp(key, "p") == 0) {
        Vector_Push(L, VECTOR3_METATABLE, cf->Position.x, cf->Position.y, cf->Position.z);
        return 1;
    }
    if (strcmp(key, "LookVector") == 0 || strcmp(key, "lookVector") == 0) {
        Vector_Push(L, VECTOR3_METATABLE, cf->LookVector.x, cf->LookVector.y, cf->LookVector.z);
        return 1;
    }
    if (strcmp(key, "RightVector") == 0 || strcmp(key, "rightVector") == 0) {
        Vector_Push(L, VECTOR3_METATABLE, cf->RightVector.x, cf->RightVector.y, cf->RightVector.z);
        return 1;
    }
    if (strcmp(key, "UpVector") == 0 || strcmp(key, "upVector") == 0) {
        Vector_Push(L, VECTOR3_METATABLE, cf->UpVector.x, cf->UpVector.y, cf->UpVector.z);
        return 1;
    }
    if (strcmp(key, "XVector") == 0) {
        Vector_Push(L, VECTOR3_METATABLE, cf->XVector.x, cf->XVector.y, cf->XVector.z);
        return 1;
    }
    if (strcmp(key, "YVector") == 0) {
        Vector_Push(L, VECTOR3_METATABLE, cf->YVector.x, cf->YVector.y, cf->YVector.z);
        return 1;
    }
    if (strcmp(key, "ZVector") == 0) {
        Vector_Push(L, VECTOR3_METATABLE, cf->ZVector.x, cf->ZVector.y, cf->ZVector.z);
        return 1;
    }
    if (strcmp(key, "X") == 0 || strcmp(key, "x") == 0) { lua_pushnumber(L, cf->Position.x); return 1; }
    if (strcmp(key, "Y") == 0 || strcmp(key, "y") == 0) { lua_pushnumber(L, cf->Position.y); return 1; }
    if (strcmp(key, "Z") == 0 || strcmp(key, "z") == 0) { lua_pushnumber(L, cf->Position.z); return 1; }

    if (strcmp(key, "Rotation") == 0) {
        CFrame *rot = cf->Rotation ? cf->Rotation : cf;
        CFrame_Push(L, V3_Make(0, 0, 0), rot->RightVector, rot->UpVector, rot->LookVector, 0);
        return 1;
    }

    if (strcmp(key, "Inverse") == 0) { lua_pushcfunction(L, CFrame_Inverse); return 1; }
    if (strcmp(key, "ToWorldSpace") == 0) { lua_pushcfunction(L, CFrame_ToWorldSpace); return 1; }
    if (strcmp(key, "ToObjectSpace") == 0) { lua_pushcfunction(L, CFrame_ToObjectSpace); return 1; }
    if (strcmp(key, "PointToWorldSpace") == 0) { lua_pushcfunction(L, CFrame_PointToWorldSpace); return 1; }
    if (strcmp(key, "PointToObjectSpace") == 0) { lua_pushcfunction(L, CFrame_PointToObjectSpace); return 1; }
    if (strcmp(key, "VectorToWorldSpace") == 0) { lua_pushcfunction(L, CFrame_VectorToWorldSpace); return 1; }
    if (strcmp(key, "VectorToObjectSpace") == 0) { lua_pushcfunction(L, CFrame_VectorToObjectSpace); return 1; }
    if (strcmp(key, "Lerp") == 0) { lua_pushcfunction(L, CFrame_Lerp); return 1; }

    return MaxCore_IndexMetatable(L, 1, key);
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

static int CFrame_NewIndex(lua_State *L) {
    CFrame *cf = CFrame_Check(L, 1);
    const char *key = luaL_checkstring(L, 2);

    if (strcmp(key, "Position") == 0 || strcmp(key, "p") == 0) {
        cf->Position = *Vector_Check(L, 3, VECTOR3_METATABLE);
        return 0;
    }
    if (strcmp(key, "LookVector") == 0 || strcmp(key, "lookVector") == 0) {
        cf->LookVector = *Vector_Check(L, 3, VECTOR3_METATABLE);
        CFrame_Orthonormalize(cf);
        return 0;
    }
    if (strcmp(key, "RightVector") == 0 || strcmp(key, "rightVector") == 0) {
        cf->RightVector = *Vector_Check(L, 3, VECTOR3_METATABLE);
        cf->UpVector = V3_Norm(V3_Cross(cf->RightVector, cf->LookVector));
        cf->LookVector = V3_Norm(V3_Cross(cf->UpVector, cf->RightVector));
        CFrame_SyncAxes(cf);
        return 0;
    }
    if (strcmp(key, "UpVector") == 0 || strcmp(key, "upVector") == 0) {
        cf->UpVector = *Vector_Check(L, 3, VECTOR3_METATABLE);
        cf->RightVector = V3_Norm(V3_Cross(cf->LookVector, cf->UpVector));
        cf->LookVector = V3_Norm(V3_Cross(cf->UpVector, cf->RightVector));
        CFrame_SyncAxes(cf);
        return 0;
    }
    if (strcmp(key, "XVector") == 0) {
        cf->RightVector = *Vector_Check(L, 3, VECTOR3_METATABLE);
        cf->UpVector = V3_Norm(V3_Cross(cf->RightVector, cf->LookVector));
        cf->LookVector = V3_Norm(V3_Cross(cf->UpVector, cf->RightVector));
        CFrame_SyncAxes(cf);
        return 0;
    }
    if (strcmp(key, "YVector") == 0) {
        cf->UpVector = *Vector_Check(L, 3, VECTOR3_METATABLE);
        cf->RightVector = V3_Norm(V3_Cross(cf->LookVector, cf->UpVector));
        cf->LookVector = V3_Norm(V3_Cross(cf->UpVector, cf->RightVector));
        CFrame_SyncAxes(cf);
        return 0;
    }
    if (strcmp(key, "ZVector") == 0) {
        cf->LookVector = V3_Scale(*Vector_Check(L, 3, VECTOR3_METATABLE), -1.0);
        CFrame_Orthonormalize(cf);
        return 0;
    }
    if (strcmp(key, "X") == 0 || strcmp(key, "x") == 0) {
        cf->Position.x = luaL_checknumber(L, 3);
        return 0;
    }
    if (strcmp(key, "Y") == 0 || strcmp(key, "y") == 0) {
        cf->Position.y = luaL_checknumber(L, 3);
        return 0;
    }
    if (strcmp(key, "Z") == 0 || strcmp(key, "z") == 0) {
        cf->Position.z = luaL_checknumber(L, 3);
        return 0;
    }
    if (strcmp(key, "Rotation") == 0) {
        CFrame *rot = CFrame_Check(L, 3);
        cf->RightVector = rot->RightVector;
        cf->UpVector = rot->UpVector;
        cf->LookVector = rot->LookVector;
        cf->Rotation = (rot == cf) ? cf : rot;
        CFrame_SyncAxes(cf);
        return 0;
    }

    return luaL_error(L, "CFrame has no writable property '%s'", key);
}

/* String conversion */

static const char *Vector_ToString(MaxCoreVector *V, const char *M, unsigned int Dimensions) {
    static char buf[128];
    snprintf(buf, sizeof(buf),
        Dimensions >= 3 ? "Vector%u(%g, %g, %g)" : "Vector%u(%g, %g)",
        Dimensions, (double)V->x, (double)V->y, (double)V->z);
    return buf;
}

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
    const char *strmin = Vector_ToString(&R->min, VECTOR3_METATABLE, 3U);
    const char *strmax = Vector_ToString(&R->max, VECTOR3_METATABLE, 3U);
    char buf[384];
    snprintf(buf, sizeof(buf), "Region3(%s, %s)", strmin, strmax);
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

static int CFrame_New(lua_State *L) {
    int nargs = lua_gettop(L);

    if (nargs == 0) {
        CFrame *cf = CFrame_Push(L, V3_Make(0, 0, 0), V3_Make(1, 0, 0), V3_Make(0, 1, 0), V3_Make(0, 0, -1), 0);
        cf->Rotation = cf;
        return 1;
    }

    MaxCoreVector *pos = (MaxCoreVector *)luaL_testudata(L, 1, VECTOR3_METATABLE);
    if (pos) {
        MaxCoreVector *look_target = (nargs >= 2) ? (MaxCoreVector *)luaL_testudata(L, 2, VECTOR3_METATABLE) : NULL;
        CFrame out;
        if (look_target) {
            MaxCoreVector dir = V3_Sub(*look_target, *pos);
            if (V3_Len(dir) == 0.0) {
                dir = V3_Make(0, 0, -1);
            }
            CFrame_SetFromBasis(&out, *pos, V3_Make(1, 0, 0), V3_Make(0, 1, 0), dir);
            CFrame_Orthonormalize(&out);
        } else {
            CFrame_SetFromBasis(&out, *pos, V3_Make(1, 0, 0), V3_Make(0, 1, 0), V3_Make(0, 0, -1));
        }
        CFrame *cf = CFrame_Push(L, out.Position, out.RightVector, out.UpVector, out.LookVector, 0);
        cf->Rotation = cf;
        return 1;
    }

    if (nargs >= 6) {
        lua_Number x = luaL_checknumber(L, 1);
        lua_Number y = luaL_checknumber(L, 2);
        lua_Number z = luaL_checknumber(L, 3);
        lua_Number lx = luaL_checknumber(L, 4);
        lua_Number ly = luaL_checknumber(L, 5);
        lua_Number lz = luaL_checknumber(L, 6);

        CFrame out;
        CFrame_SetFromBasis(&out, V3_Make(x, y, z), V3_Make(1, 0, 0), V3_Make(0, 1, 0), V3_Make(lx, ly, lz));
        CFrame_Orthonormalize(&out);
        CFrame *cf = CFrame_Push(L, out.Position, out.RightVector, out.UpVector, out.LookVector, 0);
        cf->Rotation = cf;
        return 1;
    }

    lua_Number x = luaL_checknumber(L, 1);
    lua_Number y = (nargs >= 2) ? luaL_checknumber(L, 2) : 0;
    lua_Number z = (nargs >= 3) ? luaL_checknumber(L, 3) : 0;

    CFrame *cf = CFrame_Push(L, V3_Make(x, y, z), V3_Make(1, 0, 0), V3_Make(0, 1, 0), V3_Make(0, 0, -1), 0);
    cf->Rotation = cf;
    return 1;
}

static int CFrame_LookAt(lua_State *L) {
    MaxCoreVector *eye = Vector_Check(L, 1, VECTOR3_METATABLE);
    MaxCoreVector *target = Vector_Check(L, 2, VECTOR3_METATABLE);
    MaxCoreVector up_ref = (lua_gettop(L) >= 3)
        ? *Vector_Check(L, 3, VECTOR3_METATABLE)
        : V3_Make(0, 1, 0);

    MaxCoreVector look = V3_Norm(V3_Sub(*target, *eye));
    if (V3_Len(look) == 0.0) {
        look = V3_Make(0, 0, -1);
    }
    if (fabs(V3_Dot(look, V3_Norm(up_ref))) > 0.9999) {
        up_ref = V3_Make(0, 0, -1);
    }

    MaxCoreVector right = V3_Norm(V3_Cross(look, up_ref));
    MaxCoreVector up = V3_Norm(V3_Cross(right, look));

    CFrame *cf = CFrame_Push(L, *eye, right, up, look, 0);
    cf->Rotation = cf;
    return 1;
}

static int CFrame_Angles(lua_State *L) {
    lua_Number rx = luaL_checknumber(L, 1);
    lua_Number ry = luaL_checknumber(L, 2);
    lua_Number rz = luaL_checknumber(L, 3);

    lua_Number cx = cos(rx), sx = sin(rx);
    lua_Number cy = cos(ry), sy = sin(ry);
    lua_Number cz = cos(rz), sz = sin(rz);

    MaxCoreVector right = V3_Make(
        cy * cz,
        cy * sz,
        -sy
    );
    MaxCoreVector up = V3_Make(
        sx * sy * cz - cx * sz,
        sx * sy * sz + cx * cz,
        sx * cy
    );
    MaxCoreVector look = V3_Make(
        -(cx * sy * cz + sx * sz),
        -(cx * sy * sz - sx * cz),
        -(cx * cy)
    );

    CFrame *cf = CFrame_Push(L, V3_Make(0, 0, 0), right, up, look, 0);
    cf->Rotation = cf;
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
    if (Add) lua_pushcfunction(L, Add); else lua_pushnil(L); lua_setfield(L, -2, "__add");
    if (Sub) lua_pushcfunction(L, Sub); else lua_pushnil(L); lua_setfield(L, -2, "__sub");
    if (Mult) lua_pushcfunction(L, Mult); else lua_pushnil(L); lua_setfield(L, -2, "__mul");
    if (Div) lua_pushcfunction(L, Div); else lua_pushnil(L); lua_setfield(L, -2, "__div");
    if (Unm) lua_pushcfunction(L, Unm); else lua_pushnil(L); lua_setfield(L, -2, "__unm");
    if (Eq) lua_pushcfunction(L, Eq); else lua_pushnil(L); lua_setfield(L, -2, "__eq");

    lua_pushstring(L, Metatable);
    lua_pushinteger(L, (lua_Integer)Dimensions);
    lua_pushcclosure(L, ToString, 2);
    lua_setfield(L, -2, "__tostring");

    lua_pop(L, 1);
}

static void CFrame_Register(lua_State *L) {
    luaL_newmetatable(L, CFRAME_METATABLE);

    lua_pushstring(L, CFRAME_METATABLE); lua_setfield(L, -2, "__max_type");
    lua_pushcfunction(L, CFrame_Index); lua_setfield(L, -2, "__index");
    lua_pushcfunction(L, CFrame_NewIndex); lua_setfield(L, -2, "__newindex");
    lua_pushcfunction(L, CFrame_Add); lua_setfield(L, -2, "__add");
    lua_pushcfunction(L, CFrame_Sub); lua_setfield(L, -2, "__sub");
    lua_pushcfunction(L, CFrame_Mul); lua_setfield(L, -2, "__mul");
    lua_pushcfunction(L, CFrame_Eq); lua_setfield(L, -2, "__eq");
    lua_pushcfunction(L, CFrame_ToString); lua_setfield(L, -2, "__tostring");

    lua_pop(L, 1);

    lua_newtable(L);
    lua_pushcfunction(L, CFrame_New); lua_setfield(L, -2, "new");
    lua_pushcfunction(L, CFrame_LookAt); lua_setfield(L, -2, "lookAt");
    lua_pushcfunction(L, CFrame_Angles); lua_setfield(L, -2, "Angles");
    lua_pushcfunction(L, CFrame_Angles); lua_setfield(L, -2, "fromEulerAnglesXYZ");
    lua_setglobal(L, "CFrame");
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

    luaL_newmetatable(L, REGION3_METATABLE);
    lua_pushstring(L, REGION3_METATABLE); lua_setfield(L, -2, "__max_type");
    lua_pushcfunction(L, Region3_Index); lua_setfield(L, -2, "__index");
    lua_pushcfunction(L, Region3_NewIndex); lua_setfield(L, -2, "__newindex");
    lua_pushcfunction(L, Region3_ToString); lua_setfield(L, -2, "__tostring");
    lua_pop(L, 1);

    CFrame_Register(L);
}
