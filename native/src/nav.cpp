// Port of q2repro src/server/nav.c (KEX navigation nodes). Same file format,
// node/link rules and A*; the open set is a binary heap instead of a sorted list.
#include "nav.h"

#include <algorithm>
#include <cmath>
#include <queue>
#include <vector>

#include "common.h"
#include "files.h"
#include "server.h"

namespace {

enum : uint16_t {
    NodeFlag_Teleporter = BIT(0),
    NodeFlag_Pusher = BIT(1),
    NodeFlag_Elevator = BIT(2),
    NodeFlag_Ladder = BIT(3),
    NodeFlag_UnderWater = BIT(4),
    NodeFlag_CheckForHazard = BIT(5),
    NodeFlag_CheckHasFloor = BIT(6),
    NodeFlag_CheckInSolid = BIT(7),
    NodeFlag_NoMonsters = BIT(8),
    NodeFlag_Crouch = BIT(9),
    NodeFlag_NoPOI = BIT(10),
    NodeFlag_CheckInLiquid = BIT(11),
    NodeFlag_CheckDoorLinks = BIT(12),
    NodeFlag_Disabled = BIT(13),
    NodeFlag_Conditional = NodeFlag_CheckDoorLinks | NodeFlag_CheckForHazard | NodeFlag_CheckHasFloor | NodeFlag_CheckInLiquid |
                           NodeFlag_CheckInSolid,
};
enum : uint8_t {
    NavLinkType_Walk,
    NavLinkType_LongJump,
    NavLinkType_Teleport,
    NavLinkType_WalkOffLedge,
    NavLinkType_Pusher,
    NavLinkType_BarrierJump,
    NavLinkType_Elevator,
    NavLinkType_Train,
    NavLinkType_Manual_LongJump,
    NavLinkType_Crouch,
    NavLinkType_Ladder,
    NavLinkType_Manual_BarrierJump,
    NavLinkType_PivotAndJump,
    NavLinkType_RocketJump,
};
enum { NavLinkFlag_AllTeams = BIT(0) | BIT(1) };

struct nav_traversal_t {
    vec3_t funnel, start, end, ladder_plane;
};
struct nav_edict_t;
struct nav_link_t {
    int target;
    uint8_t type, flags;
    int traversal = -1;  // index or -1
    int edict = -1;      // index or -1
};
struct nav_node_t {
    uint16_t flags;
    int num_links, first_link;
    int radius;
    vec3_t origin;
};
struct nav_edict_t {
    int link;
    int model = 0;
    vec3_t mins, maxs;
    const edict_t *game_edict = nullptr;
};

struct {
    bool loaded = false;
    std::string filename;
    float heuristic = 1;
    std::vector<nav_node_t> nodes;
    std::vector<nav_link_t> links;
    std::vector<nav_traversal_t> traversals;
    std::vector<nav_edict_t> edicts;
    std::vector<int> conditional;
    std::vector<const edict_t *> registered;
    bool setup_entities = false;
    int frame = 0;
    // A* scratch
    std::vector<float> g;
    std::vector<int> came_from;
} nav;

int nav_stats[PathReturnCode_MissingWalkOrSwimFlag + 1];
constexpr int NAV_VERSION_2 = 2, NAV_VERSION_3 = 3, NAV_VERSION_4 = 4, NAV_VERSION_6 = 6;
constexpr float PATH_POINT_TOO_CLOSE = 64, NavFloorDistance = 96;

struct Reader {
    const uint8_t *p, *end;
    bool ok = true;
    template <typename T> T get() {
        T v{};
        if (p + sizeof(T) > end) {
            ok = false;
            return v;
        }
        memcpy(&v, p, sizeof(T));
        p += sizeof(T);
        return v;
    }
    void vec(vec3_t v) {
        for (int i = 0; i < 3; i++) v[i] = get<float>();
    }
};

float Dist(const vec3_t a, const vec3_t b) {
    vec3_t d;
    VectorSubtract(a, b, d);
    return VectorLength(d);
}
float Dist2D(const vec3_t a, const vec3_t b) { return sqrtf((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1])); }

bool NodeAccessible(const PathRequest *req, const nav_node_t &node) {
    if (node.flags & NodeFlag_Disabled) return false;
    if (req->nodeSearch.ignoreNodeFlags) return !(node.flags & NodeFlag_NoPOI);
    if (node.flags & (NodeFlag_NoMonsters | NodeFlag_Crouch | NodeFlag_Ladder | NodeFlag_Pusher | NodeFlag_Teleporter)) return false;
    uint32_t ws = req->pathFlags & (PathFlags_Walk | PathFlags_Water);
    if ((node.flags & NodeFlag_UnderWater) && ws == PathFlags_Walk) return false;
    if (!(node.flags & NodeFlag_UnderWater) && ws == PathFlags_Water) return false;
    if (!(req->pathFlags & PathFlags_Elevator) && (node.flags & NodeFlag_Elevator)) return false;
    return true;
}

bool LinkAccessible(const PathRequest *req, const nav_node_t &node, const nav_link_t &link) {
    const nav_node_t &target = nav.nodes[link.target];
    if (!req->nodeSearch.ignoreNodeFlags) {
        bool entity_traversal = false;
        if (req->pathFlags == PathFlags_Water) {
            if (link.type != NavLinkType_Walk) return false;
        } else if (link.type == NavLinkType_Elevator) {
            if (!(req->pathFlags & PathFlags_Elevator)) return false;
            entity_traversal = true;
        } else if (link.type == NavLinkType_WalkOffLedge) {
            if (!(req->pathFlags & PathFlags_WalkOffLedge)) return false;
            if (req->traversals.dropHeight > 0 && target.origin[2] < node.origin[2] - req->traversals.dropHeight) return false;
        } else if (link.type == NavLinkType_LongJump) {
            if (!(req->pathFlags & PathFlags_LongJump)) return false;
        } else if (link.type == NavLinkType_BarrierJump) {
            // q2repro tests NavLinkType_BarrierJump (5) here, a typo for the path flag
            if (!(req->pathFlags & PathFlags_BarrierJump)) return false;
            if (req->traversals.jumpHeight > 0 && target.origin[2] > node.origin[2] + req->traversals.jumpHeight) return false;
        }
        if (link.edict >= 0 && !entity_traversal) return false;
    }
    return NodeAccessible(req, target);
}

int ClosestNodeTo(const vec3_t p, const PathRequest *req) {
    float best = INFINITY;
    int c = -1;
    float minH = req->nodeSearch.minHeight > 0 ? req->nodeSearch.minHeight : 64;
    float maxH = req->nodeSearch.maxHeight > 0 ? req->nodeSearch.maxHeight : 64;
    float radius = req->nodeSearch.radius > 0 ? req->nodeSearch.radius : 512;  // q2repro reads maxHeight here
    bool waterOnly = req->pathFlags == PathFlags_Water;
    for (size_t i = 0; i < nav.nodes.size(); i++) {
        const nav_node_t &n = nav.nodes[i];
        if (!req->nodeSearch.ignoreNodeFlags) {
            if (n.flags & (NodeFlag_Disabled | NodeFlag_Pusher | NodeFlag_Teleporter | NodeFlag_Ladder | NodeFlag_Crouch | NodeFlag_NoMonsters))
                continue;
            if (waterOnly && !(n.flags & NodeFlag_UnderWater)) continue;
        }
        if (n.origin[2] < p[2] - minH || n.origin[2] > p[2] + maxH) continue;
        float l = Dist2D(p, n.origin);
        if (l > radius || l > best) continue;
        vec3_t end = {n.origin[0], n.origin[1], n.origin[2] + 32};
        trace_t tr = SV_Trace(p, nullptr, nullptr, end, nullptr, MASK_SOLID | CONTENTS_PLAYERCLIP | CONTENTS_MONSTERCLIP);
        if (tr.fraction < 1) continue;
        best = l;
        c = (int)i;
    }
    return c;
}

const nav_link_t *GetLink(int a, int b) {
    const nav_node_t &n = nav.nodes[a];
    for (int i = 0; i < n.num_links; i++)
        if (nav.links[n.first_link + i].target == b) return &nav.links[n.first_link + i];
    return nullptr;
}

bool NodeReached(const vec3_t pos, const nav_node_t &n) {
    return Dist2D(n.origin, pos) <= n.radius && fabsf(n.origin[2] - pos[2]) <= 64;
}

void PushPathPoint(PathInfo *info, const PathRequest *req, const vec3_t p) {
    if (info->numPathPoints < req->pathPoints.count) VectorCopy(p, req->pathPoints.posArray[info->numPathPoints]);
    info->numPathPoints++;
}

void ReachedGoal(PathInfo *info, const PathRequest *req, int current) {
    // q2repro's went_to: the came_from of each step, i.e. start ... node before current
    std::vector<int> went_to;
    for (int n = current; nav.came_from[n] != -1; n = nav.came_from[n]) went_to.push_back(nav.came_from[n]);
    std::reverse(went_to.begin(), went_to.end());
    int64_t num_points = (int64_t)went_to.size();
    int64_t first = 0;
    const nav_link_t *link = nullptr;
    if (num_points > 1) {
        link = GetLink(went_to[0], went_to[1]);
        if (link && !req->nodeSearch.ignoreNodeFlags && (link->type == NavLinkType_Walk || link->type == NavLinkType_Crouch)) {
            const nav_node_t &a = nav.nodes[went_to[0]], &b = nav.nodes[went_to[1]];
            if (NodeReached(req->start, a)) {
                first++;
            } else {
                vec3_t d = {b.origin[0] - a.origin[0], b.origin[1] - a.origin[1], 0};
                VectorNormalize(d);
                vec3_t o;
                VectorMA(a.origin, (float)a.radius, d, o);
                vec3_t pd = {b.origin[0] - o[0], b.origin[1] - o[1], 0};
                if (DotProduct(d, pd) > 0) first++;
            }
        }
    }
    if (req->pathPoints.count) {
        if (Dist(req->start, nav.nodes[went_to[first]].origin) > PATH_POINT_TOO_CLOSE) PushPathPoint(info, req, req->start);
        for (int64_t p = first; p < num_points; p++) PushPathPoint(info, req, nav.nodes[went_to[p]].origin);
        if (Dist(req->goal, nav.nodes[went_to[num_points - 1]].origin) > PATH_POINT_TOO_CLOSE) PushPathPoint(info, req, req->goal);
    }
    if (req->nodeSearch.ignoreNodeFlags) {
        info->returnCode = PathReturnCode_RawPathFound;
        return;
    }
    if (link && link->traversal >= 0) {
        VectorCopy(nav.traversals[link->traversal].start, info->firstMovePoint);
        VectorCopy(nav.traversals[link->traversal].end, info->secondMovePoint);
        info->returnCode = PathReturnCode_TraversalPending;
        return;
    }
    VectorCopy(nav.nodes[went_to[first]].origin, info->firstMovePoint);
    if (first + 1 < num_points)
        VectorCopy(nav.nodes[went_to[first + 1]].origin, info->secondMovePoint);
    else
        VectorCopy(req->goal, info->secondMovePoint);
    info->returnCode = PathReturnCode_InProgress;
}

PathInfo FindPath(const PathRequest *req) {
    PathInfo info{};
    if (!nav.loaded) return info.returnCode = PathReturnCode_NoNavAvailable, info;
    if (!(req->pathFlags & (PathFlags_Walk | PathFlags_Water))) return info.returnCode = PathReturnCode_MissingWalkOrSwimFlag, info;
    int start = ClosestNodeTo(req->start, req);
    if (start < 0) return info.returnCode = PathReturnCode_NoStartNode, info;
    int goal = ClosestNodeTo(req->goal, req);
    if (goal < 0) return info.returnCode = PathReturnCode_NoGoalNode, info;
    if (start == goal || Dist(req->start, nav.nodes[goal].origin) <= req->moveDist)
        return info.returnCode = PathReturnCode_ReachedGoal, info;
    if (!req->nodeSearch.ignoreNodeFlags) {
        if (SV_PointContents(req->start) & MASK_SOLID) return info.returnCode = PathReturnCode_InvalidStart, info;
        if (SV_PointContents(req->goal) & MASK_SOLID) return info.returnCode = PathReturnCode_InvalidGoal, info;
    }
    size_t n = nav.nodes.size();
    nav.g.assign(n, INFINITY);
    nav.came_from.assign(n, -1);
    auto h = [&](int i) { return Dist(nav.nodes[goal].origin, nav.nodes[i].origin); };
    using item = std::pair<float, int>;
    std::priority_queue<item, std::vector<item>, std::greater<item>> open;
    nav.g[start] = 0;
    open.push({h(start), start});
    info.returnCode = PathReturnCode_NoPathFound;
    while (!open.empty()) {
        auto [f, cur] = open.top();
        open.pop();
        if (f > nav.g[cur] + h(cur) + 1e-3f) continue;  // stale entry
        if (cur == goal) {
            ReachedGoal(&info, req, cur);
            break;
        }
        const nav_node_t &cn = nav.nodes[cur];
        for (int i = 0; i < cn.num_links; i++) {
            const nav_link_t &link = nav.links[cn.first_link + i];
            if (!LinkAccessible(req, cn, link)) continue;
            float w = link.type == NavLinkType_Teleport ? 1.0f : Dist(cn.origin, nav.nodes[link.target].origin) * nav.heuristic;
            float tg = nav.g[cur] + w;
            if (tg >= nav.g[link.target]) continue;
            nav.came_from[link.target] = cur;
            nav.g[link.target] = tg;
            open.push({tg + h(link.target), link.target});
        }
    }
    return info;
}

void NodeBounds(const nav_node_t &n, vec3_t mins, vec3_t maxs, vec3_t origin) {
    VectorSet(mins, -16, -16, -24);
    VectorSet(maxs, 16, 16, (n.flags & NodeFlag_Crouch) ? 4 : 32);
    VectorCopy(n.origin, origin);
    origin[2] += 24;
}

void UpdateConditionalNode(nav_node_t &node) {
    node.flags &= ~NodeFlag_Disabled;
    vec3_t mins, maxs, origin;
    NodeBounds(node, mins, maxs, origin);
    if (node.flags & NodeFlag_CheckInSolid) {
        trace_t tr = SV_Trace(origin, mins, maxs, origin, nullptr, MASK_SOLID);
        if (tr.startsolid || tr.allsolid) return (void)(node.flags |= NodeFlag_Disabled);
    }
    if (node.flags & NodeFlag_CheckInLiquid) {
        trace_t tr = SV_Trace(origin, mins, maxs, origin, nullptr, MASK_WATER);
        if (!(tr.startsolid || tr.allsolid)) return (void)(node.flags |= NodeFlag_Disabled);
    }
    if (node.flags & NodeFlag_CheckForHazard) {
        trace_t tr = SV_Trace(origin, mins, maxs, origin, nullptr, CONTENTS_SLIME | CONTENTS_LAVA);
        if (tr.startsolid || tr.allsolid) return (void)(node.flags |= NodeFlag_Disabled);
        vec3_t absmin, absmax;
        VectorAdd(origin, mins, absmin);
        VectorAdd(origin, maxs, absmax);
        for (const edict_t *e : nav.registered) {
            if (!e || !(e->sv.ent_flags & SVFL_TRAP_DANGER)) continue;
            if (e->s.renderfx & RF_BEAM) {
                if (e->svflags & SVF_NOCLIENT) continue;
                if (IntersectBoundLine(absmin, absmax, e->s.origin, e->s.old_origin)) return (void)(node.flags |= NodeFlag_Disabled);
            } else if (e->solid == SOLID_TRIGGER) {
                if (IntersectBounds(e->absmin, e->absmax, absmin, absmax)) return (void)(node.flags |= NodeFlag_Disabled);
            }
        }
    }
    if (node.flags & NodeFlag_CheckHasFloor) {
        vec3_t fmins = {mins[0], mins[1], 0}, fmaxs = {maxs[0], maxs[1], 0};
        vec3_t end = {origin[0], origin[1], origin[2] - NavFloorDistance};
        trace_t tr = SV_Trace(origin, fmins, fmaxs, end, nullptr, MASK_SOLID);
        if (tr.fraction == 1) return (void)(node.flags |= NodeFlag_Disabled);
    }
    if (node.flags & NodeFlag_CheckDoorLinks) {
        for (int i = 0; i < node.num_links; i++) {
            const nav_link_t &l = nav.links[node.first_link + i];
            if (l.edict < 0) continue;
            const edict_t *ge_ = nav.edicts[l.edict].game_edict;
            if (ge_ && ge_->inuse && (ge_->sv.ent_flags & SVFL_IS_LOCKED_DOOR)) return (void)(node.flags |= NodeFlag_Disabled);
        }
    }
}

void SetupEntities() {
    nav.setup_entities = true;
    for (size_t i = 0; i < nav.edicts.size(); i++) {
        nav_edict_t &e = nav.edicts[i];
        for (int n = 0; n < ge->num_edicts; n++) {
            edict_t *g = EDICT_NUM(n);
            if (!g->inuse || g->s.modelindex != e.model) continue;
            if (!g->sv.classname || !*g->sv.classname) continue;  // only map-spawned entities
            e.game_edict = g;
            break;
        }
        if (!e.game_edict) Com_DPrintf("Nav entity %zu appears to be missing (needs entity with model %i)\n", i, e.model);
    }
}

}  // namespace

void Nav_Unload() { nav = {}; }

void Nav_Init() {
    Cmd_AddCommand("nav_stats", [] {
        static const char *names[] = {"ReachedGoal", "ReachedPathEnd", "TraversalPending", "RawPathFound", "InProgress",
                                      "StartPathErrors", "InvalidStart", "InvalidGoal", "NoNavAvailable", "NoStartNode",
                                      "NoGoalNode", "NoPathFound", "MissingWalkOrSwimFlag"};
        Com_Printf("nav %s: %zu nodes\n", nav.loaded ? nav.filename.c_str() : "(none)", nav.nodes.size());
        for (int i = 0; i <= PathReturnCode_MissingWalkOrSwimFlag; i++)
            if (nav_stats[i]) Com_Printf("  %-22s %i\n", names[i], nav_stats[i]);
    });
}

void Nav_Load(const char *map_name) {
    Nav_Unload();
    nav.filename = std::string("bots/navigation/") + map_name + ".nav";
    std::vector<uint8_t> buf;
    if (!FS_LoadFile(nav.filename.c_str(), buf)) return;
    Reader r{buf.data(), buf.data() + buf.size()};
    const char *err = nullptr;
    int v = 0;
    int nn, nl, nt;
    if (memcmp(buf.data(), "NAV3", std::min<size_t>(4, buf.size())) || buf.size() < 4) {
        err = "bad magic";
        goto fail;
    }
    r.get<int32_t>();
    v = r.get<int32_t>();
    if (v > NAV_VERSION_6) {
        err = "bad version";
        goto fail;
    }
    nn = r.get<int32_t>();
    nl = r.get<int32_t>();
    nt = r.get<int32_t>();
    nav.heuristic = r.get<float>();
    if (!r.ok || nn <= 0 || nn > 32767 || nl < 0 || nt < 0) {
        err = "bad header";
        goto fail;
    }
    nav.nodes.resize(nn);
    nav.links.resize(nl);
    nav.traversals.resize(nt);
    for (int i = 0; i < nn; i++) {
        nav_node_t &n = nav.nodes[i];
        n.flags = r.get<uint16_t>();
        n.num_links = r.get<int16_t>();
        n.first_link = r.get<int16_t>();
        n.radius = r.get<int16_t>();
        if (n.first_link < 0 || n.num_links < 0 || n.first_link + n.num_links > nl) {
            err = "bad node link extents";
            goto fail;
        }
        if (n.flags & NodeFlag_Conditional) nav.conditional.push_back(i);
    }
    for (auto &n : nav.nodes) r.vec(n.origin);
    for (auto &l : nav.links) {
        l.target = r.get<int16_t>();
        l.type = r.get<uint8_t>();
        l.flags = r.get<uint8_t>();
        if (v < NAV_VERSION_3) l.flags = NavLinkFlag_AllTeams;
        else if (v < NAV_VERSION_6) l.flags &= ~(BIT(2) | BIT(3));
        l.traversal = r.get<int16_t>();
        if (l.target < 0 || l.target >= nn || l.traversal >= nt) {
            err = "bad link";
            goto fail;
        }
    }
    for (auto &t : nav.traversals) {
        r.vec(t.funnel);
        r.vec(t.start);
        r.vec(t.end);
        if (v >= NAV_VERSION_4) r.vec(t.ladder_plane);
    }
    {
        int ne = r.get<int32_t>();
        if (ne < 0 || ne > MAX_EDICTS) {
            err = "bad edict count";
            goto fail;
        }
        nav.edicts.resize(ne);
        for (int i = 0; i < ne; i++) {
            nav_edict_t &e = nav.edicts[i];
            e.link = r.get<int16_t>();
            if (e.link < 0 || e.link >= nl) {
                err = "bad edict link";
                goto fail;
            }
            nav.links[e.link].edict = i;
            if (v >= NAV_VERSION_2) e.model = r.get<int32_t>();
            r.vec(e.mins);
            r.vec(e.maxs);
        }
    }
    if (!r.ok) {
        err = "truncated";
        goto fail;
    }
    nav.loaded = true;
    Com_Printf("Navigation %s: %zu nodes, %zu links, %zu traversals, %zu entities\n", nav.filename.c_str(), nav.nodes.size(),
               nav.links.size(), nav.traversals.size(), nav.edicts.size());
    return;
fail:
    Com_Printf("Couldn't load navigation file %s: %s\n", nav.filename.c_str(), err);
    Nav_Unload();
}

void Nav_Frame() {
    if (!nav.loaded) return;
    nav.frame++;
    if (nav.frame > 1000 / std::max(1, svs.frame_ms) && !nav.setup_entities) SetupEntities();  // after a second, like q2repro
    for (int i : nav.conditional) UpdateConditionalNode(nav.nodes[i]);
}

bool Nav_GetPathToGoal(const PathRequest *request, PathInfo *info) {
    PathInfo result = FindPath(request);
    if (result.returnCode >= 0 && result.returnCode <= PathReturnCode_MissingWalkOrSwimFlag) nav_stats[result.returnCode]++;
    if (info) *info = result;
    return result.returnCode < PathReturnCode_StartPathErrors;
}

void Nav_RegisterEdict(const edict_t *e) {
    for (auto &r : nav.registered)
        if (r == e) return;
    for (auto &r : nav.registered)
        if (!r) return (void)(r = e);
    nav.registered.push_back(e);
}

void Nav_UnRegisterEdict(const edict_t *e) {
    for (auto &ne : nav.edicts)
        if (ne.game_edict == e) ne.game_edict = nullptr;
    for (auto &r : nav.registered)
        if (r == e) r = nullptr;
    while (!nav.registered.empty() && !nav.registered.back()) nav.registered.pop_back();
}
