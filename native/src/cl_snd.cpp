// Sound: Quake II WAVs -> AudioStreamWAV, played through pooled
// AudioStreamPlayer3D nodes under the renderer's Quake-space root.
#include "cl_local.h"
#include "common.h"
#include "files.h"
#include "refresh.h"
#include "r_local.h"

#include <godot_cpp/classes/audio_stream_wav.hpp>
#include <godot_cpp/classes/audio_stream_player.hpp>
#include <godot_cpp/classes/audio_stream_player3d.hpp>
#include <unordered_map>

using namespace godot;

static cvar_t *s_volume, *s_mute;
static std::unordered_map<std::string, Ref<AudioStreamWAV>> sfx_cache;
static Ref<AudioStreamWAV> sound_precache[MAX_SOUNDS];

struct channel_t {
    AudioStreamPlayer3D *player = nullptr;
    int entnum = 0;
    int entchannel = 0;
    bool fixed_origin = false;
    vec3_t origin{};
    float vol = 1, attn = 1;
    double start = 0;
};
static std::vector<channel_t> channels;
struct loopchan_t {
    AudioStreamPlayer3D *player = nullptr;
    int sound = 0;
    bool used = false;
};
static std::unordered_map<int, loopchan_t> loops;
static AudioStreamPlayer *local_players[8];
static Node3D *snd_root;
static vec3_t listener_origin;

static Ref<AudioStreamWAV> S_LoadWav(const std::string &path) {
    auto it = sfx_cache.find(path);
    if (it != sfx_cache.end()) return it->second;
    Ref<AudioStreamWAV> res;
    std::vector<uint8_t> buf;
    if (!FS_LoadFile(("sound/" + path).c_str(), buf) || buf.size() < 44 || memcmp(buf.data(), "RIFF", 4) || memcmp(&buf[8], "WAVE", 4)) {
        sfx_cache[path] = res;
        return res;
    }
    int channels_n = 1, rate = 11025, bits = 8;
    const uint8_t *data = nullptr;
    uint32_t datalen = 0;
    size_t p = 12;
    while (p + 8 <= buf.size()) {
        uint32_t len;
        memcpy(&len, &buf[p + 4], 4);
        if (!memcmp(&buf[p], "fmt ", 4) && len >= 16) {
            uint16_t fmt, ch, bps;
            uint32_t sr;
            memcpy(&fmt, &buf[p + 8], 2);
            memcpy(&ch, &buf[p + 10], 2);
            memcpy(&sr, &buf[p + 12], 4);
            memcpy(&bps, &buf[p + 22], 2);
            if (fmt != 1) break;
            channels_n = ch;
            rate = (int)sr;
            bits = bps;
        } else if (!memcmp(&buf[p], "data", 4)) {
            data = &buf[p + 8];
            datalen = (uint32_t)std::min<size_t>(len, buf.size() - (p + 8));
        }
        p += 8 + len + (len & 1);
    }
    if (!data || (bits != 8 && bits != 16)) {
        sfx_cache[path] = res;
        return res;
    }
    PackedByteArray pcm;
    pcm.resize(datalen);
    uint8_t *dst = pcm.ptrw();
    if (bits == 8)
        for (uint32_t i = 0; i < datalen; i++) dst[i] = (uint8_t)((int)data[i] - 128);  // unsigned -> signed
    else
        memcpy(dst, data, datalen);
    res.instantiate();
    res->set_format(bits == 8 ? AudioStreamWAV::FORMAT_8_BITS : AudioStreamWAV::FORMAT_16_BITS);
    res->set_mix_rate(rate);
    res->set_stereo(channels_n == 2);
    res->set_data(pcm);
    sfx_cache[path] = res;
    return res;
}

static Ref<AudioStreamWAV> S_FindName(const char *name, int entnum) {
    if (!name || !name[0]) return Ref<AudioStreamWAV>();
    if (name[0] == '*') {
        // sexed sound: players/<model>/<name>
        std::string model = "male";
        if (entnum >= 1 && entnum <= MAX_CLIENTS) {
            const std::string &cs = cl.configstrings[cl.csr->playerskins + entnum - 1];
            size_t bs = cs.find('\\');
            if (bs != std::string::npos) {
                std::string ms = cs.substr(bs + 1);
                model = ms.substr(0, ms.find('/'));
            }
        }
        Ref<AudioStreamWAV> s = S_LoadWav("players/" + model + "/" + (name + 1));
        if (s.is_null()) s = S_LoadWav(std::string("player/male/") + (name + 1));
        if (s.is_null()) s = S_LoadWav(std::string("players/male/") + (name + 1));
        return s;
    }
    return S_LoadWav(name);
}

void S_RegisterSound(int i) {
    const std::string &n = cl.configstrings[cl.csr->sounds + i];
    sound_precache[i] = (n.empty() || n[0] == '*') ? Ref<AudioStreamWAV>() : S_FindName(n.c_str(), 0);
}

void S_RegisterSounds() {
    for (int i = 1; i < cl.csr->max_sounds; i++) S_RegisterSound(i);
}

static void S_EnsureNodes() {
    Node3D *root = R_GetWorldRoot();
    if (!root || root == snd_root) return;
    snd_root = root;
    channels.assign(48, channel_t{});
    for (auto &c : channels) {
        c.player = memnew(AudioStreamPlayer3D);
        c.player->set_attenuation_model(AudioStreamPlayer3D::ATTENUATION_DISABLED);
        c.player->set_max_polyphony(1);
        c.player->set_panning_strength(1.0f);
        root->add_child(c.player);
    }
    for (auto &lp : local_players) {
        lp = memnew(AudioStreamPlayer);
        root->add_child(lp);
    }
    loops.clear();
}

static float S_Gain(const vec3_t origin, float vol, float attn) {
    if (attn == ATTN_NONE) return vol;
    vec3_t d;
    VectorSubtract(origin, listener_origin, d);
    float dist = VectorLength(d) - 80;  // SOUND_FULLVOLUME
    if (dist < 0) dist = 0;
    float distmult = (attn == ATTN_STATIC ? attn * 0.001f : attn * 0.0005f);
    float g = vol * (1.0f - dist * distmult);
    return g < 0 ? 0 : g;
}

static float LinearToDb(float g) { return g <= 0.0001f ? -80.0f : 20.0f * log10f(g); }

void S_StartSound(const vec3_t origin, int entnum, int channel, int sfx, float vol, float attn, float timeofs) {
    if (sfx <= 0 || sfx >= cl.csr->max_sounds) return;
    Ref<AudioStreamWAV> s = sound_precache[sfx];
    const std::string &n = cl.configstrings[cl.csr->sounds + sfx];
    if (!n.empty() && n[0] == '*') s = S_FindName(n.c_str(), entnum);
    if (s.is_null()) return;
    S_EnsureNodes();
    if (channels.empty()) return;

    // pick: same ent/channel override, else oldest free, else oldest
    channel_t *best = nullptr;
    for (auto &c : channels) {
        if (channel && c.entnum == entnum && c.entchannel == channel && c.player->is_playing()) {
            best = &c;
            break;
        }
    }
    if (!best) {
        for (auto &c : channels)
            if (!c.player->is_playing() && (!best || c.start < best->start)) best = &c;
    }
    if (!best) {
        best = &channels[0];
        for (auto &c : channels)
            if (c.start < best->start) best = &c;
    }
    best->entnum = entnum;
    best->entchannel = channel;
    best->fixed_origin = origin != nullptr;
    if (origin) VectorCopy(origin, best->origin);
    else if (entnum > 0 && entnum < MAX_EDICTS) VectorCopy(cl.entities[entnum].lerp_origin, best->origin);
    best->vol = vol;
    best->attn = attn;
    best->start = cls.realtime;
    best->player->set_stream(s);
    best->player->set_position(Vector3(best->origin[0], best->origin[1], best->origin[2]));
    best->player->set_volume_db(LinearToDb(S_Gain(best->origin, vol, attn) * s_volume->value));
    best->player->play(timeofs);
}

void S_StartSoundName(const vec3_t origin, int entnum, int channel, const char *name, float vol, float attn) {
    // find in precache list first so sexed/entity rules apply
    for (int i = 1; i < cl.csr->max_sounds; i++)
        if (cl.configstrings[cl.csr->sounds + i] == name) {
            S_StartSound(origin, entnum, channel, i, vol, attn, 0);
            return;
        }
    Ref<AudioStreamWAV> s = S_FindName(name, entnum);
    if (s.is_null()) return;
    // temporary slot 0 trick: route through a dedicated channel
    S_EnsureNodes();
    if (channels.empty()) return;
    channel_t *best = &channels[0];
    for (auto &c : channels) {
        if (!c.player->is_playing()) {
            best = &c;
            break;
        }
        if (c.start < best->start) best = &c;
    }
    best->entnum = entnum;
    best->entchannel = channel;
    best->fixed_origin = origin != nullptr;
    if (origin) VectorCopy(origin, best->origin);
    else if (entnum > 0 && entnum < MAX_EDICTS) VectorCopy(cl.entities[entnum].lerp_origin, best->origin);
    else VectorCopy(listener_origin, best->origin);
    best->vol = vol;
    best->attn = attn;
    best->start = cls.realtime;
    best->player->set_stream(s);
    best->player->set_position(Vector3(best->origin[0], best->origin[1], best->origin[2]));
    best->player->set_volume_db(LinearToDb(S_Gain(best->origin, vol, attn) * s_volume->value));
    best->player->play();
}

void S_StartLocalSound(const char *name) {
    Ref<AudioStreamWAV> s = S_LoadWav(name);
    if (s.is_null()) return;
    S_EnsureNodes();
    for (auto lp : local_players) {
        if (!lp) return;
        if (!lp->is_playing()) {
            lp->set_stream(s);
            lp->set_volume_db(LinearToDb(s_volume->value));
            lp->play();
            return;
        }
    }
}

#define SND_VOLUME 1
#define SND_ATTENUATION 2
#define SND_POS 4
#define SND_ENT 8
#define SND_OFFSET 16

void CL_ParseStartSound(MsgReader &r) {
    int flags = r.byte_();
    int sound_num = (uint16_t)r.short_();  // rerelease allows 2048 sounds
    float volume = (flags & SND_VOLUME) ? r.byte_() / 255.0f : 1.0f;
    float attenuation = (flags & SND_ATTENUATION) ? r.byte_() / 64.0f : 1.0f;
    float ofs = (flags & SND_OFFSET) ? r.byte_() / 1000.0f : 0;
    int ent = 0, channel = 0;
    if (flags & SND_ENT) {
        int c = (uint16_t)r.short_();  // up to 8192 entities: unsigned
        ent = c >> 3;
        channel = c & 7;
    }
    vec3_t pos;
    bool haspos = (flags & SND_POS) != 0;
    if (haspos) r.pos3(pos);
    S_StartSound(haspos ? pos : nullptr, ent, channel, sound_num, volume, attenuation, ofs);
}

void S_Update(const refdef_t &fd) {
    VectorCopy(fd.vieworg, listener_origin);
    S_EnsureNodes();
    if (!snd_root) return;
    float master = s_mute->integer ? 0 : s_volume->value;

    for (auto &c : channels) {
        if (!c.player->is_playing()) continue;
        if (!c.fixed_origin && c.entnum > 0 && c.entnum < MAX_EDICTS && c.entnum != cl.playernum + 1)
            VectorCopy(cl.entities[c.entnum].lerp_origin, c.origin);
        if (c.entnum == cl.playernum + 1 && !c.fixed_origin) VectorCopy(listener_origin, c.origin);
        c.player->set_position(Vector3(c.origin[0], c.origin[1], c.origin[2]));
        c.player->set_volume_db(LinearToDb(S_Gain(c.origin, c.vol, c.attn) * master));
    }

    // looping entity sounds
    for (auto &kv : loops) kv.second.used = false;
    for (auto &st : cl.frame.entities) {
        if (!st.sound || st.sound >= cl.csr->max_sounds) continue;
        Ref<AudioStreamWAV> s = sound_precache[st.sound];
        if (s.is_null()) continue;
        loopchan_t &lc = loops[st.number];
        if (!lc.player) {
            lc.player = memnew(AudioStreamPlayer3D);
            lc.player->set_attenuation_model(AudioStreamPlayer3D::ATTENUATION_DISABLED);
            snd_root->add_child(lc.player);
        }
        if (lc.sound != st.sound) {
            Ref<AudioStreamWAV> ls = s->duplicate();
            ls->set_loop_mode(AudioStreamWAV::LOOP_FORWARD);
            ls->set_loop_begin(0);
            int frames = ls->get_data().size() / ((ls->get_format() == AudioStreamWAV::FORMAT_16_BITS ? 2 : 1) * (ls->is_stereo() ? 2 : 1));
            ls->set_loop_end(frames);
            lc.player->set_stream(ls);
            lc.player->play();
            lc.sound = st.sound;
        }
        lc.used = true;
        const float *o = cl.entities[st.number].lerp_origin;
        vec3_t org;
        VectorCopy(o, org);
        if (st.solid == 31 && cl.model_clip[st.modelindex] > 0 && cl.bsp) {
            const bsp_model_t &m = cl.bsp->models[cl.model_clip[st.modelindex]];
            for (int i = 0; i < 3; i++) org[i] += 0.5f * (m.mins[i] + m.maxs[i]);
        }
        lc.player->set_position(Vector3(org[0], org[1], org[2]));
        lc.player->set_volume_db(LinearToDb(S_Gain(org, 1.0f, ATTN_STATIC) * master));
    }
    for (auto it = loops.begin(); it != loops.end();) {
        if (!it->second.used) {
            if (it->second.player) it->second.player->queue_free();
            it = loops.erase(it);
        } else {
            ++it;
        }
    }
}

void S_Init() {
    s_volume = Cvar_Get("s_volume", "0.7", CVAR_ARCHIVE);
    s_mute = Cvar_Get("s_mute", "0", 0);
    Cmd_AddCommand("play", [] {
        for (int i = 1; i < Cmd_Argc(); i++) {
            std::string n = Cmd_Argv(i);
            if (n.find('.') == std::string::npos) n += ".wav";
            S_StartLocalSound(n.c_str());
        }
    });
}

void S_Shutdown() {
    // players are children of the world root; if the scene already freed it, they're gone too
    bool alive = snd_root && R_GetWorldRoot() == snd_root;
    for (auto &c : channels)
        if (c.player && alive) c.player->queue_free();
    channels.clear();
    for (auto &kv : loops)
        if (kv.second.player && alive) kv.second.player->queue_free();
    loops.clear();
    for (auto &lp : local_players) {
        if (lp && alive) lp->queue_free();
        lp = nullptr;
    }
    for (auto &s : sound_precache) s.unref();
    sfx_cache.clear();
    snd_root = nullptr;
}
