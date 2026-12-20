#include "r_local.h"
#include "common.h"
#include "files.h"

#include <godot_cpp/classes/camera3d.hpp>
#include <godot_cpp/classes/canvas_layer.hpp>
#include <godot_cpp/classes/node2d.hpp>
#include <godot_cpp/classes/color_rect.hpp>
#include <godot_cpp/classes/shader_material.hpp>
#include <godot_cpp/classes/environment.hpp>
#include <godot_cpp/classes/world_environment.hpp>
#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/classes/omni_light3d.hpp>
#include <godot_cpp/classes/quad_mesh.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/classes/world3d.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/classes/window.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
#include <unordered_map>
#include <map>

using namespace godot;

static RenderingServer *RS() { return RenderingServer::get_singleton(); }

static Node3D *r_view;
static Node3D *r_root;
static Camera3D *r_camera;
static MeshInstance3D *r_world;
static Node2D *r_hud;
static CanvasLayer *r_hudlayer;
static ColorRect *r_waterwarp;  // full-screen underwater warp, under the HUD
static cvar_t *r_waterwarp_cv;
static std::vector<OmniLight3D *> r_lights;
static bool palette_loaded;

static std::vector<model_t *> r_models_list{nullptr};  // handle 0 = none
static std::unordered_map<std::string, int> r_model_handles;
static std::vector<image_t *> r_pics{nullptr};
static std::unordered_map<std::string, int> r_pic_handles;
static image_t *r_conchars;

static cvar_t *r_fog, *r_drawentities, *r_drawworld, *r_dlight_energy, *r_particle_size, *r_hudscale, *r_fullbright;

struct r_instance_t {
    RID inst;
    int model = -1;
    RID material;
    bool used = false;
    r_entity_t last;  // debug (r_stats)
};
static std::unordered_map<int, r_instance_t> r_instances;
// lasers (RF_BEAM)
static Ref<ArrayMesh> r_beam_mesh;
static Ref<QuadMesh> r_flare_quad;
static Ref<ShaderMaterial> r_beam_mat, r_flare_mat;
static std::vector<r_dlight_t> r_beam_lights;  // impact glow, appended to fd.dlights
static int stat_ents, stat_parts, stat_lights;
static std::map<std::string, Ref<ShaderMaterial>> r_alias_materials;

// RID constructors call into the API, so they cannot be static-initialized at dlopen
struct r_particles_t {
    RID mm, inst;
};
static r_particles_t *r_part;
static Ref<QuadMesh> r_particle_quad;
static Ref<ShaderMaterial> r_particle_mat;
static Ref<QuadMesh> r_sprite_quad;
static Ref<Texture2D> r_sky_tex[6];
static float r_sky_rotate;
static vec3_t r_sky_axis;

static uint64_t r_view_id;

// The view (and every node we parented under it) may be freed by the scene
// tree before the Console autoload shuts down; drop our pointers if so.
static bool R_ViewAlive() {
    if (r_view && !UtilityFunctions::is_instance_id_valid(r_view_id)) {
        r_view = nullptr;
        r_root = nullptr;
        r_camera = nullptr;
        r_world = nullptr;
        r_hud = nullptr;
        r_hudlayer = nullptr;
        r_waterwarp = nullptr;
        r_lights.clear();
    }
    return r_view != nullptr;
}

Node3D *R_GetWorldRoot() { return R_ViewAlive() ? r_root : nullptr; }

static Transform3D Q2RootLocal() {
    const float s = 1.0f / Q2_UNITS_PER_METER;
    // Godot 4's Basis(Vector3, Vector3, Vector3) takes COLUMNS: q2 x -> +x, q2 y -> -z, q2 z -> +y
    Basis b(Vector3(s, 0, 0), Vector3(0, 0, -s), Vector3(0, s, 0));
    return Transform3D(b, Vector3());
}

void R_Init() {
    r_drawentities = Cvar_Get("r_drawentities", "1", 0);
    r_drawworld = Cvar_Get("r_drawworld", "1", 0);
    r_fog = Cvar_Get("r_fog", "1", CVAR_ARCHIVE);
    r_dlight_energy = Cvar_Get("r_dlight_energy", "1.5", CVAR_ARCHIVE);
    r_particle_size = Cvar_Get("r_particle_size", "1.5", CVAR_ARCHIVE);
    r_hudscale = Cvar_Get("r_hudscale", "0", CVAR_ARCHIVE);
    r_fullbright = Cvar_Get("r_fullbright", "0", 0);
    Cmd_AddCommand("r_stats", [] {
        Com_Printf("%i entities (%i instances), %i particles, %i dlights\n", stat_ents, (int)r_instances.size(), stat_parts, stat_lights);
        for (auto &kv : r_instances) {
            model_t *m = R_ModelForHandle(kv.second.model);
            const r_entity_t &e = kv.second.last;
            Com_Printf("  key %i %s org %.0f %.0f %.0f ang %.0f %.0f %.0f frame %i/%i skin %i/%i flags %#x\n", kv.first,
                       m ? m->name.c_str() : "?", e.origin[0], e.origin[1], e.origin[2], e.angles[0], e.angles[1], e.angles[2], e.frame,
                       m ? m->numframes : 0, e.skin, e.skinnum, e.flags);
            if (r_camera && r_root) {
                Vector3 g = r_root->get_global_transform().xform(Vector3(e.origin[0], e.origin[1], e.origin[2]));
                Vector2 sp = r_camera->unproject_position(g);
                Com_Printf("      global %.2f %.2f %.2f screen %.0f %.0f%s\n", g.x, g.y, g.z, sp.x, sp.y,
                           r_camera->is_position_behind(g) ? " (behind)" : "");
            }
        }
    });
    Cmd_AddCommand("modellist", [] {
        for (size_t i = 1; i < r_models_list.size(); i++)
            if (r_models_list[i]) Com_Printf("%3i %s\n", (int)i, r_models_list[i]->name.c_str());
    });
}

void R_SetView(Node3D *view) {
    r_view = view;
    if (!view) return;
    r_view_id = view->get_instance_id();
    r_root = memnew(Node3D);
    r_root->set_name("Q2Root");
    r_root->set_transform(Q2RootLocal());
    view->add_child(r_root);

    r_camera = memnew(Camera3D);
    r_camera->set_name("Q2Camera");
    r_camera->set_near(0.05f);
    r_camera->set_far(1000.0f);
    r_camera->set_keep_aspect_mode(Camera3D::KEEP_HEIGHT);
    view->add_child(r_camera);
    r_camera->make_current();

    r_world = memnew(MeshInstance3D);
    r_world->set_name("World");
    r_root->add_child(r_world);

    // environment: no ambient, linear tonemap; the lightmaps provide the light
    bool have_env = false;
    TypedArray<Node> envs = view->get_tree()->get_root()->find_children("*", "WorldEnvironment", true, false);
    have_env = envs.size() > 0;
    if (!have_env) {
        WorldEnvironment *we = memnew(WorldEnvironment);
        Ref<Environment> env;
        env.instantiate();
        env->set_background(Environment::BG_COLOR);
        env->set_bg_color(Color(0, 0, 0));
        env->set_ambient_source(Environment::AMBIENT_SOURCE_COLOR);
        env->set_ambient_light_color(Color(0, 0, 0));
        env->set_reflection_source(Environment::REFLECTION_SOURCE_DISABLED);
        env->set_tonemapper(Environment::TONE_MAPPER_LINEAR);
        we->set_environment(env);
        view->add_child(we);
    }

    r_hudlayer = memnew(CanvasLayer);
    r_hudlayer->set_layer(1);
    view->add_child(r_hudlayer);
    r_waterwarp = memnew(ColorRect);
    r_waterwarp->set_anchors_preset(Control::PRESET_FULL_RECT);
    r_waterwarp->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
    {
        Ref<ShaderMaterial> m;
        m.instantiate();
        m->set_shader(R_LoadShader("q2_waterwarp"));
        r_waterwarp->set_material(m);
    }
    r_waterwarp->set_visible(false);
    r_hudlayer->add_child(r_waterwarp);
    r_hud = memnew(Node2D);
    r_hudlayer->add_child(r_hud);
}

static Transform3D RootXform() { return r_root ? r_root->get_global_transform() : Q2RootLocal(); }

static Basis Q2AnglesBasis(const vec3_t angles) {
    vec3_t f, r, u;
    AngleVectors(angles, f, r, u);
    // local x = forward, y = left, z = up (columns)
    return Basis(Vector3(f[0], f[1], f[2]), Vector3(-r[0], -r[1], -r[2]), Vector3(u[0], u[1], u[2]));
}

// ---------------------------------------------------------------------------
// registration

void R_BeginRegistration(const char *mapname) {
    if (!palette_loaded) {
        R_InitPalette();
        palette_loaded = true;
    }
    for (auto &kv : r_instances) RS()->free_rid(kv.second.inst);
    r_instances.clear();
    r_alias_materials.clear();
    for (size_t i = 1; i < r_models_list.size(); i++) delete r_models_list[i];
    r_models_list.assign(1, nullptr);
    r_model_handles.clear();

    auto bsp = BSP_Load(mapname);
    if (!bsp) Com_Error(ERR_DROP, "R_BeginRegistration: couldn't load %s", mapname);
    R_BuildBsp(bsp);
    if (r_world) {
        r_world->set_mesh(R_BrushModelMesh(0));
        r_world->set_visible(true);
    }
    r_conchars = R_FindImage("pics/conchars.pcx", it_pic);
}

int R_RegisterModel(const char *name) {
    if (!name || !name[0]) return 0;
    std::string n = name;
    auto it = r_model_handles.find(n);
    if (it != r_model_handles.end()) return it->second;
    model_t *mod = nullptr;
    if (n[0] == '*') {
        mod = new model_t;
        mod->type = model_t::mod_brush;
        mod->name = n;
        mod->inline_index = atoi(name + 1);
    } else {
        std::vector<uint8_t> buf;
        if (FS_LoadFile(name, buf)) {
            if (buf.size() >= 4 && !memcmp(buf.data(), "IDP2", 4)) mod = R_LoadAliasModel(n, buf);
            else if (buf.size() >= 4 && !memcmp(buf.data(), "IDS2", 4)) mod = R_LoadSpriteModel(n, buf);
        }
    }
    int h = 0;
    if (mod) {
        r_models_list.push_back(mod);
        h = (int)r_models_list.size() - 1;
    }
    r_model_handles[n] = h;
    return h;
}

model_t *R_ModelForHandle(int h) { return (h > 0 && h < (int)r_models_list.size()) ? r_models_list[h] : nullptr; }

int R_RegisterSkin(const char *name) {
    image_t *img = R_FindImage(name, it_skin);
    if (!img) return 0;
    std::string key = std::string("skin:") + name;
    auto it = r_pic_handles.find(key);
    if (it != r_pic_handles.end()) return it->second;
    r_pics.push_back(img);
    int h = (int)r_pics.size() - 1;
    r_pic_handles[key] = h;
    return h;
}

int R_RegisterPic(const char *name) {
    if (!name || !name[0]) return 0;
    std::string path = name;
    if (path[0] == '/' || path[0] == '\\') path = path.substr(1);
    else if (path.find('/') == std::string::npos) path = "pics/" + path + ".pcx";
    auto it = r_pic_handles.find(path);
    if (it != r_pic_handles.end()) return it->second;
    if (!palette_loaded) {
        R_InitPalette();
        palette_loaded = true;
    }
    image_t *img = R_FindImage(path, it_pic);
    int h = 0;
    if (img) {
        r_pics.push_back(img);
        h = (int)r_pics.size() - 1;
    }
    r_pic_handles[path] = h;
    return h;
}

extern void R_SetSkyTextures(Ref<Texture2D> tex[6], float rotate, bool autorotate, const vec3_t axis);

void R_SetSky(const char *name, float rotate, bool autorotate, const vec3_t axis) {
    static const char *suf[6] = {"rt", "bk", "lf", "ft", "up", "dn"};
    for (int i = 0; i < 6; i++) {
        image_t *img = name && name[0] ? R_FindImage(va("env/%s%s.pcx", name, suf[i]), it_sky) : nullptr;
        r_sky_tex[i] = img ? (Ref<Texture2D>)img->tex : (Ref<Texture2D>)R_WhiteTexture();
    }
    if (Cvar_VariableValue("developer") != 0)
        Com_Printf("sky \"%s\" rotate %g auto %d axis %g %g %g\n", name, rotate, autorotate, axis[0], axis[1], axis[2]);
    r_sky_rotate = rotate;
    VectorCopy(axis, r_sky_axis);
    R_SetSkyTextures(r_sky_tex, rotate, autorotate, axis);
}

void R_EndRegistration() {}

void R_ClearWorld() {
    for (auto &kv : r_instances) RS()->free_rid(kv.second.inst);
    r_instances.clear();
    R_ViewAlive();
    if (r_world) r_world->set_mesh(Ref<Mesh>());
    for (auto l : r_lights) l->set_visible(false);
    if (r_part && r_part->inst.is_valid()) RS()->instance_set_visible(r_part->inst, false);
    R_FreeBsp();
}

void R_Shutdown() {
    R_ClearWorld();
    r_alias_materials.clear();
    for (size_t i = 1; i < r_models_list.size(); i++) delete r_models_list[i];
    r_models_list.assign(1, nullptr);
    r_model_handles.clear();
    if (r_part) {
        if (r_part->inst.is_valid()) RS()->free_rid(r_part->inst);
        if (r_part->mm.is_valid()) RS()->free_rid(r_part->mm);
        delete r_part;
        r_part = nullptr;
    }
    r_particle_quad.unref();
    r_particle_mat.unref();
    r_sprite_quad.unref();
    r_beam_mesh.unref();
    r_flare_quad.unref();
    r_beam_mat.unref();
    r_flare_mat.unref();
    r_beam_lights.clear();
    for (auto &t : r_sky_tex) t.unref();
    r_pics.assign(1, nullptr);
    r_pic_handles.clear();
    R_FreeImages();
    palette_loaded = false;
}

// ---------------------------------------------------------------------------
// entities

static Ref<ShaderMaterial> AliasMaterial(model_t *mod, image_t *skin, int variant) {
    std::string key = mod->name + "|" + (skin ? skin->name : "") + "|" + std::to_string(variant);
    auto it = r_alias_materials.find(key);
    if (it != r_alias_materials.end()) return it->second;
    static const char *shaders[] = {"q2_alias", "q2_alias_trans", "q2_alias_shell", "q2_sprite"};
    Ref<ShaderMaterial> m;
    m.instantiate();
    m->set_shader(R_LoadShader(shaders[variant]));
    if (variant != 3) {
        m->set_shader_parameter("vat_pos", mod->vat_pos);
        m->set_shader_parameter("vat_nrm", mod->vat_nrm);
        m->set_shader_parameter("numframes", mod->numframes);
    }
    m->set_shader_parameter("skin", skin ? (Ref<Texture2D>)skin->tex : (Ref<Texture2D>)R_WhiteTexture());
    r_alias_materials[key] = m;
    return m;
}

static r_instance_t &GetInstance(int key) {
    r_instance_t &ri = r_instances[key];
    if (!ri.inst.is_valid()) {
        ri.inst = RS()->instance_create();
        RS()->instance_set_scenario(ri.inst, r_view->get_world_3d()->get_scenario());
        RS()->instance_geometry_set_cast_shadows_setting(ri.inst, RenderingServer::SHADOW_CASTING_SETTING_OFF);
    }
    ri.used = true;
    return ri;
}

static void SetBase(r_instance_t &ri, int model, RID mesh) {
    if (ri.model != model) {
        RS()->instance_set_base(ri.inst, mesh);
        ri.model = model;
        ri.material = RID();
    }
}

// ---- lasers (RF_BEAM): origin -> oldorigin, frame = diameter, skinnum = palette colour
enum { MODEL_BEAM = -100, MODEL_FLARE = -101 };

static void AddBeamFlare(int key, const vec3_t org, float size, const Color &col, float spin, const Transform3D &root) {
    if (r_flare_quad.is_null()) {
        r_flare_quad.instantiate();
        r_flare_quad->set_size(Vector2(1, 1));
        r_flare_mat.instantiate();
        r_flare_mat->set_shader(R_LoadShader("q2_beamflare"));
    }
    r_instance_t &ri = GetInstance(key);
    RS()->instance_set_visible(ri.inst, true);
    SetBase(ri, MODEL_FLARE, r_flare_quad->get_rid());
    if (ri.material != r_flare_mat->get_rid()) {
        RS()->instance_geometry_set_material_override(ri.inst, r_flare_mat->get_rid());
        ri.material = r_flare_mat->get_rid();
    }
    RS()->instance_geometry_set_shader_parameter(ri.inst, "flare_size", size);
    RS()->instance_geometry_set_shader_parameter(ri.inst, "beam_color", col);
    RS()->instance_geometry_set_shader_parameter(ri.inst, "spin", spin);
    RS()->instance_set_transform(ri.inst, root * Transform3D(Basis(), Vector3(org[0], org[1], org[2])));
    RS()->instance_set_custom_aabb(ri.inst, AABB(Vector3(-256, -256, -256), Vector3(512, 512, 512)));
}

static void AddBeam(const r_entity_t &e, const Transform3D &root) {
    if (r_beam_mesh.is_null()) {
        // a unit strip; the shader places it (UV.x along the beam, UV.y across)
        PackedVector3Array v;
        PackedVector2Array uv;
        PackedInt32Array idx;
        v.push_back(Vector3(0, 0, 0)); uv.push_back(Vector2(0, 0));
        v.push_back(Vector3(1, 0, 0)); uv.push_back(Vector2(1, 0));
        v.push_back(Vector3(0, 1, 0)); uv.push_back(Vector2(0, 1));
        v.push_back(Vector3(1, 1, 0)); uv.push_back(Vector2(1, 1));
        idx.push_back(0); idx.push_back(1); idx.push_back(2);
        idx.push_back(2); idx.push_back(1); idx.push_back(3);
        Array arrays;
        arrays.resize(Mesh::ARRAY_MAX);
        arrays[Mesh::ARRAY_VERTEX] = v;
        arrays[Mesh::ARRAY_TEX_UV] = uv;
        arrays[Mesh::ARRAY_INDEX] = idx;
        r_beam_mesh.instantiate();
        r_beam_mesh->add_surface_from_arrays(Mesh::PRIMITIVE_TRIANGLES, arrays);
        r_beam_mat.instantiate();
        r_beam_mat->set_shader(R_LoadShader("q2_beam"));
    }
    uint32_t c = d_8to24table[e.skinnum & 0xff];
    Color col((c & 0xff) / 255.0f, ((c >> 8) & 0xff) / 255.0f, ((c >> 16) & 0xff) / 255.0f, 1.0f);
    float width = e.frame > 0 ? (float)e.frame : 4.0f;

    r_instance_t &ri = GetInstance(e.key);
    ri.last = e;
    RS()->instance_set_visible(ri.inst, true);
    SetBase(ri, MODEL_BEAM, r_beam_mesh->get_rid());
    if (ri.material != r_beam_mat->get_rid()) {
        RS()->instance_geometry_set_material_override(ri.inst, r_beam_mat->get_rid());
        ri.material = r_beam_mat->get_rid();
    }
    RS()->instance_geometry_set_shader_parameter(ri.inst, "beam_start", Vector3(e.origin[0], e.origin[1], e.origin[2]));
    RS()->instance_geometry_set_shader_parameter(ri.inst, "beam_end", Vector3(e.oldorigin[0], e.oldorigin[1], e.oldorigin[2]));
    RS()->instance_geometry_set_shader_parameter(ri.inst, "beam_width", width);
    RS()->instance_geometry_set_shader_parameter(ri.inst, "beam_color", col);
    RS()->instance_set_transform(ri.inst, root);
    // the strip is placed in the shader: give it bounds covering the whole beam
    Vector3 lo, hi;
    for (int i = 0; i < 3; i++) {
        float pad = width * 4 + 8;
        lo[i] = fminf(e.origin[i], e.oldorigin[i]) - pad;
        hi[i] = fmaxf(e.origin[i], e.oldorigin[i]) + pad;
    }
    RS()->instance_set_custom_aabb(ri.inst, AABB(lo, hi - lo));

    // glow where it hits, a smaller one at the emitter
    AddBeamFlare(e.key + 5, e.oldorigin, width * 7 + 10, col, 1.0f + (e.key & 7) * 0.13f, root);
    AddBeamFlare(e.key + 6, e.origin, width * 4 + 6, col, -0.7f, root);
    r_beam_lights.push_back({{e.oldorigin[0], e.oldorigin[1], e.oldorigin[2]}, {col.r, col.g, col.b}, 60 + width * 6});
}

static void AddEntity(const r_entity_t &e, const Transform3D &root) {
    if (e.flags & RF_BEAM) {
        AddBeam(e, root);
        return;
    }
    model_t *mod = R_ModelForHandle(e.model);
    if (!mod) return;
    r_instance_t &ri = GetInstance(e.key);
    ri.last = e;
    RS()->instance_set_visible(ri.inst, true);

    if (mod->type == model_t::mod_brush) {
        Ref<ArrayMesh> mesh = R_BrushModelMesh(mod->inline_index);
        if (mesh.is_null()) {
            RS()->instance_set_visible(ri.inst, false);
            return;
        }
        SetBase(ri, e.model, mesh->get_rid());
        vec3_t a = {-e.angles[0], e.angles[1], e.angles[2]};
        Transform3D t(Q2AnglesBasis(a), Vector3(e.origin[0], e.origin[1], e.origin[2]));
        RS()->instance_set_transform(ri.inst, root * t);
        return;
    }

    if (mod->type == model_t::mod_sprite) {
        if (r_sprite_quad.is_null()) {
            r_sprite_quad.instantiate();
            r_sprite_quad->set_size(Vector2(1, 1));
        }
        SetBase(ri, e.model, r_sprite_quad->get_rid());
        int f = mod->numframes ? ((e.frame % mod->numframes) + mod->numframes) % mod->numframes : 0;
        const model_t::sprframe_t &fr = mod->sprframes[f];
        Ref<ShaderMaterial> m = AliasMaterial(mod, fr.image, 3);
        if (ri.material != m->get_rid()) {
            RS()->instance_geometry_set_material_override(ri.inst, m->get_rid());
            ri.material = m->get_rid();
        }
        RS()->instance_geometry_set_shader_parameter(ri.inst, "sprite_size", Vector2((float)fr.w, (float)fr.h));
        RS()->instance_geometry_set_shader_parameter(ri.inst, "sprite_origin", Vector2((float)fr.ox, (float)fr.oy));
        RS()->instance_geometry_set_shader_parameter(ri.inst, "alpha", (e.flags & RF_TRANSLUCENT) ? e.alpha : 1.0f);
        Transform3D t(Basis(), Vector3(e.origin[0], e.origin[1], e.origin[2]));
        RS()->instance_set_transform(ri.inst, root * t);
        RS()->instance_set_custom_aabb(ri.inst, AABB(Vector3(-128, -128, -128), Vector3(256, 256, 256)));
        return;
    }

    // alias
    SetBase(ri, e.model, mod->mesh->get_rid());
    image_t *skin = nullptr;
    if (e.skin > 0 && e.skin < (int)r_pics.size()) skin = r_pics[e.skin];
    else if (!mod->skins.empty()) skin = mod->skins[(e.skinnum >= 0 && e.skinnum < (int)mod->skins.size()) ? e.skinnum : 0];
    int variant = 0;
    if (e.flags & (RF_SHELL_RED | RF_SHELL_GREEN | RF_SHELL_BLUE)) variant = 2;
    else if (e.flags & RF_TRANSLUCENT) variant = 1;
    Ref<ShaderMaterial> m = AliasMaterial(mod, skin, variant);
    if (ri.material != m->get_rid()) {
        RS()->instance_geometry_set_material_override(ri.inst, m->get_rid());
        ri.material = m->get_rid();
    }

    int frame = e.frame, oldframe = e.oldframe;
    if (frame < 0 || frame >= mod->numframes) frame = 0;
    if (oldframe < 0 || oldframe >= mod->numframes) oldframe = 0;

    // lighting
    vec3_t light;
    if (e.flags & RF_FULLBRIGHT || r_fullbright->integer) {
        VectorSet(light, 1, 1, 1);
    } else {
        R_LightPoint(e.origin, light);
        if (e.flags & RF_MINLIGHT) {
            float mx = fmaxf(light[0], fmaxf(light[1], light[2]));
            if (mx < 0.1f) VectorSet(light, 0.1f, 0.1f, 0.1f);
        }
        if (e.flags & RF_GLOW) {
            float scale = 0.1f * sinf((float)Sys_Milliseconds() * 0.007f);
            for (int i = 0; i < 3; i++) light[i] = std::max(light[i] * 0.8f, light[i] + scale);
        }
    }
    Color shell(0, 0, 0);
    if (e.flags & RF_SHELL_RED) shell.r = 1;
    if (e.flags & RF_SHELL_GREEN) shell.g = 1;
    if (e.flags & RF_SHELL_BLUE) shell.b = 1;

    RS()->instance_geometry_set_shader_parameter(ri.inst, "frame", (float)frame);
    RS()->instance_geometry_set_shader_parameter(ri.inst, "oldframe", (float)oldframe);
    RS()->instance_geometry_set_shader_parameter(ri.inst, "backlerp", e.backlerp);
    RS()->instance_geometry_set_shader_parameter(ri.inst, "light", Color(light[0], light[1], light[2]));
    RS()->instance_geometry_set_shader_parameter(ri.inst, "alpha", e.alpha);
    RS()->instance_geometry_set_shader_parameter(ri.inst, "shell_color", shell);
    RS()->instance_geometry_set_shader_parameter(ri.inst, "depthhack", (e.flags & RF_DEPTHHACK) ? 1.0f : 0.0f);

    Transform3D t(Q2AnglesBasis(e.angles), Vector3(e.origin[0], e.origin[1], e.origin[2]));
    if ((e.flags & RF_WEAPONMODEL) && Cvar_VariableValue("hand") == 1) t.basis.scale(Vector3(1, -1, 1));
    RS()->instance_set_transform(ri.inst, root * t);
}

static void UpdateParticles(const refdef_t &fd, const Transform3D &root) {
    if (!r_part) r_part = new r_particles_t;
    if (!r_part->mm.is_valid()) {
        r_particle_quad.instantiate();
        r_particle_quad->set_size(Vector2(1, 1));
        r_particle_mat.instantiate();
        r_particle_mat->set_shader(R_LoadShader("q2_particle"));
        r_particle_quad->surface_set_material(0, r_particle_mat);
        r_part->mm = RS()->multimesh_create();
        RS()->multimesh_set_mesh(r_part->mm, r_particle_quad->get_rid());
        r_part->inst = RS()->instance_create();
        RS()->instance_set_base(r_part->inst, r_part->mm);
        RS()->instance_set_scenario(r_part->inst, r_view->get_world_3d()->get_scenario());
        RS()->instance_geometry_set_cast_shadows_setting(r_part->inst, RenderingServer::SHADOW_CASTING_SETTING_OFF);
        RS()->instance_set_custom_aabb(r_part->inst, AABB(Vector3(-1e5, -1e5, -1e5), Vector3(2e5, 2e5, 2e5)));
    }
    static int allocated = 0;
    int n = (int)fd.particles.size();
    int want = n > 256 ? n : 256;
    if (want > allocated) {
        allocated = want * 2;
        RS()->multimesh_allocate_data(r_part->mm, allocated, RenderingServer::MULTIMESH_TRANSFORM_3D, true);
    }
    RS()->multimesh_set_visible_instances(r_part->mm, n);
    if (n) {
        PackedFloat32Array buf;
        buf.resize((size_t)allocated * 16);
        float *b = buf.ptrw();
        float sz = r_particle_size->value;
        for (int i = 0; i < n; i++) {
            const r_particle_t &p = fd.particles[i];
            float *o = b + i * 16;
            o[0] = sz; o[1] = 0; o[2] = 0; o[3] = p.origin[0];
            o[4] = 0; o[5] = sz; o[6] = 0; o[7] = p.origin[1];
            o[8] = 0; o[9] = 0; o[10] = sz; o[11] = p.origin[2];
            uint32_t c = d_8to24table[p.color & 0xff];
            o[12] = (c & 0xff) / 255.0f;
            o[13] = ((c >> 8) & 0xff) / 255.0f;
            o[14] = ((c >> 16) & 0xff) / 255.0f;
            o[15] = p.alpha;
        }
        RS()->multimesh_set_buffer(r_part->mm, buf);
    }
    RS()->instance_set_transform(r_part->inst, root);
    RS()->instance_set_visible(r_part->inst, n > 0);
}

static void UpdateDLights(const refdef_t &fd_in, const Transform3D &root) {
    std::vector<r_dlight_t> lights = fd_in.dlights;
    lights.insert(lights.end(), r_beam_lights.begin(), r_beam_lights.end());
    r_beam_lights.clear();
    size_t n = std::min<size_t>(lights.size(), 32);
    while (r_lights.size() < n) {
        OmniLight3D *l = memnew(OmniLight3D);
        l->set_shadow(false);
        l->set_param(Light3D::PARAM_SPECULAR, 0);
        l->set_param(Light3D::PARAM_ATTENUATION, 1.0f);
        r_view->add_child(l);
        r_lights.push_back(l);
    }
    for (size_t i = 0; i < r_lights.size(); i++) {
        OmniLight3D *l = r_lights[i];
        if (i >= n) {
            l->set_visible(false);
            continue;
        }
        const r_dlight_t &d = lights[i];
        l->set_visible(true);
        l->set_position(root.xform(Vector3(d.origin[0], d.origin[1], d.origin[2])) - r_view->get_global_position());
        l->set_param(Light3D::PARAM_RANGE, d.intensity / Q2_UNITS_PER_METER);
        l->set_param(Light3D::PARAM_ENERGY, r_dlight_energy->value);
        l->set_color(Color(d.color[0], d.color[1], d.color[2]));
    }
}

void R_RenderFrame(const refdef_t &fd) {
    stat_ents = (int)fd.entities.size();
    stat_parts = (int)fd.particles.size();
    stat_lights = (int)fd.dlights.size();
    if (!R_ViewAlive() || !r_camera) return;
    Transform3D root = RootXform();

    // camera
    vec3_t f, r, u;
    AngleVectors(fd.viewangles, f, r, u);
    // camera axes in Quake space (columns): +X right, +Y up, -Z forward
    Basis qb(Vector3(r[0], r[1], r[2]), Vector3(u[0], u[1], u[2]), Vector3(-f[0], -f[1], -f[2]));
    Basis rb = root.basis.orthonormalized();
    Transform3D cam(rb * qb, root.xform(Vector3(fd.vieworg[0], fd.vieworg[1], fd.vieworg[2])));
    r_camera->set_global_transform(cam);
    // fov_x is defined for 4:3; keep vertical fov constant (hor+)
    float fovx = fd.fov_x > 1 ? fd.fov_x : 90;
    float fovy = 2.0f * atanf(tanf(fovx * (float)M_PI / 360.0f) * 0.75f) * 180.0f / (float)M_PI;
    r_camera->set_fov(fovy);

    R_UpdateLightstyles(fd.lightstyles);
    R_SetSkyMaterialParams(fd.vieworg, fd.time);
    {
        // fog globals (see q2_common.gdshaderinc); q2repro sends density / 64
        RenderingServer *rs = RS();
        bool on = r_fog->integer > 0;
        rs->global_shader_parameter_set("q2_fog", Vector4(fd.fog_color[0], fd.fog_color[1], fd.fog_color[2], on ? fd.fog_density / 64.0f : 0.0f));
        rs->global_shader_parameter_set("q2_fog_sky", on ? fd.fog_sky_factor : 0.0f);
        rs->global_shader_parameter_set("q2_hfog_start", Vector4(fd.hfog_start[0], fd.hfog_start[1], fd.hfog_start[2], fd.hfog_start[3]));
        rs->global_shader_parameter_set("q2_hfog_end", Vector4(fd.hfog_end[0], fd.hfog_end[1], fd.hfog_end[2], fd.hfog_end[3]));
        rs->global_shader_parameter_set("q2_hfog", on ? Vector2(fd.hfog_density, fd.hfog_falloff) : Vector2());
        rs->global_shader_parameter_set("q2_vieworg", Vector3(fd.vieworg[0], fd.vieworg[1], fd.vieworg[2]));
        rs->global_shader_parameter_set("q2_from_world", Projection(root.affine_inverse()));
    }
    if (r_world) r_world->set_visible(r_drawworld->integer && !(fd.rdflags & RDF_NOWORLDMODEL));
    if (r_waterwarp) {
        if (!r_waterwarp_cv) r_waterwarp_cv = Cvar_Get("r_waterwarp", "1", CVAR_ARCHIVE);
        bool on = (fd.rdflags & RDF_UNDERWATER) && r_waterwarp_cv->integer;
        r_waterwarp->set_visible(on);
        if (on) ((ShaderMaterial *)r_waterwarp->get_material().ptr())->set_shader_parameter("time", fd.time);
    }

    for (auto &kv : r_instances) kv.second.used = false;
    if (r_drawentities->integer)
        for (auto &e : fd.entities) AddEntity(e, root);
    for (auto it = r_instances.begin(); it != r_instances.end();) {
        if (!it->second.used) {
            RS()->free_rid(it->second.inst);
            it = r_instances.erase(it);
        } else {
            ++it;
        }
    }
    UpdateParticles(fd, root);
    UpdateDLights(fd, root);
}

// ---------------------------------------------------------------------------
// 2D

static float hud_scale = 1;
static Vector2 hud_size(640, 480);

void R_BeginFrame2D() {
    if (!R_ViewAlive() || !r_hud) return;
    RS()->canvas_item_clear(r_hud->get_canvas_item());
    Vector2 vs = r_hud->get_viewport()->get_visible_rect().size;
    float s = r_hudscale->value;
    if (s <= 0) s = std::max(1.0f, floorf(vs.y / 400.0f));
    hud_scale = s;
    hud_size = vs / s;
    r_hud->set_scale(Vector2(s, s));
}

void R_GetScreenSize(int *w, int *h) {
    *w = (int)hud_size.x;
    *h = (int)hud_size.y;
}

void R_GetPicSize(int pic, int *w, int *h) {
    image_t *img = (pic > 0 && pic < (int)r_pics.size()) ? r_pics[pic] : nullptr;
    *w = img ? img->width : 0;
    *h = img ? img->height : 0;
}

void R_DrawStretchPic(int x, int y, int w, int h, int pic, float alpha) {
    if (!r_hud) return;
    image_t *img = (pic > 0 && pic < (int)r_pics.size()) ? r_pics[pic] : nullptr;
    if (!img) return;
    RS()->canvas_item_add_texture_rect(r_hud->get_canvas_item(), Rect2((float)x, (float)y, (float)w, (float)h), img->tex->get_rid(),
                                       false, Color(1, 1, 1, alpha));
}

void R_DrawStretchRotatePic(float x, float y, float w, float h, const float color[4], float angle, float pivot_x, float pivot_y, int pic) {
    if (!r_hud) return;
    image_t *img = (pic > 0 && pic < (int)r_pics.size()) ? r_pics[pic] : nullptr;
    if (!img) return;
    RID ci = r_hud->get_canvas_item();
    RS()->canvas_item_add_set_transform(ci, Transform2D(angle, Vector2(x, y)));
    RS()->canvas_item_add_texture_rect(ci, Rect2(-w / 2 + pivot_x, -h / 2 + pivot_y, w, h), img->tex->get_rid(), false,
                                       Color(color[0], color[1], color[2], color[3]));
    RS()->canvas_item_add_set_transform(ci, Transform2D());
}

void R_DrawPic(int x, int y, int pic, float alpha) {
    int w, h;
    R_GetPicSize(pic, &w, &h);
    R_DrawStretchPic(x, y, w, h, pic, alpha);
}

void R_DrawChar(int x, int y, int ch, float alpha) {
    if (!r_hud || !r_conchars) return;
    ch &= 255;
    if ((ch & 127) == 32) return;
    float cw = r_conchars->tex->get_width() / 16.0f, chh = r_conchars->tex->get_height() / 16.0f;
    Rect2 src((ch & 15) * cw, (ch >> 4) * chh, cw, chh);
    RS()->canvas_item_add_texture_rect_region(r_hud->get_canvas_item(), Rect2((float)x, (float)y, 8, 8), r_conchars->tex->get_rid(), src,
                                              Color(1, 1, 1, alpha));
}

void R_DrawCharEx(float x, float y, float size, int ch, const float c[4]) {
    if (!r_hud || !r_conchars) return;
    ch &= 255;
    if ((ch & 127) == 32) return;
    float cw = r_conchars->tex->get_width() / 16.0f, chh = r_conchars->tex->get_height() / 16.0f;
    Rect2 src((ch & 15) * cw, (ch >> 4) * chh, cw, chh);
    RS()->canvas_item_add_texture_rect_region(r_hud->get_canvas_item(), Rect2(x, y, size, size), r_conchars->tex->get_rid(), src,
                                              Color(c[0], c[1], c[2], c[3]));
}

void R_DrawVignette(float frac, const float c[4]) {
    if (!r_hud) return;
    int w = 0, h = 0;
    R_GetScreenSize(&w, &h);
    float d = std::min(w, h) * frac;
    Vector2 o[4] = {{0, 0}, {(float)w, 0}, {(float)w, (float)h}, {0, (float)h}};
    Vector2 in[4] = {{d, d}, {w - d, d}, {w - d, h - d}, {d, h - d}};
    Color outer(c[0], c[1], c[2], c[3]), inner(c[0], c[1], c[2], 0);
    for (int i = 0; i < 4; i++) {  // one trapezoid per edge
        int j = (i + 1) & 3;
        PackedVector2Array pts;
        pts.push_back(o[i]);
        pts.push_back(o[j]);
        pts.push_back(in[j]);
        pts.push_back(in[i]);
        PackedColorArray cols;
        cols.push_back(outer);
        cols.push_back(outer);
        cols.push_back(inner);
        cols.push_back(inner);
        RS()->canvas_item_add_polygon(r_hud->get_canvas_item(), pts, cols);
    }
}

void R_DrawString(int x, int y, const char *s, bool alt) {
    for (; *s; s++, x += 8) R_DrawChar(x, y, (unsigned char)*s | (alt ? 128 : 0));
}

void R_DrawFill(int x, int y, int w, int h, float r, float g, float b, float a) {
    if (!r_hud) return;
    RS()->canvas_item_add_rect(r_hud->get_canvas_item(), Rect2((float)x, (float)y, (float)w, (float)h), Color(r, g, b, a));
}
