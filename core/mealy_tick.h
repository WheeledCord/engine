/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */
#ifndef CORE_MEALY_TICK_H
#define CORE_MEALY_TICK_H

#include "core/trench_verified.h"
#include "core/trench_schema_gen.h"

#ifdef __cplusplus
extern "C" {
#endif

#define TRENCH_MAX_HIERARCHY_DEPTH 8u
#define TRENCH_SNAPSHOT_RING_SIZE 32u
#define TRENCH_CMD_QUEUE_CAP 2048u
#define TRENCH_FX_QUEUE_CAP 1024u
#define TRENCH_MAX_EXT_TABLES 8u

typedef struct TrenchInputCmd {
    uint32_t tick;
    uint16_t player_id;
    uint16_t buttons;
    int32_t move_x_q10;
    int32_t move_y_q10;
    float yaw;
    float pitch;
} TrenchInputCmd;

typedef enum TrenchCmdType {
    TRENCH_CMD_SEND = 0,
    TRENCH_CMD_SPAWN_BODY = 1,
    TRENCH_CMD_DESTROY_BODY = 2,
    TRENCH_CMD_REPARENT_BODY = 3,
    TRENCH_CMD_SPAWN_RENDERABLE = 4,
    TRENCH_CMD_SPAWN_ISO_ACTOR = 5
} TrenchCmdType;

typedef struct TrenchCmd {
    uint8_t type;
    uint32_t seq;
    uint32_t sender;
    uint32_t target;
    uint32_t arg0;
    int32_t arg1;
    int32_t arg2;
    int32_t arg3;
} TrenchCmd;

typedef struct TrenchFxEvent {
    uint16_t fx_type;
    uint16_t flags;
    uint32_t source;
    int32_t pos_x_q10;
    int32_t pos_y_q10;
    int32_t pos_z_q10;
    float param;
} TrenchFxEvent;

typedef struct TrenchRowCtx TrenchRowCtx;
typedef struct TrenchWorld TrenchWorld;

typedef void (*TrenchBodyHandlerFn)(TrenchRowCtx *ctx, uint32_t self_handle, uint32_t slot);

/* Row-isolated context passed to Stratum 2 reactive handlers.
 * Exposes ONLY row `slot` and append-only command/FX output queues. */
struct TrenchRowCtx {
    uint32_t tick;
    int32_t dt_q10;
    uint32_t self_handle;
    uint32_t slot;
    uint32_t parent;
    uint8_t depth;
    bool has_inbox;
    bool timer_fired;
    /* Tag of the SEND that woke this row (arg0 of the command); 0 when timer-only. */
    uint32_t inbox_tag;
    const TrenchInputCmd *inputs;
    uint32_t input_count;
    void *user;

    int32_t *pos_x;
    int32_t *pos_y;
    int32_t *pos_z;
    int32_t prev_x;
    int32_t prev_y;
    int32_t prev_z;
    int32_t world_x;
    int32_t world_y;
    int32_t world_z;
    int32_t *vel_x;
    int32_t *vel_y;
    int32_t *vel_z;
    float *yaw;
    uint32_t *flags;
    uint32_t *next_think_tick;

    uint64_t *awake_word;
    uint64_t *teleported_word;
    uint64_t slot_bit;

    TrenchCmd *cmd_queue;
    uint32_t *cmd_count;
    uint32_t cmd_cap;
    TrenchFxEvent *fx_queue;
    uint32_t *fx_count;
    uint32_t fx_cap;
};

struct TrenchWorld {
    uint32_t tick;
    TrenchBodyTable bodies;
    TrenchRenderableTable renderables;
    TrenchIsoActorTable iso_actors;
    uint64_t inbox_mask[TRENCH_BODY_WORDS];
    uint64_t fired_mask[TRENCH_BODY_WORDS];
    uint32_t inbox_tag[TRENCH_BODY_CAPACITY];
    uint8_t depth[TRENCH_BODY_CAPACITY];
    int32_t world_x[TRENCH_BODY_CAPACITY];
    int32_t world_y[TRENCH_BODY_CAPACITY];
    int32_t world_z[TRENCH_BODY_CAPACITY];
    uint32_t depth_buckets[9][TRENCH_BODY_CAPACITY];
    uint32_t depth_counts[9];
    TrenchCmd cmd_queue[TRENCH_CMD_QUEUE_CAP];
    uint32_t cmd_count;
    TrenchFxEvent fx_queue[TRENCH_FX_QUEUE_CAP];
    uint32_t fx_count;
    TrenchBodyHandlerFn body_handler;
    void *handler_user;
    struct {
        const TrenchTableVTable *vt;
        void *table;
        uint8_t *ring_and_scratch_buf;
    } ext_tables[TRENCH_MAX_EXT_TABLES];
    uint32_t ext_count;
};

typedef struct TrenchWorldSnapshot {
    uint32_t tick;
    bool valid;
    TrenchBodyTable bodies;
    TrenchRenderableTable renderables;
    TrenchIsoActorTable iso_actors;
} TrenchWorldSnapshot;

typedef struct TrenchWorldRing {
    TrenchWorldSnapshot slots[TRENCH_SNAPSHOT_RING_SIZE];
    const uint8_t *ext_rings[TRENCH_MAX_EXT_TABLES];
    uint32_t ext_kind_ids[TRENCH_MAX_EXT_TABLES];
    size_t ext_byte_sizes[TRENCH_MAX_EXT_TABLES];
    uint32_t ext_count;
} TrenchWorldRing;

static inline bool trench_ctx_is_awake(const TrenchRowCtx *ctx) {
    if (ctx == NULL || ctx->awake_word == NULL) {
        return false;
    }
    return ((*ctx->awake_word) & ctx->slot_bit) != UINT64_C(0);
}

static inline void trench_ctx_set_awake(TrenchRowCtx *ctx, bool awake) {
    if (ctx == NULL || ctx->awake_word == NULL) {
        return;
    }
    if (awake) {
        *ctx->awake_word |= ctx->slot_bit;
    } else {
        *ctx->awake_word &= ~ctx->slot_bit;
    }
}

static inline void trench_ctx_mark_teleported(TrenchRowCtx *ctx) {
    if (ctx == NULL || ctx->teleported_word == NULL) {
        return;
    }
    *ctx->teleported_word |= ctx->slot_bit;
}

bool trench_ctx_push_cmd(TrenchRowCtx *ctx, TrenchCmd cmd);
bool trench_ctx_emit_fx(TrenchRowCtx *ctx, TrenchFxEvent fx);
bool trench_world_push_cmd(TrenchWorld *w, TrenchCmd cmd);

size_t trench_ext_ring_bytes(const TrenchTableVTable *vt);
/* Registers a game extension table (kind_id in 4..255). Both table_storage and
 * ring_and_scratch_buf (when non-NULL) must be 16-byte aligned (TRENCH_ALIGN16 or calloc),
 * and vt->byte_size must be a multiple of 16. */
bool trench_world_register_table(TrenchWorld *w, const TrenchTableVTable *vt,
                                 void *table_storage, void *ring_and_scratch_buf);

void trench_world_init(TrenchWorld *w);
void trench_world_rebuild_hierarchy(TrenchWorld *w);
void trench_world_step(TrenchWorld *w, const TrenchInputCmd *inputs, uint32_t input_count, uint32_t dt_q10);

uint32_t trench_world_schema_hash(const TrenchWorld *w);
bool trench_world_write_save(const TrenchWorld *w, uint8_t *buf, size_t cap, size_t *out_len);
bool trench_world_read_save(TrenchWorld *w, const uint8_t *data, size_t len);
bool trench_world_save_file(const TrenchWorld *w, const char *path);
bool trench_world_load_file(TrenchWorld *w, const char *path);

void trench_world_ring_init(TrenchWorldRing *ring);
void trench_world_ring_push(TrenchWorldRing *ring, const TrenchWorld *w);
bool trench_world_ring_write_delta(const TrenchWorldRing *ring, uint32_t base_tick,
                                   const TrenchWorld *current, uint8_t *out_buf,
                                   size_t cap, size_t *out_bytes);
bool trench_world_ring_read_delta(const TrenchWorldRing *ring, uint32_t base_tick,
                                  TrenchWorld *target, const uint8_t *buf, size_t bytes);

#ifdef __cplusplus
}
#endif

#endif /* CORE_MEALY_TICK_H */
