#include "bsp.h"
#include "common.h"
#include "files.h"

#include <algorithm>
#include <set>

csurface_t cm_nullsurface;

#define DIST_EPSILON (0.03125f)

template <typename T>
static T rd(const uint8_t *p) {
    T v;
    memcpy(&v, p, sizeof(T));
    return v;
}

// q2repro BSP_ParseLightgrid: header, nodes (point[3] + children[8]), leafs
// (mins[3], size[3], then per sample a style count and that many style+rgb)
static void ParseLightgrid(BspFile &bsp, const uint8_t *p, size_t len) {
    auto &g = bsp.lightgrid;
    g = {};
    size_t pos = 0;
    bool ok = true;
    auto need = [&](size_t n) { if (pos + n > len) ok = false; return ok; };
    auto u8 = [&]() -> uint32_t { return need(1) ? p[pos++] : 0; };
    auto u32 = [&]() -> uint32_t { if (!need(4)) return 0; uint32_t v = rd<uint32_t>(p + pos); pos += 4; return v; };
    auto f32 = [&]() -> float { if (!need(4)) return 0; float v = rd<float>(p + pos); pos += 4; return v; };
    for (int i = 0; i < 3; i++) g.scale[i] = 1.0f / f32();
    uint32_t size[3];
    for (int i = 0; i < 3; i++) size[i] = u32();
    (void)size;
    for (int i = 0; i < 3; i++) g.mins[i] = f32();
    g.numstyles = u8();
    g.rootnode = u32();
    uint32_t numnodes = u32();
    if (!ok || g.numstyles < 1 || g.numstyles > 4 || numnodes > (len - pos) / 44) return (void)(g = {});
    g.nodes.resize(numnodes);
    for (auto &n : g.nodes) {
        for (auto &v : n.point) v = u32();
        for (auto &v : n.children) v = u32();
    }
    uint32_t numleafs = u32();
    if (!ok || numleafs > (len - pos) / 24) return (void)(g = {});
    g.leafs.resize(numleafs);
    uint32_t total = 0;
    for (auto &l : g.leafs) {
        for (auto &v : l.mins) v = u32();
        for (auto &v : l.size) v = u32();
        l.numsamples = l.size[0] * l.size[1] * l.size[2];
        l.firstsample = total;
        total += l.numsamples;
        if (!ok || total > len) return (void)(g = {});
        g.samples.resize((size_t)total * g.numstyles * 4, 255);  // occluded by default
        for (uint32_t s = 0; s < l.numsamples; s++) {
            uint32_t n = u8();
            if (n == 255) continue;
            if (n > g.numstyles || !need(n * 4)) return (void)(g = {});
            memcpy(&g.samples[((size_t)l.firstsample + s) * g.numstyles * 4], p + pos, n * 4);
            pos += n * 4;
        }
    }
    // the tree must only reference existing nodes/leafs
    for (auto &n : g.nodes)
        for (uint32_t c : n.children)
            if (!(c & BIT(30)) && ((c & BIT(31)) ? (c & ~BIT(31)) >= numleafs : c >= numnodes)) return (void)(g = {});
    if (!ok) g = {};
}

const uint8_t *BspFile::lightgrid_t::Lookup(const uint32_t point[3]) const {
    uint32_t nodenum = rootnode;
    for (int depth = 0; depth < 64; depth++) {
        if (nodenum & BIT(30)) return nullptr;  // occluded
        if (nodenum & BIT(31)) {
            const leaf_t &leaf = leafs[nodenum & ~BIT(31)];
            uint32_t d[3];
            for (int i = 0; i < 3; i++) d[i] = point[i] - leaf.mins[i];
            uint32_t index = leaf.size[0] * (leaf.size[1] * d[2] + d[1]) + d[0];
            if (index >= leaf.numsamples) return nullptr;
            return &samples[((size_t)leaf.firstsample + index) * numstyles * 4];
        }
        if (nodenum >= nodes.size()) return nullptr;
        const node_t &node = nodes[nodenum];
        nodenum = node.children[(point[0] >= node.point[0]) << 2 | (point[1] >= node.point[1]) << 1 | (point[2] >= node.point[2])];
    }
    return nullptr;
}

static uint32_t BlockChecksum(const uint8_t *data, size_t len) {
    // simple stand-in for the MD4 block checksum; only used to detect map changes
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < len; i++) h = (h ^ data[i]) * 16777619u;
    return h;
}

enum {
    LUMP_ENTITIES, LUMP_PLANES, LUMP_VERTEXES, LUMP_VISIBILITY, LUMP_NODES, LUMP_TEXINFO, LUMP_FACES,
    LUMP_LIGHTING, LUMP_LEAFS, LUMP_LEAFFACES, LUMP_LEAFBRUSHES, LUMP_EDGES, LUMP_SURFEDGES, LUMP_MODELS,
    LUMP_BRUSHES, LUMP_BRUSHSIDES, LUMP_POP, LUMP_AREAS, LUMP_AREAPORTALS, HEADER_LUMPS
};

std::shared_ptr<BspFile> BSP_Load(const char *name) {
    std::vector<uint8_t> buf;
    if (!FS_LoadFile(name, buf)) {
        Com_Printf("Couldn't load %s\n", name);
        return nullptr;
    }
    if (buf.size() < 8 + HEADER_LUMPS * 8 || memcmp(buf.data(), "IBSP", 4) || rd<int32_t>(&buf[4]) != 38) {
        Com_Printf("%s is not a version 38 IBSP file\n", name);
        return nullptr;
    }
    auto bsp = std::make_shared<BspFile>();
    bsp->name = name;
    bsp->checksum = BlockChecksum(buf.data(), buf.size());

    struct lump { const uint8_t *p; uint32_t len; };
    lump L[HEADER_LUMPS];
    for (int i = 0; i < HEADER_LUMPS; i++) {
        uint32_t ofs = rd<uint32_t>(&buf[8 + i * 8]);
        uint32_t len = rd<uint32_t>(&buf[12 + i * 8]);
        if ((uint64_t)ofs + len > buf.size()) {
            Com_Printf("%s: lump %i out of bounds\n", name, i);
            return nullptr;
        }
        L[i] = {buf.data() + ofs, len};
    }

    bsp->entitystring.assign((const char *)L[LUMP_ENTITIES].p, strnlen((const char *)L[LUMP_ENTITIES].p, L[LUMP_ENTITIES].len));

    // planes
    for (uint32_t i = 0; i < L[LUMP_PLANES].len / 20; i++) {
        const uint8_t *p = L[LUMP_PLANES].p + i * 20;
        cplane_t pl{};
        for (int j = 0; j < 3; j++) pl.normal[j] = rd<float>(p + j * 4);
        pl.dist = rd<float>(p + 12);
        SetPlaneType(&pl);
        SetPlaneSignbits(&pl);
        bsp->planes.push_back(pl);
    }

    // vertexes
    bsp->vertexes.resize(L[LUMP_VERTEXES].len / 4);
    memcpy(bsp->vertexes.data(), L[LUMP_VERTEXES].p, bsp->vertexes.size() * 4);

    // vis
    bsp->vis.assign(L[LUMP_VISIBILITY].p, L[LUMP_VISIBILITY].p + L[LUMP_VISIBILITY].len);
    bsp->numclusters = bsp->vis.size() >= 4 ? rd<int32_t>(bsp->vis.data()) : 0;

    // nodes
    for (uint32_t i = 0; i < L[LUMP_NODES].len / 28; i++) {
        const uint8_t *p = L[LUMP_NODES].p + i * 28;
        bsp_node_t n;
        n.planenum = rd<int32_t>(p);
        n.children[0] = rd<int32_t>(p + 4);
        n.children[1] = rd<int32_t>(p + 8);
        for (int j = 0; j < 3; j++) {
            n.mins[j] = rd<int16_t>(p + 12 + j * 2);
            n.maxs[j] = rd<int16_t>(p + 18 + j * 2);
        }
        n.firstface = rd<uint16_t>(p + 24);
        n.numfaces = rd<uint16_t>(p + 26);
        bsp->nodes.push_back(n);
    }

    // texinfo
    for (uint32_t i = 0; i < L[LUMP_TEXINFO].len / 76; i++) {
        const uint8_t *p = L[LUMP_TEXINFO].p + i * 76;
        bsp_texinfo_t t{};
        memcpy(t.vecs, p, 32);
        t.flags = rd<int32_t>(p + 32);
        t.value = rd<int32_t>(p + 36);
        memcpy(t.texture, p + 40, 32);
        t.texture[31] = 0;
        t.nexttexinfo = rd<int32_t>(p + 72);
        Q_strlcpy(t.surf.name, t.texture, sizeof(t.surf.name));
        t.surf.flags = t.flags;
        t.surf.value = t.value;
        Q_strlcpy(t.surf.surface_v3.name, t.texture, sizeof(t.surf.surface_v3.name));
        t.surf.surface_v3.flags = t.flags;
        t.surf.surface_v3.value = t.value;
        bsp->texinfo.push_back(t);
    }
    for (size_t i = 0; i < bsp->texinfo.size(); i++) {
        int n = 1;
        for (int s = bsp->texinfo[i].nexttexinfo; s > 0 && s != (int)i && n < 64; s = bsp->texinfo[s].nexttexinfo) n++;
        bsp->texinfo[i].numframes = n;
    }

    // faces
    for (uint32_t i = 0; i < L[LUMP_FACES].len / 20; i++) {
        const uint8_t *p = L[LUMP_FACES].p + i * 20;
        bsp_face_t f;
        f.planenum = rd<uint16_t>(p);
        f.side = rd<int16_t>(p + 2);
        f.firstedge = rd<int32_t>(p + 4);
        f.numedges = rd<int16_t>(p + 8);
        f.texinfo = rd<int16_t>(p + 10);
        memcpy(f.styles, p + 12, 4);
        f.lightofs = rd<int32_t>(p + 16);
        bsp->faces.push_back(f);
    }

    bsp->lighting.assign(L[LUMP_LIGHTING].p, L[LUMP_LIGHTING].p + L[LUMP_LIGHTING].len);
    // BSPX lumps follow the last regular lump (4-aligned)
    {
        size_t end = 0;
        for (int i = 0; i < HEADER_LUMPS; i++) end = std::max(end, (size_t)(L[i].p - buf.data()) + L[i].len);
        end = (end + 3) & ~(size_t)3;
        if (end + 8 <= buf.size() && !memcmp(&buf[end], "BSPX", 4)) {
            int n = rd<int32_t>(&buf[end + 4]);
            for (int i = 0; i < n && end + 8 + (size_t)(i + 1) * 32 <= buf.size(); i++) {
                const uint8_t *e = &buf[end + 8 + i * 32];
                uint32_t ofs = rd<int32_t>(e + 24), len = rd<int32_t>(e + 28);
                if ((uint64_t)ofs + len > buf.size()) continue;
                if (!strncmp((const char *)e, "LIGHTGRID_OCTREE", 24)) ParseLightgrid(*bsp, &buf[ofs], len);
                if (!strncmp((const char *)e, "DECOUPLED_LM", 24) && len == bsp->faces.size() * 40) {
                    for (size_t f = 0; f < bsp->faces.size(); f++) {
                        const uint8_t *d = &buf[ofs + f * 40];
                        bsp_face_t &face = bsp->faces[f];
                        face.lm_w = rd<uint16_t>(d);
                        face.lm_h = rd<uint16_t>(d + 2);
                        face.lightofs = rd<int32_t>(d + 4);
                        memcpy(face.lm_vecs, d + 8, 32);
                        face.decoupled = true;
                    }
                }
            }
        }
    }

    // leafs
    for (uint32_t i = 0; i < L[LUMP_LEAFS].len / 28; i++) {
        const uint8_t *p = L[LUMP_LEAFS].p + i * 28;
        bsp_leaf_t l;
        l.contents = rd<int32_t>(p);
        l.cluster = rd<int16_t>(p + 4);
        l.area = rd<int16_t>(p + 6);
        for (int j = 0; j < 3; j++) {
            l.mins[j] = rd<int16_t>(p + 8 + j * 2);
            l.maxs[j] = rd<int16_t>(p + 14 + j * 2);
        }
        l.firstleafface = rd<uint16_t>(p + 20);
        l.numleaffaces = rd<uint16_t>(p + 22);
        l.firstleafbrush = rd<uint16_t>(p + 24);
        l.numleafbrushes = rd<uint16_t>(p + 26);
        bsp->leafs.push_back(l);
    }

    bsp->leaffaces.resize(L[LUMP_LEAFFACES].len / 2);
    memcpy(bsp->leaffaces.data(), L[LUMP_LEAFFACES].p, bsp->leaffaces.size() * 2);
    bsp->leafbrushes.resize(L[LUMP_LEAFBRUSHES].len / 2);
    memcpy(bsp->leafbrushes.data(), L[LUMP_LEAFBRUSHES].p, bsp->leafbrushes.size() * 2);
    bsp->edges.resize(L[LUMP_EDGES].len / 2);
    memcpy(bsp->edges.data(), L[LUMP_EDGES].p, bsp->edges.size() * 2);
    bsp->surfedges.resize(L[LUMP_SURFEDGES].len / 4);
    memcpy(bsp->surfedges.data(), L[LUMP_SURFEDGES].p, bsp->surfedges.size() * 4);

    // brushes
    for (uint32_t i = 0; i < L[LUMP_BRUSHES].len / 12; i++) {
        const uint8_t *p = L[LUMP_BRUSHES].p + i * 12;
        bsp->brushes.push_back({rd<int32_t>(p), rd<int32_t>(p + 4), rd<int32_t>(p + 8)});
    }
    for (uint32_t i = 0; i < L[LUMP_BRUSHSIDES].len / 4; i++) {
        const uint8_t *p = L[LUMP_BRUSHSIDES].p + i * 4;
        bsp->brushsides.push_back({rd<uint16_t>(p), rd<int16_t>(p + 2)});
    }

    // areas
    for (uint32_t i = 0; i < L[LUMP_AREAS].len / 8; i++) {
        const uint8_t *p = L[LUMP_AREAS].p + i * 8;
        bsp->areas.push_back({rd<int32_t>(p), rd<int32_t>(p + 4), 0, 0});
    }
    for (uint32_t i = 0; i < L[LUMP_AREAPORTALS].len / 8; i++) {
        const uint8_t *p = L[LUMP_AREAPORTALS].p + i * 8;
        bsp->areaportals.push_back({rd<int32_t>(p), rd<int32_t>(p + 4)});
    }
    bsp->portalopen.assign(1024, false);

    // models
    for (uint32_t i = 0; i < L[LUMP_MODELS].len / 48; i++) {
        const uint8_t *p = L[LUMP_MODELS].p + i * 48;
        bsp_model_t m;
        for (int j = 0; j < 3; j++) {
            // spread the mins / maxs by a pixel
            m.mins[j] = rd<float>(p + j * 4) - 1;
            m.maxs[j] = rd<float>(p + 12 + j * 4) + 1;
            m.origin[j] = rd<float>(p + 24 + j * 4);
        }
        m.headnode = rd<int32_t>(p + 36);
        m.firstface = rd<int32_t>(p + 40);
        m.numfaces = rd<int32_t>(p + 44);
        // gather brushes reachable from headnode
        std::set<int> brushes;
        std::vector<int> stack{m.headnode};
        while (!stack.empty()) {
            int n = stack.back();
            stack.pop_back();
            if (n < 0) {
                const bsp_leaf_t &lf = bsp->leafs[-1 - n];
                for (int k = 0; k < lf.numleafbrushes; k++) brushes.insert(bsp->leafbrushes[lf.firstleafbrush + k]);
                continue;
            }
            if (n >= (int)bsp->nodes.size()) continue;
            stack.push_back(bsp->nodes[n].children[0]);
            stack.push_back(bsp->nodes[n].children[1]);
        }
        m.brushes.assign(brushes.begin(), brushes.end());
        bsp->models.push_back(std::move(m));
    }

    bsp->FloodAreaConnections();
    Com_Printf("Loaded %s: %i faces, %i brushes, %i models, %i clusters\n", name, (int)bsp->faces.size(),
               (int)bsp->brushes.size(), (int)bsp->models.size(), bsp->numclusters);
    return bsp;
}

int BspFile::InlineModel(const char *name) const {
    if (!name || name[0] != '*') return -1;
    int n = atoi(name + 1);
    if (n < 1 || n >= (int)models.size()) return -1;
    return n;
}

int BspFile::PointLeafnum(const vec3_t p, int num) const {
    if (nodes.empty()) return 0;
    while (num >= 0) {
        const bsp_node_t &node = nodes[num];
        const cplane_t &plane = planes[node.planenum];
        float d = plane.type < 3 ? p[plane.type] - plane.dist : DotProduct(plane.normal, p) - plane.dist;
        num = node.children[d < 0];
    }
    return -1 - num;
}

int BspFile::PointContents(const vec3_t p, int headnode) const {
    if (nodes.empty()) return 0;
    return leafs[PointLeafnum(p, headnode)].contents;
}

static int BoxOnPlaneSide(const vec3_t emins, const vec3_t emaxs, const cplane_t *p) {
    if (p->type < 3) {
        if (p->dist <= emins[p->type]) return 1;
        if (p->dist >= emaxs[p->type]) return 2;
        return 3;
    }
    vec3_t corners[2];
    for (int i = 0; i < 3; i++) {
        if (p->normal[i] < 0) {
            corners[0][i] = emins[i];
            corners[1][i] = emaxs[i];
        } else {
            corners[1][i] = emins[i];
            corners[0][i] = emaxs[i];
        }
    }
    float dist1 = DotProduct(p->normal, corners[0]) - p->dist;
    float dist2 = DotProduct(p->normal, corners[1]) - p->dist;
    int sides = 0;
    if (dist1 >= 0) sides = 1;
    if (dist2 < 0) sides |= 2;
    return sides;
}

int BspFile::BoxLeafnums(const vec3_t mins, const vec3_t maxs, int *list, int listsize, int *topnode, int headnode) const {
    int count = 0;
    int top = -1;
    std::vector<int> stack{headnode};
    while (!stack.empty()) {
        int nodenum = stack.back();
        stack.pop_back();
        while (1) {
            if (nodenum < 0) {
                if (count < listsize) list[count++] = -1 - nodenum;
                break;
            }
            const bsp_node_t &node = nodes[nodenum];
            int s = BoxOnPlaneSide(mins, maxs, &planes[node.planenum]);
            if (s == 1) nodenum = node.children[0];
            else if (s == 2) nodenum = node.children[1];
            else {
                if (top == -1) top = nodenum;
                stack.push_back(node.children[1]);
                nodenum = node.children[0];
            }
        }
    }
    if (topnode) *topnode = top;
    return count;
}

void BspFile::ClusterRow(int cluster, int which, std::vector<uint8_t> &out) const {
    int rowbytes = (numclusters + 7) >> 3;
    out.assign(std::max(rowbytes, 1), 0);
    if (cluster < 0 || cluster >= numclusters || vis.empty()) {
        std::fill(out.begin(), out.end(), 0xff);  // everything visible
        return;
    }
    uint32_t ofs = rd<uint32_t>(&vis[4 + cluster * 8 + which * 4]);
    const uint8_t *in = vis.data() + ofs;
    const uint8_t *end = vis.data() + vis.size();
    int o = 0;
    while (o < rowbytes && in < end) {
        if (*in) {
            out[o++] = *in++;
            continue;
        }
        if (in + 1 >= end) break;
        int c = in[1];
        in += 2;
        while (c-- && o < rowbytes) out[o++] = 0;
    }
}

// --- area portals -----------------------------------------------------------

void BspFile::FloodAreaConnections() {
    floodvalid++;
    int floodnum = 0;
    for (size_t i = 1; i < areas.size(); i++) {
        if (areas[i].floodvalid == floodvalid) continue;
        floodnum++;
        std::vector<int> stack{(int)i};
        while (!stack.empty()) {
            int a = stack.back();
            stack.pop_back();
            bsp_area_t &area = areas[a];
            if (area.floodvalid == floodvalid) continue;
            area.floodnum = floodnum;
            area.floodvalid = floodvalid;
            for (int k = 0; k < area.numareaportals; k++) {
                const bsp_areaportal_t &p = areaportals[area.firstareaportal + k];
                if (p.portalnum >= 0 && p.portalnum < (int)portalopen.size() && portalopen[p.portalnum])
                    stack.push_back(p.otherarea);
            }
        }
    }
}

void BspFile::SetAreaPortalState(int portalnum, bool open) {
    if (portalnum < 0 || portalnum >= (int)portalopen.size()) return;
    portalopen[portalnum] = open;
    FloodAreaConnections();
}

bool BspFile::AreasConnected(int a1, int a2) const {
    if (Cvar_VariableValue("map_noareas")) return true;
    if (a1 < 0 || a2 < 0 || a1 >= (int)areas.size() || a2 >= (int)areas.size()) return false;
    return areas[a1].floodnum == areas[a2].floodnum;
}

void BspFile::WriteAreaBits(int area, std::vector<uint8_t> &out) const {
    int bytes = ((int)areas.size() + 7) >> 3;
    out.assign(bytes, 0);
    for (size_t i = 0; i < areas.size(); i++)
        if (!area || areas[i].floodnum == areas[area].floodnum) out[i >> 3] |= 1 << (i & 7);
}

// --- brush windings -----------------------------------------------------------

struct dvec3 { double x[3]; };
typedef std::vector<dvec3> winding_t;

static winding_t BaseWindingForPlane(const double n[3], double dist) {
    // find the major axis
    int x = -1;
    double max = -1;
    for (int i = 0; i < 3; i++) {
        double v = fabs(n[i]);
        if (v > max) { x = i; max = v; }
    }
    double vup[3] = {0, 0, 0};
    if (x == 2) vup[0] = 1; else vup[2] = 1;
    double v = vup[0] * n[0] + vup[1] * n[1] + vup[2] * n[2];
    for (int i = 0; i < 3; i++) vup[i] -= v * n[i];
    double l = sqrt(vup[0] * vup[0] + vup[1] * vup[1] + vup[2] * vup[2]);
    for (int i = 0; i < 3; i++) vup[i] /= l;
    double org[3], vright[3];
    for (int i = 0; i < 3; i++) org[i] = n[i] * dist;
    vright[0] = vup[1] * n[2] - vup[2] * n[1];
    vright[1] = vup[2] * n[0] - vup[0] * n[2];
    vright[2] = vup[0] * n[1] - vup[1] * n[0];
    const double R = 65536;
    winding_t w(4);
    for (int i = 0; i < 3; i++) {
        w[0].x[i] = org[i] - vright[i] * R + vup[i] * R;
        w[1].x[i] = org[i] + vright[i] * R + vup[i] * R;
        w[2].x[i] = org[i] + vright[i] * R - vup[i] * R;
        w[3].x[i] = org[i] - vright[i] * R - vup[i] * R;
    }
    return w;
}

// keep the part of the winding behind the plane (n . p <= dist)
static void ChopWindingBack(winding_t &w, const double n[3], double dist) {
    const double eps = 0.01;
    size_t c = w.size();
    if (!c) return;
    std::vector<double> d(c);
    std::vector<int> side(c);
    int front = 0, back = 0;
    for (size_t i = 0; i < c; i++) {
        d[i] = w[i].x[0] * n[0] + w[i].x[1] * n[1] + w[i].x[2] * n[2] - dist;
        side[i] = d[i] > eps ? 1 : (d[i] < -eps ? -1 : 0);
        if (side[i] > 0) front++;
        if (side[i] < 0) back++;
    }
    if (!front) return;
    if (!back) { w.clear(); return; }
    winding_t out;
    for (size_t i = 0; i < c; i++) {
        const dvec3 &p1 = w[i];
        if (side[i] <= 0) out.push_back(p1);
        size_t j = (i + 1) % c;
        if (side[i] == 0 || side[j] == 0 || side[i] == side[j]) continue;
        const dvec3 &p2 = w[j];
        double t = d[i] / (d[i] - d[j]);
        dvec3 mid;
        for (int k = 0; k < 3; k++) mid.x[k] = p1.x[k] + t * (p2.x[k] - p1.x[k]);
        out.push_back(mid);
    }
    w = std::move(out);
}

void BspFile::BrushPoints(int brushnum, std::vector<float> &pts) const {
    pts.clear();
    const bsp_brush_t &b = brushes[brushnum];
    for (int i = 0; i < b.numsides; i++) {
        const cplane_t &pl = planes[brushsides[b.firstside + i].planenum];
        double n[3] = {pl.normal[0], pl.normal[1], pl.normal[2]};
        winding_t w = BaseWindingForPlane(n, pl.dist);
        for (int j = 0; j < b.numsides && !w.empty(); j++) {
            if (j == i) continue;
            const cplane_t &p2 = planes[brushsides[b.firstside + j].planenum];
            // skip identical / opposite planes (bevels may duplicate)
            if (&p2 == &pl) continue;
            double n2[3] = {p2.normal[0], p2.normal[1], p2.normal[2]};
            ChopWindingBack(w, n2, p2.dist);
        }
        for (auto &v : w)
            for (int k = 0; k < 3; k++) pts.push_back((float)v.x[k]);
    }
}

// --- narrowphase (cmodel.c) ----------------------------------------------------

void CM_MakeBrush(const BspFile *bsp, int brushnum, CollBrush &out) {
    const bsp_brush_t &b = bsp->brushes[brushnum];
    out.contents = b.contents;
    out.planes.resize(b.numsides);
    out.surfs.resize(b.numsides);
    for (int i = 0; i < b.numsides; i++) {
        const bsp_brushside_t &s = bsp->brushsides[b.firstside + i];
        out.planes[i] = bsp->planes[s.planenum];
        out.surfs[i] = s.texinfo >= 0 && s.texinfo < (int)bsp->texinfo.size()
                           ? const_cast<csurface_t *>(&bsp->texinfo[s.texinfo].surf)
                           : &cm_nullsurface;
    }
}

void CM_MakeBoxBrush(const vec3_t mins, const vec3_t maxs, int contents, CollBrush &out) {
    out.contents = contents;
    out.planes.assign(6, cplane_t{});
    out.surfs.assign(6, &cm_nullsurface);
    for (int i = 0; i < 3; i++) {
        cplane_t &p = out.planes[i * 2];
        VectorClear(p.normal);
        p.normal[i] = 1;
        p.dist = maxs[i];
        SetPlaneType(&p);
        SetPlaneSignbits(&p);
        cplane_t &q = out.planes[i * 2 + 1];
        VectorClear(q.normal);
        q.normal[i] = -1;
        q.dist = -mins[i];
        q.type = PLANE_NON_AXIAL;
        SetPlaneSignbits(&q);
    }
}

void CM_InitTraceWork(TraceWork &tw, const vec3_t start, const vec3_t end, const vec3_t mins, const vec3_t maxs, int brushmask) {
    memset(&tw.trace, 0, sizeof(tw.trace));
    tw.trace.fraction = 1;
    tw.trace.surface = &cm_nullsurface;
    tw.contents = brushmask;
    VectorCopy(start, tw.start);
    VectorCopy(end, tw.end);
    VectorCopy(mins, tw.mins);
    VectorCopy(maxs, tw.maxs);
    tw.ispoint = VectorEmpty(mins) && VectorEmpty(maxs);
    for (int i = 0; i < 3; i++) tw.extents[i] = std::max(-mins[i], maxs[i]);
}

void CM_ClipBoxToBrush(TraceWork &tw, const CollBrush &brush) {
    float enterfrac = -1, leavefrac = 1;
    const cplane_t *clipplane = nullptr;
    csurface_t *leadsurf = nullptr;
    bool getout = false, startout = false;
    int n = (int)brush.planes.size();
    if (!n) return;
    if (!(brush.contents & tw.contents)) return;

    for (int i = 0; i < n; i++) {
        const cplane_t *plane = &brush.planes[i];
        float dist;
        if (!tw.ispoint) {
            vec3_t ofs;
            for (int j = 0; j < 3; j++) ofs[j] = plane->normal[j] < 0 ? tw.maxs[j] : tw.mins[j];
            dist = plane->dist - DotProduct(ofs, plane->normal);
        } else {
            dist = plane->dist;
        }
        float d1 = DotProduct(tw.start, plane->normal) - dist;
        float d2 = DotProduct(tw.end, plane->normal) - dist;
        if (d2 > 0) getout = true;
        if (d1 > 0) startout = true;
        // if completely in front of face, no intersection
        if (d1 > 0 && d2 >= d1) return;
        if (d1 <= 0 && d2 <= 0) continue;
        if (d1 > d2) {  // enter
            float f = (d1 - DIST_EPSILON) / (d1 - d2);
            if (f > enterfrac) {
                enterfrac = f;
                clipplane = plane;
                leadsurf = brush.surfs[i];
            }
        } else {  // leave
            float f = (d1 + DIST_EPSILON) / (d1 - d2);
            if (f < leavefrac) leavefrac = f;
        }
    }

    if (!startout) {  // original point was inside brush
        tw.trace.startsolid = true;
        if (!getout) tw.trace.allsolid = true;
        return;
    }
    if (enterfrac < leavefrac) {
        if (enterfrac > -1 && enterfrac < tw.trace.fraction) {
            if (enterfrac < 0) enterfrac = 0;
            tw.trace.fraction = enterfrac;
            tw.trace.plane = *clipplane;
            tw.trace.surface = leadsurf;
            tw.trace.contents = brush.contents;
        }
    }
}

void CM_TestBoxInBrush(TraceWork &tw, const CollBrush &brush) {
    int n = (int)brush.planes.size();
    if (!n) return;
    if (!(brush.contents & tw.contents)) return;
    for (int i = 0; i < n; i++) {
        const cplane_t *plane = &brush.planes[i];
        vec3_t ofs;
        for (int j = 0; j < 3; j++) ofs[j] = plane->normal[j] < 0 ? tw.maxs[j] : tw.mins[j];
        float dist = plane->dist - DotProduct(ofs, plane->normal);
        float d1 = DotProduct(tw.start, plane->normal) - dist;
        if (d1 > 0) return;  // if completely in front of face, no intersection
    }
    tw.trace.startsolid = tw.trace.allsolid = true;
    tw.trace.fraction = 0;
    tw.trace.contents = brush.contents;
}

bool CM_PointInBrush(const vec3_t p, const CollBrush &brush) {
    if (brush.planes.empty()) return false;
    for (auto &pl : brush.planes)
        if (DotProduct(p, pl.normal) - pl.dist >= 0) return false;
    return true;
}

void CM_FinishTrace(TraceWork &tw) {
    if (tw.trace.fraction == 1) {
        VectorCopy(tw.end, tw.trace.endpos);
    } else {
        for (int i = 0; i < 3; i++) tw.trace.endpos[i] = tw.start[i] + tw.trace.fraction * (tw.end[i] - tw.start[i]);
    }
}
