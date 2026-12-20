// Temp entities, muzzle flashes, dynamic lights, particles (cl_tent.c / cl_fx.c)
#include "cl_local.h"
extern "C" {
#include "shared/m_flash.h"
}
#include "common.h"
#include "refresh.h"

#include <stdlib.h>
#include <list>


struct cparticle_t {
    vec3_t org, vel, accel;
    float time;  // ms spawn
    int color;
    float alpha, alphavel;
};

struct cdlight_t {
    vec3_t origin;
    float radius;
    vec3_t color;
    double die;  // realtime ms
    int key;
};

struct cexplosion_t {
    vec3_t origin, angles;
    int model;
    double start;
    int frames, baseframe;
    float light;
    vec3_t lightcolor;
    bool translucent;
};

static std::vector<cparticle_t> particles;
static std::vector<cdlight_t> dlights;
static std::list<cexplosion_t> explosions;
static int mod_explode, mod_smoke, mod_flash, mod_explo4, mod_bfg_explo;


void CL_InitEffects() {}

void CL_ClearEffects() {
    particles.clear();
    dlights.clear();
    explosions.clear();
    mod_explode = mod_smoke = mod_flash = mod_explo4 = mod_bfg_explo = 0;
}

static void CL_RegisterTEntModels() {
    if (mod_explode) return;
    mod_explode = R_RegisterModel("models/objects/explode/tris.md2");
    mod_smoke = R_RegisterModel("models/objects/smoke/tris.md2");
    mod_flash = R_RegisterModel("models/objects/flash/tris.md2");
    mod_explo4 = R_RegisterModel("models/objects/r_explode/tris.md2");
    mod_bfg_explo = R_RegisterModel("sprites/s_bfg2.sp2");
}

void CL_AddDLight(const vec3_t org, float radius, float r, float g, float b, float die_ms) {
    cdlight_t d;
    VectorCopy(org, d.origin);
    d.radius = radius;
    VectorSet(d.color, r, g, b);
    d.die = cls.realtime + die_ms;
    d.key = 0;
    dlights.push_back(d);
}

static cparticle_t &P_Alloc() {
    if (particles.size() > 8192) particles.erase(particles.begin(), particles.begin() + 1024);
    particles.push_back(cparticle_t{});
    cparticle_t &p = particles.back();
    p.time = (float)cls.realtime;
    p.alpha = 1;
    return p;
}

static void CL_ParticleEffect(const vec3_t org, const vec3_t dir, int color, int count) {
    for (int i = 0; i < count; i++) {
        cparticle_t &p = P_Alloc();
        p.color = color + (rand() & 7);
        float d = (float)(rand() & 31);
        for (int j = 0; j < 3; j++) {
            p.org[j] = org[j] + ((rand() & 7) - 4) + d * dir[j];
            p.vel[j] = crand() * 20;
        }
        p.accel[2] = -40;
        p.alphavel = -1.0f / (0.5f + frand() * 0.3f);
    }
}

static void CL_ParticleEffect2(const vec3_t org, const vec3_t dir, int color, int count) {
    for (int i = 0; i < count; i++) {
        cparticle_t &p = P_Alloc();
        p.color = color;
        float d = (float)(rand() & 7);
        for (int j = 0; j < 3; j++) {
            p.org[j] = org[j] + ((rand() & 7) - 4) + d * dir[j];
            p.vel[j] = crand() * 20;
        }
        p.accel[2] = -40;
        p.alphavel = -1.0f / (0.5f + frand() * 0.3f);
    }
}

static void CL_ExplosionParticles(const vec3_t org) {
    for (int i = 0; i < 256; i++) {
        cparticle_t &p = P_Alloc();
        p.color = 0xe0 + (rand() & 7);
        for (int j = 0; j < 3; j++) {
            p.org[j] = org[j] + ((rand() % 32) - 16);
            p.vel[j] = (float)((rand() % 384) - 192);
        }
        p.accel[2] = -40;
        p.alphavel = -0.8f / (0.5f + frand() * 0.3f);
    }
}

static void CL_BlasterParticles(const vec3_t org, const vec3_t dir) {
    for (int i = 0; i < 40; i++) {
        cparticle_t &p = P_Alloc();
        p.color = 0xe0 + (rand() & 7);
        float d = (float)(rand() & 15);
        for (int j = 0; j < 3; j++) {
            p.org[j] = org[j] + ((rand() & 7) - 4) + d * dir[j];
            p.vel[j] = dir[j] * 30 + crand() * 40;
        }
        p.accel[2] = -40;
        p.alphavel = -1.0f / (0.5f + frand() * 0.3f);
    }
}

static void CL_RailTrail(const vec3_t start, const vec3_t end) {
    vec3_t move, vec, right, up;
    VectorCopy(start, move);
    VectorSubtract(end, start, vec);
    float len = VectorNormalize(vec);
    // perpendicular vectors
    vec3_t tmp = {vec[2], -vec[0], vec[1]};
    CrossProduct(vec, tmp, right);
    VectorNormalize(right);
    CrossProduct(right, vec, up);
    for (int i = 0; i < len; i++) {
        cparticle_t &p = P_Alloc();
        float d = i * 0.1f;
        float c = cosf(d), s = sinf(d);
        vec3_t dir;
        for (int j = 0; j < 3; j++) dir[j] = right[j] * c + up[j] * s;
        p.alphavel = -1.0f / (1 + frand() * 0.2f);
        p.color = 0x74 + (rand() & 7);
        for (int j = 0; j < 3; j++) {
            p.org[j] = move[j] + dir[j] * 3;
            p.vel[j] = dir[j] * 6;
        }
        VectorAdd(move, vec, move);
    }
    VectorCopy(start, move);
    for (float i = 0; i < len; i += 0.75f) {
        cparticle_t &p = P_Alloc();
        p.alphavel = -1.0f / (0.6f + frand() * 0.2f);
        p.color = 0x0 + (rand() & 15);
        for (int j = 0; j < 3; j++) {
            p.org[j] = move[j] + crand() * 3;
            p.vel[j] = crand() * 3;
        }
        VectorMA(move, 0.75f, vec, move);
    }
}

static void CL_BubbleTrail(const vec3_t start, const vec3_t end) {
    vec3_t move, vec;
    VectorCopy(start, move);
    VectorSubtract(end, start, vec);
    float len = VectorNormalize(vec);
    for (float i = 0; i < len; i += 32) {
        cparticle_t &p = P_Alloc();
        p.alphavel = -1.0f / (1 + frand() * 0.2f);
        p.color = 4 + (rand() & 7);
        for (int j = 0; j < 3; j++) {
            p.org[j] = move[j] + crand() * 2;
            p.vel[j] = crand() * 5;
        }
        p.vel[2] += 6;
        VectorMA(move, 32, vec, move);
    }
}

static void CL_TrailParticles(const vec3_t start, const vec3_t end, int color, float spacing, float life, float grav) {
    vec3_t move, vec;
    VectorCopy(start, move);
    VectorSubtract(end, start, vec);
    float len = VectorNormalize(vec);
    for (float i = 0; i < len; i += spacing) {
        cparticle_t &p = P_Alloc();
        p.alphavel = -1.0f / (life + frand() * 0.2f);
        p.color = color + (rand() & 7);
        for (int j = 0; j < 3; j++) {
            p.org[j] = move[j] + crand() * 2;
            p.vel[j] = crand() * 5;
        }
        p.accel[2] = grav;
        VectorMA(move, spacing, vec, move);
    }
}

void CL_TeleportParticles(const vec3_t org) {
    for (int i = -16; i <= 16; i += 4)
        for (int j = -16; j <= 16; j += 4)
            for (int k = -16; k <= 32; k += 4) {
                cparticle_t &p = P_Alloc();
                p.color = 7 + (rand() & 7);
                p.alphavel = -1.0f / (0.3f + (rand() & 7) * 0.02f);
                vec3_t dir = {(float)j * 8, (float)i * 8, (float)k * 8};
                p.org[0] = org[0] + i + (rand() & 3);
                p.org[1] = org[1] + j + (rand() & 3);
                p.org[2] = org[2] + k + (rand() & 3);
                VectorNormalize(dir);
                float vel = 50 + (float)(rand() & 63);
                VectorScale(dir, vel, p.vel);
                p.accel[2] = -40;
            }
}

void CL_ItemRespawnParticles(const vec3_t org) {
    for (int i = 0; i < 64; i++) {
        cparticle_t &p = P_Alloc();
        p.color = 0xd4 + (rand() & 3);
        p.org[0] = org[0] + crand() * 8;
        p.org[1] = org[1] + crand() * 8;
        p.org[2] = org[2] + crand() * 8;
        for (int j = 0; j < 3; j++) p.vel[j] = crand() * 8;
        p.accel[2] = -40 * 0.2f;
        p.alphavel = -1.0f / (1.0f + frand() * 0.3f);
    }
}

static void CL_AddExplosion(const vec3_t org, int model, int frames, int baseframe, float light, float r, float g, float b, bool trans) {
    cexplosion_t ex{};
    VectorCopy(org, ex.origin);
    ex.angles[YAW] = (float)(rand() % 360);
    ex.model = model;
    ex.start = cls.realtime;
    ex.frames = frames;
    ex.baseframe = baseframe;
    ex.light = light;
    VectorSet(ex.lightcolor, r, g, b);
    ex.translucent = trans;
    explosions.push_back(ex);
}

static void TE_Sound(const vec3_t pos, const char *name, float vol = 1, float attn = ATTN_NORM) {
    S_StartSoundName(pos, 0, 0, name, vol, attn);
}

void CL_ParseTEnt(MsgReader &r) {
    CL_RegisterTEntModels();
    int type = r.byte_();
    vec3_t pos, pos2, dir;
    int cnt, color;
    switch (type) {
    case TE_BLOOD:
        r.pos3(pos); r.dir(dir);
        CL_ParticleEffect(pos, dir, 0xe8, 60);
        break;
    case TE_GUNSHOT: case TE_SPARKS: case TE_BULLET_SPARKS:
        r.pos3(pos); r.dir(dir);
        CL_ParticleEffect(pos, dir, type == TE_GUNSHOT ? 0 : 0xe0, type == TE_GUNSHOT ? 40 : 6);
        if (type != TE_SPARKS) {
            CL_AddExplosion(pos, mod_smoke, 4, 0, 0, 0, 0, 0, true);
            int c = rand() & 15;
            if (c == 1) TE_Sound(pos, "world/ric1.wav");
            else if (c == 2) TE_Sound(pos, "world/ric2.wav");
            else if (c == 3) TE_Sound(pos, "world/ric3.wav");
        }
        break;
    case TE_SCREEN_SPARKS: case TE_SHIELD_SPARKS:
        r.pos3(pos); r.dir(dir);
        CL_ParticleEffect(pos, dir, type == TE_SCREEN_SPARKS ? 0xd0 : 0xb0, 40);
        TE_Sound(pos, "weapons/lashit.wav");
        break;
    case TE_SHOTGUN:
        r.pos3(pos); r.dir(dir);
        CL_ParticleEffect(pos, dir, 0, 20);
        CL_AddExplosion(pos, mod_smoke, 4, 0, 0, 0, 0, 0, true);
        break;
    case TE_SPLASH: {
        cnt = r.byte_(); r.pos3(pos); r.dir(dir); int rr = r.byte_();
        static const int splash_color[] = {0x00, 0xe0, 0xb0, 0x50, 0xd0, 0xe0, 0xe8};
        color = rr > 6 ? 0x00 : splash_color[rr];
        CL_ParticleEffect(pos, dir, color, cnt);
        if (rr == 1) { // SPLASH_SPARKS
            int c = rand() & 3;
            TE_Sound(pos, c == 0 ? "world/spark5.wav" : c == 1 ? "world/spark6.wav" : "world/spark7.wav");
        }
        break;
    }
    case TE_LASER_SPARKS: case TE_WELDING_SPARKS: case TE_TUNNEL_SPARKS:
        cnt = r.byte_(); r.pos3(pos); r.dir(dir); color = r.byte_();
        CL_ParticleEffect2(pos, dir, color, cnt);
        if (type == TE_WELDING_SPARKS) CL_AddDLight(pos, 100 + (rand() & 75), 1, 1, 0.3f, 100);
        break;
    case TE_BLUEHYPERBLASTER:
        // vanilla writes two positions; the rerelease blaster impact writes position + dir
        r.pos3(pos);
        if (cl.csr == &cs_remap_rerelease) r.dir(dir);
        else r.pos3(dir);
        CL_BlasterParticles(pos, dir);
        if (cl.csr == &cs_remap_rerelease) {
            CL_AddDLight(pos, 150, 0.2f, 0.4f, 1, 100);
            TE_Sound(pos, "weapons/lashit.wav");
        }
        break;
    // rerelease (KEX) types; layouts as the game writes them (q2proto read_temp_entity)
    case TE_BLUEHYPERBLASTER_2:
        r.pos3(pos); r.dir(dir);
        CL_BlasterParticles(pos, dir);
        CL_AddDLight(pos, 150, 0.2f, 0.4f, 1, 100);
        TE_Sound(pos, "weapons/lashit.wav");
        break;
    case TE_BERSERK_SLAM:
        r.pos3(pos); r.dir(dir);
        CL_ParticleEffect(pos, dir, 0xe0, 60);
        CL_AddExplosion(pos, mod_smoke, 4, 0, 0, 0, 0, 0, true);
        break;
    case TE_BFG_ZAP:
        r.pos3(pos); r.pos3(pos2);
        CL_TrailParticles(pos, pos2, 0xd0, 4, 0.1f, 0);
        break;
    case TE_GRAPPLE_CABLE_2: case TE_LIGHTNING_BEAM:
        r.short_(); r.pos3(pos); r.pos3(pos2);
        CL_TrailParticles(pos, pos2, type == TE_LIGHTNING_BEAM ? 0xd8 : 0x00, 4, 0.05f, 0);
        break;
    case TE_POWER_SPLASH:  // a monster's power armor ran out (the game plays the sound)
        r.short_(); r.byte_();
        break;
    case TE_EXPLOSION1_NL: case TE_EXPLOSION2_NL:  // "no light" variants
        r.pos3(pos);
        CL_AddExplosion(pos, mod_explo4, 15, 0, 0, 0, 0, 0, false);
        CL_ExplosionParticles(pos);
        TE_Sound(pos, "weapons/rocklx1a.wav");
        break;
    case TE_BLASTER: case TE_BLASTER2: case TE_FLECHETTE:
        r.pos3(pos); r.dir(dir);
        CL_BlasterParticles(pos, dir);
        CL_AddDLight(pos, 150, 1, 1, 0, 100);
        TE_Sound(pos, "weapons/lashit.wav");
        break;
    case TE_RAILTRAIL: case TE_RAILTRAIL2:
        r.pos3(pos); r.pos3(pos2);
        CL_RailTrail(pos, pos2);
        TE_Sound(pos2, "weapons/railgf1a.wav", 1, ATTN_NORM);
        break;
    case TE_EXPLOSION2: case TE_GRENADE_EXPLOSION: case TE_GRENADE_EXPLOSION_WATER:
        r.pos3(pos);
        CL_AddExplosion(pos, mod_explo4, 19, 30, 350, 1, 0.5f, 0.5f, false);
        CL_ExplosionParticles(pos);
        TE_Sound(pos, type == TE_GRENADE_EXPLOSION_WATER ? "weapons/xpld_wat.wav" : "weapons/grenlx1a.wav");
        break;
    case TE_PLASMA_EXPLOSION: case TE_EXPLOSION1: case TE_EXPLOSION1_BIG: case TE_ROCKET_EXPLOSION:
    case TE_ROCKET_EXPLOSION_WATER: case TE_EXPLOSION1_NP: case TE_PLAIN_EXPLOSION:
        r.pos3(pos);
        CL_AddExplosion(pos, mod_explo4, 15, (rand() & 1) ? 0 : 15, 350, 1, 0.5f, 0.5f, false);
        if (type != TE_EXPLOSION1_BIG && type != TE_EXPLOSION1_NP) CL_ExplosionParticles(pos);
        TE_Sound(pos, type == TE_ROCKET_EXPLOSION_WATER ? "weapons/xpld_wat.wav" : "weapons/rocklx1a.wav");
        break;
    case TE_BFG_EXPLOSION: case TE_BFG_BIGEXPLOSION:
        r.pos3(pos);
        CL_AddExplosion(pos, mod_bfg_explo, 4, 0, 350, 0, 1, 0, true);
        CL_ExplosionParticles(pos);
        break;
    case TE_BOSSTPORT: case TE_CHAINFIST_SMOKE: case TE_TRACKER_EXPLOSION: case TE_TELEPORT_EFFECT:
    case TE_DBALL_GOAL: case TE_WIDOWSPLASH: case TE_NUKEBLAST:
        r.pos3(pos);
        if (type == TE_TELEPORT_EFFECT || type == TE_BOSSTPORT || type == TE_DBALL_GOAL) CL_TeleportParticles(pos);
        else CL_ExplosionParticles(pos);
        break;
    case TE_BUBBLETRAIL: case TE_BUBBLETRAIL2:
        r.pos3(pos); r.pos3(pos2);
        CL_BubbleTrail(pos, pos2);
        break;
    case TE_BFG_LASER: case TE_DEBUGTRAIL:
        r.pos3(pos); r.pos3(pos2);
        CL_TrailParticles(pos, pos2, type == TE_BFG_LASER ? 0xd0 : 0x74, 4, 0.1f, 0);
        break;
    case TE_PARASITE_ATTACK: case TE_MEDIC_CABLE_ATTACK: case TE_HEATBEAM: case TE_MONSTER_HEATBEAM:
        r.short_(); r.pos3(pos); r.pos3(pos2);
        CL_TrailParticles(pos, pos2, type == TE_PARASITE_ATTACK ? 0xe0 : 0xd0, 6, 0.05f, 0);
        break;
    case TE_GRAPPLE_CABLE:
        r.short_(); r.pos3(pos); r.pos3(pos2); r.pos3(dir);
        CL_TrailParticles(pos, pos2, 0x00, 6, 0.05f, 0);
        break;
    case TE_LIGHTNING:
        r.short_(); r.short_(); r.pos3(pos); r.pos3(pos2);
        CL_TrailParticles(pos, pos2, 0xd8, 4, 0.05f, 0);
        break;
    case TE_FLASHLIGHT:
        r.pos3(pos); r.short_();
        CL_AddDLight(pos, 400, 1, 1, 1, 100);
        break;
    case TE_FORCEWALL:
        r.pos3(pos); r.pos3(pos2); color = r.byte_();
        CL_TrailParticles(pos, pos2, color, 4, 0.1f, 0);
        break;
    case TE_STEAM: {
        int id = r.short_(); cnt = r.byte_(); r.pos3(pos); r.dir(dir); color = r.byte_(); r.short_();
        if (id != -1) r.long_();
        CL_ParticleEffect2(pos, dir, color & 0xff, cnt);
        break;
    }
    case TE_MOREBLOOD: case TE_GREENBLOOD:
        r.pos3(pos); r.dir(dir);
        CL_ParticleEffect(pos, dir, type == TE_GREENBLOOD ? 0xdf : 0xe8, type == TE_MOREBLOOD ? 250 : 30);
        break;
    case TE_HEATBEAM_SPARKS: case TE_HEATBEAM_STEAM: case TE_ELECTRIC_SPARKS:
        r.pos3(pos); r.dir(dir);
        CL_ParticleEffect2(pos, dir, type == TE_ELECTRIC_SPARKS ? 0x75 : 0xe0, 20);
        break;
    case TE_WIDOWBEAMOUT:
        r.short_(); r.pos3(pos);
        break;
    case TE_FLAME:
        r.short_(); r.short_(); r.pos3(pos); r.pos3(pos2); r.pos3(dir); r.pos3(dir);  // never sent by vanilla
        break;
    default:
        Com_Error(ERR_DROP, "CL_ParseTEnt: bad type %i", type);
    }
}

void CL_ParseMuzzleFlash(MsgReader &r) {
    int i = r.short_();
    int weapon = r.byte_();
    if (i < 1 || i >= MAX_EDICTS) Com_Error(ERR_DROP, "CL_ParseMuzzleFlash: bad entity");
    bool silenced = weapon & MZ_SILENCED;
    weapon &= ~MZ_SILENCED;
    centity_t &pl = cl.entities[i];
    vec3_t fv, rv, org;
    AngleVectors(pl.current.angles, fv, rv, nullptr);
    VectorMA(pl.current.origin, 18, fv, org);
    VectorMA(org, 16, rv, org);
    float radius = silenced ? 100 + (rand() & 31) : 200 + (rand() & 31);
    float vol = silenced ? 0.2f : 1;
    float cr = 1, cg = 1, cb = 0;
    const char *snd = nullptr;
    char buf[64];
    switch (weapon) {
    case MZ_BLASTER: snd = "weapons/blastf1a.wav"; break;
    case MZ_BLUEHYPERBLASTER: cr = 0; cg = 0; cb = 1; snd = "weapons/hyprbf1a.wav"; break;
    case MZ_HYPERBLASTER: snd = "weapons/hyprbf1a.wav"; break;
    case MZ_MACHINEGUN: case MZ_CHAINGUN1: case MZ_CHAINGUN2: case MZ_CHAINGUN3:
        snprintf(buf, sizeof(buf), "weapons/machgf%ib.wav", (rand() % 5) + 1);
        snd = buf;
        if (weapon == MZ_CHAINGUN1) { cg = 0.25f; }
        if (weapon == MZ_CHAINGUN2) { cg = 0.5f; radius = 225 + (rand() & 31); }
        if (weapon == MZ_CHAINGUN3) { radius = 250 + (rand() & 31); }
        break;
    case MZ_SHOTGUN: snd = "weapons/shotgf1b.wav"; break;
    case MZ_SSHOTGUN: snd = "weapons/sshotf1b.wav"; break;
    case MZ_RAILGUN: cr = 0.5f; cg = 0.5f; cb = 1; snd = "weapons/railgf1a.wav"; break;
    case MZ_ROCKET: cg = 0.5f; cb = 0.2f; snd = "weapons/rocklf1a.wav"; break;
    case MZ_GRENADE: cg = 0.5f; snd = "weapons/grenlf1a.wav"; break;
    case MZ_BFG: cr = 0; cg = 1; snd = "weapons/bfg__f1y.wav"; break;
    case MZ_LOGIN: cr = 0; cg = 1; snd = "weapons/grenlf1a.wav"; CL_TeleportParticles(pl.current.origin); break;
    case MZ_LOGOUT: cg = 0; snd = "weapons/grenlf1a.wav"; CL_TeleportParticles(pl.current.origin); break;
    case MZ_RESPAWN: snd = "weapons/grenlf1a.wav"; CL_TeleportParticles(pl.current.origin); break;
    case MZ_PHALANX: cg = 0.5f; cb = 0.5f; snd = "weapons/plasshot.wav"; break;
    case MZ_IONRIPPER: cg = 0.5f; cb = 0.5f; snd = "weapons/rippfire.wav"; break;
    }
    CL_AddDLight(org, radius, cr, cg, cb, 50);
    if (snd) S_StartSoundName(nullptr, i, CHAN_WEAPON, snd, vol, ATTN_NORM);
    if (weapon == MZ_SHOTGUN) S_StartSoundName(nullptr, i, CHAN_AUTO, "weapons/shotgr1b.wav", vol, ATTN_NORM);
    if (weapon == MZ_ROCKET) S_StartSoundName(nullptr, i, CHAN_AUTO, "weapons/rocklr1b.wav", vol, ATTN_NORM);
    if (weapon == MZ_GRENADE) S_StartSoundName(nullptr, i, CHAN_AUTO, "weapons/grenlr1b.wav", vol, ATTN_NORM);
}

static void CL_MuzzleFlash2(int ent, int flash);
void CL_ParseMuzzleFlash3(MsgReader &r) {
    int ent = r.short_();
    int flash = (uint16_t)r.short_();
    CL_MuzzleFlash2(ent, flash);
}

void CL_ParseMuzzleFlash2(MsgReader &r) {
    int ent = r.short_();
    int flash = r.byte_();
    CL_MuzzleFlash2(ent, flash);
}

// rerelease help path ("where do I go" trail): a short-lived particle arrow
void CL_HelpPathEffect(const vec3_t pos, const vec3_t dir) {
    for (int i = 0; i < 12; i++) {
        vec3_t o;
        VectorMA(pos, i * 4.0f, dir, o);
        CL_TrailParticles(o, o, 0xd0 + (i & 3), 1, 1.0f, 0);
    }
}

static void CL_MuzzleFlash2(int ent, int flash) {
    if (ent < 1 || ent >= MAX_EDICTS) Com_Error(ERR_DROP, "CL_ParseMuzzleFlash2: bad entity");
    // TODO: per-monster flash colours and sounds
    centity_t &ce = cl.entities[ent];
    vec3_t ofs = {0, 0, 0};
    if (cgame) cgame->GetMonsterFlashOffset((monster_muzzleflash_id_t)flash, ofs);
    else if (flash >= 0 && flash < MZ2_LAST) VectorCopy(monster_flash_offset[flash], ofs);
    // vanilla: origin + forward * x + right * y + up * z
    vec3_t fv, rv, uv, org;
    AngleVectors(ce.current.angles, fv, rv, uv);
    for (int i = 0; i < 3; i++) org[i] = ce.current.origin[i] + fv[i] * ofs[0] + rv[i] * ofs[1] + uv[i] * ofs[2];
    CL_AddDLight(org, 200, 1, 1, 0, 50);
}

void CL_EntityEffects(centity_t &ce, const vec3_t origin, refdef_t &fd) {
    unsigned effects = ce.current.effects;
    if (!(effects & ~EF_ROTATE)) return;
    vec3_t old;
    VectorCopy(ce.trail_time > 0 ? ce.lerp_origin : origin, old);
    if (effects & EF_ROCKET) {
        CL_TrailParticles(ce.prev.origin, origin, 0xdc, 8, 0.3f, 20);
        fd.dlights.push_back({{origin[0], origin[1], origin[2]}, {1, 1, 0}, 200});
    } else if (effects & EF_BLASTER) {
        CL_TrailParticles(ce.prev.origin, origin, 0xe0, 10, 0.2f, 0);
        fd.dlights.push_back({{origin[0], origin[1], origin[2]}, {1, 1, 0}, 200});
    } else if (effects & EF_HYPERBLASTER) {
        fd.dlights.push_back({{origin[0], origin[1], origin[2]}, {1, 1, 0}, 200});
    } else if (effects & EF_GIB) {
        CL_TrailParticles(ce.prev.origin, origin, 0xe8, 12, 0.5f, -40);
    } else if (effects & EF_GRENADE) {
        CL_TrailParticles(ce.prev.origin, origin, 4, 10, 0.4f, 10);
    } else if (effects & EF_BFG) {
        fd.dlights.push_back({{origin[0], origin[1], origin[2]}, {0, 1, 0}, 300});
    }
    if (effects & EF_FLAG1) fd.dlights.push_back({{origin[0], origin[1], origin[2]}, {1, 0.1f, 0.1f}, 225});
    if (effects & EF_FLAG2) fd.dlights.push_back({{origin[0], origin[1], origin[2]}, {0.1f, 0.1f, 1}, 225});
    if (effects & EF_QUAD) fd.dlights.push_back({{origin[0], origin[1], origin[2]}, {0, 0, 1}, 150});
    if (effects & EF_PENT) fd.dlights.push_back({{origin[0], origin[1], origin[2]}, {1, 0, 0}, 150});
    ce.trail_time = 1;
}

void CL_AddEffects(refdef_t &fd) {
    double now = cls.realtime;
    // particles
    size_t w = 0;
    for (size_t i = 0; i < particles.size(); i++) {
        cparticle_t &p = particles[i];
        float t = (float)((now - p.time) * 0.001);
        float alpha = p.alpha + t * p.alphavel;
        if (alpha <= 0) continue;
        r_particle_t rp;
        float t2 = t * t * 0.5f;
        for (int j = 0; j < 3; j++) rp.origin[j] = p.org[j] + p.vel[j] * t + p.accel[j] * t2;
        rp.color = p.color & 0xff;
        rp.alpha = alpha > 1 ? 1 : alpha;
        fd.particles.push_back(rp);
        particles[w++] = p;
    }
    particles.resize(w);

    // dlights
    w = 0;
    for (size_t i = 0; i < dlights.size(); i++) {
        if (dlights[i].die < now) continue;
        fd.dlights.push_back({{dlights[i].origin[0], dlights[i].origin[1], dlights[i].origin[2]},
                              {dlights[i].color[0], dlights[i].color[1], dlights[i].color[2]}, dlights[i].radius});
        dlights[w++] = dlights[i];
    }
    dlights.resize(w);

    // explosions
    int key = 0x40000;
    for (auto it = explosions.begin(); it != explosions.end();) {
        float frac = (float)((now - it->start) / 100.0);
        int f = (int)frac;
        if (f >= it->frames || !it->model) {
            it = explosions.erase(it);
            continue;
        }
        r_entity_t ent;
        ent.model = it->model;
        VectorCopy(it->origin, ent.origin);
        VectorCopy(it->origin, ent.oldorigin);
        VectorCopy(it->angles, ent.angles);
        ent.frame = it->baseframe + f + 1 < it->baseframe + it->frames ? it->baseframe + f + 1 : it->baseframe + f;
        ent.oldframe = it->baseframe + f;
        ent.backlerp = 1.0f - (frac - f);
        ent.flags = RF_FULLBRIGHT | RF_TRANSLUCENT;
        ent.alpha = it->translucent ? 0.5f : 1.0f - frac / it->frames;
        ent.key = key++;
        fd.entities.push_back(ent);
        if (it->light > 0)
            fd.dlights.push_back({{it->origin[0], it->origin[1], it->origin[2]},
                                  {it->lightcolor[0], it->lightcolor[1], it->lightcolor[2]}, it->light * (1.0f - frac / it->frames)});
        ++it;
    }
}
