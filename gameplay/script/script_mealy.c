/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

#include "script_mealy.h"

#include "core/file.h"
#include "core/mealy_tick.h"
#include "core/trench_schema_gen.h"
#include "s7.h"
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The s7 frontend over TrenchWorld. Handles are packed straight into the c_object's value
   pointer -- no heap allocation per wrapper and nothing to free when one is collected. Field
   names are interned once at open, so a read or write matches a column by symbol pointer
   equality, never by strcmp. The instance itself is recovered from a rootlet c-pointer binding,
   so every trampoline finds its own world with zero process-global state. */

/* One kind's columns: the generated metadata, an interned symbol per field, and the kind a
   HANDLE-typed field points at (resolved once at open, not per access). */
typedef struct MealyKindSchema {
    const TrenchFieldMeta *fields;
    uint32_t count;
    s7_pointer *syms;
    uint32_t *handle_target;
} MealyKindSchema;

typedef struct MealyExtEntry {
    uint32_t kind_id;
    const TrenchTableVTable *vt;
    void *table;
    s7_pointer kindSym;
    MealyKindSchema schema;
} MealyExtEntry;

struct TrenchScriptMealy {
    s7_scheme *sc;
    TrenchWorld *world;
    /* Optional skinless canvas for HUD/menu layout and pointer queries; NULL until bound. */
    TrenchCanvas *canvas;
    /* Non-NULL only while a Stratum 2 body handler runs: set! is then row-isolated. */
    TrenchRowCtx *active_ctx;
    /* Instance-scoped error state: a caught raise sets this, and the caller that began the
       work reads it back. */
    bool raised;
    s7_int handleTag;
    /* The environment game scripts define into and callbacks resolve against; a sublet of the
       rootlet, swapped wholesale on a successful reload. */
    s7_pointer gameEnv;
    s7_int gameEnvLoc;
    /* One protection holding every cached symbol and procedure, for the interpreter's life. */
    s7_int cacheLoc;
    /* Separate protection holding interned kind and field symbols for synced extension tables. */
    s7_int extCacheLoc;
    s7_pointer errorSym;
    s7_pointer instanceSym;   /* *trench-mealy-instance* */
    s7_pointer onBodyTickSym; /* on-body-tick */
    s7_pointer parentSym;     /* parent */
    s7_pointer bodySym;
    s7_pointer renderableSym;
    s7_pointer isoActorSym;
    s7_pointer invokeProc; /* trench-invoke */
    s7_pointer loadProc;   /* trench-load */
    s7_pointer readProc;   /* trench-read */
    s7_pointer evalProc;   /* trench-eval */
    MealyKindSchema bodySchema;
    MealyKindSchema renderableSchema;
    MealyKindSchema isoActorSchema;
    MealyExtEntry ext[TRENCH_MAX_EXT_TABLES];
    uint32_t extCount;
};

/* ---- instance recovery ---------------------------------------------------------------------- */
/* The instance pointer lives in the rootlet as a c-pointer, so a trampoline holding only the
   interpreter recovers its own TrenchScriptMealy -- two worlds, two interpreters, no globals. */
static TrenchScriptMealy *MealyOf(s7_scheme *sc)
{
    s7_pointer p = s7_let_ref(sc, s7_rootlet(sc), s7_make_symbol(sc, "*trench-mealy-instance*"));
    if (s7_is_c_pointer(p))
        return (TrenchScriptMealy *)s7_c_pointer(p);
    return NULL;
}

static s7_pointer NoInstance(s7_scheme *sc)
{
    return s7_error(sc, s7_make_symbol(sc, "trench-error"),
                    s7_list(sc, 1, s7_make_string(sc, "no TrenchScriptMealy instance is bound to this interpreter")));
}

static s7_pointer MealyError(s7_scheme *sc, TrenchScriptMealy *sm, const char *msg)
{
    return s7_error(sc, sm->errorSym, s7_list(sc, 1, s7_make_string(sc, msg)));
}

/* ---- packed handles ------------------------------------------------------------------------- */
/* On a 64-bit target the whole [kind:8 | handle:32] pair fits the value pointer with zero bit
   truncation. On a 32-bit target it packs as [kind:8 | gen:12 | slot:12]; kind in 1..255 keeps
   the packed value non-null. */
#if UINTPTR_MAX >= UINT64_MAX
typedef char trench_uintptr_must_be_64bit[(sizeof(uintptr_t) >= 8) ? 1 : -1];
static void *PackHandle(uint32_t kind, uint32_t handle)
{
    return (void *)(uintptr_t)(((uint64_t)(kind & 0xFFu) << 32) | (uint64_t)handle);
}
#else
static void *PackHandle(uint32_t kind, uint32_t handle)
{
    uint32_t v = ((kind & 0xFFu) << 24) |
                 ((trench_handle_gen(handle) & 0x0FFFu) << 12) |
                 (trench_handle_slot(handle) & 0x0FFFu);
    return (void *)(uintptr_t)v;
}
#endif

static bool UnpackHandle(s7_pointer p, s7_int tag, uint32_t *kind, uint32_t *handle)
{
    if (!s7_is_c_object(p) || s7_c_object_type(p) != tag)
        return false;
    uint64_t v = (uint64_t)(uintptr_t)s7_c_object_value(p);
#if UINTPTR_MAX >= UINT64_MAX
    *kind = (uint32_t)((v >> 32) & 0xFFu);
    *handle = (uint32_t)(v & UINT64_C(0xFFFFFFFF));
#else
    uint32_t v32 = (uint32_t)v;
    *kind = (v32 >> 24) & 0xFFu;
    *handle = trench_handle_pack((uint16_t)((v32 >> 12) & 0x0FFFu), v32 & 0x0FFFu);
#endif
    return *kind != 0u;
}

static s7_pointer MakeHandle(s7_scheme *sc, TrenchScriptMealy *sm, uint32_t kind, uint32_t handle)
{
    if (handle == TRENCH_HANDLE_NIL || kind == 0u || kind > 255u)
        return s7_f(sc);
#if UINTPTR_MAX < UINT64_MAX
    if (trench_handle_slot(handle) > 0x0FFFu)
        return s7_f(sc);
#endif
    /* The default c_type free is a no-op: the value is a packed handle, not a heap pointer. */
    return s7_make_c_object(sc, sm->handleTag, PackHandle(kind, handle));
}

static const MealyExtEntry *ExtEntryOf(const TrenchScriptMealy *sm, uint32_t kind)
{
    if (!sm || kind < 4u)
        return NULL;
    for (uint32_t i = 0u; i < sm->extCount; ++i)
        if (sm->ext[i].kind_id == kind)
            return &sm->ext[i];
    return NULL;
}

static const char *KindName(const TrenchScriptMealy *sm, uint32_t kind)
{
    switch (kind)
    {
        case TRENCH_BODY_KIND_ID: return "body";
        case TRENCH_RENDERABLE_KIND_ID: return "renderable";
        case TRENCH_ISO_ACTOR_KIND_ID: return "iso_actor";
        default:
        {
            const MealyExtEntry *ext = ExtEntryOf(sm, kind);
            return (ext && ext->vt && ext->vt->name) ? ext->vt->name : "unknown";
        }
    }
}

static bool HandleAlive(const TrenchScriptMealy *sm, uint32_t kind, uint32_t handle)
{
    const TrenchWorld *w = sm->world;
    switch (kind)
    {
        case TRENCH_BODY_KIND_ID: return trench_body_alive(&w->bodies, handle);
        case TRENCH_RENDERABLE_KIND_ID: return trench_renderable_alive(&w->renderables, handle);
        case TRENCH_ISO_ACTOR_KIND_ID: return trench_iso_actor_alive(&w->iso_actors, handle);
        default:
        {
            const MealyExtEntry *ext = ExtEntryOf(sm, kind);
            return (ext && ext->vt && ext->vt->alive && ext->table) ? ext->vt->alive(ext->table, handle) : false;
        }
    }
}

static void *TableOf(TrenchScriptMealy *sm, uint32_t kind)
{
    TrenchWorld *w = sm->world;
    switch (kind)
    {
        case TRENCH_BODY_KIND_ID: return &w->bodies;
        case TRENCH_RENDERABLE_KIND_ID: return &w->renderables;
        case TRENCH_ISO_ACTOR_KIND_ID: return &w->iso_actors;
        default:
        {
            const MealyExtEntry *ext = ExtEntryOf(sm, kind);
            return ext ? ext->table : NULL;
        }
    }
}

static const MealyKindSchema *SchemaOf(TrenchScriptMealy *sm, uint32_t kind)
{
    switch (kind)
    {
        case TRENCH_BODY_KIND_ID: return &sm->bodySchema;
        case TRENCH_RENDERABLE_KIND_ID: return &sm->renderableSchema;
        case TRENCH_ISO_ACTOR_KIND_ID: return &sm->isoActorSchema;
        default:
        {
            const MealyExtEntry *ext = ExtEntryOf(sm, kind);
            return ext ? &ext->schema : NULL;
        }
    }
}

/* ---- interned field lookup ------------------------------------------------------------------ */
static uint32_t KindFromNameIn(const MealyExtEntry *ext, uint32_t ext_count, const char *name)
{
    if (!name)
        return 0u;
    if (strcmp(name, "body") == 0)
        return TRENCH_BODY_KIND_ID;
    if (strcmp(name, "renderable") == 0)
        return TRENCH_RENDERABLE_KIND_ID;
    if (strcmp(name, "iso_actor") == 0)
        return TRENCH_ISO_ACTOR_KIND_ID;
    if (ext)
    {
        for (uint32_t i = 0u; i < ext_count; ++i)
            if (ext[i].vt && ext[i].vt->name && strcmp(ext[i].vt->name, name) == 0)
                return ext[i].kind_id;
    }
    return 0u;
}

static void FreeSchema(MealyKindSchema *ks)
{
    free(ks->syms);
    free(ks->handle_target);
    ks->syms = NULL;
    ks->handle_target = NULL;
    ks->fields = NULL;
    ks->count = 0u;
}

static bool InitSchema(s7_scheme *sc, const MealyExtEntry *ext, uint32_t ext_count,
                       MealyKindSchema *ks, const TrenchFieldMeta *fields, uint32_t count)
{
    ks->fields = fields;
    ks->count = count;
    ks->syms = NULL;
    ks->handle_target = NULL;
    if (count == 0u)
        return true;
    ks->syms = (s7_pointer *)calloc(count, sizeof *ks->syms);
    ks->handle_target = (uint32_t *)calloc(count, sizeof *ks->handle_target);
    if (!ks->syms || !ks->handle_target)
    {
        FreeSchema(ks);
        return false;
    }
    for (uint32_t i = 0u; i < count; ++i)
    {
        ks->syms[i] = s7_make_symbol(sc, fields[i].name);
        ks->handle_target[i] = (fields[i].type == TRENCH_FIELD_HANDLE)
            ? KindFromNameIn(ext, ext_count, fields[i].target_kind)
            : 0u;
    }
    return true;
}

/* A field name as a symbol, matched by pointer equality against the cached symbols: zero
   strcmp calls on the hot path for symbols. Strings are compared against the schema's field
   name C-strings and resolve to the cached symbol WITHOUT interning -- s7 never frees symbols,
   so interning arbitrary script strings (e.g. generated names in a loop) would leak. */
static s7_pointer FieldSym(TrenchScriptMealy *sm, s7_pointer p)
{
    if (s7_is_symbol(p))
        return p;
    if (s7_is_string(p))
    {
        const char *name = s7_string(p);
        const MealyKindSchema *schemas[3] = {&sm->bodySchema, &sm->renderableSchema, &sm->isoActorSchema};
        for (int k = 0; k < 3; k++)
            for (uint32_t i = 0u; i < schemas[k]->count; ++i)
                if (strcmp(schemas[k]->fields[i].name, name) == 0)
                    return schemas[k]->syms[i];
        for (uint32_t k = 0u; k < sm->extCount; ++k)
        {
            const MealyKindSchema *ks = &sm->ext[k].schema;
            for (uint32_t i = 0u; i < ks->count; ++i)
                if (strcmp(ks->fields[i].name, name) == 0)
                    return ks->syms[i];
        }
    }
    return NULL;
}

static const TrenchFieldMeta *FindField(const MealyKindSchema *ks, s7_pointer sym, uint32_t *idx)
{
    for (uint32_t i = 0u; i < ks->count; ++i)
        if (ks->syms[i] == sym)
        {
            *idx = i;
            return &ks->fields[i];
        }
    return NULL;
}

/* ---- value conversion ----------------------------------------------------------------------- */
static bool ToI32(s7_scheme *sc, s7_pointer p, int32_t *out)
{
    (void)sc;
    if (s7_is_integer(p))
    {
        /* Reinterpret the low 32 bits: a bit pattern like #xffffffff is the two's-complement
           value the column means, not an out-of-range double cast. */
        uint32_t u = (uint32_t)(uint64_t)s7_integer(p);
        memcpy(out, &u, sizeof *out);
        return true;
    }
    if (s7_is_real(p))
    {
        double d = s7_real(p);
        if (d != d) /* NaN has no integer meaning; reject rather than pick an arbitrary cast. */
            return false;
        if (d >= 2147483647.0)
            *out = INT32_MAX;
        else if (d <= -2147483648.0)
            *out = INT32_MIN;
        else
            *out = (int32_t)d;
        return true;
    }
    return false;
}

static bool ToU32(s7_scheme *sc, s7_pointer p, uint32_t *out)
{
    (void)sc;
    if (s7_is_integer(p))
    {
        *out = (uint32_t)(uint64_t)s7_integer(p);
        return true;
    }
    if (s7_is_real(p))
    {
        double d = s7_real(p);
        if (d != d) /* NaN */
            return false;
        if (d <= 0.0)
            *out = 0u;
        else if (d >= 4294967295.0)
            *out = UINT32_MAX;
        else
            *out = (uint32_t)d;
        return true;
    }
    return false;
}

static bool ToF32(s7_scheme *sc, s7_pointer p, float *out)
{
    (void)sc;
    if (s7_is_integer(p))
    {
        float f = (float)s7_integer(p);
        if (!isfinite(f))
            return false;
        *out = f;
        return true;
    }
    if (s7_is_real(p))
    {
        double d = s7_real(p);
        float f = (float)d;
        if (!isfinite(f)) /* NaN/Inf or float overflow would poison every downstream float consumer. */
            return false;
        *out = f;
        return true;
    }
    return false;
}

/* A fixed-length numeric tuple is a list or a vector, whichever the script finds natural. */
static bool NumberList(s7_scheme *sc, s7_pointer p, double *out, int wanted)
{
    if (s7_is_vector(p) && s7_vector_length(p) == wanted)
    {
        for (int i = 0; i < wanted; i++)
        {
            s7_pointer e = s7_vector_ref(sc, p, i);
            double d;
            if (s7_is_integer(e))
                d = (double)s7_integer(e);
            else if (s7_is_real(e))
                d = s7_real(e);
            else
                return false;
            float f = (float)d;
            if (!isfinite(f))
                return false;
            out[i] = d;
        }
        return true;
    }
    if (!s7_is_list(sc, p) || s7_list_length(sc, p) != wanted)
        return false;
    for (int i = 0; i < wanted; i++)
    {
        s7_pointer e = s7_list_ref(sc, p, i);
        double d;
        if (s7_is_integer(e))
            d = (double)s7_integer(e);
        else if (s7_is_real(e))
            d = s7_real(e);
        else
            return false;
        float f = (float)d;
        if (!isfinite(f))
            return false;
        out[i] = d;
    }
    return true;
}

static uint8_t Clamp255(double d)
{
    if (!(d > 0.0))
        return 0u;
    if (d >= 255.0)
        return 255u;
    return (uint8_t)d;
}

static s7_pointer RealList(s7_scheme *sc, const double *vals, int count)
{
    s7_pointer list = s7_nil(sc);
    s7_int listLoc = s7_gc_protect(sc, list);
    s7_int itemLoc = s7_gc_protect(sc, s7_nil(sc));
    for (int i = count - 1; i >= 0; i--)
    {
        s7_pointer item = s7_make_real(sc, vals[i]);
        s7_gc_protect_via_location(sc, item, itemLoc);
        list = s7_cons(sc, item, list);
        s7_gc_protect_via_location(sc, list, listLoc);
    }
    s7_gc_unprotect_at(sc, itemLoc);
    s7_gc_unprotect_at(sc, listLoc);
    return list;
}

/* #f is the nil handle; otherwise a trench-handle of the kind the field points at. */
static bool ToHandleArg(s7_scheme *sc, TrenchScriptMealy *sm, s7_pointer p, uint32_t want_kind, uint32_t *out)
{
    if (p == s7_f(sc))
    {
        *out = TRENCH_HANDLE_NIL;
        return true;
    }
    uint32_t kind, handle;
    if (!UnpackHandle(p, sm->handleTag, &kind, &handle))
        return false;
    if (want_kind != 0u && kind != want_kind)
        return false;
    *out = handle;
    return true;
}

/* ---- the handle protocol -------------------------------------------------------------------- */
/* (h 'field): read the column through the generated offset/elem_size metadata. */
static s7_pointer HandleRef(s7_scheme *sc, s7_pointer args)
{
    TrenchScriptMealy *sm = MealyOf(sc);
    if (!sm)
        return NoInstance(sc);
    uint32_t kind, handle;
    if (!UnpackHandle(s7_car(args), sm->handleTag, &kind, &handle))
        return s7_wrong_type_arg_error(sc, "trench-handle", 1, s7_car(args), "a trench handle");
    if (!HandleAlive(sm, kind, handle))
        return MealyError(sc, sm, "handle: that handle no longer exists");
    if (s7_list_length(sc, args) != 2)
        return MealyError(sc, sm, "handle: say which field to read");
    s7_pointer sym = FieldSym(sm, s7_cadr(args));
    if (!sym)
        return s7_wrong_type_arg_error(sc, "trench-handle", 2, s7_cadr(args), "a field name symbol");
    const MealyKindSchema *ks = SchemaOf(sm, kind);
    uint32_t idx = 0u;
    const TrenchFieldMeta *meta = ks ? FindField(ks, sym, &idx) : NULL;
    if (!meta)
        return MealyError(sc, sm, "handle: no such field on this kind");
    uint32_t slot = trench_handle_slot(handle);
    const char *base = (const char *)TableOf(sm, kind);
    const void *cell = base + meta->offset + (size_t)slot * meta->elem_size;
    switch (meta->type)
    {
        case TRENCH_FIELD_BOOL:
            return s7_make_boolean(sc, *(const bool *)cell);
        case TRENCH_FIELD_I32:
        case TRENCH_FIELD_Q10_COORD:
            return s7_make_integer(sc, *(const int32_t *)cell);
        case TRENCH_FIELD_U32:
            return s7_make_integer(sc, (s7_int)(*(const uint32_t *)cell));
        case TRENCH_FIELD_F32:
            return s7_make_real(sc, *(const float *)cell);
        case TRENCH_FIELD_HANDLE:
            return MakeHandle(sc, sm, ks->handle_target[idx], *(const uint32_t *)cell);
        case TRENCH_FIELD_COLOR:
        {
            const TrenchColor *c = (const TrenchColor *)cell;
            return s7_list(sc, 4, s7_make_integer(sc, c->r), s7_make_integer(sc, c->g),
                           s7_make_integer(sc, c->b), s7_make_integer(sc, c->a));
        }
        case TRENCH_FIELD_VEC2:
        {
            const TrenchVec2 *v = (const TrenchVec2 *)cell;
            double vals[2] = {v->x, v->y};
            return RealList(sc, vals, 2);
        }
        case TRENCH_FIELD_VEC3:
        {
            const TrenchVec3 *v = (const TrenchVec3 *)cell;
            double vals[3] = {v->x, v->y, v->z};
            return RealList(sc, vals, 3);
        }
        case TRENCH_FIELD_QUAT:
        {
            const TrenchQuat *q = (const TrenchQuat *)cell;
            double vals[4] = {q->x, q->y, q->z, q->w};
            return RealList(sc, vals, 4);
        }
        default:
            return s7_unspecified(sc);
    }
}

/* (set! (h 'field) value): write the column, under Stratum 2 row isolation when a handler runs. */
static s7_pointer HandleSet(s7_scheme *sc, s7_pointer args)
{
    TrenchScriptMealy *sm = MealyOf(sc);
    if (!sm)
        return NoInstance(sc);
    if (s7_list_length(sc, args) != 3)
        return MealyError(sc, sm, "set!: takes one field and one value");
    uint32_t kind, handle;
    if (!UnpackHandle(s7_car(args), sm->handleTag, &kind, &handle))
        return s7_wrong_type_arg_error(sc, "set!", 1, s7_car(args), "a trench handle");
    if (!HandleAlive(sm, kind, handle))
        return MealyError(sc, sm, "set!: that handle no longer exists");
    s7_pointer sym = FieldSym(sm, s7_cadr(args));
    if (!sym)
        return s7_wrong_type_arg_error(sc, "set!", 2, s7_cadr(args), "a field name symbol");
    const MealyKindSchema *ks = SchemaOf(sm, kind);
    uint32_t idx = 0u;
    const TrenchFieldMeta *meta = ks ? FindField(ks, sym, &idx) : NULL;
    if (!meta)
        return MealyError(sc, sm, "set!: no such field on this kind");

    /* STRICT STRATUM 2 ROW ISOLATION: inside a handler only the row's own body may be mutated,
       and never its parent -- hierarchy changes go through reparent-body! so Stratum 3 can
       validate depth <= 8 acyclicity. */
    if (sm->active_ctx != NULL &&
        (kind != TRENCH_BODY_KIND_ID || handle != sm->active_ctx->self_handle || sym == sm->parentSym))
        return s7_error(sc, sm->errorSym,
                        s7_list(sc, 1, s7_make_string(sc,
                            "stratum-2 row isolation: may only mutate self; use send!/reparent-body!/destroy-body!")));

    s7_pointer value = s7_caddr(args);
    uint32_t slot = trench_handle_slot(handle);
    char *base = (char *)TableOf(sm, kind);
    void *cell = base + meta->offset + (size_t)slot * meta->elem_size;

    if (meta->type == TRENCH_FIELD_HANDLE)
    {
        uint32_t new_h = TRENCH_HANDLE_NIL;
        if (!ToHandleArg(sc, sm, value, ks->handle_target[idx], &new_h))
            return s7_wrong_type_arg_error(sc, "set!", 3, value, "a handle of the field's kind, or #f");
        if (kind == TRENCH_BODY_KIND_ID && sym == sm->parentSym)
        {
            /* Outside Stratum 2 (isolation above blocks it inside): a body's parent change is a
               command, so Stratum 3 validates the hierarchy before committing it. */
            TrenchCmd cmd = {0};
            cmd.type = TRENCH_CMD_REPARENT_BODY;
            cmd.seq = sm->world->cmd_count;
            cmd.sender = TRENCH_HANDLE_NIL;
            cmd.target = handle;
            cmd.arg0 = new_h;
            if (!trench_world_push_cmd(sm->world, cmd))
                return MealyError(sc, sm, "set!: the command queue is full");
            return value;
        }
        if (new_h != TRENCH_HANDLE_NIL && !HandleAlive(sm, ks->handle_target[idx], new_h))
            return MealyError(sc, sm, "set!: that handle no longer exists");
        memcpy(cell, &new_h, sizeof new_h);
        return value;
    }

    switch (meta->type)
    {
        case TRENCH_FIELD_BOOL:
        {
            if (!s7_is_boolean(value))
                return s7_wrong_type_arg_error(sc, "set!", 3, value, "a boolean");
            bool b = s7_boolean(sc, value);
            memcpy(cell, &b, sizeof b);
            break;
        }
        case TRENCH_FIELD_I32:
        case TRENCH_FIELD_Q10_COORD:
        {
            int32_t v;
            if (!ToI32(sc, value, &v))
                return s7_wrong_type_arg_error(sc, "set!", 3, value, "an integer");
            /* Clamp at write time so every reachable state is in Q10 range by construction;
               the step-end networked snap then has nothing left to clamp. */
            if (meta->type == TRENCH_FIELD_Q10_COORD)
                v = trench_q10_clamp24(v);
            memcpy(cell, &v, sizeof v);
            break;
        }
        case TRENCH_FIELD_U32:
        {
            uint32_t v;
            if (!ToU32(sc, value, &v))
                return s7_wrong_type_arg_error(sc, "set!", 3, value, "an integer");
            memcpy(cell, &v, sizeof v);
            break;
        }
        case TRENCH_FIELD_F32:
        {
            float v;
            if (!ToF32(sc, value, &v))
                return s7_wrong_type_arg_error(sc, "set!", 3, value, "a real");
            memcpy(cell, &v, sizeof v);
            break;
        }
        case TRENCH_FIELD_COLOR:
        {
            double nums[4];
            if (!NumberList(sc, value, nums, 4))
                return s7_wrong_type_arg_error(sc, "set!", 3, value, "a list of 4 integers");
            TrenchColor c;
            c.r = Clamp255(nums[0]);
            c.g = Clamp255(nums[1]);
            c.b = Clamp255(nums[2]);
            c.a = Clamp255(nums[3]);
            memcpy(cell, &c, sizeof c);
            break;
        }
        case TRENCH_FIELD_VEC2:
        {
            double nums[2];
            if (!NumberList(sc, value, nums, 2))
                return s7_wrong_type_arg_error(sc, "set!", 3, value, "a list of 2 reals");
            TrenchVec2 v;
            v.x = (float)nums[0];
            v.y = (float)nums[1];
            memcpy(cell, &v, sizeof v);
            break;
        }
        case TRENCH_FIELD_VEC3:
        {
            double nums[3];
            if (!NumberList(sc, value, nums, 3))
                return s7_wrong_type_arg_error(sc, "set!", 3, value, "a list of 3 reals");
            TrenchVec3 v;
            v.x = (float)nums[0];
            v.y = (float)nums[1];
            v.z = (float)nums[2];
            memcpy(cell, &v, sizeof v);
            break;
        }
        case TRENCH_FIELD_QUAT:
        {
            double nums[4];
            if (!NumberList(sc, value, nums, 4))
                return s7_wrong_type_arg_error(sc, "set!", 3, value, "a list of 4 reals");
            TrenchQuat q;
            q.x = (float)nums[0];
            q.y = (float)nums[1];
            q.z = (float)nums[2];
            q.w = (float)nums[3];
            memcpy(cell, &q, sizeof q);
            break;
        }
        default:
            return MealyError(sc, sm, "set!: this field cannot be written");
    }
    return value;
}

static s7_pointer HandleToString(s7_scheme *sc, s7_pointer args)
{
    TrenchScriptMealy *sm = MealyOf(sc);
    uint32_t kind, handle;
    char text[80];
    if (sm && UnpackHandle(s7_car(args), sm->handleTag, &kind, &handle))
        snprintf(text, sizeof text, "#<%s-handle %u>", KindName(sm, kind), (unsigned)handle);
    else
        snprintf(text, sizeof text, "#<trench-handle>");
    return s7_make_string(sc, text);
}

static s7_pointer HandleIsEqual(s7_scheme *sc, s7_pointer args)
{
    TrenchScriptMealy *sm = MealyOf(sc);
    uint32_t ka, ha, kb, hb;
    bool eq = sm && UnpackHandle(s7_car(args), sm->handleTag, &ka, &ha) &&
              UnpackHandle(s7_cadr(args), sm->handleTag, &kb, &hb) && ka == kb && ha == hb;
    return s7_make_boolean(sc, eq);
}

/* ---- builtins ------------------------------------------------------------------------------- */
static s7_pointer BWorldTick(s7_scheme *sc, s7_pointer args)
{
    (void)args;
    TrenchScriptMealy *sm = MealyOf(sc);
    if (!sm)
        return NoInstance(sc);
    return s7_make_integer(sc, (s7_int)sm->world->tick);
}

/* (body-spawn! x y z flags): direct outside Stratum 2, a command inside it. */
static s7_pointer BBodySpawn(s7_scheme *sc, s7_pointer args)
{
    TrenchScriptMealy *sm = MealyOf(sc);
    if (!sm)
        return NoInstance(sc);
    int32_t x, y, z;
    uint32_t flags;
    if (!ToI32(sc, s7_list_ref(sc, args, 0), &x))
        return s7_wrong_type_arg_error(sc, "body-spawn!", 1, s7_list_ref(sc, args, 0), "an integer");
    if (!ToI32(sc, s7_list_ref(sc, args, 1), &y))
        return s7_wrong_type_arg_error(sc, "body-spawn!", 2, s7_list_ref(sc, args, 1), "an integer");
    if (!ToI32(sc, s7_list_ref(sc, args, 2), &z))
        return s7_wrong_type_arg_error(sc, "body-spawn!", 3, s7_list_ref(sc, args, 2), "an integer");
    if (!ToU32(sc, s7_list_ref(sc, args, 3), &flags))
        return s7_wrong_type_arg_error(sc, "body-spawn!", 4, s7_list_ref(sc, args, 3), "an integer");
    x = trench_q10_clamp24(x);
    y = trench_q10_clamp24(y);
    z = trench_q10_clamp24(z);
    if (sm->active_ctx != NULL)
    {
        TrenchCmd cmd = {0};
        cmd.type = TRENCH_CMD_SPAWN_BODY;
        cmd.seq = *sm->active_ctx->cmd_count;
        cmd.sender = sm->active_ctx->self_handle;
        cmd.target = TRENCH_HANDLE_NIL;
        cmd.arg0 = flags;
        cmd.arg1 = x;
        cmd.arg2 = y;
        cmd.arg3 = z;
        return s7_make_boolean(sc, trench_ctx_push_cmd(sm->active_ctx, cmd));
    }
    uint32_t h = trench_body_spawn(&sm->world->bodies);
    if (h == TRENCH_HANDLE_NIL)
        return MealyError(sc, sm, "body-spawn!: the body table is full");
    uint32_t slot = trench_handle_slot(h);
    TrenchBodyTable *b = &sm->world->bodies;
    b->col_pos_x[slot] = x;
    b->col_pos_y[slot] = y;
    b->col_pos_z[slot] = z;
    b->col_prev_x[slot] = x;
    b->col_prev_y[slot] = y;
    b->col_prev_z[slot] = z;
    b->col_flags[slot] = flags;
    return MakeHandle(sc, sm, TRENCH_BODY_KIND_ID, h);
}

/* (renderable-spawn! body-handle mesh-id tex-id shader-id): direct outside Stratum 2,
   a validated SPAWN_RENDERABLE command inside it. */
static s7_pointer BRenderableSpawn(s7_scheme *sc, s7_pointer args)
{
    TrenchScriptMealy *sm = MealyOf(sc);
    if (!sm)
        return NoInstance(sc);
    uint32_t body_h = TRENCH_HANDLE_NIL;
    s7_pointer body_arg = s7_list_ref(sc, args, 0);
    if (body_arg != s7_f(sc))
    {
        uint32_t kind, handle;
        if (!UnpackHandle(body_arg, sm->handleTag, &kind, &handle) || kind != TRENCH_BODY_KIND_ID ||
            !trench_body_alive(&sm->world->bodies, handle))
            return s7_wrong_type_arg_error(sc, "renderable-spawn!", 1, body_arg, "a live body handle or #f");
        body_h = handle;
    }
    uint32_t mesh, tex, shader;
    if (!ToU32(sc, s7_list_ref(sc, args, 1), &mesh))
        return s7_wrong_type_arg_error(sc, "renderable-spawn!", 2, s7_list_ref(sc, args, 1), "an integer");
    if (!ToU32(sc, s7_list_ref(sc, args, 2), &tex))
        return s7_wrong_type_arg_error(sc, "renderable-spawn!", 3, s7_list_ref(sc, args, 2), "an integer");
    if (!ToU32(sc, s7_list_ref(sc, args, 3), &shader))
        return s7_wrong_type_arg_error(sc, "renderable-spawn!", 4, s7_list_ref(sc, args, 3), "an integer");
    if (sm->active_ctx != NULL)
    {
        TrenchCmd cmd = {0};
        cmd.type = TRENCH_CMD_SPAWN_RENDERABLE;
        cmd.seq = *sm->active_ctx->cmd_count;
        cmd.sender = sm->active_ctx->self_handle;
        cmd.arg0 = body_h;
        cmd.arg1 = (int32_t)mesh;
        cmd.arg2 = (int32_t)tex;
        cmd.arg3 = (int32_t)shader;
        return s7_make_boolean(sc, trench_ctx_push_cmd(sm->active_ctx, cmd));
    }
    uint32_t h = trench_renderable_spawn(&sm->world->renderables);
    if (h == TRENCH_HANDLE_NIL)
        return MealyError(sc, sm, "renderable-spawn!: the renderable table is full");
    uint32_t slot = trench_handle_slot(h);
    TrenchRenderableTable *r = &sm->world->renderables;
    r->col_body[slot] = body_h;
    r->col_mesh_id[slot] = mesh;
    r->col_texture_id[slot] = tex;
    r->col_shader_id[slot] = shader;
    return MakeHandle(sc, sm, TRENCH_RENDERABLE_KIND_ID, h);
}

/* (iso-actor-spawn! parent-handle hex-q hex-r elevation): direct outside Stratum 2,
   a validated SPAWN_ISO_ACTOR command inside it. */
static s7_pointer BIsoActorSpawn(s7_scheme *sc, s7_pointer args)
{
    TrenchScriptMealy *sm = MealyOf(sc);
    if (!sm)
        return NoInstance(sc);
    uint32_t parent_h = TRENCH_HANDLE_NIL;
    s7_pointer parent_arg = s7_list_ref(sc, args, 0);
    if (parent_arg != s7_f(sc))
    {
        uint32_t kind, handle;
        if (!UnpackHandle(parent_arg, sm->handleTag, &kind, &handle) || kind != TRENCH_BODY_KIND_ID ||
            !trench_body_alive(&sm->world->bodies, handle))
            return s7_wrong_type_arg_error(sc, "iso-actor-spawn!", 1, parent_arg, "a live body handle or #f");
        parent_h = handle;
    }
    int32_t hex_q, hex_r, elevation;
    if (!ToI32(sc, s7_list_ref(sc, args, 1), &hex_q))
        return s7_wrong_type_arg_error(sc, "iso-actor-spawn!", 2, s7_list_ref(sc, args, 1), "an integer");
    if (!ToI32(sc, s7_list_ref(sc, args, 2), &hex_r))
        return s7_wrong_type_arg_error(sc, "iso-actor-spawn!", 3, s7_list_ref(sc, args, 2), "an integer");
    if (!ToI32(sc, s7_list_ref(sc, args, 3), &elevation))
        return s7_wrong_type_arg_error(sc, "iso-actor-spawn!", 4, s7_list_ref(sc, args, 3), "an integer");
    if (sm->active_ctx != NULL)
    {
        TrenchCmd cmd = {0};
        cmd.type = TRENCH_CMD_SPAWN_ISO_ACTOR;
        cmd.seq = *sm->active_ctx->cmd_count;
        cmd.sender = sm->active_ctx->self_handle;
        cmd.arg0 = parent_h;
        cmd.arg1 = hex_q;
        cmd.arg2 = hex_r;
        cmd.arg3 = elevation;
        return s7_make_boolean(sc, trench_ctx_push_cmd(sm->active_ctx, cmd));
    }
    uint32_t h = trench_iso_actor_spawn(&sm->world->iso_actors);
    if (h == TRENCH_HANDLE_NIL)
        return MealyError(sc, sm, "iso-actor-spawn!: the iso actor table is full");
    uint32_t slot = trench_handle_slot(h);
    TrenchIsoActorTable *a = &sm->world->iso_actors;
    a->col_parent[slot] = parent_h;
    a->col_hex_q[slot] = hex_q;
    a->col_hex_r[slot] = hex_r;
    a->col_elevation[slot] = elevation;
    return MakeHandle(sc, sm, TRENCH_ISO_ACTOR_KIND_ID, h);
}

static s7_pointer BHandleAlive(s7_scheme *sc, s7_pointer args)
{
    TrenchScriptMealy *sm = MealyOf(sc);
    if (!sm)
        return NoInstance(sc);
    uint32_t kind, handle;
    bool alive = UnpackHandle(s7_car(args), sm->handleTag, &kind, &handle) &&
                 HandleAlive(sm, kind, handle);
    return s7_make_boolean(sc, alive);
}

static s7_pointer BHandleKind(s7_scheme *sc, s7_pointer args)
{
    TrenchScriptMealy *sm = MealyOf(sc);
    if (!sm)
        return NoInstance(sc);
    uint32_t kind, handle;
    if (!UnpackHandle(s7_car(args), sm->handleTag, &kind, &handle))
        return s7_f(sc);
    switch (kind)
    {
        case TRENCH_BODY_KIND_ID: return sm->bodySym;
        case TRENCH_RENDERABLE_KIND_ID: return sm->renderableSym;
        case TRENCH_ISO_ACTOR_KIND_ID: return sm->isoActorSym;
        default:
        {
            const MealyExtEntry *ext = ExtEntryOf(sm, kind);
            return ext ? ext->kindSym : s7_f(sc);
        }
    }
}

/* (ext-spawn! kind-id): spawn a row in a registered extension table; refused inside stratum 2. */
static s7_pointer BExtSpawn(s7_scheme *sc, s7_pointer args)
{
    TrenchScriptMealy *sm = MealyOf(sc);
    if (!sm)
        return NoInstance(sc);
    if (sm->active_ctx != NULL)
        return MealyError(sc, sm, "stratum-2 row isolation: ext-spawn! is forbidden inside stratum 2");
    uint32_t kind_id;
    if (!ToU32(sc, s7_car(args), &kind_id))
        return s7_wrong_type_arg_error(sc, "ext-spawn!", 1, s7_car(args), "an extension kind id integer");
    const MealyExtEntry *ext = ExtEntryOf(sm, kind_id);
    if (!ext || !ext->vt || !ext->vt->spawn || !ext->table)
        return MealyError(sc, sm, "ext-spawn!: unknown extension kind id");
    uint32_t h = ext->vt->spawn(ext->table);
    if (h == TRENCH_HANDLE_NIL)
        return MealyError(sc, sm, "ext-spawn!: extension table is full");
    return MakeHandle(sc, sm, kind_id, h);
}

/* (ext-destroy! handle): destroy a row in a registered extension table; refused inside stratum 2. */
static s7_pointer BExtDestroy(s7_scheme *sc, s7_pointer args)
{
    TrenchScriptMealy *sm = MealyOf(sc);
    if (!sm)
        return NoInstance(sc);
    if (sm->active_ctx != NULL)
        return MealyError(sc, sm, "stratum-2 row isolation: ext-destroy! is forbidden inside stratum 2");
    uint32_t kind, handle;
    if (!UnpackHandle(s7_car(args), sm->handleTag, &kind, &handle) || kind < 4u)
        return s7_wrong_type_arg_error(sc, "ext-destroy!", 1, s7_car(args), "an extension handle");
    const MealyExtEntry *ext = ExtEntryOf(sm, kind);
    if (!ext || !ext->vt || !ext->vt->destroy || !ext->table)
        return MealyError(sc, sm, "ext-destroy!: unknown extension kind");
    return s7_make_boolean(sc, ext->vt->destroy(ext->table, handle));
}

/* (ext-alive? handle): read-only liveness check for an extension handle (safe inside stratum 2). */
static s7_pointer BExtAlive(s7_scheme *sc, s7_pointer args)
{
    TrenchScriptMealy *sm = MealyOf(sc);
    if (!sm)
        return NoInstance(sc);
    uint32_t kind, handle;
    bool alive = UnpackHandle(s7_car(args), sm->handleTag, &kind, &handle) &&
                 kind >= 4u && HandleAlive(sm, kind, handle);
    return s7_make_boolean(sc, alive);
}

/* (body-world-pos h): the propagated world coordinates of a live body. */
static s7_pointer BBodyWorldPos(s7_scheme *sc, s7_pointer args)
{
    TrenchScriptMealy *sm = MealyOf(sc);
    if (!sm)
        return NoInstance(sc);
    uint32_t kind, handle;
    if (!UnpackHandle(s7_car(args), sm->handleTag, &kind, &handle) || kind != TRENCH_BODY_KIND_ID)
        return s7_wrong_type_arg_error(sc, "body-world-pos", 1, s7_car(args), "a body handle");
    if (!trench_body_alive(&sm->world->bodies, handle))
        return MealyError(sc, sm, "body-world-pos: that handle no longer exists");
    uint32_t slot = trench_handle_slot(handle);
    const TrenchWorld *w = sm->world;
    return s7_list(sc, 3, s7_make_integer(sc, w->world_x[slot]),
                   s7_make_integer(sc, w->world_y[slot]), s7_make_integer(sc, w->world_z[slot]));
}

/* A body-targeted command, pushed to the row's context inside Stratum 2 and to the world
   outside it. seq is the queue length at push time, so the canonical sort keeps push order. */
static s7_pointer PushBodyCmd(s7_scheme *sc, TrenchScriptMealy *sm, uint8_t type, uint32_t target, uint32_t arg0)
{
    TrenchCmd cmd = {0};
    cmd.type = type;
    cmd.target = target;
    cmd.arg0 = arg0;
    bool ok;
    if (sm->active_ctx != NULL)
    {
        cmd.seq = *sm->active_ctx->cmd_count;
        cmd.sender = sm->active_ctx->self_handle;
        ok = trench_ctx_push_cmd(sm->active_ctx, cmd);
    }
    else
    {
        cmd.seq = sm->world->cmd_count;
        cmd.sender = TRENCH_HANDLE_NIL;
        ok = trench_world_push_cmd(sm->world, cmd);
    }
    return s7_make_boolean(sc, ok);
}

static s7_pointer BodyTargetArg(s7_scheme *sc, TrenchScriptMealy *sm, s7_pointer p, const char *caller, uint32_t *out)
{
    uint32_t kind, handle;
    if (!UnpackHandle(p, sm->handleTag, &kind, &handle) || kind != TRENCH_BODY_KIND_ID)
        return s7_wrong_type_arg_error(sc, caller, 1, p, "a body handle");
    *out = handle;
    return NULL;
}

/* (send! target-handle tag-u32) */
static s7_pointer BSend(s7_scheme *sc, s7_pointer args)
{
    TrenchScriptMealy *sm = MealyOf(sc);
    if (!sm)
        return NoInstance(sc);
    uint32_t target = TRENCH_HANDLE_NIL;
    s7_pointer err = BodyTargetArg(sc, sm, s7_car(args), "send!", &target);
    if (err)
        return err;
    uint32_t tag;
    if (!ToU32(sc, s7_cadr(args), &tag))
        return s7_wrong_type_arg_error(sc, "send!", 2, s7_cadr(args), "an integer");
    return PushBodyCmd(sc, sm, TRENCH_CMD_SEND, target, tag);
}

/* (destroy-body! target-handle) */
static s7_pointer BDestroyBody(s7_scheme *sc, s7_pointer args)
{
    TrenchScriptMealy *sm = MealyOf(sc);
    if (!sm)
        return NoInstance(sc);
    uint32_t target = TRENCH_HANDLE_NIL;
    s7_pointer err = BodyTargetArg(sc, sm, s7_car(args), "destroy-body!", &target);
    if (err)
        return err;
    return PushBodyCmd(sc, sm, TRENCH_CMD_DESTROY_BODY, target, 0u);
}

/* (reparent-body! target-handle new-parent-or-false): #f detaches to the root. */
static s7_pointer BReparentBody(s7_scheme *sc, s7_pointer args)
{
    TrenchScriptMealy *sm = MealyOf(sc);
    if (!sm)
        return NoInstance(sc);
    uint32_t target = TRENCH_HANDLE_NIL;
    s7_pointer err = BodyTargetArg(sc, sm, s7_car(args), "reparent-body!", &target);
    if (err)
        return err;
    uint32_t new_parent;
    if (!ToHandleArg(sc, sm, s7_cadr(args), TRENCH_BODY_KIND_ID, &new_parent))
        return s7_wrong_type_arg_error(sc, "reparent-body!", 2, s7_cadr(args), "a body handle or #f");
    return PushBodyCmd(sc, sm, TRENCH_CMD_REPARENT_BODY, target, new_parent);
}

/* (emit-fx! fx-type x y z param) */
static s7_pointer BEmitFx(s7_scheme *sc, s7_pointer args)
{
    TrenchScriptMealy *sm = MealyOf(sc);
    if (!sm)
        return NoInstance(sc);
    uint32_t fx_type;
    int32_t x, y, z;
    float param;
    if (!ToU32(sc, s7_list_ref(sc, args, 0), &fx_type))
        return s7_wrong_type_arg_error(sc, "emit-fx!", 1, s7_list_ref(sc, args, 0), "an integer");
    if (fx_type > 0xFFFFu)
        return s7_wrong_type_arg_error(sc, "emit-fx!", 1, s7_list_ref(sc, args, 0),
                                       "an integer in [0, 65535]");
    if (!ToI32(sc, s7_list_ref(sc, args, 1), &x))
        return s7_wrong_type_arg_error(sc, "emit-fx!", 2, s7_list_ref(sc, args, 1), "an integer");
    if (!ToI32(sc, s7_list_ref(sc, args, 2), &y))
        return s7_wrong_type_arg_error(sc, "emit-fx!", 3, s7_list_ref(sc, args, 2), "an integer");
    if (!ToI32(sc, s7_list_ref(sc, args, 3), &z))
        return s7_wrong_type_arg_error(sc, "emit-fx!", 4, s7_list_ref(sc, args, 3), "an integer");
    if (!ToF32(sc, s7_list_ref(sc, args, 4), &param))
        return s7_wrong_type_arg_error(sc, "emit-fx!", 5, s7_list_ref(sc, args, 4), "a real");
    TrenchFxEvent fx = {0};
    fx.fx_type = (uint16_t)fx_type;
    fx.pos_x_q10 = x;
    fx.pos_y_q10 = y;
    fx.pos_z_q10 = z;
    fx.param = param;
    if (sm->active_ctx != NULL)
    {
        fx.source = sm->active_ctx->self_handle;
        return s7_make_boolean(sc, trench_ctx_emit_fx(sm->active_ctx, fx));
    }
    fx.source = TRENCH_HANDLE_NIL;
    TrenchWorld *w = sm->world;
    if (w->fx_count >= TRENCH_FX_QUEUE_CAP)
        return s7_f(sc);
    w->fx_queue[w->fx_count++] = fx;
    return s7_t(sc);
}

/* (set-awake! bool) and (mark-teleported!): row wake bits, meaningful inside Stratum 2. */
static s7_pointer BSetAwake(s7_scheme *sc, s7_pointer args)
{
    TrenchScriptMealy *sm = MealyOf(sc);
    if (!sm)
        return NoInstance(sc);
    if (sm->active_ctx == NULL)
        return s7_f(sc);
    if (!s7_is_boolean(s7_car(args)))
        return s7_wrong_type_arg_error(sc, "set-awake!", 1, s7_car(args), "a boolean");
    trench_ctx_set_awake(sm->active_ctx, s7_boolean(sc, s7_car(args)));
    return s7_t(sc);
}

static s7_pointer BMarkTeleported(s7_scheme *sc, s7_pointer args)
{
    (void)args;
    TrenchScriptMealy *sm = MealyOf(sc);
    if (!sm)
        return NoInstance(sc);
    if (sm->active_ctx == NULL)
        return s7_f(sc);
    trench_ctx_mark_teleported(sm->active_ctx);
    return s7_t(sc);
}

/* ---- stratum-2 context accessors and world queries ------------------------------------------ */
/* The ctx-* bindings expose the row context the C handler already receives; outside Stratum 2
   there is no row, so they answer #f. world-bodies is a read-only enumeration for setup code. */
static s7_pointer BCtxDtQ10(s7_scheme *sc, s7_pointer args)
{
    (void)args;
    TrenchScriptMealy *sm = MealyOf(sc);
    if (!sm)
        return NoInstance(sc);
    if (sm->active_ctx == NULL)
        return s7_f(sc);
    return s7_make_integer(sc, (s7_int)sm->active_ctx->dt_q10);
}

static s7_pointer BCtxInboxTag(s7_scheme *sc, s7_pointer args)
{
    (void)args;
    TrenchScriptMealy *sm = MealyOf(sc);
    if (!sm)
        return NoInstance(sc);
    if (sm->active_ctx == NULL)
        return s7_f(sc);
    return s7_make_integer(sc, (s7_int)sm->active_ctx->inbox_tag);
}

static s7_pointer BCtxInputCount(s7_scheme *sc, s7_pointer args)
{
    (void)args;
    TrenchScriptMealy *sm = MealyOf(sc);
    if (!sm)
        return NoInstance(sc);
    if (sm->active_ctx == NULL)
        return s7_f(sc);
    return s7_make_integer(sc, (s7_int)sm->active_ctx->input_count);
}

/* (ctx-input i): (list tick player-id buttons move-x move-y yaw pitch) of this tick's i'th input. */
static s7_pointer BCtxInput(s7_scheme *sc, s7_pointer args)
{
    TrenchScriptMealy *sm = MealyOf(sc);
    if (!sm)
        return NoInstance(sc);
    if (sm->active_ctx == NULL)
        return s7_f(sc);
    uint32_t idx;
    if (!ToU32(sc, s7_car(args), &idx))
        return s7_wrong_type_arg_error(sc, "ctx-input", 1, s7_car(args), "an integer");
    const TrenchRowCtx *ctx = sm->active_ctx;
    if (ctx->inputs == NULL || idx >= ctx->input_count)
        return MealyError(sc, sm, "ctx-input: index out of range");
    const TrenchInputCmd *in = &ctx->inputs[idx];
    double reals[2] = {in->yaw, in->pitch};
    s7_pointer list = RealList(sc, reals, 2);
    s7_int listLoc = s7_gc_protect(sc, list);
    s7_int itemLoc = s7_gc_protect(sc, s7_nil(sc));
    s7_int ints[5] = {
        (s7_int)in->tick,
        (s7_int)in->player_id,
        (s7_int)in->buttons,
        (s7_int)in->move_x_q10,
        (s7_int)in->move_y_q10
    };
    for (int i = 4; i >= 0; i--)
    {
        s7_pointer item = s7_make_integer(sc, ints[i]);
        s7_gc_protect_via_location(sc, item, itemLoc);
        list = s7_cons(sc, item, list);
        s7_gc_protect_via_location(sc, list, listLoc);
    }
    s7_gc_unprotect_at(sc, itemLoc);
    s7_gc_unprotect_at(sc, listLoc);
    return list;
}

/* (world-bodies): every live body handle, ascending slot order. Read-only: handles are values,
   and mutation still goes through the row-isolated set! / command path. */
static s7_pointer BWorldBodies(s7_scheme *sc, s7_pointer args)
{
    (void)args;
    TrenchScriptMealy *sm = MealyOf(sc);
    if (!sm)
        return NoInstance(sc);
    const TrenchBodyTable *b = &sm->world->bodies;
    s7_pointer list = s7_nil(sc);
    s7_int listLoc = s7_gc_protect(sc, list);
    s7_int itemLoc = s7_gc_protect(sc, s7_nil(sc));
    /* Cons from the highest slot down so the result reads in ascending slot order. */
    for (uint32_t slot = TRENCH_BODY_CAPACITY; slot > 0u; --slot)
    {
        uint32_t s = slot - 1u;
        if ((b->live[s >> 6] & (UINT64_C(1) << (s & 63u))) != UINT64_C(0))
        {
            s7_pointer item = MakeHandle(sc, sm, TRENCH_BODY_KIND_ID, trench_handle_pack(b->gen[s], s));
            s7_gc_protect_via_location(sc, item, itemLoc);
            list = s7_cons(sc, item, list);
            s7_gc_protect_via_location(sc, list, listLoc);
        }
    }
    s7_gc_unprotect_at(sc, itemLoc);
    s7_gc_unprotect_at(sc, listLoc);
    return list;
}

/* (world-ext-handles kind-id): every live extension handle of kind-id, ascending slot order. */
static s7_pointer BWorldExtHandles(s7_scheme *sc, s7_pointer args)
{
    TrenchScriptMealy *sm = MealyOf(sc);
    if (!sm)
        return NoInstance(sc);
    uint32_t kind_id;
    if (!ToU32(sc, s7_car(args), &kind_id))
        return s7_wrong_type_arg_error(sc, "world-ext-handles", 1, s7_car(args), "an extension kind id integer");
    const MealyExtEntry *ext = ExtEntryOf(sm, kind_id);
    if (!ext || !ext->vt || !ext->vt->get_live || !ext->vt->get_gen || !ext->table)
        return MealyError(sc, sm, "world-ext-handles: unknown extension kind id");
    const uint64_t *live = ext->vt->get_live(ext->table);
    const uint16_t *gen = ext->vt->get_gen(ext->table);
    if (!live || !gen)
        return s7_nil(sc);
    s7_pointer list = s7_nil(sc);
    s7_int listLoc = s7_gc_protect(sc, list);
    s7_int itemLoc = s7_gc_protect(sc, s7_nil(sc));
    for (uint32_t slot = ext->vt->capacity; slot > 0u; --slot)
    {
        uint32_t s = slot - 1u;
        if ((live[s >> 6] & (UINT64_C(1) << (s & 63u))) != UINT64_C(0))
        {
            s7_pointer item = MakeHandle(sc, sm, kind_id, trench_handle_pack(gen[s], s));
            s7_gc_protect_via_location(sc, item, itemLoc);
            list = s7_cons(sc, item, list);
            s7_gc_protect_via_location(sc, list, listLoc);
        }
    }
    s7_gc_unprotect_at(sc, itemLoc);
    s7_gc_unprotect_at(sc, listLoc);
    return list;
}

/* (world-save! path): save the world snapshot atomically to path (forbidden inside stratum 2). */
static s7_pointer BWorldSave(s7_scheme *sc, s7_pointer args)
{
    TrenchScriptMealy *sm = MealyOf(sc);
    if (!sm)
        return NoInstance(sc);
    if (sm->active_ctx != NULL)
        return MealyError(sc, sm, "stratum-2 row isolation: world-save! is forbidden inside stratum 2");
    if (!s7_is_string(s7_car(args)))
        return s7_wrong_type_arg_error(sc, "world-save!", 1, s7_car(args), "a file path string");
    return s7_make_boolean(sc, trench_world_save_file(sm->world, s7_string(s7_car(args))));
}

/* (world-load! path): transactionally load a world snapshot from path (forbidden inside stratum 2). */
static s7_pointer BWorldLoad(s7_scheme *sc, s7_pointer args)
{
    TrenchScriptMealy *sm = MealyOf(sc);
    if (!sm)
        return NoInstance(sc);
    if (sm->active_ctx != NULL)
        return MealyError(sc, sm, "stratum-2 row isolation: world-load! is forbidden inside stratum 2");
    if (!s7_is_string(s7_car(args)))
        return s7_wrong_type_arg_error(sc, "world-load!", 1, s7_car(args), "a file path string");
    return s7_make_boolean(sc, trench_world_load_file(sm->world, s7_string(s7_car(args))));
}

/* ---- canvas: skinless layout and pointer state ------------------------------------------------ */
/* The canvas builtins mirror core/canvas.h one-for-one and stay 100% headless: no raylib here,
   only rectangles and pointer answers. Mutating calls error when no canvas is bound; queries
   answer neutral values ({0,0,0,0} / #f) so a script can ask before anything is attached. */

/* An id is a positive integer from canvas-id, or a string/symbol hashed the same way for
   convenience. Zero, negatives and values above UINT32_MAX are refused: 0 is the implicit root's
   slot, and anything outside 1..UINT32_MAX would truncate into an unrelated uint32 id (2^32+1
   aliasing to 1). */
static bool ToCanvasId(s7_scheme *sc, s7_pointer p, CanvasId *out)
{
    (void)sc;
    if (s7_is_integer(p))
    {
        s7_int v = s7_integer(p);
        if (v <= 0 || (uint64_t)v > (uint64_t)UINT32_MAX)
            return false;
        *out = (CanvasId)(uint32_t)v;
        return true;
    }
    if (s7_is_string(p))
    {
        *out = CanvasHashStr(s7_string(p));
        return true;
    }
    if (s7_is_symbol(p))
    {
        *out = CanvasHashStr(s7_symbol_name(p));
        return true;
    }
    return false;
}

/* (canvas-id name): the stable non-zero integer id of a string or symbol name. */
static s7_pointer BCanvasId(s7_scheme *sc, s7_pointer args)
{
    s7_pointer p = s7_car(args);
    const char *name = NULL;
    if (s7_is_string(p))
        name = s7_string(p);
    else if (s7_is_symbol(p))
        name = s7_symbol_name(p);
    else
        return s7_wrong_type_arg_error(sc, "canvas-id", 1, p, "a string or symbol");
    return s7_make_integer(sc, (s7_int)CanvasHashStr(name));
}

static s7_pointer CanvasUnbound(s7_scheme *sc, TrenchScriptMealy *sm, const char *who)
{
    char msg[96];
    snprintf(msg, sizeof msg, "%s: no canvas is bound", who);
    return MealyError(sc, sm, msg);
}

/* (canvas-begin! width height mouse-x mouse-y mouse-down? mouse-pressed? mouse-released?) */
static s7_pointer BCanvasBegin(s7_scheme *sc, s7_pointer args)
{
    TrenchScriptMealy *sm = MealyOf(sc);
    if (!sm)
        return NoInstance(sc);
    if (!sm->canvas)
        return CanvasUnbound(sc, sm, "canvas-begin!");
    float nums[4];
    for (int i = 0; i < 4; i++)
        if (!ToF32(sc, s7_list_ref(sc, args, i), &nums[i]))
            return s7_wrong_type_arg_error(sc, "canvas-begin!", i + 1, s7_list_ref(sc, args, i),
                                           "a real");
    CanvasInput input = {0};
    input.mouseX = nums[2];
    input.mouseY = nums[3];
    input.mouseDown = s7_boolean(sc, s7_list_ref(sc, args, 4));
    input.mousePressed = s7_boolean(sc, s7_list_ref(sc, args, 5));
    input.mouseReleased = s7_boolean(sc, s7_list_ref(sc, args, 6));
    CanvasBegin(sm->canvas, nums[0], nums[1], input);
    return s7_t(sc);
}

static s7_pointer StyleFloat(s7_scheme *sc, TrenchScriptMealy *sm, s7_pointer value, float *out)
{
    if (!ToF32(sc, value, out))
        return MealyError(sc, sm, "canvas-box-begin!: that style option needs a real number");
    return NULL;
}

/* (canvas-box-begin! id . plist): style pairs as keywords (width: 10) or quoted symbols
   ('width 10). Returns #t when the box opened, #f when the frame arena overflowed. */
static s7_pointer BCanvasBoxBegin(s7_scheme *sc, s7_pointer args)
{
    TrenchScriptMealy *sm = MealyOf(sc);
    if (!sm)
        return NoInstance(sc);
    if (!sm->canvas)
        return CanvasUnbound(sc, sm, "canvas-box-begin!");
    CanvasId id;
    if (!ToCanvasId(sc, s7_car(args), &id))
        return s7_wrong_type_arg_error(sc, "canvas-box-begin!", 1, s7_car(args),
                                       "an integer, string or symbol");
    CanvasStyle style = {0};
    s7_pointer rest = s7_cdr(args);
    while (!s7_is_null(sc, rest))
    {
        if (!s7_is_pair(rest))
            return MealyError(sc, sm, "canvas-box-begin!: style options must be a proper list");
        s7_pointer key = s7_car(rest);
        const char *name = NULL;
        if (s7_is_keyword(key))
            name = s7_symbol_name(s7_keyword_to_symbol(sc, key));
        else if (s7_is_symbol(key))
            name = s7_symbol_name(key);
        else if (s7_is_pair(key) && s7_is_symbol(s7_car(key)) &&
                 strcmp(s7_symbol_name(s7_car(key)), "quote") == 0 &&
                 s7_is_pair(s7_cdr(key)) && s7_is_symbol(s7_cadr(key)) &&
                 s7_is_null(sc, s7_cddr(key)))
            name = s7_symbol_name(s7_cadr(key));
        else
            return MealyError(sc, sm, "canvas-box-begin!: expected a style keyword such as 'width");
        s7_pointer tail = s7_cdr(rest);
        if (!s7_is_pair(tail))
            return MealyError(sc, sm, "canvas-box-begin!: a style keyword needs a value");
        s7_pointer value = s7_car(tail);
        rest = s7_cdr(tail);
        s7_pointer err = NULL;
        if (strcmp(name, "axis") == 0)
        {
            const char *axis = s7_is_symbol(value) ? s7_symbol_name(value)
                               : s7_is_string(value) ? s7_string(value)
                                                     : NULL;
            if (axis && strcmp(axis, "column") == 0)
                style.axis = CANVAS_AXIS_COLUMN;
            else if (axis && strcmp(axis, "row") == 0)
                style.axis = CANVAS_AXIS_ROW;
            else
                err = MealyError(sc, sm, "canvas-box-begin!: 'axis takes 'column or 'row");
        }
        else if (strcmp(name, "width") == 0)
            err = StyleFloat(sc, sm, value, &style.width);
        else if (strcmp(name, "height") == 0)
            err = StyleFloat(sc, sm, value, &style.height);
        else if (strcmp(name, "grow") == 0)
            err = StyleFloat(sc, sm, value, &style.grow);
        else if (strcmp(name, "pad") == 0)
        {
            float pad;
            err = StyleFloat(sc, sm, value, &pad);
            if (!err)
                style.padLeft = style.padTop = style.padRight = style.padBottom = pad;
        }
        else if (strcmp(name, "pad-left") == 0)
            err = StyleFloat(sc, sm, value, &style.padLeft);
        else if (strcmp(name, "pad-top") == 0)
            err = StyleFloat(sc, sm, value, &style.padTop);
        else if (strcmp(name, "pad-right") == 0)
            err = StyleFloat(sc, sm, value, &style.padRight);
        else if (strcmp(name, "pad-bottom") == 0)
            err = StyleFloat(sc, sm, value, &style.padBottom);
        else if (strcmp(name, "gap") == 0)
            err = StyleFloat(sc, sm, value, &style.gap);
        else if (strcmp(name, "scroll-x") == 0)
            err = StyleFloat(sc, sm, value, &style.scrollX);
        else if (strcmp(name, "scroll-y") == 0)
            err = StyleFloat(sc, sm, value, &style.scrollY);
        else if (strcmp(name, "z") == 0)
        {
            int32_t z;
            if (!ToI32(sc, value, &z))
                err = MealyError(sc, sm, "canvas-box-begin!: 'z takes an integer");
            else
                style.zLayer = (int16_t)(z > 32767 ? 32767 : z < -32768 ? -32768 : z);
        }
        else if (strcmp(name, "clip") == 0)
            style.clip = s7_boolean(sc, value);
        else if (strcmp(name, "interactive") == 0)
            style.interactive = s7_boolean(sc, value);
        else
            err = MealyError(sc, sm, "canvas-box-begin!: unknown style option");
        if (err)
            return err;
    }
    return s7_make_boolean(sc, CanvasBoxBegin(sm->canvas, id, style));
}

/* (canvas-box-end!) */
static s7_pointer BCanvasBoxEnd(s7_scheme *sc, s7_pointer args)
{
    (void)args;
    TrenchScriptMealy *sm = MealyOf(sc);
    if (!sm)
        return NoInstance(sc);
    if (!sm->canvas)
        return CanvasUnbound(sc, sm, "canvas-box-end!");
    CanvasBoxEnd(sm->canvas);
    return s7_t(sc);
}

/* (canvas-end!) */
static s7_pointer BCanvasEnd(s7_scheme *sc, s7_pointer args)
{
    (void)args;
    TrenchScriptMealy *sm = MealyOf(sc);
    if (!sm)
        return NoInstance(sc);
    if (!sm->canvas)
        return CanvasUnbound(sc, sm, "canvas-end!");
    CanvasEnd(sm->canvas);
    return s7_t(sc);
}

static s7_pointer CanvasRectList(s7_scheme *sc, CanvasRect r)
{
    double vals[4] = {r.x, r.y, r.width, r.height};
    return RealList(sc, vals, 4);
}

/* (canvas-rect id) and (canvas-clip id): (list x y width height), zeros for an unknown id. */
static s7_pointer BCanvasRect(s7_scheme *sc, s7_pointer args)
{
    TrenchScriptMealy *sm = MealyOf(sc);
    if (!sm)
        return NoInstance(sc);
    CanvasId id;
    if (!ToCanvasId(sc, s7_car(args), &id))
        return s7_wrong_type_arg_error(sc, "canvas-rect", 1, s7_car(args),
                                       "an integer, string or symbol");
    return CanvasRectList(sc, CanvasGetRect(sm->canvas, id));
}

static s7_pointer BCanvasClip(s7_scheme *sc, s7_pointer args)
{
    TrenchScriptMealy *sm = MealyOf(sc);
    if (!sm)
        return NoInstance(sc);
    CanvasId id;
    if (!ToCanvasId(sc, s7_car(args), &id))
        return s7_wrong_type_arg_error(sc, "canvas-clip", 1, s7_car(args),
                                       "an integer, string or symbol");
    return CanvasRectList(sc, CanvasGetClip(sm->canvas, id));
}

/* (canvas-hovered? id), (canvas-active? id), (canvas-clicked? id) */
static s7_pointer BCanvasHovered(s7_scheme *sc, s7_pointer args)
{
    TrenchScriptMealy *sm = MealyOf(sc);
    if (!sm)
        return NoInstance(sc);
    CanvasId id;
    if (!ToCanvasId(sc, s7_car(args), &id))
        return s7_wrong_type_arg_error(sc, "canvas-hovered?", 1, s7_car(args),
                                       "an integer, string or symbol");
    return s7_make_boolean(sc, CanvasHovered(sm->canvas, id));
}

static s7_pointer BCanvasActive(s7_scheme *sc, s7_pointer args)
{
    TrenchScriptMealy *sm = MealyOf(sc);
    if (!sm)
        return NoInstance(sc);
    CanvasId id;
    if (!ToCanvasId(sc, s7_car(args), &id))
        return s7_wrong_type_arg_error(sc, "canvas-active?", 1, s7_car(args),
                                       "an integer, string or symbol");
    return s7_make_boolean(sc, CanvasActive(sm->canvas, id));
}

static s7_pointer BCanvasClicked(s7_scheme *sc, s7_pointer args)
{
    TrenchScriptMealy *sm = MealyOf(sc);
    if (!sm)
        return NoInstance(sc);
    CanvasId id;
    if (!ToCanvasId(sc, s7_car(args), &id))
        return s7_wrong_type_arg_error(sc, "canvas-clicked?", 1, s7_car(args),
                                       "an integer, string or symbol");
    return s7_make_boolean(sc, CanvasClicked(sm->canvas, id));
}

/* (canvas-captures-mouse?) */
static s7_pointer BCanvasCapturesMouse(s7_scheme *sc, s7_pointer args)
{
    (void)args;
    TrenchScriptMealy *sm = MealyOf(sc);
    if (!sm)
        return NoInstance(sc);
    return s7_make_boolean(sc, CanvasCapturesMouse(sm->canvas));
}

/* ---- caught evaluation ---------------------------------------------------------------------- */
/* A script that raises is reported and carried on from, rather than taking the program with it. */
static s7_pointer OnError(s7_scheme *sc, s7_pointer args)
{
    TrenchScriptMealy *sm = MealyOf(sc);
    if (sm)
        sm->raised = true;
    char *text = s7_object_to_c_string(sc, args);
    fprintf(stderr, "TrenchScriptMealy: %s\n", text ? text : "error");
    free(text);
    return s7_nil(sc);
}

/* The C side of loading: s7_load_with_environment returns NULL only when the file cannot be
   opened. A Scheme error during the load is caught by the trench-load wrapper, not here. */
static s7_pointer LoadFile(s7_scheme *sc, s7_pointer args)
{
    TrenchScriptMealy *sm = MealyOf(sc);
    if (!sm)
        return NoInstance(sc);
    if (!s7_is_string(s7_car(args)))
        return s7_wrong_type_arg_error(sc, "trench-load-file", 1, s7_car(args), "a string");
    s7_pointer result = s7_load_with_environment(sc, s7_string(s7_car(args)), s7_cadr(args));
    if (!result)
        return MealyError(sc, sm, "load: could not open the file");
    return result;
}

static const char *prelude =
    "(begin\n"
    "(define (trench-invoke f args)\n"
    "  (catch #t (lambda () (apply f args)) trench-on-error))\n"
    "(define (trench-load path env)\n"
    "  (catch #t (lambda () (trench-load-file path env)) trench-on-error))\n"
    "(define (trench-read port)\n"
    "  (catch #t (lambda () (read port)) trench-on-error))\n"
    "(define (trench-eval form env)\n"
    "  (catch #t (lambda () (eval form env)) trench-on-error))\n"
    ")\n";

/* ---- the Stratum 2 callback ----------------------------------------------------------------- */
/* world->body_handler fires per woken row. The game's on-body-tick is looked up in gameEnv and
   called with (self has_inbox timer_fired), or just (self) when it takes one argument, inside a
   catch so a mistake sets the instance's raised flag instead of unwinding the engine. */
static void MealyBodyHandler(TrenchRowCtx *ctx, uint32_t self_handle, uint32_t slot)
{
    (void)slot;
    if (!ctx)
        return;
    TrenchScriptMealy *sm = (TrenchScriptMealy *)ctx->user;
    if (!sm || !sm->sc)
        return;
    s7_scheme *sc = sm->sc;
    s7_pointer fn = s7_let_ref(sc, sm->gameEnv, sm->onBodyTickSym);
    if (!s7_is_procedure(fn))
        return;
    s7_int fnLoc = s7_gc_protect(sc, fn);
    s7_pointer self = MakeHandle(sc, sm, TRENCH_BODY_KIND_ID, self_handle);
    s7_int selfLoc = s7_gc_protect(sc, self);
    s7_pointer arity = s7_arity(sc, fn);
    s7_int max_arity = s7_is_integer(s7_cdr(arity)) ? s7_integer(s7_cdr(arity)) : 3;
    s7_pointer call_args = (max_arity == 1)
        ? s7_list(sc, 1, self)
        : s7_list(sc, 3, self, s7_make_boolean(sc, ctx->has_inbox), s7_make_boolean(sc, ctx->timer_fired));
    s7_int argsLoc = s7_gc_protect(sc, call_args);
    TrenchRowCtx *prev_ctx = sm->active_ctx;
    bool prev_raised = sm->raised;
    sm->active_ctx = ctx;
    sm->raised = false;
    /* Protect the whole call (fn + self handle) across the s7_call: a GC inside the script
       must not collect the argument list we are still holding in C locals. */
    s7_pointer call = s7_list(sc, 2, fn, call_args);
    s7_int callLoc = s7_gc_protect(sc, call);
    s7_call(sc, sm->invokeProc, call);
    s7_gc_unprotect_at(sc, callLoc);
    s7_gc_unprotect_at(sc, argsLoc);
    s7_gc_unprotect_at(sc, selfLoc);
    s7_gc_unprotect_at(sc, fnLoc);
    sm->active_ctx = prev_ctx;
    sm->raised = prev_raised;
}

/* ---- open / load / reload / eval / close ---------------------------------------------------- */
static s7_pointer ListOf(s7_scheme *sc, s7_pointer *items, int n)
{
    s7_pointer list = s7_nil(sc);
    for (int i = n - 1; i >= 0; i--)
        list = s7_cons(sc, items[i], list);
    return list;
}

TrenchScriptMealy *TrenchScriptMealyOpen(TrenchWorld *world)
{
    if (!world)
        return NULL;
    TrenchScriptMealy *sm = (TrenchScriptMealy *)calloc(1, sizeof *sm);
    if (!sm)
        return NULL;
    sm->world = world;
    sm->sc = s7_init();
    if (!sm->sc)
    {
        free(sm);
        return NULL;
    }
    s7_scheme *sc = sm->sc;

    /* Every row is one Scheme type, applicable and settable. The handle is packed into the value
       pointer; the default free is a no-op, so a collected wrapper frees nothing. */
    sm->handleTag = s7_make_c_type(sc, "trench-handle");
    s7_c_type_set_ref(sc, sm->handleTag, HandleRef);
    s7_c_type_set_set(sc, sm->handleTag, HandleSet);
    s7_c_type_set_to_string(sc, sm->handleTag, HandleToString);
    s7_c_type_set_is_equal(sc, sm->handleTag, HandleIsEqual);

    /* Cache the symbols the frontend reaches for, and intern every field name of every kind so
       (h 'pos_x) matches by pointer equality. Protect them before anything that might collect. */
    sm->errorSym = s7_make_symbol(sc, "trench-error");
    sm->instanceSym = s7_make_symbol(sc, "*trench-mealy-instance*");
    sm->onBodyTickSym = s7_make_symbol(sc, "on-body-tick");
    sm->parentSym = s7_make_symbol(sc, "parent");
    sm->bodySym = s7_make_symbol(sc, "body");
    sm->renderableSym = s7_make_symbol(sc, "renderable");
    sm->isoActorSym = s7_make_symbol(sc, "iso_actor");
    InitSchema(sc, NULL, 0u, &sm->bodySchema, trench_body_fields, TRENCH_BODY_FIELD_COUNT);
    InitSchema(sc, NULL, 0u, &sm->renderableSchema, trench_renderable_fields, TRENCH_RENDERABLE_FIELD_COUNT);
    InitSchema(sc, NULL, 0u, &sm->isoActorSchema, trench_iso_actor_fields, TRENCH_ISO_ACTOR_FIELD_COUNT);

    /* 7 frontend symbols + every field name of the three kinds + 4 prelude procedures. The
       counts come from generated schema tables, so check the total against the capacity before
       caching anything: a grown schema must fail the open, not write past the stack array. */
    s7_pointer cache[128];
    int n = 0;
    int need = 7 + (int)sm->bodySchema.count + (int)sm->renderableSchema.count +
               (int)sm->isoActorSchema.count + 4;
    if (need > (int)(sizeof cache / sizeof cache[0]) ||
        (sm->bodySchema.count > 0u && !sm->bodySchema.syms) ||
        (sm->renderableSchema.count > 0u && !sm->renderableSchema.syms) ||
        (sm->isoActorSchema.count > 0u && !sm->isoActorSchema.syms))
    {
        FreeSchema(&sm->bodySchema);
        FreeSchema(&sm->renderableSchema);
        FreeSchema(&sm->isoActorSchema);
        s7_free(sc);
        free(sm);
        return NULL;
    }
    cache[n++] = sm->errorSym;
    cache[n++] = sm->instanceSym;
    cache[n++] = sm->onBodyTickSym;
    cache[n++] = sm->parentSym;
    cache[n++] = sm->bodySym;
    cache[n++] = sm->renderableSym;
    cache[n++] = sm->isoActorSym;
    for (uint32_t i = 0u; i < sm->bodySchema.count; ++i)
        cache[n++] = sm->bodySchema.syms[i];
    for (uint32_t i = 0u; i < sm->renderableSchema.count; ++i)
        cache[n++] = sm->renderableSchema.syms[i];
    for (uint32_t i = 0u; i < sm->isoActorSchema.count; ++i)
        cache[n++] = sm->isoActorSchema.syms[i];
    sm->cacheLoc = s7_gc_protect(sc, ListOf(sc, cache, n));
    sm->extCacheLoc = s7_gc_protect(sc, s7_nil(sc));

    /* The instance binding: a rootlet c-pointer every trampoline recovers its instance from.
       A constant: scripts must not be able to rebind (or lose) the instance pointer. */
    s7_define_constant(sc, "*trench-mealy-instance*", s7_make_c_pointer(sc, sm));

    s7_define_function(sc, "world-tick", BWorldTick, 0, 0, false,
                       "(world-tick) the current tick of the world");
    s7_define_function(sc, "body-spawn!", BBodySpawn, 4, 0, false,
                       "(body-spawn! x y z flags) a new body handle, or #t inside stratum 2 (a command)");
    s7_define_function(sc, "renderable-spawn!", BRenderableSpawn, 4, 0, false,
                       "(renderable-spawn! body-handle mesh-id tex-id shader-id) a new renderable handle, or #t inside stratum 2 (a command)");
    s7_define_function(sc, "iso-actor-spawn!", BIsoActorSpawn, 4, 0, false,
                       "(iso-actor-spawn! parent-handle hex-q hex-r elevation) a new iso actor handle, or #t inside stratum 2 (a command)");
    s7_define_function(sc, "ext-spawn!", BExtSpawn, 1, 0, false,
                       "(ext-spawn! kind-id) spawn a row in a registered extension table (forbidden inside stratum 2)");
    s7_define_function(sc, "ext-destroy!", BExtDestroy, 1, 0, false,
                       "(ext-destroy! h) destroy an extension handle (forbidden inside stratum 2)");
    s7_define_function(sc, "ext-alive?", BExtAlive, 1, 0, false,
                       "(ext-alive? h) whether the extension handle names a live row");
    s7_define_function(sc, "world-ext-handles", BWorldExtHandles, 1, 0, false,
                       "(world-ext-handles kind-id) list of every live handle for a registered extension kind");
    s7_define_function(sc, "handle-alive?", BHandleAlive, 1, 0, false,
                       "(handle-alive? h) whether the handle still names a live row");
    s7_define_function(sc, "handle-kind", BHandleKind, 1, 0, false,
                       "(handle-kind h) kind symbol (e.g. 'body, 'renderable, 'iso_actor, or extension name), or #f");
    s7_define_function(sc, "body-world-pos", BBodyWorldPos, 1, 0, false,
                       "(body-world-pos h) (list world_x world_y world_z) of a live body");
    s7_define_function(sc, "send!", BSend, 2, 0, false,
                       "(send! target-handle tag-u32) wake the target with a message tag");
    s7_define_function(sc, "destroy-body!", BDestroyBody, 1, 0, false,
                       "(destroy-body! target-handle) queue the body's destruction");
    s7_define_function(sc, "reparent-body!", BReparentBody, 2, 0, false,
                       "(reparent-body! target-handle new-parent-or-false) queue a hierarchy change");
    s7_define_function(sc, "emit-fx!", BEmitFx, 5, 0, false,
                       "(emit-fx! fx-type x y z param) queue an effect event");
    s7_define_function(sc, "set-awake!", BSetAwake, 1, 0, false,
                       "(set-awake! bool) keep this row awake or let it sleep (stratum 2)");
    s7_define_function(sc, "mark-teleported!", BMarkTeleported, 0, 0, false,
                       "(mark-teleported!) mark this row as teleported (stratum 2)");
    s7_define_function(sc, "ctx-dt-q10", BCtxDtQ10, 0, 0, false,
                       "(ctx-dt-q10) this tick's dt in Q10, or #f outside stratum 2");
    s7_define_function(sc, "ctx-inbox-tag", BCtxInboxTag, 0, 0, false,
                       "(ctx-inbox-tag) the tag of the SEND that woke this row, or #f outside stratum 2");
    s7_define_function(sc, "ctx-input-count", BCtxInputCount, 0, 0, false,
                       "(ctx-input-count) number of inputs this tick, or #f outside stratum 2");
    s7_define_function(sc, "ctx-input", BCtxInput, 1, 0, false,
                       "(ctx-input i) (list tick player-id buttons move-x move-y yaw pitch), or #f outside stratum 2");
    s7_define_function(sc, "world-bodies", BWorldBodies, 0, 0, false,
                       "(world-bodies) list of every live body handle, ascending slot order");
    s7_define_function(sc, "world-save!", BWorldSave, 1, 0, false,
                       "(world-save! path) save the world snapshot to a file (forbidden inside stratum 2)");
    s7_define_function(sc, "world-load!", BWorldLoad, 1, 0, false,
                       "(world-load! path) load a world snapshot from a file (forbidden inside stratum 2)");
    s7_define_function(sc, "canvas-id", BCanvasId, 1, 0, false,
                       "(canvas-id name) the stable integer canvas id of a string or symbol");
    s7_define_function(sc, "canvas-begin!", BCanvasBegin, 7, 0, false,
                       "(canvas-begin! width height mouse-x mouse-y mouse-down? mouse-pressed? mouse-released?) start a layout frame");
    s7_define_function(sc, "canvas-box-begin!", BCanvasBoxBegin, 1, 0, true,
                       "(canvas-box-begin! id . plist) open a box; style pairs: 'axis 'width 'height 'grow 'pad 'pad-left 'pad-top 'pad-right 'pad-bottom 'gap 'scroll-x 'scroll-y 'z 'clip 'interactive");
    s7_define_function(sc, "canvas-box-end!", BCanvasBoxEnd, 0, 0, false,
                       "(canvas-box-end!) close the innermost open box");
    s7_define_function(sc, "canvas-end!", BCanvasEnd, 0, 0, false,
                       "(canvas-end!) resolve layout, clips and pointer state for the frame");
    s7_define_function(sc, "canvas-rect", BCanvasRect, 1, 0, false,
                       "(canvas-rect id) (list x y width height) of a box, zeros when unknown");
    s7_define_function(sc, "canvas-clip", BCanvasClip, 1, 0, false,
                       "(canvas-clip id) (list x y width height) of a box's scissor clip");
    s7_define_function(sc, "canvas-hovered?", BCanvasHovered, 1, 0, false,
                       "(canvas-hovered? id) whether the pointer is over this box");
    s7_define_function(sc, "canvas-active?", BCanvasActive, 1, 0, false,
                       "(canvas-active? id) whether this box holds the pressed pointer");
    s7_define_function(sc, "canvas-clicked?", BCanvasClicked, 1, 0, false,
                       "(canvas-clicked? id) whether this box was pressed and released on this frame");
    s7_define_function(sc, "canvas-captures-mouse?", BCanvasCapturesMouse, 0, 0, false,
                       "(canvas-captures-mouse?) whether any box is hovered or active");
    s7_define_function(sc, "trench-on-error", OnError, 0, 0, true,
                       "reports a script error and lets the engine carry on");
    s7_define_function(sc, "trench-load-file", LoadFile, 2, 0, false,
                       "(trench-load-file path env) load a file into env; the caught side of trench-load");
    s7_eval_c_string(sc, prelude);

    /* Cache the prelude's procedures alongside the symbols, in the one protection. */
    sm->invokeProc = s7_name_to_value(sc, "trench-invoke");
    sm->loadProc = s7_name_to_value(sc, "trench-load");
    sm->readProc = s7_name_to_value(sc, "trench-read");
    sm->evalProc = s7_name_to_value(sc, "trench-eval");
    cache[n++] = sm->invokeProc;
    cache[n++] = sm->loadProc;
    cache[n++] = sm->readProc;
    cache[n++] = sm->evalProc;
    s7_gc_protect_via_location(sc, ListOf(sc, cache, n), sm->cacheLoc);

    /* The generated schema constants, from the .scm when it resolves, defined directly otherwise. */
    static const char *const schema_candidates[] = {
        "gameplay/script/trench_schema_gen.scm",
        "core/trench_schema_gen.scm",
        "trench_schema_gen.scm",
        "share/engine/trench_schema_gen.scm"
    };
    char resolved[1024];
    bool schema_ok = false;
    for (size_t i = 0u; i < sizeof schema_candidates / sizeof schema_candidates[0]; ++i)
    {
        const char *schema_path = CoreResolvePath(schema_candidates[i], resolved, sizeof resolved);
        if (!schema_path)
            continue;
        FILE *probe = fopen(schema_path, "rb");
        if (!probe)
            continue;
        fclose(probe);
        sm->raised = false;
        s7_pointer schema_args = s7_list(sc, 2, s7_make_string(sc, schema_path), s7_rootlet(sc));
        s7_int schemaLoc = s7_gc_protect(sc, schema_args);
        s7_call(sc, sm->loadProc, schema_args);
        s7_gc_unprotect_at(sc, schemaLoc);
        if (!sm->raised)
        {
            schema_ok = true;
            break;
        }
    }
    if (!schema_ok)
    {
        static const struct { const char *name; uint32_t value; } kinds[] = {
            {"TRENCH_BODY_KIND_ID", TRENCH_BODY_KIND_ID},
            {"TRENCH_RENDERABLE_KIND_ID", TRENCH_RENDERABLE_KIND_ID},
            {"TRENCH_ISO_ACTOR_KIND_ID", TRENCH_ISO_ACTOR_KIND_ID}
        };
        for (size_t i = 0u; i < sizeof kinds / sizeof kinds[0]; ++i)
            s7_define_variable(sc, kinds[i].name, s7_make_integer(sc, (s7_int)kinds[i].value));
    }
    sm->raised = false;

    /* The game's own environment: a sublet of the rootlet, so the prelude and the builtins stay
       reachable, swapped wholesale on a successful reload. */
    sm->gameEnv = s7_sublet(sc, s7_rootlet(sc), s7_nil(sc));
    sm->gameEnvLoc = s7_gc_protect(sc, sm->gameEnv);

    if (!TrenchScriptMealySyncTables(sm))
    {
        TrenchScriptMealyClose(sm);
        return NULL;
    }

    world->body_handler = MealyBodyHandler;
    world->handler_user = sm;
    return sm;
}

/* Match TrenchGen.EmitC.toUpperSnakeCase: split on _, -, space, and uppercase transitions. */
static void FormatKindIdConst(const char *kind_name, char *out, size_t cap)
{
    if (!out || cap == 0u)
        return;
    size_t pos = 0u;
    const char *prefix = "TRENCH_";
    for (size_t i = 0u; prefix[i] && pos + 1u < cap; ++i)
        out[pos++] = prefix[i];
    bool in_part = false;
    bool pending_sep = false;
    for (size_t i = 0u; kind_name && kind_name[i] && pos + 9u < cap; ++i)
    {
        unsigned char c = (unsigned char)kind_name[i];
        if (c == '_' || c == '-' || c == ' ')
        {
            if (in_part)
                pending_sep = true;
            in_part = false;
            continue;
        }
        if ((c >= 'A' && c <= 'Z') && in_part)
            pending_sep = true;
        if (pending_sep && pos + 10u < cap)
            out[pos++] = '_';
        pending_sep = false;
        in_part = true;
        if (c >= 'a' && c <= 'z')
            out[pos++] = (char)(c - 'a' + 'A');
        else if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))
            out[pos++] = (char)c;
        else
            out[pos++] = '_';
    }
    const char *suffix = "_KIND_ID";
    for (size_t i = 0u; suffix[i] && pos + 1u < cap; ++i)
        out[pos++] = suffix[i];
    out[pos] = '\0';
}

bool TrenchScriptMealySyncTables(TrenchScriptMealy *sm)
{
    if (!sm || !sm->sc || !sm->world || sm->active_ctx != NULL)
        return false;
    s7_scheme *sc = sm->sc;
    uint32_t count = sm->world->ext_count;
    if (count > TRENCH_MAX_EXT_TABLES)
        count = TRENCH_MAX_EXT_TABLES;

    for (uint32_t i = 0u; i < count; ++i)
    {
        const TrenchTableVTable *vt = sm->world->ext_tables[i].vt;
        void *tbl = sm->world->ext_tables[i].table;
        if (!vt || !vt->name || !vt->name[0] || !tbl || vt->kind_id < 4u || vt->kind_id > 255u)
            return false;
    }

    MealyExtEntry next_ext[TRENCH_MAX_EXT_TABLES];
    memset(next_ext, 0, sizeof next_ext);

    s7_pointer cached = s7_nil(sc);
    s7_int newCacheLoc = s7_gc_protect(sc, cached);

    for (uint32_t i = 0u; i < count; ++i)
    {
        const TrenchTableVTable *vt = sm->world->ext_tables[i].vt;
        void *tbl = sm->world->ext_tables[i].table;
        next_ext[i].kind_id = vt->kind_id;
        next_ext[i].vt = vt;
        next_ext[i].table = tbl;
        next_ext[i].kindSym = s7_make_symbol(sc, vt->name);
        cached = s7_cons(sc, next_ext[i].kindSym, cached);
        s7_gc_protect_via_location(sc, cached, newCacheLoc);
    }

    for (uint32_t i = 0u; i < count; ++i)
    {
        const TrenchTableVTable *vt = next_ext[i].vt;
        if (!InitSchema(sc, next_ext, count, &next_ext[i].schema, vt->fields, vt->field_count))
        {
            for (uint32_t j = 0u; j < i; ++j)
                FreeSchema(&next_ext[j].schema);
            s7_gc_unprotect_at(sc, newCacheLoc);
            return false;
        }
        for (uint32_t f = 0u; f < next_ext[i].schema.count; ++f)
        {
            cached = s7_cons(sc, next_ext[i].schema.syms[f], cached);
            s7_gc_protect_via_location(sc, cached, newCacheLoc);
        }
    }

    for (uint32_t i = 0u; i < count; ++i)
    {
        const TrenchTableVTable *vt = next_ext[i].vt;
        char constName[128];
        FormatKindIdConst(vt->name, constName, sizeof constName);
        s7_define_variable(sc, constName, s7_make_integer(sc, (s7_int)vt->kind_id));
    }

    for (uint32_t i = 0u; i < sm->extCount; ++i)
        FreeSchema(&sm->ext[i].schema);
    memcpy(sm->ext, next_ext, sizeof sm->ext);
    sm->extCount = count;
    s7_gc_protect_via_location(sc, cached, sm->extCacheLoc);
    s7_gc_unprotect_at(sc, newCacheLoc);
    return true;
}

void TrenchScriptMealyBindCanvas(TrenchScriptMealy *sm, TrenchCanvas *canvas)
{
    if (sm)
        sm->canvas = canvas;
}

bool TrenchScriptMealyLoad(TrenchScriptMealy *sm, const char *path)
{
    if (!sm || !sm->sc || !path)
        return false;
    char resolved[512];
    const char *actual = CoreResolvePath(path, resolved, sizeof resolved);
    if (!actual)
        return false;
    bool prev_raised = sm->raised;
    sm->raised = false;
    s7_pointer load_args = s7_list(sm->sc, 2, s7_make_string(sm->sc, actual), sm->gameEnv);
    s7_int loadLoc = s7_gc_protect(sm->sc, load_args);
    s7_call(sm->sc, sm->loadProc, load_args);
    s7_gc_unprotect_at(sm->sc, loadLoc);
    bool ok = !sm->raised;
    sm->raised = prev_raised;
    return ok;
}

bool TrenchScriptMealyReload(TrenchScriptMealy *sm, const char *path)
{
    if (!sm || !sm->sc || !path || sm->active_ctx != NULL)
        return false;
    char resolved[512];
    const char *actual = CoreResolvePath(path, resolved, sizeof resolved);
    if (!actual)
        return false;
    s7_scheme *sc = sm->sc;
    /* A fresh environment to load into; only a clean load earns the swap. The world itself is
       never touched, so authoritative state persists through both success and failure. */
    s7_pointer fresh = s7_sublet(sc, s7_rootlet(sc), s7_nil(sc));
    s7_int freshLoc = s7_gc_protect(sc, fresh);
    bool prev_raised = sm->raised;
    sm->raised = false;
    s7_pointer reload_args = s7_list(sc, 2, s7_make_string(sc, actual), fresh);
    s7_int reloadLoc = s7_gc_protect(sc, reload_args);
    s7_call(sc, sm->loadProc, reload_args);
    s7_gc_unprotect_at(sc, reloadLoc);
    if (sm->raised)
    {
        sm->raised = prev_raised;
        s7_gc_unprotect_at(sc, freshLoc);
        return false;
    }
    sm->raised = prev_raised;
    /* Success: release the old environment and adopt the fresh one's protection in its place. */
    s7_gc_unprotect_at(sc, sm->gameEnvLoc);
    sm->gameEnv = fresh;
    sm->gameEnvLoc = freshLoc;
    return true;
}

bool TrenchScriptMealyEval(TrenchScriptMealy *sm, const char *code, char **out_answer)
{
    if (!sm || !sm->sc || !code)
        return false;
    s7_scheme *sc = sm->sc;
    bool prev_raised = sm->raised;
    sm->raised = false;
    /* Read every form from a string port and evaluate each in the game environment. No splice
       into a fixed buffer, so a trailing comment, several forms, or any length of input all read
       correctly; the first error stops and is reported, not unwound. */
    s7_pointer env = sm->gameEnv;
    s7_int envLoc = s7_gc_protect(sc, env);
    s7_pointer port = s7_open_input_string(sc, code);
    s7_int portLoc = s7_gc_protect(sc, port);
    s7_int formLoc = s7_gc_protect(sc, s7_nil(sc));
    s7_int argsLoc = s7_gc_protect(sc, s7_nil(sc));
    s7_int resultLoc = s7_gc_protect(sc, s7_unspecified(sc));
    s7_pointer result = s7_unspecified(sc);
    for (;;)
    {
        s7_pointer read_args = s7_list(sc, 1, port);
        s7_gc_protect_via_location(sc, read_args, argsLoc);
        s7_pointer form = s7_call(sc, sm->readProc, read_args);
        if (sm->raised) /* a read error, not the empty list: both come back as () */
            break;
        if (form == s7_eof_object(sc))
            break;
        s7_gc_protect_via_location(sc, form, formLoc);
        s7_pointer eval_args = s7_list(sc, 2, form, env);
        s7_gc_protect_via_location(sc, eval_args, argsLoc);
        result = s7_call(sc, sm->evalProc, eval_args);
        s7_gc_protect_via_location(sc, result, resultLoc);
        if (sm->raised)
            break;
    }
    s7_close_input_port(sc, port);
    s7_gc_unprotect_at(sc, argsLoc);
    s7_gc_unprotect_at(sc, portLoc);
    s7_gc_unprotect_at(sc, envLoc);
    s7_gc_unprotect_at(sc, formLoc);
    if (out_answer)
        *out_answer = s7_object_to_c_string(sc, result);
    bool ok = !sm->raised;
    sm->raised = prev_raised;
    s7_gc_unprotect_at(sc, resultLoc);
    return ok;
}

void TrenchScriptMealyClose(TrenchScriptMealy *sm)
{
    if (!sm)
        return;
    if (sm->world && sm->world->handler_user == sm)
    {
        sm->world->body_handler = NULL;
        sm->world->handler_user = NULL;
    }
    FreeSchema(&sm->bodySchema);
    FreeSchema(&sm->renderableSchema);
    FreeSchema(&sm->isoActorSchema);
    for (uint32_t i = 0u; i < sm->extCount; ++i)
        FreeSchema(&sm->ext[i].schema);
    if (sm->sc)
        s7_free(sm->sc);
    free(sm);
}
