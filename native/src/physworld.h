#pragma once
#include "bsp.h"

#include <godot_cpp/variant/rid.hpp>
#include <godot_cpp/classes/physics_shape_query_parameters3d.hpp>
#include <unordered_map>
#include <vector>
#include <memory>

// Collision world living in a Godot PhysicsServer3D space.
//
// World brushes become ConvexPolygonShape3D shapes on static bodies, one body
// per distinct contents value so that the body's collision *layer* is exactly
// the brush contents. Quake trace content masks then map 1:1 onto Godot
// query collision masks. Edicts get a body with a box shape covering their
// absmin/absmax, with layer = hull contents | LAYER_EDICT (or LAYER_TRIGGER).
//
// Godot does the spatial queries (broadphase + coarse narrowphase); exact
// Quake clipping is then done against the brush planes (see bsp.h).
class PhysWorld {
public:
    struct Hit {
        int kind;   // 0 = world brush, 1 = edict
        int index;  // brush number or edict number
    };

    PhysWorld();
    ~PhysWorld();

    void load(std::shared_ptr<BspFile> bsp);
    void clear();

    // edict bodies
    void link_edict(int num, const vec3_t absmin, const vec3_t absmax, int layer);
    void unlink_edict(int num);

    // query all world brushes / edicts overlapping an AABB whose layer & mask != 0
    void query_box(const vec3_t mins, const vec3_t maxs, uint32_t mask, std::vector<Hit> &out);

    // Sweep tw against the world brushes (segmented Godot queries + exact
    // Quake clipping). Fills tw.trace (incl. endpos). Edicts whose bodies
    // overlap the visited part of the sweep are appended to *touched.
    void trace_world(TraceWork &tw, std::vector<int> *touched);
    int point_contents_world(const vec3_t p) const;

    const CollBrush &brush(int n) const { return brushes_[n]; }
    const std::vector<CollBrush> &model_brushes(int model) const { return model_brushes_[model]; }
    BspFile *bsp() const { return bsp_.get(); }
    godot::RID space() const { return space_; }

    bool debug_ok() const { return space_.is_valid(); }

private:
    std::shared_ptr<BspFile> bsp_;
    godot::RID space_;
    godot::RID query_box_;
    godot::Ref<godot::PhysicsShapeQueryParameters3D> query_;

    std::vector<CollBrush> brushes_;                  // all bsp brushes
    std::vector<std::vector<CollBrush>> model_brushes_;  // per inline model (local space)

    struct WorldBody {
        godot::RID body;
        std::vector<int> shape_brush;  // shape idx -> brush number
        std::vector<godot::RID> shapes;
    };
    std::vector<WorldBody> world_bodies_;
    std::unordered_map<uint64_t, int> world_body_index_;  // rid id -> world_bodies_ index

    struct EdictBody {
        godot::RID body;
        godot::RID shape;
        bool linked = false;
    };
    std::vector<EdictBody> edicts_;
    std::vector<int> brush_stamp_, edict_stamp_;
    int stamp_ = 0;
    std::vector<Hit> hits_;
    std::unordered_map<uint64_t, int> edict_by_rid_;
};
