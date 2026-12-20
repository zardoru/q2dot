// Client-side prediction: replays unacknowledged usercmds through the same
// pmove as the server, colliding against the client's own Godot physics world
// (map brushes + solid entities from the latest frame).
#include "cl_local.h"
#include "common.h"
#include "physworld.h"
#include "pmove.h"

#include <algorithm>

static std::vector<int> cl_linked;  // entity numbers with bodies

static bool CL_EntityBounds(const entity_state_t &st, vec3_t mins, vec3_t maxs, bool &bmodel) {
    bmodel = false;
    if (st.solid == PACKED_BSP) {
        int m = (st.modelindex > 0 && st.modelindex < MAX_MODELS) ? cl.model_clip[st.modelindex] : 0;
        if (m <= 0 || !cl.bsp || m >= (int)cl.bsp->models.size()) return false;
        VectorCopy(cl.bsp->models[m].mins, mins);
        VectorCopy(cl.bsp->models[m].maxs, maxs);
        bmodel = true;
        return true;
    }
    Q2_UnpackSolid(st.solid, cl.solid32, mins, maxs);
    return true;
}

void CL_LinkClipEntities() {
    PhysWorld *pw = cls.phys.get();
    if (!pw || !cl.bsp) return;
    std::vector<int> now;
    for (auto &st : cl.frame.entities) {
        if (!st.solid || st.number == cl.playernum + 1) continue;
        vec3_t mins, maxs, absmin, absmax;
        bool bmodel;
        if (!CL_EntityBounds(st, mins, maxs, bmodel)) continue;
        if (bmodel && (st.angles[0] || st.angles[1] || st.angles[2])) {
            float max = 0;
            for (int i = 0; i < 3; i++) max = std::max({max, fabsf(mins[i]), fabsf(maxs[i])});
            for (int i = 0; i < 3; i++) {
                absmin[i] = st.origin[i] - max - 1;
                absmax[i] = st.origin[i] + max + 1;
            }
        } else {
            for (int i = 0; i < 3; i++) {
                absmin[i] = st.origin[i] + mins[i] - 1;
                absmax[i] = st.origin[i] + maxs[i] + 1;
            }
        }
        int layer = LAYER_EDICT;
        if (bmodel) {
            for (auto &b : pw->model_brushes(cl.model_clip[st.modelindex])) layer |= b.contents & WORLD_LAYER_MASK;
        } else {
            layer |= CONTENTS_MONSTER;
        }
        pw->link_edict(st.number, absmin, absmax, layer);
        now.push_back(st.number);
    }
    std::sort(now.begin(), now.end());
    for (int n : cl_linked)
        if (!std::binary_search(now.begin(), now.end(), n)) pw->unlink_edict(n);
    cl_linked = std::move(now);
}

static const entity_state_t *CL_FrameEntity(int num) {
    // entities are sent in ascending order
    auto &v = cl.frame.entities;
    auto it = std::lower_bound(v.begin(), v.end(), num, [](const entity_state_t &a, int n) { return a.number < n; });
    return (it != v.end() && it->number == num) ? &*it : nullptr;
}

trace_t CL_Trace(const vec3_t start, const vec3_t mins, const vec3_t maxs, const vec3_t end, int mask) {
    PhysWorld *pw = cls.phys.get();
    TraceWork tw;
    CM_InitTraceWork(tw, start, end, mins, maxs, mask);
    std::vector<int> touched;
    pw->trace_world(tw, &touched);
    trace_t trace = tw.trace;
    if (trace.fraction < 1.0f) trace.ent = (edict_t *)1;  // vanilla: non-null "world" marker
    if (trace.allsolid) return trace;

    std::sort(touched.begin(), touched.end());
    for (int num : touched) {
        const entity_state_t *st = CL_FrameEntity(num);
        if (!st || !st->solid || num == cl.playernum + 1) continue;
        vec3_t emins, emaxs;
        bool bmodel;
        if (!CL_EntityBounds(*st, emins, emaxs, bmodel)) continue;

        vec3_t start_l, end_l, f, r, u, t;
        VectorSubtract(start, st->origin, start_l);
        VectorSubtract(end, st->origin, end_l);
        bool rotated = bmodel && (st->angles[0] || st->angles[1] || st->angles[2]);
        if (rotated) {
            AngleVectors(st->angles, f, r, u);
            VectorCopy(start_l, t);
            start_l[0] = DotProduct(t, f); start_l[1] = -DotProduct(t, r); start_l[2] = DotProduct(t, u);
            VectorCopy(end_l, t);
            end_l[0] = DotProduct(t, f); end_l[1] = -DotProduct(t, r); end_l[2] = DotProduct(t, u);
        }
        TraceWork etw;
        CM_InitTraceWork(etw, start_l, end_l, mins, maxs, mask);
        bool position = VectorCompare(start_l, end_l);
        if (bmodel) {
            for (auto &b : pw->model_brushes(cl.model_clip[st->modelindex])) {
                if (position) CM_TestBoxInBrush(etw, b);
                else CM_ClipBoxToBrush(etw, b);
                if (etw.trace.allsolid) break;
            }
        } else {
            CollBrush box;
            CM_MakeBoxBrush(emins, emaxs, CONTENTS_MONSTER, box);
            if (position) CM_TestBoxInBrush(etw, box);
            else CM_ClipBoxToBrush(etw, box);
        }
        trace_t et = etw.trace;
        if (rotated && et.fraction != 1.0f) {
            vec3_t a;
            VectorNegate(st->angles, a);
            AngleVectors(a, f, r, u);
            VectorCopy(et.plane.normal, t);
            et.plane.normal[0] = DotProduct(t, f); et.plane.normal[1] = -DotProduct(t, r); et.plane.normal[2] = DotProduct(t, u);
        }
        for (int i = 0; i < 3; i++) et.endpos[i] = start[i] + et.fraction * (end[i] - start[i]);

        if (et.allsolid || et.startsolid || et.fraction < trace.fraction) {
            et.ent = (edict_t *)(intptr_t)(num + 1);  // opaque non-null
            if (trace.startsolid) {
                trace = et;
                trace.startsolid = true;
            } else {
                trace = et;
            }
        } else if (et.startsolid) {
            trace.startsolid = true;
        }
        if (trace.allsolid) break;
    }
    return trace;
}

int CL_PointContents(const vec3_t p) {
    PhysWorld *pw = cls.phys.get();
    int contents = pw->point_contents_world(p);
    for (auto &st : cl.frame.entities) {
        if (st.solid != PACKED_BSP) continue;
        int m = cl.model_clip[st.modelindex];
        if (m <= 0) continue;
        vec3_t lp, f, r, u, t;
        VectorSubtract(p, st.origin, lp);
        if (st.angles[0] || st.angles[1] || st.angles[2]) {
            AngleVectors(st.angles, f, r, u);
            VectorCopy(lp, t);
            lp[0] = DotProduct(t, f); lp[1] = -DotProduct(t, r); lp[2] = DotProduct(t, u);
        }
        for (auto &b : pw->model_brushes(m))
            if (CM_PointInBrush(lp, b)) contents |= b.contents;
    }
    return contents;
}

static trace_t CL_PMTrace(const vec3_t start, const vec3_t mins, const vec3_t maxs, const vec3_t end, const edict_t *,
                          contents_t mask) {
    return CL_Trace(start, mins, maxs, end, (int)mask);
}
static trace_t CL_PMClip(const vec3_t start, const vec3_t mins, const vec3_t maxs, const vec3_t end, contents_t mask) {
    // world only
    PhysWorld *pw = cls.phys.get();
    TraceWork tw;
    CM_InitTraceWork(tw, start, end, mins, maxs, (int)mask);
    pw->trace_world(tw, nullptr);
    trace_t t = tw.trace;
    if (t.fraction < 1.0f) t.ent = (edict_t *)1;
    return t;
}
static contents_t CL_PMPointContents(const vec3_t p) { return (contents_t)CL_PointContents(p); }

// Vanilla CL_CheckPredictionError: when a frame arrives, compare the server's
// position for the last acked command with what we predicted for it. The view
// fades that difference out over the next frame, which is what keeps rides on
// plats/trains (the server moves you, prediction can't know) smooth.
void CL_CheckPredictionError() {
    const player_state_t &ps = cl.frame.ps;
    if (!cl_predict->integer || (ps.pmove.pm_flags & PMF_NO_PREDICTION) || !cl.predicted_valid) {
        VectorClear(cl.prediction_error);
        return;
    }
    float *predicted = cl.predicted_origins[cl.frame.cmdseq & CMD_BACKUP_MASK];
    vec3_t delta;
    VectorSubtract(ps.pmove.origin, predicted, delta);
    float len = fabsf(delta[0]) + fabsf(delta[1]) + fabsf(delta[2]);
    if (len > 80) {  // a teleport or something
        VectorClear(cl.prediction_error);
        return;
    }
    if (cl_showmiss->integer && len > 0)
        Com_Printf("prediction miss on %i: %g %g %g (ack %i cur %i, server z %g predicted z %g)\n", cl.frame.serverframe, delta[0],
                   delta[1], delta[2], cl.frame.cmdseq, cl.cmdseq, ps.pmove.origin[2], predicted[2]);
    VectorCopy(ps.pmove.origin, predicted);
    VectorCopy(delta, cl.prediction_error);
    // the next prediction starts from the corrected position; move our previous
    // results with it, so the tick interpolation doesn't add the correction on
    // top of the faded error and the stair-step check only sees real movement
    VectorAdd(cl.predicted_origin, delta, cl.predicted_origin);
    VectorAdd(cl.predicted_origin_prev, delta, cl.predicted_origin_prev);
}

void CL_PredictMovement() {
    if (cls.state != ca_active || !cl.frame.valid) return;
    VectorCopy(cl.predicted_origin, cl.predicted_origin_prev);

    player_state_t &ps = cl.frame.ps;
    if (!cl_predict->integer || (ps.pmove.pm_flags & PMF_NO_PREDICTION)) {
        for (int i = 0; i < 3; i++) cl.predicted_angles[i] = cl.viewangles[i] + ps.pmove.delta_angles[i];
        cl.predicted_valid = false;
        if (cgame) {
            // still need the liquid blend / underwater flag, which only the cgame
            // pmove produces (q2repro runs one empty move, as for demo playback)
            pmove_t pm{};
            pm.trace = CL_PMTrace;
            pm.clip = CL_PMClip;
            pm.pointcontents = CL_PMPointContents;
            pm.s = ps.pmove;
            VectorCopy(ps.viewoffset, pm.viewoffset);
            pm.snapinitial = true;
            cgame->Pmove(&pm);
            Vector4Copy(pm.screen_blend, cl.predicted_screen_blend);
            cl.predicted_rdflags = pm.rdflags;
        }
        return;
    }
    int ack = cl.frame.cmdseq;
    int current = cl.cmdseq;
    if (current - ack >= CMD_BACKUP) {
        if (cl_showmiss->integer) Com_Printf("exceeded CMD_BACKUP\n");
        return;
    }

    cl.pmp.airaccelerate = atof(cl.configstrings[cl.csr->airaccel].c_str()) != 0;

    pmove_t pm{};
    pm.trace = CL_PMTrace;
    pm.clip = CL_PMClip;
    pm.pointcontents = CL_PMPointContents;
    pm.s = ps.pmove;
    VectorCopy(ps.viewoffset, pm.viewoffset);
    for (int seq = ack + 1; seq <= current; seq++) {
        const q2cmd_t &c = cl.cmds[seq & CMD_BACKUP_MASK];
        pm.cmd = c.cmd;
        game3_cmd_ext = &c.ext;
        if (cgame) cgame->Pmove(&pm);  // rerelease: the same movement code the server runs
        else Pmove(&pm, &cl.pmp);       // game3: vanilla pmove
        game3_cmd_ext = nullptr;
        VectorCopy(pm.s.origin, cl.predicted_origins[seq & CMD_BACKUP_MASK]);
    }

    float step = pm.s.origin[2] - cl.predicted_origin[2];
    if (cl.predicted_valid && step > 63 * 0.125f && step < 160 * 0.125f && (pm.s.pm_flags & PMF_ON_GROUND)) {
        cl.predicted_step = step;
        cl.predicted_step_time = cls.realtime;
        // the view also interpolates prev -> current over the physics tick; lift prev
        // too, or the smoothing (which already subtracts the whole step) would dip the
        // view a full step below the old height for one tick
        cl.predicted_origin_prev[2] += step;
    }
    for (int i = 0; i < 3; i++) {
        cl.predicted_origin[i] = pm.s.origin[i];
        cl.predicted_velocity[i] = pm.s.velocity[i];
        cl.predicted_angles[i] = pm.viewangles[i];
    }
    if (!cl.predicted_valid) VectorCopy(cl.predicted_origin, cl.predicted_origin_prev);
    cl.predicted_valid = true;
    // rerelease: water/slime/lava tint and RDF_UNDERWATER come only from the cgame
    // pmove; the server never sends them
    if (cgame) {
        Vector4Copy(pm.screen_blend, cl.predicted_screen_blend);
        cl.predicted_rdflags = pm.rdflags;
    }
}
