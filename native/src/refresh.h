#pragma once
#include "q2/q2types.h"
#include <vector>
#include <string>

namespace godot { class Node3D; }

struct r_entity_t {
    int model = 0;        // handle from R_RegisterModel
    vec3_t origin{}, oldorigin{};
    vec3_t angles{};
    int frame = 0, oldframe = 0;
    float backlerp = 0;   // 0 = current frame, 1 = old frame
    int skinnum = 0;
    int skin = 0;         // image handle (0 = model default / skinnum)
    int flags = 0;        // RF_*
    float alpha = 1;
    int key = 0;          // stable id for instance reuse (entity number etc.)
};

struct r_dlight_t {
    vec3_t origin;
    vec3_t color;
    float intensity;
};

struct r_particle_t {
    vec3_t origin;
    int color;   // palette index
    float alpha;
};

struct refdef_t {
    vec3_t vieworg{}, viewangles{};
    float fov_x = 90;
    float time = 0;
    int rdflags = 0;
    float blend[4]{};
    // rerelease fog (q2repro refdef fog/heightfog); densities of 0 = off
    float fog_color[3]{}, fog_density = 0, fog_sky_factor = 0;
    float hfog_start[4]{}, hfog_end[4]{};  // rgb + dist
    float hfog_density = 0, hfog_falloff = 0;
    float lightstyles[MAX_LIGHTSTYLES]{};
    std::vector<r_entity_t> entities;
    std::vector<r_dlight_t> dlights;
    std::vector<r_particle_t> particles;
};

void R_Init();
void R_Shutdown();
void R_SetView(godot::Node3D *view);
void R_BeginRegistration(const char *mapname);
int R_RegisterModel(const char *name);
int R_RegisterSkin(const char *name);
int R_RegisterPic(const char *name);  // "pics/" relative name, or path with ext
void R_SetSky(const char *name, float rotate, bool autorotate, const vec3_t axis);
void R_EndRegistration();
void R_ClearWorld();
void R_RenderFrame(const refdef_t &fd);
void R_LightPoint(const vec3_t p, vec3_t color);

// 2D (virtual 320x240-ish coordinates scaled by r_hudscale)
void R_BeginFrame2D();
void R_DrawPic(int x, int y, int pic, float alpha = 1);
void R_DrawStretchPic(int x, int y, int w, int h, int pic, float alpha = 1);
// q2repro R_DrawStretchRotatePic: w x h centred on (x, y) + pivot, rotated by angle (radians) about (x, y); rgba 0..1
void R_DrawStretchRotatePic(float x, float y, float w, float h, const float color[4], float angle, float pivot_x, float pivot_y, int pic);
void R_DrawChar(int x, int y, int ch, float alpha = 1);
void R_DrawCharEx(float x, float y, float size, int ch, const float color[4]);
// screen-edge fade: color at the edges to transparent frac*min(w,h) in (q2repro GL_DrawVignette)
void R_DrawVignette(float frac, const float color[4]);
void R_DrawString(int x, int y, const char *s, bool alt = false);
void R_DrawFill(int x, int y, int w, int h, float r, float g, float b, float a);
void R_GetPicSize(int pic, int *w, int *h);
void R_GetScreenSize(int *w, int *h);  // virtual 2D size
