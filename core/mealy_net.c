/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

/* Single-authority mealy-world replication: host steps at 60 Hz, sends table deltas at 20 Hz against each
   client's acked base; clients apply only complete snapshots to a render-only world. Headless: network.h
   transport, net_clock.h timing, generated table codecs -- no raylib, no GL. */
#include "core/mealy_net.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static TrenchWorld s_empty; /* zero baseline for FULL snapshots */
static unsigned char s_scratch[MEALY_MAX_CHUNKS * MEALY_CHUNK_PAYLOAD];
/* FNV-1a over built-in & extension schema metadata (trench_world_schema_hash), plus MealyNet's
   per-extension replication-ring presence bit. */
static uint32_t SchemaHash(const TrenchWorld *world) {
    uint32_t h = trench_world_schema_hash(world);
    if (world != NULL) {
        uint32_t ext_n = world->ext_count;
        if (ext_n > TRENCH_MAX_EXT_TABLES) ext_n = TRENCH_MAX_EXT_TABLES;
        for (uint32_t k = 0u; k < ext_n; k++) {
            if (world->ext_tables[k].vt == NULL) continue;
            h ^= (world->ext_tables[k].ring_and_scratch_buf != NULL) ? 1u : 0u; h *= 16777619u;
        }
    }
    return h;
}
static bool Resident(const TrenchWorldRing *ring, uint32_t tick) {
    const TrenchWorldSnapshot *s = &ring->slots[tick & (TRENCH_SNAPSHOT_RING_SIZE - 1u)]; return s->valid && s->tick == tick;
}
static void SendMsg(MealyNet *net, CoreNetPeer peer, uint8_t type, const unsigned char *p, size_t n, bool rel) {
    unsigned char buf[8 + MEALY_CHUNK_HEADER + MEALY_CHUNK_PAYLOAD];
    if (n > sizeof buf - 8u) return;
    CoreNetWriter w = CoreNetWriterBegin(buf, sizeof buf);
    CoreNetWriteU32(&w, MEALY_MAGIC); CoreNetWriteU8(&w, (uint8_t)MEALY_PROTOCOL); CoreNetWriteU8(&w, type); CoreNetWriteU16(&w, net->seq++);
    memcpy(buf + 8, p, n); CoreNetSend(&net->ep, peer, 0, buf, 8 + n, rel);
}
static void SendChunks(MealyNet *net, CoreNetPeer peer, uint8_t type, uint32_t tick, uint32_t base, const unsigned char *blob, size_t n, bool rel) {
    size_t count = (n + MEALY_CHUNK_PAYLOAD - 1u) / MEALY_CHUNK_PAYLOAD;
    if (count == 0u || count > MEALY_MAX_CHUNKS) return;
    unsigned char hdr[MEALY_CHUNK_HEADER + MEALY_CHUNK_PAYLOAD];
    for (size_t i = 0; i < count; i++) {
        size_t off = i * MEALY_CHUNK_PAYLOAD, len = n - off > MEALY_CHUNK_PAYLOAD ? MEALY_CHUNK_PAYLOAD : n - off;
        CoreNetWriter w = CoreNetWriterBegin(hdr, sizeof hdr);
        CoreNetWriteU32(&w, tick); CoreNetWriteU32(&w, base); CoreNetWriteU16(&w, (uint16_t)i);
        CoreNetWriteU16(&w, (uint16_t)count); CoreNetWriteU16(&w, (uint16_t)len);
        memcpy(hdr + MEALY_CHUNK_HEADER, blob + off, len);
        SendMsg(net, peer, type, hdr, MEALY_CHUNK_HEADER + len, rel);
    }
}
static void SendFull(MealyNet *net, CoreNetPeer peer) { /* zero-base FULL: every live row as a spawn, reliable */
    TrenchBitWriter bw;
    trench_bw_init(&bw, s_scratch, sizeof s_scratch); trench_bw_put_bits(&bw, net->world->tick, 32u);
    bool ok = trench_body_write_delta(&s_empty.bodies, &net->world->bodies, &bw) &&
              trench_renderable_write_delta(&s_empty.renderables, &net->world->renderables, &bw);
    for (uint32_t i = 0u; ok && i < net->world->ext_count; ++i) {
        const TrenchTableVTable *vt = net->world->ext_tables[i].vt;
        const void *tbl = net->world->ext_tables[i].table;
        const uint8_t *buf = net->world->ext_tables[i].ring_and_scratch_buf;
        if (vt == NULL || tbl == NULL || buf == NULL) continue;
        const void *empty_ext = buf + (size_t)TRENCH_SNAPSHOT_RING_SIZE * vt->byte_size;
        ok = vt->write_delta(empty_ext, tbl, &bw);
    }
    if (!ok || bw.overflow) {
        /* A world too big for the scratch can never be sent. Drop the client cleanly instead of
           leaving it BUILDING until timeout with no diagnostic. Headless: stdio, not TraceLog. */
        fprintf(stderr, "MealyNet: FULL snapshot exceeds %zu bytes; dropping client\n", sizeof s_scratch);
        CoreNetDisconnect(&net->ep, peer, false);
        return;
    }
    SendChunks(net, peer, MEALY_MSG_WORLD_FULL_CHUNK, net->world->tick, MEALY_BASE_NONE, s_scratch, trench_bw_bytes_written(&bw), true);
}
static void SendWelcome(MealyNet *net, CoreNetPeer peer, uint8_t refusal, uint16_t player_id) {
    unsigned char p[15];
    CoreNetWriter w = CoreNetWriterBegin(p, sizeof p);
    CoreNetWriteU8(&w, refusal); CoreNetWriteU16(&w, player_id); CoreNetWriteU32(&w, net->world->tick);
    CoreNetWriteU32(&w, net->cfg.world_seed); CoreNetWriteU32(&w, net->schema_hash);
    SendMsg(net, peer, MEALY_MSG_WELCOME, p, sizeof p, true);
}
static void SendAck(MealyNet *net) {
    uint32_t bits = 0;
    for (uint32_t i = 0; i < TRENCH_SNAPSHOT_RING_SIZE; i++) if (Resident(&net->ring, net->tick - i)) bits |= 1u << i;
    unsigned char p[8];
    CoreNetWriter w = CoreNetWriterBegin(p, sizeof p);
    CoreNetWriteU32(&w, net->tick); CoreNetWriteU32(&w, bits);
    SendMsg(net, net->peer, MEALY_MSG_CLIENT_ACK, p, sizeof p, false); net->last_ack = CoreNetClockNow();
}
static MealyActor *ActorOf(MealyNet *net, CoreNetPeer peer) {
    for (uint32_t i = 0; i < MEALY_ACTORS; i++) if (net->actors[i].status != MEALY_ACTOR_OFF && net->actors[i].peer == peer) return &net->actors[i];
    return NULL;
}
static void ServerHello(MealyNet *net, CoreNetPeer peer, CoreNetReader *r, double now) {
    uint32_t game_version, nonce;
    if (!CoreNetReadU32(r, &game_version) || !CoreNetReadU32(r, &nonce)) return;
    MealyActor *a = ActorOf(net, peer);
    if (game_version != net->cfg.game_version) { SendWelcome(net, peer, MEALY_REFUSE_VERSION, 0); return; }
    if (!a) {
        for (uint32_t i = 0; i < MEALY_ACTORS; i++) if (net->actors[i].status == MEALY_ACTOR_OFF) { a = &net->actors[i]; break; }
        if (!a) { SendWelcome(net, peer, MEALY_REFUSE_FULL, 0); return; }
        memset(a, 0, sizeof *a); a->peer = peer; a->player_id = (uint16_t)(a - net->actors);
    }
    a->status = MEALY_ACTOR_WELCOMED; a->last_seen = now;
    SendWelcome(net, peer, MEALY_REFUSE_NONE, a->player_id); SendFull(net, peer);
}
static void ServerInput(MealyNet *net, MealyActor *a, CoreNetReader *r) {
    TrenchInputCmd in = {0};
    if (!CoreNetReadU32(r, &in.tick) || !CoreNetReadU16(r, &in.player_id) ||
        !CoreNetReadU16(r, &in.kind) || !CoreNetReadU32(r, &in.buttons)) return;
    for (uint32_t i = 0u; i < TRENCH_INPUT_AXES; ++i) {
        uint32_t ax;
        if (!CoreNetReadU32(r, &ax)) return;
        memcpy(&in.axes[i], &ax, sizeof in.axes[i]);
    }
    if (in.player_id != a->player_id) return;
    int32_t skew = (int32_t)(in.tick - net->world->tick);
    if (skew < -32 || skew > 8) return;
    if (net->pending_count < sizeof net->pending / sizeof net->pending[0]) net->pending[net->pending_count++] = in;
}
static void ServerCmd(MealyNet *net, MealyActor *a, CoreNetReader *r) {
    uint32_t seq, target, arg0, a1, a2, a3; uint8_t op;
    if (!CoreNetReadU32(r, &seq) || !CoreNetReadU8(r, &op) || !CoreNetReadU32(r, &target) || !CoreNetReadU32(r, &arg0) || !CoreNetReadU32(r, &a1) || !CoreNetReadU32(r, &a2) || !CoreNetReadU32(r, &a3)) return;
    if ((int32_t)(seq - a->last_cmd) <= 0) return;
    TrenchCmd cmd = {0};
    cmd.type = op; cmd.sender = TRENCH_HANDLE_NIL; cmd.target = target; cmd.arg0 = arg0;
    memcpy(&cmd.arg1, &a1, sizeof cmd.arg1); memcpy(&cmd.arg2, &a2, sizeof cmd.arg2); memcpy(&cmd.arg3, &a3, sizeof cmd.arg3);
    if (net->cfg.allow_cmd && !net->cfg.allow_cmd(net->cfg.user, a->player_id, &cmd)) return;
    a->last_cmd = seq;
    cmd.seq = net->world->cmd_count; /* canonical sort keeps arrival order across actors */
    trench_world_push_cmd(net->world, cmd);
}
static void ServerAck(MealyNet *net, MealyActor *a, CoreNetReader *r, double now) {
    uint32_t ack_tick, ack_bits;
    if (!CoreNetReadU32(r, &ack_tick) || !CoreNetReadU32(r, &ack_bits)) return;
    if (a->status == MEALY_ACTOR_WELCOMED) {
        if ((int32_t)(net->world->tick - ack_tick) >= 0) {
            a->acked = ack_tick;
            a->ack_bits = ack_bits;
            a->status = MEALY_ACTOR_ACTIVE; /* first ACK doubles as READY */
        }
    } else if ((int32_t)(ack_tick - a->acked) >= 0 &&
               (int32_t)(net->world->tick - ack_tick) >= 0) {
        a->acked = ack_tick;
        a->ack_bits = ack_bits;
    }
    a->last_seen = now;
}
static void ServerSend(MealyNet *net) {
    for (uint32_t i = 0; i < MEALY_ACTORS; i++) {
        MealyActor *a = &net->actors[i];
        if (a->status != MEALY_ACTOR_ACTIVE) continue;
        uint32_t base = a->acked;
        if (base == 0u || !Resident(&net->ring, base)) { /* newest acked tick still resident, else FULL */
            base = MEALY_BASE_NONE;
            for (uint32_t k = 0; k < TRENCH_SNAPSHOT_RING_SIZE; k++)
                if (((a->ack_bits >> k) & 1u) != 0u && Resident(&net->ring, a->acked - k)) { base = a->acked - k; break; }
        }
        size_t n = 0;
        bool ok = base != MEALY_BASE_NONE && trench_world_ring_write_delta(&net->ring, base, net->world, s_scratch, sizeof s_scratch, &n) && n <= sizeof s_scratch;
        if (ok) SendChunks(net, a->peer, MEALY_MSG_WORLD_DELTA_CHUNK, net->world->tick, base, s_scratch, n, false);
        else SendFull(net, a->peer); /* evicted base / oversized delta: reliable zero-base FULL */
    }
}
static void ClientWelcome(MealyNet *net, CoreNetReader *r) {
    /* WELCOME keys a client exactly once, while CONNECTING: a duplicate or spoofed packet while
       BUILDING/ACTIVE must never overwrite player_id or seed -- a malicious relay could re-key
       the deterministic sim's randomness mid-session. */
    if (net->state != MEALY_CLIENT_CONNECTING) return;
    uint8_t refusal; uint32_t tick, seed, hash;
    if (!CoreNetReadU8(r, &refusal) || !CoreNetReadU16(r, &net->player_id) || !CoreNetReadU32(r, &tick) || !CoreNetReadU32(r, &seed) || !CoreNetReadU32(r, &hash)) return;
    net->seed = seed;
    /* A client that declares a world_seed refuses a server whose seed differs: the deterministic
       sim would diverge. Seed 0 means the client does not care. */
    if (refusal != MEALY_REFUSE_NONE || hash != net->schema_hash ||
        (net->cfg.world_seed != 0u && seed != net->cfg.world_seed)) { net->state = MEALY_CLIENT_FAILED; CoreNetDisconnect(&net->ep, net->peer, false); return; }
    net->state = MEALY_CLIENT_BUILDING;
}
static void ClientApply(MealyNet *net) {
    MealyAssembly *a = &net->asm_;
    TrenchWorld *scratch = (TrenchWorld *)calloc(1, sizeof(*scratch));
    if (!scratch) {
        memset(a, 0, sizeof *a);
        SendAck(net);
        return;
    }
    trench_world_init(scratch);
    scratch->ext_count = net->world->ext_count;
    for (uint32_t i = 0u; i < scratch->ext_count; ++i) {
        scratch->ext_tables[i] = net->world->ext_tables[i];
        const TrenchTableVTable *vt = scratch->ext_tables[i].vt;
        uint8_t *buf = scratch->ext_tables[i].ring_and_scratch_buf;
        if (vt != NULL && buf != NULL) {
            scratch->ext_tables[i].table = buf + (size_t)(TRENCH_SNAPSHOT_RING_SIZE + 1u) * vt->byte_size;
        }
    }
    bool ok;
    if (a->kind == MEALY_MSG_WORLD_DELTA_CHUNK) {
        ok = trench_world_ring_read_delta(&net->ring, a->base, scratch, a->data, a->total);
    } else {
        TrenchBitReader br;
        trench_br_init(&br, a->data, (size_t)a->total * 8u);
        uint32_t t = (uint32_t)trench_br_get_bits(&br, 32u);
        ok = !br.overflow && trench_body_read_delta(&s_empty.bodies, &scratch->bodies, &br) &&
             trench_renderable_read_delta(&s_empty.renderables, &scratch->renderables, &br);
        for (uint32_t i = 0u; ok && i < scratch->ext_count; ++i) {
            const TrenchTableVTable *vt = scratch->ext_tables[i].vt;
            void *dst_scratch = scratch->ext_tables[i].table;
            const uint8_t *buf = scratch->ext_tables[i].ring_and_scratch_buf;
            if (vt == NULL || dst_scratch == NULL || buf == NULL) continue;
            const void *empty_ext = buf + (size_t)TRENCH_SNAPSHOT_RING_SIZE * vt->byte_size;
            ok = vt->read_delta(empty_ext, dst_scratch, &br);
        }
        ok = ok && !br.overflow && ((br.bit_pos + 7u) >> 3) == (size_t)a->total;
        scratch->tick = t;
        if (ok) trench_world_rebuild_hierarchy(scratch);
    }
    if (ok && net->state != MEALY_CLIENT_BUILDING && (int32_t)(scratch->tick - net->tick) <= 0) ok = false; /* monotonic */
    if (ok && scratch->tick != a->tick) ok = false;
    if (ok) {
        uint32_t saved_ext_count = net->world->ext_count;
        uint8_t saved_ext[sizeof net->world->ext_tables];
        memcpy(saved_ext, net->world->ext_tables, sizeof saved_ext);
        *net->world = *scratch; /* transactional swap: the live world moves only on a clean decode */
        memcpy(net->world->ext_tables, saved_ext, sizeof saved_ext);
        net->world->ext_count = saved_ext_count;
        for (uint32_t i = 0u; i < net->world->ext_count; ++i) {
            const TrenchTableVTable *vt = net->world->ext_tables[i].vt;
            void *dst = net->world->ext_tables[i].table;
            const uint8_t *buf = net->world->ext_tables[i].ring_and_scratch_buf;
            if (vt == NULL || dst == NULL || buf == NULL) continue;
            const void *src_scratch = buf + (size_t)(TRENCH_SNAPSHOT_RING_SIZE + 1u) * vt->byte_size;
            memcpy(dst, src_scratch, vt->byte_size);
        }
        trench_world_ring_push(&net->ring, net->world);
        net->tick = scratch->tick; net->state = MEALY_CLIENT_ACTIVE;
        CoreNetInterpolatorSnapshot(&net->interp, scratch->tick);
    }
    free(scratch);
    memset(a, 0, sizeof *a); SendAck(net); /* on failure this re-ACKs the newest held tick, forcing a re-base or FULL */
}
static void ClientChunk(MealyNet *net, uint8_t type, CoreNetReader *r) {
    if (net->state != MEALY_CLIENT_BUILDING && net->state != MEALY_CLIENT_ACTIVE) return;
    uint32_t tick, base; uint16_t index, count, len;
    if (!CoreNetReadU32(r, &tick) || !CoreNetReadU32(r, &base) || !CoreNetReadU16(r, &index) || !CoreNetReadU16(r, &count) || !CoreNetReadU16(r, &len)) return;
    if (len > MEALY_CHUNK_PAYLOAD || count == 0u || count > MEALY_MAX_CHUNKS || index >= count || r->size - r->at != len) return;
    if (index + 1u < count && len != MEALY_CHUNK_PAYLOAD) return; /* a short non-final chunk would leave zero holes in the blob */
    MealyAssembly *a = &net->asm_;
    if (a->count != 0u) {
        if ((int32_t)(tick - a->tick) < 0) return; /* stale chunk of an abandoned snapshot */
        if (tick != a->tick || type != a->kind || base != a->base || count != a->count) memset(a, 0, sizeof *a); /* newer wins */
    }
    if (a->count == 0u) { a->tick = tick; a->base = base; a->kind = type; a->count = count; }
    memcpy(a->data + (size_t)index * MEALY_CHUNK_PAYLOAD, r->data + r->at, len);
    a->received |= UINT64_C(1) << index;
    uint32_t end = (uint32_t)index * MEALY_CHUNK_PAYLOAD + len;
    if (end > a->total) a->total = end;
    uint64_t want = count == MEALY_MAX_CHUNKS ? ~UINT64_C(0) : (UINT64_C(1) << count) - UINT64_C(1);
    if (a->received == want) ClientApply(net);
}
static void Dispatch(MealyNet *net, CoreNetEvent *ev, double now) {
    if (ev->type == CORE_NET_EVENT_CONNECTED) {
        if (!net->is_server && ev->peer == net->peer) {
            unsigned char p[8];
            CoreNetWriter w = CoreNetWriterBegin(p, sizeof p);
            uint32_t nonce = (isfinite(now) && now > 0.0) ? (uint32_t)(uint64_t)(now * 1000000.0) : 0u;
            CoreNetWriteU32(&w, net->cfg.game_version); CoreNetWriteU32(&w, nonce);
            SendMsg(net, net->peer, MEALY_MSG_HELLO, p, sizeof p, true);
        }
        return;
    }
    if (ev->type == CORE_NET_EVENT_DISCONNECTED) {
        if (net->is_server) { MealyActor *a = ActorOf(net, ev->peer); if (a) memset(a, 0, sizeof *a); }
        else if (ev->peer == net->peer) net->state = MEALY_CLIENT_FAILED;
        return;
    }
    if (ev->type != CORE_NET_EVENT_RECEIVED || ev->size < 8u) return;
    CoreNetReader r = CoreNetReaderBegin(ev->data, ev->size);
    uint32_t magic; uint8_t ver, type; uint16_t seq;
    if (!CoreNetReadU32(&r, &magic) || !CoreNetReadU8(&r, &ver) || !CoreNetReadU8(&r, &type) || !CoreNetReadU16(&r, &seq) || magic != MEALY_MAGIC || ver != (uint8_t)MEALY_PROTOCOL) return;
    net->last_seen = now;
    if (net->is_server) {
        if (type == MEALY_MSG_HELLO) { ServerHello(net, ev->peer, &r, now); return; }
        MealyActor *a = ActorOf(net, ev->peer);
        if (!a) return;
        a->last_seen = now;
        if (type == MEALY_MSG_CLIENT_INPUT) ServerInput(net, a, &r);
        else if (type == MEALY_MSG_CLIENT_CMD) ServerCmd(net, a, &r);
        else if (type == MEALY_MSG_CLIENT_ACK) ServerAck(net, a, &r, now);
    } else {
        if (type == MEALY_MSG_WELCOME) ClientWelcome(net, &r);
        else if (type == MEALY_MSG_WORLD_FULL_CHUNK || type == MEALY_MSG_WORLD_DELTA_CHUNK) ClientChunk(net, type, &r);
    }
}
static bool NetInit(MealyNet *net, TrenchWorld *world, const MealyConfig *cfg, bool server) {
    if (!net || !world || !cfg || (server && !cfg->step)) return false;
    uint32_t tick_rate = cfg->tick_rate ? cfg->tick_rate : (uint32_t)MEALY_TICK_RATE;
    uint32_t send_rate = cfg->send_rate ? cfg->send_rate : (uint32_t)MEALY_SEND_RATE;
    if (tick_rate > 1000u || send_rate > tick_rate) return false;
    memset(net, 0, sizeof *net);
    net->is_server = server; net->world = world; net->cfg = *cfg;
    net->cfg.tick_rate = tick_rate; net->cfg.send_rate = send_rate;
    net->schema_hash = SchemaHash(world); net->peer = CORE_NET_PEER_NONE;
    trench_world_init(&s_empty); trench_world_ring_init(&net->ring); return true;
}
bool MealyNetHost(MealyNet *net, TrenchWorld *world, const MealyConfig *cfg, uint16_t port) {
    if (!NetInit(net, world, cfg, true)) return false;
    if (!CoreNetClockInit(&net->clock, (int)net->cfg.tick_rate, (int)net->cfg.send_rate) || !CoreNetOpenServer(&net->ep, port, (int)MEALY_ACTORS, 1)) return false;
    trench_world_ring_push(&net->ring, world); return true;
}
bool MealyNetJoin(MealyNet *net, TrenchWorld *world, const MealyConfig *cfg, const char *host, uint16_t port) {
    if (!NetInit(net, world, cfg, false) || !host) return false;
    world->body_handler = NULL; /* render-only: clients never step, spawn, or destroy */
    if (!CoreNetInterpolatorInit(&net->interp, (int)net->cfg.tick_rate, (int)net->cfg.send_rate) || !CoreNetOpenClient(&net->ep, 1)) return false;
    net->peer = CoreNetConnect(&net->ep, host, port);
    if (net->peer == CORE_NET_PEER_NONE) { CoreNetClose(&net->ep); return false; }
    net->state = MEALY_CLIENT_CONNECTING; net->connect_time = net->last_seen = CoreNetClockNow();
    return true;
}
void MealyNetStep(MealyNet *net, double dt) {
    if (!net || !net->ep.initialized) return;
    double now = CoreNetClockNow();
    CoreNetEvent ev;
    while (CoreNetPoll(&net->ep, 0, &ev)) {
        Dispatch(net, &ev, now);
        CoreNetEventFree(&ev);
        if (!net->ep.initialized) return;
    }
    if (net->is_server) {
        int due = CoreNetClockAdvance(&net->clock, dt, 8);
        for (int i = 0; i < due; i++) {
            net->cfg.step(net->cfg.user, net->world, net->pending, net->pending_count, 1024u);
            if (!net->ep.initialized) return;
            net->pending_count = 0u;
            CoreNetClockTicked(&net->clock);
            trench_world_ring_push(&net->ring, net->world); /* every 60 Hz tick, not just sends */
        }
        if (CoreNetClockShouldSend(&net->clock)) ServerSend(net);
        for (uint32_t i = 0; i < MEALY_ACTORS; i++) {
            MealyActor *a = &net->actors[i];
            if (a->status != MEALY_ACTOR_OFF && now - a->last_seen > MEALY_TIMEOUT) { CoreNetDisconnect(&net->ep, a->peer, false); memset(a, 0, sizeof *a); }
        }
    } else {
        CoreNetInterpolatorAdvance(&net->interp, dt);
        if (net->state == MEALY_CLIENT_ACTIVE && now - net->last_ack >= 1.0) SendAck(net);
        if (net->state != MEALY_CLIENT_FAILED && now - net->last_seen > MEALY_TIMEOUT) net->state = MEALY_CLIENT_FAILED;
    }
}
/* ENet's graceful disconnect needs outgoing service to deliver the goodbye and hear the peer's
   ack; closing right after would leave the peer to learn of the leave only by timeout. */
static void LeaveFlush(CoreNetEndpoint *ep) {
    if (!ep->initialized)
        return;
    double deadline = CoreNetClockNow() + 0.1;
    CoreNetEvent ev;
    CoreNetFlush(ep);
    while (CoreNetClockNow() < deadline)
        if (CoreNetPoll(ep, 1, &ev)) CoreNetEventFree(&ev);
}
void MealyNetLeave(MealyNet *net) {
    if (!net) return;
    bool has_peer = false;
    if (net->is_server) {
        for (uint32_t i = 0; i < MEALY_ACTORS; i++) {
            if (net->actors[i].status != MEALY_ACTOR_OFF) {
                CoreNetDisconnect(&net->ep, net->actors[i].peer, false);
                has_peer = true;
            }
        }
    } else if (net->peer != CORE_NET_PEER_NONE) {
        CoreNetDisconnect(&net->ep, net->peer, false);
        has_peer = true;
    }
    if (has_peer) LeaveFlush(&net->ep);
    CoreNetClose(&net->ep);
    memset(net->actors, 0, sizeof net->actors);
    memset(&net->asm_, 0, sizeof net->asm_);
    net->pending_count = 0u;
    net->peer = CORE_NET_PEER_NONE;
}
double MealyNetRenderTick(const MealyNet *net) { return net ? CoreNetInterpolatorRenderTick(&net->interp) : 0.0; }
bool MealyNetSendInput(MealyNet *net, const TrenchInputCmd *in) {
    if (!net || net->is_server || !in || net->state == MEALY_CLIENT_FAILED) return false;
    unsigned char p[12u + 4u * TRENCH_INPUT_AXES];
    CoreNetWriter w = CoreNetWriterBegin(p, sizeof p);
    CoreNetWriteU32(&w, in->tick); CoreNetWriteU16(&w, in->player_id); CoreNetWriteU16(&w, in->kind); CoreNetWriteU32(&w, in->buttons);
    for (uint32_t i = 0u; i < TRENCH_INPUT_AXES; ++i) {
        uint32_t ax;
        memcpy(&ax, &in->axes[i], sizeof ax);
        CoreNetWriteU32(&w, ax);
    }
    SendMsg(net, net->peer, MEALY_MSG_CLIENT_INPUT, p, sizeof p, false); return true;
}
bool MealyNetSendCmd(MealyNet *net, const TrenchCmd *cmd) {
    if (!net || net->is_server || !cmd || net->state == MEALY_CLIENT_FAILED) return false;
    unsigned char p[25];
    CoreNetWriter w = CoreNetWriterBegin(p, sizeof p);
    CoreNetWriteU32(&w, ++net->cmd_seq); CoreNetWriteU8(&w, cmd->type); CoreNetWriteU32(&w, cmd->target); CoreNetWriteU32(&w, cmd->arg0);
    CoreNetWriteU32(&w, (uint32_t)cmd->arg1); CoreNetWriteU32(&w, (uint32_t)cmd->arg2); CoreNetWriteU32(&w, (uint32_t)cmd->arg3);
    SendMsg(net, net->peer, MEALY_MSG_CLIENT_CMD, p, sizeof p, true); return true;
}