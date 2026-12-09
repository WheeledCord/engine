/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

#include "script_s7.h"

#include "core/file.h"
#include "s7.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <unistd.h>

/* The Scheme frontend. Everything it knows about the engine comes from the binding table: the
   trampolines below are written by the same declaration file, and registering them is one loop.
   There is no engine call named anywhere in this file. */

typedef struct ScriptS7
{
    s7_scheme *scheme;
    ScriptHost *host;
    ScriptLanguage language;
    s7_int objectTag; // the Scheme type every engine object is
    /* Instance-scoped error state: a caught raise sets this, and the caller that began the work
       reads it back. Nothing here is a file-scope global any more. */
    bool raised;
    /* The environment game scripts define into and callbacks resolve against. A sublet of the
       rootlet, so the prelude and the binding table stay reachable, and swapped wholesale on a
       successful reload. Protected on its own so the swap can unprotect the old one. */
    s7_pointer gameEnv;
    s7_int gameEnvLoc;
    /* One protection holding every cached symbol and procedure below, for the interpreter's life. */
    s7_int cacheLoc;
    s7_pointer errorSym;       // engine-error
    s7_pointer outOfMemorySym; // out-of-memory
    s7_pointer invokeProc;     // engine-invoke
    s7_pointer invokeWithProc; // engine-invoke-with
    s7_pointer loadProc;       // engine-load
    s7_pointer readProc;       // engine-read
    s7_pointer evalProc;       // engine-eval
    /* Predicate symbols for s7_make_signature (it takes predicate names and #t, not procedures). */
    s7_pointer boolPred; // boolean?
    s7_pointer intPred;  // integer?
    s7_pointer realPred; // real?
    s7_pointer strPred;  // string?
    s7_pointer symPred;  // symbol?
    s7_pointer anyPred;  // #t
} ScriptS7;

static ScriptS7 state;

// A row's place in the table, so a trampoline finds its own declaration without searching by name.
#define SCRIPT_BINDING(id, name, result, help, types) SCRIPT_INDEX_##id,
enum
{
#include "script_api.def"
    SCRIPT_INDEX_COUNT
};
#undef SCRIPT_BINDING

// ---- engine objects as Scheme values ----------------------------------------------------------
/* A Scheme object holds only the handle, packed straight into the c_object's value pointer -- no
   heap allocation per wrapper. The engine owns the object's life; when Scheme lets go of its
   wrapper nothing is freed, and a wrapper kept past the object's end is refused by generation. */
#if UINTPTR_MAX >= UINT64_MAX
static void *PackObjectId(EngineObjectId id)
{
    return (void *)(uintptr_t)(((uint64_t)id.generation << 32) | id.index);
}
static EngineObjectId UnpackObjectId(void *value)
{
    uint64_t v = (uint64_t)(uintptr_t)value;
    return (EngineObjectId){(uint32_t)(v & 0xFFFFFFFFu), (uint32_t)(v >> 32)};
}
#else
/* On a 32-bit target the pointer is only 32 bits wide: 20 bits of index and 12 of generation,
   biased by one so generation zero still packs to a non-null pointer. */
static void *PackObjectId(EngineObjectId id)
{
    uint32_t v = (((id.generation + 1u) & 0x0FFFu) << 20) | (id.index & 0x000FFFFFu);
    return (void *)(uintptr_t)v;
}
static EngineObjectId UnpackObjectId(void *value)
{
    uint32_t v = (uint32_t)(uintptr_t)value;
    return (EngineObjectId){v & 0x000FFFFFu, ((v >> 20) & 0x0FFFu) - 1u};
}
#endif

static s7_pointer MakeObject(s7_scheme *sc, EngineObjectId id)
{
    if (EngineObjectIdIsNull(id))
        return s7_f(sc);
    return s7_make_c_object(sc, state.objectTag, PackObjectId(id));
}

static bool ObjectOf(s7_pointer p, EngineObjectId *out)
{
    if (!s7_is_c_object(p) || s7_c_object_type(p) != state.objectTag)
        return false;
    *out = UnpackObjectId(s7_c_object_value(p));
    return true;
}

static s7_pointer EngineError(s7_scheme *sc, const char *what, const char *why)
{
    char text[256];
    snprintf(text, sizeof text, "%s: %s", what, why ? why : "failed");
    return s7_error(sc, state.errorSym, s7_list(sc, 1, s7_make_string(sc, text)));
}

// ---- values -----------------------------------------------------------------------------------
static s7_pointer ToScheme(s7_scheme *sc, ScriptValue value)
{
    switch (value.type)
    {
        case SCRIPT_BOOL:
            return s7_make_boolean(sc, value.as.boolean);
        case SCRIPT_INT:
            return s7_make_integer(sc, value.as.integer);
        case SCRIPT_OBJECT:
            return MakeObject(sc, value.as.object);
        case SCRIPT_FLOAT:
            return s7_make_real(sc, value.as.number);
        case SCRIPT_VECTOR2:
            return s7_list(sc, 2, s7_make_real(sc, value.as.vector2.x),
                           s7_make_real(sc, value.as.vector2.y));
        case SCRIPT_VECTOR3:
            return s7_list(sc, 3, s7_make_real(sc, value.as.vector3.x),
                           s7_make_real(sc, value.as.vector3.y),
                           s7_make_real(sc, value.as.vector3.z));
        case SCRIPT_STRING:
            return s7_make_string(sc, value.as.string ? value.as.string : "");
        default:
            return s7_unspecified(sc);
    }
}

static bool Number(s7_scheme *sc, s7_pointer p, double *out)
{
    (void)sc;
    if (s7_is_integer(p))
        *out = (double)s7_integer(p);
    else if (s7_is_real(p))
        *out = s7_real(p);
    else
        return false;
    return true;
}

// A vector value is a list or a vector of numbers, whichever the script finds natural to write.
static bool Numbers(s7_scheme *sc, s7_pointer p, double *out, int wanted)
{
    if (s7_is_vector(p) && s7_vector_length(p) == wanted)
    {
        for (int i = 0; i < wanted; i++)
            if (!Number(sc, s7_vector_ref(sc, p, i), &out[i]))
                return false;
        return true;
    }
    if (!s7_is_list(sc, p) || s7_list_length(sc, p) != wanted)
        return false;
    for (int i = 0; i < wanted; i++)
        if (!Number(sc, s7_list_ref(sc, p, i), &out[i]))
            return false;
    return true;
}

static bool FromScheme(s7_scheme *sc, s7_pointer p, ScriptType wanted, ScriptValue *out)
{
    double numbers[3] = {0, 0, 0};
    switch (wanted)
    {
        case SCRIPT_BOOL:
            *out = ScriptBool(s7_boolean(sc, p));
            return true;
        case SCRIPT_INT:
        {
            /* Take the integer straight from s7, not through a double: a colour like #xff0000ff
               is larger than INT32_MAX, and casting such a double to int is undefined. Reinterpret
               the low 32 bits instead, which is the two's-complement value the engine means. */
            if (s7_is_integer(p))
            {
                s7_int iv = s7_integer(p);
                uint32_t u32 = (uint32_t)(uint64_t)iv;
                int32_t i32;
                memcpy(&i32, &u32, sizeof i32);
                *out = ScriptInt(i32);
                return true;
            }
            if (s7_is_real(p))
            {
                double d = s7_real(p);
                int32_t i32;
                if (d >= 2147483647.0)
                    i32 = INT32_MAX;
                else if (d <= -2147483648.0)
                    i32 = INT32_MIN;
                else
                    i32 = (int32_t)d;
                *out = ScriptInt(i32);
                return true;
            }
            return false;
        }
        case SCRIPT_OBJECT:
        {
            EngineObjectId id = ENGINE_OBJECT_NULL;
            if (p != s7_f(sc) && !ObjectOf(p, &id))
                return false;
            *out = ScriptObject(id);
            return true;
        }
        case SCRIPT_FLOAT:
            if (!Number(sc, p, numbers))
                return false;
            *out = ScriptFloat((float)numbers[0]);
            return true;
        case SCRIPT_VECTOR2:
            if (!Numbers(sc, p, numbers, 2))
                return false;
            *out = ScriptVector2((Vector2){(float)numbers[0], (float)numbers[1]});
            return true;
        case SCRIPT_VECTOR3:
            if (!Numbers(sc, p, numbers, 3))
                return false;
            *out = ScriptVector3(
                (Vector3){(float)numbers[0], (float)numbers[1], (float)numbers[2]});
            return true;
        case SCRIPT_STRING:
            if (!s7_is_string(p))
                return false;
            *out = ScriptString(s7_string(p));
            return true;
        default:
            *out = ScriptNone();
            return true;
    }
}

// ---- one dispatcher, one trampoline per row ---------------------------------------------------
static s7_pointer Dispatch(s7_scheme *sc, int index, s7_pointer args)
{
    const ScriptBinding *binding = ScriptBindingAt(state.host, index);
    if (!binding)
        return s7_error(sc, state.errorSym,
                        s7_list(sc, 1, s7_make_string(sc, "no such engine call")));
    ScriptValue values[8];
    int count = (int)s7_list_length(sc, args);
    if (count > (int)(sizeof values / sizeof values[0]))
        return s7_error(sc, state.errorSym,
                        s7_list(sc, 1, s7_make_string(sc, "too many arguments")));
    for (int i = 0; i < count && i < binding->argumentCount; i++)
        if (!FromScheme(sc, s7_list_ref(sc, args, i), binding->arguments[i], &values[i]))
            return s7_wrong_type_arg_error(sc, binding->name, i + 1, s7_list_ref(sc, args, i),
                                           ScriptTypeName(binding->arguments[i]));
    ScriptValue result = ScriptNone();
    const char *message = "wrong arguments";
    if (!ScriptInvoke(state.host, binding, values, count, &result, &message))
        return s7_error(sc, state.errorSym,
                        s7_list(sc, 1, s7_make_string(sc, message)));
    return ToScheme(sc, result);
}

#define SCRIPT_BINDING(id, name, result, help, types)                                              \
    static s7_pointer S7_##id(s7_scheme *sc, s7_pointer args)                                      \
    {                                                                                              \
        return Dispatch(sc, SCRIPT_INDEX_##id, args);                                              \
    }
#include "script_api.def"
#undef SCRIPT_BINDING

/* A game's own calls are not known when this is compiled, so a pool of trampolines waits for them.
   Each one carries its place in the table, which is the engine's rows followed by the game's. */
#define S7_ADDED(i)                                                                                \
    static s7_pointer S7_added##i(s7_scheme *sc, s7_pointer args)                                  \
    {                                                                                              \
        return Dispatch(sc, SCRIPT_INDEX_COUNT + i, args);                                         \
    }
S7_ADDED(0) S7_ADDED(1) S7_ADDED(2) S7_ADDED(3) S7_ADDED(4) S7_ADDED(5) S7_ADDED(6) S7_ADDED(7)
S7_ADDED(8) S7_ADDED(9) S7_ADDED(10) S7_ADDED(11) S7_ADDED(12) S7_ADDED(13) S7_ADDED(14) S7_ADDED(15)
S7_ADDED(16) S7_ADDED(17) S7_ADDED(18) S7_ADDED(19) S7_ADDED(20) S7_ADDED(21) S7_ADDED(22) S7_ADDED(23)
S7_ADDED(24) S7_ADDED(25) S7_ADDED(26) S7_ADDED(27) S7_ADDED(28) S7_ADDED(29) S7_ADDED(30) S7_ADDED(31)
#undef S7_ADDED
static const s7_function addedTrampolines[] = {S7_added0, S7_added1, S7_added2, S7_added3, S7_added4, S7_added5, S7_added6, S7_added7, S7_added8, S7_added9, S7_added10, S7_added11, S7_added12, S7_added13, S7_added14, S7_added15, S7_added16, S7_added17, S7_added18, S7_added19, S7_added20, S7_added21, S7_added22, S7_added23, S7_added24, S7_added25, S7_added26, S7_added27, S7_added28, S7_added29, S7_added30, S7_added31};

// ---- typed signatures -------------------------------------------------------------------------
/* s7_make_signature wants the result predicate first, then one predicate per argument. A predicate
   is a symbol naming it (integer?, boolean?, ...) or #t for "any". Objects may be #f and vectors are
   lists, so those rows accept anything and let Dispatch/ScriptInvoke do the exact checking. */
static s7_pointer TypePred(ScriptType type)
{
    switch (type)
    {
        case SCRIPT_BOOL:
            return state.boolPred;
        case SCRIPT_INT:
            return state.intPred;
        case SCRIPT_FLOAT:
            return state.realPred;
        case SCRIPT_STRING:
            return state.strPred;
        default:
            return state.anyPred;
    }
}

static s7_pointer BindingSignature(s7_scheme *sc, const ScriptBinding *b)
{
    s7_pointer r = TypePred(b->result);
    switch (b->argumentCount)
    {
        case 0:
            return s7_make_signature(sc, 1, r);
        case 1:
            return s7_make_signature(sc, 2, r, TypePred(b->arguments[0]));
        case 2:
            return s7_make_signature(sc, 3, r, TypePred(b->arguments[0]), TypePred(b->arguments[1]));
        case 3:
            return s7_make_signature(sc, 4, r, TypePred(b->arguments[0]), TypePred(b->arguments[1]),
                                     TypePred(b->arguments[2]));
        case 4:
            return s7_make_signature(sc, 5, r, TypePred(b->arguments[0]), TypePred(b->arguments[1]),
                                     TypePred(b->arguments[2]), TypePred(b->arguments[3]));
        case 5:
            return s7_make_signature(sc, 6, r, TypePred(b->arguments[0]), TypePred(b->arguments[1]),
                                     TypePred(b->arguments[2]), TypePred(b->arguments[3]),
                                     TypePred(b->arguments[4]));
        case 6:
            return s7_make_signature(sc, 7, r, TypePred(b->arguments[0]), TypePred(b->arguments[1]),
                                     TypePred(b->arguments[2]), TypePred(b->arguments[3]),
                                     TypePred(b->arguments[4]), TypePred(b->arguments[5]));
        case 7:
            return s7_make_signature(sc, 8, r, TypePred(b->arguments[0]), TypePred(b->arguments[1]),
                                     TypePred(b->arguments[2]), TypePred(b->arguments[3]),
                                     TypePred(b->arguments[4]), TypePred(b->arguments[5]),
                                     TypePred(b->arguments[6]));
        case 8:
            return s7_make_signature(sc, 9, r, TypePred(b->arguments[0]), TypePred(b->arguments[1]),
                                     TypePred(b->arguments[2]), TypePred(b->arguments[3]),
                                     TypePred(b->arguments[4]), TypePred(b->arguments[5]),
                                     TypePred(b->arguments[6]), TypePred(b->arguments[7]));
        default:
            return s7_make_signature(sc, 1, r);
    }
}

// define-entity is sugar over the class-* rows, not an engine call of its own: the shape of a
// declaration is a language's business, and every frontend spells it its own way.
static const char *prelude =
    "(begin\n"
    "(define (define-entity name fields events)\n"
    "  (class-new name)\n"
    "  (for-each (lambda (field) (class-field name (car field) (cadr field))) fields)\n"
    "  (for-each (lambda (event) (class-on name (car event) (cadr event))) events)\n"
    "  (class-done name))\n"
    "(define (vec x y) (list x y))\n"
    "(define (vec-x v) (car v))\n"
    "(define (vec-y v) (cadr v))\n"
    "(define (vec* v k) (list (* (car v) k) (* (cadr v) k)))\n"
    "(define (vec+ a b) (list (+ (car a) (car b)) (+ (cadr a) (cadr b))))\n"
    ";; A callback is handed its entity when it takes an argument, and caught so a mistake in it is\n"
    ";; reported rather than unwinding the engine.\n"
    "(define (engine-invoke f self)\n"
    "  (catch #t (lambda () (if (eqv? (cdr (arity f)) 0) (f) (f self))) engine-on-error))\n"
    "(define (engine-invoke-with f args)\n"
    "  (catch #t (lambda () (apply f args)) engine-on-error))\n"
    ";; Loading, reading and evaluating are caught the same way, so a bad file or a bad form is\n"
    ";; reported through engine-on-error (which sets the instance's raised flag) instead of\n"
    ";; unwinding past the C caller. engine-load-file is the C trampoline over s7_load_with_environment.\n"
    "(define (engine-load path env)\n"
    "  (catch #t (lambda () (engine-load-file path env)) engine-on-error))\n"
    "(define (engine-read port)\n"
    "  (catch #t (lambda () (read port)) engine-on-error))\n"
    "(define (engine-eval form env)\n"
    "  (catch #t (lambda () (eval form env)) engine-on-error))\n"
    ")\n";

// A script that raises is reported and carried on from, rather than taking the program with it.
static s7_pointer OnError(s7_scheme *sc, s7_pointer args)
{
    state.raised = true;
    char *text = s7_object_to_c_string(sc, args);
    TraceLog(LOG_ERROR, "Script: %s", text ? text : "error");
    free(text);
    return s7_nil(sc);
}

static bool CallFunction(void *user, const char *function, EngineObjectId self)
{
    ScriptS7 *s7 = user;
    s7_scheme *sc = s7->scheme;
    // The game's environment first, so a reload's redefinitions win; the rootlet is the fallback.
    s7_pointer fn = s7_let_ref(sc, s7->gameEnv, s7_make_symbol(sc, function));
    if (fn == s7_undefined(sc))
        fn = s7_name_to_value(sc, function);
    if (!s7_is_procedure(fn))
    {
        TraceLog(LOG_ERROR, "Script: %s is not defined", function);
        return false;
    }
    s7->raised = false;
    s7_call(sc, s7->invokeProc, s7_list(sc, 2, fn, MakeObject(sc, self)));
    return !s7->raised;
}

// ---- the object protocol ----------------------------------------------------------------------
static const EngineType *LiveType(EngineObjectId id)
{
    return state.host ? EngineObjectTypeOf(&state.host->objects, id) : NULL;
}

// Scheme arguments to engine values, checked against the types the engine declared for them.
static s7_pointer ConvertArguments(s7_scheme *sc, const char *what, s7_pointer list,
                                   const EngineValueType *wanted, int declared, EngineValue *out,
                                   int *count)
{
    int given = (int)s7_list_length(sc, list);
    if (given > declared)
        return EngineError(sc, what, "too many arguments");
    for (int i = 0; i < given; i++, list = s7_cdr(list))
        if (!FromScheme(sc, s7_car(list), wanted[i], &out[i]))
            return s7_wrong_type_arg_error(sc, what, i + 1, s7_car(list), ScriptTypeName(wanted[i]));
    *count = given;
    return NULL;
}

static const char *NameOf(s7_pointer p)
{
    if (s7_is_symbol(p))
        return s7_symbol_name(p);
    return s7_is_string(p) ? s7_string(p) : NULL;
}

// (obj 'property) reads it; (obj 'method args...) calls it.
static s7_pointer ObjectRef(s7_scheme *sc, s7_pointer args)
{
    EngineObjectId id;
    ObjectOf(s7_car(args), &id);
    const EngineType *type = LiveType(id);
    if (!type)
        return EngineError(sc, "object", "that object no longer exists");
    if (s7_is_null(sc, s7_cdr(args)))
        return EngineError(sc, type->name, "say which property or method");
    const char *name = NameOf(s7_cadr(args));
    if (!name)
        return s7_wrong_type_arg_error(sc, type->name, 2, s7_cadr(args), "a symbol");
    s7_pointer rest = s7_cddr(args);
    const char *error = NULL;
    if (s7_is_null(sc, rest) && EngineTypeProperty(type, name))
    {
        EngineValue value;
        if (!EngineObjectGet(&state.host->objects, id, name, &value, &error))
            return EngineError(sc, name, error);
        return ToScheme(sc, value);
    }
    const EngineMethod *method = EngineTypeMethod(type, name);
    if (!method)
        return EngineError(sc, name, "that object has no property or method of that name");
    EngineValue values[ENGINE_METHOD_ARGUMENTS];
    int count = 0;
    s7_pointer failed = ConvertArguments(sc, name, rest, method->arguments, method->argumentCount,
                                         values, &count);
    if (failed)
        return failed;
    EngineValue result = EngineNone();
    if (!EngineObjectCall(&state.host->objects, id, name, values, count, &result, &error))
        return EngineError(sc, name, error);
    return ToScheme(sc, result);
}

// (set! (obj 'property) value)
static s7_pointer ObjectSet(s7_scheme *sc, s7_pointer args)
{
    EngineObjectId id;
    ObjectOf(s7_car(args), &id);
    const EngineType *type = LiveType(id);
    if (!type)
        return EngineError(sc, "object", "that object no longer exists");
    if (s7_list_length(sc, args) != 3)
        return EngineError(sc, type->name, "set! takes one property and one value");
    const char *name = NameOf(s7_cadr(args));
    const EngineProperty *property = name ? EngineTypeProperty(type, name) : NULL;
    if (!property)
        return EngineError(sc, name ? name : type->name, "that object has no property of that name");
    EngineValue value;
    s7_pointer given = s7_caddr(args);
    if (!FromScheme(sc, given, property->type, &value))
        return s7_wrong_type_arg_error(sc, name, 3, given, ScriptTypeName(property->type));
    const char *error = NULL;
    if (!EngineObjectSet(&state.host->objects, id, name, &value, &error))
        return EngineError(sc, name, error);
    return given;
}

static s7_pointer ObjectToString(s7_scheme *sc, s7_pointer args)
{
    EngineObjectId id;
    ObjectOf(s7_car(args), &id);
    const EngineType *type = LiveType(id);
    char text[96];
    snprintf(text, sizeof text, "#<%s %u>", type ? type->name : "ended-object", (unsigned)id.index);
    return s7_make_string(sc, text);
}

static s7_pointer ObjectIsEqual(s7_scheme *sc, s7_pointer args)
{
    EngineObjectId a, b;
    return s7_make_boolean(sc, ObjectOf(s7_car(args), &a) && ObjectOf(s7_cadr(args), &b) &&
                                   a.index == b.index && a.generation == b.generation);
}

// (make 'type args...)
static s7_pointer SchemeMake(s7_scheme *sc, s7_pointer args)
{
    const char *name = NameOf(s7_car(args));
    const EngineType *type = name && state.host ? EngineObjectsTypeNamed(&state.host->objects, name) : NULL;
    if (!type)
        return EngineError(sc, "make", "there is no object type of that name");
    EngineValue values[ENGINE_METHOD_ARGUMENTS];
    int count = 0;
    s7_pointer failed = ConvertArguments(sc, type->name, s7_cdr(args), type->createArguments,
                                         type->createArgumentCount, values, &count);
    if (failed)
        return failed;
    const char *error = NULL;
    EngineObjectId id = EngineObjectCreate(&state.host->objects, type, values, count, &error);
    if (EngineObjectIdIsNull(id))
        return EngineError(sc, type->name, error);
    return MakeObject(sc, id);
}

// (free! obj): an entity leaves the world, anything else ends. #f when it had already gone.
static s7_pointer SchemeFree(s7_scheme *sc, s7_pointer args)
{
    EngineObjectId id;
    if (!ObjectOf(s7_car(args), &id))
        return s7_wrong_type_arg_error(sc, "free!", 1, s7_car(args), "an engine object");
    ScriptEntity *entity = EngineObjectData(&state.host->objects, id, &ScriptEntityType);
    if (entity)
        return s7_make_boolean(sc, EntityDestroy(state.host->world, entity->entity));
    return s7_make_boolean(sc, EngineObjectDestroy(&state.host->objects, id));
}

static s7_pointer SchemeAlive(s7_scheme *sc, s7_pointer args)
{
    EngineObjectId id;
    return s7_make_boolean(sc, ObjectOf(s7_car(args), &id) && LiveType(id) != NULL);
}

static s7_pointer SchemeIsObject(s7_scheme *sc, s7_pointer args)
{
    EngineObjectId id;
    return s7_make_boolean(sc, ObjectOf(s7_car(args), &id));
}

static s7_pointer SchemeObjectType(s7_scheme *sc, s7_pointer args)
{
    EngineObjectId id;
    const EngineType *type = ObjectOf(s7_car(args), &id) ? LiveType(id) : NULL;
    return type ? s7_make_symbol(sc, type->name) : s7_f(sc);
}

// What a type can do, gathered up its parents, for looking around at the REPL.
static s7_pointer SchemeMembers(s7_scheme *sc, s7_pointer args, bool methods)
{
    EngineObjectId id;
    const EngineType *type = ObjectOf(s7_car(args), &id) ? LiveType(id) : NULL;
    if (!type)
        return s7_wrong_type_arg_error(sc, methods ? "methods" : "properties", 1, s7_car(args),
                                       "a live engine object");
    s7_pointer list = s7_nil(sc);
    for (; type; type = type->parent)
    {
        int count = methods ? type->methodCount : type->propertyCount;
        for (int i = count - 1; i >= 0; i--)
            list = s7_cons(sc, s7_make_symbol(sc, methods ? type->methods[i].name : type->properties[i].name), list);
    }
    return list;
}
static s7_pointer SchemeProperties(s7_scheme *sc, s7_pointer args) { return SchemeMembers(sc, args, false); }
static s7_pointer SchemeMethods(s7_scheme *sc, s7_pointer args) { return SchemeMembers(sc, args, true); }

// ---- signals ----------------------------------------------------------------------------------
typedef struct ScriptS7Handler
{
    s7_scheme *scheme; // the interpreter the procedure lives in, which may have closed since
    s7_int protection;
    s7_pointer procedure;
} ScriptS7Handler;

static void SchemeSignal(void *user, EngineObjects *objects, EngineObjectId sender,
                         const EngineValue *arguments, int count)
{
    (void)objects; (void)sender;
    ScriptS7Handler *handler = user;
    s7_scheme *sc = handler->scheme;
    if (sc != state.scheme)
        return;
    s7_pointer list = s7_nil(sc);
    for (int i = count - 1; i >= 0; i--)
        list = s7_cons(sc, ToScheme(sc, arguments[i]), list);
    s7_call(sc, state.invokeWithProc, s7_list(sc, 2, handler->procedure, list));
}

static void SchemeRelease(void *user)
{
    ScriptS7Handler *handler = user;
    if (handler->scheme && handler->scheme == state.scheme)
        s7_gc_unprotect_at(handler->scheme, handler->protection);
    free(handler);
}

// (connect! obj 'signal procedure): a positive id to disconnect! with.
static s7_pointer SchemeConnect(s7_scheme *sc, s7_pointer args)
{
    EngineObjectId id;
    if (!ObjectOf(s7_car(args), &id))
        return s7_wrong_type_arg_error(sc, "connect!", 1, s7_car(args), "an engine object");
    const char *signal = NameOf(s7_cadr(args));
    s7_pointer procedure = s7_caddr(args);
    if (!signal)
        return s7_wrong_type_arg_error(sc, "connect!", 2, s7_cadr(args), "a symbol");
    if (!s7_is_procedure(procedure))
        return s7_wrong_type_arg_error(sc, "connect!", 3, procedure, "a procedure");
    ScriptS7Handler *handler = malloc(sizeof *handler);
    if (!handler)
        return s7_error(sc, state.outOfMemorySym, s7_nil(sc));
    *handler = (ScriptS7Handler){sc, s7_gc_protect(sc, procedure), procedure};
    int connection = EngineObjectConnect(&state.host->objects, id, signal, SchemeSignal, handler,
                                         SchemeRelease);
    if (!connection)
        return EngineError(sc, signal, LiveType(id) ? "that object has no signal of that name"
                                                   : "that object no longer exists");
    return s7_make_integer(sc, connection);
}

static s7_pointer SchemeDisconnect(s7_scheme *sc, s7_pointer args)
{
    if (!s7_is_integer(s7_car(args)))
        return s7_wrong_type_arg_error(sc, "disconnect!", 1, s7_car(args), "a connection id");
    return s7_make_boolean(sc, EngineObjectDisconnect(&state.host->objects, (int)s7_integer(s7_car(args))));
}

// The C side of loading: s7_load_with_environment returns NULL only when the file cannot be opened.
// A Scheme error during the load is caught by the engine-load wrapper above, not here.
static s7_pointer EngineLoadFile(s7_scheme *sc, s7_pointer args)
{
    s7_pointer pathArg = s7_car(args);
    if (!s7_is_string(pathArg))
        return s7_wrong_type_arg_error(sc, "engine-load-file", 1, pathArg, "a string");
    s7_pointer result = s7_load_with_environment(sc, s7_string(pathArg), s7_cadr(args));
    if (!result)
        return EngineError(sc, "load", "could not open the file");
    return result;
}

bool ScriptS7DefineObject(const char *name, EngineObjectId object)
{
    if (!state.scheme || !name || !state.host || !EngineObjectTypeOf(&state.host->objects, object))
        return false;
    // The rootlet, not the game environment: a named object a game handed over must survive a reload.
    s7_define_variable(state.scheme, name, MakeObject(state.scheme, object));
    return true;
}

bool ScriptS7Open(ScriptHost *host)
{
    if (!host || state.scheme)
        return false;
    state.scheme = s7_init();
    if (!state.scheme)
        return false;
    s7_scheme *sc = state.scheme;
    state.host = host;
    state.language = (ScriptLanguage){"s7", &state, CallFunction};

    // Every engine object is one Scheme type, applicable and settable. The handle is packed into the
    // value pointer, so there is nothing to free when a wrapper is collected (the default is a no-op).
    state.objectTag = s7_make_c_type(sc, "engine-object");
    s7_c_type_set_ref(sc, state.objectTag, ObjectRef);
    s7_c_type_set_set(sc, state.objectTag, ObjectSet);
    s7_c_type_set_to_string(sc, state.objectTag, ObjectToString);
    s7_c_type_set_is_equal(sc, state.objectTag, ObjectIsEqual);

    // Cache the symbols and predicate names the rest of the frontend reaches for, and protect them
    // before anything that might collect runs. The procedures join the same protection after the
    // prelude defines them.
    state.errorSym = s7_make_symbol(sc, "engine-error");
    state.outOfMemorySym = s7_make_symbol(sc, "out-of-memory");
    state.boolPred = s7_make_symbol(sc, "boolean?");
    state.intPred = s7_make_symbol(sc, "integer?");
    state.realPred = s7_make_symbol(sc, "real?");
    state.strPred = s7_make_symbol(sc, "string?");
    state.symPred = s7_make_symbol(sc, "symbol?");
    state.anyPred = s7_t(sc);
    state.cacheLoc = s7_gc_protect(sc, s7_list(sc, 8, state.errorSym, state.outOfMemorySym,
                                               state.boolPred, state.intPred, state.realPred,
                                               state.strPred, state.symPred, state.anyPred));

    static const s7_function trampolines[] = {
#define SCRIPT_BINDING(id, name, result, help, types) S7_##id,
#include "script_api.def"
#undef SCRIPT_BINDING
    };
    int count = ScriptBindingCount(host);
    if (count > SCRIPT_INDEX_COUNT + (int)(sizeof addedTrampolines / sizeof addedTrampolines[0]))
    {
        TraceLog(LOG_ERROR, "Script: more added calls than there are trampolines for them");
        return false;
    }
    // The whole frontend: every row, the engine's and the game's, registered the way Scheme wants.
    // Unsafe-typed: each carries its declared signature, and takes a fresh argument list so a signal
    // callback re-entering the same call cannot clobber a shared one.
    for (int i = 0; i < count; i++)
    {
        const ScriptBinding *binding = ScriptBindingAt(host, i);
        s7_function trampoline = i < SCRIPT_INDEX_COUNT ? trampolines[i]
                                                        : addedTrampolines[i - SCRIPT_INDEX_COUNT];
        s7_define_unsafe_typed_function(sc, binding->name, trampoline, binding->argumentCount, 0,
                                        false, binding->help, BindingSignature(sc, binding));
    }
    s7_define_function(sc, "engine-on-error", OnError, 0, 0, true,
                       "reports a script error and lets the engine carry on");
    s7_define_function(sc, "make", SchemeMake, 1, 0, true,
                       "(make 'type args...) makes an engine object: camera2d, timer, mover...");
    s7_define_function(sc, "free!", SchemeFree, 1, 0, false,
                       "(free! obj) ends an object; an entity leaves the world");
    s7_define_typed_function(sc, "alive?", SchemeAlive, 1, 0, false,
                             "(alive? obj) whether an object still exists",
                             s7_make_signature(sc, 2, state.boolPred, state.anyPred));
    s7_define_typed_function(sc, "object?", SchemeIsObject, 1, 0, false,
                             "(object? x) whether x is an engine object, alive or not",
                             s7_make_signature(sc, 2, state.boolPred, state.anyPred));
    s7_define_typed_function(sc, "object-type", SchemeObjectType, 1, 0, false,
                             "(object-type obj) the type's name as a symbol, #f once it has ended",
                             s7_make_signature(sc, 2, state.anyPred, state.anyPred));
    s7_define_function(sc, "properties", SchemeProperties, 1, 0, false,
                       "(properties obj) every property it has, its parents' included");
    s7_define_function(sc, "methods", SchemeMethods, 1, 0, false,
                       "(methods obj) every method it has, its parents' included");
    s7_define_function(sc, "connect!", SchemeConnect, 3, 0, false,
                       "(connect! obj 'signal procedure) call procedure with the signal's values");
    s7_define_function(sc, "disconnect!", SchemeDisconnect, 1, 0, false,
                       "(disconnect! id) stop a connection connect! made");
    s7_define_function(sc, "engine-load-file", EngineLoadFile, 2, 0, false,
                       "(engine-load-file path env) load a file into env; the caught side of engine-load");
    s7_eval_c_string(sc, prelude);

    // Cache the prelude's procedures alongside the symbols, in the one protection.
    state.invokeProc = s7_name_to_value(sc, "engine-invoke");
    state.invokeWithProc = s7_name_to_value(sc, "engine-invoke-with");
    state.loadProc = s7_name_to_value(sc, "engine-load");
    state.readProc = s7_name_to_value(sc, "engine-read");
    state.evalProc = s7_name_to_value(sc, "engine-eval");
    s7_gc_protect_via_location(sc,
                               s7_list(sc, 13, state.errorSym, state.outOfMemorySym,
                                       state.invokeProc, state.invokeWithProc, state.loadProc,
                                       state.readProc, state.evalProc, state.boolPred, state.intPred,
                                       state.realPred, state.strPred, state.symPred, state.anyPred),
                               state.cacheLoc);

    // The game's own environment: a sublet of the rootlet, so the prelude and the table stay reachable.
    state.gameEnv = s7_sublet(sc, s7_rootlet(sc), s7_nil(sc));
    state.gameEnvLoc = s7_gc_protect(sc, state.gameEnv);

    ScriptHostUseLanguage(host, &state.language);
    return true;
}

// Loads a file into the game's environment, reporting a failure rather than unwinding.
bool ScriptS7Load(ScriptHost *host, const char *path)
{
    if (!state.scheme || !path)
        return false;
    (void)host;
    char resolved[512];
    const char *actual = CoreResolvePath(path, resolved, sizeof resolved);
    if (!actual)
    {
        TraceLog(LOG_ERROR, "Script: could not load %s", path);
        return false;
    }
    state.raised = false;
    s7_call(state.scheme, state.loadProc,
            s7_list(state.scheme, 2, s7_make_string(state.scheme, actual), state.gameEnv));
    if (state.raised)
    {
        TraceLog(LOG_ERROR, "Script: could not load %s", path);
        return false;
    }
    return true;
}

bool ScriptS7Reload(ScriptHost *host, const char *path)
{
    if (!state.scheme || !path)
        return false;
    (void)host;
    char resolved[512];
    const char *actual = CoreResolvePath(path, resolved, sizeof resolved);
    if (!actual)
    {
        TraceLog(LOG_ERROR, "Script: could not reload %s", path);
        return false;
    }
    s7_scheme *sc = state.scheme;
    // A fresh environment to load into; only a clean load earns the swap.
    s7_pointer fresh = s7_sublet(sc, s7_rootlet(sc), s7_nil(sc));
    s7_int freshLoc = s7_gc_protect(sc, fresh);
    state.raised = false;
    s7_call(sc, state.loadProc, s7_list(sc, 2, s7_make_string(sc, actual), fresh));
    if (state.raised)
    {
        s7_gc_unprotect_at(sc, freshLoc);
        TraceLog(LOG_ERROR, "Script: reload of %s failed; keeping the previous environment", path);
        return false;
    }
    // Success: release the old environment and adopt the fresh one's protection in its place.
    s7_gc_unprotect_at(sc, state.gameEnvLoc);
    state.gameEnv = fresh;
    state.gameEnvLoc = freshLoc;
    return true;
}

bool ScriptS7Eval(const char *text, char **answer)
{
    if (!state.scheme || !text)
        return false;
    s7_scheme *sc = state.scheme;
    state.raised = false;
    // Read every form from a string port and evaluate each in the game's environment. No splice into
    // a fixed buffer, so a trailing comment, several forms, or any length of input all read correctly.
    s7_pointer port = s7_open_input_string(sc, text);
    s7_int portLoc = s7_gc_protect(sc, port);
    s7_int formLoc = s7_gc_protect(sc, s7_nil(sc));
    s7_int resultLoc = s7_gc_protect(sc, s7_unspecified(sc));
    s7_pointer result = s7_unspecified(sc);
    for (;;)
    {
        s7_pointer form = s7_call(sc, state.readProc, s7_list(sc, 1, port));
        if (state.raised) // a read error, not the empty list: both come back as ()
            break;
        if (form == s7_eof_object(sc))
            break;
        s7_gc_protect_via_location(sc, form, formLoc);
        result = s7_call(sc, state.evalProc, s7_list(sc, 2, form, state.gameEnv));
        s7_gc_protect_via_location(sc, result, resultLoc);
        if (state.raised)
            break;
    }
    s7_close_input_port(sc, port);
    s7_gc_unprotect_at(sc, portLoc);
    s7_gc_unprotect_at(sc, formLoc);
    if (answer)
        *answer = s7_object_to_c_string(sc, result);
    bool ok = !state.raised;
    s7_gc_unprotect_at(sc, resultLoc);
    return ok;
}

// A REPL against the world as it runs: whatever has been typed is evaluated between frames, so a
// definition or a spawn takes effect in the world already on screen.
void ScriptS7Repl(ScriptHost *host)
{
    (void)host;
    if (!state.scheme)
        return;
    // The prompt belongs to the REPL, and it waits until the window is up: raylib says a great deal
    // while it starts, and anything printed before that scrolls away unseen.
    static bool greeted;
    if (!greeted)
    {
        greeted = true;
        printf("\ns7 REPL on the running world. Try (spawn \"mover\" (vec 200 200))\n> ");
        fflush(stdout);
    }
    for (;;)
    {
        fd_set readable;
        FD_ZERO(&readable);
        FD_SET(STDIN_FILENO, &readable);
        struct timeval nothing = {0, 0};
        if (select(STDIN_FILENO + 1, &readable, NULL, NULL, &nothing) <= 0)
            return;
        char line[512];
        if (!fgets(line, sizeof line, stdin))
            return;
        if (strspn(line, " \t\r\n") == strlen(line))
            continue;
        char *answer = NULL;
        ScriptS7Eval(line, &answer);
        printf("%s\n> ", answer ? answer : "");
        fflush(stdout);
        free(answer);
    }
}

void ScriptS7Close(void)
{
    if (state.scheme)
        s7_free(state.scheme);
    state = (ScriptS7){0};
}
