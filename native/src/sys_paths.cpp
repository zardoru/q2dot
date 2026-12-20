// Finding an installed Quake 2: port of q2repro's FS_FindBaseDir (common/files.c),
// Steam library lookup (common/steam.c) and the per-platform gamepath_funcs
// (unix/system.c, windows/system.c).
//
// q2repro points basedir at the install. We keep classic data (basedir) and the
// rerelease overlay (rerelease_dir) apart, so detection fills rerelease_dir when it
// is empty, and basedir only when it has no baseq2 of its own (no ref/ set up).
//
// com_rerelease (q2repro): 1 = rerelease (default), 0 = classic only, -1 = no detection.
#include <sys/stat.h>

#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "common.h"

extern "C" {
#include "shared/shared.h"
}

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <appmodel.h>
#include <versionhelpers.h>
#endif

namespace {

enum rerelease_mode_t { RERELEASE_MODE_NEVER = -1, RERELEASE_MODE_NO = 0, RERELEASE_MODE_YES = 1 };

bool IsDir(const std::string &p) {
    struct stat st;
    return !p.empty() && stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

std::string Home(const char *rel) {
    const char *h = getenv("HOME");
    return h ? std::string(h) + "/" + rel : std::string();
}

// --- Steam (common/steam.c) -------------------------------------------------------

const char *const QUAKE_II_STEAM_APP_ID = "2320";

std::string Token(const char **data, int flags = PARSE_FLAG_NONE) {
    char buf[MAX_OSPATH];
    COM_ParseToken(data, buf, sizeof(buf), flags);
    return buf;
}

// skip one value: a string, or a whole { ... } block
// (q2repro's skip_vdf_value never leaves a nested block; this one does)
void SkipVdfValue(const char **data) {
    if (Token(data) != "{") return;
    while (true) {
        std::string key = Token(data);
        if (key.empty() || key == "}") return;
        SkipVdfValue(data);
    }
}

bool ParseVdfAppsList(const char **data, const char *app_id) {
    if (Token(data) != "{") return false;
    bool found = false;
    while (true) {
        std::string key = Token(data);
        if (key.empty() || key == "}") return found;
        Token(data);  // size on disk
        if (key == app_id) found = true;
    }
}

bool ParseLibraryVdf(const char **data, const char *app_id, std::string &out) {
    std::string library_path;
    while (true) {
        std::string key = Token(data);
        if (key.empty() || key == "}") return false;
        if (key == "path") {
            library_path = Token(data, PARSE_FLAG_ESCAPE);  // "C:\\Program Files (x86)\\Steam"
        } else if (key == "apps") {
            if (ParseVdfAppsList(data, app_id)) {
                out = library_path;
                return true;
            }
        } else {
            SkipVdfValue(data);
        }
    }
}

bool ParseVdfLibraryFolders(const char **data, const char *app_id, std::string &out) {
    if (Token(data) != "libraryfolders" || Token(data) != "{") return false;
    while (true) {
        std::string folder = Token(data);  // "0", "1", ...
        if (folder.empty() || folder == "}") return false;
        if (Token(data) != "{") return false;
        if (ParseLibraryVdf(data, app_id, out)) return true;
    }
}

// q2repro returns the first Steam dir that exists; we return all of them and use
// the first with a library list (an empty Flatpak dir shadowed a native install)
std::vector<std::string> Steam_GetInstallationPaths() {
#ifdef _WIN32
    char buf[MAX_OSPATH];
    DWORD len = sizeof(buf);
#ifndef _WIN64
    LSTATUS status = RegGetValueA(HKEY_LOCAL_MACHINE, "SOFTWARE\\Valve\\Steam\\", "InstallPath", RRF_RT_REG_SZ, NULL, buf, &len);
#else
    LSTATUS status = RegGetValueA(HKEY_LOCAL_MACHINE, "SOFTWARE\\WOW6432Node\\Valve\\Steam\\", "InstallPath", RRF_RT_REG_SZ, NULL, buf, &len);
#endif
    if (status != ERROR_SUCCESS) return {};
    return {buf};
#else
    const std::string check_paths[] = {
        Home(".var/app/com.valvesoftware.Steam/data/Steam"),  // Flatpak install
        Home(".steam/root"),                                  // local installation
#ifdef __APPLE__
        Home("Library/Application Support/Steam"),            // (not in q2repro)
#endif
    };
    std::vector<std::string> out;
    for (const std::string &p : check_paths) {
        Com_DPrintf("Looking for Steam in %s\n", p.c_str());
        if (IsDir(p)) out.push_back(p);
    }
    return out;
#endif
}

bool FindSteamAppPath(const char *app_id, std::string &out) {
    for (const std::string &steam : Steam_GetInstallationPaths()) {
        std::ifstream f(steam + "/steamapps/libraryfolders.vdf", std::ios::binary);
        if (!f) continue;
        std::stringstream ss;
        ss << f.rdbuf();
        std::string contents = ss.str();
        const char *data = contents.c_str();
        if (ParseVdfLibraryFolders(&data, app_id, out)) return true;
    }
    return false;
}

// q2repro Steam_FindQuake2Path
bool Steam_FindQuake2Path(rerelease_mode_t rr_mode, std::string &out) {
    std::string lib;
    if (!FindSteamAppPath(QUAKE_II_STEAM_APP_ID, lib)) return false;
    out = lib + "/steamapps/common/Quake 2";
    if (rr_mode == RERELEASE_MODE_YES && IsDir(out + "/rerelease")) out += "/rerelease";
    return true;
}

// --- GOG / Xbox (windows/system.c) ---------------------------------------------

#ifdef _WIN32
const char *const QUAKE_II_GOG_CLASSIC_APP_ID = "1441704824";
const char *const QUAKE_II_GOG_RERELEASE_APP_ID = "1947927225";
const wchar_t *const QUAKE_II_XBOX_FAMILY_NAME = L"BethesdaSoftworks.ProjAthena_3275kfvn8vcwc";

bool FindGogInstallationPath(const char *app_id, std::string &out) {
    char buf[MAX_OSPATH];
    DWORD len = sizeof(buf);
#ifndef _WIN64
    std::string key = std::string("SOFTWARE\\GOG.com\\Games\\") + app_id + "\\";
#else
    std::string key = std::string("SOFTWARE\\WOW6432Node\\GOG.com\\Games\\") + app_id + "\\";
#endif
    if (RegGetValueA(HKEY_LOCAL_MACHINE, key.c_str(), "path", RRF_RT_REG_SZ, NULL, buf, &len) != ERROR_SUCCESS) return false;
    out = buf;
    for (char &c : out)
        if (c == '\\') c = '/';
    return true;
}

bool FindGogRerelease(rerelease_mode_t rr_mode, std::string &out) {
    return rr_mode == RERELEASE_MODE_YES && FindGogInstallationPath(QUAKE_II_GOG_RERELEASE_APP_ID, out);
}

bool FindGogClassic(rerelease_mode_t rr_mode, std::string &out) {
    return rr_mode == RERELEASE_MODE_NO && FindGogInstallationPath(QUAKE_II_GOG_CLASSIC_APP_ID, out);
}

bool FindXboxInstallationPath(rerelease_mode_t rr_mode, std::string &out) {
    if (rr_mode != RERELEASE_MODE_YES || !IsWindows8Point1OrGreater()) return false;
    WCHAR buffer[MAX_PATH];
    PWSTR names[1];
    UINT32 num = 1, buffer_len = MAX_PATH;
    if (GetPackagesByPackageFamily(QUAKE_II_XBOX_FAMILY_NAME, &num, names, &buffer_len, buffer) || !num) return false;
    WCHAR path[MAX_PATH];
    UINT32 path_len = MAX_PATH;
    if (GetPackagePathByFullName(names[0], &path_len, path)) return false;
    char narrow[MAX_OSPATH];
    int n = WideCharToMultiByte(CP_UTF8, 0, path, -1, narrow, sizeof(narrow), NULL, NULL);
    if (n <= 0) return false;
    out = narrow;
    return true;
}
#endif

typedef bool (*gamepath_func_t)(rerelease_mode_t, std::string &);

// tried in order (q2repro gamepath_funcs)
const gamepath_func_t gamepath_funcs[] = {
    Steam_FindQuake2Path,
#ifdef _WIN32
    FindGogRerelease,
    FindXboxInstallationPath,
    FindGogClassic,
#endif
};

}  // namespace

// Before FS_Init builds the search paths: fill in rerelease_dir / basedir from an
// installed copy of the game, unless they were given.
void FS_FindInstall() {
    cvar_t *mode = Cvar_Get("com_rerelease", "1", 0);
    rerelease_mode_t rr = (rerelease_mode_t)mode->integer;
    if (rr == RERELEASE_MODE_NEVER) return;

    std::string basedir = Cvar_VariableString("basedir");
    bool need_rerelease = rr == RERELEASE_MODE_YES && !Cvar_VariableString("rerelease_dir")[0];
    bool need_base = !IsDir(basedir + "/baseq2");
    if (!need_rerelease && !need_base) return;

    std::string dir;
    for (gamepath_func_t f : gamepath_funcs)
        if (f(rr, dir) && IsDir(dir)) break;
        else dir.clear();
    if (dir.empty()) {
        if (need_base) Com_Printf("^3No Quake 2 data in %s and no installed game found.\n", basedir.c_str());
        return;
    }

    // a rerelease dir has Q2Game.kpf; Steam's sits in "Quake 2/rerelease", next to
    // the classic data
    struct stat st;
    bool is_rerelease = stat((dir + "/Q2Game.kpf").c_str(), &st) == 0;
    if (need_rerelease && is_rerelease) {
        Cvar_FullSet("rerelease_dir", dir.c_str(), CVAR_NOSET);
        Com_Printf("Found Quake 2 rerelease: %s\n", dir.c_str());
    }
    if (need_base) {
        std::string classic = dir;
        if (is_rerelease && IsDir(dir + "/../baseq2")) classic = dir.substr(0, dir.find_last_of('/'));
        if (!is_rerelease || classic != dir) {
            Cvar_FullSet("basedir", classic.c_str(), CVAR_NOSET);
            Com_Printf("Found Quake 2: %s\n", classic.c_str());
        }
    }
}
