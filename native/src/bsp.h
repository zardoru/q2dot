#pragma once
#include "q2/q2types.h"
#include <vector>
#include <string>
#include <memory>

struct bsp_texinfo_t {
    float vecs[2][4];
    int flags;
    int value;
    char texture[32];
    int nexttexinfo;
    csurface_t surf;  // what traces return (name truncated to 16 like vanilla)
    int numframes;    // animation chain length
};

struct bsp_node_t {
    int planenum;
    int children[2];  // negative = -(leaf+1)
    short mins[3], maxs[3];
    unsigned short firstface, numfaces;
};

struct bsp_leaf_t {
    int contents;
    int cluster;
    int area;
    short mins[3], maxs[3];
    unsigned short firstleafface, numleaffaces;
    unsigned short firstleafbrush, numleafbrushes;
};

struct bsp_brushside_t {
    int planenum;
    int texinfo;  // -1 = none
};

struct bsp_brush_t {
    int firstside, numsides;
    int contents;
};

struct bsp_model_t {
    vec3_t mins, maxs, origin;
    int headnode;
    int firstface, numfaces;
    std::vector<int> brushes;  // brushes reachable from headnode
};

struct bsp_face_t {
    int planenum, side;
    int firstedge, numedges;
    int texinfo;
    byte styles[4];
    int lightofs;
    // BSPX DECOUPLED_LM (rerelease maps): own lightmap size and projection
    bool decoupled = false;
    int lm_w = 0, lm_h = 0;
    float lm_vecs[2][4] = {};
};

struct bsp_area_t {
    int numareaportals, firstareaportal;
    int floodnum, floodvalid;
};

struct bsp_areaportal_t {
    int portalnum, otherarea;
};

struct BspFile {
    std::string name;
    uint32_t checksum = 0;
    std::string entitystring;

    std::vector<cplane_t> planes;
    std::vector<bsp_texinfo_t> texinfo;
    std::vector<bsp_node_t> nodes;
    std::vector<bsp_leaf_t> leafs;
    std::vector<unsigned short> leafbrushes;
    std::vector<unsigned short> leaffaces;
    std::vector<bsp_brush_t> brushes;
    std::vector<bsp_brushside_t> brushsides;
    std::vector<bsp_model_t> models;
    std::vector<bsp_area_t> areas;
    std::vector<bsp_areaportal_t> areaportals;
    std::vector<bool> portalopen;
    std::vector<uint8_t> vis;
    int numclusters = 0;

    // render data
    std::vector<float> vertexes;  // xyz
    std::vector<int> surfedges;
    std::vector<unsigned short> edges;  // pairs
    std::vector<bsp_face_t> faces;
    std::vector<uint8_t> lighting;

    // BSPX LIGHTGRID_OCTREE (rerelease maps): light for models
    struct lightgrid_t {
        vec3_t scale{}, mins{};
        uint32_t numstyles = 0, rootnode = 0;
        struct node_t { uint32_t point[3], children[8]; };
        struct leaf_t { uint32_t mins[3], size[3], numsamples, firstsample; };
        std::vector<node_t> nodes;
        std::vector<leaf_t> leafs;
        std::vector<uint8_t> samples;  // numstyles * (style, r, g, b) per sample; style 255 = unused/occluded
        // returns the numstyles*4 bytes of a sample, or null if occluded/outside
        const uint8_t *Lookup(const uint32_t p[3]) const;
    } lightgrid;

    // queries
    int PointLeafnum(const vec3_t p, int headnode = 0) const;
    int BoxLeafnums(const vec3_t mins, const vec3_t maxs, int *list, int listsize, int *topnode, int headnode = 0) const;
    int LeafCluster(int leaf) const { return leafs[leaf].cluster; }
    int LeafArea(int leaf) const { return leafs[leaf].area; }
    void ClusterRow(int cluster, int which, std::vector<uint8_t> &out) const;  // 0 = PVS, 1 = PHS
    int PointContents(const vec3_t p, int headnode = 0) const;

    // area portals
    int floodvalid = 0;
    void SetAreaPortalState(int portalnum, bool open);
    bool AreasConnected(int a1, int a2) const;
    void FloodAreaConnections();
    void WriteAreaBits(int area, std::vector<uint8_t> &out) const;

    // brush geometry (convex hull points for physics shapes)
    void BrushPoints(int brushnum, std::vector<float> &pts) const;
    // inline model index from "*N"
    int InlineModel(const char *name) const;
};

std::shared_ptr<BspFile> BSP_Load(const char *name);

// ---------------------------------------------------------------------------
// Exact Quake II box/brush clipping (cmodel.c), used as the narrowphase on
// candidates returned by the Godot physics broadphase.
struct TraceWork {
    vec3_t start, end;
    vec3_t mins, maxs;
    vec3_t extents;
    vec3_t offsets[8];
    bool ispoint;
    int contents;  // mask
    trace_t trace;
    int checkcount;
};

// flat brush view: planes and surfaces per side
struct CollBrush {
    int contents = 0;
    std::vector<cplane_t> planes;
    std::vector<csurface_t *> surfs;
};

void CM_InitTraceWork(TraceWork &tw, const vec3_t start, const vec3_t end, const vec3_t mins, const vec3_t maxs, int brushmask);
void CM_ClipBoxToBrush(TraceWork &tw, const CollBrush &brush);
void CM_TestBoxInBrush(TraceWork &tw, const CollBrush &brush);
bool CM_PointInBrush(const vec3_t p, const CollBrush &brush);
void CM_FinishTrace(TraceWork &tw);
void CM_MakeBrush(const BspFile *bsp, int brushnum, CollBrush &out);
void CM_MakeBoxBrush(const vec3_t mins, const vec3_t maxs, int contents, CollBrush &out);

extern csurface_t cm_nullsurface;
