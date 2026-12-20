#include "common.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>
#include <chrono>
#include <map>
#include <unordered_map>
#include <algorithm>

jmp_buf *com_abortframe = nullptr;
char com_errormsg[MAX_STRING_CHARS];
int com_errorcode;

static print_hook_t print_hook;
void Com_SetPrintHook(print_hook_t hook) { print_hook = hook; }

static void Com_Print(const char *text) {
    if (print_hook)
        print_hook(text);
    else
        fputs(text, stdout);
}

void Com_LPrintf(print_type_t type, const char *fmt, ...) {
    char buf[4096];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    Com_Print(buf);
}

void Com_DPrintf(const char *fmt, ...) {
    cvar_t *dev = Cvar_Find("developer");
    if (!dev || !dev->integer)
        return;
    char buf[4096];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    Com_Print(buf);
}

void Com_Error(error_type_t code, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(com_errormsg, sizeof(com_errormsg), fmt, ap);
    va_end(ap);
    com_errorcode = code;
    if (com_abortframe)
        longjmp(*com_abortframe, 1);
    fprintf(stderr, "Com_Error outside of frame: %s\n", com_errormsg);
    abort();
}

// ---------------------------------------------------------------------------

std::string Info_Value(const char *s, const char *key) {
    if (*s == '\\')
        s++;
    while (*s) {
        const char *k = s;
        while (*s && *s != '\\') s++;
        std::string kk(k, s - k);
        if (!*s) return "";
        s++;
        const char *v = s;
        while (*s && *s != '\\') s++;
        if (!Q_stricmp(kk.c_str(), key))
            return std::string(v, s - v);
        if (*s) s++;
    }
    return "";
}

void Info_SetValue(std::string &s, const char *key, const char *value) {
    // rebuild without key
    std::string out;
    const char *p = s.c_str();
    if (*p == '\\') p++;
    while (*p) {
        const char *k = p;
        while (*p && *p != '\\') p++;
        std::string kk(k, p - k);
        if (!*p) break;
        p++;
        const char *v = p;
        while (*p && *p != '\\') p++;
        std::string vv(v, p - v);
        if (*p) p++;
        if (Q_stricmp(kk.c_str(), key))
            out += "\\" + kk + "\\" + vv;
    }
    if (value && *value)
        out += std::string("\\") + key + "\\" + value;
    s = out;
}

// ---------------------------------------------------------------------------
// commands

struct cmd_entry_t {
    std::string name;
    xcommand_t fn;
};
static std::map<std::string, cmd_entry_t> cmd_functions;  // key lowercased
static std::map<std::string, std::string> cmd_aliases;
static cmd_forward_t cmd_forward;

static int cmd_argc;
static char cmd_argv_buf[MAX_STRING_TOKENS][MAX_TOKEN_CHARS];
static char cmd_args[MAX_STRING_CHARS];
static char cmd_null[1];

static std::string lower(const char *s) {
    std::string r(s);
    for (auto &c : r) c = (char)tolower((unsigned char)c);
    return r;
}

void Cmd_SetForwardHook(cmd_forward_t fn) { cmd_forward = fn; }

void Cmd_AddCommand(const char *name, xcommand_t fn) { cmd_functions[lower(name)] = {name, fn}; }
void Cmd_RemoveCommand(const char *name) { cmd_functions.erase(lower(name)); }
bool Cmd_Exists(const char *name) { return cmd_functions.count(lower(name)) != 0; }

int Cmd_Argc() { return cmd_argc; }
char *Cmd_Argv(int n) { return (n >= 0 && n < cmd_argc) ? cmd_argv_buf[n] : cmd_null; }
char *Cmd_Args() { return cmd_args; }
char *Cmd_ArgsFrom(int n) {
    static char buf[MAX_STRING_CHARS];
    buf[0] = 0;
    for (int i = n; i < cmd_argc; i++) {
        Q_strlcat(buf, cmd_argv_buf[i], sizeof(buf));
        if (i != cmd_argc - 1)
            Q_strlcat(buf, " ", sizeof(buf));
    }
    return buf;
}

static std::string Cmd_MacroExpand(const char *text) {
    std::string out;
    bool inquote = false;
    for (const char *s = text; *s; s++) {
        if (*s == '"') inquote = !inquote;
        if (!inquote && *s == '$') {
            const char *p = s + 1;
            const char *tok = COM_Parse(&p);
            if (*tok) {
                cvar_t *v = Cvar_Find(tok);
                out += v ? v->string : "";
                if (!p) break;
                s = p - 1;
                continue;
            }
        }
        out += *s;
    }
    return out;
}

void Cmd_TokenizeString(const char *text, bool macro_expand) {
    std::string expanded;
    if (macro_expand) {
        expanded = Cmd_MacroExpand(text);
        text = expanded.c_str();
    }
    cmd_argc = 0;
    cmd_args[0] = 0;
    while (1) {
        while (*text && (unsigned char)*text <= ' ' && *text != '\n')
            text++;
        if (*text == '\n' || !*text)
            return;
        if (cmd_argc == 1) {
            Q_strlcpy(cmd_args, text, sizeof(cmd_args));
            // strip trailing whitespace
            int l = (int)strlen(cmd_args) - 1;
            while (l >= 0 && (unsigned char)cmd_args[l] <= ' ')
                cmd_args[l--] = 0;
        }
        const char *tok = COM_Parse(&text);
        if (!text && !*tok)
            return;
        if (cmd_argc < MAX_STRING_TOKENS)
            Q_strlcpy(cmd_argv_buf[cmd_argc++], tok, MAX_TOKEN_CHARS);
        if (!text)
            return;
    }
}

static int alias_depth;

void Cmd_ExecuteString(const char *text) {
    Cmd_TokenizeString(text, true);
    if (!cmd_argc)
        return;
    std::string name = lower(cmd_argv_buf[0]);
    auto it = cmd_functions.find(name);
    if (it != cmd_functions.end()) {
        if (it->second.fn)
            it->second.fn();
        else if (cmd_forward)
            cmd_forward(text);
        return;
    }
    auto al = cmd_aliases.find(name);
    if (al != cmd_aliases.end()) {
        if (++alias_depth > 16) {
            Com_Printf("ALIAS_LOOP_COUNT\n");
            alias_depth = 0;
            return;
        }
        Cbuf_InsertText(al->second.c_str());
        return;
    }
    if (Cvar_Command())
        return;
    if (cmd_forward && cmd_forward(text))
        return;
    Com_Printf("Unknown command \"%s\"\n", cmd_argv_buf[0]);
}

std::vector<std::string> Cmd_CompleteCommand(const char *partial) {
    std::vector<std::string> out;
    std::string p = lower(partial);
    for (auto &kv : cmd_functions)
        if (kv.first.compare(0, p.size(), p) == 0) out.push_back(kv.second.name);
    for (auto &kv : cmd_aliases)
        if (kv.first.compare(0, p.size(), p) == 0) out.push_back(kv.first);
    for (cvar_t *v = cvar_vars; v; v = v->next)
        if (!Q_strncasecmp(v->name, partial, p.size())) out.push_back(v->name);
    std::sort(out.begin(), out.end());
    return out;
}

// ---------------------------------------------------------------------------
// command buffer

static std::string cbuf_text;
static int cbuf_wait;

void Cbuf_AddText(const char *text) { cbuf_text += text; }
void Cbuf_InsertText(const char *text) { cbuf_text = std::string(text) + "\n" + cbuf_text; }

// "after <ms> <command>": timed commands, independent of the cbuf (and its waits)
static std::vector<std::pair<int64_t, std::string>> cmd_timers;

void Cbuf_Execute() {
    if (!cmd_timers.empty()) {
        int64_t now = Sys_Milliseconds();
        for (size_t i = 0; i < cmd_timers.size();) {
            if (cmd_timers[i].first <= now) {
                Cbuf_AddText((cmd_timers[i].second + "\n").c_str());
                cmd_timers.erase(cmd_timers.begin() + i);
            } else {
                i++;
            }
        }
    }
    alias_depth = 0;
    while (!cbuf_text.empty()) {
        if (cbuf_wait) {
            cbuf_wait--;
            break;
        }
        int quotes = 0;
        size_t i;
        for (i = 0; i < cbuf_text.size(); i++) {
            char c = cbuf_text[i];
            if (c == '"') quotes++;
            if (!(quotes & 1) && c == ';') break;
            if (c == '\n') break;
        }
        std::string line = cbuf_text.substr(0, i);
        if (i >= cbuf_text.size())
            cbuf_text.clear();
        else
            cbuf_text.erase(0, i + 1);
        Cmd_ExecuteString(line.c_str());
    }
}

// ---------------------------------------------------------------------------
// cvars

cvar_t *cvar_vars;
static std::unordered_map<std::string, cvar_t *> cvar_hash;

cvar_t *Cvar_Find(const char *name) {
    auto it = cvar_hash.find(lower(name));
    return it == cvar_hash.end() ? nullptr : it->second;
}

static void Cvar_SetString(cvar_t *v, const char *value) {
    free(v->string);
    v->string = strdup(value);
    v->value = (float)atof(value);
    v->integer = atoi(value);
    // game3 reads this field as qboolean modified (any nonzero = true)
    if (++v->modified_count == 0) v->modified_count = 1;
}

cvar_t *Cvar_Get(const char *name, const char *value, int flags) {
    cvar_t *v = Cvar_Find(name);
    if (v) {
        v->flags |= flags;
        if (value && (!v->default_string || !*v->default_string)) {
            free(v->default_string);
            v->default_string = strdup(value);
        }
        return v;
    }
    if (!value)
        return nullptr;
    v = (cvar_t *)calloc(1, sizeof(cvar_t));
    v->name = strdup(name);
    v->default_string = strdup(value);
    v->flags = flags;
    Cvar_SetString(v, value);
    v->next = cvar_vars;
    cvar_vars = v;
    cvar_hash[lower(name)] = v;
    return v;
}

static cvar_t *Cvar_Set2(const char *name, const char *value, bool force) {
    cvar_t *v = Cvar_Find(name);
    if (!v)
        return Cvar_Get(name, value, 0);
    if (!force) {
        if (v->flags & CVAR_NOSET) {
            Com_Printf("%s is write protected.\n", name);
            return v;
        }
        if (v->flags & CVAR_LATCH) {
            if (v->latched_string) {
                if (!strcmp(value, v->latched_string)) return v;
                free(v->latched_string);
                v->latched_string = nullptr;
            }
            if (!strcmp(value, v->string)) return v;
            v->latched_string = strdup(value);
            Com_Printf("%s will be changed for next game.\n", name);
            return v;
        }
    } else if (v->latched_string) {
        free(v->latched_string);
        v->latched_string = nullptr;
    }
    if (!strcmp(value, v->string))
        return v;
    Cvar_SetString(v, value);
    return v;
}

cvar_t *Cvar_Set(const char *name, const char *value) { return Cvar_Set2(name, value, false); }
cvar_t *Cvar_ForceSet(const char *name, const char *value) { return Cvar_Set2(name, value, true); }

cvar_t *Cvar_FullSet(const char *name, const char *value, int flags) {
    cvar_t *v = Cvar_Find(name);
    if (!v)
        return Cvar_Get(name, value, flags);
    Cvar_SetString(v, value);
    v->flags = flags;
    return v;
}

void Cvar_SetValue(const char *name, float value) {
    char buf[64];
    if (value == (int)value)
        snprintf(buf, sizeof(buf), "%i", (int)value);
    else
        snprintf(buf, sizeof(buf), "%f", value);
    Cvar_Set(name, buf);
}

float Cvar_VariableValue(const char *name) {
    cvar_t *v = Cvar_Find(name);
    return v ? v->value : 0;
}
const char *Cvar_VariableString(const char *name) {
    cvar_t *v = Cvar_Find(name);
    return v ? v->string : "";
}

void Cvar_GetLatchedVars() {
    for (cvar_t *v = cvar_vars; v; v = v->next) {
        if (!v->latched_string) continue;
        Cvar_SetString(v, v->latched_string);
        free(v->latched_string);
        v->latched_string = nullptr;
    }
}

bool Cvar_Command() {
    cvar_t *v = Cvar_Find(Cmd_Argv(0));
    if (!v)
        return false;
    if (Cmd_Argc() == 1) {
        Com_Printf("\"%s\" is \"%s\" (default \"%s\")\n", v->name, v->string, v->default_string ? v->default_string : "");
        return true;
    }
    Cvar_Set(v->name, Cmd_Argv(1));
    return true;
}

static std::string Cvar_BitInfo(int bit) {
    std::string s;
    for (cvar_t *v = cvar_vars; v; v = v->next)
        if (v->flags & bit)
            Info_SetValue(s, v->name, v->string);
    return s;
}
std::string Cvar_Userinfo() { return Cvar_BitInfo(CVAR_USERINFO); }
std::string Cvar_Serverinfo() { return Cvar_BitInfo(CVAR_SERVERINFO); }

void Cvar_WriteArchive(std::string &out) {
    for (cvar_t *v = cvar_vars; v; v = v->next)
        if (v->flags & CVAR_ARCHIVE)
            out += va("set %s \"%s\"\n", v->name, v->string);
}

void Cvar_Init() {
    Cmd_AddCommand("set", [] {
        int c = Cmd_Argc();
        if (c < 3) {
            Com_Printf("usage: set <variable> <value> [u / s]\n");
            return;
        }
        if (c == 4) {
            int flags = 0;
            if (!strcmp(Cmd_Argv(3), "u")) flags = CVAR_USERINFO;
            else if (!strcmp(Cmd_Argv(3), "s")) flags = CVAR_SERVERINFO;
            else if (!strcmp(Cmd_Argv(3), "a")) flags = CVAR_ARCHIVE;
            Cvar_FullSet(Cmd_Argv(1), Cmd_Argv(2), flags);
        } else {
            std::string val = Cmd_ArgsFrom(2);
            Cvar_Set(Cmd_Argv(1), val.c_str());
        }
    });
    Cmd_AddCommand("seta", [] {
        if (Cmd_Argc() < 3) return;
        std::string val = Cmd_ArgsFrom(2);
        Cvar_Set(Cmd_Argv(1), val.c_str());
        Cvar_Find(Cmd_Argv(1))->flags |= CVAR_ARCHIVE;
    });
    Cmd_AddCommand("cvarlist", [] {
        int n = 0;
        for (cvar_t *v = cvar_vars; v; v = v->next, n++)
            Com_Printf("%c%c%c %s \"%s\"\n", v->flags & CVAR_ARCHIVE ? 'A' : ' ', v->flags & CVAR_USERINFO ? 'U' : ' ',
                       v->flags & CVAR_SERVERINFO ? 'S' : ' ', v->name, v->string);
        Com_Printf("%i cvars\n", n);
    });
    Cmd_AddCommand("toggle", [] {
        cvar_t *v = Cvar_Find(Cmd_Argv(1));
        if (v) Cvar_Set(v->name, v->integer ? "0" : "1");
    });
}

void Cmd_Init() {
    Cmd_AddCommand("echo", [] { Com_Printf("%s\n", Cmd_Args()); });
    Cmd_AddCommand("after", [] {
        if (Cmd_Argc() < 3) {
            Com_Printf("after <milliseconds> <command>\n");
            return;
        }
        cmd_timers.push_back({Sys_Milliseconds() + atoi(Cmd_Argv(1)), Cmd_ArgsFrom(2)});
    });
    Cmd_AddCommand("wait", [] { cbuf_wait = Cmd_Argc() > 1 ? atoi(Cmd_Argv(1)) : 1; });
    Cmd_AddCommand("alias", [] {
        if (Cmd_Argc() == 1) {
            for (auto &kv : cmd_aliases) Com_Printf("%s : %s\n", kv.first.c_str(), kv.second.c_str());
            return;
        }
        std::string name = lower(Cmd_Argv(1));
        if (Cmd_Argc() == 2) {
            auto it = cmd_aliases.find(name);
            if (it != cmd_aliases.end()) Com_Printf("\"%s\" = \"%s\"\n", name.c_str(), it->second.c_str());
            return;
        }
        cmd_aliases[name] = Cmd_ArgsFrom(2);
    });
    Cmd_AddCommand("cmdlist", [] {
        for (auto &kv : cmd_functions) Com_Printf("%s\n", kv.second.name.c_str());
        Com_Printf("%i commands\n", (int)cmd_functions.size());
    });
}

// ---------------------------------------------------------------------------
// tagged memory

struct zhead_t {
    zhead_t *prev, *next;
    unsigned tag;
    unsigned size;
    uint64_t pad;
};
static zhead_t z_chain = {&z_chain, &z_chain, 0, 0, 0};

void *Z_TagMalloc(unsigned size, unsigned tag) {
    zhead_t *z = (zhead_t *)calloc(1, sizeof(zhead_t) + size);
    if (!z)
        Com_Error(ERR_FATAL, "Z_TagMalloc: failed on %u bytes", size);
    z->tag = tag;
    z->size = size;
    z->next = z_chain.next;
    z->prev = &z_chain;
    z_chain.next->prev = z;
    z_chain.next = z;
    return z + 1;
}

void Z_Free(void *ptr) {
    if (!ptr) return;
    zhead_t *z = (zhead_t *)ptr - 1;
    z->prev->next = z->next;
    z->next->prev = z->prev;
    free(z);
}

void Z_FreeTags(unsigned tag) {
    for (zhead_t *z = z_chain.next, *next; z != &z_chain; z = next) {
        next = z->next;
        if (z->tag == tag)
            Z_Free(z + 1);
    }
}

double Sys_Milliseconds() {
    using namespace std::chrono;
    static auto base = steady_clock::now();
    return duration<double, std::milli>(steady_clock::now() - base).count();
}
