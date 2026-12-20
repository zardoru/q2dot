#include "cl_local.h"
#include "common.h"
#include "refresh.h"

#include <stdlib.h>

void CL_RunLightStyles(refdef_t &fd) {
    int ofs = (int)(cls.realtime / 100.0);
    for (int i = 0; i < MAX_LIGHTSTYLES; i++) {
        const std::string &s = cl.configstrings[cl.csr->lights + i];
        if (s.empty()) {
            fd.lightstyles[i] = 1.0f;
            continue;
        }
        char c = s[ofs % s.size()];
        fd.lightstyles[i] = (float)(c - 'a') / (float)('m' - 'a');
    }
}

static void CL_EventSound(int ent, const char *name, float attn) {
    S_StartSoundName(nullptr, ent, CHAN_AUTO, name, 1, attn);
}

void CL_FireEntityEvents() {
    for (auto &st : cl.frame.entities) {
        if (!st.event) continue;
        int n = st.number;
        switch (st.event) {
        case EV_ITEM_RESPAWN:
            CL_EventSound(n, "items/respawn1.wav", ATTN_IDLE);
            CL_ItemRespawnParticles(st.origin);
            break;
        case EV_PLAYER_TELEPORT:
            CL_EventSound(n, "misc/tele1.wav", ATTN_IDLE);
            CL_TeleportParticles(st.origin);
            break;
        case EV_FOOTSTEP:
            if (Cvar_VariableValue("cl_footsteps") != 0 || !Cvar_Find("cl_footsteps"))
                CL_EventSound(n, va("player/step%i.wav", (rand() & 3) + 1), ATTN_NORM);
            break;
        case EV_FALLSHORT: CL_EventSound(n, "player/land1.wav", ATTN_NORM); break;
        case EV_FALL: CL_EventSound(n, "*fall2.wav", ATTN_NORM); break;
        case EV_FALLFAR: CL_EventSound(n, "*fall1.wav", ATTN_NORM); break;
        }
    }
}

void CL_AddPacketEntities(refdef_t &fd) {
    float autorotate = fmodf((float)(cls.realtime * 0.1), 360.0f);
    int autoanim = (int)(2 * cls.realtime / 1000.0);
    float lerp = cl.lerpfrac;

    for (auto &s1 : cl.frame.entities) {
        if (s1.number <= 0 || s1.number >= MAX_EDICTS) continue;
        centity_t &cent = cl.entities[s1.number];
        unsigned effects = s1.effects;
        int renderfx = s1.renderfx;
        r_entity_t ent;
        ent.key = s1.number * 8;

        if (effects & EF_ANIM01) ent.frame = autoanim & 1;
        else if (effects & EF_ANIM23) ent.frame = 2 + (autoanim & 1);
        else if (effects & EF_ANIM_ALL) ent.frame = autoanim;
        else if (effects & EF_ANIM_ALLFAST) ent.frame = (int)(cls.realtime / 100);
        else ent.frame = s1.frame;
        ent.oldframe = cent.prev.frame;
        if (effects & (EF_ANIM01 | EF_ANIM23 | EF_ANIM_ALL | EF_ANIM_ALLFAST)) ent.oldframe = ent.frame;
        ent.backlerp = 1.0f - lerp;
        if (!(effects & (EF_ANIM01 | EF_ANIM23 | EF_ANIM_ALL | EF_ANIM_ALLFAST)) && cent.last_frame != cent.current_frame) {
            // KEX: blend over a full 100 ms animation step from when the frame changed,
            // not over one server tick (identical to the above at 10 Hz)
            ent.frame = cent.current_frame;
            ent.oldframe = cent.last_frame;
            ent.backlerp = Q_clipf(1.0f - (float)((cl.time - (cent.frame_servertime - cl.frame_ms)) / 100.0), 0, 1);
        }

        if (renderfx & RF_BEAM) {
            VectorCopy(cent.current.origin, ent.origin);
            VectorCopy(cent.current.old_origin, ent.oldorigin);  // beam end point
        } else if (renderfx & RF_FRAMELERP) {
            // vanilla steps the origin and lets the alias renderer blend from oldorigin
            // with backlerp (GL_DrawAliasFrameLerp's "move"); with the same angles for
            // both frames that is just a translation, so apply it here
            for (int i = 0; i < 3; i++) {
                ent.oldorigin[i] = cent.current.old_origin[i];
                ent.origin[i] = cent.current.old_origin[i] + lerp * (cent.current.origin[i] - cent.current.old_origin[i]);
            }
        } else {
            for (int i = 0; i < 3; i++) ent.origin[i] = ent.oldorigin[i] = cent.prev.origin[i] + lerp * (cent.current.origin[i] - cent.prev.origin[i]);
        }

        if (renderfx & RF_BEAM) {
            ent.alpha = 0.30f;
            ent.skinnum = (s1.skinnum >> ((rand() % 4) * 8)) & 0xff;
            ent.model = 0;
        } else if (s1.modelindex == 255) {
            clientinfo_t &ci = cl.clientinfo[s1.skinnum & 0xff];
            ent.skinnum = 0;
            ent.skin = ci.skin;
            ent.model = ci.model;
            if (!ent.model) {
                ent.model = cl.clientinfo[0].model;
                ent.skin = cl.clientinfo[0].skin;
            }
        } else {
            ent.skinnum = s1.skinnum;
            ent.model = cl.model_draw[s1.modelindex];
        }
        if (renderfx == RF_TRANSLUCENT) ent.alpha = 0.70f;
        ent.flags = (effects & EF_COLOR_SHELL) ? 0 : renderfx;

        if (effects & EF_ROTATE) {
            ent.angles[0] = 0;
            ent.angles[1] = autorotate;
            ent.angles[2] = 0;
        } else {
            for (int i = 0; i < 3; i++) ent.angles[i] = LerpAngle(cent.prev.angles[i], cent.current.angles[i], lerp);
        }

        VectorCopy(ent.origin, cent.lerp_origin);
        static cvar_t *cl_lerplog = Cvar_Get("cl_lerplog", "0", 0);
        if (cl_lerplog->integer && !VectorCompare(cent.prev.origin, cent.current.origin))
            Com_Printf("LERP %.3f %d %d %.4f %.3f %.3f %.3f %d\n", cls.realtime, s1.number, cl.frame.serverframe, lerp, ent.origin[0],
                       ent.origin[1], ent.origin[2], s1.modelindex);

        bool is_self = s1.number == cl.playernum + 1;
        if (is_self && !cl_thirdperson->integer) {
            CL_EntityEffects(cent, ent.origin, fd);
            continue;
        }
        if (!s1.modelindex) {
            CL_EntityEffects(cent, ent.origin, fd);
            continue;
        }
        if (effects & EF_BFG) {
            ent.flags |= RF_TRANSLUCENT;
            ent.alpha = 0.30f;
        }
        if (renderfx & RF_BEAM) {
            fd.entities.push_back(ent);  // renderer draws beams from origin -> oldorigin
        } else if (ent.model) {
            fd.entities.push_back(ent);
        }
        if (effects & EF_COLOR_SHELL) {
            r_entity_t shell = ent;
            shell.flags = renderfx | RF_TRANSLUCENT;
            shell.alpha = 0.30f;
            shell.key = ent.key + 1;
            fd.entities.push_back(shell);
        }

        ent.skin = 0;
        ent.skinnum = 0;
        ent.flags = 0;
        ent.alpha = 1;
        if (s1.modelindex2) {
            ent.model = (s1.modelindex2 == 255) ? cl.clientinfo[s1.skinnum & 0xff].weaponmodel : cl.model_draw[s1.modelindex2];
            ent.key = s1.number * 8 + 2;
            if (ent.model) fd.entities.push_back(ent);
        }
        if (s1.modelindex3) {
            ent.model = cl.model_draw[s1.modelindex3];
            ent.key = s1.number * 8 + 3;
            if (ent.model) fd.entities.push_back(ent);
        }
        if (s1.modelindex4) {
            ent.model = cl.model_draw[s1.modelindex4];
            ent.key = s1.number * 8 + 4;
            if (ent.model) fd.entities.push_back(ent);
        }
        CL_EntityEffects(cent, cent.lerp_origin, fd);
    }
}
