#pragma once
#include "q2/q2types.h"
#include "bsp.h"
#include "msg.h"
#include "net.h"
#include "pmove.h"
#include <memory>
#include <string>
#include <vector>

class PhysWorld;
struct refdef_t;

enum connstate_t { ca_disconnected, ca_connecting, ca_connected, ca_active };

struct frame_t {
    bool valid = false;
    int serverframe = -1;
    int deltaframe = -1;
    int cmdseq = 0;
    std::vector<uint8_t> areabits;
    player_state_t ps{};
    std::vector<entity_state_t> entities;
};

struct centity_t {
    entity_state_t current{};
    entity_state_t prev{};
    int serverframe = -1000;
    vec3_t lerp_origin{};
    float trail_time = 0;
    // KEX animation lerp: model frames step at 10 Hz whatever the server tick
    int current_frame = 0, last_frame = 0;
    double frame_servertime = 0;
};

struct clientinfo_t {
    std::string name;
    int model = 0, skin = 0, weaponmodel = 0;
};

#define CMD_BACKUP 64
#define CMD_BACKUP_MASK (CMD_BACKUP - 1)

// rerelease fog (svc_fog), q2repro's cl_fog_params_t: global exp2 fog + height fog
struct cl_fog_t {
    float color[3] = {0, 0, 0};
    float density = 0, sky_factor = 0;
    float hf_start[4] = {0, 0, 0, 0}, hf_end[4] = {0, 0, 0, 0};  // rgb + dist
    float hf_density = 0, hf_falloff = 0;
};

struct client_state_t {
    int servercount = 0;
    int playernum = 0;
    std::string gamedir;
    std::vector<std::string> configstrings;  // MAX_MAX_CONFIGSTRINGS, indexed through csr
    const cs_remap_t *csr = &cs_remap_old;    // configstring layout of the server's game
    bool solid32 = false;                     // entity_state_t.solid uses the 32-bit packing
    int frame_ms = 100;                       // server frame time (vanilla 100, rerelease 25)
    pmoveParams_t pmp{};
    std::shared_ptr<BspFile> bsp;
    bool refresh_prepped = false;

    frame_t frame, oldframe;
    double frame_time = 0;  // cls.realtime when frame arrived
    float lerpfrac = 0;
    double time = 0;

    std::vector<centity_t> entities;

    // input / prediction
    vec3_t viewangles{};
    int cmdseq = 0;
    q2cmd_t cmds[CMD_BACKUP]{};
    double cmd_time[CMD_BACKUP]{};
    bool predicted_valid = false;
    vec3_t predicted_origin{}, predicted_origin_prev{};
    vec3_t predicted_angles{};
    float refdef_fov_x = 90;
    vec3_t predicted_velocity{};
    float predicted_step = 0;
    double predicted_step_time = 0;

    // rerelease extras
    cl_fog_t fog_start, fog_end;  // transition start/end
    double fog_lerp_start = 0, fog_lerp_time = 0;
    vec3_t help_path_pos{}, help_path_dir{};
    double help_path_time = 0;
    vec3_t predicted_origins[CMD_BACKUP]{};
    vec3_t prediction_error{};
    vec4_t predicted_screen_blend{};  // rerelease: liquid tint from the cgame pmove
    int predicted_rdflags = 0;        // rerelease: RDF_UNDERWATER from the cgame pmove
    vec4_t view_screen_blend{}, view_damage_blend{};  // what the HUD draws this frame
    struct { int frame = -1, last_frame = 0; double server_time = 0; } weapon;  // server - predicted at the acked command, faded out over a frame
    int lightlevel = 0;

    // view
    vec3_t vieworg{}, refdef_viewangles{};
    vec3_t v_forward{}, v_right{}, v_up{};

    int model_draw[MAX_MODELS]{};
    int model_clip[MAX_MODELS]{};
    int image_precache[MAX_IMAGES]{};
    clientinfo_t clientinfo[MAX_CLIENTS];

    std::string layout;
    short inventory[MAX_ITEMS]{};
};

struct client_static_t {
    connstate_t state = ca_disconnected;
    std::shared_ptr<NetChannel> chan;
    std::string servername;  // remote server we're connected to ("" = local), for reconnect
    double connect_time = 0;
    double realtime = 0;
    float frametime = 0;
    bool console_open = false;
    bool userinfo_modified = false;
    std::unique_ptr<PhysWorld> phys;
};

extern client_static_t cls;
extern client_state_t cl;
extern cvar_t *cl_predict, *cl_showmiss, *cl_gun, *hand, *cl_thirdperson;

// cl_pred.cpp
void CL_PredictMovement();
void CL_ParseMuzzleFlash3(MsgReader &r);
void CL_HelpPathEffect(const vec3_t pos, const vec3_t dir);
void SCR_AddToDamageDisplay(int damage, const vec3_t color, const vec3_t dir);
void SCR_AddPOI(int id, int time_ms, const vec3_t pos, int image, int color, int flags);
void SCR_RemovePOI(int id);
void SCR_ClearRerelease();
// rerelease cgame (cl_cgame.cpp); null for game3 servers
extern const cgame_export_t *cgame;
void CG_Load(bool rerelease);
void CG_Unload();
const char *Key_GetBinding(const char *command);  // key name bound to command, or ""
void CL_CurrentFog(cl_fog_t &out);
void CL_CheckPredictionError();
void CL_CombineBlends(const player_state_t *ps, float out[4]);
void CL_LinkClipEntities();
trace_t CL_Trace(const vec3_t start, const vec3_t mins, const vec3_t maxs, const vec3_t end, int mask);
int CL_PointContents(const vec3_t p);

// cl_ents.cpp
void CL_AddPacketEntities(refdef_t &fd);
void CL_FireEntityEvents();
void CL_RunLightStyles(refdef_t &fd);
void CL_ParseClientinfo(int player);

// cl_fx.cpp
void CL_InitEffects();
void CL_ClearEffects();
void CL_AddEffects(refdef_t &fd);
void CL_ParseTEnt(MsgReader &r);
void CL_ParseMuzzleFlash(MsgReader &r);
void CL_ParseMuzzleFlash2(MsgReader &r);
void CL_EntityEffects(centity_t &ce, const vec3_t origin, refdef_t &fd);
void CL_TeleportParticles(const vec3_t org);
void CL_ItemRespawnParticles(const vec3_t org);
void CL_AddDLight(const vec3_t org, float radius, float r, float g, float b, float die_ms);

// cl_snd.cpp
void S_Init();
void S_Shutdown();
void S_RegisterSounds();
void S_RegisterSound(int index);
void CL_ParseStartSound(MsgReader &r);
void S_StartSound(const vec3_t origin, int entnum, int channel, int sfx, float vol, float attn, float timeofs);
void S_StartLocalSound(const char *name);
void S_StartSoundName(const vec3_t origin, int entnum, int channel, const char *name, float vol, float attn);
void S_Update(const refdef_t &fd);

// cl_scr.cpp
void SCR_Init();
void SCR_DrawHUD();
void SCR_DrawLoading();
void SCR_CenterPrint(const char *s);
void CL_AddNotify(const char *s);

// q2console glue
bool Q2Console_IsAvailable();
void Q2Console_Toggle();
void CL_MarkUserinfoModified();
