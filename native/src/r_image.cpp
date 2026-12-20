#include "r_local.h"
#include "common.h"
#include "files.h"

#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/resource_loader.hpp>
#include <unordered_map>

using namespace godot;

uint32_t d_8to24table[256];
static std::unordered_map<std::string, std::unique_ptr<image_t>> images;
static Ref<ImageTexture> white_tex;
static std::unordered_map<std::string, Ref<Shader>> shaders;

static bool LoadPCX(const std::vector<uint8_t> &buf, std::vector<uint8_t> &pix, uint8_t *pal, int &w, int &h) {
    if (buf.size() < 128 + 769) return false;
    const uint8_t *d = buf.data();
    if (d[0] != 0x0a || d[1] != 5 || d[2] != 1 || d[3] != 8) return false;
    uint16_t xmin, ymin, xmax, ymax;
    memcpy(&xmin, d + 4, 2);
    memcpy(&ymin, d + 6, 2);
    memcpy(&xmax, d + 8, 2);
    memcpy(&ymax, d + 10, 2);
    w = xmax - xmin + 1;
    h = ymax - ymin + 1;
    if (w <= 0 || h <= 0 || w > 4096 || h > 4096) return false;
    uint16_t bpl;
    memcpy(&bpl, d + 66, 2);
    if (bpl < w) bpl = (uint16_t)w;
    pix.assign((size_t)w * h, 0);
    const uint8_t *p = d + 128, *end = d + buf.size() - 769;
    for (int y = 0; y < h; y++) {
        int x = 0;
        while (x < bpl) {
            if (p >= end) return true;
            int b = *p++, run = 1;
            if ((b & 0xc0) == 0xc0) {
                run = b & 0x3f;
                if (p >= end) return true;
                b = *p++;
            }
            while (run-- > 0) {
                if (x < w) pix[(size_t)y * w + x] = (uint8_t)b;
                x++;
            }
        }
    }
    if (pal && d[buf.size() - 769] == 0x0c) memcpy(pal, d + buf.size() - 768, 768);
    return true;
}

void R_InitPalette() {
    std::vector<uint8_t> buf, pix;
    uint8_t pal[768];
    int w, h;
    if (!FS_LoadFile("pics/colormap.pcx", buf) || !LoadPCX(buf, pix, pal, w, h)) {
        Com_Printf("Couldn't load pics/colormap.pcx, using grey palette\n");
        for (int i = 0; i < 256; i++) pal[i * 3] = pal[i * 3 + 1] = pal[i * 3 + 2] = (uint8_t)i;
    }
    for (int i = 0; i < 256; i++)
        d_8to24table[i] = pal[i * 3] | (pal[i * 3 + 1] << 8) | (pal[i * 3 + 2] << 16) | (0xffu << 24);
    d_8to24table[255] &= 0x00ffffff;  // transparent
}

Ref<ImageTexture> R_WhiteTexture() {
    if (white_tex.is_null()) {
        Ref<Image> img = Image::create(4, 4, false, Image::FORMAT_RGBA8);
        img->fill(Color(1, 1, 1, 1));
        white_tex = ImageTexture::create_from_image(img);
    }
    return white_tex;
}

static Ref<Image> ImageFrom8Bit(const uint8_t *pix, int w, int h, const uint32_t *pal, bool trans255, bool &has_alpha) {
    PackedByteArray data;
    data.resize((size_t)w * h * 4);
    uint8_t *o = data.ptrw();
    has_alpha = false;
    for (int i = 0; i < w * h; i++) {
        uint32_t c = pal[pix[i]];
        o[i * 4 + 0] = c & 0xff;
        o[i * 4 + 1] = (c >> 8) & 0xff;
        o[i * 4 + 2] = (c >> 16) & 0xff;
        o[i * 4 + 3] = (trans255 && pix[i] == 255) ? 0 : 255;
        if (trans255 && pix[i] == 255) has_alpha = true;
    }
    if (has_alpha) {
        // bleed neighbour colours into transparent texels to avoid dark fringes
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                int i = y * w + x;
                if (o[i * 4 + 3]) continue;
                static const int dx[] = {-1, 1, 0, 0}, dy[] = {0, 0, -1, 1};
                for (int k = 0; k < 4; k++) {
                    int nx = x + dx[k], ny = y + dy[k];
                    if (nx < 0 || ny < 0 || nx >= w || ny >= h) continue;
                    int j = ny * w + nx;
                    if (o[j * 4 + 3]) {
                        memcpy(&o[i * 4], &o[j * 4], 3);
                        break;
                    }
                }
            }
    }
    return Image::create_from_data(w, h, false, Image::FORMAT_RGBA8, data);
}

static std::string StripExt(const std::string &n) {
    size_t d = n.find_last_of('.');
    size_t s = n.find_last_of('/');
    if (d != std::string::npos && (s == std::string::npos || d > s)) return n.substr(0, d);
    return n;
}

image_t *R_FindImage(const std::string &name_in, int type) {
    std::string name = name_in;
    for (auto &c : name) c = (char)tolower((unsigned char)c);
    std::string key = name + "#" + std::to_string(type);
    auto it = images.find(key);
    if (it != images.end()) return it->second.get();

    auto img = std::make_unique<image_t>();
    img->name = name;
    Ref<Image> im;
    std::vector<uint8_t> buf;
    std::string base = StripExt(name);

    // true-colour replacements first (tga/png), then the original format
    for (const char *ext : {".png", ".tga"}) {
        if (!FS_LoadFile((base + ext).c_str(), buf)) continue;
        PackedByteArray pba;
        pba.resize(buf.size());
        memcpy(pba.ptrw(), buf.data(), buf.size());
        Ref<Image> t;
        t.instantiate();
        Error err = (ext[1] == 'p') ? t->load_png_from_buffer(pba) : t->load_tga_from_buffer(pba);
        if (err == OK) {
            im = t;
            if (im->get_format() != Image::FORMAT_RGBA8) im->convert(Image::FORMAT_RGBA8);
            img->has_alpha = im->detect_alpha() != Image::ALPHA_NONE;
            img->width = im->get_width();
            img->height = im->get_height();
            break;
        }
    }
    int qw = 0, qh = 0;  // quake dimensions for UV math (from .wal even if replaced)
    if (type == it_wall) {
        if (FS_LoadFile((base + ".wal").c_str(), buf) && buf.size() >= 100) {
            uint32_t w, h, ofs;
            memcpy(&w, &buf[32], 4);
            memcpy(&h, &buf[36], 4);
            memcpy(&ofs, &buf[40], 4);
            qw = (int)w;
            qh = (int)h;
            if (im.is_null() && w && h && w <= 4096 && h <= 4096 && (size_t)ofs + w * h <= buf.size()) {
                bool a;
                im = ImageFrom8Bit(&buf[ofs], (int)w, (int)h, d_8to24table, false, a);
            }
        }
    } else if (im.is_null()) {
        std::vector<uint8_t> pix;
        uint8_t pal[768];
        int w, h;
        if (FS_LoadFile((base + ".pcx").c_str(), buf) && LoadPCX(buf, pix, pal, w, h)) {
            uint32_t p32[256];
            // skins and pics use the global palette like the original renderer
            memcpy(p32, d_8to24table, sizeof(p32));
            im = ImageFrom8Bit(pix.data(), w, h, p32, type != it_sky, img->has_alpha);
        }
    }
    if (im.is_null()) {
        images[key] = nullptr;
        return nullptr;
    }
    img->width = qw ? qw : im->get_width();
    img->height = qh ? qh : im->get_height();
    if (type == it_wall || type == it_skin) im->generate_mipmaps();
    img->tex = ImageTexture::create_from_image(im);
    image_t *ret = img.get();
    images[key] = std::move(img);
    return ret;
}

void R_FreeImages() {
    images.clear();
    white_tex.unref();
    shaders.clear();
}

Ref<Shader> R_LoadShader(const char *name) {
    auto it = shaders.find(name);
    if (it != shaders.end()) return it->second;
    Ref<Shader> s = ResourceLoader::get_singleton()->load(String("res://shaders/") + name + ".gdshader");
    if (s.is_null()) Com_Printf("Couldn't load shader %s\n", name);
    shaders[name] = s;
    return s;
}
