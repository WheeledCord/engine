/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */
#ifndef CORE_MEALY_NET_H
#define CORE_MEALY_NET_H

#include "core/mealy_tick.h"
#include "core/net_clock.h"
#include "core/network.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MEALY_PROTOCOL      1u
#define MEALY_MAGIC         0x4D4C5931u /* "MLY1" */
#define MEALY_ACTORS        16u
#define MEALY_CHUNK_PAYLOAD 1300u       /* + 22 B hdr = 1322 < 1350 B UDP budget */
#define MEALY_CHUNK_HEADER  14u         /* tick4 + base4 + index2 + count2 + payload_len2 */
#define MEALY_MAX_CHUNKS    64u         /* u64 received mask; 64*1300 = 83200 B */
#define MEALY_BASE_NONE     0xFFFFFFFFu /* zero-base FULL baseline sentinel */
#define MEALY_TICK_RATE     60
#define MEALY_SEND_RATE     20
#define MEALY_TIMEOUT       5.0

enum { MEALY_MSG_HELLO = 1, MEALY_MSG_WELCOME = 2, MEALY_MSG_CLIENT_INPUT = 3, MEALY_MSG_CLIENT_CMD = 4,
       MEALY_MSG_WORLD_FULL_CHUNK = 5, MEALY_MSG_WORLD_DELTA_CHUNK = 6, MEALY_MSG_CLIENT_ACK = 7 };
enum { MEALY_REFUSE_NONE = 0, MEALY_REFUSE_PROTOCOL = 1, MEALY_REFUSE_VERSION = 2, MEALY_REFUSE_FULL = 3 };
enum { MEALY_ACTOR_OFF = 0, MEALY_ACTOR_WELCOMED = 1, MEALY_ACTOR_ACTIVE = 2 };
enum { MEALY_CLIENT_CONNECTING = 0, MEALY_CLIENT_BUILDING = 1, MEALY_CLIENT_ACTIVE = 2, MEALY_CLIENT_FAILED = 3 };

/* Single-authority: only the host steps the sim via `step` (wrap trench_world_step). `allow_cmd` is
   the game's policy for discrete client commands; NULL allows all. `tick_rate` and `send_rate`
   default to MEALY_TICK_RATE (60) and MEALY_SEND_RATE (20) when 0. */
typedef struct MealyConfig {
    uint32_t game_version, world_seed;
    uint32_t tick_rate, send_rate;
    void *user;
    void (*step)(void *user, TrenchWorld *world, const TrenchInputCmd *inputs, uint32_t input_count, uint32_t dt_q10);
    bool (*allow_cmd)(void *user, uint16_t player_id, const TrenchCmd *cmd);
} MealyConfig;
typedef struct MealyActor {
    uint8_t status; CoreNetPeer peer; uint16_t player_id;
    uint32_t acked, ack_bits, last_cmd; double last_seen;
} MealyActor;
typedef struct MealyAssembly {
    uint32_t tick, base; uint8_t kind; uint16_t count; uint32_t total;
    uint64_t received; /* bit i = chunk i arrived */
    uint8_t data[MEALY_MAX_CHUNKS * MEALY_CHUNK_PAYLOAD];
} MealyAssembly;
typedef struct MealyNet {
    bool is_server;
    CoreNetEndpoint ep; CoreNetClock clock; CoreNetInterpolator interp;
    TrenchWorld *world; TrenchWorldRing ring;
    MealyActor actors[MEALY_ACTORS]; MealyAssembly asm_; MealyConfig cfg;
    uint32_t schema_hash, tick, cmd_seq; /* tick/cmd_seq: client */
    uint32_t seed; /* client: the server's world seed, stored from WELCOME */
    uint16_t seq, player_id; uint8_t state; CoreNetPeer peer;
    double connect_time, last_seen, last_ack;
    TrenchInputCmd pending[64]; uint32_t pending_count; /* server: inputs for the next tick */
} MealyNet;

bool MealyNetHost(MealyNet *net, TrenchWorld *world, const MealyConfig *cfg, uint16_t port);
bool MealyNetJoin(MealyNet *net, TrenchWorld *world, const MealyConfig *cfg, const char *host, uint16_t port);
void MealyNetStep(MealyNet *net, double dt);
void MealyNetLeave(MealyNet *net);
double MealyNetRenderTick(const MealyNet *net);
bool MealyNetSendInput(MealyNet *net, const TrenchInputCmd *input);
bool MealyNetSendCmd(MealyNet *net, const TrenchCmd *cmd);
static inline uint16_t MealyNetPort(const MealyNet *net) { return CoreNetPort(&net->ep); }

#endif /* CORE_MEALY_NET_H */