// Savegames: port of q2repro src/server/save.c.
//
// save/<dir>/server.ssv   engine: magic, time, type, level name, map command, latched cvars
// save/<dir>/game.ssv     ge->WriteGameJson (rerelease: JSON; game3 proxy: base64 of WriteGame)
// save/<dir>/<map>.sv2    engine: configstrings + area portal states of a visited level
// save/<dir>/<map>.sav    ge->WriteLevelJson for that level
//
// save/.current holds the running unit: every level left with gamemap is archived there,
// so coming back to it restores it (the vanilla hub behaviour). "save" copies .current
// out to a named dir; "load" copies one back in and restarts the game from it.
#include <ctime>
#include <filesystem>
#include <fstream>

#include "common.h"
#include "files.h"
#include "msg.h"
#include "server.h"

namespace fs = std::filesystem;

namespace {

constexpr int32_t SAVE_MAGIC1 = ('S') | ('S' << 8) | ('V' << 16) | ('2' << 24);
constexpr int32_t SAVE_MAGIC2 = ('S') | ('A' << 8) | ('V' << 16) | ('2' << 24);
constexpr int32_t SAVE_VERSION = 1;
const char *const SAVE_CURRENT = ".current";
const char *const SAVE_AUTO = "save0";

enum savetype_t { SAVE_MANUAL, SAVE_LEVEL_START, SAVE_AUTOSAVE };

cvar_t *sv_noreload;

fs::path SaveDir(const char *dir) { return fs::path(FS_WriteDir()) / "save" / dir; }

bool WriteFile(const fs::path &p, const void *data, size_t len) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f.write((const char *)data, (std::streamsize)len);
    return (bool)f;
}

bool ReadFile(const fs::path &p, std::vector<uint8_t> &out) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return true;
}

bool IsSaveFile(const fs::path &p) {
    std::string e = p.extension().string();
    return e == ".ssv" || e == ".sav" || e == ".sv2";
}

bool WipeSaveDir(const char *dir) {
    std::error_code ec;
    fs::path d = SaveDir(dir);
    if (!fs::exists(d, ec)) return true;
    bool ok = true;
    for (auto &e : fs::directory_iterator(d, ec))
        if (e.is_regular_file() && IsSaveFile(e.path()) && !fs::remove(e.path(), ec)) ok = false;
    return ok;
}

bool CopySaveDir(const char *src, const char *dst) {
    std::error_code ec;
    fs::path s = SaveDir(src), d = SaveDir(dst);
    if (!fs::is_directory(s, ec)) return false;
    fs::create_directories(d, ec);
    bool ok = true;
    for (auto &e : fs::directory_iterator(s, ec))
        if (e.is_regular_file() && IsSaveFile(e.path()))
            if (!fs::copy_file(e.path(), d / e.path().filename(), fs::copy_options::overwrite_existing, ec)) ok = false;
    return ok;
}

// a save dir name: one path component, no tricks
bool IsSaveName(const char *s) {
    if (!*s || !strcmp(s, ".") || !strcmp(s, "..")) return false;
    for (; *s; s++)
        if (*s == '/' || *s == '\\' || *s == ':' || (unsigned char)*s < 32) return false;
    return true;
}

bool NoSaveGames() { return !ge || Cvar_VariableValue("deathmatch") != 0; }

bool WriteGameData(const fs::path &p, char *data, size_t len) {
    if (!data) return false;
    bool ok = WriteFile(p, data, len);
    Z_Free(data);
    return ok;
}

bool WriteServerFile(savetype_t type) {
    MsgWriter m;
    m.long_(SAVE_MAGIC1);
    m.long_(SAVE_VERSION);
    int64_t t = (int64_t)time(nullptr);
    m.long_((int32_t)(t & 0xffffffff));
    m.long_((int32_t)(t >> 32));
    m.byte_(type);
    m.string(sv.configstrings[CS_NAME].c_str());
    m.string(sv.mapcmd.c_str());
    // latched cvars (skill, coop, ...) are restored; serverinfo ones are for reference
    for (cvar_t *v = cvar_vars; v; v = v->next) {
        if (!(v->flags & (CVAR_LATCH | CVAR_SERVERINFO))) continue;
        m.string(v->name);
        m.string(v->string);
    }
    m.string("");
    if (!WriteFile(SaveDir(SAVE_CURRENT) / "server.ssv", m.data.data(), m.data.size())) return false;

    size_t len = 0;
    char *game = ge->WriteGameJson(type == SAVE_LEVEL_START, &len);
    return WriteGameData(SaveDir(SAVE_CURRENT) / "game.ssv", game, len);
}

bool WriteLevelFile(bool transition) {
    MsgWriter m;
    m.long_(SAVE_MAGIC2);
    m.long_(SAVE_VERSION);
    const int end = svs.csr->end;
    for (int i = 0; i < end; i++) {
        if (sv.configstrings[i].empty()) continue;
        m.short_(i);
        m.string(sv.configstrings[i].c_str());
    }
    m.short_(end);
    // area portal states, as bits
    const std::vector<bool> &open = sv.bsp->portalopen;
    m.short_((int)open.size());
    for (size_t i = 0; i < open.size(); i += 8) {
        int b = 0;
        for (size_t k = 0; k < 8 && i + k < open.size(); k++)
            if (open[i + k]) b |= 1 << k;
        m.byte_(b);
    }
    fs::path dir = SaveDir(SAVE_CURRENT);
    if (!WriteFile(dir / (sv.name + ".sv2"), m.data.data(), m.data.size())) return false;

    size_t len = 0;
    char *level = ge->WriteLevelJson(transition, &len);
    return WriteGameData(dir / (sv.name + ".sav"), level, len);
}

bool ReadLevelFile() {
    fs::path dir = SaveDir(SAVE_CURRENT);
    std::vector<uint8_t> d;
    if (!ReadFile(dir / (sv.name + ".sv2"), d)) return false;
    MsgReader r(d.data(), d.size());
    if (r.long_() != SAVE_MAGIC2 || r.long_() != SAVE_VERSION) return false;

    const int end = svs.csr->end;
    while (true) {
        int i = (uint16_t)r.short_();
        if (r.bad) Com_Error(ERR_DROP, "Truncated savegame level file");
        if (i == end) break;
        if (i >= end) Com_Error(ERR_DROP, "Bad savegame configstring index");
        sv.configstrings[i] = r.string();
    }
    // the game's ReadLevel rebuilds and relinks every entity
    SV_ClearWorld();
    int n = (uint16_t)r.short_();
    std::vector<bool> &open = sv.bsp->portalopen;
    for (int i = 0; i < n; i += 8) {
        int b = r.byte_();
        for (int k = 0; k < 8 && i + k < n; k++)
            if (i + k < (int)open.size()) open[i + k] = (b >> k) & 1;
    }
    if (r.bad) Com_Error(ERR_DROP, "Truncated savegame level file");
    sv.bsp->FloodAreaConnections();

    std::vector<uint8_t> level;
    if (!ReadFile(dir / (sv.name + ".sav"), level)) Com_Error(ERR_DROP, "Couldn't read %s.sav", sv.name.c_str());
    level.push_back(0);
    ge->ReadLevelJson((const char *)level.data());
    return true;
}

// q2repro read_server_file: restart the game from save/.current
bool ReadServerFile() {
    std::vector<uint8_t> d;
    if (!ReadFile(SaveDir(SAVE_CURRENT) / "server.ssv", d)) return false;
    MsgReader r(d.data(), d.size());
    if (r.long_() != SAVE_MAGIC1 || r.long_() != SAVE_VERSION) return false;
    r.long_();
    r.long_();
    int loadgame = r.byte_() == SAVE_LEVEL_START ? LOAD_LEVEL_START : LOAD_NORMAL;
    r.string();
    std::string mapcmd = r.string();
    if (r.bad || mapcmd.empty()) return false;
    while (true) {
        std::string name = r.string();
        if (r.bad) return false;
        if (name.empty()) break;
        std::string value = r.string();
        // stored with CVAR_LATCH or CVAR_SERVERINFO; only the latched ones come back
        cvar_t *v = Cvar_Find(name.c_str());
        if (!v || (v->flags & CVAR_LATCH)) Cvar_Set(name.c_str(), value.c_str());
    }
    std::vector<uint8_t> game;
    if (!ReadFile(SaveDir(SAVE_CURRENT) / "game.ssv", game)) {
        Com_Printf("Couldn't read game.ssv\n");
        return false;
    }
    game.push_back(0);
    // new game with the saved cvars, the game's state, then the map (whose level
    // file SV_CheckForSavegame restores)
    SV_Map(mapcmd.c_str(), true, loadgame, [&] { ge->ReadGameJson((const char *)game.data()); });
    return true;
}

void SV_Savegame_f() {
    if (sv.state != ss_game) {
        Com_Printf("You must be in a game to save.\n");
        return;
    }
    if (Cvar_VariableValue("deathmatch")) {
        Com_Printf("Can't savegame in a deathmatch.\n");
        return;
    }
    if (!ge->CanSave()) return;

    const char *dir;
    savetype_t type;
    if (!strcmp(Cmd_Argv(0), "autosave")) {
        dir = "save1";
        type = SAVE_AUTOSAVE;
    } else {
        if (Cmd_Argc() != 2) {
            Com_Printf("Usage: %s <directory>\n", Cmd_Argv(0));
            return;
        }
        dir = Cmd_Argv(1);
        if (!IsSaveName(dir)) {
            Com_Printf("Bad savedir.\n");
            return;
        }
        type = SAVE_MANUAL;
    }
    // archive the current level, client edicts included: on load they're shells
    // waiting for their client to connect
    if (!WriteLevelFile(false)) {
        Com_Printf("Couldn't write level file.\n");
        return;
    }
    if (!WriteServerFile(type)) {
        Com_Printf("Couldn't write server file.\n");
        return;
    }
    if (!WipeSaveDir(dir) || !CopySaveDir(SAVE_CURRENT, dir)) {
        Com_Printf("Couldn't write '%s' directory.\n", dir);
        return;
    }
    Com_Printf("Game saved.\n");
}

void SV_Loadgame_f() {
    if (Cmd_Argc() != 2) {
        Com_Printf("Usage: %s <directory>\n", Cmd_Argv(0));
        return;
    }
    const char *dir = Cmd_Argv(1);
    if (!IsSaveName(dir)) {
        Com_Printf("Bad savedir.\n");
        return;
    }
    std::error_code ec;
    if (!fs::exists(SaveDir(dir) / "server.ssv", ec) || !fs::exists(SaveDir(dir) / "game.ssv", ec)) {
        Com_Printf("No such savegame: %s\n", dir);
        return;
    }
    if (strcmp(dir, SAVE_CURRENT)) {
        if (!WipeSaveDir(SAVE_CURRENT) || !CopySaveDir(dir, SAVE_CURRENT)) {
            Com_Printf("Couldn't read '%s' directory.\n", dir);
            return;
        }
    }
    if (!ReadServerFile()) Com_Printf("Couldn't read server file.\n");
}

}  // namespace

bool SV_AutoSaveBegin(bool endofunit) {
    // a new unit: forget the levels of the old one
    if (endofunit) {
        WipeSaveDir(SAVE_CURRENT);
        return false;
    }
    if (sv.state != ss_game || NoSaveGames()) return false;

    // clear the clients' inuse flags while saving, so that when the level is
    // re-entered they spawn at spawn points instead of occupying body shells
    int n = SV_MaxClients();
    std::vector<bool> inuse(n);
    for (int i = 0; i < n; i++) {
        edict_t *e = EDICT_NUM(i + 1);
        inuse[i] = e->inuse;
        e->inuse = false;
    }
    if (!WriteLevelFile(true)) Com_Printf("^1Couldn't write level file.\n");
    for (int i = 0; i < n; i++) EDICT_NUM(i + 1)->inuse = inuse[i];
    return true;
}

void SV_AutoSaveEnd() {
    if (!WriteServerFile(SAVE_LEVEL_START)) {
        Com_Printf("^1Couldn't write server file.\n");
        return;
    }
    if (!WipeSaveDir(SAVE_AUTO) || !CopySaveDir(SAVE_CURRENT, SAVE_AUTO))
        Com_Printf("^1Couldn't write '%s' directory.\n", SAVE_AUTO);
}

void SV_CheckForSavegame(int loadgame) {
    if (NoSaveGames() || sv_noreload->integer) return;
    if (!ReadLevelFile()) {
        // fine for an autosave without a level file: the map starts fresh
        if (loadgame == LOAD_NORMAL) Com_Printf("^1Couldn't read level file.\n");
        return;
    }
    // a loaded game settles for two frames; a level we come back to catches up
    // on ten seconds (q2repro)
    int frames = loadgame == LOAD_NORMAL ? 2 : 10 * (1000 / svs.frame_ms);
    for (int i = 0; i < frames; i++, sv.framenum++) ge->RunFrame(false);
}

void SV_RegisterSavegames() {
    sv_noreload = Cvar_Get("sv_noreload", "0", 0);
    Cmd_AddCommand("save", SV_Savegame_f);
    Cmd_AddCommand("autosave", SV_Savegame_f);
    Cmd_AddCommand("load", SV_Loadgame_f);
}
