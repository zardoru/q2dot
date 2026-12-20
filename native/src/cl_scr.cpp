// HUD: layout program interpreter (cl_scrn.c), inventory, centerprint, notify.
#include "cl_local.h"
#include "common.h"
#include "refresh.h"

#include <algorithm>
#include <deque>

extern uint32_t d_8to24table[256];
static cvar_t *scr_damage_indicators, *scr_damage_indicator_time, *scr_pois;

static cvar_t *crosshair, *scr_centertime, *cl_drawhud;
static std::string centerstring;
static double centertime_end;
static std::deque<std::pair<std::string, double>> notify_lines;
static std::string notify_partial;
static int vid_w = 640, vid_h = 480;

void SCR_Init() {
    crosshair = Cvar_Get("crosshair", "1", CVAR_ARCHIVE);
    scr_damage_indicators = Cvar_Get("scr_damage_indicators", "1", 0);
    scr_damage_indicator_time = Cvar_Get("scr_damage_indicator_time", "1000", 0);
    scr_pois = Cvar_Get("scr_pois", "1", 0);
    Cmd_AddCommand("scr_testdamage", [] {
        // debug: an indicator from world yaw <yaw> (default: behind the view)
        float yaw = Cmd_Argc() > 1 ? (float)atof(Cmd_Argv(1)) : cl.predicted_angles[YAW] + 180;
        int dmg = Cmd_Argc() > 2 ? atoi(Cmd_Argv(2)) : 20;
        vec3_t color = {1, 0, 0};
        // dir points from the attacker to the player, like the game's (player - from)
        vec3_t dir = {-cosf(DEG2RAD(yaw)), -sinf(DEG2RAD(yaw)), 0};
        SCR_AddToDamageDisplay(dmg, color, dir);
    });
    scr_centertime = Cvar_Get("scr_centertime", "2.5", 0);
    cl_drawhud = Cvar_Get("cl_drawhud", "1", CVAR_ARCHIVE);
}

void SCR_CenterPrint(const char *s) {
    centerstring = s;
    centertime_end = cls.realtime + scr_centertime->value * 1000.0;
    Com_Printf("\n%s\n", s);
}

void CL_AddNotify(const char *s) {
    notify_partial += s;
    size_t nl;
    while ((nl = notify_partial.find('\n')) != std::string::npos) {
        notify_lines.push_back({notify_partial.substr(0, nl), cls.realtime});
        notify_partial.erase(0, nl + 1);
        while (notify_lines.size() > 4) notify_lines.pop_front();
    }
}

static int Pic(const char *name) { return R_RegisterPic(name); }

static void DrawHUDString(const char *string, int x, int y, int centerwidth, int xr) {
    int margin = x;
    while (*string) {
        char line[1024];
        int width = 0;
        while (*string && *string != '\n' && width < 1023) line[width++] = *string++;
        line[width] = 0;
        x = centerwidth ? margin + (centerwidth - width * 8) / 2 : margin;
        for (int i = 0; i < width; i++, x += 8) R_DrawChar(x, y, (unsigned char)line[i] ^ xr);
        if (*string) {
            string++;
            x = margin;
            y += 8;
        }
    }
}

static void SCR_DrawField(int x, int y, int color, int width, int value) {
    static const char *nums[2][11] = {
        {"num_0", "num_1", "num_2", "num_3", "num_4", "num_5", "num_6", "num_7", "num_8", "num_9", "num_minus"},
        {"anum_0", "anum_1", "anum_2", "anum_3", "anum_4", "anum_5", "anum_6", "anum_7", "anum_8", "anum_9", "anum_minus"}};
    if (width < 1) return;
    if (width > 5) width = 5;
    char num[16];
    snprintf(num, sizeof(num), "%i", value);
    int l = (int)strlen(num);
    if (l > width) l = width;
    x += 2 + 16 * (width - l);
    for (const char *p = num; *p && l; p++, l--, x += 16) {
        int frame = (*p == '-') ? 10 : *p - '0';
        R_DrawPic(x, y, Pic(nums[color][frame]));
    }
}

static void SCR_ExecuteLayoutString(const char *s) {
    if (!s || !s[0]) return;
    const short *stats = cl.frame.ps.stats;
    int x = 0, y = 0, width = 3;
    while (s) {
        const char *token = COM_Parse(&s);
        if (!token[0]) break;
        std::string t = token;
        auto next = [&]() { return std::string(COM_Parse(&s)); };
        if (t == "xl") { x = atoi(next().c_str()); continue; }
        if (t == "xr") { x = vid_w + atoi(next().c_str()); continue; }
        if (t == "xv") { x = vid_w / 2 - 160 + atoi(next().c_str()); continue; }
        if (t == "yt") { y = atoi(next().c_str()); continue; }
        if (t == "yb") { y = vid_h + atoi(next().c_str()); continue; }
        if (t == "yv") { y = vid_h / 2 - 120 + atoi(next().c_str()); continue; }
        if (t == "pic") {
            int idx = atoi(next().c_str());
            if (idx < 0 || idx >= MAX_STATS) continue;
            int value = stats[idx];
            if (value < 0 || value >= cl.csr->max_images) continue;
            if (!cl.configstrings[cl.csr->images + value].empty()) R_DrawPic(x, y, Pic(cl.configstrings[cl.csr->images + value].c_str()));
            continue;
        }
        if (t == "client") {
            x = vid_w / 2 - 160 + atoi(next().c_str());
            y = vid_h / 2 - 120 + atoi(next().c_str());
            int value = atoi(next().c_str());
            int score = atoi(next().c_str());
            int ping = atoi(next().c_str());
            int time = atoi(next().c_str());
            if (value < 0 || value >= MAX_CLIENTS) continue;
            clientinfo_t &ci = cl.clientinfo[value];
            R_DrawString(x + 32, y, ci.name.c_str(), true);
            R_DrawString(x + 32, y + 8, "Score: ");
            R_DrawString(x + 32 + 7 * 8, y + 8, va("%i", score), true);
            R_DrawString(x + 32, y + 16, va("Ping:  %i", ping));
            R_DrawString(x + 32, y + 24, va("Time:  %i", time));
            continue;
        }
        if (t == "ctf") {
            x = vid_w / 2 - 160 + atoi(next().c_str());
            y = vid_h / 2 - 120 + atoi(next().c_str());
            int value = atoi(next().c_str());
            int score = atoi(next().c_str());
            int ping = atoi(next().c_str());
            if (ping > 999) ping = 999;
            if (value < 0 || value >= MAX_CLIENTS) continue;
            R_DrawString(x, y, va("%3d %3d %-12.12s", score, ping, cl.clientinfo[value].name.c_str()), value == cl.playernum);
            continue;
        }
        if (t == "picn") { R_DrawPic(x, y, Pic(next().c_str())); continue; }
        if (t == "num") {
            width = atoi(next().c_str());
            int idx = atoi(next().c_str());
            if (idx >= 0 && idx < MAX_STATS) SCR_DrawField(x, y, 0, width, stats[idx]);
            continue;
        }
        if (t == "hnum") {
            int value = stats[STAT_HEALTH], color;
            if (value > 25) color = 0;
            else if (value > 0) color = (cl.frame.serverframe >> 2) & 1;
            else color = 1;
            if (stats[STAT_FLASHES] & 1) R_DrawPic(x, y, Pic("field_3"));
            SCR_DrawField(x, y, color, 3, value);
            continue;
        }
        if (t == "anum") {
            int value = stats[STAT_AMMO], color;
            if (value > 5) color = 0;
            else if (value >= 0) color = (cl.frame.serverframe >> 2) & 1;
            else continue;
            if (stats[STAT_FLASHES] & 4) R_DrawPic(x, y, Pic("field_3"));
            SCR_DrawField(x, y, color, 3, value);
            continue;
        }
        if (t == "rnum") {
            int value = stats[STAT_ARMOR];
            if (value < 1) continue;
            if (stats[STAT_FLASHES] & 2) R_DrawPic(x, y, Pic("field_3"));
            SCR_DrawField(x, y, 0, 3, value);
            continue;
        }
        if (t == "stat_string") {
            int idx = atoi(next().c_str());
            if (idx < 0 || idx >= MAX_STATS) continue;
            int index = stats[idx];
            if (index < 0 || index >= cl.csr->end) continue;
            R_DrawString(x, y, cl.configstrings[index].c_str());
            continue;
        }
        if (t == "cstring") { DrawHUDString(next().c_str(), x, y, 320, 0); continue; }
        if (t == "string") { R_DrawString(x, y, next().c_str()); continue; }
        if (t == "cstring2") { DrawHUDString(next().c_str(), x, y, 320, 0x80); continue; }
        if (t == "string2") { R_DrawString(x, y, next().c_str(), true); continue; }
        if (t == "if") {
            int idx = atoi(next().c_str());
            int value = (idx >= 0 && idx < MAX_STATS) ? stats[idx] : 0;
            if (!value) {
                while (s) {
                    const char *tk = COM_Parse(&s);
                    if (!strcmp(tk, "endif")) break;
                }
            }
            continue;
        }
    }
}

static void CL_DrawInventory() {
    const int DISPLAY_ITEMS = 17;
    int selected = cl.frame.ps.stats[STAT_SELECTED_ITEM];
    int index[MAX_ITEMS], num = 0, selected_num = 0;
    for (int i = 0; i < MAX_ITEMS; i++) {
        if (i == selected) selected_num = num;
        if (cl.inventory[i]) index[num++] = i;
    }
    int top = selected_num - DISPLAY_ITEMS / 2;
    if (num - top < DISPLAY_ITEMS) top = num - DISPLAY_ITEMS;
    if (top < 0) top = 0;
    int x = (vid_w - 256) / 2, y = (vid_h - 240) / 2;
    R_DrawPic(x, y + 8, Pic("inventory"));
    y += 24;
    x += 24;
    R_DrawString(x, y, "hotkey ### item", true);
    R_DrawString(x, y + 8, "------ --- ----", true);
    y += 16;
    for (int i = top; i < num && i < top + DISPLAY_ITEMS; i++) {
        int item = index[i];
        std::string str = va("%6s %3i %s", "", cl.inventory[item], cl.configstrings[cl.csr->items + item].c_str());
        if (item == selected && ((int)(cls.realtime / 100) & 1)) R_DrawChar(x - 8, y, 15);
        R_DrawString(x, y, str.c_str(), item != selected);
        y += 8;
    }
}

// ---------------------------------------------------------------------------
// rerelease damage indicators and POIs (q2repro client/screen.c)

namespace {
constexpr int MAX_DAMAGE_ENTRIES = 32, DAMAGE_ENTRY_BASE_SIZE = 3, MAX_TRACKED_POIS = 32;
struct damage_entry_t {
    int damage = 0;
    vec3_t color{}, dir{};
    double time = 0;  // expiry, cls.realtime
};
struct poi_t {
    int id = 0;
    double time = 0;  // expiry, cls.realtime; infinite = 1e300
    vec3_t pos{};
    int image = 0, w = 0, h = 0, color = 0, flags = 0;
};
damage_entry_t damage_entries[MAX_DAMAGE_ENTRIES];
poi_t pois[MAX_TRACKED_POIS];
}  // namespace

void SCR_ClearRerelease() {
    for (auto &e : damage_entries) e = {};
    for (auto &p : pois) p = {};
}

void SCR_AddToDamageDisplay(int damage, const vec3_t color, const vec3_t dir) {
    if (!scr_damage_indicators->integer) return;
    damage_entry_t *entry = nullptr;
    for (auto &e : damage_entries) {
        if (e.time <= cls.realtime) {  // free slot: start a new entry
            entry = &e;
            entry->damage = 0;
            VectorClear(entry->color);
            break;
        }
        if (DotProduct(e.dir, dir) >= 0.95f) {  // same direction: accumulate
            entry = &e;
            break;
        }
    }
    if (!entry) {
        entry = &damage_entries[0];
        entry->damage = 0;
        VectorClear(entry->color);
    }
    entry->damage += damage;
    VectorAdd(entry->color, color, entry->color);
    VectorNormalize(entry->color);
    VectorCopy(dir, entry->dir);
    entry->time = cls.realtime + scr_damage_indicator_time->value;
}

void SCR_RemovePOI(int id) {
    if (!id) return;
    for (auto &p : pois)
        if (p.id == id) {
            p = {};
            break;
        }
}

void SCR_AddPOI(int id, int time_ms, const vec3_t pos, int image, int color, int flags) {
    if (!scr_pois->integer) return;
    poi_t *poi = nullptr, *oldest = nullptr, *free_poi = nullptr;
    for (auto &p : pois) {
        if (id && p.id == id) {  // keyed: replace the same id
            poi = &p;
            break;
        }
        if (p.time <= cls.realtime) {
            if (!free_poi) free_poi = &p;
        } else if (!p.id && (!oldest || p.time < oldest->time)) {  // only replace unkeyed ones
            oldest = &p;
        }
    }
    if (!poi) poi = free_poi ? free_poi : oldest;
    if (!poi) return;
    poi->id = id;
    poi->time = time_ms ? cls.realtime + time_ms : 1e300;  // 0 = infinite (keyed, reliable only)
    VectorCopy(pos, poi->pos);
    poi->image = (image > 0 && image < MAX_IMAGES) ? cl.image_precache[image] : 0;
    R_GetPicSize(poi->image, &poi->w, &poi->h);
    poi->color = color;
    poi->flags = flags;
}

static void SCR_DrawPOIs() {
    if (!scr_pois->integer) return;
    // project like the 3D view: vertical fov from the 4:3 horizontal one (hor+)
    float fovx = cl.refdef_fov_x > 1 ? cl.refdef_fov_x : 90;
    float tan_v = tanf(fovx * (float)M_PI / 360.0f) * 0.75f;
    float tan_h = tan_v * vid_w / (float)vid_h;
    vec3_t fwd, right, up;
    AngleVectors(cl.refdef_viewangles, fwd, right, up);
    float max_height = vid_h * 0.75f;
    for (auto &p : pois) {
        if (p.time <= cls.realtime || !p.image) continue;
        vec3_t d;
        VectorSubtract(p.pos, cl.vieworg, d);
        float z = DotProduct(d, fwd);
        bool behind = z < 0;
        z = std::max(fabsf(z), 0.01f);
        float sx = (DotProduct(d, right) / z / tan_h * 0.5f + 0.5f) * vid_w;
        float sy = (-DotProduct(d, up) / z / tan_v * 0.5f + 0.5f) * vid_h;
        if (behind && sy > 0) {  // pin to the side it's on
            sx = sx < vid_w / 2 ? 0 : vid_w - 1;
            sy = std::min(sy, max_height);
        }
        // q2repro draws the icon at half its size, then centres/clamps
        float hw = p.w / 2.0f, hh = p.h / 2.0f;
        sx = std::clamp(sx - hw, 0.0f, vid_w - hw);
        sy = std::clamp(sy - hh, 0.0f, vid_h - hh);
        uint32_t c = d_8to24table[p.color & 0xff];
        float rgba[4] = {(c & 0xff) / 255.0f, ((c >> 8) & 0xff) / 255.0f, ((c >> 16) & 0xff) / 255.0f, 1.0f};
        if (p.flags & 1) {  // POI_FLAG_HIDE_ON_AIM: fade near the crosshair
            float cx = vid_w / 2.0f - sx, cy = vid_h / 2.0f - sy;
            rgba[3] = std::clamp(sqrtf(cx * cx + cy * cy) / (hw * 6), 0.25f, 1.0f);
        }
        R_DrawStretchRotatePic(sx + hw / 2, sy + hh / 2, hw, hh, rgba, 0, 0, 0, p.image);
    }
}

static void SCR_DrawDamageDisplays(int crosshair_h) {
    static int pic = 0, pw = 0, ph = 0;
    if (!pic) {
        pic = R_RegisterPic("damage_indicator");
        R_GetPicSize(pic, &pw, &ph);
    }
    if (!pic) return;
    for (auto &e : damage_entries) {
        if (e.time <= cls.realtime) continue;
        float frac = (float)((e.time - cls.realtime) / scr_damage_indicator_time->value);
        float damage_yaw = atan2f(e.dir[1], e.dir[0]) * (180.0f / (float)M_PI);  // vectoangles2 yaw
        float yaw_diff = DEG2RAD((cl.predicted_angles[YAW] - damage_yaw) - 180);
        float rgba[4] = {e.color[0], e.color[1], e.color[2], frac};
        float size = std::min((float)pw, (float)(DAMAGE_ENTRY_BASE_SIZE * e.damage));
        R_DrawStretchRotatePic(vid_w / 2.0f, vid_h / 2.0f, size, (float)ph, rgba, yaw_diff, 0, -(crosshair_h + ph / 2.0f), pic);
    }
}

void SCR_DrawLoading() {
    R_BeginFrame2D();
    if (cls.state == ca_connected) {
        R_GetScreenSize(&vid_w, &vid_h);
        int p = Pic("loading");
        int w, h;
        R_GetPicSize(p, &w, &h);
        if (p) R_DrawPic((vid_w - w) / 2, (vid_h - h) / 2, p);
        else DrawHUDString("Loading...", 0, vid_h / 2, vid_w, 0);
    }
}

void SCR_DrawHUD() {
    R_BeginFrame2D();
    R_GetScreenSize(&vid_w, &vid_h);

    // full screen blend (powerups, water; vanilla: damage too), then the
    // rerelease damage vignette (q2repro GL_Blend, gl_damageblend_frac)
    const float *b = cl.view_screen_blend, *d = cl.view_damage_blend;
    if (b[3] > 0) R_DrawFill(0, 0, vid_w, vid_h, b[0], b[1], b[2], b[3]);
    if (d[3] > 0) {
        static cvar_t *frac = Cvar_Get("cl_damageblend_frac", "0.2", 0);
        if (frac->value > 0) R_DrawVignette(std::clamp(frac->value, 0.0f, 0.5f), d);
        else R_DrawFill(0, 0, vid_w, vid_h, d[0], d[1], d[2], d[3]);
    }

    if (!cl_drawhud->integer) return;

    if (crosshair->integer) {
        SCR_DrawPOIs();
        int p = Pic(va("ch%i", crosshair->integer));
        int w = 0, h = 0;
        R_GetPicSize(p, &w, &h);
        if (p) R_DrawPic((vid_w - w) / 2, (vid_h - h) / 2, p);
        SCR_DrawDamageDisplays(h);
    }

    if (cgame) {
        // rerelease: the cgame draws status bar, layouts, notify lines and centerprints
        static cg_server_data_t data;
        Q_strlcpy(data.layout, cl.layout.c_str(), sizeof(data.layout));
        for (int i = 0; i < MAX_ITEMS; i++) data.inventory[i] = (int16_t)cl.inventory[i];
        vrect_t rect = {0, 0, vid_w, vid_h};
        vrect_t safe = {(int)(vid_w * 0.02f), (int)(vid_h * 0.02f), 0, 0};
        cgame->DrawHUD(0, &data, rect, safe, 1, cl.playernum, &cl.frame.ps);
        return;
    }

    SCR_ExecuteLayoutString(cl.configstrings[CS_STATUSBAR].c_str());
    if (cl.frame.ps.stats[STAT_LAYOUTS] & 1) SCR_ExecuteLayoutString(cl.layout.c_str());
    if (cl.frame.ps.stats[STAT_LAYOUTS] & 2) CL_DrawInventory();

    // notify lines
    int y = 0;
    while (!notify_lines.empty() && cls.realtime - notify_lines.front().second > 3000) notify_lines.pop_front();
    for (auto &l : notify_lines) {
        R_DrawString(8, y, l.first.c_str());
        y += 8;
    }

    if (cls.realtime < centertime_end) {
        int lines = 1;
        for (char c : centerstring)
            if (c == '\n') lines++;
        int cy = lines <= 4 ? (int)(vid_h * 0.35) : 48;
        DrawHUDString(centerstring.c_str(), 0, cy, vid_w, 0);
    }
}
