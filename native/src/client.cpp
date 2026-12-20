// Client: connection, svc parsing, frame interpolation, prediction, input.
#include "client.h"
#include "cl_local.h"
#include "localization.h"
#include "common.h"
#include "files.h"
#include "server.h"
#include "physworld.h"
#include "refresh.h"

#include <godot_cpp/classes/input.hpp>
#include <godot_cpp/classes/input_event_key.hpp>
#include <godot_cpp/classes/input_event_mouse_button.hpp>
#include <godot_cpp/classes/input_event_mouse_motion.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/file_access.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/classes/input_map.hpp>
#include <godot_cpp/classes/input_event_joypad_button.hpp>

#include <map>
#include <algorithm>
#include <godot_cpp/classes/display_server.hpp>


using namespace godot;

client_static_t cls;
client_state_t cl;

cvar_t *cl_predict, *cl_showmiss, *sensitivity, *m_pitch, *m_yaw, *m_forward, *m_side, *cl_forwardspeed, *cl_sidespeed,
    *cl_upspeed, *cl_run, *freelook, *cl_gun, *hand, *cl_noautoconnect, *cl_thirdperson, *cl_maxfps, *fov;

// ---------------------------------------------------------------------------
// key bindings

static std::map<std::string, std::string> keybindings;  // keyname (lowercase) -> command

const char *Key_GetBinding(const char *command) {
    static std::string out;
    out.clear();
    for (auto &kv : keybindings)
        if (!Q_stricmp(kv.second.c_str(), command)) {
            out = kv.first;
            for (auto &c : out) c = (char)toupper((unsigned char)c);
            break;
        }
    return out.c_str();
}
static bool DisplayServer_HasWindow() { return DisplayServer::get_singleton()->get_name() != String("headless"); }


static std::string lowerstr(const char *s) {
    std::string r(s);
    for (auto &c : r) c = (char)tolower((unsigned char)c);
    return r;
}

// Binds live in Godot's InputMap as actions named "q2:<command>", so they
// can also be edited in Project Settings > Input Map (incl. gamepad events).
// The text keybindings map is kept for bindlist / writeconfig.
static std::vector<StringName> q2_actions;
static bool q2_actions_dirty = true;

static int GodotKeyForName(const std::string &n) {
    std::string u = n;
    for (auto &c : u) c = (char)toupper((unsigned char)c);
    static const std::pair<const char *, int> table[] = {
        {"TAB", KEY_TAB}, {"ENTER", KEY_ENTER}, {"ESCAPE", KEY_ESCAPE}, {"SPACE", KEY_SPACE}, {"BACKSPACE", KEY_BACKSPACE},
        {"UPARROW", KEY_UP}, {"DOWNARROW", KEY_DOWN}, {"LEFTARROW", KEY_LEFT}, {"RIGHTARROW", KEY_RIGHT}, {"ALT", KEY_ALT},
        {"CTRL", KEY_CTRL}, {"SHIFT", KEY_SHIFT}, {"INS", KEY_INSERT}, {"DEL", KEY_DELETE}, {"PGDN", KEY_PAGEDOWN},
        {"PGUP", KEY_PAGEUP}, {"HOME", KEY_HOME}, {"END", KEY_END}, {"PAUSE", KEY_PAUSE}, {"F1", KEY_F1}, {"F2", KEY_F2},
        {"F3", KEY_F3}, {"F4", KEY_F4}, {"F5", KEY_F5}, {"F6", KEY_F6}, {"F7", KEY_F7}, {"F8", KEY_F8}, {"F9", KEY_F9},
        {"F10", KEY_F10}, {"F11", KEY_F11}, {"F12", KEY_F12}, {"KP_INS", KEY_KP_0}, {"KP_END", KEY_KP_1},
        {"KP_DOWNARROW", KEY_KP_2}, {"KP_PGDN", KEY_KP_3}, {"KP_LEFTARROW", KEY_KP_4}, {"KP_5", KEY_KP_5},
        {"KP_RIGHTARROW", KEY_KP_6}, {"KP_HOME", KEY_KP_7}, {"KP_UPARROW", KEY_KP_8}, {"KP_PGUP", KEY_KP_9},
        {"KP_DEL", KEY_KP_PERIOD}, {"KP_PLUS", KEY_KP_ADD}, {"KP_MINUS", KEY_KP_SUBTRACT}, {"KP_SLASH", KEY_KP_DIVIDE},
        {"KP_ENTER", KEY_KP_ENTER}, {"KP_MULTIPLY", KEY_KP_MULTIPLY}, {"SEMICOLON", KEY_SEMICOLON}};
    for (auto &t : table)
        if (u == t.first) return t.second;
    if (u.size() == 1 && (unsigned char)u[0] >= 32 && (unsigned char)u[0] < 127) return (unsigned char)u[0];
    return 0;
}

static Ref<InputEvent> EventForKeyName(const std::string &n) {
    std::string u = n;
    for (auto &c : u) c = (char)toupper((unsigned char)c);
    static const std::pair<const char *, int> mouse[] = {
        {"MOUSE1", MOUSE_BUTTON_LEFT}, {"MOUSE2", MOUSE_BUTTON_RIGHT}, {"MOUSE3", MOUSE_BUTTON_MIDDLE},
        {"MOUSE4", MOUSE_BUTTON_XBUTTON1}, {"MOUSE5", MOUSE_BUTTON_XBUTTON2}, {"MWHEELUP", MOUSE_BUTTON_WHEEL_UP},
        {"MWHEELDOWN", MOUSE_BUTTON_WHEEL_DOWN}};
    for (auto &m : mouse)
        if (u == m.first) {
            Ref<InputEventMouseButton> mb;
            mb.instantiate();
            mb->set_button_index((MouseButton)m.second);
            return mb;
        }
    if (u.compare(0, 4, "JOY") == 0) {
        Ref<InputEventJoypadButton> jb;
        jb.instantiate();
        jb->set_button_index((JoyButton)atoi(u.c_str() + 4));
        return jb;
    }
    int k = GodotKeyForName(n);
    if (!k) return Ref<InputEvent>();
    Ref<InputEventKey> ke;
    ke.instantiate();
    ke->set_keycode((Key)k);
    return ke;
}

static void Bind_RemoveKey(const std::string &key) {
    Ref<InputEvent> ev = EventForKeyName(key);
    if (ev.is_null()) return;
    InputMap *im = InputMap::get_singleton();
    TypedArray<StringName> actions = im->get_actions();
    for (int i = 0; i < actions.size(); i++) {
        StringName a = actions[i];
        if (!String(a).begins_with("q2:")) continue;
        TypedArray<InputEvent> evs = im->action_get_events(a);
        for (int j = 0; j < evs.size(); j++) {
            Ref<InputEvent> e = evs[j];
            if (e.is_valid() && e->is_match(ev, true)) im->action_erase_event(a, e);
        }
    }
    q2_actions_dirty = true;
}

static void Bind_Set(const std::string &key, const std::string &cmd) {
    Bind_RemoveKey(key);
    Ref<InputEvent> ev = EventForKeyName(key);
    if (ev.is_null()) {
        Com_Printf("\"%s\" isn't a valid key\n", key.c_str());
        return;
    }
    InputMap *im = InputMap::get_singleton();
    StringName action = String("q2:") + String::utf8(cmd.c_str());
    if (!im->has_action(action)) im->add_action(action, 0.5f);
    im->action_add_event(action, ev);
    q2_actions_dirty = true;
}

static void Refresh_Q2Actions() {
    if (!q2_actions_dirty) return;
    q2_actions.clear();
    TypedArray<StringName> actions = InputMap::get_singleton()->get_actions();
    for (int i = 0; i < actions.size(); i++) {
        StringName a = actions[i];
        if (String(a).begins_with("q2:")) q2_actions.push_back(a);
    }
    q2_actions_dirty = false;
}

static std::map<std::string, bool> held;  // "action|event" currently down

static void Input_Dispatch(const Ref<InputEvent> &ev) {
    Refresh_Q2Actions();
    bool pressed = ev->is_pressed();
    Ref<InputEventKey> k = ev;
    bool echo = k.is_valid() && k->is_echo();
    // stable id for the physical input, independent of modifiers (as_text() would give
    // "W" on press but "Shift+W" on release if shift went down in between)
    std::string evid;
    Ref<InputEventMouseButton> mbe = ev;
    Ref<InputEventJoypadButton> jbe = ev;
    if (k.is_valid()) evid = std::to_string((int)(k->get_keycode() ? k->get_keycode() : k->get_physical_keycode()));
    else if (mbe.is_valid()) evid = std::to_string(0x2000000 + (int)mbe->get_button_index());
    else if (jbe.is_valid()) evid = std::to_string(0x3000000 + (int)jbe->get_button_index());
    else return;
    for (auto &a : q2_actions) {
        if (!ev->is_action(a, false)) continue;
        std::string cmd = String(a).substr(3).utf8().get_data();
        if (cmd.empty()) continue;
        std::string hk = cmd + "|" + evid;
        if (cmd[0] == '+') {
            if (echo) continue;
            if (pressed) {
                held[hk] = true;
                Cbuf_AddText(va("%s %s\n", cmd.c_str(), evid.c_str()));
            } else if (held[hk]) {
                held[hk] = false;
                Cbuf_AddText(va("-%s %s\n", cmd.c_str() + 1, evid.c_str()));
            }
        } else if (pressed) {
            Cbuf_AddText(cmd.c_str());
            Cbuf_AddText("\n");
        }
    }
}

void CL_ClearKeyStates();
static void Key_ClearStates();
void CL_ClearKeyStates() { Key_ClearStates(); }

static void Key_ClearStates() {
    for (auto &kv : held) {
        if (!kv.second) continue;
        size_t bar = kv.first.find('|');
        std::string cmd = kv.first.substr(0, bar), evid = kv.first.substr(bar + 1);
        Cbuf_AddText(va("-%s %s\n", cmd.c_str() + 1, evid.c_str()));
        kv.second = false;
    }
}

// ---------------------------------------------------------------------------
// buttons (kbutton_t)

struct kbutton_t {
    std::string down[2];
    int state = 0;
};
static kbutton_t in_forward, in_back, in_moveleft, in_moveright, in_up, in_down, in_left, in_right, in_lookup, in_lookdown,
    in_attack, in_use, in_speed, in_strafe;
static int in_impulse;

static void KeyDown(kbutton_t &b) {
    std::string k = Cmd_Argc() > 1 ? Cmd_Argv(1) : "-1";
    if (k == b.down[0] || k == b.down[1]) return;
    if (b.down[0].empty()) b.down[0] = k;
    else if (b.down[1].empty()) b.down[1] = k;
    else return;
    b.state |= 1;
}
static void KeyUp(kbutton_t &b) {
    if (Cmd_Argc() < 2) {
        b.down[0].clear();
        b.down[1].clear();
        b.state = 0;
        return;
    }
    std::string k = Cmd_Argv(1);
    if (b.down[0] == k) b.down[0].clear();
    else if (b.down[1] == k) b.down[1].clear();
    else return;
    if (b.down[0].empty() && b.down[1].empty()) b.state = 0;
}

static void AddButton(const char *name, kbutton_t &b) {
    Cmd_AddCommand(va("+%s", name), [&b] { KeyDown(b); });
    Cmd_AddCommand(va("-%s", name), [&b] { KeyUp(b); });
}

static float KeyState(kbutton_t &b) { return b.state ? 1.0f : 0.0f; }

// ---------------------------------------------------------------------------
// usercmds

static double cmd_msec_accum;
static float mouse_dx, mouse_dy;

static void CL_AdjustAngles(float frametime) {
    float speed = frametime * ((in_speed.state ? 1 : 0) ^ (cl_run->integer ? 1 : 0) ? 2.0f : 1.0f);
    if (!in_strafe.state) {
        cl.viewangles[YAW] -= speed * 140 * KeyState(in_right);
        cl.viewangles[YAW] += speed * 140 * KeyState(in_left);
    }
    cl.viewangles[PITCH] -= speed * 150 * KeyState(in_lookup);
    cl.viewangles[PITCH] += speed * 150 * KeyState(in_lookdown);
}

static void CL_MouseMove() {
    float mx = mouse_dx * sensitivity->value, my = mouse_dy * sensitivity->value;
    mouse_dx = mouse_dy = 0;
    cl.viewangles[YAW] -= m_yaw->value * mx;
    if (freelook->integer)
        cl.viewangles[PITCH] += m_pitch->value * my;
}

// q2repro CL_ClampPitch: the server adds delta_angles to our angles, and the pmove
// only clamps 89..271, so clamp the sum. With a nonzero pitch delta (a loaded game
// keeps the saved pitch there) clamping our own angles alone lets the view go past
// vertical: upside down, with forward/back and left/right inverted.
static void CL_ClampPitch() {
    float pitch = cl.frame.ps.pmove.delta_angles[PITCH];
    float angle = cl.viewangles[PITCH] + pitch;
    if (angle < -180) angle += 360;  // wrapped
    if (angle > 180) angle -= 360;   // wrapped
    angle = Q_clipf(angle, -89, 89);
    cl.viewangles[PITCH] = angle - pitch;
}

// vanilla's 16-bit view angle precision, without its wrap to 0..360: the rerelease
// pmove adds delta_angles to the float angles and only understands sums near
// -90..450 (pitch -389 + delta 300 is fine; wrapped to 331 + 300 it reads as
// looking straight down, and you can't walk)
static float CL_QuantizeAngle(float a) {
    float q = SHORT2ANGLE(ANGLE2SHORT(a));
    return q + 360.0f * roundf((a - q) / 360.0f);
}

static q2cmd_t CL_CreateCmd(int msec) {
    q2cmd_t q{};
    usercmd_t &cmd = q.cmd;
    cmd.msec = (byte)msec;
    bool fast = (in_speed.state ? 1 : 0) ^ (cl_run->integer ? 1 : 0);
    float fwd = cl_forwardspeed->value * (KeyState(in_forward) - KeyState(in_back));
    float side = cl_sidespeed->value * (KeyState(in_moveright) - KeyState(in_moveleft));
    float up = cl_upspeed->value * (KeyState(in_up) - KeyState(in_down));
    if (in_strafe.state) side += cl_sidespeed->value * (KeyState(in_right) - KeyState(in_left));
    if (fast) {
        fwd *= 2;
        side *= 2;
        up *= 2;
    }
    // vanilla quantization: the wire carried shorts, and the game3 pmove expects them
    cmd.forwardmove = (short)Q_clipf(fwd, -32767, 32767);
    cmd.sidemove = (short)Q_clipf(side, -32767, 32767);
    q.ext.upmove = (short)Q_clipf(up, -32767, 32767);
    // rerelease angles are floats, but keep vanilla's 16-bit view angles
    for (int i = 0; i < 3; i++) cmd.angles[i] = CL_QuantizeAngle(cl.viewangles[i]);
    if (in_attack.state) cmd.buttons |= BUTTON_ATTACK;
    if (in_use.state) cmd.buttons |= BUTTON_USE;
    if (q.ext.upmove > 0) cmd.buttons |= BUTTON_JUMP;
    if (q.ext.upmove < 0) cmd.buttons |= BUTTON_CROUCH;
    if (cmd.buttons || cmd.forwardmove || cmd.sidemove || q.ext.upmove) cmd.buttons |= BUTTON_ANY;
    q.ext.impulse = (byte)in_impulse;
    in_impulse = 0;
    q.ext.lightlevel = (byte)cl.lightlevel;
    static cvar_t *cl_showcmd = Cvar_Get("cl_showcmd", "0", 0);
    if (cl_showcmd->integer && (cmd.forwardmove || cmd.sidemove || q.ext.upmove || cmd.buttons))
        Com_Printf("cmd %i: fwd %g side %g up %i buttons %#x  states f%i b%i l%i r%i\n", cmd.msec, cmd.forwardmove, cmd.sidemove,
                   q.ext.upmove, cmd.buttons, in_forward.state, in_back.state, in_moveleft.state, in_moveright.state);
    return q;
}

void CL_SendCommand(double delta) {
    // auto-connect to the local server
    if (cls.state == ca_disconnected && SV_Active() && !cl_noautoconnect->integer && !Cvar_VariableValue("dedicated")) {
        std::string ui = Cvar_Userinfo();
        cls.chan = SV_ConnectLocal(ui);
        if (cls.chan) {
            cls.state = ca_connected;
            cls.servername.clear();
            Com_Printf("Connected to local server.\n");
        }
    }
    if (cls.state == ca_connecting) {
        if (!cls.chan || !cls.chan->alive() || cls.realtime - cls.connect_time > 10000) {
            Com_Printf("Couldn't connect to %s\n", cls.servername.c_str());
            CL_Disconnect();
            return;
        }
        if (!cls.chan->connected()) return;
        // handshake: the server answers with the gamestate or a refusal
        MsgWriter m;
        m.byte_(clc_stringcmd);
        m.string(va("connect %d", Q2DOT_PROTOCOL));
        m.byte_(clc_userinfo);
        m.string(Cvar_Userinfo().c_str());
        cls.chan->send(m.data, true);
        cls.userinfo_modified = false;
        cls.state = ca_connected;
        Com_Printf("Connected to %s\n", cls.servername.c_str());
    }
    if (cls.state != ca_active || !cls.chan) return;

    cmd_msec_accum += delta * 1000.0;
    int msec = (int)cmd_msec_accum;
    if (msec < 1) return;
    cmd_msec_accum -= msec;
    if (msec > 250) msec = 250;

    if (!cls.console_open) {
        CL_AdjustAngles((float)delta);
        CL_MouseMove();
        CL_ClampPitch();
    }
    q2cmd_t cmd = cls.console_open ? q2cmd_t{} : CL_CreateCmd(msec);
    if (cls.console_open) {
        cmd.cmd.msec = (byte)msec;
        cmd.ext.lightlevel = (byte)cl.lightlevel;
        for (int i = 0; i < 3; i++) cmd.cmd.angles[i] = CL_QuantizeAngle(cl.viewangles[i]);
    }

    cl.cmdseq++;
    cl.cmds[cl.cmdseq & CMD_BACKUP_MASK] = cmd;
    cl.cmd_time[cl.cmdseq & CMD_BACKUP_MASK] = cls.realtime;

    if (cls.userinfo_modified) {
        cls.userinfo_modified = false;
        MsgWriter u;
        u.byte_(clc_userinfo);
        u.string(Cvar_Userinfo().c_str());
        cls.chan->send(u.data, true);
    }
    // the last CMD_REDUNDANCY commands, oldest first: the server skips ones it has run
    MsgWriter m;
    int count = std::min(CMD_REDUNDANCY, cl.cmdseq);
    m.byte_(clc_move);
    m.long_(cl.frame.valid ? cl.frame.serverframe : -1);
    m.long_(cl.cmdseq);
    m.byte_(count);
    for (int s = cl.cmdseq - count + 1; s <= cl.cmdseq; s++) m.append(&cl.cmds[s & CMD_BACKUP_MASK], sizeof(q2cmd_t));
    cls.chan->send(m.data, false);

    // record predicted position history for smoothing between physics ticks
    CL_PredictMovement();
}

static bool CL_ForwardToServer(const char *text) {
    if (cls.state < ca_connected || !cls.chan) return false;
    MsgWriter m;
    m.byte_(clc_stringcmd);
    m.string(text);
    cls.chan->send(m.data, true);
    return true;
}

// ---------------------------------------------------------------------------
// connection

static void CL_ClearState() {
    SCR_ClearRerelease();
    cl = client_state_t();
    cl.configstrings.assign(MAX_MAX_CONFIGSTRINGS, std::string());
    cl.entities.assign(MAX_EDICTS, centity_t{});
    CL_ClearEffects();
}

void CL_Disconnect() {
    if (cls.state == ca_disconnected) return;
    if (cls.chan) {
        MsgWriter m;
        m.byte_(clc_stringcmd);
        m.string("disconnect");
        cls.chan->send(m.data, true);
    }
    cls.chan.reset();  // remote: ENet disconnects after the queued "disconnect"
    NET_Flush();
    cls.state = ca_disconnected;
    CL_ClearState();
    if (cls.phys) cls.phys->clear();
    R_ClearWorld();
    Key_ClearStates();
}

// rerelease broadcasts name players as "##P<client>" (q2repro CL_TranslatePlayerNameTokens)
static std::string CL_TranslatePlayerNameTokens(const std::string &s) {
    std::string out;
    for (size_t i = 0; i < s.size();) {
        if (!s.compare(i, 3, "##P") && i + 3 < s.size() && isdigit((unsigned char)s[i + 3])) {
            i += 3;
            int n = 0;
            while (i < s.size() && isdigit((unsigned char)s[i])) n = n * 10 + (s[i++] - '0');
            if (n < MAX_CLIENTS) out += cl.clientinfo[n].name;
            continue;
        }
        out += s[i++];
    }
    return out;
}

// CS_SKYROTATE is "rate" (vanilla) or "rate autorotate" (rerelease). With autorotate 0
// the rate is a fixed orientation in degrees (e.g. rerelease base1: "250 0"), not a speed.
static void CL_SetSky() {
    float rotate = 0;
    int autorotate = 1;
    vec3_t axis = {0, 0, 0};
    sscanf(cl.configstrings[CS_SKYROTATE].c_str(), "%f %d", &rotate, &autorotate);
    sscanf(cl.configstrings[CS_SKYAXIS].c_str(), "%f %f %f", &axis[0], &axis[1], &axis[2]);
    R_SetSky(cl.configstrings[CS_SKY].c_str(), rotate, autorotate != 0, axis);
}

static void CL_PrepRefresh() {
    std::string mapname = cl.configstrings[cl.csr->models + 1];
    Com_Printf("Loading %s...\n", mapname.c_str());
    double t0 = Sys_Milliseconds();

    cl.bsp = BSP_Load(mapname.c_str());
    if (!cl.bsp) Com_Error(ERR_DROP, "Client couldn't load %s", mapname.c_str());
    cls.phys->load(cl.bsp);

    R_BeginRegistration(mapname.c_str());
    for (int i = 1; i < cl.csr->max_models; i++) {
        const std::string &n = cl.configstrings[cl.csr->models + i];
        if (n.empty()) continue;
        cl.model_draw[i] = (n[0] == '#') ? 0 : R_RegisterModel(n.c_str());
        cl.model_clip[i] = (n[0] == '*') ? cl.bsp->InlineModel(n.c_str()) : 0;
    }
    for (int i = 1; i < cl.csr->max_images; i++) {
        const std::string &n = cl.configstrings[cl.csr->images + i];
        if (!n.empty()) cl.image_precache[i] = R_RegisterPic(n.c_str());
    }
    for (int i = 0; i < MAX_CLIENTS; i++)
        if (!cl.configstrings[cl.csr->playerskins + i].empty()) CL_ParseClientinfo(i);
    CL_SetSky();
    R_EndRegistration();
    S_RegisterSounds();
    cl.refresh_prepped = true;
    Com_Printf("Client prepped %s in %.0f ms\n", mapname.c_str(), Sys_Milliseconds() - t0);
}

void CL_ParseClientinfo(int player) {
    clientinfo_t &ci = cl.clientinfo[player];
    std::string s = cl.configstrings[cl.csr->playerskins + player];
    // "name\model/skin"
    size_t bs = s.find('\\');
    ci.name = s.substr(0, bs);
    std::string ms = bs == std::string::npos ? "male/grunt" : s.substr(bs + 1);
    size_t sl = ms.find('/');
    std::string model = sl == std::string::npos ? "male" : ms.substr(0, sl);
    std::string skin = sl == std::string::npos ? "grunt" : ms.substr(sl + 1);
    ci.model = R_RegisterModel(va("players/%s/tris.md2", model.c_str()));
    if (!ci.model) {
        model = "male";
        ci.model = R_RegisterModel("players/male/tris.md2");
    }
    ci.skin = R_RegisterSkin(va("players/%s/%s.pcx", model.c_str(), skin.c_str()));
    if (!ci.skin) ci.skin = R_RegisterSkin(va("players/%s/grunt.pcx", model.c_str()));
    ci.weaponmodel = R_RegisterModel(va("players/%s/weapon.md2", model.c_str()));
}

static void CL_ConfigStringChanged(int i) {
    if (!cl.refresh_prepped) return;
    const std::string &s = cl.configstrings[i];
    const cs_remap_t *c = cl.csr;
    if (i == CS_SKY || i == CS_SKYAXIS || i == CS_SKYROTATE) CL_SetSky();
    if (i >= c->models && i < c->models + c->max_models) {
        cl.model_draw[i - c->models] = (s.empty() || s[0] == '#') ? 0 : R_RegisterModel(s.c_str());
        cl.model_clip[i - c->models] = (!s.empty() && s[0] == '*') ? cl.bsp->InlineModel(s.c_str()) : 0;
    } else if (i >= c->images && i < c->images + c->max_images) {
        cl.image_precache[i - c->images] = R_RegisterPic(s.c_str());
    } else if (i >= c->sounds && i < c->sounds + c->max_sounds) {
        S_RegisterSound(i - c->sounds);
    } else if (i >= c->playerskins && i < c->playerskins + MAX_CLIENTS) {
        CL_ParseClientinfo(i - c->playerskins);
    }
}

// ---------------------------------------------------------------------------
// parsing

static void CL_ParseFrame(MsgReader &r) {
    frame_t fr;
    fr.serverframe = r.long_();
    fr.deltaframe = r.long_();
    fr.cmdseq = r.long_();
    int ab = r.byte_();
    fr.areabits.resize(std::max(ab, 0));
    if (ab > 0) r.read(fr.areabits.data(), ab);

    if (r.byte_() != svc_playerinfo) Com_Error(ERR_DROP, "CL_ParseFrame: not playerinfo");
    r.read(&fr.ps, sizeof(fr.ps));
    if (r.byte_() != svc_packetentities) Com_Error(ERR_DROP, "CL_ParseFrame: not packetentities");
    int n = r.short_();
    fr.entities.resize(std::max(n, 0));
    if (n > 0) r.read(fr.entities.data(), n * sizeof(entity_state_t));
    fr.valid = !r.bad;

    // entity lerp bookkeeping
    for (auto &st : fr.entities) {
        if (st.number <= 0 || st.number >= MAX_EDICTS) continue;
        centity_t &ce = cl.entities[st.number];
        bool continuous = ce.serverframe == cl.frame.serverframe && cl.frame.valid && ce.current.modelindex == st.modelindex;
        if (continuous) {
            vec3_t d;
            VectorSubtract(st.origin, ce.current.origin, d);
            if (fabsf(d[0]) > 512 || fabsf(d[1]) > 512 || fabsf(d[2]) > 512) continuous = false;
            if (st.event == EV_PLAYER_TELEPORT || st.event == EV_OTHER_TELEPORT) continuous = false;
        }
        double servertime = fr.serverframe * (double)cl.frame_ms;
        if (continuous) {
            ce.prev = ce.current;
            if (ce.current_frame != st.frame) {
                ce.last_frame = ce.current.frame;
                ce.current_frame = st.frame;
                ce.frame_servertime = servertime;
            }
        } else {
            ce.current_frame = ce.last_frame = st.frame;
            ce.frame_servertime = servertime;
            // new to this update: lerp in from old_origin (e.g. a projectile's muzzle point), as vanilla does
            ce.prev = st;
            if (st.event == EV_OTHER_TELEPORT) VectorCopy(st.origin, ce.prev.origin);
            else VectorCopy(st.old_origin, ce.prev.origin);
            ce.prev.frame = st.frame;
        }
        ce.current = st;
        ce.serverframe = fr.serverframe;
    }

    cl.oldframe = cl.frame;
    if (!cl.oldframe.valid) cl.oldframe = fr;
    cl.frame = fr;
    cl.frame_time = cls.realtime;
    CL_CheckPredictionError();

    if (cls.state == ca_connected && cl.refresh_prepped) {
        cls.state = ca_active;
        cl.predicted_valid = false;
        // vanilla: only the predicted angles start from the server's. The game already
        // set delta_angles so that our command angles + delta = the spawn angles;
        // copying them into cl.viewangles as well would count them twice
        for (int i = 0; i < 3; i++) cl.predicted_angles[i] = fr.ps.viewangles[i];
        Com_Printf("Entered the game.\n");
        if (!cls.console_open && !Engine::get_singleton()->is_editor_hint() && DisplayServer_HasWindow())
            Input::get_singleton()->set_mouse_mode(Input::MOUSE_MODE_CAPTURED);
        Cvar_Set("_q2dot_ingame", "1");
    }
    CL_FireEntityEvents();
    CL_LinkClipEntities();
}

static void CL_ParseFog(MsgReader &r) {
    // q2repro CL_ParseFog / V_FogParamsChanged
    unsigned bits = r.byte_();
    if (bits & BIT(7)) bits |= (unsigned)r.byte_() << 8;
    cl_fog_t now;
    CL_CurrentFog(now);
    cl_fog_t next = cl.fog_end;
    int time = 0;
    if (bits & BIT(0)) {
        next.density = r.float_();
        next.sky_factor = r.byte_() / 255.0f;
    }
    if (bits & BIT(1)) next.color[0] = r.byte_() / 255.0f;
    if (bits & BIT(2)) next.color[1] = r.byte_() / 255.0f;
    if (bits & BIT(3)) next.color[2] = r.byte_() / 255.0f;
    if (bits & BIT(4)) time = (uint16_t)r.short_();
    if (bits & BIT(5)) next.hf_falloff = r.float_();
    if (bits & BIT(6)) next.hf_density = r.float_();
    if (bits & BIT(8)) next.hf_start[0] = r.byte_() / 255.0f;
    if (bits & BIT(9)) next.hf_start[1] = r.byte_() / 255.0f;
    if (bits & BIT(10)) next.hf_start[2] = r.byte_() / 255.0f;
    if (bits & BIT(11)) next.hf_start[3] = (float)r.long_();
    if (bits & BIT(12)) next.hf_end[0] = r.byte_() / 255.0f;
    if (bits & BIT(13)) next.hf_end[1] = r.byte_() / 255.0f;
    if (bits & BIT(14)) next.hf_end[2] = r.byte_() / 255.0f;
    if (bits & BIT(15)) next.hf_end[3] = (float)r.long_();
    cl.fog_start = now;
    cl.fog_end = next;
    cl.fog_lerp_start = cls.realtime;
    cl.fog_lerp_time = time;
}

void CL_CurrentFog(cl_fog_t &out) {
    double t = cl.fog_lerp_time > 0 ? (cls.realtime - cl.fog_lerp_start) / cl.fog_lerp_time : 1.0;
    if (t >= 1) {
        out = cl.fog_end;
        return;
    }
    float f = (float)std::max(0.0, t), b = 1 - f;
    const cl_fog_t &s = cl.fog_start, &e = cl.fog_end;
    for (int i = 0; i < 3; i++) out.color[i] = s.color[i] * b + e.color[i] * f;
    for (int i = 0; i < 4; i++) {
        out.hf_start[i] = s.hf_start[i] * b + e.hf_start[i] * f;
        out.hf_end[i] = s.hf_end[i] * b + e.hf_end[i] * f;
    }
    out.density = s.density * b + e.density * f;
    out.sky_factor = s.sky_factor * b + e.sky_factor * f;
    out.hf_density = s.hf_density * b + e.hf_density * f;
    out.hf_falloff = s.hf_falloff * b + e.hf_falloff * f;
}

void CL_ParseServerMessage(const std::vector<uint8_t> &pkt) {
    MsgReader r(pkt.data(), pkt.size());
    bool need_prep = false;
    // recent ops and where they started, for diagnosing a misparse
    int hist_op[8] = {}, hist_pos[8] = {}, nhist = 0;
    while (!r.eof()) {
        if (r.bad) Com_Error(ERR_DROP, "CL_ParseServerMessage: bad read");
        hist_pos[nhist & 7] = (int)r.pos;
        int op = r.byte_();
        hist_op[nhist++ & 7] = op;
        if (op <= 0 || op >= svc_last) {
            std::string h;
            for (int i = std::max(0, nhist - 8); i < nhist; i++) h += va(" %d@%d", hist_op[i & 7], hist_pos[i & 7]);
            Com_Printf("packet size %d, last ops (svc@offset):%s\n", (int)pkt.size(), h.c_str());
            if (nhist >= 2) {
                int from = hist_pos[(nhist - 2) & 7];
                std::string hex;
                for (int i = from; i < std::min((int)pkt.size(), from + 48); i++) hex += va("%02x ", pkt[i]);
                Com_Printf("bytes from previous op: %s\n", hex.c_str());
            }
        }
        switch (op) {
        case svc_nop: break;
        case svc_disconnect:
            Com_Printf("Server disconnected\n");
            CL_Disconnect();
            return;
        case svc_reconnect:
            cls.state = ca_connected;
            cl.refresh_prepped = false;
            break;
        case svc_print: {
            int level = r.byte_();
            std::string s = CL_TranslatePlayerNameTokens(Loc_Localize(r.string().c_str()));
            if (level == PRINT_CHAT) S_StartLocalSound("misc/talk.wav");
            if (cgame && (level == PRINT_CENTER || level == PRINT_TYPEWRITER)) {
                cgame->ParseCenterPrint(s.c_str(), 0, level == PRINT_CENTER);
                Com_Printf("%s\n", s.c_str());
                break;
            }
            Com_Printf("%s", s.c_str());
            if (cgame) cgame->NotifyMessage(0, s.c_str(), level == PRINT_CHAT);
            else CL_AddNotify(s.c_str());
            break;
        }
        case svc_centerprint: {
            std::string s = Loc_Localize(r.string().c_str());
            if (cgame) {
                cgame->ParseCenterPrint(s.c_str(), 0, false);
                Com_Printf("\n%s\n", s.c_str());
            } else {
                SCR_CenterPrint(s.c_str());
            }
            break;
        }
        case svc_stufftext: {
            std::string s = r.string();
            Cbuf_AddText(s.c_str());
            break;
        }
        case svc_serverdata: {
            CL_ClearState();
            int proto = r.long_();
            if (proto != Q2DOT_PROTOCOL) Com_Error(ERR_DROP, "Server uses protocol %i, not %i", proto, Q2DOT_PROTOCOL);
            cl.servercount = r.long_();
            r.byte_();
            cl.gamedir = r.string();
            cl.playernum = r.short_();
            std::string levelname = r.string();
            int game_type = r.byte_();  // 0 = game3 (vanilla layout), 1 = rerelease
            cl.csr = game_type ? &cs_remap_rerelease : &cs_remap_old;
            cl.solid32 = r.byte_() != 0;
            cl.frame_ms = r.short_();
            if (cl.frame_ms <= 0) cl.frame_ms = 100;
            PmoveInit(&cl.pmp);
            CG_Load(game_type != 0);
            Com_Printf("\n\n\35\36\36\36\36\36\36\36\36\36\36\36\36\36\36\36\36\36\36\36\36\36\36\36\36\36\36\36\36\36\36\36\36\36\36\37\n\n");
            Com_Printf("%s\n\n", Loc_Localize(levelname.c_str()).c_str());
            cls.state = ca_connected;
            need_prep = true;
            break;
        }
        case svc_configstring: {
            int i = r.short_();
            std::string s = r.string();
            if (i < 0 || i >= cl.csr->end) Com_Error(ERR_DROP, "configstring %i out of range (end %i, state %i)", i, cl.csr->end, cls.state);
            cl.configstrings[i] = s;
            CL_ConfigStringChanged(i);
            if (cgame) cgame->ParseConfigString(i, s.c_str());
            break;
        }
        case svc_sound: CL_ParseStartSound(r); break;
        case svc_temp_entity: CL_ParseTEnt(r); break;
        case svc_muzzleflash: CL_ParseMuzzleFlash(r); break;
        case svc_muzzleflash2: CL_ParseMuzzleFlash2(r); break;
        // rerelease (KEX) messages the game writes itself
        case svc_muzzleflash3: CL_ParseMuzzleFlash3(r); break;
        case svc_fog: CL_ParseFog(r); break;
        case svc_damage: {
            // q2repro CL_ParseDamage: 5 bits damage, then health / armor / power bits
            int n = r.byte_();
            for (int i = 0; i < n; i++) {
                int enc = r.byte_();
                vec3_t dir, color = {0, 0, 0};
                r.dir(dir);
                if (enc & 0x20) color[0] += 1;                // health
                if (enc & 0x80) color[1] += 1;                // power armor (shield)
                if (enc & 0x40) for (int k = 0; k < 3; k++) color[k] += 1;  // armor
                VectorNormalize(color);
                SCR_AddToDamageDisplay(enc & 0x1f, color, dir);
            }
            break;
        }
        case svc_poi: {
            int id = (uint16_t)r.short_();
            int ms = (uint16_t)r.short_();
            vec3_t pos;
            r.pos3(pos);
            int image = (uint16_t)r.short_();
            int color = r.byte_();
            int flags = r.byte_();
            if (ms == 0xffff) SCR_RemovePOI(id);
            else SCR_AddPOI(id, ms, pos, image, color, flags);
            break;
        }
        case svc_help_path: {
            r.byte_();  // first in the chain
            r.pos3(cl.help_path_pos);
            r.dir(cl.help_path_dir);
            cl.help_path_time = cls.realtime;
            CL_HelpPathEffect(cl.help_path_pos, cl.help_path_dir);
            break;
        }
        case svc_achievement: {
            std::string a = r.string();
            Com_DPrintf("achievement: %s\n", a.c_str());
            break;
        }
        case svc_layout: cl.layout = r.string(); break;
        case svc_inventory:
            for (int i = 0; i < MAX_ITEMS; i++) cl.inventory[i] = r.short_();
            break;
        case svc_frame: CL_ParseFrame(r); break;
        default:
            Com_Error(ERR_DROP, "CL_ParseServerMessage: illegible server message %i", op);
        }
        if (need_prep && (r.eof() || (r.pos < r.size && r.data[r.pos] != svc_configstring))) {
            need_prep = false;
            CL_PrepRefresh();
        }
    }
    if (need_prep) CL_PrepRefresh();
}

void CL_ReadPackets() {
    std::vector<uint8_t> pkt;
    while (cls.chan && cls.chan->recv(pkt)) CL_ParseServerMessage(pkt);
    if (cls.state >= ca_connected && cls.chan && !cls.chan->alive()) {
        Com_Printf("Connection to %s lost\n", cls.servername.c_str());
        CL_Disconnect();
    }
}

// ---------------------------------------------------------------------------
// render frame

// Vanilla client clock: cl.time runs at real speed and is clamped into the window
// between the previous and current server frame, so frame arrival jitter doesn't
// leak into interpolation.
static void CL_AdvanceTime(double msec) {
    double servertime = cl.frame.serverframe * (double)cl.frame_ms;
    cl.time += msec;
    if (cl.time > servertime) cl.time = servertime;
    else if (cl.time < servertime - cl.frame_ms) cl.time = servertime - cl.frame_ms;
    cl.lerpfrac = (float)(1.0 - (servertime - cl.time) / cl.frame_ms);
}

// screen_blend, then damage_blend over it (V_AddBlend)
void CL_CombineBlends(const player_state_t *ps, float out[4]) {
    Vector4Copy(ps->screen_blend, out);
    const float *d = ps->damage_blend;
    if (d[3] <= 0) return;
    float a2 = out[3] + (1 - out[3]) * d[3];
    float a3 = out[3] / a2;
    for (int i = 0; i < 3; i++) out[i] = out[i] * a3 + d[i] * (1 - a3);
    out[3] = a2;
}

static void CL_CalcViewValues(refdef_t &fd) {
    player_state_t *ps = &cl.frame.ps;
    player_state_t *ops = &cl.oldframe.ps;
    float lerp = cl.lerpfrac;

    // see if the player entity was teleported this frame
    if (fabsf(ops->pmove.origin[0] - ps->pmove.origin[0]) > 256 || fabsf(ops->pmove.origin[1] - ps->pmove.origin[1]) > 256 ||
        fabsf(ops->pmove.origin[2] - ps->pmove.origin[2]) > 256)
        ops = ps;
    // rerelease keeps viewheight apart from viewoffset (always 0 for game3 DLLs)
    vec3_t oofs, nofs;
    VectorCopy(ops->viewoffset, oofs);
    VectorCopy(ps->viewoffset, nofs);
    oofs[2] += ops->pmove.viewheight;
    nofs[2] += ps->pmove.viewheight;

    if (cl_predict->integer && !(ps->pmove.pm_flags & PMF_NO_PREDICTION) && cl.predicted_valid) {
        float phys_frac = (float)Engine::get_singleton()->get_physics_interpolation_fraction();
        for (int i = 0; i < 3; i++)
            fd.vieworg[i] = cl.predicted_origin_prev[i] + phys_frac * (cl.predicted_origin[i] - cl.predicted_origin_prev[i]) +
                            oofs[i] + lerp * (nofs[i] - oofs[i]) - (1.0f - lerp) * cl.prediction_error[i];
        // smooth out stair climbing
        double delta = cls.realtime - cl.predicted_step_time;
        float raw_z = fd.vieworg[2];
        if (delta < 100) fd.vieworg[2] -= cl.predicted_step * (float)(100 - delta) * 0.01f;
        static cvar_t *cl_viewlog = Cvar_Get("cl_viewlog", "0", 0);
        if (cl_viewlog->integer)
            Com_Printf("VIEW %.2f z=%.3f raw=%.3f prev=%.3f cur=%.3f frac=%.3f step=%.2f d=%.1f\n", cls.realtime, fd.vieworg[2], raw_z,
                       cl.predicted_origin_prev[2], cl.predicted_origin[2], phys_frac, cl.predicted_step, delta);
    } else {
        for (int i = 0; i < 3; i++)
            fd.vieworg[i] = ops->pmove.origin[i] + oofs[i] + lerp * (ps->pmove.origin[i] + nofs[i] - (ops->pmove.origin[i] + oofs[i]));
    }

    if (ps->pmove.pm_type < PM_DEAD) {
        for (int i = 0; i < 3; i++) fd.viewangles[i] = cl.predicted_angles[i];
    } else {
        for (int i = 0; i < 3; i++) fd.viewangles[i] = LerpAngle(ops->viewangles[i], ps->viewangles[i], lerp);
    }
    for (int i = 0; i < 3; i++) fd.viewangles[i] += LerpAngle(ops->kick_angles[i], ps->kick_angles[i], lerp);

    float ofov = ops->fov, nfov = ps->fov;
    fd.fov_x = ofov + lerp * (nfov - ofov);
    if (cgame) {
        // q2repro (extended): lerp the server blends unless the old one was clear,
        // then mix in the cgame pmove's liquid tint; damage is drawn as a vignette
        float bf = ops->screen_blend[3] ? lerp : 1, df = ops->damage_blend[3] ? lerp : 1;
        for (int i = 0; i < 4; i++) {
            cl.view_screen_blend[i] = ops->screen_blend[i] + bf * (ps->screen_blend[i] - ops->screen_blend[i]);
            cl.view_damage_blend[i] = ops->damage_blend[i] + df * (ps->damage_blend[i] - ops->damage_blend[i]);
        }
        const float *pb = cl.predicted_screen_blend;
        if (pb[3] > 0) {
            float *sb = cl.view_screen_blend;
            float a2 = sb[3] + (1 - sb[3]) * pb[3];
            float a3 = sb[3] / a2;
            for (int i = 0; i < 3; i++) sb[i] = pb[i] + a3 * (sb[i] - pb[i]);
            sb[3] = a2;
        }
        Vector4Copy(cl.view_screen_blend, fd.blend);
        fd.rdflags = ps->rdflags | cl.predicted_rdflags;
    } else {
        // vanilla: one combined full-screen blend
        CL_CombineBlends(ps, cl.view_screen_blend);
        Vector4Clear(cl.view_damage_blend);
        Vector4Copy(cl.view_screen_blend, fd.blend);
        fd.rdflags = ps->rdflags;
    }
    VectorCopy(fd.vieworg, cl.vieworg);
    VectorCopy(fd.viewangles, cl.refdef_viewangles);
    cl.refdef_fov_x = fd.fov_x;
    AngleVectors(fd.viewangles, cl.v_forward, cl.v_right, cl.v_up);
}

static void CL_AddViewWeapon(refdef_t &fd) {
    player_state_t *ps = &cl.frame.ps;
    player_state_t *ops = &cl.oldframe.ps;
    if (!cl_gun->integer || hand->integer == 2 || cl_thirdperson->integer) return;
    if (ps->fov > 90) return;  // zoomed
    if (!ps->gunindex) return;
    r_entity_t gun;
    gun.model = cl.model_draw[ps->gunindex];
    if (!gun.model) return;
    for (int i = 0; i < 3; i++) {
        gun.origin[i] = fd.vieworg[i] + ops->gunoffset[i] + cl.lerpfrac * (ps->gunoffset[i] - ops->gunoffset[i]);
        gun.angles[i] = fd.viewangles[i] + LerpAngle(ops->gunangles[i], ps->gunangles[i], cl.lerpfrac);
    }
    // KEX: the gun animates at ps->gunrate (10 Hz default) whatever the server tick
    double servertime = cl.frame.serverframe * (double)cl.frame_ms;
    if (ops->gunindex != ps->gunindex) {
        cl.weapon.frame = cl.weapon.last_frame = ps->gunframe;
        cl.weapon.server_time = servertime;
    } else if (cl.weapon.frame == -1 || cl.weapon.frame != ps->gunframe) {
        cl.weapon.frame = ps->gunframe;
        cl.weapon.last_frame = ops->gunframe;
        cl.weapon.server_time = servertime;
    }
    float gun_ms = 1000.0f / (ps->gunrate ? ps->gunrate : 10);
    gun.frame = cl.weapon.frame;
    gun.oldframe = cl.weapon.last_frame;
    gun.backlerp = Q_clipf(1.0f - (float)((cl.time - (cl.weapon.server_time - cl.frame_ms)) / gun_ms), 0, 1);
    gun.flags = RF_MINLIGHT | RF_DEPTHHACK | RF_WEAPONMODEL;
    gun.key = -1;
    VectorCopy(gun.origin, gun.oldorigin);
    fd.entities.push_back(gun);
}

void CL_Frame(double delta) {
    cls.realtime += delta * 1000.0;
    cls.frametime = (float)delta;

    if (cls.state != ca_active || !cl.refresh_prepped) {
        SCR_DrawLoading();
        return;
    }
    CL_AdvanceTime(delta * 1000.0);

    refdef_t fd;
    fd.time = (float)(cls.realtime * 0.001);
    {
        cl_fog_t fog;
        CL_CurrentFog(fog);
        VectorCopy(fog.color, fd.fog_color);
        fd.fog_density = fog.density;
        fd.fog_sky_factor = fog.sky_factor;
        for (int i = 0; i < 4; i++) {
            fd.hfog_start[i] = fog.hf_start[i];
            fd.hfog_end[i] = fog.hf_end[i];
        }
        fd.hfog_density = fog.hf_density;
        fd.hfog_falloff = fog.hf_falloff;
    }
    CL_CalcViewValues(fd);
    CL_RunLightStyles(fd);
    CL_AddPacketEntities(fd);
    CL_AddViewWeapon(fd);
    CL_AddEffects(fd);
    R_RenderFrame(fd);
    S_Update(fd);
    SCR_DrawHUD();
}

// ---------------------------------------------------------------------------
// input from Godot

static Node3D *cl_view;

void CL_SetView(Node3D *view) {
    cl_view = view;
    R_SetView(view);
}

void CL_ConsoleToggled(bool open) {
    cls.console_open = open;
    if (open) Key_ClearStates();
    Input::get_singleton()->set_mouse_mode(open ? Input::MOUSE_MODE_VISIBLE : Input::MOUSE_MODE_CAPTURED);
}

bool CL_HandleInput(const Ref<InputEvent> &ev) {
    Ref<InputEventKey> k = ev;
    if (k.is_valid()) {
        int code = (int)k->get_keycode();
        if (code == KEY_QUOTELEFT || (int)k->get_physical_keycode() == KEY_QUOTELEFT) {
            if (k->is_pressed() && !k->is_echo() && Q2Console_IsAvailable()) Q2Console_Toggle();
            return true;
        }
        if (cls.console_open) return false;
        if (code == KEY_ESCAPE && k->is_pressed()) {
            if (Q2Console_IsAvailable()) Q2Console_Toggle();
            return true;
        }
        Input_Dispatch(ev);
        return true;
    }
    if (cls.console_open) return false;
    Ref<InputEventMouseMotion> mm = ev;
    if (mm.is_valid()) {
        if (Input::get_singleton()->get_mouse_mode() == Input::MOUSE_MODE_CAPTURED) {
            Vector2 rel = mm->get_relative();
            mouse_dx += rel.x;
            mouse_dy += rel.y;
        }
        return true;
    }
    Ref<InputEventJoypadButton> jb = ev;
    if (jb.is_valid()) {
        Input_Dispatch(ev);
        return true;
    }
    Ref<InputEventMouseButton> mb = ev;
    if (mb.is_valid()) {
        if (Input::get_singleton()->get_mouse_mode() != Input::MOUSE_MODE_CAPTURED && mb->is_pressed()) {
            Input::get_singleton()->set_mouse_mode(Input::MOUSE_MODE_CAPTURED);
            return true;
        }
        Input_Dispatch(ev);
        return true;
    }
    return false;
}

// ---------------------------------------------------------------------------

void CL_WriteConfig() {
    std::string out = "// generated by q2dot\n";
    for (auto &kv : keybindings)
        if (!kv.second.empty()) out += va("bind %s \"%s\"\n", kv.first.c_str(), kv.second.c_str());
    Cvar_WriteArchive(out);
    std::string path = FS_WriteDir() + "/q2dot_config.cfg";
    FILE *f = fopen(path.c_str(), "w");
    if (f) {
        fputs(out.c_str(), f);
        fclose(f);
    }
}

static const char *default_binds =
    "bind w +forward\nbind s +back\nbind a +moveleft\nbind d +moveright\n"
    "bind SPACE +moveup\nbind c +movedown\nbind CTRL +movedown\nbind SHIFT +speed\n"
    "bind MOUSE1 +attack\nbind MOUSE2 +moveup\nbind e +use\nbind f +use\n"
    "bind MWHEELUP weapprev\nbind MWHEELDOWN weapnext\nbind q weaplast\n"
    "bind 1 \"use Blaster\"\nbind 2 \"use Shotgun\"\nbind 3 \"use Super Shotgun\"\nbind 4 \"use Machinegun\"\n"
    "bind 5 \"use Chaingun\"\nbind 6 \"use Grenade Launcher\"\nbind 7 \"use Rocket Launcher\"\nbind 8 \"use HyperBlaster\"\n"
    "bind 9 \"use Railgun\"\nbind 0 \"use BFG10K\"\nbind g \"use grenades\"\n"
    "bind TAB inven\nbind F1 cmd help\nbind i inven\nbind ENTER invuse\nbind [ invprev\nbind ] invnext\n"
    "bind UPARROW +forward\nbind DOWNARROW +back\nbind LEFTARROW +left\nbind RIGHTARROW +right\n";

void CL_Init() {
    cls = client_static_t();
    cls.phys = std::make_unique<PhysWorld>();
    CL_ClearState();

    cl_predict = Cvar_Get("cl_predict", "1", 0);
    cl_showmiss = Cvar_Get("cl_showmiss", "0", 0);
    sensitivity = Cvar_Get("sensitivity", "3", CVAR_ARCHIVE);
    m_pitch = Cvar_Get("m_pitch", "0.022", CVAR_ARCHIVE);
    m_yaw = Cvar_Get("m_yaw", "0.022", 0);
    m_forward = Cvar_Get("m_forward", "1", 0);
    m_side = Cvar_Get("m_side", "1", 0);
    cl_forwardspeed = Cvar_Get("cl_forwardspeed", "200", 0);
    cl_sidespeed = Cvar_Get("cl_sidespeed", "200", 0);
    cl_upspeed = Cvar_Get("cl_upspeed", "200", 0);
    cl_run = Cvar_Get("cl_run", "1", CVAR_ARCHIVE);
    freelook = Cvar_Get("freelook", "1", CVAR_ARCHIVE);
    cl_gun = Cvar_Get("cl_gun", "1", 0);
    cl_noautoconnect = Cvar_Get("cl_noautoconnect", "0", 0);
    cl_thirdperson = Cvar_Get("cl_thirdperson", "0", 0);
    cl_maxfps = Cvar_Get("cl_maxfps", "0", 0);

    // userinfo
    Cvar_Get("name", "Player", CVAR_USERINFO | CVAR_ARCHIVE);
    Cvar_Get("skin", "male/grunt", CVAR_USERINFO | CVAR_ARCHIVE);
    Cvar_Get("rate", "25000", CVAR_USERINFO | CVAR_ARCHIVE);
    Cvar_Get("msg", "1", CVAR_USERINFO | CVAR_ARCHIVE);
    hand = Cvar_Get("hand", "0", CVAR_USERINFO | CVAR_ARCHIVE);
    fov = Cvar_Get("fov", "90", CVAR_USERINFO | CVAR_ARCHIVE);
    Cvar_Get("gender", "male", CVAR_USERINFO | CVAR_ARCHIVE);
    Cvar_Get("spectator", "0", CVAR_USERINFO);

    AddButton("forward", in_forward);
    AddButton("back", in_back);
    AddButton("moveleft", in_moveleft);
    AddButton("moveright", in_moveright);
    AddButton("moveup", in_up);
    AddButton("movedown", in_down);
    AddButton("left", in_left);
    AddButton("right", in_right);
    AddButton("lookup", in_lookup);
    AddButton("lookdown", in_lookdown);
    AddButton("attack", in_attack);
    AddButton("use", in_use);
    AddButton("speed", in_speed);
    AddButton("strafe", in_strafe);
    Cmd_AddCommand("+mlook", [] {});
    Cmd_AddCommand("-mlook", [] {});
    Cmd_AddCommand("+klook", [] {});
    Cmd_AddCommand("-klook", [] {});
    Cmd_AddCommand("centerview", [] { cl.viewangles[PITCH] = 0; });
    Cmd_AddCommand("impulse", [] { in_impulse = atoi(Cmd_Argv(1)); });

    Cmd_AddCommand("bind", [] {
        if (Cmd_Argc() < 2) {
            Com_Printf("bind <key> [command] : attach a command to a key\n");
            return;
        }
        std::string k = lowerstr(Cmd_Argv(1));
        if (Cmd_Argc() == 2) {
            auto it = keybindings.find(k);
            if (it != keybindings.end()) Com_Printf("\"%s\" = \"%s\"\n", Cmd_Argv(1), it->second.c_str());
            else Com_Printf("\"%s\" is not bound\n", Cmd_Argv(1));
            return;
        }
        std::string cmd = Cmd_ArgsFrom(2);
        keybindings[k] = cmd;
        Bind_Set(k, cmd);
    });
    Cmd_AddCommand("unbind", [] {
        std::string k = lowerstr(Cmd_Argv(1));
        keybindings.erase(k);
        Bind_RemoveKey(k);
    });
    Cmd_AddCommand("unbindall", [] {
        for (auto &kv : keybindings) Bind_RemoveKey(kv.first);
        keybindings.clear();
    });
    Cmd_AddCommand("bindlist", [] {
        for (auto &kv : keybindings) Com_Printf("%s \"%s\"\n", kv.first.c_str(), kv.second.c_str());
    });
    Cmd_AddCommand("cmd", [] {
        if (cls.state < ca_connected) {
            Com_Printf("Can't \"cmd\", not connected\n");
            return;
        }
        std::string s = Cmd_Args();
        CL_ForwardToServer(s.c_str());
    });
    Cmd_AddCommand("disconnect", [] {
        CL_Disconnect();
        if (SV_Active()) SV_Shutdown("Disconnected\n");
    });
    // reconnect: remote -> connect again; local -> the auto-connect picks it up
    Cmd_AddCommand("reconnect", [] {
        std::string s = cls.servername;
        CL_Disconnect();
        if (!s.empty()) Cbuf_AddText(va("connect \"%s\"\n", s.c_str()));
    });
    Cmd_AddCommand("connect", [] {
        if (Cmd_Argc() != 2) {
            Com_Printf("usage: connect <host>[:port]\n");
            return;
        }
        std::string host = Cmd_Argv(1);
        int port = PORT_SERVER;
        size_t colon = host.rfind(':');
        if (colon != std::string::npos && host.find(':') == colon) {  // not an IPv6 literal
            port = atoi(host.c_str() + colon + 1);
            host.resize(colon);
        }
        CL_Disconnect();
        if (SV_Active()) SV_Shutdown("Server quit\n");
        cls.chan = NET_ClientConnect(host.c_str(), port);
        if (!cls.chan) return;
        cls.servername = Cmd_Argv(1);
        cls.state = ca_connecting;
        cls.connect_time = cls.realtime;
        Com_Printf("Connecting to %s...\n", cls.servername.c_str());
    });
    Cmd_AddCommand("writeconfig", [] { CL_WriteConfig(); });
    Cmd_AddCommand("userinfo", [] { Com_Printf("%s\n", Cvar_Userinfo().c_str()); });
    // simkey <keyname> <0|1> [shift]: inject a real key event through Godot's Input (for testing binds)
    Cmd_AddCommand("simkey", [] {
        if (Cmd_Argc() < 3) {
            Com_Printf("simkey <key> <0|1> [shift]\n");
            return;
        }
        Ref<InputEvent> ev = EventForKeyName(Cmd_Argv(1));
        if (ev.is_null()) return;
        ev->call("set_pressed", atoi(Cmd_Argv(2)) != 0);
        Ref<InputEventKey> k = ev;
        if (k.is_valid() && Cmd_Argc() > 3) k->set_shift_pressed(true);
        Input::get_singleton()->parse_input_event(ev);
    });
    Cmd_AddCommand("setviewangles", [] {
        for (int i = 0; i < 3 && i + 1 < Cmd_Argc(); i++) cl.viewangles[i] = (float)atof(Cmd_Argv(i + 1));
    });
    Cmd_AddCommand("viewpos", [] {
        Com_Printf("(%i %i %i) : %i\n", (int)cl.vieworg[0], (int)cl.vieworg[1], (int)cl.vieworg[2], (int)cl.refdef_viewangles[YAW]);
        Com_Printf("view pitch %.1f  cmd angles %.1f %.1f  delta %.1f %.1f\n", cl.refdef_viewangles[PITCH], cl.viewangles[PITCH],
                   cl.viewangles[YAW], cl.frame.ps.pmove.delta_angles[PITCH], cl.frame.ps.pmove.delta_angles[YAW]);
        const player_state_t &ps = cl.frame.ps;
        Com_Printf("contents %#x  blend %.2f %.2f %.2f %.2f  rdflags %#x  pm_type %i\n", CL_PointContents(cl.vieworg),
                   ps.screen_blend[0], ps.screen_blend[1], ps.screen_blend[2], ps.screen_blend[3], ps.rdflags, ps.pmove.pm_type);
        const float *vb = cl.view_screen_blend, *vd = cl.view_damage_blend;
        Com_Printf("view blend %.2f %.2f %.2f %.2f  damage %.2f %.2f %.2f %.2f  rdflags %#x\n", vb[0], vb[1], vb[2], vb[3], vd[0], vd[1],
                   vd[2], vd[3], ps.rdflags | cl.predicted_rdflags);
    });
    Cmd_SetForwardHook(CL_ForwardToServer);


    R_Init();
    CL_InitEffects();
    S_Init();
    SCR_Init();
}

void CL_Shutdown() {
    CL_Disconnect();
    CG_Unload();
    S_Shutdown();
    R_Shutdown();
    cls.phys.reset();
    // StringNames must die before godot-cpp unloads, not at static destruction
    q2_actions.clear();
    q2_actions.shrink_to_fit();
    q2_actions_dirty = true;
    held.clear();
}

const char *CL_DefaultBinds() { return default_binds; }

void CL_MarkUserinfoModified() { cls.userinfo_modified = true; }
