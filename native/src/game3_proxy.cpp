// Adapts a vanilla (API 3) game DLL to the rerelease game API the server speaks.
// Port of q2repro's src/server/game3_proxy/game3_proxy.c (GPLv2), minus the
// Q2PRO extensions: the server keeps its own new-layout edicts, and every call
// into the game is bracketed by syncing those with the game's game3 edicts.
#include "server.h"
#include "common.h"

#include <assert.h>
#include <unistd.h>
#include <filesystem>
#include <fstream>

#include <godot_cpp/classes/marshalls.hpp>

extern "C" {
#include "shared/game3.h"
}

static game_import_t game_import;
static game3_export_t *game3_export;
static game_export_t game_export;

#define GAME_EDICT_NUM(n) ((game3_edict_t *)((byte *)game3_export->edicts + game3_export->edict_size * (n)))
#define NUM_FOR_GAME_EDICT(e) ((int)(((byte *)(e) - (byte *)game3_export->edicts) / game3_export->edict_size))

// a plain edict_t is enough: fog sync (new game3 API) isn't supported
static edict_t *server_edicts;

static void sync_single_edict_server_to_game(int index);
static void sync_edicts_server_to_game();
static void sync_single_edict_game_to_server(int index);
static void sync_edicts_game_to_server();

static edict_t *translate_edict_from_game(game3_edict_t *ent) {
    assert(!ent || (ent >= GAME_EDICT_NUM(0) && ent < GAME_EDICT_NUM(game3_export->max_edicts)));
    return ent ? &server_edicts[NUM_FOR_GAME_EDICT(ent)] : nullptr;
}

static game3_edict_t *translate_edict_to_game(edict_t *ent) {
    assert(!ent || (ent >= server_edicts && ent < server_edicts + game_export.max_edicts));
    return ent ? GAME_EDICT_NUM(ent - server_edicts) : nullptr;
}

// ---------------------------------------------------------------------------
// game3 imports, implemented over the rerelease ones

#define FORMAT_MSG(fmt)                                  \
    char msg[MAX_STRING_CHARS];                          \
    va_list argptr;                                      \
    va_start(argptr, fmt);                               \
    size_t len = Q_vsnprintf(msg, sizeof(msg), fmt, argptr); \
    va_end(argptr);

static void wrap_multicast(const vec3_t origin, multicast_t to) {
    // game3 had separate *_R multicast values for reliable sends
    bool reliable = false;
    int t = (int)to;
    if (t >= 3) {
        reliable = true;
        t -= 3;
    }
    game_import.multicast(origin, (multicast_t)t, reliable);
}

static void wrap_unicast(game3_edict_t *gent, qboolean reliable) {
    game_import.unicast(translate_edict_from_game(gent), reliable != 0, 0);
}

static void wrap_bprintf(int printlevel, const char *fmt, ...) {
    FORMAT_MSG(fmt)
    if (len >= sizeof(msg)) {
        Com_WPrintf("%s: overflow\n", __func__);
        return;
    }
    game_import.Broadcast_Print(printlevel, msg);
}

static void wrap_dprintf(const char *fmt, ...) {
    FORMAT_MSG(fmt)
    if (len >= sizeof(msg)) {
        Com_WPrintf("%s: overflow\n", __func__);
        return;
    }
    game_import.Com_Print(msg);
}

static void wrap_cprintf(game3_edict_t *gent, int level, const char *fmt, ...) {
    FORMAT_MSG(fmt)
    if (len >= sizeof(msg)) {
        Com_WPrintf("%s: overflow\n", __func__);
        return;
    }
    game_import.Client_Print(translate_edict_from_game(gent), level, msg);
}

static void wrap_centerprintf(game3_edict_t *gent, const char *fmt, ...) {
    FORMAT_MSG(fmt)
    if (len >= sizeof(msg)) {
        Com_WPrintf("%s: overflow\n", __func__);
        return;
    }
    game_import.Center_Print(translate_edict_from_game(gent), msg);
}

[[noreturn]] static void wrap_error(const char *fmt, ...) {
    FORMAT_MSG(fmt)
    (void)len;
    game_import.Com_Error(msg);
    abort();  // Com_Error longjmps
}

static void wrap_setmodel(game3_edict_t *gent, const char *name) {
    game_export.num_edicts = game3_export->num_edicts;
    int ent_idx = NUM_FOR_GAME_EDICT(gent);
    sync_single_edict_game_to_server(ent_idx);
    game_import.setmodel(translate_edict_from_game(gent), name);
    sync_single_edict_server_to_game(ent_idx);
}

static qboolean wrap_inPVS(const vec3_t p1, const vec3_t p2) { return game_import.inPVS(p1, p2, true); }
static qboolean wrap_inPHS(const vec3_t p1, const vec3_t p2) { return game_import.inPHS(p1, p2, true); }

// the game's own pmove call: run the vanilla pmove with all its quirks
static void wrap_Pmove_import(void *pmove) { game3_PmoveOld((game3_pmove_old_t *)pmove, nullptr, &sv_pmp); }

static void wrap_sound(game3_edict_t *gent, int channel, int soundindex, float volume, float attenuation, float timeofs) {
    game_import.sound(translate_edict_from_game(gent), (soundchan_t)channel, soundindex, volume, attenuation, timeofs);
}

static void wrap_positioned_sound(const vec3_t origin, game3_edict_t *gent, int channel, int soundindex, float volume,
                                  float attenuation, float timeofs) {
    game_import.positioned_sound(origin, translate_edict_from_game(gent), (soundchan_t)channel, soundindex, volume,
                                 attenuation, timeofs);
}

static void wrap_unlinkentity(game3_edict_t *ent) {
    int ent_idx = NUM_FOR_GAME_EDICT(ent);
    sync_single_edict_game_to_server(ent_idx);
    game_import.unlinkentity(translate_edict_from_game(ent));
    sync_single_edict_server_to_game(ent_idx);
}

static void wrap_linkentity(game3_edict_t *ent) {
    game_export.num_edicts = game3_export->num_edicts;
    int ent_idx = NUM_FOR_GAME_EDICT(ent);
    sync_single_edict_game_to_server(ent_idx);
    game_import.linkentity(translate_edict_from_game(ent));
    sync_single_edict_server_to_game(ent_idx);
}

static int wrap_BoxEdicts(const vec3_t mins, const vec3_t maxs, game3_edict_t **glist, int maxcount, int areatype) {
    std::vector<edict_t *> list(maxcount > 0 ? maxcount : 1);
    size_t num = game_import.BoxEdicts(mins, maxs, list.data(), maxcount, areatype, nullptr, nullptr);
    size_t n = std::min(num, (size_t)maxcount);
    if (num > (size_t)maxcount) Com_Printf("SV_AreaEdicts: MAXCOUNT\n");  // vanilla message
    for (size_t i = 0; i < n; i++) glist[i] = translate_edict_to_game(list[i]);
    return (int)n;
}

static void server_trace_to_game(game3_trace_t *tr, const trace_t *str) {
    tr->allsolid = str->allsolid ? qtrue : qfalse;
    tr->startsolid = str->startsolid ? qtrue : qfalse;
    tr->fraction = str->fraction;
    VectorCopy(str->endpos, tr->endpos);
    tr->plane = str->plane;
    tr->surface = &str->surface->surface_v3;
    tr->contents = (int)str->contents;
    tr->ent = translate_edict_to_game(str->ent);
}

static game3_trace_t wrap_trace(const vec3_t start, const vec3_t mins, const vec3_t maxs, const vec3_t end,
                                game3_edict_t *passedict, int contentmask) {
    trace_t str = game_import.trace(start, mins, maxs, end, translate_edict_from_game(passedict), (contents_t)contentmask);
    game3_trace_t tr;
    server_trace_to_game(&tr, &str);
    return tr;
}

static int wrap_pointcontents(const vec3_t point) { return (int)game_import.pointcontents(point); }

static void wrap_configstring(int index, const char *str) { game_import.configstring(index, str); }

static void *wrap_TagMalloc(unsigned size, unsigned tag) { return game_import.TagMalloc(size, (int)tag); }
static void wrap_FreeTags(unsigned tag) { game_import.FreeTags((int)tag); }

static char *wrap_argv(int idx) { return (char *)game_import.argv(idx); }
static char *wrap_args() { return (char *)game_import.args(); }

static void wrap_SetAreaPortalState(int portalnum, qboolean open) { game_import.SetAreaPortalState(portalnum, open != 0); }

// ---------------------------------------------------------------------------
// edict sync

// check that a member the server isn't supposed to change wasn't changed
#define VERIFY_UNCHANGED(pred, a, b, member) \
    if (pred) {                              \
        assert((a).member == (b).member);    \
    }

static void sync_single_edict_server_to_game(int index) {
    edict_t *server_edict = &server_edicts[index];
    server_entity_t *sent = &sv.entities[index];
    game3_edict_t *game_edict = GAME_EDICT_NUM(index);

    // skip unused entities
    bool server_edict_inuse = server_edict->inuse || HAS_EFFECTS(server_edict);
    if (!server_edict_inuse && !game_edict->inuse) return;

    bool is_new = !(game_edict->inuse || HAS_EFFECTS(game_edict));
    game_edict->inuse = server_edict->inuse ? qtrue : qfalse;
    // don't change fields if the edict became unused
    if (!game_edict->inuse) return;

    VERIFY_UNCHANGED(!is_new, server_edict->s, game_edict->s, origin[0]);
    VERIFY_UNCHANGED(!is_new, server_edict->s, game_edict->s, origin[1]);
    VERIFY_UNCHANGED(!is_new, server_edict->s, game_edict->s, origin[2]);
    VERIFY_UNCHANGED(!is_new, server_edict->s, game_edict->s, angles[0]);
    VERIFY_UNCHANGED(!is_new, server_edict->s, game_edict->s, angles[1]);
    VERIFY_UNCHANGED(!is_new, server_edict->s, game_edict->s, angles[2]);
    VERIFY_UNCHANGED(!is_new, server_edict->s, game_edict->s, frame);
    VERIFY_UNCHANGED(!is_new, server_edict->s, game_edict->s, skinnum);

    game_edict->s.number = server_edict->s.number;
    VectorCopy(server_edict->s.old_origin, game_edict->s.old_origin);
    game_edict->s.modelindex = server_edict->s.modelindex;
    game_edict->s.solid = (int)server_edict->s.solid;
    game_edict->s.event = server_edict->s.event;

    assert((game_edict->client && server_edict->client) || (!game_edict->client && !server_edict->client));
    if (game_edict->client) ((struct game3_gclient_old_s *)game_edict->client)->ping = server_edict->client->ping;
    game_edict->linkcount = server_edict->linkcount;
    // emulate the entity being linked
    game_edict->area.next = game_edict->area.prev = server_edict->linked ? &game_edict->area : nullptr;
    game_edict->num_clusters = sent->num_clusters;
    memcpy(&game_edict->clusternums, &sent->clusternums, sizeof(game_edict->clusternums));
    game_edict->headnode = sent->headnode;
    game_edict->areanum = server_edict->areanum;
    game_edict->areanum2 = server_edict->areanum2;
    game_edict->svflags = (int)server_edict->svflags;

    // "If the size, position, or solidity changes, [an edict] must be relinked",
    // but those fields aren't only changed by linkentity
    VectorCopy(server_edict->mins, game_edict->mins);  // setmodel
    VectorCopy(server_edict->maxs, game_edict->maxs);
    VectorCopy(server_edict->absmin, game_edict->absmin);  // linkentity
    VectorCopy(server_edict->absmax, game_edict->absmax);
    VectorCopy(server_edict->size, game_edict->size);

    // owners may be beyond num_edicts when loading a game
    edict_t *owner = server_edict->owner;
    assert(!owner || (owner >= server_edicts && owner < server_edicts + game_export.max_edicts));
    game_edict->owner = owner ? GAME_EDICT_NUM(owner - server_edicts) : nullptr;
}

static void sync_edicts_server_to_game() {
    for (uint32_t i = 0; i < game_export.num_edicts; i++) sync_single_edict_server_to_game((int)i);
    game3_export->num_edicts = (int)game_export.num_edicts;
}

static void game_client_old_to_server(gclient_t *server_client, const struct game3_gclient_old_s *game_client) {
    ConvertFromGame3_pmove_state_old(&server_client->ps.pmove, &game_client->ps.pmove, false);
    VectorCopy(game_client->ps.viewangles, server_client->ps.viewangles);
    VectorCopy(game_client->ps.viewoffset, server_client->ps.viewoffset);
    VectorCopy(game_client->ps.kick_angles, server_client->ps.kick_angles);
    VectorCopy(game_client->ps.gunangles, server_client->ps.gunangles);
    VectorCopy(game_client->ps.gunoffset, server_client->ps.gunoffset);
    server_client->ps.gunindex = game_client->ps.gunindex & GUNINDEX_MASK;
    server_client->ps.gunskin = game_client->ps.gunindex >> GUNINDEX_BITS;
    server_client->ps.gunframe = game_client->ps.gunframe;
    Vector4Copy(game_client->ps.blend, server_client->ps.screen_blend);
    server_client->ps.fov = game_client->ps.fov;
    server_client->ps.rdflags = (refdef_flags_t)game_client->ps.rdflags;
    memset(&server_client->ps.stats, 0, sizeof(server_client->ps.stats));
    memcpy(&server_client->ps.stats, &game_client->ps.stats, sizeof(game_client->ps.stats));
    server_client->ping = game_client->ping;
    server_client->clientNum = game_client->clientNum;
}

static void game_entity_state_to_server(entity_state_t *server_state, const game3_entity_state_t *game_state) {
    server_state->number = game_state->number;
    VectorCopy(game_state->origin, server_state->origin);
    VectorCopy(game_state->angles, server_state->angles);
    VectorCopy(game_state->old_origin, server_state->old_origin);
    server_state->modelindex = game_state->modelindex;
    server_state->modelindex2 = game_state->modelindex2;
    server_state->modelindex3 = game_state->modelindex3;
    server_state->modelindex4 = game_state->modelindex4;
    server_state->frame = game_state->frame;
    server_state->skinnum = game_state->skinnum;
    server_state->effects = game_state->effects;
    server_state->renderfx = game_state->renderfx;
    server_state->solid = (uint32_t)game_state->solid;
    server_state->sound = game_state->sound;
    server_state->event = (entity_event_t)game_state->event;
}

static void sync_single_edict_game_to_server(int index) {
    edict_t *server_edict = &server_edicts[index];
    server_entity_t *sent = &sv.entities[index];
    game3_edict_t *game_edict = GAME_EDICT_NUM(index);

    if (game_edict->client) {
        if (!server_edict->client) server_edict->client = (gclient_t *)calloc(1, sizeof(gclient_t));
        game_client_old_to_server(server_edict->client, (const struct game3_gclient_old_s *)game_edict->client);
    } else if (server_edict->client) {
        free(server_edict->client);
        server_edict->client = nullptr;
    }

    bool game_edict_inuse = game_edict->inuse || HAS_EFFECTS(game_edict);
    if (!game_edict_inuse && !server_edict->inuse) return;

    server_edict->inuse = game_edict->inuse != 0;
    // HAS_EFFECTS() needs a correct entity state
    game_entity_state_to_server(&server_edict->s, &game_edict->s);
    if (!server_edict->inuse) return;

    // did the game clear the links itself?
    if (!game_edict->area.next && !game_edict->area.prev && server_edict->linked) SV_UnlinkEdict(server_edict);
    (void)sent;
    server_edict->svflags = (svflags_t)game_edict->svflags;

    VectorCopy(game_edict->mins, server_edict->mins);
    VectorCopy(game_edict->maxs, server_edict->maxs);
    VectorCopy(game_edict->absmin, server_edict->absmin);
    VectorCopy(game_edict->absmax, server_edict->absmax);
    VectorCopy(game_edict->size, server_edict->size);
    server_edict->solid = game_edict->solid;
    server_edict->clipmask = (contents_t)game_edict->clipmask;
    server_edict->owner = game_edict->owner ? &server_edicts[NUM_FOR_GAME_EDICT(game_edict->owner)] : nullptr;
}

static void sync_edicts_game_to_server() {
    for (int i = 0; i < game3_export->num_edicts; i++) sync_single_edict_game_to_server(i);
    game_export.num_edicts = (uint32_t)game3_export->num_edicts;
}

// ---------------------------------------------------------------------------
// rerelease exports, implemented over the game3 ones

static void wrap_PreInit() {}

static void wrap_Init() {
    game3_export->Init();
    sv_pmp.extended_server_ver = 0;

    server_edicts = (edict_t *)calloc(game3_export->max_edicts, sizeof(edict_t));
    game_export.edicts = server_edicts;
    game_export.edict_size = sizeof(edict_t);
    game_export.max_edicts = (uint32_t)game3_export->max_edicts;
    game_export.num_edicts = (uint32_t)game3_export->num_edicts;

    // sv.entities is sized after Init returns, but syncing touches it
    sv.entities.assign(game_export.max_edicts, server_entity_t{});
    sync_edicts_game_to_server();
}

static void wrap_Shutdown() {
    game3_export->Shutdown();
    if (server_edicts) {
        for (int i = 0; i < game3_export->max_edicts; i++) free(server_edicts[i].client);
        free(server_edicts);
    }
    server_edicts = nullptr;
}

static void wrap_SpawnEntities(const char *mapname, const char *entstring, const char *spawnpoint) {
    sync_edicts_server_to_game();
    game3_export->SpawnEntities(mapname, entstring, spawnpoint);
    sync_edicts_game_to_server();
}

// --- savegames ---------------------------------------------------------------
// The game3 API only writes and reads files, so (like q2repro's proxy) have the
// game write a temp file and hand its bytes on as the "JSON" string. q2repro uses
// base85; we use Godot's base64 (Marshalls) instead of carrying an encoder.

static std::filesystem::path save_temp_path(const char *name) {
    std::error_code ec;
    std::filesystem::path p = std::filesystem::temp_directory_path(ec);
    if (ec) Com_Error(ERR_DROP, "Couldn't find a temp dir for savegames");
    return p / ("q2dot-" + std::to_string(getpid()) + "-" + name);
}

static char *file_to_base64(const std::filesystem::path &p, size_t *out_size) {
    std::ifstream f(p, std::ios::binary);
    if (!f) Com_Error(ERR_DROP, "Couldn't open %s", p.string().c_str());
    std::vector<char> d((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    godot::PackedByteArray raw;
    raw.resize((int64_t)d.size());
    if (!d.empty()) memcpy(raw.ptrw(), d.data(), d.size());
    godot::CharString b64 = godot::Marshalls::get_singleton()->raw_to_base64(raw).ascii();
    size_t len = (size_t)b64.length();
    // the engine frees the result like the rerelease's (Z_Free)
    char *out = (char *)Z_TagMalloc((unsigned)len + 1, 0);
    memcpy(out, b64.get_data(), len + 1);
    if (out_size) *out_size = len;
    return out;
}

static void base64_to_file(const char *b64, const std::filesystem::path &p) {
    godot::PackedByteArray raw = godot::Marshalls::get_singleton()->base64_to_raw(godot::String(b64));
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    if (!f) Com_Error(ERR_DROP, "Couldn't open %s", p.string().c_str());
    f.write((const char *)raw.ptr(), (std::streamsize)raw.size());
    if (!f) Com_Error(ERR_DROP, "Error writing %s", p.string().c_str());
}

static char *wrap_WriteGameJson(bool autosave, size_t *json_size) {
    sync_edicts_server_to_game();
    std::filesystem::path p = save_temp_path("game.ssv");
    game3_export->WriteGame(p.string().c_str(), autosave ? qtrue : qfalse);
    char *result = file_to_base64(p, json_size);
    std::filesystem::remove(p);
    return result;
}

static void wrap_ReadGameJson(const char *json) {
    std::filesystem::path p = save_temp_path("game.ssv");
    base64_to_file(json, p);
    game3_export->ReadGame(p.string().c_str());
    std::filesystem::remove(p);
    sync_edicts_game_to_server();
}

static char *wrap_WriteLevelJson(bool, size_t *json_size) {
    sync_edicts_server_to_game();
    std::filesystem::path p = save_temp_path("level.sav");
    game3_export->WriteLevel(p.string().c_str());
    char *result = file_to_base64(p, json_size);
    std::filesystem::remove(p);
    return result;
}

static void wrap_ReadLevelJson(const char *json) {
    std::filesystem::path p = save_temp_path("level.sav");
    base64_to_file(json, p);
    game3_export->ReadLevel(p.string().c_str());
    std::filesystem::remove(p);
    sync_edicts_game_to_server();
}

// q2repro: original id game DLLs save raw pointers, so only games that say
// they write portable saves (GMF_ENHANCED_SAVEGAMES in g_features, as q2repro's
// own game does) are allowed, unless sys_allow_unsafe_savegames is set
static bool wrap_CanSave() {
    if (!((int)Cvar_VariableValue("g_features") & GMF_ENHANCED_SAVEGAMES) &&
        !Cvar_VariableValue("sys_allow_unsafe_savegames")) {
        Com_Printf("Game does not support enhanced savegames.\n");
        return false;
    }
    edict_t *ent = EDICT_NUM(1);
    if (Cvar_VariableValue("maxclients") <= 1 && ent->client && ent->client->ps.stats[STAT_HEALTH] <= 0) {
        Com_Printf("Can't savegame while dead!\n");
        return false;
    }
    return true;
}

static edict_t *wrap_ClientChooseSlot(const char *, const char *, bool, edict_t **, size_t, bool) { return nullptr; }

static bool wrap_ClientConnect(edict_t *ent, char *userinfo, const char *social_id, bool isBot) {
    int ent_idx = NUM_FOR_EDICT(ent);
    sync_single_edict_server_to_game(ent_idx);
    bool result = game3_export->ClientConnect(translate_edict_to_game(ent), userinfo) != 0;
    sync_single_edict_game_to_server(ent_idx);
    game_export.num_edicts = (uint32_t)game3_export->num_edicts;
    return result;
}

static void wrap_ClientBegin(edict_t *ent) {
    int ent_idx = NUM_FOR_EDICT(ent);
    sync_single_edict_server_to_game(ent_idx);
    game3_export->ClientBegin(translate_edict_to_game(ent));
    sync_single_edict_game_to_server(ent_idx);
    game_export.num_edicts = (uint32_t)game3_export->num_edicts;
}

static void wrap_ClientUserinfoChanged(edict_t *ent, const char *userinfo) {
    int ent_idx = NUM_FOR_EDICT(ent);
    sync_single_edict_server_to_game(ent_idx);
    game3_export->ClientUserinfoChanged(translate_edict_to_game(ent), (char *)userinfo);
    sync_single_edict_game_to_server(ent_idx);
    game_export.num_edicts = (uint32_t)game3_export->num_edicts;
}

static void wrap_ClientDisconnect(edict_t *ent) {
    int ent_idx = NUM_FOR_EDICT(ent);
    sync_single_edict_server_to_game(ent_idx);
    game3_export->ClientDisconnect(translate_edict_to_game(ent));
    sync_single_edict_game_to_server(ent_idx);
    game_export.num_edicts = (uint32_t)game3_export->num_edicts;
}

static void wrap_ClientCommand(edict_t *ent) {
    // may spawn new entities, so sync them all
    sync_edicts_server_to_game();
    game3_export->ClientCommand(translate_edict_to_game(ent));
    sync_edicts_game_to_server();
}

static void wrap_ClientThink(edict_t *ent, usercmd_t *cmd) {
    sync_edicts_server_to_game();
    game3_usercmd_t game_cmd;
    ConvertToGame3_usercmd(&game_cmd, cmd);  // takes upmove/impulse/lightlevel from game3_cmd_ext
    game3_export->ClientThink(translate_edict_to_game(ent), &game_cmd);
    sync_edicts_game_to_server();
}

static void wrap_RunFrame(bool) {
    sync_edicts_server_to_game();
    game3_export->RunFrame();
    sync_edicts_game_to_server();
}

static void wrap_PrepFrame() {
    for (int i = 1; i < game3_export->num_edicts; i++) {
        // events only last for a single frame
        GAME_EDICT_NUM(i)->s.event = 0;
        EDICT_NUM(i)->s.event = EV_NONE;
    }
}

static void wrap_ServerCommand() {
    sync_edicts_server_to_game();
    game3_export->ServerCommand();
    sync_edicts_game_to_server();
}

static void *wrap_GetExtension_export(const char *) { return nullptr; }
static void wrap_Bot_SetWeapon(edict_t *, const int, const bool) {}
static void wrap_Bot_TriggerEdict(edict_t *, edict_t *) {}
static void wrap_Bot_UseItem(edict_t *, const int32_t) {}
static int32_t wrap_Bot_GetItemID(const char *) { return 0; }
static void wrap_Edict_ForceLookAtPoint(edict_t *, const vec3_t) {}
static bool wrap_Bot_PickedUpItem(edict_t *, edict_t *) { return false; }
// "is only useful for split screen, can always return true"
static bool wrap_Entity_IsVisibleToPlayer(edict_t *, edict_t *) { return true; }
static const shadow_light_data_t *wrap_GetShadowLightData(int32_t) { return nullptr; }

// debug teleport: the game's edicts are authoritative, so write there
bool Game3_DebugSetOrigin(int index, const vec3_t org) {
    if (!game3_export || index < 1 || index >= game3_export->num_edicts) return false;
    game3_edict_t *g = GAME_EDICT_NUM(index);
    VectorCopy(org, g->s.origin);
    VectorCopy(org, g->s.old_origin);
    if (g->client) {
        auto *gc = (struct game3_gclient_old_s *)g->client;
        for (int i = 0; i < 3; i++) gc->ps.pmove.origin[i] = (short)(org[i] * 8);
        gc->ps.pmove.pm_flags |= G3PMF_TIME_TELEPORT;
        gc->ps.pmove.pm_time = 14;
    }
    sync_single_edict_game_to_server(index);
    game_import.linkentity(&server_edicts[index]);
    sync_single_edict_server_to_game(index);
    return true;
}

game_export_t *GetGame3Proxy(game_import_t *import, void *game3_entry, void *game3_ex_entry) {
    game_import = *import;
    (void)game3_ex_entry;  // Q2PRO extended API: not supported

    game3_import_t import3{};
    auto entry = (game3_export_t * (*)(game3_import_t *)) game3_entry;

    import3.multicast = wrap_multicast;
    import3.unicast = wrap_unicast;
    import3.bprintf = wrap_bprintf;
    import3.dprintf = wrap_dprintf;
    import3.cprintf = wrap_cprintf;
    import3.centerprintf = wrap_centerprintf;
    import3.error = wrap_error;

    import3.linkentity = wrap_linkentity;
    import3.unlinkentity = wrap_unlinkentity;
    import3.BoxEdicts = wrap_BoxEdicts;
    import3.trace = wrap_trace;
    import3.pointcontents = wrap_pointcontents;
    import3.setmodel = wrap_setmodel;
    import3.inPVS = wrap_inPVS;
    import3.inPHS = wrap_inPHS;
    import3.Pmove = wrap_Pmove_import;

    import3.modelindex = import->modelindex;
    import3.soundindex = import->soundindex;
    import3.imageindex = import->imageindex;

    import3.configstring = wrap_configstring;
    import3.sound = wrap_sound;
    import3.positioned_sound = wrap_positioned_sound;

    import3.WriteChar = import->WriteChar;
    import3.WriteByte = import->WriteByte;
    import3.WriteShort = import->WriteShort;
    import3.WriteLong = import->WriteLong;
    import3.WriteFloat = import->WriteFloat;
    import3.WriteString = import->WriteString;
    import3.WritePosition = import->WritePosition;
    import3.WriteDir = import->WriteDir;
    import3.WriteAngle = import->WriteAngle;

    import3.TagMalloc = wrap_TagMalloc;
    import3.TagFree = import->TagFree;
    import3.FreeTags = wrap_FreeTags;

    import3.cvar = import->cvar;
    import3.cvar_set = import->cvar_set;
    import3.cvar_forceset = import->cvar_forceset;

    import3.argc = import->argc;
    import3.argv = wrap_argv;
    import3.args = wrap_args;
    import3.AddCommandString = import->AddCommandString;

    import3.DebugGraph = import->DebugGraph;
    import3.SetAreaPortalState = wrap_SetAreaPortalState;
    import3.AreasConnected = import->AreasConnected;

    game3_export = entry(&import3);
    if (!game3_export) Com_Error(ERR_DROP, "game3 GetGameAPI returned NULL");

    game_export = game_export_t{};
    game_export.apiversion = GAME_API_VERSION;
    game_export.PreInit = wrap_PreInit;
    game_export.Init = wrap_Init;
    game_export.Shutdown = wrap_Shutdown;
    game_export.SpawnEntities = wrap_SpawnEntities;
    game_export.WriteGameJson = wrap_WriteGameJson;
    game_export.ReadGameJson = wrap_ReadGameJson;
    game_export.WriteLevelJson = wrap_WriteLevelJson;
    game_export.ReadLevelJson = wrap_ReadLevelJson;
    game_export.CanSave = wrap_CanSave;
    game_export.ClientChooseSlot = wrap_ClientChooseSlot;
    game_export.ClientConnect = wrap_ClientConnect;
    game_export.ClientBegin = wrap_ClientBegin;
    game_export.ClientUserinfoChanged = wrap_ClientUserinfoChanged;
    game_export.ClientDisconnect = wrap_ClientDisconnect;
    game_export.ClientCommand = wrap_ClientCommand;
    game_export.ClientThink = wrap_ClientThink;
    game_export.RunFrame = wrap_RunFrame;
    game_export.PrepFrame = wrap_PrepFrame;
    game_export.ServerCommand = wrap_ServerCommand;
    game_export.Pmove = nullptr;  // the engine runs the vanilla pmove itself
    game_export.GetExtension = wrap_GetExtension_export;
    game_export.Bot_SetWeapon = wrap_Bot_SetWeapon;
    game_export.Bot_TriggerEdict = wrap_Bot_TriggerEdict;
    game_export.Bot_UseItem = wrap_Bot_UseItem;
    game_export.Bot_GetItemID = wrap_Bot_GetItemID;
    game_export.Edict_ForceLookAtPoint = wrap_Edict_ForceLookAtPoint;
    game_export.Bot_PickedUpItem = wrap_Bot_PickedUpItem;
    game_export.Entity_IsVisibleToPlayer = wrap_Entity_IsVisibleToPlayer;
    game_export.GetShadowLightData = wrap_GetShadowLightData;
    return &game_export;
}
