// Rerelease client game (port of q2repro client/cgame.c): GetCGameAPI from the
// same game_x86_64.so as the server. Only loaded for rerelease servers; game3
// servers keep the built-in classic HUD in cl_scr.cpp.
#include <dlfcn.h>
#include <unistd.h>

#include <cstring>
#include <string>

#include "cl_local.h"
#include "common.h"
#include "localization.h"
#include "refresh.h"

const cgame_export_t *cgame = nullptr;
static void *cgame_library;
static std::string cgame_path;

namespace {

void CG_Print(const char *msg) { Com_Printf("%s", msg); }

const char *CG_get_configstring(int index) {
    if (index < 0 || index >= cl.csr->end) Com_Error(ERR_DROP, "cgame get_configstring: bad index %d", index);
    return cl.configstrings[index].c_str();
}

void CG_Com_Error(const char *message) { Com_Error(ERR_DROP, "%s", message); }

constexpr unsigned CG_TAG_BASE = 0x8000;  // keep cgame tags apart from the game's
void *CG_TagMalloc(size_t size, int tag) {
    void *p = Z_TagMalloc((unsigned)size, (unsigned)tag + CG_TAG_BASE);
    memset(p, 0, size);
    return p;
}
void CG_TagFree(void *p) { Z_Free(p); }
void CG_FreeTags(int tag) { Z_FreeTags((unsigned)tag + CG_TAG_BASE); }

cvar_t *CG_cvar(const char *name, const char *value, cvar_flags_t flags) { return Cvar_Get(name, value, flags); }
cvar_t *CG_cvar_set(const char *name, const char *value) { return Cvar_Set(name, value); }
cvar_t *CG_cvar_forceset(const char *name, const char *value) { return Cvar_ForceSet(name, value); }
void CG_AddCommandString(const char *s) { Cbuf_AddText(s); }
void *CG_GetExtension(const char *) { return nullptr; }

bool CG_FrameValid() { return cl.frame.valid; }
float CG_FrameTime() { return cls.frametime; }
uint64_t CG_ClientTime() { return (uint64_t)cl.time; }
uint64_t CG_ClientRealTime() { return (uint64_t)cls.realtime; }
int32_t CG_ServerFrame() { return cl.frame.serverframe; }
int32_t CG_ServerProtocol() { return Q2DOT_PROTOCOL; }

// CS_PLAYERSKINS: "name\model/skin"
std::string cg_clientstr[3];
const char *ClientField(int32_t index, int field) {
    if (index < 0 || index >= MAX_CLIENTS) Com_Error(ERR_DROP, "cgame: invalid client index");
    const std::string &s = cl.configstrings[cl.csr->playerskins + index];
    size_t bs = s.find('\\');
    std::string &out = cg_clientstr[field];
    if (field == 0) out = s.substr(0, bs);
    else if (field == 1) {  // icon: players/<model>/<skin>_i
        out = bs == std::string::npos ? "" : "/players/" + s.substr(bs + 1) + "_i.pcx";
    } else out.clear();     // dogtags: not supported
    return out.c_str();
}
const char *CG_GetClientName(int32_t i) { return ClientField(i, 0); }
const char *CG_GetClientPic(int32_t i) { return ClientField(i, 1); }
const char *CG_GetClientDogtag(int32_t i) { return ClientField(i, 2); }
const char *CG_GetKeyBinding(const char *binding) { return Key_GetBinding(binding); }

bool CG_Draw_RegisterPic(const char *name) { return R_RegisterPic(name) != 0; }
void CG_Draw_GetPicSize(int *w, int *h, const char *name) {
    int p = R_RegisterPic(name);
    *w = *h = 0;
    if (p) R_GetPicSize(p, w, h);
}

const float white[4] = {1, 1, 1, 1};
void ColorPic(int x, int y, int w, int h, int pic, const float c[4]) {
    R_DrawStretchRotatePic(x + w * 0.5f, y + h * 0.5f, (float)w, (float)h, c, 0, 0, 0, pic);
}
void CG_SCR_DrawPic(int x, int y, int w, int h, const char *name) {
    if (int p = R_RegisterPic(name)) ColorPic(x, y, w, h, p, white);
}
void CG_SCR_DrawColorPic(int x, int y, int w, int h, const char *name, const rgba_t *color) {
    float c[4] = {color->r / 255.0f, color->g / 255.0f, color->b / 255.0f, color->a / 255.0f};
    if (int p = R_RegisterPic(name)) ColorPic(x, y, w, h, p, c);
}

void DrawChar(int x, int y, int scale, int ch, const float c[4], bool shadow) {
    if (shadow) {
        float black[4] = {0, 0, 0, c[3]};
        R_DrawCharEx((float)(x + scale), (float)(y + scale), 8.0f * scale, ch, black);
    }
    R_DrawCharEx((float)x, (float)y, 8.0f * scale, ch, c);
}
void CG_SCR_DrawChar(int x, int y, int scale, int num, bool shadow) { DrawChar(x, y, scale, num, white, shadow); }

// no kfont yet: conchars at 8 * scale
void CG_SCR_SetAltTypeface(bool) {}
float CG_FontLineHeight(int scale) { return 8.0f * scale; }
cg_vec2_t CG_MeasureFontString(const char *str, int scale) {
    int lines = 1, width = 0, cur = 0;
    for (const char *s = str; *s; s++) {
        if (*s == '\n') {
            lines++;
            cur = 0;
            continue;
        }
        width = std::max(width, ++cur);
    }
    return {(float)width * 8 * scale, lines * CG_FontLineHeight(scale)};
}
void CG_DrawFontString(const char *str, int x, int y, int scale, const rgba_t *color, bool shadow, text_align_t align) {
    float c[4] = {color->r / 255.0f, color->g / 255.0f, color->b / 255.0f, color->a / 255.0f};
    const char *line = str;
    while (true) {
        const char *end = strchr(line, '\n');
        size_t len = end ? (size_t)(end - line) : strlen(line);
        int w = (int)len * 8 * scale;
        int dx = align == CENTER ? x - w / 2 : align == RIGHT ? x - w : x;
        for (size_t i = 0; i < len; i++) DrawChar(dx + (int)i * 8 * scale, y, scale, (unsigned char)line[i], c, shadow);
        if (!end) break;
        line = end + 1;
        y += (int)CG_FontLineHeight(scale);
    }
}

bool CG_GetTextInput(const char **, bool *) { return false; }
int32_t CG_GetWarnAmmoCount(int32_t) { return 0; }

std::string cg_loc[8];
int cg_loc_num;
const char *CG_Localize(const char *base, const char **args, size_t num_args) {
    std::string &out = cg_loc[cg_loc_num];
    cg_loc_num = (cg_loc_num + 1) % 8;
    out = Loc_Localize(base, true, args, num_args);
    return out.c_str();
}

int32_t CG_DrawBind(int32_t, const char *binding, const char *purpose, int x, int y, int scale) {
    const char *key = Key_GetBinding(binding);
    std::string s = *key ? std::string("[") + key + "] " + CG_Localize(purpose, nullptr, 0)
                         : std::string("<unbound> ") + CG_Localize(purpose, nullptr, 0);
    rgba_t w;
    w.u32 = 0xffffffffu;
    CG_DrawFontString(s.c_str(), x, y, scale, &w, false, CENTER);
    return 8;
}
bool CG_InAutoDemoLoop() { return false; }

}  // namespace

std::string CL_FindRereleaseGameLibrary() {
    // same search as the server: our own build first, then the installed rerelease
    std::string g = Cvar_VariableString("game");
    if (g.empty()) g = "baseq2";
    std::string libdir = Cvar_VariableString("libdir"), rr = Cvar_VariableString("rerelease_dir");
    const std::string c[] = {libdir + "/" + g + "/game_x86_64.so", libdir + "/baseq2/game_x86_64.so",
                             rr.empty() ? "" : rr + "/" + g + "/game_x86_64.so", rr.empty() ? "" : rr + "/baseq2/game_x86_64.so"};
    for (auto &p : c)
        if (!p.empty() && access(p.c_str(), R_OK) == 0) return p;
    return {};
}

void CG_Unload() {
    if (cgame && cgame->Shutdown) cgame->Shutdown();
    cgame = nullptr;
    if (cgame_library) dlclose(cgame_library);
    cgame_library = nullptr;
    cgame_path.clear();
}

void CG_Load(bool rerelease) {
    if (!rerelease) {
        CG_Unload();
        return;
    }
    std::string path = CL_FindRereleaseGameLibrary();
    if (cgame && path == cgame_path) {
        cgame->Init();
        return;
    }
    CG_Unload();
    if (path.empty()) {
        Com_Printf("cgame: no rerelease game library found, using the classic HUD\n");
        return;
    }
    cgame_library = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    auto entry = cgame_library ? (cgame_export_t * (*)(cgame_import_t *)) dlsym(cgame_library, "GetCGameAPI") : nullptr;
    if (!entry) {
        Com_Printf("cgame: %s: %s\n", path.c_str(), cgame_library ? "no GetCGameAPI" : dlerror());
        if (cgame_library) dlclose(cgame_library);
        cgame_library = nullptr;
        return;
    }
    static cgame_import_t ci;
    ci = cgame_import_t{};
    ci.tick_rate = 1000 / std::max(1, cl.frame_ms);
    ci.frame_time_s = cl.frame_ms * 0.001f;
    ci.frame_time_ms = cl.frame_ms;
    ci.Com_Print = CG_Print;
    ci.get_configstring = CG_get_configstring;
    ci.Com_Error = CG_Com_Error;
    ci.TagMalloc = CG_TagMalloc;
    ci.TagFree = CG_TagFree;
    ci.FreeTags = CG_FreeTags;
    ci.cvar = CG_cvar;
    ci.cvar_set = CG_cvar_set;
    ci.cvar_forceset = CG_cvar_forceset;
    ci.AddCommandString = CG_AddCommandString;
    ci.GetExtension = CG_GetExtension;
    ci.CL_FrameValid = CG_FrameValid;
    ci.CL_FrameTime = CG_FrameTime;
    ci.CL_ClientTime = CG_ClientTime;
    ci.CL_ClientRealTime = CG_ClientRealTime;
    ci.CL_ServerFrame = CG_ServerFrame;
    ci.CL_ServerProtocol = CG_ServerProtocol;
    ci.CL_GetClientName = CG_GetClientName;
    ci.CL_GetClientPic = CG_GetClientPic;
    ci.CL_GetClientDogtag = CG_GetClientDogtag;
    ci.CL_GetKeyBinding = CG_GetKeyBinding;
    ci.Draw_RegisterPic = CG_Draw_RegisterPic;
    ci.Draw_GetPicSize = CG_Draw_GetPicSize;
    ci.SCR_DrawChar = CG_SCR_DrawChar;
    ci.SCR_DrawPic = CG_SCR_DrawPic;
    ci.SCR_DrawColorPic = CG_SCR_DrawColorPic;
    ci.SCR_SetAltTypeface = CG_SCR_SetAltTypeface;
    ci.SCR_DrawFontString = CG_DrawFontString;
    ci.SCR_MeasureFontString = CG_MeasureFontString;
    ci.SCR_FontLineHeight = CG_FontLineHeight;
    ci.CL_GetTextInput = CG_GetTextInput;
    ci.CL_GetWarnAmmoCount = CG_GetWarnAmmoCount;
    ci.Localize = CG_Localize;
    ci.SCR_DrawBind = CG_DrawBind;
    ci.CL_InAutoDemoLoop = CG_InAutoDemoLoop;
    cgame = entry(&ci);
    if (!cgame || cgame->apiversion != CGAME_API_VERSION) {
        Com_Printf("cgame: %s has API version %d, expected %d\n", path.c_str(), cgame ? cgame->apiversion : -1, CGAME_API_VERSION);
        cgame = nullptr;
        dlclose(cgame_library);
        cgame_library = nullptr;
        return;
    }
    cgame_path = path;
    Com_Printf("Loaded cgame from %s\n", path.c_str());
    cgame->Init();
}
