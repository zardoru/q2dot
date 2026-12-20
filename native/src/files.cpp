#include "files.h"
#include "common.h"

#include <stdio.h>
#include <dirent.h>
#include <sys/stat.h>
#include <algorithm>
#include <unordered_map>
#include <memory>
#include <set>
#include <godot_cpp/classes/zip_reader.hpp>

using godot::Ref;
using godot::ZIPReader;

struct pakfile_t {
    uint32_t ofs, len;
    std::string zipname;  // original (case-preserved) name inside a zip
};

// .pak (id) or zip (.pk3/.pkz/.kpf, read through Godot's ZIPReader)
struct pack_t {
    std::string filename;
    FILE *fp = nullptr;
    Ref<ZIPReader> zip;
    std::unordered_map<std::string, pakfile_t> files;
    ~pack_t() {
        if (fp) fclose(fp);
    }
};

struct searchpath_t {
    std::string dir;               // if not a pak
    std::shared_ptr<pack_t> pack;  // else
};

static std::vector<searchpath_t> fs_searchpaths;  // front = highest priority

void FS_Shutdown() { fs_searchpaths.clear(); }
static std::string fs_basedir, fs_gamedir, fs_writedir;

static std::string lower(std::string s) {
    for (auto &c : s) c = (char)tolower((unsigned char)c);
    for (auto &c : s) if (c == '\\') c = '/';
    return s;
}

static std::shared_ptr<pack_t> FS_LoadPack(const std::string &path) {
    FILE *fp = fopen(path.c_str(), "rb");
    if (!fp) return nullptr;
    struct {
        char id[4];
        int32_t dirofs, dirlen;
    } hdr;
    if (fread(&hdr, sizeof(hdr), 1, fp) != 1 || memcmp(hdr.id, "PACK", 4)) {
        fclose(fp);
        return nullptr;
    }
    int n = hdr.dirlen / 64;
    std::vector<uint8_t> dir(hdr.dirlen);
    fseek(fp, hdr.dirofs, SEEK_SET);
    if (fread(dir.data(), 1, hdr.dirlen, fp) != (size_t)hdr.dirlen) {
        fclose(fp);
        return nullptr;
    }
    auto pk = std::make_shared<pack_t>();
    pk->filename = path;
    pk->fp = fp;
    for (int i = 0; i < n; i++) {
        const uint8_t *e = &dir[i * 64];
        char name[57];
        memcpy(name, e, 56);
        name[56] = 0;
        pakfile_t f;
        memcpy(&f.ofs, e + 56, 4);
        memcpy(&f.len, e + 60, 4);
        pk->files[lower(name)] = f;
    }
    Com_Printf("Added packfile %s (%i files)\n", path.c_str(), n);
    return pk;
}

static std::shared_ptr<pack_t> FS_LoadZip(const std::string &path) {
    Ref<ZIPReader> z;
    z.instantiate();
    if (z->open(godot::String::utf8(path.c_str())) != godot::OK) return nullptr;
    auto pk = std::make_shared<pack_t>();
    pk->filename = path;
    pk->zip = z;
    godot::PackedStringArray names = z->get_files();
    for (int i = 0; i < names.size(); i++) {
        std::string n = names[i].utf8().get_data();
        if (n.empty() || n.back() == '/') continue;
        pakfile_t f{0, 0, n};
        pk->files[lower(n)] = f;
    }
    Com_Printf("Added zip %s (%i files)\n", path.c_str(), (int)pk->files.size());
    return pk;
}

static bool HasExt(const std::string &ln, const char *ext) {
    size_t n = strlen(ext);
    return ln.size() > n && ln.compare(ln.size() - n, n, ext) == 0;
}

static void FS_AddGameDirectory(const std::string &dir) {
    struct stat st;
    if (stat(dir.c_str(), &st) || !S_ISDIR(st.st_mode))
        return;
    // loose files are lower priority than paks in vanilla; paks added after dir.
    fs_searchpaths.insert(fs_searchpaths.begin(), searchpath_t{dir, nullptr});
    std::vector<std::string> paks;
    if (DIR *d = opendir(dir.c_str())) {
        while (dirent *de = readdir(d)) {
            std::string n = de->d_name;
            std::string ln = lower(n);
            if (HasExt(ln, ".pak") || HasExt(ln, ".pk3") || HasExt(ln, ".pkz"))
                paks.push_back(n);
        }
        closedir(d);
    }
    std::sort(paks.begin(), paks.end(), [](const std::string &a, const std::string &b) { return lower(a) < lower(b); });
    for (auto &p : paks) {
        std::string full = dir + "/" + p;
        auto pk = HasExt(lower(p), ".pak") ? FS_LoadPack(full) : FS_LoadZip(full);
        if (pk) fs_searchpaths.insert(fs_searchpaths.begin(), searchpath_t{"", pk});
    }
}

void FS_SetGameDir(const char *basedir, const char *game) {
    fs_searchpaths.clear();
    fs_basedir = basedir;
    std::string g = (game && *game) ? game : "baseq2";
    // rerelease: Q2Game.kpf in the base dir, below baseq2 (as q2repro does)
    {
        struct stat st;
        std::string kpf = fs_basedir + "/Q2Game.kpf";
        if (!stat(kpf.c_str(), &st))
            if (auto pk = FS_LoadZip(kpf)) fs_searchpaths.insert(fs_searchpaths.begin(), searchpath_t{"", pk});
    }
    FS_AddGameDirectory(fs_basedir + "/baseq2");
    fs_gamedir = fs_basedir + "/baseq2";
    // an installed rerelease (read only): its Q2Game.kpf and baseq2 paks go above
    // ours, so the rerelease game gets the maps, nav files and localization it expects
    const char *rr = Cvar_VariableString("rerelease_dir");
    if (rr[0]) {
        struct stat st;
        std::string kpf = std::string(rr) + "/Q2Game.kpf";
        if (!stat(kpf.c_str(), &st))
            if (auto pk = FS_LoadZip(kpf)) fs_searchpaths.insert(fs_searchpaths.begin(), searchpath_t{"", pk});
        FS_AddGameDirectory(std::string(rr) + "/baseq2");
        if (Q_stricmp(g.c_str(), "baseq2")) FS_AddGameDirectory(std::string(rr) + "/" + g);
    }
    if (Q_stricmp(g.c_str(), "baseq2")) {
        FS_AddGameDirectory(fs_basedir + "/" + g);
        fs_gamedir = fs_basedir + "/" + g;
    }
    // writable home directory, highest priority
    const char *home = Cvar_VariableString("homedir");
    if (home[0]) {
        fs_writedir = std::string(home) + "/" + g;
        std::string cmd = fs_writedir;
        for (size_t i = 1; i <= cmd.size(); i++)
            if (i == cmd.size() || cmd[i] == '/') mkdir(cmd.substr(0, i).c_str(), 0755);
        FS_AddGameDirectory(fs_writedir);
    } else {
        fs_writedir = fs_gamedir;
    }
}

void FS_FindInstall();  // sys_paths.cpp

void FS_Init() {
    FS_FindInstall();
    cvar_t *basedir = Cvar_Get("basedir", ".", CVAR_NOSET);
    Cvar_Get("rerelease_dir", "", CVAR_NOSET);
    cvar_t *game = Cvar_Get("game", "", CVAR_LATCH | CVAR_SERVERINFO);
    FS_SetGameDir(basedir->string, game->string);
    Cmd_AddCommand("path", [] {
        for (auto &s : fs_searchpaths)
            Com_Printf("%s\n", s.pack ? (s.pack->filename + " (" + std::to_string(s.pack->files.size()) + " files)").c_str() : s.dir.c_str());
    });
}

bool FS_LoadFile(const char *path, std::vector<uint8_t> &out) {
    std::string lp = lower(path);
    while (!lp.empty() && lp[0] == '/') lp.erase(0, 1);
    for (auto &s : fs_searchpaths) {
        if (s.pack) {
            auto it = s.pack->files.find(lp);
            if (it == s.pack->files.end()) continue;
            if (s.pack->zip.is_valid()) {
                godot::PackedByteArray data = s.pack->zip->read_file(godot::String::utf8(it->second.zipname.c_str()));
                out.assign(data.ptr(), data.ptr() + data.size());
                return true;
            }
            out.resize(it->second.len);
            fseek(s.pack->fp, it->second.ofs, SEEK_SET);
            if (fread(out.data(), 1, it->second.len, s.pack->fp) != it->second.len)
                return false;
            return true;
        }
        // try exact case, then lowercase
        for (const std::string &cand : {s.dir + "/" + path, s.dir + "/" + lp}) {
            FILE *fp = fopen(cand.c_str(), "rb");
            if (!fp) continue;
            fseek(fp, 0, SEEK_END);
            long len = ftell(fp);
            fseek(fp, 0, SEEK_SET);
            out.resize(len);
            size_t r = fread(out.data(), 1, len, fp);
            fclose(fp);
            if (r == (size_t)len) return true;
        }
    }
    return false;
}

bool FS_FileExists(const char *path) {
    std::string lp = lower(path);
    for (auto &s : fs_searchpaths) {
        if (s.pack) {
            if (s.pack->files.count(lp)) return true;
        } else {
            struct stat st;
            if (!stat((s.dir + "/" + path).c_str(), &st) || !stat((s.dir + "/" + lp).c_str(), &st)) return true;
        }
    }
    return false;
}

std::vector<std::string> FS_ListFiles(const char *dir, const char *ext) {
    std::set<std::string> res;
    std::string ld = lower(dir);
    if (!ld.empty() && ld.back() != '/') ld += '/';
    std::string le = lower(ext);
    for (auto &s : fs_searchpaths) {
        if (s.pack) {
            for (auto &kv : s.pack->files) {
                const std::string &n = kv.first;
                if (n.compare(0, ld.size(), ld) || n.find('/', ld.size()) != std::string::npos) continue;
                if (n.size() < le.size() || n.compare(n.size() - le.size(), le.size(), le)) continue;
                res.insert(n.substr(ld.size()));
            }
        } else if (DIR *d = opendir((s.dir + "/" + ld).c_str())) {
            while (dirent *de = readdir(d)) {
                std::string n = lower(de->d_name);
                if (n.size() >= le.size() && !n.compare(n.size() - le.size(), le.size(), le)) res.insert(n);
            }
            closedir(d);
        }
    }
    return std::vector<std::string>(res.begin(), res.end());
}

std::string FS_GameDirPath() { return fs_gamedir; }
std::string FS_BaseDir() { return fs_basedir; }
std::string FS_WriteDir() { return fs_writedir; }
