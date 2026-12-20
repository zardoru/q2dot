#include "physworld.h"
#include "common.h"

#include <godot_cpp/classes/physics_server3d.hpp>
#include <godot_cpp/classes/physics_direct_space_state3d.hpp>
#include <godot_cpp/variant/packed_vector3_array.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/typed_array.hpp>
#include <map>
#include <algorithm>

using namespace godot;

static PhysicsServer3D *PS() { return PhysicsServer3D::get_singleton(); }

PhysWorld::PhysWorld() {
    space_ = PS()->space_create();
    PS()->space_set_active(space_, true);
    query_box_ = PS()->box_shape_create();
    PS()->shape_set_data(query_box_, Vector3(1, 1, 1));
    query_.instantiate();
    query_->set_shape_rid(query_box_);
    query_->set_margin(0);
    query_->set_collide_with_areas(false);
    query_->set_collide_with_bodies(true);
    edicts_.resize(MAX_EDICTS);
}

PhysWorld::~PhysWorld() {
    clear();
    for (auto &e : edicts_) {
        if (e.body.is_valid()) PS()->free_rid(e.body);
        if (e.shape.is_valid()) PS()->free_rid(e.shape);
    }
    PS()->free_rid(query_box_);
    PS()->free_rid(space_);
}

void PhysWorld::clear() {
    for (auto &wb : world_bodies_) {
        PS()->free_rid(wb.body);
        for (auto &s : wb.shapes) PS()->free_rid(s);
    }
    world_bodies_.clear();
    world_body_index_.clear();
    for (size_t i = 0; i < edicts_.size(); i++) unlink_edict((int)i);
    brushes_.clear();
    model_brushes_.clear();
    bsp_.reset();
}

void PhysWorld::load(std::shared_ptr<BspFile> bsp) {
    clear();
    bsp_ = bsp;
    double t0 = Sys_Milliseconds();

    brushes_.resize(bsp->brushes.size());
    for (size_t i = 0; i < bsp->brushes.size(); i++) CM_MakeBrush(bsp.get(), (int)i, brushes_[i]);

    model_brushes_.resize(bsp->models.size());
    for (size_t m = 1; m < bsp->models.size(); m++)
        for (int b : bsp->models[m].brushes) model_brushes_[m].push_back(brushes_[b]);

    // world model: group brushes by contents -> one static body each
    std::map<uint32_t, int> by_contents;
    std::vector<float> pts;
    int nshapes = 0, nfailed = 0;
    for (int b : bsp->models[0].brushes) {
        uint32_t layer = (uint32_t)bsp->brushes[b].contents & WORLD_LAYER_MASK;
        if (!layer) continue;
        bsp->BrushPoints(b, pts);
        if (pts.size() < 12) {
            nfailed++;
            continue;
        }
        auto it = by_contents.find(layer);
        if (it == by_contents.end()) {
            WorldBody wb;
            wb.body = PS()->body_create();
            PS()->body_set_mode(wb.body, PhysicsServer3D::BODY_MODE_STATIC);
            PS()->body_set_collision_layer(wb.body, layer);
            PS()->body_set_collision_mask(wb.body, 0);
            world_bodies_.push_back(wb);
            it = by_contents.emplace(layer, (int)world_bodies_.size() - 1).first;
        }
        WorldBody &wb = world_bodies_[it->second];
        PackedVector3Array arr;
        arr.resize(pts.size() / 3);
        for (size_t k = 0; k < pts.size() / 3; k++) arr.set(k, Vector3(pts[k * 3], pts[k * 3 + 1], pts[k * 3 + 2]));
        RID shape = PS()->convex_polygon_shape_create();
        PS()->shape_set_data(shape, arr);
        PS()->body_add_shape(wb.body, shape);
        wb.shapes.push_back(shape);
        wb.shape_brush.push_back(b);
        nshapes++;
    }
    brush_stamp_.assign(brushes_.size(), 0);
    for (size_t i = 0; i < world_bodies_.size(); i++) {
        PS()->body_set_space(world_bodies_[i].body, space_);
        world_body_index_[world_bodies_[i].body.get_id()] = (int)i;
    }
    Com_Printf("PhysWorld: %i brush shapes in %i bodies (%i degenerate) in %.1f ms\n", nshapes,
               (int)world_bodies_.size(), nfailed, Sys_Milliseconds() - t0);
}

void PhysWorld::link_edict(int num, const vec3_t absmin, const vec3_t absmax, int layer) {
    if (num < 0 || num >= (int)edicts_.size()) return;
    EdictBody &e = edicts_[num];
    if (!e.body.is_valid()) {
        e.body = PS()->body_create();
        PS()->body_set_mode(e.body, PhysicsServer3D::BODY_MODE_STATIC);
        PS()->body_set_collision_mask(e.body, 0);
        e.shape = PS()->box_shape_create();
        PS()->shape_set_data(e.shape, Vector3(1, 1, 1));
        PS()->body_add_shape(e.body, e.shape);
        edict_by_rid_[e.body.get_id()] = num;
    }
    Vector3 half((absmax[0] - absmin[0]) * 0.5f, (absmax[1] - absmin[1]) * 0.5f, (absmax[2] - absmin[2]) * 0.5f);
    half.x = MAX(half.x, 0.05f);
    half.y = MAX(half.y, 0.05f);
    half.z = MAX(half.z, 0.05f);
    Vector3 center((absmax[0] + absmin[0]) * 0.5f, (absmax[1] + absmin[1]) * 0.5f, (absmax[2] + absmin[2]) * 0.5f);
    PS()->shape_set_data(e.shape, half);
    PS()->body_set_collision_layer(e.body, (uint32_t)layer);
    PS()->body_set_state(e.body, PhysicsServer3D::BODY_STATE_TRANSFORM, Transform3D(Basis(), center));
    if (!e.linked) {
        PS()->body_set_space(e.body, space_);
        e.linked = true;
    }
}

void PhysWorld::unlink_edict(int num) {
    if (num < 0 || num >= (int)edicts_.size()) return;
    EdictBody &e = edicts_[num];
    if (e.linked) {
        PS()->body_set_space(e.body, RID());
        e.linked = false;
    }
}

void PhysWorld::query_box(const vec3_t mins, const vec3_t maxs, uint32_t mask, std::vector<Hit> &out) {
    out.clear();
    PhysicsDirectSpaceState3D *state = PS()->space_get_direct_state(space_);
    if (!state) return;
    Vector3 half((maxs[0] - mins[0]) * 0.5f, (maxs[1] - mins[1]) * 0.5f, (maxs[2] - mins[2]) * 0.5f);
    half.x = MAX(half.x, 0.01f);
    half.y = MAX(half.y, 0.01f);
    half.z = MAX(half.z, 0.01f);
    Vector3 center((maxs[0] + mins[0]) * 0.5f, (maxs[1] + mins[1]) * 0.5f, (maxs[2] + mins[2]) * 0.5f);
    PS()->shape_set_data(query_box_, half);
    query_->set_transform(Transform3D(Basis(), center));
    query_->set_collision_mask(mask);

    int max_results = 256;
    while (true) {
        TypedArray<Dictionary> res = state->intersect_shape(query_, max_results);
        int n = res.size();
        if (n >= max_results && max_results < 65536) {
            max_results *= 4;
            continue;
        }
        static const StringName k_rid("rid"), k_shape("shape");
        for (int i = 0; i < n; i++) {
            Dictionary d = res[i];
            RID rid = d[k_rid];
            uint64_t id = rid.get_id();
            auto wb = world_body_index_.find(id);
            if (wb != world_body_index_.end()) {
                int shape = d[k_shape];
                const WorldBody &b = world_bodies_[wb->second];
                if (shape >= 0 && shape < (int)b.shape_brush.size()) out.push_back({0, b.shape_brush[shape]});
                continue;
            }
            auto ed = edict_by_rid_.find(id);
            if (ed != edict_by_rid_.end()) out.push_back({1, ed->second});
        }
        break;
    }
}

#define TRACE_SEGMENT 128.0f

void PhysWorld::trace_world(TraceWork &tw, std::vector<int> *touched) {
    if (!bsp_) {
        CM_FinishTrace(tw);
        return;
    }
    if (++stamp_ == 0x7fffffff) {
        std::fill(brush_stamp_.begin(), brush_stamp_.end(), 0);
        std::fill(edict_stamp_.begin(), edict_stamp_.end(), 0);
        stamp_ = 1;
    }
    if (edict_stamp_.size() != edicts_.size()) edict_stamp_.assign(edicts_.size(), 0);

    bool position = VectorCompare(tw.start, tw.end);
    vec3_t delta;
    VectorSubtract(tw.end, tw.start, delta);
    float len = VectorLength(delta);
    int nseg = position ? 1 : std::max(1, (int)ceilf(len / TRACE_SEGMENT));

    for (int s = 0; s < nseg; s++) {
        float f0 = (float)s / nseg, f1 = (float)(s + 1) / nseg;
        vec3_t bmins, bmaxs;
        for (int i = 0; i < 3; i++) {
            float a = tw.start[i] + delta[i] * f0, b = tw.start[i] + delta[i] * f1;
            bmins[i] = std::min(a, b) + tw.mins[i] - 1;
            bmaxs[i] = std::max(a, b) + tw.maxs[i] + 1;
        }
        query_box(bmins, bmaxs, (uint32_t)tw.contents, hits_);
        for (auto &h : hits_) {
            if (h.kind == 0) {
                if (brush_stamp_[h.index] == stamp_) continue;
                brush_stamp_[h.index] = stamp_;
                if (position) CM_TestBoxInBrush(tw, brushes_[h.index]);
                else CM_ClipBoxToBrush(tw, brushes_[h.index]);
            } else if (touched && h.index > 0 && h.index < (int)edict_stamp_.size()) {
                if (edict_stamp_[h.index] == stamp_) continue;
                edict_stamp_[h.index] = stamp_;
                touched->push_back(h.index);
            }
        }
        if (tw.trace.allsolid) break;
        if (tw.trace.fraction <= f1) break;  // later segments can't produce an earlier hit
    }
    CM_FinishTrace(tw);
}

int PhysWorld::point_contents_world(const vec3_t p) const {
    return bsp_ ? bsp_->PointContents(p, bsp_->models[0].headnode) : 0;
}
