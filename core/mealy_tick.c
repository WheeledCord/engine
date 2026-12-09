/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */
#include "core/mealy_tick.h"

#include <stdlib.h>
#include <string.h>

static inline uint32_t trench_ctz64(uint64_t v) {
#if defined(__GNUC__) || defined(__clang__)
    return (uint32_t)__builtin_ctzll(v);
#else
    uint32_t n = 0u;
    if ((v & UINT64_C(0xFFFFFFFF)) == UINT64_C(0)) {
        n += 32u;
        v >>= 32;
    }
    if ((v & UINT64_C(0xFFFF)) == UINT64_C(0)) {
        n += 16u;
        v >>= 16;
    }
    if ((v & UINT64_C(0xFF)) == UINT64_C(0)) {
        n += 8u;
        v >>= 8;
    }
    if ((v & UINT64_C(0xF)) == UINT64_C(0)) {
        n += 4u;
        v >>= 4;
    }
    if ((v & UINT64_C(0x3)) == UINT64_C(0)) {
        n += 2u;
        v >>= 2;
    }
    if ((v & UINT64_C(0x1)) == UINT64_C(0)) {
        n += 1u;
    }
    return n;
#endif
}

bool trench_ctx_push_cmd(TrenchRowCtx *ctx, TrenchCmd cmd) {
    if (ctx == NULL || ctx->cmd_queue == NULL || ctx->cmd_count == NULL) {
        return false;
    }
    if (*ctx->cmd_count >= ctx->cmd_cap) {
        return false;
    }
    ctx->cmd_queue[*ctx->cmd_count] = cmd;
    (*ctx->cmd_count)++;
    return true;
}

bool trench_ctx_emit_fx(TrenchRowCtx *ctx, TrenchFxEvent fx) {
    if (ctx == NULL || ctx->fx_queue == NULL || ctx->fx_count == NULL) {
        return false;
    }
    if (*ctx->fx_count >= ctx->fx_cap) {
        return false;
    }
    ctx->fx_queue[*ctx->fx_count] = fx;
    (*ctx->fx_count)++;
    return true;
}

bool trench_world_push_cmd(TrenchWorld *w, TrenchCmd cmd) {
    if (w == NULL || w->cmd_count >= TRENCH_CMD_QUEUE_CAP) {
        return false;
    }
    w->cmd_queue[w->cmd_count++] = cmd;
    return true;
}

/* Portable signed delta: division truncates toward zero identically on every compiler
 * (unlike >> on a negative int64, which is implementation-defined). The delta is clamped to
 * the Q10 range before the add, and the accumulation saturates there too, so an INT32_MAX
 * velocity can neither overflow the add nor convert out of int32 range. */
static inline int32_t trench_sat_q10(int64_t v) {
    if (v > 8388607) {
        return 8388607;
    }
    if (v < -8388608) {
        return -8388608;
    }
    return (int32_t)v;
}

static inline int32_t trench_sat_add_i32(int32_t a, int32_t b) {
    int64_t s = (int64_t)a + (int64_t)b;
    if (s > INT32_MAX) {
        return INT32_MAX;
    }
    if (s < INT32_MIN) {
        return INT32_MIN;
    }
    return (int32_t)s;
}

static void integrate_velocity(TrenchBodyTable *b, uint32_t dt_q10) {
    int64_t dt64 = (int64_t)dt_q10;
    for (uint32_t word = 0u; word < TRENCH_BODY_WORDS; ++word) {
        uint64_t active = b->live[word] & b->awake[word];
        uint32_t base = word * 64u;
        while (active != UINT64_C(0)) {
            uint32_t bit_idx = trench_ctz64(active);
            active &= (active - UINT64_C(1));
            uint32_t slot = base + bit_idx;
            b->col_prev_x[slot] = b->col_pos_x[slot];
            b->col_prev_y[slot] = b->col_pos_y[slot];
            b->col_prev_z[slot] = b->col_pos_z[slot];
            int64_t dx = ((int64_t)b->col_vel_x[slot] * dt64) / 1024;
            int64_t dy = ((int64_t)b->col_vel_y[slot] * dt64) / 1024;
            int64_t dz = ((int64_t)b->col_vel_z[slot] * dt64) / 1024;
            b->col_pos_x[slot] = trench_sat_q10((int64_t)b->col_pos_x[slot] + trench_sat_q10(dx));
            b->col_pos_y[slot] = trench_sat_q10((int64_t)b->col_pos_y[slot] + trench_sat_q10(dy));
            b->col_pos_z[slot] = trench_sat_q10((int64_t)b->col_pos_z[slot] + trench_sat_q10(dz));
        }
    }
}

static void advance_timers(TrenchBodyTable *b, uint64_t *fired_mask, uint32_t target_tick) {
    for (uint32_t word = 0u; word < TRENCH_BODY_WORDS; ++word) {
        uint64_t live = b->live[word];
        uint32_t base = word * 64u;
        while (live != UINT64_C(0)) {
            uint32_t bit_idx = trench_ctz64(live);
            uint64_t bit = UINT64_C(1) << bit_idx;
            live &= (live - UINT64_C(1));
            uint32_t slot = base + bit_idx;
            uint32_t ntt = b->col_next_think_tick[slot];
            /* Wrap-safe: a signed difference fires overdue timers across the uint32 wrap. */
            if (ntt != 0u && (int32_t)(ntt - target_tick) <= 0) {
                fired_mask[word] |= bit;
                b->col_next_think_tick[slot] = 0u;
            }
        }
    }
}

static int cmp_trench_cmd(const void *pa, const void *pb) {
    const TrenchCmd *a = (const TrenchCmd *)pa;
    const TrenchCmd *b = (const TrenchCmd *)pb;
    if (a->type != b->type) {
        return (a->type < b->type) ? -1 : 1;
    }
    if (a->target != b->target) {
        return (a->target < b->target) ? -1 : 1;
    }
    if (a->sender != b->sender) {
        return (a->sender < b->sender) ? -1 : 1;
    }
    if (a->seq != b->seq) {
        return (a->seq < b->seq) ? -1 : 1;
    }
    if (a->arg0 != b->arg0) {
        return (a->arg0 < b->arg0) ? -1 : 1;
    }
    if (a->arg1 != b->arg1) {
        return (a->arg1 < b->arg1) ? -1 : 1;
    }
    if (a->arg2 != b->arg2) {
        return (a->arg2 < b->arg2) ? -1 : 1;
    }
    if (a->arg3 != b->arg3) {
        return (a->arg3 < b->arg3) ? -1 : 1;
    }
    return 0;
}

static uint32_t compute_subtree_height(const TrenchBodyTable *b, uint32_t root_slot) {
    uint8_t rel_depth[TRENCH_BODY_CAPACITY];
    memset(rel_depth, 0xFF, sizeof(rel_depth));
    rel_depth[root_slot] = 0u;

    uint32_t max_sub_depth = 0u;
    for (uint32_t iter = 0u; iter <= TRENCH_MAX_HIERARCHY_DEPTH; ++iter) {
        bool changed = false;
        for (uint32_t word = 0u; word < TRENCH_BODY_WORDS; ++word) {
            uint64_t lw = b->live[word];
            uint32_t base = word * 64u;
            while (lw != UINT64_C(0)) {
                uint32_t bit_idx = trench_ctz64(lw);
                lw &= (lw - UINT64_C(1));
                uint32_t slot = base + bit_idx;
                if (rel_depth[slot] != 0xFFu) {
                    continue;
                }
                uint32_t p = b->col_parent[slot];
                if (p != TRENCH_HANDLE_NIL && trench_body_alive(b, p)) {
                    uint32_t pslot = trench_handle_slot(p);
                    if (rel_depth[pslot] != 0xFFu) {
                        uint8_t nd = (uint8_t)(rel_depth[pslot] + 1u);
                        rel_depth[slot] = nd;
                        if (nd > max_sub_depth) {
                            max_sub_depth = nd;
                        }
                        changed = true;
                    }
                }
            }
        }
        if (!changed) {
            break;
        }
    }
    return max_sub_depth;
}

static bool try_reparent_body(TrenchBodyTable *b, uint32_t target, uint32_t new_parent) {
    if (!trench_body_alive(b, target)) {
        return false;
    }
    uint32_t tslot = trench_handle_slot(target);
    if (new_parent == TRENCH_HANDLE_NIL) {
        b->col_parent[tslot] = TRENCH_HANDLE_NIL;
        return true;
    }
    if (target == new_parent || !trench_body_alive(b, new_parent)) {
        return false;
    }

    /* Walk ancestor chain of new_parent up to TRENCH_MAX_HIERARCHY_DEPTH steps to
     * prove NO cycle (target not an ancestor of new_parent) and compute new_parent's depth. */
    uint32_t parent_depth = 0u;
    uint32_t cur = new_parent;
    while (cur != TRENCH_HANDLE_NIL) {
        if (!trench_body_alive(b, cur) || cur == target) {
            return false;
        }
        uint32_t cslot = trench_handle_slot(cur);
        uint32_t next_p = b->col_parent[cslot];
        if (next_p == TRENCH_HANDLE_NIL) {
            break;
        }
        parent_depth++;
        if (parent_depth >= TRENCH_MAX_HIERARCHY_DEPTH) {
            return false;
        }
        cur = next_p;
    }

    uint32_t new_target_depth = parent_depth + 1u;
    uint32_t sub_height = compute_subtree_height(b, tslot);
    if (new_target_depth + sub_height > TRENCH_MAX_HIERARCHY_DEPTH) {
        return false;
    }

    b->col_parent[tslot] = new_parent;
    return true;
}

static void rebuild_hierarchy_and_propagate(TrenchWorld *w) {
    for (uint32_t d = 0u; d <= TRENCH_MAX_HIERARCHY_DEPTH; ++d) {
        w->depth_counts[d] = 0u;
    }

    for (uint32_t word = 0u; word < TRENCH_BODY_WORDS; ++word) {
        uint64_t lw = w->bodies.live[word];
        uint32_t base = word * 64u;
        while (lw != UINT64_C(0)) {
            uint32_t bit_idx = trench_ctz64(lw);
            lw &= (lw - UINT64_C(1));
            uint32_t slot = base + bit_idx;
            uint8_t d = 0u;
            uint32_t cur_p = w->bodies.col_parent[slot];
            while (cur_p != TRENCH_HANDLE_NIL) {
                if (!trench_body_alive(&w->bodies, cur_p) || d >= TRENCH_MAX_HIERARCHY_DEPTH) {
                    if (d == 0u) {
                        w->bodies.col_parent[slot] = TRENCH_HANDLE_NIL;
                    }
                    break;
                }
                uint32_t pslot = trench_handle_slot(cur_p);
                if (pslot == slot) {
                    w->bodies.col_parent[slot] = TRENCH_HANDLE_NIL;
                    d = 0u;
                    break;
                }
                d++;
                cur_p = w->bodies.col_parent[pslot];
            }
            w->depth[slot] = d;
            w->depth_buckets[d][w->depth_counts[d]++] = slot;
        }
    }

    /* Flat depth-bucket transform propagation from d = 0 through d = 8, zero recursion. */
    uint32_t root_count = w->depth_counts[0];
    for (uint32_t i = 0u; i < root_count; ++i) {
        uint32_t slot = w->depth_buckets[0][i];
        w->world_x[slot] = w->bodies.col_pos_x[slot];
        w->world_y[slot] = w->bodies.col_pos_y[slot];
        w->world_z[slot] = w->bodies.col_pos_z[slot];
    }
    for (uint32_t d = 1u; d <= TRENCH_MAX_HIERARCHY_DEPTH; ++d) {
        uint32_t cnt = w->depth_counts[d];
        for (uint32_t i = 0u; i < cnt; ++i) {
            uint32_t child = w->depth_buckets[d][i];
            uint32_t p_handle = w->bodies.col_parent[child];
            if (p_handle != TRENCH_HANDLE_NIL && trench_body_alive(&w->bodies, p_handle)) {
                uint32_t pslot = trench_handle_slot(p_handle);
                w->world_x[child] = trench_sat_add_i32(w->world_x[pslot], w->bodies.col_pos_x[child]);
                w->world_y[child] = trench_sat_add_i32(w->world_y[pslot], w->bodies.col_pos_y[child]);
                w->world_z[child] = trench_sat_add_i32(w->world_z[pslot], w->bodies.col_pos_z[child]);
            } else {
                w->world_x[child] = w->bodies.col_pos_x[child];
                w->world_y[child] = w->bodies.col_pos_y[child];
                w->world_z[child] = w->bodies.col_pos_z[child];
            }
        }
    }
}

size_t trench_ext_ring_bytes(const TrenchTableVTable *vt) {
    if (vt == NULL || vt->byte_size == 0u) {
        return 0u;
    }
    const size_t slots = (size_t)(TRENCH_SNAPSHOT_RING_SIZE + 2u);
    if (vt->byte_size > (SIZE_MAX / slots)) {
        return 0u;
    }
    return slots * vt->byte_size;
}

bool trench_world_register_table(TrenchWorld *w, const TrenchTableVTable *vt,
                                 void *table_storage, void *ring_and_scratch_buf) {
    if (w == NULL || vt == NULL || table_storage == NULL) {
        return false;
    }
    if (vt->name == NULL || vt->kind_id < 4u || vt->kind_id > 255u ||
        vt->capacity == 0u || vt->byte_size == 0u || (vt->byte_size & (size_t)15u) != 0u) {
        return false;
    }
    if (trench_ext_ring_bytes(vt) == 0u) {
        return false;
    }
    if (((uintptr_t)table_storage & (uintptr_t)15u) != 0u) {
        return false;
    }
    if (ring_and_scratch_buf != NULL && ((uintptr_t)ring_and_scratch_buf & (uintptr_t)15u) != 0u) {
        return false;
    }
    if (vt->get_live == NULL || vt->get_gen == NULL || vt->get_high_water == NULL ||
        vt->init == NULL || vt->alive == NULL || vt->spawn == NULL || vt->destroy == NULL ||
        vt->snap_networked == NULL || vt->write_delta == NULL || vt->read_delta == NULL) {
        return false;
    }
    if (w->ext_count >= TRENCH_MAX_EXT_TABLES) {
        return false;
    }
    for (uint32_t i = 0u; i < w->ext_count; ++i) {
        if (w->ext_tables[i].vt != NULL && w->ext_tables[i].vt->kind_id == vt->kind_id) {
            return false;
        }
    }
    uint32_t idx = w->ext_count++;
    w->ext_tables[idx].vt = vt;
    w->ext_tables[idx].table = table_storage;
    w->ext_tables[idx].ring_and_scratch_buf = (uint8_t *)ring_and_scratch_buf;
    vt->init(table_storage);
    if (ring_and_scratch_buf != NULL) {
        memset(ring_and_scratch_buf, 0, trench_ext_ring_bytes(vt));
        void *empty_slot = (uint8_t *)ring_and_scratch_buf +
            (size_t)TRENCH_SNAPSHOT_RING_SIZE * vt->byte_size;
        vt->init(empty_slot);
    }
    return true;
}

void trench_world_init(TrenchWorld *w) {
    if (w == NULL) {
        return;
    }
    memset(w, 0, sizeof(*w));
    trench_body_init(&w->bodies);
    trench_renderable_init(&w->renderables);
    trench_iso_actor_init(&w->iso_actors);
}

void trench_world_step(TrenchWorld *w, const TrenchInputCmd *inputs, uint32_t input_count, uint32_t dt_q10) {
    if (w == NULL) {
        return;
    }
    if (inputs == NULL) {
        input_count = 0u;
    }

    /* Stratum 1: Bulk C99 kernels (read/write disjoint). */
    integrate_velocity(&w->bodies, dt_q10);
    advance_timers(&w->bodies, w->fired_mask, w->tick + 1u);

    /* Stratum 2: Row-isolated reactive handlers. */
    w->fx_count = 0u;
    for (uint32_t word = 0u; word < TRENCH_BODY_WORDS; ++word) {
        uint64_t inbox_w = w->inbox_mask[word];
        uint64_t fired_w = w->fired_mask[word];
        uint64_t active = w->bodies.live[word] & (inbox_w | fired_w);
        w->inbox_mask[word] &= ~active;
        w->fired_mask[word] &= ~active;
        /* Also drop stale wake bits on dead slots so future spawns stay clean. */
        w->inbox_mask[word] &= w->bodies.live[word];
        w->fired_mask[word] &= w->bodies.live[word];

        if (w->body_handler == NULL || active == UINT64_C(0)) {
            continue;
        }
        uint32_t base = word * 64u;
        while (active != UINT64_C(0)) {
            uint32_t bit_idx = trench_ctz64(active);
            uint64_t bit = UINT64_C(1) << bit_idx;
            active &= (active - UINT64_C(1));
            uint32_t slot = base + bit_idx;
            uint32_t self_handle = trench_handle_pack(w->bodies.gen[slot], slot);

            TrenchRowCtx ctx;
            ctx.tick = w->tick;
            ctx.dt_q10 = (int32_t)dt_q10;
            ctx.self_handle = self_handle;
            ctx.slot = slot;
            ctx.parent = w->bodies.col_parent[slot];
            ctx.depth = w->depth[slot];
            ctx.has_inbox = (inbox_w & bit) != UINT64_C(0);
            ctx.timer_fired = (fired_w & bit) != UINT64_C(0);
            ctx.inbox_tag = w->inbox_tag[slot];
            ctx.inputs = inputs;
            ctx.input_count = input_count;
            ctx.user = w->handler_user;
            ctx.pos_x = &w->bodies.col_pos_x[slot];
            ctx.pos_y = &w->bodies.col_pos_y[slot];
            ctx.pos_z = &w->bodies.col_pos_z[slot];
            ctx.prev_x = w->bodies.col_prev_x[slot];
            ctx.prev_y = w->bodies.col_prev_y[slot];
            ctx.prev_z = w->bodies.col_prev_z[slot];
            ctx.world_x = w->world_x[slot];
            ctx.world_y = w->world_y[slot];
            ctx.world_z = w->world_z[slot];
            ctx.vel_x = &w->bodies.col_vel_x[slot];
            ctx.vel_y = &w->bodies.col_vel_y[slot];
            ctx.vel_z = &w->bodies.col_vel_z[slot];
            ctx.yaw = &w->bodies.col_yaw[slot];
            ctx.flags = &w->bodies.col_flags[slot];
            ctx.next_think_tick = &w->bodies.col_next_think_tick[slot];
            ctx.awake_word = &w->bodies.awake[word];
            ctx.teleported_word = &w->bodies.teleported[word];
            ctx.slot_bit = bit;
            ctx.cmd_queue = w->cmd_queue;
            ctx.cmd_count = &w->cmd_count;
            ctx.cmd_cap = TRENCH_CMD_QUEUE_CAP;
            ctx.fx_queue = w->fx_queue;
            ctx.fx_count = &w->fx_count;
            ctx.fx_cap = TRENCH_FX_QUEUE_CAP;

            w->body_handler(&ctx, self_handle, slot);
        }
    }
    /* Inbox tags are one-shot: they describe the SEND that woke this tick's row. */
    memset(w->inbox_tag, 0, sizeof(w->inbox_tag));

    /* Stratum 3: Canonical command sort, commit, Q10 snap, and flat hierarchy propagation. */
    if (w->cmd_count > 1u) {
        qsort(w->cmd_queue, w->cmd_count, sizeof(w->cmd_queue[0]), cmp_trench_cmd);
    }

    for (uint32_t i = 0u; i < w->cmd_count; ++i) {
        const TrenchCmd *cmd = &w->cmd_queue[i];
        switch (cmd->type) {
            case TRENCH_CMD_SEND: {
                if (trench_body_alive(&w->bodies, cmd->target)) {
                    uint32_t slot = trench_handle_slot(cmd->target);
                    w->inbox_mask[slot >> 6] |= (UINT64_C(1) << (slot & 63u));
                    w->inbox_tag[slot] = cmd->arg0;
                }
                break;
            }
            case TRENCH_CMD_SPAWN_BODY: {
                uint32_t h = trench_body_spawn(&w->bodies);
                if (h != TRENCH_HANDLE_NIL) {
                    uint32_t slot = trench_handle_slot(h);
                    w->bodies.col_flags[slot] = cmd->arg0;
                    w->bodies.col_pos_x[slot] = cmd->arg1;
                    w->bodies.col_pos_y[slot] = cmd->arg2;
                    w->bodies.col_pos_z[slot] = cmd->arg3;
                    w->bodies.col_prev_x[slot] = cmd->arg1;
                    w->bodies.col_prev_y[slot] = cmd->arg2;
                    w->bodies.col_prev_z[slot] = cmd->arg3;
                    if (cmd->target != TRENCH_HANDLE_NIL) {
                        (void)try_reparent_body(&w->bodies, h, cmd->target);
                    }
                }
                break;
            }
            case TRENCH_CMD_DESTROY_BODY: {
                if (trench_body_alive(&w->bodies, cmd->target)) {
                    uint32_t dslot = trench_handle_slot(cmd->target);
                    uint64_t dbit = UINT64_C(1) << (dslot & 63u);
                    w->inbox_mask[dslot >> 6] &= ~dbit;
                    w->fired_mask[dslot >> 6] &= ~dbit;
                    w->bodies.col_parent[dslot] = TRENCH_HANDLE_NIL;
                    trench_body_destroy(&w->bodies, cmd->target);

                    for (uint32_t word = 0u; word < TRENCH_BODY_WORDS; ++word) {
                        uint64_t lw = w->bodies.live[word];
                        uint32_t base = word * 64u;
                        while (lw != UINT64_C(0)) {
                            uint32_t bit_idx = trench_ctz64(lw);
                            lw &= (lw - UINT64_C(1));
                            uint32_t cslot = base + bit_idx;
                            if (w->bodies.col_parent[cslot] == cmd->target) {
                                w->bodies.col_parent[cslot] = TRENCH_HANDLE_NIL;
                            }
                        }
                    }
                }
                break;
            }
            case TRENCH_CMD_REPARENT_BODY: {
                (void)try_reparent_body(&w->bodies, cmd->target, cmd->arg0);
                break;
            }
            case TRENCH_CMD_SPAWN_RENDERABLE: {
                /* arg0 is the owning body (0 = unattached); reject stale/dead handles. */
                if (cmd->arg0 != 0u && !trench_body_alive(&w->bodies, cmd->arg0)) {
                    break;
                }
                uint32_t h = trench_renderable_spawn(&w->renderables);
                if (h != TRENCH_HANDLE_NIL) {
                    uint32_t rslot = trench_handle_slot(h);
                    w->renderables.col_body[rslot] = cmd->arg0;
                    w->renderables.col_mesh_id[rslot] = (uint32_t)cmd->arg1;
                    w->renderables.col_texture_id[rslot] = (uint32_t)cmd->arg2;
                    w->renderables.col_shader_id[rslot] = (uint32_t)cmd->arg3;
                }
                break;
            }
            case TRENCH_CMD_SPAWN_ISO_ACTOR: {
                if (cmd->arg0 != 0u && !trench_body_alive(&w->bodies, cmd->arg0)) {
                    break;
                }
                uint32_t h = trench_iso_actor_spawn(&w->iso_actors);
                if (h != TRENCH_HANDLE_NIL) {
                    uint32_t aslot = trench_handle_slot(h);
                    w->iso_actors.col_parent[aslot] = cmd->arg0;
                    w->iso_actors.col_hex_q[aslot] = cmd->arg1;
                    w->iso_actors.col_hex_r[aslot] = cmd->arg2;
                    w->iso_actors.col_elevation[aslot] = cmd->arg3;
                }
                break;
            }
            default:
                break;
        }
    }
    w->cmd_count = 0u;

    trench_body_snap_networked(&w->bodies);
    trench_iso_actor_snap_networked(&w->iso_actors);
    for (uint32_t i = 0u; i < w->ext_count; ++i) {
        if (w->ext_tables[i].vt != NULL && w->ext_tables[i].table != NULL) {
            w->ext_tables[i].vt->snap_networked(w->ext_tables[i].table);
        }
    }
    rebuild_hierarchy_and_propagate(w);
    w->tick++;
}

void trench_world_ring_init(TrenchWorldRing *ring) {
    if (ring == NULL) {
        return;
    }
    memset(ring, 0, sizeof(*ring));
}

void trench_world_ring_push(TrenchWorldRing *ring, const TrenchWorld *w) {
    if (ring == NULL || w == NULL) {
        return;
    }
    uint32_t idx = w->tick & (TRENCH_SNAPSHOT_RING_SIZE - 1u);
    TrenchWorldSnapshot *s = &ring->slots[idx];
    s->tick = w->tick;
    s->valid = true;
    memcpy(&s->bodies, &w->bodies, sizeof(s->bodies));
    memcpy(&s->renderables, &w->renderables, sizeof(s->renderables));
    memcpy(&s->iso_actors, &w->iso_actors, sizeof(s->iso_actors));
    uint32_t ext_idx = 0u;
    for (uint32_t i = 0u; i < w->ext_count; ++i) {
        const TrenchTableVTable *vt = w->ext_tables[i].vt;
        const void *tbl = w->ext_tables[i].table;
        uint8_t *buf = w->ext_tables[i].ring_and_scratch_buf;
        if (vt == NULL || tbl == NULL || buf == NULL) {
            continue;
        }
        memcpy(buf + (size_t)idx * vt->byte_size, tbl, vt->byte_size);
        ring->ext_rings[ext_idx] = buf;
        ring->ext_kind_ids[ext_idx] = vt->kind_id;
        ring->ext_byte_sizes[ext_idx] = vt->byte_size;
        ext_idx++;
    }
    ring->ext_count = ext_idx;
}

bool trench_world_ring_write_delta(const TrenchWorldRing *ring, uint32_t base_tick,
                                   const TrenchWorld *current, uint8_t *out_buf,
                                   size_t cap, size_t *out_bytes) {
    if (ring == NULL || current == NULL || out_buf == NULL) {
        return false;
    }
    uint32_t idx = base_tick & (TRENCH_SNAPSHOT_RING_SIZE - 1u);
    const TrenchWorldSnapshot *base = &ring->slots[idx];
    if (!base->valid || base->tick != base_tick) {
        return false;
    }

    TrenchBitWriter bw;
    trench_bw_init(&bw, out_buf, cap);
    trench_bw_put_bits(&bw, (uint64_t)current->tick, 32u);
    if (!trench_body_write_delta(&base->bodies, &current->bodies, &bw)) {
        return false;
    }
    if (!trench_renderable_write_delta(&base->renderables, &current->renderables, &bw)) {
        return false;
    }
    if (!trench_iso_actor_write_delta(&base->iso_actors, &current->iso_actors, &bw)) {
        return false;
    }
    for (uint32_t i = 0u; i < current->ext_count; ++i) {
        const TrenchTableVTable *vt = current->ext_tables[i].vt;
        const void *tbl = current->ext_tables[i].table;
        const uint8_t *buf = current->ext_tables[i].ring_and_scratch_buf;
        if (vt == NULL || tbl == NULL || buf == NULL) {
            continue;
        }
        const void *base_ext = buf + (size_t)idx * vt->byte_size;
        if (!vt->write_delta(base_ext, tbl, &bw)) {
            return false;
        }
    }
    if (bw.overflow) {
        return false;
    }
    if (out_bytes != NULL) {
        *out_bytes = trench_bw_bytes_written(&bw);
    }
    return true;
}

bool trench_world_ring_read_delta(const TrenchWorldRing *ring, uint32_t base_tick,
                                  TrenchWorld *target, const uint8_t *buf, size_t bytes) {
    if (ring == NULL || target == NULL || buf == NULL || bytes == 0u || bytes > (SIZE_MAX / 8u)) {
        return false;
    }
    uint32_t idx = base_tick & (TRENCH_SNAPSHOT_RING_SIZE - 1u);
    const TrenchWorldSnapshot *base = &ring->slots[idx];
    if (!base->valid || base->tick != base_tick) {
        return false;
    }

    TrenchBitReader br;
    trench_br_init(&br, buf, bytes * 8u);
    uint32_t new_tick = (uint32_t)trench_br_get_bits(&br, 32u);
    if (br.overflow) {
        return false;
    }
    /* Wrap-safe monotonicity: deltas must move strictly forward from the base snapshot. */
    if ((int32_t)(new_tick - base_tick) <= 0) {
        return false;
    }
    if (!trench_body_read_delta(&base->bodies, &target->bodies, &br)) {
        return false;
    }
    if (!trench_renderable_read_delta(&base->renderables, &target->renderables, &br)) {
        return false;
    }
    if (!trench_iso_actor_read_delta(&base->iso_actors, &target->iso_actors, &br)) {
        return false;
    }
    uint32_t target_rep_count = 0u;
    for (uint32_t i = 0u; i < target->ext_count; ++i) {
        const TrenchTableVTable *vt = target->ext_tables[i].vt;
        void *tbl = target->ext_tables[i].table;
        const uint8_t *tbuf = target->ext_tables[i].ring_and_scratch_buf;
        if (vt == NULL || tbl == NULL || tbuf == NULL) {
            continue;
        }
        const uint8_t *ring_buf = NULL;
        for (uint32_t r = 0u; r < ring->ext_count; ++r) {
            if (ring->ext_kind_ids[r] == vt->kind_id && ring->ext_byte_sizes[r] == vt->byte_size) {
                ring_buf = ring->ext_rings[r];
                break;
            }
        }
        if (ring_buf == NULL) {
            return false;
        }
        const void *base_ext = ring_buf + (size_t)idx * vt->byte_size;
        if (!vt->read_delta(base_ext, tbl, &br)) {
            return false;
        }
        target_rep_count++;
    }
    if (target_rep_count != ring->ext_count) {
        return false;
    }
    if (br.overflow) {
        return false;
    }
    target->tick = new_tick;
    rebuild_hierarchy_and_propagate(target);
    return true;
}
