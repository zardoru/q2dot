// Server: hosts a Quake II game library on top of Godot physics. Internally it
// speaks the rerelease game API (2023); vanilla game3 DLLs are adapted by
// game3_proxy.cpp, as in q2repro. Mirrors the structure of the original sv_*.c.
#include "server.h"
#include "localization.h"
#include "nav.h"
#include "common.h"
#include "files.h"
#include "physworld.h"

#include <dlfcn.h>
#include <stdarg.h>
#include <stdio.h>
#include <algorithm>

server_t sv;
server_static_t svs;
game_export_t *ge;
pmoveParams_t sv_pmp;

static void *game_library;
static game_import_t gi_import;
static std::vector<sv_client_t> svs_clients;
struct pending_conn_t {
    std::shared_ptr<NetChannel> chan;
    double time;
};
static std::vector<pending_conn_t> svs_pending;
static double svs_bytes_sent;  // frame bytes, for status  // connected, handshake not read yet
static bool svs_initialized;
static int svs_spawncount;
static std::unique_ptr<PhysWorld> sv_phys;
static std::vector<int> sv_inline;  // modelindex -> inline bsp model number (0 = none)

static cvar_t *maxclients, *sv_airaccelerate, *sv_paused, *sv_enforcetime, *deathmatch, *coop, *game_library_path;

PhysWorld *SV_Phys() { return sv_phys.get(); }

void SV_FreeEngine() { sv_phys.reset(); }
bool SV_Active() { return sv.state == ss_game; }

edict_t *EDICT_NUM(int n) { return (edict_t *)((byte *)ge->edicts + ge->edict_size * n); }
int NUM_FOR_EDICT(const edict_t *e) { return (int)(((const byte *)e - (const byte *)ge->edicts) / ge->edict_size); }

static sv_client_t *SV_ClientForEdict(const edict_t *ent) {
    if (!ent || !ge) return nullptr;
    int n = NUM_FOR_EDICT(ent);
    if (n < 1 || n > (int)svs_clients.size()) return nullptr;
    return &svs_clients[n - 1];
}

// ---------------------------------------------------------------------------
// world / collision (sv_world.c over Godot physics)

void SV_ClearWorld() {
    for (int i = 0; i < (int)ge->max_edicts; i++) {
        EDICT_NUM(i)->linked = false;
        sv_phys->unlink_edict(i);
        if (i < (int)sv.entities.size()) sv.entities[i] = server_entity_t{};
    }
}

int SV_MaxClients() { return (int)svs_clients.size(); }

void SV_UnlinkEdict(edict_t *ent) {
    if (!ent->linked) return;
    ent->linked = false;
    sv_phys->unlink_edict(NUM_FOR_EDICT(ent));
}

#define MAX_TOTAL_ENT_LEAFS 128

static void SV_LinkEdict(edict_t *ent) {
    int leafs[MAX_TOTAL_ENT_LEAFS];
    int clusters[MAX_TOTAL_ENT_LEAFS];
    int i, j, topnode;

    if (ent->linked) SV_UnlinkEdict(ent);
    if (ent == ge->edicts) return;
    if (!ent->inuse) return;
    if (!sv.bsp) return;

    int num = NUM_FOR_EDICT(ent);
    if (num >= (int)sv.entities.size()) sv.entities.resize(ge->max_edicts);
    server_entity_t &sent = sv.entities[num];
    VectorSubtract(ent->maxs, ent->mins, ent->size);

    // encode the size into the entity_state for client prediction
    if (ent->solid == SOLID_BBOX && !(ent->svflags & SVF_DEADMONSTER)) {
        ent->s.solid = svs.solid32 ? Q2_PackSolid32(ent->mins, ent->maxs) : (uint32_t)Q2_PackSolid16(ent->mins, ent->maxs);
    } else if (ent->solid == SOLID_BSP) {
        ent->s.solid = PACKED_BSP;
    } else {
        ent->s.solid = 0;
    }

    if (ent->solid == SOLID_BSP && (ent->s.angles[0] || ent->s.angles[1] || ent->s.angles[2])) {
        float max = 0;
        for (i = 0; i < 3; i++) {
            max = std::max(max, fabsf(ent->mins[i]));
            max = std::max(max, fabsf(ent->maxs[i]));
        }
        for (i = 0; i < 3; i++) {
            ent->absmin[i] = ent->s.origin[i] - max;
            ent->absmax[i] = ent->s.origin[i] + max;
        }
    } else {
        VectorAdd(ent->s.origin, ent->mins, ent->absmin);
        VectorAdd(ent->s.origin, ent->maxs, ent->absmax);
    }
    // movement is clipped an epsilon away from edges; check fully
    for (i = 0; i < 3; i++) {
        ent->absmin[i] -= 1;
        ent->absmax[i] += 1;
    }

    // link to PVS leafs
    sent.num_clusters = 0;
    ent->areanum = 0;
    ent->areanum2 = 0;
    int num_leafs = sv.bsp->BoxLeafnums(ent->absmin, ent->absmax, leafs, MAX_TOTAL_ENT_LEAFS, &topnode);
    for (i = 0; i < num_leafs; i++) {
        clusters[i] = sv.bsp->LeafCluster(leafs[i]);
        int area = sv.bsp->LeafArea(leafs[i]);
        if (area) {
            if (ent->areanum && ent->areanum != area)
                ent->areanum2 = area;
            else
                ent->areanum = area;
        }
    }
    if (num_leafs >= MAX_TOTAL_ENT_LEAFS) {
        sent.num_clusters = -1;
        sent.headnode = topnode;
    } else {
        sent.num_clusters = 0;
        for (i = 0; i < num_leafs; i++) {
            if (clusters[i] == -1) continue;
            for (j = 0; j < i; j++)
                if (clusters[j] == clusters[i]) break;
            if (j == i) {
                if (sent.num_clusters == MAX_ENT_CLUSTERS) {
                    sent.num_clusters = -1;
                    sent.headnode = topnode;
                    break;
                }
                sent.clusternums[sent.num_clusters++] = clusters[i];
            }
        }
    }

    if (!ent->linkcount) VectorCopy(ent->s.origin, ent->s.old_origin);
    ent->linkcount++;
    ent->linked = true;

    if (ent->solid == SOLID_NOT) return;

    int layer;
    if (ent->solid == SOLID_TRIGGER) {
        layer = LAYER_TRIGGER;
    } else if (ent->solid == SOLID_BSP) {
        layer = LAYER_EDICT;
        int m = (ent->s.modelindex > 0 && ent->s.modelindex < (int)sv_inline.size()) ? sv_inline[ent->s.modelindex] : 0;
        for (auto &b : sv_phys->model_brushes(m)) layer |= b.contents & WORLD_LAYER_MASK;
    } else {
        layer = LAYER_EDICT | CONTENTS_MONSTER;  // vanilla box hull contents
    }
    sv_phys->link_edict(num, ent->absmin, ent->absmax, layer);
}

static bool BoxesOverlap(const vec3_t amin, const vec3_t amax, const vec3_t bmin, const vec3_t bmax) {
    return !(amin[0] > bmax[0] || amin[1] > bmax[1] || amin[2] > bmax[2] || amax[0] < bmin[0] || amax[1] < bmin[1] ||
             amax[2] < bmin[2]);
}

static std::vector<PhysWorld::Hit> sv_hits;

static size_t SV_AreaEdicts(const vec3_t mins, const vec3_t maxs, edict_t **list, size_t maxcount, int areatype,
                            BoxEdictsFilter_t filter, void *filter_data) {
    vec3_t qmins, qmaxs;
    for (int i = 0; i < 3; i++) {
        qmins[i] = mins[i] - 0.5f;
        qmaxs[i] = maxs[i] + 0.5f;
    }
    sv_phys->query_box(qmins, qmaxs, areatype == AREA_SOLID ? LAYER_EDICT : LAYER_TRIGGER, sv_hits);
    std::vector<int> nums;
    for (auto &h : sv_hits) {
        if (h.kind != 1 || h.index <= 0 || h.index >= ge->num_edicts) continue;
        edict_t *e = EDICT_NUM(h.index);
        if (!e->linked || e->solid == SOLID_NOT) continue;
        if ((areatype == AREA_SOLID) == (e->solid == SOLID_TRIGGER)) continue;
        if (!BoxesOverlap(e->absmin, e->absmax, mins, maxs)) continue;
        nums.push_back(h.index);
    }
    std::sort(nums.begin(), nums.end());
    nums.erase(std::unique(nums.begin(), nums.end()), nums.end());
    // like q2repro: the return value counts every match, even past maxcount
    size_t count = 0;
    for (int n : nums) {
        edict_t *e = EDICT_NUM(n);
        if (filter) {
            int r = filter(e, filter_data);
            if ((r & ~BoxEdictsResult_End) == BoxEdictsResult_Skip) {
                if (r & BoxEdictsResult_End) break;
                continue;
            }
            if (count < maxcount) list[count] = e;
            count++;
            if (r & BoxEdictsResult_End) break;
            continue;
        }
        if (count < maxcount) list[count] = e;
        count++;
    }
    return count;
}

static int SV_InlineModelFor(const edict_t *ent) {
    int mi = ent->s.modelindex;
    if (mi <= 0 || mi >= (int)sv_inline.size() || !sv_inline[mi])
        Com_Error(ERR_DROP, "MOVETYPE_PUSH with a non bsp model");
    return sv_inline[mi];
}

// clip a box move against a single entity's hull (CM_TransformedBoxTrace)
static trace_t SV_ClipToEntity(const vec3_t start, const vec3_t mins, const vec3_t maxs, const vec3_t end,
                               edict_t *touch, int contentmask) {
    vec3_t start_l, end_l, forward, right, up, temp;
    VectorSubtract(start, touch->s.origin, start_l);
    VectorSubtract(end, touch->s.origin, end_l);

    bool bsp = touch->solid == SOLID_BSP;
    bool rotated = bsp && (touch->s.angles[0] || touch->s.angles[1] || touch->s.angles[2]);
    if (rotated) {
        AngleVectors(touch->s.angles, forward, right, up);
        VectorCopy(start_l, temp);
        start_l[0] = DotProduct(temp, forward);
        start_l[1] = -DotProduct(temp, right);
        start_l[2] = DotProduct(temp, up);
        VectorCopy(end_l, temp);
        end_l[0] = DotProduct(temp, forward);
        end_l[1] = -DotProduct(temp, right);
        end_l[2] = DotProduct(temp, up);
    }

    TraceWork tw;
    CM_InitTraceWork(tw, start_l, end_l, mins, maxs, contentmask);
    bool position = VectorCompare(start_l, end_l);
    if (bsp) {
        for (auto &b : sv_phys->model_brushes(SV_InlineModelFor(touch))) {
            if (position) CM_TestBoxInBrush(tw, b);
            else CM_ClipBoxToBrush(tw, b);
            if (tw.trace.allsolid) break;
        }
    } else {
        CollBrush box;
        CM_MakeBoxBrush(touch->mins, touch->maxs, CONTENTS_MONSTER, box);
        if (position) CM_TestBoxInBrush(tw, box);
        else CM_ClipBoxToBrush(tw, box);
    }

    trace_t trace = tw.trace;
    if (rotated && trace.fraction != 1.0f) {
        vec3_t a;
        VectorNegate(touch->s.angles, a);
        AngleVectors(a, forward, right, up);
        VectorCopy(trace.plane.normal, temp);
        trace.plane.normal[0] = DotProduct(temp, forward);
        trace.plane.normal[1] = -DotProduct(temp, right);
        trace.plane.normal[2] = DotProduct(temp, up);
    }
    for (int i = 0; i < 3; i++) trace.endpos[i] = start[i] + trace.fraction * (end[i] - start[i]);
    return trace;
}

trace_t SV_Trace(const vec3_t start, const vec3_t mins_in, const vec3_t maxs_in, const vec3_t end, edict_t *passedict,
                        contents_t contentmask) {
    static const vec3_t zero = {0, 0, 0};
    const float *mins = mins_in ? mins_in : zero;
    const float *maxs = maxs_in ? maxs_in : zero;

    TraceWork tw;
    CM_InitTraceWork(tw, start, end, mins, maxs, contentmask);
    std::vector<int> touched_edicts;
    sv_phys->trace_world(tw, &touched_edicts);
    trace_t trace = tw.trace;
    trace.ent = ge->edicts;
    if (trace.fraction == 0) return trace;  // blocked by the world

    // ---- entities (SV_ClipMoveToEntities)
    vec3_t boxmins, boxmaxs;
    for (int i = 0; i < 3; i++) {
        if (end[i] > start[i]) {
            boxmins[i] = start[i] + mins[i] - 1;
            boxmaxs[i] = end[i] + maxs[i] + 1;
        } else {
            boxmins[i] = end[i] + mins[i] - 1;
            boxmaxs[i] = start[i] + maxs[i] + 1;
        }
    }
    std::sort(touched_edicts.begin(), touched_edicts.end());
    for (int num : touched_edicts) {
        edict_t *touch = EDICT_NUM(num);
        if (!touch->linked) continue;
        if (touch->solid == SOLID_NOT || touch->solid == SOLID_TRIGGER) continue;
        if (touch == passedict) continue;
        if (trace.allsolid) return trace;
        if (passedict) {
            if (touch->owner == passedict) continue;  // don't clip against own missiles
            if (passedict->owner == touch) continue;  // don't clip against owner
        }
        if (!(contentmask & CONTENTS_DEADMONSTER) && (touch->svflags & SVF_DEADMONSTER)) continue;
        if (!BoxesOverlap(touch->absmin, touch->absmax, boxmins, boxmaxs)) continue;

        trace_t t = SV_ClipToEntity(start, mins, maxs, end, touch, contentmask);
        if (t.allsolid || t.startsolid || t.fraction < trace.fraction) {
            t.ent = touch;
            if (trace.startsolid) {
                trace = t;
                trace.startsolid = true;
            } else {
                trace = t;
            }
        } else if (t.startsolid) {
            trace.startsolid = true;
        }
    }
    return trace;
}

// gi.clip: trace against one entity only (the world when it's edicts[0])
static trace_t SV_Clip(edict_t *entity, const vec3_t start, const vec3_t mins_in, const vec3_t maxs_in, const vec3_t end,
                       contents_t contentmask) {
    static const vec3_t zero = {0, 0, 0};
    const float *mins = mins_in ? mins_in : zero;
    const float *maxs = maxs_in ? maxs_in : zero;
    trace_t t;
    if (!entity || entity == ge->edicts) {
        TraceWork tw;
        CM_InitTraceWork(tw, start, end, mins, maxs, contentmask);
        sv_phys->trace_world(tw, nullptr);
        t = tw.trace;
    } else {
        t = SV_ClipToEntity(start, mins, maxs, end, entity, contentmask);
    }
    t.ent = entity ? entity : ge->edicts;
    return t;
}

contents_t SV_PointContents(const vec3_t p) {
    int contents = sv.bsp ? sv.bsp->PointContents(p, sv.bsp->models[0].headnode) : 0;
    static std::vector<edict_t *> touch;
    touch.resize(ge->max_edicts);
    size_t num = std::min(SV_AreaEdicts(p, p, touch.data(), touch.size(), AREA_SOLID, nullptr, nullptr), touch.size());
    for (size_t i = 0; i < num; i++) {
        edict_t *hit = touch[i];
        vec3_t lp;
        VectorSubtract(p, hit->s.origin, lp);
        if (hit->solid == SOLID_BSP) {
            if (hit->s.angles[0] || hit->s.angles[1] || hit->s.angles[2]) {
                vec3_t f, r, u, t;
                AngleVectors(hit->s.angles, f, r, u);
                VectorCopy(lp, t);
                lp[0] = DotProduct(t, f);
                lp[1] = -DotProduct(t, r);
                lp[2] = DotProduct(t, u);
            }
            for (auto &b : sv_phys->model_brushes(SV_InlineModelFor(hit)))
                if (CM_PointInBrush(lp, b)) contents |= b.contents;
        } else {
            if (lp[0] > hit->mins[0] && lp[1] > hit->mins[1] && lp[2] > hit->mins[2] && lp[0] < hit->maxs[0] &&
                lp[1] < hit->maxs[1] && lp[2] < hit->maxs[2])
                contents |= CONTENTS_MONSTER;  // vanilla box hulls are always CONTENTS_MONSTER
        }
    }
    return (contents_t)contents;
}

// ---------------------------------------------------------------------------
// messaging

static void SV_ClientPrintf(sv_client_t *cl, int level, const char *text) {
    cl->reliable.byte_(svc_print);
    cl->reliable.byte_(level);
    cl->reliable.string(text);
}

static void SV_BroadcastPrintf(int level, const char *text) {
    bool any_local = false;
    for (auto &cl : svs_clients) {
        if (cl.state < cs_connected) continue;
        if (cl.chan && cl.chan->is_local()) any_local = true;
        SV_ClientPrintf(&cl, level, text);
    }
    if (!any_local) Com_Printf("%s", text);
}

static void SV_BroadcastReliable(const MsgWriter &m) {
    for (auto &cl : svs_clients)
        if (cl.state >= cs_connected) cl.reliable.append(m.data.data(), m.data.size());
}

static bool SV_InPVSorPHS(const vec3_t p1, const vec3_t p2, int which);

// A game message must start with an svc byte. A bad one would desync every client's
// parser and drop them, so discard it here with a warning instead.
static bool SV_CheckGameMessage(const char *how) {
    const auto &d = sv.multicast.data;
    if (!d.empty() && d[0] > 0 && d[0] < svc_last) return true;
    std::string hex;
    for (size_t i = 0; i < d.size() && i < 32; i++) hex += va("%02x ", d[i]);
    Com_Printf("^3%s: discarding bad game message (%d bytes): %s\n", how, (int)d.size(), hex.c_str());
    sv.multicast.clear();
    return false;
}

static void SV_Multicast(const vec3_t origin, multicast_t to, bool reliable) {
    if (!SV_CheckGameMessage("multicast")) return;
    int which = -1;
    switch (to) {
    case MULTICAST_ALL: break;
    case MULTICAST_PHS: which = 1; break;
    case MULTICAST_PVS: which = 0; break;
    }
    for (auto &cl : svs_clients) {
        if (cl.state < cs_connected) continue;
        if (cl.state != cs_spawned && !reliable) continue;
        if (which >= 0 && origin && cl.edict) {
            vec3_t org;
            VectorAdd(cl.edict->s.origin, cl.edict->client->ps.viewoffset, org);
            org[2] += cl.edict->client->ps.pmove.viewheight;
            if (!SV_InPVSorPHS(org, origin, which)) continue;
        }
        (reliable ? cl.reliable : cl.unreliable).append(sv.multicast.data.data(), sv.multicast.data.size());
    }
    sv.multicast.clear();
}

static void SV_Unicast(edict_t *ent, bool reliable, uint32_t dupe_key) {
    if (!SV_CheckGameMessage("unicast")) return;
    sv_client_t *cl = SV_ClientForEdict(ent);
    if (cl && cl->state >= cs_connected)
        (reliable ? cl->reliable : cl->unreliable).append(sv.multicast.data.data(), sv.multicast.data.size());
    sv.multicast.clear();
}

#define SND_VOLUME 1
#define SND_ATTENUATION 2
#define SND_POS 4
#define SND_ENT 8
#define SND_OFFSET 16

// target: only this client hears it (gi.local_sound); null for everyone in range
static void SV_StartSoundTo(edict_t *target, const vec3_t origin, edict_t *entity, int channel, int soundindex, float volume,
                            float attenuation, float timeofs) {
    if (volume < 0 || volume > 1.0f) Com_Error(ERR_DROP, "SV_StartSound: volume = %f", volume);
    if (attenuation < 0 || attenuation > 4) Com_Error(ERR_DROP, "SV_StartSound: attenuation = %f", attenuation);
    if (timeofs < 0 || timeofs > 0.255f) Com_Error(ERR_DROP, "SV_StartSound: timeofs = %f", timeofs);

    int ent = NUM_FOR_EDICT(entity);
    bool use_phs = true;
    if (channel & CHAN_NO_PHS_ADD) use_phs = false;
    bool reliable = (channel & CHAN_RELIABLE) != 0;
    channel &= 7;

    int flags = SND_ENT | SND_POS;
    if (volume != 1.0f) flags |= SND_VOLUME;
    if (attenuation != ATTN_NORM) flags |= SND_ATTENUATION;
    if (timeofs) flags |= SND_OFFSET;

    vec3_t org;
    if (origin) {
        VectorCopy(origin, org);
    } else if (entity->solid == SOLID_BSP) {
        for (int i = 0; i < 3; i++) org[i] = entity->s.origin[i] + 0.5f * (entity->mins[i] + entity->maxs[i]);
    } else {
        VectorCopy(entity->s.origin, org);
    }

    MsgWriter m;
    m.byte_(svc_sound);
    m.byte_(flags);
    m.short_(soundindex);
    if (flags & SND_VOLUME) m.byte_((int)(volume * 255));
    if (flags & SND_ATTENUATION) m.byte_((int)(attenuation * 64));
    if (flags & SND_OFFSET) m.byte_((int)(timeofs * 1000));
    m.short_((ent << 3) | channel);
    m.pos(org);

    for (auto &cl : svs_clients) {
        if (cl.state != cs_spawned) continue;
        if (target && cl.edict != target) continue;
        if (attenuation != ATTN_NONE && use_phs && cl.edict && !target) {
            vec3_t vo;
            VectorAdd(cl.edict->s.origin, cl.edict->client->ps.viewoffset, vo);
            vo[2] += cl.edict->client->ps.pmove.viewheight;
            if (!SV_InPVSorPHS(vo, org, 1)) continue;
        }
        (reliable ? cl.reliable : cl.unreliable).append(m.data.data(), m.data.size());
    }
}

static void SV_StartSound(const vec3_t origin, edict_t *entity, soundchan_t channel, int soundindex, float volume,
                          float attenuation, float timeofs) {
    SV_StartSoundTo(nullptr, origin, entity, channel, soundindex, volume, attenuation, timeofs);
}

// ---------------------------------------------------------------------------
// game imports

static void PF_Broadcast_Print(int level, const char *msg) { SV_BroadcastPrintf(level, msg); }
static void PF_Com_Print(const char *msg) { Com_Printf("%s", msg); }

static void PF_Client_Print(edict_t *ent, int level, const char *msg) {
    if (!ent) {
        Com_Printf("%s", msg);
        return;
    }
    sv_client_t *cl = SV_ClientForEdict(ent);
    if (!cl) Com_Error(ERR_DROP, "cprintf to a non-client");
    if (cl->state >= cs_connected) SV_ClientPrintf(cl, level, msg);
}

static void PF_Center_Print(edict_t *ent, const char *msg) {
    sv_client_t *cl = SV_ClientForEdict(ent);
    if (!cl) return;
    cl->reliable.byte_(svc_centerprint);
    cl->reliable.string(msg);
}

[[noreturn]] static void PF_Com_Error(const char *msg) { Com_Error(ERR_DROP, "Game Error: %s", msg); }

// TODO(step 4): real localization (loc_english.txt) and svc_locprint for cgame clients
static void PF_Loc_Print(edict_t *ent, int level, const char *base, const char **args, size_t num_args) {
    std::string out = Loc_Localize(base, true, args, num_args);
    int type = level & ~(PRINT_BROADCAST | PRINT_NO_NOTIFY);  // a value, not bits
    if (level & PRINT_BROADCAST) {
        int l = type;
        if (l > PRINT_CHAT && l != PRINT_TTS) l = PRINT_CHAT;
        PF_Broadcast_Print(l, out.c_str());
    } else if (type == PRINT_CENTER || type == PRINT_TYPEWRITER) {
        PF_Center_Print(ent, out.c_str());
    } else {
        PF_Client_Print(ent, level & ~PRINT_NO_NOTIFY, out.c_str());
    }
}

static void PF_Configstring(int index, const char *val) {
    if (index < 0 || index >= svs.csr->end) Com_Error(ERR_DROP, "configstring: bad index %i", index);
    if (!val) val = "";
    sv.configstrings[index] = val;
    if (sv.state != ss_loading) {
        MsgWriter m;
        m.byte_(svc_configstring);
        m.short_(index);
        m.string(val);
        SV_BroadcastReliable(m);
    }
}

static const char *PF_GetConfigstring(int index) {
    if (index < 0 || index >= svs.csr->end) Com_Error(ERR_DROP, "get_configstring: bad index %i", index);
    return sv.configstrings[index].c_str();
}

static int SV_FindIndex(const char *name, int start, int max) {
    if (!name || !name[0]) return 0;
    int i;
    for (i = 1; i < max && !sv.configstrings[start + i].empty(); i++)
        if (sv.configstrings[start + i] == name) return i;
    if (i == max) Com_Error(ERR_DROP, "*Index: overflow");
    PF_Configstring(start + i, name);
    if (start == svs.csr->models) {
        if ((int)sv_inline.size() <= i) sv_inline.resize(i + 1, 0);
        sv_inline[i] = sv.bsp ? std::max(0, sv.bsp->InlineModel(name)) : 0;
    }
    return i;
}

static int PF_ModelIndex(const char *name) { return SV_FindIndex(name, svs.csr->models, svs.csr->max_models); }
static int PF_SoundIndex(const char *name) { return SV_FindIndex(name, svs.csr->sounds, svs.csr->max_sounds); }
static int PF_ImageIndex(const char *name) { return SV_FindIndex(name, svs.csr->images, svs.csr->max_images); }

static void PF_setmodel(edict_t *ent, const char *name) {
    if (!name) Com_Error(ERR_DROP, "PF_setmodel: NULL");
    ent->s.modelindex = PF_ModelIndex(name);
    if (name[0] == '*') {
        int m = sv.bsp->InlineModel(name);
        if (m < 0) Com_Error(ERR_DROP, "PF_setmodel: bad inline model %s", name);
        VectorCopy(sv.bsp->models[m].mins, ent->mins);
        VectorCopy(sv.bsp->models[m].maxs, ent->maxs);
        SV_LinkEdict(ent);
    }
}

static bool SV_InPVSorPHS(const vec3_t p1, const vec3_t p2, int which, bool portals) {
    if (!sv.bsp) return true;
    static std::vector<uint8_t> row;
    int leaf = sv.bsp->PointLeafnum(p1);
    int cluster = sv.bsp->LeafCluster(leaf);
    int area1 = sv.bsp->LeafArea(leaf);
    sv.bsp->ClusterRow(cluster, which, row);
    leaf = sv.bsp->PointLeafnum(p2);
    cluster = sv.bsp->LeafCluster(leaf);
    int area2 = sv.bsp->LeafArea(leaf);
    if (cluster >= 0 && !(row[cluster >> 3] & (1 << (cluster & 7)))) return false;
    if (portals && !sv.bsp->AreasConnected(area1, area2)) return false;
    return true;
}
static bool SV_InPVSorPHS(const vec3_t p1, const vec3_t p2, int which) { return SV_InPVSorPHS(p1, p2, which, true); }

static qboolean PF_inPVS(const vec3_t p1, const vec3_t p2, bool portals) { return SV_InPVSorPHS(p1, p2, 0, portals) ? qtrue : qfalse; }
static qboolean PF_inPHS(const vec3_t p1, const vec3_t p2, bool portals) { return SV_InPVSorPHS(p1, p2, 1, portals) ? qtrue : qfalse; }
static void PF_SetAreaPortalState(int portal, bool open) {
    if (sv.bsp) sv.bsp->SetAreaPortalState(portal, open);
}
static qboolean PF_AreasConnected(int a1, int a2) { return (!sv.bsp || sv.bsp->AreasConnected(a1, a2)) ? qtrue : qfalse; }


static void PF_WriteChar(int c) { sv.multicast.char_(c); }
static void PF_WriteByte(int c) { sv.multicast.byte_(c); }
static void PF_WriteShort(int c) { sv.multicast.short_(c); }
static void PF_WriteLong(int c) { sv.multicast.long_(c); }
static void PF_WriteFloat(float f) { sv.multicast.float_(f); }
static void PF_WriteString(const char *s) { sv.multicast.string(s ? s : ""); }
static void PF_WritePos(const vec3_t p) { sv.multicast.pos(p); }
static void PF_WriteDir(const vec3_t d) { sv.multicast.dir(d); }
static void PF_WriteAngle(float f) { sv.multicast.angle(f); }
static void PF_WriteEntity(const edict_t *e) { sv.multicast.short_(e ? NUM_FOR_EDICT(e) : 0); }

static void *PF_TagMalloc(size_t size, int tag) { return Z_TagMalloc((unsigned)size, (unsigned)tag); }
static void PF_TagFree(void *p) { Z_Free(p); }
static void PF_FreeTags(int tag) { Z_FreeTags((unsigned)tag); }

static cvar_t *PF_cvar(const char *n, const char *v, int f) { return Cvar_Get(n, v, f); }
static cvar_t *PF_cvar_set(const char *n, const char *v) { return Cvar_Set(n, v); }
static cvar_t *PF_cvar_forceset(const char *n, const char *v) { return Cvar_ForceSet(n, v); }
static int PF_argc() { return Cmd_Argc(); }
static const char *PF_argv(int n) { return Cmd_Argv(n); }
static const char *PF_args() { return Cmd_Args(); }
static void PF_AddCommandString(const char *s) { Cbuf_AddText(s); }
static void PF_DebugGraph(float, int) {}

static void PF_unlinkentity(edict_t *ent) { SV_UnlinkEdict(ent); }
static void PF_linkentity(edict_t *ent) { SV_LinkEdict(ent); }

static void PF_local_sound(edict_t *target, const vec3_t origin, edict_t *ent, soundchan_t channel, int soundindex, float volume,
                           float attenuation, float timeofs, uint32_t dupe_key) {
    SV_StartSoundTo(target, origin, ent, channel, soundindex, volume, attenuation, timeofs);
}

static size_t PF_Info_ValueForKey(const char *s, const char *key, char *buffer, size_t len) {
    return Q_strlcpy(buffer, Info_ValueForKey(s, key), len);
}

// rerelease bot / nav / debug-draw imports: not supported
static void PF_Bot_RegisterEdict(const edict_t *e) { Nav_RegisterEdict(e); }
static void PF_Bot_UnRegisterEdict(const edict_t *e) { Nav_UnRegisterEdict(e); }
static GoalReturnCode PF_Bot_MoveToPoint(const edict_t *, const vec3_t, const float) { return GoalReturnCode_Error; }
static GoalReturnCode PF_Bot_FollowActor(const edict_t *, const edict_t *) { return GoalReturnCode_Error; }
static bool PF_GetPathToGoal(const PathRequest *request, PathInfo *info) { return Nav_GetPathToGoal(request, info); }
static void PF_Draw_Line(const vec3_t, const vec3_t, const rgba_t *, const float, const bool) {}
static void PF_Draw_Point(const vec3_t, const float, const rgba_t *, const float, const bool) {}
static void PF_Draw_Circle(const vec3_t, const float, const rgba_t *, const float, const bool) {}
static void PF_Draw_Bounds(const vec3_t, const vec3_t, const rgba_t *, const float, const bool) {}
static void PF_Draw_Sphere(const vec3_t, const float, const rgba_t *, const float, const bool) {}
static void PF_Draw_OrientedWorldText(const vec3_t, const char *, const rgba_t *, const float, const float, const bool) {}
static void PF_Draw_StaticWorldText(const vec3_t, const vec3_t, const char *, const rgba_t *, const float, const float, const bool) {}
static void PF_Draw_Cylinder(const vec3_t, const float, const float, const rgba_t *, const float, const bool) {}
static void PF_Draw_Ray(const vec3_t, const vec3_t, const float, const float, const rgba_t *, const float, const bool) {}
static void PF_Draw_Arrow(const vec3_t, const vec3_t, const float, const rgba_t *, const rgba_t *, const float, const bool) {}
// "solely for platforms that need match result data": the rerelease game writes the
// match report into the message buffer first (every 45 s), so discard it as q2repro does
static void PF_ReportMatchDetails_Multicast(bool) { sv.multicast.clear(); }
static uint32_t PF_ServerFrame() { return (uint32_t)sv.framenum; }
static void PF_SendToClipBoard(const char *) {}
static void *PF_GetExtension(const char *) { return nullptr; }

// ---------------------------------------------------------------------------
// game library

static void SV_ShutdownGameProgs() {
    if (ge && ge->Shutdown) ge->Shutdown();
    ge = nullptr;
    if (game_library) dlclose(game_library);
    game_library = nullptr;
}

static void SV_InitGameProgs() {
    SV_ShutdownGameProgs();
    std::vector<std::string> candidates;
    if (game_library_path->string[0]) candidates.push_back(game_library_path->string);
    std::string libdir = Cvar_VariableString("libdir");
    const char *gamename = Cvar_VariableString("game");
    const char *rr = Cvar_VariableString("rerelease_dir");
    if (rr[0] && !Cvar_VariableValue("game_legacy")) {
        // rerelease game library (q2repro naming: game_<arch>.so)
        std::string g = gamename[0] ? gamename : "baseq2";
        candidates.push_back(libdir + "/" + g + "/game_x86_64.so");  // our own build first
        candidates.push_back(std::string(rr) + "/" + g + "/game_x86_64.so");
        candidates.push_back(std::string(rr) + "/baseq2/game_x86_64.so");
    }
    candidates.push_back(FS_GameDirPath() + "/gamex86_64.so");
    candidates.push_back(libdir + "/" + (gamename[0] ? gamename : "baseq2") + "/gamex86_64.so");
    candidates.push_back(libdir + "/baseq2/gamex86_64.so");

    for (auto &c : candidates) {
        game_library = dlopen(c.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (game_library) {
            Com_Printf("Loaded game library %s\n", c.c_str());
            break;
        }
        Com_DPrintf("dlopen %s: %s\n", c.c_str(), dlerror());
    }
    if (!game_library) Com_Error(ERR_DROP, "Failed to load game library");

    typedef game_export_t *(*GetGameAPI_t)(game_import_t *);
    auto GetGameAPI = (GetGameAPI_t)dlsym(game_library, "GetGameAPI");
    if (!GetGameAPI) Com_Error(ERR_DROP, "GetGameAPI not found in game library");

    game_import_t &gi = gi_import;
    gi = game_import_t{};
    gi.Broadcast_Print = PF_Broadcast_Print;
    gi.Com_Print = PF_Com_Print;
    gi.Client_Print = PF_Client_Print;
    gi.Center_Print = PF_Center_Print;
    gi.sound = [](edict_t *e, soundchan_t ch, int si, float v, float a, float t) { SV_StartSound(nullptr, e, ch, si, v, a, t); };
    gi.positioned_sound = SV_StartSound;
    gi.local_sound = PF_local_sound;
    gi.configstring = PF_Configstring;
    gi.get_configstring = PF_GetConfigstring;
    gi.Com_Error = PF_Com_Error;
    gi.modelindex = PF_ModelIndex;
    gi.soundindex = PF_SoundIndex;
    gi.imageindex = PF_ImageIndex;
    gi.setmodel = PF_setmodel;
    gi.trace = SV_Trace;
    gi.clip = SV_Clip;
    gi.pointcontents = SV_PointContents;
    gi.inPVS = PF_inPVS;
    gi.inPHS = PF_inPHS;
    gi.SetAreaPortalState = PF_SetAreaPortalState;
    gi.AreasConnected = PF_AreasConnected;
    gi.linkentity = PF_linkentity;
    gi.unlinkentity = PF_unlinkentity;
    gi.BoxEdicts = SV_AreaEdicts;
    gi.multicast = SV_Multicast;
    gi.unicast = SV_Unicast;
    gi.WriteChar = PF_WriteChar;
    gi.WriteByte = PF_WriteByte;
    gi.WriteShort = PF_WriteShort;
    gi.WriteLong = PF_WriteLong;
    gi.WriteFloat = PF_WriteFloat;
    gi.WriteString = PF_WriteString;
    gi.WritePosition = PF_WritePos;
    gi.WriteDir = PF_WriteDir;
    gi.WriteAngle = PF_WriteAngle;
    gi.WriteEntity = PF_WriteEntity;
    gi.TagMalloc = PF_TagMalloc;
    gi.TagFree = PF_TagFree;
    gi.FreeTags = PF_FreeTags;
    gi.cvar = PF_cvar;
    gi.cvar_set = PF_cvar_set;
    gi.cvar_forceset = PF_cvar_forceset;
    gi.argc = PF_argc;
    gi.argv = PF_argv;
    gi.args = PF_args;
    gi.AddCommandString = PF_AddCommandString;
    gi.DebugGraph = PF_DebugGraph;
    gi.GetExtension = PF_GetExtension;
    gi.Bot_RegisterEdict = PF_Bot_RegisterEdict;
    gi.Bot_UnRegisterEdict = PF_Bot_UnRegisterEdict;
    gi.Bot_MoveToPoint = PF_Bot_MoveToPoint;
    gi.Bot_FollowActor = PF_Bot_FollowActor;
    gi.GetPathToGoal = PF_GetPathToGoal;
    gi.Loc_Print = PF_Loc_Print;
    gi.Draw_Line = PF_Draw_Line;
    gi.Draw_Point = PF_Draw_Point;
    gi.Draw_Circle = PF_Draw_Circle;
    gi.Draw_Bounds = PF_Draw_Bounds;
    gi.Draw_Sphere = PF_Draw_Sphere;
    gi.Draw_OrientedWorldText = PF_Draw_OrientedWorldText;
    gi.Draw_StaticWorldText = PF_Draw_StaticWorldText;
    gi.Draw_Cylinder = PF_Draw_Cylinder;
    gi.Draw_Ray = PF_Draw_Ray;
    gi.Draw_Arrow = PF_Draw_Arrow;
    gi.ReportMatchDetails_Multicast = PF_ReportMatchDetails_Multicast;
    gi.ServerFrame = PF_ServerFrame;
    gi.SendToClipBoard = PF_SendToClipBoard;
    gi.Info_ValueForKey = PF_Info_ValueForKey;
    gi.Info_RemoveKey = Info_RemoveKey;
    gi.Info_SetValueForKey = Info_SetValueForKey;

    // rerelease games run at 40 Hz (3 physics ticks); game3 games at 10 Hz
    gi.tick_rate = 40;
    gi.frame_time_s = 0.025f;
    gi.frame_time_ms = 25;

    // q2repro's detection: a game3 GetGameAPI just copies the import struct and
    // returns version 3; the proxy then calls it again with a real game3 import
    game_import_t import = gi;
    ge = GetGameAPI(&import);
    if (!ge) Com_Error(ERR_DROP, "GetGameAPI returned NULL");
    Com_DPrintf("Game API version: %d\n", ge->apiversion);
    if (ge->apiversion == GAME_API_VERSION) {
        svs.game_type = GT_RERELEASE;
        svs.csr = &cs_remap_rerelease;
        svs.solid32 = true;
        svs.frame_ms = 25;
    } else if (ge->apiversion == GAME3_API_VERSION_OLD || ge->apiversion == GAME3_API_VERSION_NEW) {
        if (ge->apiversion == GAME3_API_VERSION_NEW) {
            ge = nullptr;
            Com_Error(ERR_DROP, "Q2PRO extended game3 API not supported");
        }
        svs.game_type = GT_GAME3;
        svs.csr = &cs_remap_old;
        svs.solid32 = false;
        svs.frame_ms = 100;
        import = gi;
        import.tick_rate = 10;
        import.frame_time_s = 0.1f;
        import.frame_time_ms = 100;
        ge = GetGame3Proxy(&import, (void *)GetGameAPI, dlsym(game_library, "GetGameAPIEx"));
    } else {
        int v = ge->apiversion;
        ge = nullptr;
        Com_Error(ERR_DROP, "Game is version %i, expected %i or 3", v, GAME_API_VERSION);
    }
    Com_Printf("Game API: %s\n", svs.game_type == GT_RERELEASE ? "rerelease (2023)" : "vanilla (3)");
    ge->PreInit();
    ge->Init();  // the game sets max_edicts here
    if (sv.entities.size() != ge->max_edicts) sv.entities.assign(ge->max_edicts, server_entity_t{});
}

// ---------------------------------------------------------------------------
// server lifecycle

static void SV_InitGame() {
    if (svs_initialized) SV_Shutdown("Server restarted\n");
    Cvar_GetLatchedVars();
    svs_initialized = true;

    // vanilla: a dedicated server is always multiplayer
    if (Cvar_VariableValue("dedicated") && !Cvar_VariableValue("coop")) Cvar_FullSet("deathmatch", "1", CVAR_SERVERINFO | CVAR_LATCH);
    if (Cvar_VariableValue("coop") && Cvar_VariableValue("deathmatch")) {
        Com_Printf("Deathmatch and Coop both set, disabling Coop\n");
        Cvar_FullSet("coop", "0", CVAR_SERVERINFO | CVAR_LATCH);
    }
    if (Cvar_VariableValue("deathmatch")) {
        if (maxclients->value <= 1) Cvar_FullSet("maxclients", "8", CVAR_SERVERINFO | CVAR_LATCH);
    } else if (Cvar_VariableValue("coop")) {
        if (maxclients->value <= 1 || maxclients->value > 4) Cvar_FullSet("maxclients", "4", CVAR_SERVERINFO | CVAR_LATCH);
    } else {
        Cvar_FullSet("maxclients", "1", CVAR_SERVERINFO | CVAR_LATCH);
    }

    // keep existing connections (e.g. the local client) across the restart
    std::vector<sv_client_t> keep;
    for (auto &c : svs_clients)
        if (c.state >= cs_connected) keep.push_back(c);
    svs_clients.assign(std::max(1, maxclients->integer), sv_client_t{});
    if (maxclients->integer > 1 || Cvar_VariableValue("dedicated")) NET_ServerOpen(Cvar_Get("net_port", va("%d", PORT_SERVER), CVAR_NOSET)->integer);
    else NET_ServerClose();
    for (size_t i = 0; i < keep.size() && i < svs_clients.size(); i++) {
        svs_clients[i] = keep[i];
        svs_clients[i].state = cs_connected;
        svs_clients[i].need_gamestate = true;
        svs_clients[i].edict = nullptr;
    }

    SV_InitGameProgs();
    for (size_t i = 0; i < svs_clients.size(); i++) {
        edict_t *ent = EDICT_NUM((int)i + 1);
        ent->s.number = (int)i + 1;
        svs_clients[i].edict = ent;
        svs_clients[i].lastcmd = q2cmd_t{};
    }
    // connections that survived need ClientConnect again, after the next spawn
    for (auto &cl : svs_clients)
        if (cl.state >= cs_connected) cl.need_connect = true;
}

static bool SV_GameConnect(sv_client_t &cl) {
    cl.need_connect = false;
    std::vector<char> ui(cl.userinfo.begin(), cl.userinfo.end());
    ui.resize(MAX_STRING_CHARS, 0);
    if (!ge->ClientConnect(cl.edict, ui.data(), "", false)) {
        Com_Printf("Client rejected by game: %s\n", Info_Value(ui.data(), "rejmsg").c_str());
        MsgWriter m;
        m.byte_(svc_print);
        m.byte_(PRINT_HIGH);
        m.string(va("Connection refused: %s\n", Info_Value(ui.data(), "rejmsg").c_str()));
        m.byte_(svc_disconnect);
        if (cl.chan) cl.chan->send(m.data, true);
        cl.state = cs_free;
        cl.chan.reset();
        return false;
    }
    cl.userinfo = ui.data();
    cl.name = Info_Value(ui.data(), "name");
    return true;
}

static void SV_SpawnServer(const char *server, const char *spawnpoint, int loadgame) {
    Com_Printf("------- Server Initialization -------\n");
    Com_DPrintf("SpawnServer: %s\n", server);
    double t0 = Sys_Milliseconds();

    svs_spawncount++;
    sv.state = ss_dead;
    sv.bsp.reset();
    sv.configstrings.assign(MAX_MAX_CONFIGSTRINGS, std::string());
    sv.multicast.clear();
    sv.framenum = 0;
    sv.time_accum = 0;
    sv.name = server;
    sv.spawnpoint = spawnpoint;
    sv.configstrings[CS_NAME] = server;
    sv.servercount = svs_spawncount;

    if (Cvar_VariableValue("deathmatch")) {
        sv.configstrings[svs.csr->airaccel] = va("%g", sv_airaccelerate->value);
        sv_pmp.airaccelerate = sv_airaccelerate->value != 0;
    } else {
        sv.configstrings[svs.csr->airaccel] = "0";
        sv_pmp.airaccelerate = false;
    }

    for (size_t i = 0; i < svs_clients.size(); i++) {
        sv_client_t &cl = svs_clients[i];
        if (cl.state > cs_connected) cl.state = cs_connected;
        cl.lastframe = -1;
        cl.need_gamestate = true;
        // a loaded game (ReadGameJson) reallocates the edicts: don't keep old pointers
        cl.edict = EDICT_NUM((int)i + 1);
    }

    std::string mapfile = std::string("maps/") + server + ".bsp";
    sv.configstrings[svs.csr->models + 1] = mapfile;
    sv.bsp = BSP_Load(mapfile.c_str());
    if (!sv.bsp) Com_Error(ERR_DROP, "Couldn't load %s", mapfile.c_str());
    sv.configstrings[svs.csr->mapchecksum] = va("%i", (int)sv.bsp->checksum);

    // clear physics interaction links and build the collision world
    for (int i = 0; i < (int)ge->max_edicts; i++) {
        edict_t *e = EDICT_NUM(i);
        e->linked = false;
        sv.entities[i] = server_entity_t{};
    }
    sv_phys->load(sv.bsp);

    sv_inline.assign(svs.csr->max_models, 0);
    for (int i = 1; i < (int)sv.bsp->models.size(); i++) {
        if (i + 1 >= svs.csr->max_models) break;
        sv.configstrings[svs.csr->models + 1 + i] = va("*%i", i);
        sv_inline[i + 1] = i;
    }

    sv.state = ss_loading;
    Nav_Load(sv.name.c_str());
    ge->SpawnEntities(sv.name.c_str(), sv.bsp->entitystring.c_str(), spawnpoint);

    // run two frames to allow everything to settle
    ge->RunFrame(false);
    ge->RunFrame(false);

    // a level of this unit we've been to before (or a loaded game): restore it
    SV_CheckForSavegame(loadgame);

    sv.state = ss_game;
    for (auto &cl : svs_clients)
        if (cl.state >= cs_connected && cl.need_connect) SV_GameConnect(cl);
    Cvar_FullSet("mapname", sv.name.c_str(), CVAR_SERVERINFO | CVAR_NOSET);
    Com_Printf("-------------------------------------\n");
    Com_Printf("%s loaded in %.0f ms\n", server, Sys_Milliseconds() - t0);
}

// q2repro SV_Map: restart = the "map" command (new game, wipes the unit's saved
// levels); loadgame / after_init come from the "load" command (sv_save.cpp)
void SV_Map(const char *levelstring, bool restart, int loadgame, const std::function<void()> &after_init) {
    std::string level = levelstring;
    std::string mapcmd = level;
    if (!level.empty() && level[0] == '!') level.erase(0, 1);  // nextserver hack (q2repro)
    bool endofunit = restart;
    if (!level.empty() && level[0] == '*') {
        level.erase(0, 1);
        endofunit = true;
    }
    size_t plus = level.find('+');
    if (plus != std::string::npos) {
        Cvar_Set("nextserver", va("gamemap \"%s\"", level.substr(plus + 1).c_str()));
        level.resize(plus);
    } else {
        Cvar_Set("nextserver", "");
    }
    if (Cvar_VariableValue("coop") && !Q_stricmp(level.c_str(), "victory.pcx")) Cvar_Set("nextserver", "gamemap \"*base1\"");

    std::string spawnpoint;
    size_t dollar = level.find('$');
    if (dollar != std::string::npos) {
        spawnpoint = level.substr(dollar + 1);
        level.resize(dollar);
    }
    if (!level.empty() && level[0] == '*') level.erase(0, 1);

    // archive the level being left (or wipe the unit), before anything changes;
    // a load has just put its own files in place, so leave them alone
    bool saved = loadgame == LOAD_NONE && SV_AutoSaveBegin(endofunit);

    size_t l = level.size();
    if (l > 4 && (level.substr(l - 4) == ".cin" || level.substr(l - 4) == ".pcx" || level.substr(l - 4) == ".dm2")) {
        // no cinematics / intermission pics yet: go straight to the next server
        Com_Printf("Skipping %s\n", level.c_str());
        const char *next = Cvar_VariableString("nextserver");
        if (next[0]) {
            Cbuf_AddText(next);
            Cbuf_AddText("\n");
        }
        return;
    }
    if (sv.state == ss_dead || restart) SV_InitGame();
    if (after_init) after_init();
    sv.mapcmd = mapcmd;
    SV_SpawnServer(level.c_str(), spawnpoint.c_str(), loadgame);
    if (saved) SV_AutoSaveEnd();
}

void SV_Shutdown(const char *reason) {
    Nav_Unload();
    for (auto &cl : svs_clients) {
        if (cl.state >= cs_connected && cl.chan) {
            MsgWriter m;
            m.byte_(svc_print);
            m.byte_(PRINT_HIGH);
            m.string(reason);
            m.byte_(svc_disconnect);
            cl.chan->send(m.data, true);
        }
    }
    SV_ShutdownGameProgs();
    if (sv_phys) sv_phys->clear();
    svs_clients.clear();
    svs_pending.clear();
    NET_Flush();
    NET_ServerClose();
    sv = server_t();
    svs_initialized = false;
}

// ---------------------------------------------------------------------------
// clients

std::shared_ptr<NetChannel> SV_ConnectLocal(const std::string &userinfo) {
    auto pair = Loopback_CreatePair();
    if (svs_clients.empty()) svs_clients.resize(1);
    // the local client keeps its slot (reconnect), else takes the first free one
    int slot = -1;
    for (size_t i = 0; i < svs_clients.size() && slot < 0; i++)
        if (svs_clients[i].chan && svs_clients[i].chan->is_local()) slot = (int)i;
    for (size_t i = 0; i < svs_clients.size() && slot < 0; i++)
        if (svs_clients[i].state == cs_free) slot = (int)i;
    if (slot < 0) slot = 0;
    sv_client_t &cl = svs_clients[slot];
    cl = sv_client_t{};
    cl.chan = pair.second;
    cl.userinfo = userinfo;
    cl.state = cs_connected;
    cl.need_gamestate = true;
    cl.need_connect = true;
    if (ge) {
        cl.edict = EDICT_NUM(slot + 1);
        if (sv.state == ss_game && !SV_GameConnect(cl)) return nullptr;
    }
    return pair.first;
}

// ---------------------------------------------------------------------------
// remote clients

static void SV_Reject(const std::shared_ptr<NetChannel> &chan, const char *why) {
    Com_Printf("Rejected %s: %s", chan->address().c_str(), why);
    MsgWriter m;
    m.byte_(svc_print);
    m.byte_(PRINT_HIGH);
    m.string(va("Connection refused: %s", why));
    m.byte_(svc_disconnect);
    chan->send(m.data, true);
}

// first packet from a new connection: [clc_stringcmd "connect <protocol>"][clc_userinfo]
static void SV_DirectConnect(const std::shared_ptr<NetChannel> &chan, const std::vector<uint8_t> &pkt) {
    MsgReader r(pkt.data(), pkt.size());
    std::string cmd, userinfo;
    while (!r.eof() && !r.bad) {
        int op = r.byte_();
        if (op == clc_stringcmd) cmd = r.string();
        else if (op == clc_userinfo) userinfo = r.string();
        else break;
    }
    Cmd_TokenizeString(cmd.c_str(), false);
    if (strcmp(Cmd_Argv(0), "connect")) return SV_Reject(chan, "bad handshake\n");
    if (atoi(Cmd_Argv(1)) != Q2DOT_PROTOCOL) return SV_Reject(chan, va("server uses protocol %d\n", Q2DOT_PROTOCOL));
    if (!ge || sv.state != ss_game) return SV_Reject(chan, "server is loading\n");
    int slot = -1;
    for (size_t i = 0; i < svs_clients.size() && slot < 0; i++)
        if (svs_clients[i].state == cs_free) slot = (int)i;
    if (slot < 0) return SV_Reject(chan, "server is full\n");

    sv_client_t &cl = svs_clients[slot];
    cl = sv_client_t{};
    cl.chan = chan;
    cl.userinfo = userinfo;
    // vanilla SV_DirectConnect: the game sees the address as "ip"
    std::string ip = chan->address();
    cl.userinfo += "\\ip\\" + ip;
    cl.state = cs_connected;
    cl.need_gamestate = true;
    cl.edict = EDICT_NUM(slot + 1);
    if (!SV_GameConnect(cl)) return;
    Com_Printf("%s connected from %s\n", cl.name.c_str(), ip.c_str());
}

static void SV_CheckNewConnections() {
    while (auto c = NET_ServerAccept()) svs_pending.push_back({c, Sys_Milliseconds()});
    std::vector<uint8_t> pkt;
    for (auto it = svs_pending.begin(); it != svs_pending.end();) {
        bool done = !it->chan->alive() || Sys_Milliseconds() - it->time > 10000;
        if (!done && it->chan->recv(pkt)) {
            SV_DirectConnect(it->chan, pkt);
            done = true;
        }
        it = done ? svs_pending.erase(it) : std::next(it);
    }
}

static void SV_DropClient(sv_client_t &cl, const char *reason) {
    if (cl.state == cs_spawned && ge) ge->ClientDisconnect(cl.edict);
    if (reason) Com_Printf("%s %s\n", cl.name.empty() ? "client" : cl.name.c_str(), reason);  // the game announces clean leaves
    cl.state = cs_free;
    cl.chan.reset();
}

static void SV_SendGamestate(sv_client_t &cl) {
    MsgWriter m;
    m.byte_(svc_serverdata);
    m.long_(Q2DOT_PROTOCOL);
    m.long_(sv.servercount);
    m.byte_(0);  // attractloop
    m.string(Cvar_VariableString("game"));
    m.short_(NUM_FOR_EDICT(cl.edict) - 1);
    m.string(sv.configstrings[CS_NAME].c_str());
    m.byte_(svs.game_type);
    m.byte_(svs.solid32);
    m.short_(svs.frame_ms);
    for (int i = 0; i < svs.csr->end; i++) {
        if (sv.configstrings[i].empty()) continue;
        m.byte_(svc_configstring);
        m.short_(i);
        m.string(sv.configstrings[i].c_str());
    }
    m.byte_(svc_stufftext);
    m.string(va("cmd begin %i\n", sv.servercount));
    // ahead of anything already queued: the game can set configstrings or print
    // to the client while it connects (rerelease ClientConnect sets the player
    // skin), and the client can't read those before serverdata picks its table
    cl.reliable.data.insert(cl.reliable.data.begin(), m.data.begin(), m.data.end());
    cl.need_gamestate = false;
}

static void SV_UserinfoChanged(sv_client_t &cl) {
    std::vector<char> ui(cl.userinfo.begin(), cl.userinfo.end());
    ui.resize(MAX_STRING_CHARS, 0);
    ge->ClientUserinfoChanged(cl.edict, ui.data());
    cl.name = Info_Value(ui.data(), "name");
}

static void SV_ExecuteUserCommand(sv_client_t &cl, const char *s) {
    Cmd_TokenizeString(s, false);
    const char *c = Cmd_Argv(0);
    if (!strcmp(c, "begin")) {
        if (atoi(Cmd_Argv(1)) != sv.servercount) {
            cl.need_gamestate = true;  // stale, resend
            return;
        }
        if (cl.state != cs_connected) return;
        cl.state = cs_spawned;
        // the client restarted its command numbering with the new gamestate; this
        // arrives after any of its old-level commands, so reset here
        cl.lastcmdseq = 0;
        ge->ClientBegin(cl.edict);
        return;
    }
    if (!strcmp(c, "disconnect")) {
        SV_DropClient(cl, nullptr);
        return;
    }
    if (!strcmp(c, "nextserver")) {
        Cbuf_AddText(Cvar_VariableString("nextserver"));
        Cbuf_AddText("\n");
        return;
    }
    if (cl.state == cs_spawned) ge->ClientCommand(cl.edict);
}

static void SV_ReadPackets() {
    SV_CheckNewConnections();
    std::vector<uint8_t> pkt;
    for (auto &cl : svs_clients) {
        if (cl.state != cs_free && cl.chan && !cl.chan->alive()) {
            SV_DropClient(cl, "lost connection");
            continue;
        }
        while (cl.chan && cl.chan->recv(pkt)) {
            MsgReader r(pkt.data(), pkt.size());
            while (!r.eof() && !r.bad && cl.chan) {
                int op = r.byte_();
                if (op == clc_move) {
                    // the last few commands, oldest first, so one lost packet loses no input
                    cl.lastframe = r.long_();
                    int seq = r.long_();
                    int count = r.byte_();
                    if (count < 1 || count > CMD_REDUNDANCY) {
                        Com_Printf("SV: bad clc_move count %i\n", count);
                        break;
                    }
                    for (int i = 0; i < count && !r.bad; i++) {
                        q2cmd_t cmd;
                        r.read(&cmd, sizeof(cmd));
                        int s = seq - count + 1 + i;
                        if (s <= cl.lastcmdseq) continue;  // already run
                        cl.lastcmdseq = s;
                        if (cl.state == cs_spawned && !sv_paused->integer) {
                            cmd.cmd.server_frame = (uint32_t)sv.framenum;
                            game3_cmd_ext = &cmd.ext;  // vanilla fields for the game3 proxy
                            ge->ClientThink(cl.edict, &cmd.cmd);
                            game3_cmd_ext = nullptr;
                            cl.lastcmd = cmd;
                        }
                    }
                } else if (op == clc_stringcmd) {
                    std::string s = r.string();
                    SV_ExecuteUserCommand(cl, s.c_str());
                } else if (op == clc_userinfo) {
                    cl.userinfo = r.string();
                    if (cl.edict && cl.state >= cs_connected) SV_UserinfoChanged(cl);
                } else if (op == clc_nop) {
                } else {
                    Com_Printf("SV: bad clc op %i\n", op);
                    break;
                }
            }
        }
    }
}

// ---------------------------------------------------------------------------
// frames

static void SV_BuildFrame(sv_client_t &cl, MsgWriter &m) {
    edict_t *clent = cl.edict;
    player_state_t *ps = &clent->client->ps;
    vec3_t org;
    for (int i = 0; i < 3; i++) org[i] = ps->pmove.origin[i] + ps->viewoffset[i];
    org[2] += ps->pmove.viewheight;

    int leaf = sv.bsp->PointLeafnum(org);
    int clientarea = sv.bsp->LeafArea(leaf);
    int clientcluster = sv.bsp->LeafCluster(leaf);
    std::vector<uint8_t> areabits, pvs, phs;
    sv.bsp->WriteAreaBits(clientarea, areabits);
    sv.bsp->ClusterRow(clientcluster, 0, pvs);
    sv.bsp->ClusterRow(clientcluster, 1, phs);

    m.byte_(svc_frame);
    m.long_(sv.framenum);
    m.long_(cl.lastframe);
    m.long_(cl.lastcmdseq);
    m.byte_((int)areabits.size());
    m.append(areabits.data(), areabits.size());

    m.byte_(svc_playerinfo);
    m.append(ps, sizeof(*ps));

    std::vector<entity_state_t> ents;
    for (int e = 1; e < (int)ge->num_edicts; e++) {
        edict_t *ent = EDICT_NUM(e);
        const server_entity_t &sent = sv.entities[e];
        if (ent->svflags & SVF_NOCLIENT) continue;
        if (!HAS_EFFECTS(ent)) continue;
        if (ent != clent) {
            if (!sv.bsp->AreasConnected(clientarea, ent->areanum)) {
                if (!ent->areanum2 || !sv.bsp->AreasConnected(clientarea, ent->areanum2)) continue;
            }
            if (ent->s.renderfx & RF_BEAM) {
                int l = sent.clusternums[0];
                if (sent.num_clusters > 0 && l >= 0 && !(phs[l >> 3] & (1 << (l & 7)))) continue;
            } else if (sent.num_clusters > 0) {
                const std::vector<uint8_t> &bits = ent->s.sound ? phs : pvs;
                int i;
                for (i = 0; i < sent.num_clusters; i++) {
                    int l = sent.clusternums[i];
                    if (bits[l >> 3] & (1 << (l & 7))) break;
                }
                if (i == sent.num_clusters) continue;
                if (!ent->s.modelindex) {
                    vec3_t delta;
                    VectorSubtract(org, ent->s.origin, delta);
                    if (VectorLength(delta) > 400) continue;
                }
            }
        }
        entity_state_t st = ent->s;
        st.number = e;
        if (ent->owner == clent) st.solid = 0;
        ents.push_back(st);
    }
    m.byte_(svc_packetentities);
    m.short_((int)ents.size());
    if (!ents.empty()) m.append(ents.data(), ents.size() * sizeof(entity_state_t));
}

static void SV_SendClientMessages() {
    for (auto &cl : svs_clients) {
        if (cl.state < cs_connected || !cl.chan) continue;
        if (cl.need_gamestate && sv.state == ss_game) SV_SendGamestate(cl);
        // reliable data first; the frame after it on the same ENet channel can't overtake it
        if (!cl.reliable.data.empty()) cl.chan->send(cl.reliable.data, true);
        cl.reliable.clear();
        if (cl.state == cs_spawned) {
            MsgWriter m;
            m.append(cl.unreliable.data.data(), cl.unreliable.data.size());
            SV_BuildFrame(cl, m);
            cl.chan->send(m.data, false);
            svs_bytes_sent += m.data.size();
        }
        cl.unreliable.clear();
    }
}

static void SV_RunGameFrame() {
    sv.framenum++;
    // SV_PrepWorldFrame: clears events from the previous frame
    ge->PrepFrame();
    Nav_Frame();  // q2repro: nav before the game frame
    ge->RunFrame(true);
}

void SV_Frame(double msec) {
    if (sv.state != ss_game || !ge) return;
    SV_ReadPackets();
    if (sv.state != ss_game) return;
    if (sv_paused->integer) {
        SV_SendClientMessages();
        return;
    }
    sv.time_accum += msec;
    if (sv.time_accum > 1000) sv.time_accum = svs.frame_ms;  // don't spiral after hitches
    bool ran = false;
    // half-ms tolerance: 12 ticks at 120 Hz sum to 99.9996 in floating point
    while (sv.time_accum >= svs.frame_ms - 0.5) {
        sv.time_accum -= svs.frame_ms;
        SV_RunGameFrame();
        ran = true;
        if (sv.state != ss_game) return;  // map change from inside the frame
    }
    if (ran) SV_SendClientMessages();
}

// ---------------------------------------------------------------------------
// commands

void SV_Init() {
    PmoveInit(&sv_pmp);
    sv_phys = std::make_unique<PhysWorld>();
    maxclients = Cvar_Get("maxclients", "1", CVAR_SERVERINFO | CVAR_LATCH);
    deathmatch = Cvar_Get("deathmatch", "0", CVAR_SERVERINFO | CVAR_LATCH);
    coop = Cvar_Get("coop", "0", CVAR_SERVERINFO | CVAR_LATCH);
    Cvar_Get("skill", "1", CVAR_SERVERINFO | CVAR_LATCH);
    Cvar_Get("dmflags", "0", CVAR_SERVERINFO);
    Cvar_Get("fraglimit", "0", CVAR_SERVERINFO);
    Cvar_Get("timelimit", "0", CVAR_SERVERINFO);
    Cvar_Get("cheats", "0", CVAR_SERVERINFO | CVAR_LATCH);
    Cvar_Get("hostname", "q2dot", CVAR_SERVERINFO | CVAR_ARCHIVE);
    Cvar_Get("mapname", "", CVAR_SERVERINFO | CVAR_NOSET);
    Cvar_Get("nextserver", "", 0);
    Cvar_Get("dedicated", "0", CVAR_NOSET);
    sv_airaccelerate = Cvar_Get("sv_airaccelerate", "0", CVAR_LATCH);
    SV_RegisterSavegames();
    sv_paused = Cvar_Get("paused", "0", 0);
    sv_enforcetime = Cvar_Get("sv_enforcetime", "0", 0);
    game_library_path = Cvar_Get("game_library", "", 0);
    Cvar_Get("game_legacy", "0", 0);
    Nav_Init();

    Cmd_AddCommand("map", [] {
        if (Cmd_Argc() != 2) {
            Com_Printf("usage: map <mapname>\n");
            return;
        }
        std::string m = Cmd_Argv(1);
        if (m.find('.') == std::string::npos && m.find('$') == std::string::npos && m.find('+') == std::string::npos) {
            if (!FS_FileExists(va("maps/%s.bsp", m.c_str()))) {
                Com_Printf("Can't find maps/%s.bsp\n", m.c_str());
                return;
            }
        }
        SV_Map(m.c_str(), true);
    });
    Cmd_AddCommand("gamemap", [] {
        if (Cmd_Argc() != 2) {
            Com_Printf("usage: gamemap <map>\n");
            return;
        }
        std::string m = Cmd_Argv(1);
        SV_Map(m.c_str(), false);
    });
    Cmd_AddCommand("killserver", [] { SV_Shutdown("Server was killed.\n"); });
    Cmd_AddCommand("sv", [] {
        if (!ge) {
            Com_Printf("No game loaded.\n");
            return;
        }
        ge->ServerCommand();
    });
    // debug: put player 1 in open air in front of the Nth world sky face (sv_gotosky [n])
    Cmd_AddCommand("sv_gotosky", [] {
        if (!ge || sv.state != ss_game || !sv.bsp) return;
        const BspFile &b = *sv.bsp;
        int want = Cmd_Argc() > 1 ? atoi(Cmd_Argv(1)) : 0, found = 0;
        const bsp_model_t &w = b.models[0];
        for (int fi = w.firstface; fi < w.firstface + w.numfaces; fi++) {
            const bsp_face_t &f = b.faces[fi];
            if (f.texinfo < 0 || !(b.texinfo[f.texinfo].flags & SURF_SKY)) continue;
            vec3_t c = {0, 0, 0};
            for (int i = 0; i < f.numedges; i++) {
                int e = b.surfedges[f.firstedge + i];
                int vi = e >= 0 ? b.edges[e * 2] : b.edges[(-e) * 2 + 1];
                VectorAdd(c, &b.vertexes[vi * 3], c);
            }
            VectorScale(c, 1.0f / f.numedges, c);
            vec3_t n;
            VectorCopy(b.planes[f.planenum].normal, n);
            if (f.side) VectorNegate(n, n);
            vec3_t p;
            VectorMA(c, 96, n, p);
            if (b.PointContents(p, w.headnode) & MASK_SOLID) continue;
            if (found++ < want) continue;
            edict_t *e = EDICT_NUM(1);
            p[2] -= 22;  // eye height
            VectorCopy(p, e->s.origin);
            VectorCopy(p, e->client->ps.pmove.origin);
            e->client->ps.pmove.pm_type = PM_SPECTATOR;
            SV_LinkEdict(e);
            Com_Printf("sky face %d: moved to %.0f %.0f %.0f (face normal %.1f %.1f %.1f)\n", fi, p[0], p[1], p[2], n[0], n[1], n[2]);
            return;
        }
        Com_Printf("no such sky face\n");
    });
    // debug: list monsters (number, origin)
    Cmd_AddCommand("sv_monsters", [] {
        if (!ge || sv.state != ss_game) return;
        for (int i = 1; i < (int)ge->num_edicts; i++) {
            edict_t *e = EDICT_NUM(i);
            if (!e->inuse || !(e->svflags & SVF_MONSTER)) continue;
            Com_Printf("%4d %s (%.0f %.0f %.0f) %s\n", i, sv.configstrings[svs.csr->models + e->s.modelindex].c_str(),
                       e->s.origin[0], e->s.origin[1], e->s.origin[2], e->solid == SOLID_NOT ? "dead" : "");
        }
    });
    // debug: teleport player 1 (sv_tele x y z [yaw])
    Cmd_AddCommand("sv_tele", [] {
        if (!ge || sv.state != ss_game || Cmd_Argc() < 4) return;
        edict_t *e = EDICT_NUM(1);
        vec3_t p = {(float)atof(Cmd_Argv(1)), (float)atof(Cmd_Argv(2)), (float)atof(Cmd_Argv(3))};
        if (svs.game_type == GT_GAME3) {
            Game3_DebugSetOrigin(1, p);
            return;
        }
        VectorCopy(p, e->s.origin);
        VectorCopy(p, e->client->ps.pmove.origin);
        e->client->ps.pmove.pm_flags |= PMF_TIME_TELEPORT;
        e->client->ps.pmove.pm_time = 100;
        SV_LinkEdict(e);
    });
    // debug: list entities with a model: sv_ents [substring]
    Cmd_AddCommand("sv_ents", [] {
        if (!ge || sv.state != ss_game) return;
        const char *filter = Cmd_Argc() > 1 ? Cmd_Argv(1) : "";
        for (int i = 1; i < (int)ge->num_edicts; i++) {
            edict_t *e = EDICT_NUM(i);
            if (!e->inuse || !e->s.modelindex) continue;
            const std::string &m = sv.configstrings[svs.csr->models + e->s.modelindex];
            if (m.empty() || m[0] == '*' || !strstr(m.c_str(), filter)) continue;
            Com_Printf("%4i %-40s (%i %i %i) yaw %i frame %i\n", i, m.c_str(), (int)e->s.origin[0], (int)e->s.origin[1],
                       (int)e->s.origin[2], (int)e->s.angles[1], e->s.frame);
        }
    });
    Cmd_AddCommand("sv_viewpos", [] {
        if (!ge || sv.state != ss_game) return;
        edict_t *e = EDICT_NUM(1);
        const pmove_state_t &pm = e->client->ps.pmove;
        Com_Printf("sv (%i %i %i) pm (%g %g %g) vel (%g %g %g) pm_flags %#x\n", (int)e->s.origin[0], (int)e->s.origin[1],
                   (int)e->s.origin[2], pm.origin[0], pm.origin[1], pm.origin[2], pm.velocity[0], pm.velocity[1], pm.velocity[2],
                   pm.pm_flags);
    });
    Cmd_AddCommand("status", [] {
        if (sv.state == ss_dead) {
            Com_Printf("No server running.\n");
            return;
        }
        Com_Printf("map: %s  frame: %i  edicts: %i\n", sv.name.c_str(), sv.framenum, ge ? ge->num_edicts : 0);
        for (size_t i = 0; i < svs_clients.size(); i++)
            if (svs_clients[i].state != cs_free)
                Com_Printf("%2i %-16s %-9s %s\n", (int)i, svs_clients[i].name.c_str(),
                           svs_clients[i].state == cs_spawned ? "spawned" : "connected",
                           svs_clients[i].chan ? svs_clients[i].chan->address().c_str() : "-");
        static double last_t = 0, last_bytes = 0;
        double now = Sys_Milliseconds();
        double wire = NET_ServerPopSent();
        if (last_t > 0) Com_Printf("frames: %.1f KB/s raw, ENet sent %.1f KB/s\n", (svs_bytes_sent - last_bytes) / (now - last_t), wire / (now - last_t));
        last_t = now;
        last_bytes = svs_bytes_sent;
    });
    Cmd_AddCommand("sv_trace_bench", [] {
        if (!sv.bsp || !ge) return;
        edict_t *pl = EDICT_NUM(1);
        vec3_t mins = {-16, -16, -24}, maxs = {16, 16, 32}, end;
        double t0 = Sys_Milliseconds();
        int n = 2000;
        for (int i = 0; i < n; i++) {
            VectorCopy(pl->s.origin, end);
            end[0] += 64 * cosf(i * 0.1f);
            end[1] += 64 * sinf(i * 0.1f);
            SV_Trace(pl->s.origin, mins, maxs, end, pl, MASK_PLAYERSOLID);
        }
        Com_Printf("%i box traces: %.3f ms each\n", n, (Sys_Milliseconds() - t0) / n);
    });
}

std::pair<std::shared_ptr<NetChannel>, std::shared_ptr<NetChannel>> Loopback_CreatePair() {
    auto a = std::make_shared<LoopbackQueue>();
    auto b = std::make_shared<LoopbackQueue>();
    auto c = std::make_shared<LoopbackChannel>();
    auto s = std::make_shared<LoopbackChannel>();
    c->out = a;
    c->in = b;
    s->out = b;
    s->in = a;
    return {c, s};
}
