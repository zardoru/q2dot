#include "localization.h"

#include <cstring>
#include <unordered_map>

#include "common.h"
#include "files.h"

namespace {

struct loc_arg_t {
    int index;
    size_t start, end;  // [start, end) of "{...}" in format
};
struct loc_string_t {
    std::string format;
    std::vector<loc_arg_t> args;
};

std::unordered_map<std::string, loc_string_t> loc_table;
cvar_t *loc_file;

// q2repro Loc_Parse: sequential {} or positional {N}, never mixed; {{ }} escape
bool Loc_Parse(loc_string_t &loc, std::string &err) {
    const std::string &f = loc.format;
    int seq = 0;  // -1 once a positional argument was seen
    loc.args.clear();
    for (size_t i = 0; i < f.size();) {
        if (f[i] != '{') {
            i++;
            continue;
        }
        if (i + 1 < f.size() && f[i + 1] == '{') {
            i += 2;
            continue;
        }
        loc_arg_t a;
        a.start = i;
        size_t j = i + 1;
        if (j < f.size() && isdigit((unsigned char)f[j])) {
            if (seq > 0) return err = "positional argument after sequential ones", false;
            a.index = 0;
            while (j < f.size() && isdigit((unsigned char)f[j])) a.index = a.index * 10 + (f[j++] - '0');
            seq = -1;
        } else {
            if (seq < 0) return err = "sequential argument after positional ones", false;
            a.index = seq++;
        }
        size_t close = f.find('}', j);
        if (close == std::string::npos) return err = "EOF before end of argument", false;
        a.end = close + 1;
        loc.args.push_back(a);
        i = a.end;
    }
    return true;
}

bool HasArguments(const char *s) {
    for (; *s; s++)
        if (*s == '{') {
            if (!s[1]) return false;
            if (s[1] != '{') return true;
            s++;
        }
    return false;
}

// tokenizer for the loc file: bare words, "quoted strings" with \n \t \" \\ escapes, // comments
struct LocLexer {
    const char *p, *end;
    bool next(std::string &tok, bool &quoted) {
        tok.clear();
        quoted = false;
        for (;;) {
            while (p < end && isspace((unsigned char)*p)) p++;
            if (p + 1 < end && p[0] == '/' && p[1] == '/') {
                while (p < end && *p != '\n') p++;
                continue;
            }
            break;
        }
        if (p >= end) return false;
        if (*p == '"') {
            quoted = true;
            p++;
            while (p < end && *p != '"') {
                if (*p == '\\' && p + 1 < end) {
                    p++;
                    switch (*p) {
                    case 'n': tok += '\n'; break;
                    case 't': tok += '\t'; break;
                    default: tok += *p; break;
                    }
                    p++;
                } else {
                    tok += *p++;
                }
            }
            if (p < end) p++;
            return true;
        }
        while (p < end && !isspace((unsigned char)*p)) tok += *p++;
        return true;
    }
};

}  // namespace

void Loc_ReloadFile() {
    loc_table.clear();
    std::vector<uint8_t> buf;
    if (!FS_LoadFile(loc_file->string, buf)) return;
    LocLexer lx{(const char *)buf.data(), (const char *)buf.data() + buf.size()};
    std::string key, tok, err;
    bool q;
    while (lx.next(key, q)) {
        if (!lx.next(tok, q)) break;
        bool platform = false;
        if (!q && !tok.empty() && tok[0] == '<') {  // console-specific variant: <platform ...> = "..."
            platform = true;
            while (tok.back() != '>' && lx.next(tok, q)) {}
            if (!lx.next(tok, q)) break;
        }
        if (tok != "=") break;  // syntax error
        if (!lx.next(tok, q)) break;
        if (platform) continue;
        loc_string_t loc;
        loc.format = tok;
        if (!Loc_Parse(loc, err)) {
            Com_Printf("%s (%s): %s\n", loc_file->string, key.c_str(), err.c_str());
            continue;
        }
        loc_table[key] = std::move(loc);
    }
    Com_Printf("Loaded %zu localization strings\n", loc_table.size());
}

void Loc_Init() {
    loc_file = Cvar_Get("loc_file", "localization/loc_english.txt", 0);
    Cmd_AddCommand("loc_reload", Loc_ReloadFile);
    Loc_ReloadFile();
}

std::string Loc_Localize(const char *base, bool allow_in_place, const char **args, size_t num_args) {
    if (!base) return {};
    loc_string_t in_place;
    const loc_string_t *str = nullptr;
    if (*base == '$') {
        auto it = loc_table.find(base + 1);
        if (it == loc_table.end()) return base;
        str = &it->second;
    } else if (allow_in_place && HasArguments(base)) {
        in_place.format = base;
        std::string err;
        if (!Loc_Parse(in_place, err)) return base;
        str = &in_place;
    } else {
        return base;
    }
    if (str->args.empty()) return str->format;
    for (auto &a : str->args)
        if ((size_t)a.index >= num_args || !args[a.index]) return base;
    std::string out;
    size_t pos = 0;
    for (auto &a : str->args) {
        out.append(str->format, pos, a.start - pos);
        out += Loc_Localize(args[a.index]);  // arguments may be keys themselves
        pos = a.end;
    }
    out.append(str->format, pos, std::string::npos);
    return out;
}
