#pragma once
// Engine-wide Quake 2 definitions.
//
// The engine works internally in the rerelease (game API 2023) types, taken from
// q2repro's headers vendored in q2/shared. Legacy game3 DLLs are adapted to these by
// game3_proxy.cpp, the same way q2repro does it.

// system headers first, so the extern "C" block below doesn't wrap C++ overloads
#include <ctype.h>
#include <inttypes.h>
#include <limits.h>
#include <math.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <unistd.h>

// USE_NEW_GAME_API=1 (makes both old and new game3 layouts available to the proxy), USE_PROTOCOL_EXTENSIONS=0 and
// USE_LITTLE_ENDIAN=1 come from CMakeLists.txt so the C files see them too.

// engine-owned cvar_t; its prefix matches the cvar_t both game ABIs read
#define CVAR
#define CVAR_ARCHIVE (1u << 0)
#define CVAR_USERINFO (1u << 1)
#define CVAR_SERVERINFO (1u << 2)
#define CVAR_NOSET (1u << 3)
#define CVAR_LATCH (1u << 4)
typedef uint32_t cvar_flags_t;
typedef struct cvar_s {
    char *name;
    char *string;
    char *latched_string;
    cvar_flags_t flags;
    int32_t modified_count;
    float value;
    struct cvar_s *next;
    int integer;
    // engine-private
    char *default_string;
} cvar_t;

#ifdef __cplusplus
extern "C" {
#endif
#include "shared/shared.h"
#include "shared/game.h"
#include "shared/game3_shared.h"
#include "common/game3_convert.h"
#ifdef __cplusplus
}
// shared.h's min/max macros would break the C++ standard library
#undef min
#undef max
#undef SWAP  // clashes with godot-cpp's SWAP
template <class A, class B> constexpr auto max(A a, B b) { return a > b ? a : b; }
template <class A, class B> constexpr auto min(A a, B b) { return a < b ? a : b; }
#endif

// collision layers used by PhysWorld: bits 7-13 are unused by (rerelease) contents
#define LAYER_EDICT BIT(12)    // every linked solid edict body
#define LAYER_TRIGGER BIT(13)  // SOLID_TRIGGER edict bodies
#define WORLD_LAYER_MASK (~0x3f80u)

static inline void SetPlaneType(cplane_t *p) {
    if (p->normal[0] == 1.0f) p->type = PLANE_X;
    else if (p->normal[1] == 1.0f) p->type = PLANE_Y;
    else if (p->normal[2] == 1.0f) p->type = PLANE_Z;
    else p->type = PLANE_NON_AXIAL;
}
static inline void SetPlaneSignbits(cplane_t *p) {
    int bits = 0;
    for (int j = 0; j < 3; j++) if (p->normal[j] < 0) bits |= 1 << j;
    p->signbits = (byte)bits;
}

// usercmd_ext_t (common/game3_convert.h) holds the usercmd fields the rerelease
// dropped but vanilla game3 code reads (upmove magnitude for swim/fly speed,
// impulse, lightlevel for monster sight). Sent next to every usercmd_t.
typedef struct {
    usercmd_t cmd;
    usercmd_ext_t ext;
} q2cmd_t;

// entity_state_t.solid packing (q2repro msg.h)
#define PACKED_BSP 31
static inline int Q2_PackSolid16(const vec3_t mins, const vec3_t maxs) {
    int x = (int)(maxs[0] / 8), zd = (int)(-mins[2] / 8), zu = (int)((maxs[2] + 32) / 8);
    x = Q_clip(x, 1, 31); zd = Q_clip(zd, 1, 31); zu = Q_clip(zu, 1, 63);
    return (zu << 10) | (zd << 5) | x;
}
static inline uint32_t Q2_PackSolid32(const vec3_t mins, const vec3_t maxs) {
    int x = Q_clip((int)maxs[0], 1, 255), y = Q_clip((int)maxs[1], 1, 255);
    int zd = Q_clip_uint8((int)-mins[2]), zu = Q_clip_uint8((int)maxs[2] + 32);
    return (uint32_t)x | ((uint32_t)y << 8) | ((uint32_t)zd << 16) | ((uint32_t)zu << 24);
}
static inline void Q2_UnpackSolid(uint32_t solid, bool solid32, vec3_t mins, vec3_t maxs) {
    if (solid32) {
        int x = solid & 255, y = (solid >> 8) & 255, zd = (solid >> 16) & 255, zu = (int)((solid >> 24) & 255) - 32;
        VectorSet(mins, (float)-x, (float)-y, (float)-zd);
        VectorSet(maxs, (float)x, (float)y, (float)zu);
    } else {
        int x = 8 * (solid & 31), zd = 8 * ((solid >> 5) & 31), zu = 8 * ((solid >> 10) & 63) - 32;
        VectorSet(mins, (float)-x, (float)-x, (float)-zd);
        VectorSet(maxs, (float)x, (float)x, (float)zu);
    }
}
