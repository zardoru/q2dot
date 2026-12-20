// BSP -> one ArrayMesh per model (world + inline), lightmap atlas with up to
// four lightstyle layers, materials per texture, and R_LightPoint.
#include "r_local.h"
#include "common.h"

#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/mesh.hpp>
#include <map>
#include <algorithm>

using namespace godot;

struct rface_t {
    int texturemins[2] = {0, 0};
    int extents[2] = {0, 0};
    int smax = 0, tmax = 0;
    int lm_x = -1, lm_y = -1;  // atlas position (of the padded block's interior)
    bool lightmapped = false;
};

static std::shared_ptr<BspFile> r_bsp;
static std::vector<rface_t> r_faces;
static std::vector<Ref<ArrayMesh>> r_models;
static Ref<ImageTexture> lm_tex[4];
static Ref<ImageTexture> style_tex;
static Ref<Image> style_img;
static std::map<std::string, Ref<ShaderMaterial>> r_materials;
static std::vector<Ref<ShaderMaterial>> r_sky_materials;
static float r_styles[MAX_LIGHTSTYLES];
static int lm_w, lm_h;

static cvar_t *gl_modulate, *r_overbright, *r_lightgrid;
static bool R_LightGridPoint(const BspFile &bsp, const vec3_t start, vec3_t color);

static void CalcSurfaceExtents(const BspFile &bsp, const bsp_face_t &f, rface_t &rf) {
    float mins[2] = {999999, 999999}, maxs[2] = {-99999, -99999};
    const bsp_texinfo_t &tex = bsp.texinfo[f.texinfo];
    for (int i = 0; i < f.numedges; i++) {
        int e = bsp.surfedges[f.firstedge + i];
        int vi = e >= 0 ? bsp.edges[e * 2] : bsp.edges[(-e) * 2 + 1];
        const float *v = &bsp.vertexes[vi * 3];
        for (int j = 0; j < 2; j++) {
            float val = v[0] * tex.vecs[j][0] + v[1] * tex.vecs[j][1] + v[2] * tex.vecs[j][2] + tex.vecs[j][3];
            mins[j] = std::min(mins[j], val);
            maxs[j] = std::max(maxs[j], val);
        }
    }
    for (int i = 0; i < 2; i++) {
        int bmins = (int)floorf(mins[i] / 16);
        int bmaxs = (int)ceilf(maxs[i] / 16);
        rf.texturemins[i] = bmins * 16;
        rf.extents[i] = (bmaxs - bmins) * 16;
    }
    rf.smax = (rf.extents[0] >> 4) + 1;
    rf.tmax = (rf.extents[1] >> 4) + 1;
    if (f.decoupled) {
        rf.smax = f.lm_w;
        rf.tmax = f.lm_h;
    }
}

// lightmap texel coordinates of a point on a face (classic: 16 units/texel)
static void FaceLightmapST(const bsp_face_t &f, const rface_t &rf, const bsp_texinfo_t &ti, const float *v, float &u, float &w) {
    if (f.decoupled) {
        u = v[0] * f.lm_vecs[0][0] + v[1] * f.lm_vecs[0][1] + v[2] * f.lm_vecs[0][2] + f.lm_vecs[0][3];
        w = v[0] * f.lm_vecs[1][0] + v[1] * f.lm_vecs[1][1] + v[2] * f.lm_vecs[1][2] + f.lm_vecs[1][3];
        return;
    }
    u = (v[0] * ti.vecs[0][0] + v[1] * ti.vecs[0][1] + v[2] * ti.vecs[0][2] + ti.vecs[0][3] - rf.texturemins[0]) / 16.0f;
    w = (v[0] * ti.vecs[1][0] + v[1] * ti.vecs[1][1] + v[2] * ti.vecs[1][2] + ti.vecs[1][3] - rf.texturemins[1]) / 16.0f;
}

static void BuildLightmaps(const BspFile &bsp) {
    // shelf-pack all lightmapped faces, 1 texel padding around each block
    std::vector<int> order;
    for (size_t i = 0; i < r_faces.size(); i++)
        if (r_faces[i].lightmapped) order.push_back((int)i);
    std::sort(order.begin(), order.end(), [](int a, int b) { return r_faces[a].tmax > r_faces[b].tmax; });

    lm_w = 2048;
    int x = 0, y = 0, shelf = 0;
    for (int i : order) {
        rface_t &rf = r_faces[i];
        int bw = rf.smax + 2, bh = rf.tmax + 2;
        if (x + bw > lm_w) {
            x = 0;
            y += shelf;
            shelf = 0;
        }
        rf.lm_x = x + 1;
        rf.lm_y = y + 1;
        x += bw;
        shelf = std::max(shelf, bh);
    }
    lm_h = std::max(4, y + shelf);
    lm_h = (lm_h + 3) & ~3;

    for (int layer = 0; layer < 4; layer++) {
        PackedByteArray data;
        data.resize((size_t)lm_w * lm_h * 4);
        uint8_t *o = data.ptrw();
        memset(o, 0, data.size());
        for (int fi : order) {
            const bsp_face_t &f = bsp.faces[fi];
            const rface_t &rf = r_faces[fi];
            int nstyles = 0;
            while (nstyles < 4 && f.styles[nstyles] != 255) nstyles++;
            if (layer >= nstyles) continue;
            size_t size = (size_t)rf.smax * rf.tmax * 3;
            size_t ofs = (size_t)f.lightofs + size * layer;
            if (f.lightofs < 0 || ofs + size > bsp.lighting.size()) continue;
            const uint8_t *src = &bsp.lighting[ofs];
            for (int ty = -1; ty <= rf.tmax; ty++)
                for (int tx = -1; tx <= rf.smax; tx++) {
                    int sx = std::clamp(tx, 0, rf.smax - 1), sy = std::clamp(ty, 0, rf.tmax - 1);
                    const uint8_t *s = src + (sy * rf.smax + sx) * 3;
                    uint8_t *d = o + ((size_t)(rf.lm_y + ty) * lm_w + rf.lm_x + tx) * 4;
                    d[0] = s[0];
                    d[1] = s[1];
                    d[2] = s[2];
                    d[3] = 255;
                }
        }
        Ref<Image> img = Image::create_from_data(lm_w, lm_h, false, Image::FORMAT_RGBA8, data);
        lm_tex[layer] = ImageTexture::create_from_image(img);
    }
    Com_Printf("Lightmap atlas: %ix%i x4 layers, %i faces\n", lm_w, lm_h, (int)order.size());
}

enum { MAT_LIGHTMAPPED, MAT_WARP, MAT_TRANS, MAT_SKY, MAT_UNLIT };

static int MaterialClass(int flags) {
    if (flags & SURF_SKY) return MAT_SKY;
    if (flags & (SURF_TRANS33 | SURF_TRANS66)) return MAT_TRANS;
    if (flags & SURF_WARP) return MAT_WARP;
    return MAT_LIGHTMAPPED;
}

Ref<ShaderMaterial> R_WorldMaterial(const char *texture, int flags) {
    int cls = MaterialClass(flags);
    std::string key = std::string(texture) + "#" + std::to_string(cls) + "#" + std::to_string(flags & (SURF_FLOWING | SURF_TRANS33 | SURF_TRANS66 | SURF_WARP));
    auto it = r_materials.find(key);
    if (it != r_materials.end()) return it->second;

    Ref<ShaderMaterial> m;
    m.instantiate();
    image_t *img = (cls == MAT_SKY) ? nullptr : R_FindImage(std::string("textures/") + texture, it_wall);
    Ref<Texture2D> tex = img ? (Ref<Texture2D>)img->tex : (Ref<Texture2D>)R_WhiteTexture();
    Vector2 texsize = img ? Vector2((float)img->width, (float)img->height) : Vector2(64, 64);

    switch (cls) {
    case MAT_LIGHTMAPPED:
        m->set_shader(R_LoadShader("q2_world"));
        m->set_shader_parameter("lm0", lm_tex[0]);
        m->set_shader_parameter("lm1", lm_tex[1]);
        m->set_shader_parameter("lm2", lm_tex[2]);
        m->set_shader_parameter("lm3", lm_tex[3]);
        m->set_shader_parameter("styles", style_tex);
        m->set_shader_parameter("flowing", (flags & SURF_FLOWING) ? 1.0f : 0.0f);
        break;
    case MAT_WARP:
        m->set_shader(R_LoadShader("q2_warp"));
        m->set_shader_parameter("flowing", (flags & SURF_FLOWING) ? 1.0f : 0.0f);
        break;
    case MAT_TRANS:
        m->set_shader(R_LoadShader("q2_trans"));
        m->set_shader_parameter("alpha", (flags & SURF_TRANS33) ? 0.33f : 0.66f);
        m->set_shader_parameter("warp", (flags & SURF_WARP) ? 1.0f : 0.0f);
        m->set_shader_parameter("flowing", (flags & SURF_FLOWING) ? 1.0f : 0.0f);
        break;
    case MAT_SKY:
        m->set_shader(R_LoadShader("q2_sky"));
        r_sky_materials.push_back(m);
        break;
    }
    if (cls != MAT_SKY) {
        m->set_shader_parameter("albedo_tex", tex);
        m->set_shader_parameter("texsize", texsize);
    }
    r_materials[key] = m;
    return m;
}

struct batch_t {
    PackedVector3Array verts, normals;
    PackedVector2Array uv, uv2;
    PackedFloat32Array custom0;
    PackedInt32Array indices;
    std::string texture;
    int flags = 0;
};

static Ref<ArrayMesh> BuildModelMesh(const BspFile &bsp, int firstface, int numfaces) {
    std::map<std::string, batch_t> batches;
    for (int fi = firstface; fi < firstface + numfaces && fi < (int)bsp.faces.size(); fi++) {
        const bsp_face_t &f = bsp.faces[fi];
        if (f.texinfo < 0 || f.numedges < 3) continue;
        const bsp_texinfo_t &ti = bsp.texinfo[f.texinfo];
        if ((ti.flags & SURF_NODRAW) && !(ti.flags & SURF_SKY)) continue;  // vanilla draws sky faces even if NODRAW
        int cls = MaterialClass(ti.flags);
        std::string key = std::string(ti.texture) + "#" + std::to_string(cls) + "#" + std::to_string(ti.flags & (SURF_FLOWING | SURF_TRANS33 | SURF_TRANS66 | SURF_WARP));
        batch_t &b = batches[key];
        b.texture = ti.texture;
        b.flags = ti.flags;
        const rface_t &rf = r_faces[fi];
        image_t *img = cls == MAT_SKY ? nullptr : R_FindImage(std::string("textures/") + ti.texture, it_wall);
        float tw = img ? (float)img->width : 64, th = img ? (float)img->height : 64;

        const cplane_t &pl = bsp.planes[f.planenum];
        Vector3 n(pl.normal[0], pl.normal[1], pl.normal[2]);
        if (f.side) n = -n;

        float styles[4];
        for (int k = 0; k < 4; k++) styles[k] = f.styles[k] / 255.0f;

        int base = b.verts.size();
        for (int i = 0; i < f.numedges; i++) {
            int e = bsp.surfedges[f.firstedge + i];
            int vi = e >= 0 ? bsp.edges[e * 2] : bsp.edges[(-e) * 2 + 1];
            const float *v = &bsp.vertexes[vi * 3];
            float s = v[0] * ti.vecs[0][0] + v[1] * ti.vecs[0][1] + v[2] * ti.vecs[0][2] + ti.vecs[0][3];
            float t = v[0] * ti.vecs[1][0] + v[1] * ti.vecs[1][1] + v[2] * ti.vecs[1][2] + ti.vecs[1][3];
            b.verts.push_back(Vector3(v[0], v[1], v[2]));
            b.normals.push_back(n);
            if (cls == MAT_WARP || (cls == MAT_TRANS && (ti.flags & SURF_WARP)))
                b.uv.push_back(Vector2(s, t));  // raw texels; shader warps
            else
                b.uv.push_back(Vector2(s / tw, t / th));
            if (rf.lightmapped) {
                float lu, lv;
                FaceLightmapST(f, rf, ti, v, lu, lv);
                float ls = (lu + 0.5f + rf.lm_x) / lm_w;
                float lt = (lv + 0.5f + rf.lm_y) / lm_h;
                b.uv2.push_back(Vector2(ls, lt));
            } else {
                b.uv2.push_back(Vector2(0, 0));
            }
            for (int k = 0; k < 4; k++) b.custom0.push_back(styles[k]);
        }
        for (int i = 1; i < f.numedges - 1; i++) {
            b.indices.push_back(base);
            b.indices.push_back(base + i);
            b.indices.push_back(base + i + 1);
        }
    }

    Ref<ArrayMesh> mesh;
    mesh.instantiate();
    for (auto &kv : batches) {
        batch_t &b = kv.second;
        if (b.indices.is_empty()) continue;
        Array arrays;
        arrays.resize(Mesh::ARRAY_MAX);
        arrays[Mesh::ARRAY_VERTEX] = b.verts;
        arrays[Mesh::ARRAY_NORMAL] = b.normals;
        arrays[Mesh::ARRAY_TEX_UV] = b.uv;
        arrays[Mesh::ARRAY_TEX_UV2] = b.uv2;
        arrays[Mesh::ARRAY_CUSTOM0] = b.custom0;
        arrays[Mesh::ARRAY_INDEX] = b.indices;
        uint64_t fmt = (uint64_t)Mesh::ARRAY_CUSTOM_RGBA_FLOAT << Mesh::ARRAY_FORMAT_CUSTOM0_SHIFT;
        mesh->add_surface_from_arrays(Mesh::PRIMITIVE_TRIANGLES, arrays, Array(), Dictionary(), fmt);
        mesh->surface_set_material(mesh->get_surface_count() - 1, R_WorldMaterial(b.texture.c_str(), b.flags));
    }
    return mesh;
}

static void R_CountSkyFaces(const BspFile &bsp) {
    int sky = 0, skynodraw = 0;
    for (auto &f : bsp.faces) {
        if (f.texinfo < 0) continue;
        int fl = bsp.texinfo[f.texinfo].flags;
        if (fl & SURF_SKY) {
            sky++;
            if (fl & SURF_NODRAW) skynodraw++;
        }
    }
    Com_DPrintf("sky faces: %d (%d also NODRAW)\n", sky, skynodraw);
}

bool R_BuildBsp(const std::shared_ptr<BspFile> &bsp) {
    R_FreeBsp();
    double t0 = Sys_Milliseconds();
    gl_modulate = Cvar_Get("gl_modulate", "1", CVAR_ARCHIVE);
    r_lightgrid = Cvar_Get("r_lightgrid", "1", 0);
    Cmd_AddCommand("r_lightpoint", [] {
        // light at x y z: grid vs lightmap-below
        if (Cmd_Argc() < 4 || !r_bsp) return Com_Printf("usage: r_lightpoint x y z\n");
        vec3_t p = {(float)atof(Cmd_Argv(1)), (float)atof(Cmd_Argv(2)), (float)atof(Cmd_Argv(3))}, a, b;
        int old = r_lightgrid->integer;
        r_lightgrid->integer = 1;
        bool grid = R_LightGridPoint(*r_bsp, p, a);
        r_lightgrid->integer = 0;
        R_LightPoint(p, b);
        r_lightgrid->integer = old;
        Com_Printf("grid %s %.3f %.3f %.3f | lightmap %.3f %.3f %.3f\n", grid ? "yes" : "no ", a[0], a[1], a[2], b[0], b[1], b[2]);
    });
    r_overbright = Cvar_Get("r_overbright", "2", CVAR_ARCHIVE);
    r_bsp = bsp;
    r_faces.assign(bsp->faces.size(), rface_t{});
    for (size_t i = 0; i < bsp->faces.size(); i++) {
        const bsp_face_t &f = bsp->faces[i];
        if (f.texinfo < 0 || f.texinfo >= (int)bsp->texinfo.size()) continue;
        CalcSurfaceExtents(*bsp, f, r_faces[i]);
        int flags = bsp->texinfo[f.texinfo].flags;
        r_faces[i].lightmapped = !(flags & (SURF_SKY | SURF_TRANS33 | SURF_TRANS66 | SURF_WARP)) && f.lightofs >= 0 &&
                                 r_faces[i].smax > 0 && r_faces[i].tmax > 0 && r_faces[i].smax <= 1024 && r_faces[i].tmax <= 1024;
    }
    BuildLightmaps(*bsp);
    R_CountSkyFaces(*bsp);

    style_img = Image::create(MAX_LIGHTSTYLES, 1, false, Image::FORMAT_RF);
    for (int i = 0; i < MAX_LIGHTSTYLES; i++) style_img->set_pixel(i, 0, Color(1, 0, 0, 1));
    style_tex = ImageTexture::create_from_image(style_img);
    for (auto &s : r_styles) s = 1;

    size_t tris = 0;
    r_models.resize(bsp->models.size());
    for (size_t m = 0; m < bsp->models.size(); m++) {
        r_models[m] = BuildModelMesh(*bsp, bsp->models[m].firstface, bsp->models[m].numfaces);
        for (int s = 0; s < r_models[m]->get_surface_count(); s++)
            tris += r_models[m]->surface_get_array_index_len(s) / 3;
    }
    Com_Printf("World mesh: %i models, %i surfaces in world, %zu triangles total, built in %.0f ms\n", (int)r_models.size(),
               r_models.empty() ? 0 : (int)r_models[0]->get_surface_count(), tris, Sys_Milliseconds() - t0);
    return true;
}

void R_FreeBsp() {
    r_bsp.reset();
    r_faces.clear();
    r_models.clear();
    r_materials.clear();
    r_sky_materials.clear();
    for (auto &t : lm_tex) t.unref();
    style_tex.unref();
    style_img.unref();
}

Ref<ArrayMesh> R_BrushModelMesh(int inline_index) {
    if (inline_index < 0 || inline_index >= (int)r_models.size()) return Ref<ArrayMesh>();
    return r_models[inline_index];
}

void R_UpdateLightstyles(const float *styles) {
    if (style_img.is_null()) return;
    bool changed = false;
    for (int i = 0; i < MAX_LIGHTSTYLES; i++) {
        float v = styles[i] * (gl_modulate ? gl_modulate->value : 1.0f);
        if (v != r_styles[i]) {
            r_styles[i] = v;
            style_img->set_pixel(i, 0, Color(v, 0, 0, 1));
            changed = true;
        }
    }
    if (changed) style_tex->update(style_img);
    float ob = r_overbright ? r_overbright->value : 2.0f;
    for (auto &kv : r_materials) kv.second->set_shader_parameter("overbright", ob);
}

void R_SetSkyMaterialParams(const vec3_t vieworg, float time) {
    for (auto &m : r_sky_materials) {
        m->set_shader_parameter("cam_q2", Vector3(vieworg[0], vieworg[1], vieworg[2]));
        m->set_shader_parameter("time", time);
    }
}

void R_SetSkyTextures(Ref<Texture2D> tex[6], float rotate, bool autorotate, const vec3_t axis) {
    static const char *names[6] = {"sky_rt", "sky_bk", "sky_lf", "sky_ft", "sky_up", "sky_dn"};
    for (auto &m : r_sky_materials) {
        for (int i = 0; i < 6; i++) m->set_shader_parameter(names[i], tex[i]);
        m->set_shader_parameter("sky_rotate", rotate);
        m->set_shader_parameter("sky_autorotate", autorotate);
        m->set_shader_parameter("sky_axis", Vector3(axis[0], axis[1], axis[2]));
    }
}

// ---------------------------------------------------------------------------
// R_LightPoint

static int RecursiveLightPoint(int nodenum, const vec3_t start, const vec3_t end, vec3_t color) {
    if (nodenum < 0) return -1;
    const BspFile &bsp = *r_bsp;
    const bsp_node_t &node = bsp.nodes[nodenum];
    const cplane_t &plane = bsp.planes[node.planenum];
    float front = DotProduct(start, plane.normal) - plane.dist;
    float back = DotProduct(end, plane.normal) - plane.dist;
    int side = front < 0;
    if ((back < 0) == side) return RecursiveLightPoint(node.children[side], start, end, color);

    float frac = front / (front - back);
    vec3_t mid;
    for (int i = 0; i < 3; i++) mid[i] = start[i] + (end[i] - start[i]) * frac;

    int r = RecursiveLightPoint(node.children[side], start, mid, color);
    if (r >= 0) return r;

    for (int i = 0; i < node.numfaces; i++) {
        int fi = node.firstface + i;
        const bsp_face_t &f = bsp.faces[fi];
        const rface_t &rf = r_faces[fi];
        if (f.texinfo < 0) continue;
        const bsp_texinfo_t &tex = bsp.texinfo[f.texinfo];
        if (tex.flags & (SURF_WARP | SURF_SKY)) continue;
        int ds, dt;
        if (f.decoupled) {
            float lu, lv;
            FaceLightmapST(f, rf, tex, mid, lu, lv);
            if (lu < 0 || lv < 0 || lu > rf.smax || lv > rf.tmax) continue;
            if (f.lightofs < 0) return 0;
            ds = std::min((int)lu, rf.smax - 1);
            dt = std::min((int)lv, rf.tmax - 1);
        } else {
            int s = (int)(DotProduct(mid, tex.vecs[0]) + tex.vecs[0][3]);
            int t = (int)(DotProduct(mid, tex.vecs[1]) + tex.vecs[1][3]);
            if (s < rf.texturemins[0] || t < rf.texturemins[1]) continue;
            ds = s - rf.texturemins[0];
            dt = t - rf.texturemins[1];
            if (ds > rf.extents[0] || dt > rf.extents[1]) continue;
            if (f.lightofs < 0) return 0;
            ds >>= 4;
            dt >>= 4;
        }
        VectorClear(color);
        size_t size = (size_t)rf.smax * rf.tmax * 3;
        size_t ofs = (size_t)f.lightofs + 3 * (dt * rf.smax + ds);
        for (int maps = 0; maps < 4 && f.styles[maps] != 255; maps++) {
            if (ofs + 3 > bsp.lighting.size()) break;
            float sc = r_styles[f.styles[maps]] / 255.0f;
            for (int k = 0; k < 3; k++) color[k] += bsp.lighting[ofs + k] * sc;
            ofs += size;
        }
        return 1;
    }
    return RecursiveLightPoint(node.children[!side], mid, end, color);
}

// q2repro GL_LightGridPoint: trilinear blend of the 8 surrounding grid samples,
// occluded ones replaced by the average of the others
static bool R_LightGridPoint(const BspFile &bsp, const vec3_t start, vec3_t color) {
    const auto &g = bsp.lightgrid;
    if (g.leafs.empty() || !r_lightgrid->integer) return false;
    vec3_t point;
    uint32_t pi[3];
    for (int i = 0; i < 3; i++) {
        point[i] = (start[i] - g.mins[i]) * g.scale[i];
        if (point[i] < 0) return false;
        pi[i] = (uint32_t)point[i];
    }
    vec3_t samples[8], avg = {0, 0, 0};
    int mask = 0, num = 0;
    for (int i = 0; i < 8; i++) {
        uint32_t t[3] = {pi[0] + ((i >> 0) & 1), pi[1] + ((i >> 1) & 1), pi[2] + ((i >> 2) & 1)};
        const uint8_t *s = g.Lookup(t);
        if (!s) continue;
        VectorClear(samples[i]);
        uint32_t j = 0;
        for (; j < g.numstyles && s[0] != 255; j++, s += 4) {
            float sc = r_styles[s[0]] / 255.0f;
            for (int k = 0; k < 3; k++) samples[i][k] += s[1 + k] * sc;
        }
        if (j) {
            mask |= 1 << i;
            VectorAdd(avg, samples[i], avg);
            num++;
        }
    }
    if (!mask) return false;
    if (mask != 255) {
        VectorScale(avg, 1.0f / num, avg);
        for (int i = 0; i < 8; i++)
            if (!(mask & (1 << i))) VectorCopy(avg, samples[i]);
    }
    float fx = point[0] - pi[0], fy = point[1] - pi[1], fz = point[2] - pi[2];
    for (int k = 0; k < 3; k++) {
        float x00 = samples[0][k] + (samples[1][k] - samples[0][k]) * fx;
        float x10 = samples[2][k] + (samples[3][k] - samples[2][k]) * fx;
        float x01 = samples[4][k] + (samples[5][k] - samples[4][k]) * fx;
        float x11 = samples[6][k] + (samples[7][k] - samples[6][k]) * fx;
        float y0 = x00 + (x10 - x00) * fy, y1 = x01 + (x11 - x01) * fy;
        color[k] = y0 + (y1 - y0) * fz;
    }
    return true;
}

void R_LightPoint(const vec3_t p, vec3_t color) {
    VectorSet(color, 1, 1, 1);
    if (!r_bsp || r_bsp->nodes.empty() || r_bsp->lighting.empty()) return;
    if (R_LightGridPoint(*r_bsp, p, color)) return;
    vec3_t end = {p[0], p[1], p[2] - 2048};
    vec3_t c = {0, 0, 0};
    int r = RecursiveLightPoint(0, p, end, c);
    if (r == -1) VectorClear(color);
    else VectorCopy(c, color);
}
