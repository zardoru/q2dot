#include "r_local.h"
#include "common.h"
#include "q2/anorms.h"

#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/mesh.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <map>

using namespace godot;

template <typename T>
static T rd(const uint8_t *p) {
    T v;
    memcpy(&v, p, sizeof(T));
    return v;
}

model_t *R_LoadAliasModel(const std::string &name, const std::vector<uint8_t> &buf) {
    if (buf.size() < 68) return nullptr;
    const uint8_t *d = buf.data();
    int hdr[17];
    memcpy(hdr, d, sizeof(hdr));
    int version = hdr[1], skinwidth = hdr[2], skinheight = hdr[3], framesize = hdr[4], num_skins = hdr[5], num_xyz = hdr[6],
        num_st = hdr[7], num_tris = hdr[8], num_frames = hdr[10], ofs_skins = hdr[11], ofs_st = hdr[12], ofs_tris = hdr[13],
        ofs_frames = hdr[14];
    if (version != 8 || num_xyz <= 0 || num_xyz > 4096 || num_frames <= 0 || num_frames > 1024 || num_tris <= 0 ||
        (size_t)ofs_frames + (size_t)framesize * num_frames > buf.size() || (size_t)ofs_tris + num_tris * 12 > buf.size() ||
        (size_t)ofs_st + num_st * 4 > buf.size() || skinwidth <= 0 || skinheight <= 0) {
        Com_Printf("%s: bad md2\n", name.c_str());
        return nullptr;
    }
    model_t *mod = new model_t;
    mod->type = model_t::mod_alias;
    mod->name = name;
    mod->numframes = num_frames;
    mod->numverts = num_xyz;

    // vertex animation textures
    PackedByteArray pos, nrm;
    pos.resize((size_t)num_xyz * num_frames * 12);
    nrm.resize((size_t)num_xyz * num_frames * 4);
    float *pp = (float *)pos.ptrw();
    uint8_t *np = nrm.ptrw();
    vec3_t mins = {1e9f, 1e9f, 1e9f}, maxs = {-1e9f, -1e9f, -1e9f};
    for (int f = 0; f < num_frames; f++) {
        const uint8_t *fr = d + ofs_frames + (size_t)f * framesize;
        float scale[3], translate[3];
        memcpy(scale, fr, 12);
        memcpy(translate, fr + 12, 12);
        const uint8_t *verts = fr + 40;
        for (int v = 0; v < num_xyz; v++) {
            size_t o = (size_t)f * num_xyz + v;
            for (int k = 0; k < 3; k++) {
                float c = verts[v * 4 + k] * scale[k] + translate[k];
                pp[o * 3 + k] = c;
                mins[k] = std::min(mins[k], c);
                maxs[k] = std::max(maxs[k], c);
            }
            int ni = verts[v * 4 + 3];
            if (ni >= NUMVERTEXNORMALS) ni = 0;
            for (int k = 0; k < 3; k++) np[o * 4 + k] = (uint8_t)((bytedirs[ni][k] * 0.5f + 0.5f) * 255.0f);
            np[o * 4 + 3] = 255;
        }
    }
    VectorCopy(mins, mod->mins);
    VectorCopy(maxs, mod->maxs);
    mod->vat_pos = ImageTexture::create_from_image(Image::create_from_data(num_xyz, num_frames, false, Image::FORMAT_RGBF, pos));
    mod->vat_nrm = ImageTexture::create_from_image(Image::create_from_data(num_xyz, num_frames, false, Image::FORMAT_RGBA8, nrm));

    // unique (xyz, st) vertices
    std::map<std::pair<int, int>, int> remap;
    PackedVector3Array verts;
    PackedVector2Array uv, uv2;
    PackedInt32Array idx;
    const float *frame0 = (const float *)pos.ptr();
    for (int t = 0; t < num_tris; t++) {
        const uint8_t *tri = d + ofs_tris + t * 12;
        int vi[3];
        for (int k = 0; k < 3; k++) {
            int xyz = rd<int16_t>(tri + k * 2);
            int st = rd<int16_t>(tri + 6 + k * 2);
            if (xyz < 0 || xyz >= num_xyz || st < 0 || st >= num_st) xyz = st = 0;
            auto key = std::make_pair(xyz, st);
            auto it = remap.find(key);
            if (it == remap.end()) {
                int n = verts.size();
                verts.push_back(Vector3(frame0[xyz * 3], frame0[xyz * 3 + 1], frame0[xyz * 3 + 2]));
                float s = rd<int16_t>(d + ofs_st + st * 4), tt = rd<int16_t>(d + ofs_st + st * 4 + 2);
                uv.push_back(Vector2((s + 0.5f) / skinwidth, (tt + 0.5f) / skinheight));
                uv2.push_back(Vector2((float)xyz, 0));
                it = remap.emplace(key, n).first;
            }
            vi[k] = it->second;
        }
        idx.push_back(vi[0]);
        idx.push_back(vi[1]);
        idx.push_back(vi[2]);
    }
    Array arrays;
    arrays.resize(Mesh::ARRAY_MAX);
    arrays[Mesh::ARRAY_VERTEX] = verts;
    arrays[Mesh::ARRAY_TEX_UV] = uv;
    arrays[Mesh::ARRAY_TEX_UV2] = uv2;
    arrays[Mesh::ARRAY_INDEX] = idx;
    mod->mesh.instantiate();
    mod->mesh->add_surface_from_arrays(Mesh::PRIMITIVE_TRIANGLES, arrays);
    // every frame must stay inside the culling box
    mod->mesh->set_custom_aabb(AABB(Vector3(mins[0], mins[1], mins[2]) - Vector3(8, 8, 8),
                                    Vector3(maxs[0] - mins[0], maxs[1] - mins[1], maxs[2] - mins[2]) + Vector3(16, 16, 16)));

    for (int i = 0; i < num_skins && (size_t)ofs_skins + (i + 1) * 64 <= buf.size(); i++) {
        char skin[65];
        memcpy(skin, d + ofs_skins + i * 64, 64);
        skin[64] = 0;
        mod->skins.push_back(R_FindImage(skin, it_skin));
    }
    return mod;
}

model_t *R_LoadSpriteModel(const std::string &name, const std::vector<uint8_t> &buf) {
    if (buf.size() < 12 || memcmp(buf.data(), "IDS2", 4)) return nullptr;
    int numframes = rd<int32_t>(&buf[8]);
    if (numframes <= 0 || (size_t)12 + numframes * 80 > buf.size()) return nullptr;
    model_t *mod = new model_t;
    mod->type = model_t::mod_sprite;
    mod->name = name;
    mod->numframes = numframes;
    for (int i = 0; i < numframes; i++) {
        const uint8_t *f = &buf[12 + i * 80];
        model_t::sprframe_t fr;
        fr.w = rd<int32_t>(f);
        fr.h = rd<int32_t>(f + 4);
        fr.ox = rd<int32_t>(f + 8);
        fr.oy = rd<int32_t>(f + 12);
        char n[65];
        memcpy(n, f + 16, 64);
        n[64] = 0;
        fr.image = R_FindImage(n, it_skin);
        mod->sprframes.push_back(fr);
    }
    return mod;
}
