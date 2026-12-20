#include "q2console.h"
#include "localization.h"

#include "common.h"
#include "files.h"
#include "server.h"
#include "net.h"
#include "client.h"

#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/classes/viewport_texture.hpp>
#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/dir_access.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <setjmp.h>
#include <stdio.h>

using namespace godot;

Q2Console *Q2Console::singleton = nullptr;

static void console_print_hook(const char *text) {
    fputs(text, stdout);
    fflush(stdout);
    if (Q2Console::singleton) Q2Console::singleton->print_text(text);
}

Q2Console::Q2Console() {}

Q2Console::~Q2Console() {
    if (singleton == this) {
        if (initialized) {
            CL_Shutdown();
            SV_Shutdown("Engine shutdown\n");
            NET_Shutdown();
            SV_FreeEngine();
            FS_Shutdown();
        }
        Com_SetPrintHook(nullptr);
        singleton = nullptr;
    }
}

void Q2Console::_bind_methods() {
    ClassDB::bind_method(D_METHOD("execute", "text"), &Q2Console::execute);
    ClassDB::bind_method(D_METHOD("execute_now", "text"), &Q2Console::execute_now);
    ClassDB::bind_method(D_METHOD("complete", "partial"), &Q2Console::complete);
    ClassDB::bind_method(D_METHOD("get_cvar", "name"), &Q2Console::get_cvar);
    ClassDB::bind_method(D_METHOD("set_cvar", "name", "value"), &Q2Console::set_cvar);
    ClassDB::bind_method(D_METHOD("set_view", "view"), &Q2Console::set_view);
    ClassDB::bind_method(D_METHOD("get_view"), &Q2Console::get_view);
    ClassDB::bind_method(D_METHOD("set_console_open", "open"), &Q2Console::set_console_open);
    ClassDB::bind_method(D_METHOD("is_console_open"), &Q2Console::is_console_open);
    ClassDB::bind_method(D_METHOD("drain_output"), &Q2Console::drain_output);
    ADD_SIGNAL(MethodInfo("console_toggled", PropertyInfo(Variant::BOOL, "open")));
}

void Q2Console::print_text(const char *text) {
    // Quake text uses the high bit for "alternate" (green/brown) characters
    std::string clean;
    for (const unsigned char *p = (const unsigned char *)text; *p; p++) {
        unsigned char c = *p & 127;
        if (c == 0x1d || c == 0x1e || c == 0x1f) c = '-';
        else if (c < 32 && c != '\n' && c != '\t') continue;
        clean += (char)c;
    }
    pending_output += String::utf8(clean.c_str());
}

String Q2Console::drain_output() {
    String s = pending_output;
    pending_output = String();
    return s;
}

// Run a function with Com_Error protection. Kept out of line so that the
// setjmp frame has no C++ objects needing destruction.
template <typename F>
static bool com_protected(F &&fn) {
    jmp_buf jb;
    jmp_buf *prev = com_abortframe;
    com_abortframe = &jb;
    if (setjmp(jb)) {
        com_abortframe = prev;
        Com_Printf("^1ERROR: %s\n", com_errormsg);
        if (com_errorcode == ERR_FATAL || com_errorcode == ERR_DROP) {
            CL_Disconnect();
            SV_Shutdown(va("Server crashed: %s\n", com_errormsg));
        }
        return false;
    }
    fn();
    com_abortframe = prev;
    return true;
}

void Q2Console::init_engine() {
    if (initialized) return;
    initialized = true;
    Com_SetPrintHook(console_print_hook);

    Cmd_Init();
    Cvar_Init();

    ProjectSettings *ps = ProjectSettings::get_singleton();
    String res = ps->globalize_path("res://");
    String basedir = res.path_join("../ref").simplify_path();
    String libdir = res.path_join("../game").simplify_path();
    String homedir = res.path_join("../home").simplify_path();
    Cvar_Get("homedir", homedir.utf8().get_data(), CVAR_NOSET);
    Cvar_Get("basedir", basedir.utf8().get_data(), CVAR_NOSET);
    Cvar_Get("libdir", libdir.utf8().get_data(), CVAR_NOSET);
    Cvar_Get("developer", "0", 0);

    // command line: +set before FS init (so basedir/game can be overridden)
    PackedStringArray args = OS::get_singleton()->get_cmdline_user_args();
    std::string cmdline;
    for (int i = 0; i < args.size(); i++) {
        std::string a = args[i].utf8().get_data();
        if (a.size() > 1 && a[0] == '+') {
            if (!cmdline.empty()) cmdline += "\n";
            cmdline += a.substr(1);
        } else {
            cmdline += " \"" + a + "\"";
        }
    }
    // early pass: only "set" lines
    {
        size_t start = 0;
        while (start <= cmdline.size()) {
            size_t e = cmdline.find('\n', start);
            std::string line = cmdline.substr(start, e == std::string::npos ? std::string::npos : e - start);
            if (line.compare(0, 4, "set ") == 0) {
                Cmd_TokenizeString(line.c_str(), false);
                if (Cmd_Argc() >= 3) Cvar_FullSet(Cmd_Argv(1), Cmd_Argv(2), Cvar_Find(Cmd_Argv(1)) ? Cvar_Find(Cmd_Argv(1))->flags : 0);
            }
            if (e == std::string::npos) break;
            start = e + 1;
        }
    }

    com_protected([&] {
        FS_Init();
        Loc_Init();
        NET_Init();
        SV_Init();
        CL_Init();
        Cmd_AddCommand("quit", [] {
            if (Q2Console::singleton) Q2Console::singleton->get_tree()->quit();
        });
        Cmd_AddCommand("screenshot", [] {
            if (!Q2Console::singleton) return;
            Ref<Image> img = Q2Console::singleton->get_viewport()->get_texture()->get_image();
            if (img.is_null()) return;
            std::string name = Cmd_Argc() > 1 ? Cmd_Argv(1) : va("shot%lld", (long long)Sys_Milliseconds());
            std::string path = FS_WriteDir() + "/screenshots/" + name + ".png";
            DirAccess::make_dir_recursive_absolute(String::utf8((FS_WriteDir() + "/screenshots").c_str()));
            img->save_png(String::utf8(path.c_str()));
            Com_Printf("Wrote %s\n", path.c_str());
        });
        Cmd_AddCommand("exec", [] {
            if (Cmd_Argc() != 2) {
                Com_Printf("exec <filename> : execute a script file\n");
                return;
            }
            std::vector<uint8_t> buf;
            if (!FS_LoadFile(Cmd_Argv(1), buf)) {
                Com_Printf("couldn't exec %s\n", Cmd_Argv(1));
                return;
            }
            Com_Printf("execing %s\n", Cmd_Argv(1));
            std::string text(buf.begin(), buf.end());
            Cbuf_InsertText(text.c_str());
        });
        Cbuf_AddText("exec default.cfg\n");
        Cbuf_AddText(CL_DefaultBinds());
        Cbuf_AddText("exec config.cfg\nexec autoexec.cfg\nexec q2dot_config.cfg\n");
        if (!cmdline.empty()) {
            Cbuf_AddText(cmdline.c_str());
            Cbuf_AddText("\n");
        }
    });
    Com_Printf("q2dot initialized. basedir: %s\n", Cvar_VariableString("basedir"));
}

void Q2Console::_ready() {
    if (Engine::get_singleton()->is_editor_hint()) return;
    singleton = this;
    set_physics_process(true);
    set_process(true);
    set_process_unhandled_input(true);
    init_engine();
}

void Q2Console::_physics_process(double delta) {
    if (!initialized) return;
    com_protected([&] {
        NET_Frame();
        Cbuf_Execute();
        CL_SendCommand(delta);
        SV_Frame(delta * 1000.0);
        CL_ReadPackets();
        NET_Flush();
    });
}

void Q2Console::_process(double delta) {
    if (!initialized) return;
    com_protected([&] { CL_Frame(delta); });
}

void Q2Console::_unhandled_input(const Ref<InputEvent> &event) {
    if (!initialized) return;
    if (CL_HandleInput(event)) get_viewport()->set_input_as_handled();
}

void Q2Console::_notification(int what) {
    // no key-up events arrive while unfocused, so release everything
    if (initialized && what == NOTIFICATION_APPLICATION_FOCUS_OUT) CL_ClearKeyStates();
    if (what == NOTIFICATION_WM_CLOSE_REQUEST || what == NOTIFICATION_PREDELETE) {
        if (initialized && what == NOTIFICATION_WM_CLOSE_REQUEST) CL_WriteConfig();
    }
}

void Q2Console::execute(const String &text) {
    CharString cs = text.utf8();
    Cbuf_AddText(cs.get_data());
    Cbuf_AddText("\n");
}

void Q2Console::execute_now(const String &text) {
    CharString cs = text.utf8();
    std::string s = cs.get_data();
    com_protected([&] { Cmd_ExecuteString(s.c_str()); });
}

PackedStringArray Q2Console::complete(const String &partial) {
    PackedStringArray out;
    for (auto &s : Cmd_CompleteCommand(partial.utf8().get_data())) out.push_back(String::utf8(s.c_str()));
    return out;
}

String Q2Console::get_cvar(const String &name) { return String::utf8(Cvar_VariableString(name.utf8().get_data())); }

void Q2Console::set_cvar(const String &name, const String &value) {
    Cvar_Set(name.utf8().get_data(), value.utf8().get_data());
}

void Q2Console::set_view(Node3D *v) {
    view = v;
    CL_SetView(v);
}

void Q2Console::set_console_open(bool open) {
    if (console_open == open) return;
    console_open = open;
    CL_ConsoleToggled(open);
    emit_signal("console_toggled", open);
}

bool Q2Console_IsAvailable() { return Q2Console::singleton != nullptr; }
void Q2Console_Toggle() {
    if (Q2Console::singleton) Q2Console::singleton->set_console_open(!Q2Console::singleton->is_console_open());
}
