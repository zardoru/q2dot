#pragma once
#include "refresh.h"
#include "bsp.h"

#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/classes/image_texture.hpp>
#include <godot_cpp/classes/array_mesh.hpp>
#include <godot_cpp/classes/shader.hpp>
#include <godot_cpp/classes/shader_material.hpp>
#include <memory>
#include <string>
#include <vector>

// Quake-space root: everything 3D lives under a node whose transform maps
// Quake coordinates (X fwd, Y left, Z up, inches) to Godot (Y up, metres-ish).
#define Q2_UNITS_PER_METER 32.0f
godot::Node3D *R_GetWorldRoot();

// ---- images
struct image_t {
    std::string name;
    int width = 0, height = 0;   // in Quake texels (for UV math)
    godot::Ref<godot::ImageTexture> tex;
    bool has_alpha = false;
};
extern uint32_t d_8to24table[256];  // RGBA (little endian: R in low byte)
void R_InitPalette();
image_t *R_FindImage(const std::string &name, int type);  // type: 0 wall, 1 skin, 2 pic, 3 sky
enum { it_wall, it_skin, it_pic, it_sky };
void R_FreeImages();
godot::Ref<godot::ImageTexture> R_WhiteTexture();

// ---- shaders
godot::Ref<godot::Shader> R_LoadShader(const char *name);  // res://shaders/<name>.gdshader

// ---- world / brush models
struct bsp_render_t;
struct brushmodel_t {
    godot::Ref<godot::ArrayMesh> mesh;
};
bool R_BuildBsp(const std::shared_ptr<BspFile> &bsp);
void R_FreeBsp();
godot::Ref<godot::ArrayMesh> R_BrushModelMesh(int inline_index);
void R_UpdateLightstyles(const float *styles);
void R_SetSkyMaterialParams(const vec3_t vieworg, float time);
godot::Ref<godot::ShaderMaterial> R_WorldMaterial(const char *texture, int flags);  // for debugging

// ---- alias / sprite models
struct model_t {
    enum { mod_bad, mod_brush, mod_alias, mod_sprite } type = mod_bad;
    std::string name;
    int inline_index = 0;  // brush
    // alias
    godot::Ref<godot::ArrayMesh> mesh;
    godot::Ref<godot::ImageTexture> vat_pos, vat_nrm;
    int numframes = 0, numverts = 0;
    std::vector<image_t *> skins;
    vec3_t mins{}, maxs{};
    // sprite
    struct sprframe_t {
        int w, h, ox, oy;
        image_t *image;
    };
    std::vector<sprframe_t> sprframes;
};
model_t *R_ModelForHandle(int h);
model_t *R_LoadAliasModel(const std::string &name, const std::vector<uint8_t> &buf);
model_t *R_LoadSpriteModel(const std::string &name, const std::vector<uint8_t> &buf);

// helpers
static inline float srgb_to_lin(float c) { return c <= 0.04045f ? c / 12.92f : powf((c + 0.055f) / 1.055f, 2.4f); }
