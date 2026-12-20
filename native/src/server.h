#pragma once
#include "q2/q2types.h"
#include "bsp.h"
#include "msg.h"
#include "net.h"
#include "pmove.h"
#include <string>
#include <vector>
#include <memory>
#include <functional>

class PhysWorld;

enum server_state_t { ss_dead, ss_loading, ss_game };
enum sv_client_state_t { cs_free, cs_connected, cs_spawned };

struct sv_client_t {
    sv_client_state_t state = cs_free;
    edict_t *edict = nullptr;
    std::string userinfo;
    std::string name;
    std::shared_ptr<NetChannel> chan;
    MsgWriter reliable;     // accumulated reliable svc data
    MsgWriter unreliable;   // dropped if not sent this frame
    q2cmd_t lastcmd{};
    int lastframe = -1;
    int lastcmdseq = 0;
    bool need_gamestate = true;
    bool need_connect = false;  // ClientConnect pending (after next spawn)
};

// server-private per-edict data (the rerelease edict_t has no room for it)
struct server_entity_t {
    int num_clusters = 0;  // if -1, use headnode instead
    int clusternums[MAX_ENT_CLUSTERS]{};
    int headnode = 0;
};

// which game ABI is loaded
enum game_type_t { GT_GAME3 = 0, GT_RERELEASE = 1 };

struct server_t {
    server_state_t state = ss_dead;
    std::string name;       // map name
    std::string spawnpoint;
    std::shared_ptr<BspFile> bsp;
    std::vector<std::string> configstrings;  // MAX_MAX_CONFIGSTRINGS, indexed through csr
    std::vector<server_entity_t> entities;   // ge->max_edicts
    int framenum = 0;
    double time_accum = 0;
    int servercount = 0;
    MsgWriter multicast;
    std::string mapcmd;     // the map string this level was started with (for saves)
};

void SV_Init();
void SV_Shutdown(const char *reason);
void SV_Frame(double msec);  // must be called from within a physics step
bool SV_Active();
PhysWorld *SV_Phys();
void SV_FreeEngine();  // engine exit: release physics space

// local loopback client connects through this
std::shared_ptr<NetChannel> SV_ConnectLocal(const std::string &userinfo);

// game ABI state; survives map changes (set when the game library loads)
struct server_static_t {
    game_type_t game_type = GT_GAME3;
    const cs_remap_t *csr = &cs_remap_old;
    bool solid32 = false;  // entity_state_t.solid packing sent to clients
    int frame_ms = 100;    // server frame time: vanilla 100, rerelease 25
};

extern server_t sv;
extern server_static_t svs;
extern game_export_t *ge;
extern pmoveParams_t sv_pmp;

void SV_UnlinkEdict(edict_t *ent);
void SV_ClearWorld();  // unlink every edict (before a saved level relinks them)
int SV_MaxClients();

// map changes (server.cpp)
enum { LOAD_NONE, LOAD_NORMAL, LOAD_LEVEL_START };
void SV_Map(const char *levelstring, bool restart, int loadgame = LOAD_NONE, const std::function<void()> &after_init = {});

// savegames (sv_save.cpp, port of q2repro save.c)
void SV_RegisterSavegames();
bool SV_AutoSaveBegin(bool endofunit);
void SV_AutoSaveEnd();
void SV_CheckForSavegame(int loadgame);
trace_t SV_Trace(const vec3_t start, const vec3_t mins, const vec3_t maxs, const vec3_t end, edict_t *passedict, contents_t contentmask);
contents_t SV_PointContents(const vec3_t p);

// legacy game3 DLLs (game3_proxy.cpp)
#define GAME3_API_VERSION_OLD 3       // game uses gclient_old_t, pmove_old_t
#define GAME3_API_VERSION_NEW 3302    // q2pro extended (gclient_new_t, pmove_new_t)
game_export_t *GetGame3Proxy(game_import_t *import, void *game3_entry, void *game3_ex_entry);
bool Game3_DebugSetOrigin(int index, const vec3_t org);

#define HAS_EFFECTS(ent) \
    ((ent)->s.modelindex || (ent)->s.effects || (ent)->s.sound || (ent)->s.event || ((ent)->s.renderfx & RF_CASTSHADOW))

edict_t *EDICT_NUM(int n);
int NUM_FOR_EDICT(const edict_t *e);
