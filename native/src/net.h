#pragma once
#include <deque>
#include <vector>
#include <stdint.h>
#include <memory>

#define Q2DOT_PROTOCOL 1001

// client -> server
enum { clc_bad, clc_nop, clc_move, clc_userinfo, clc_stringcmd };

// server -> client. 1-20 keep vanilla numbering and 21+ follow the rerelease,
// because game DLLs write these bytes themselves through gi.WriteByte().
enum {
    svc_bad,
    svc_muzzleflash, svc_muzzleflash2, svc_temp_entity, svc_layout, svc_inventory,
    svc_nop, svc_disconnect, svc_reconnect, svc_sound, svc_print, svc_stufftext, svc_serverdata,
    svc_configstring, svc_spawnbaseline, svc_centerprint, svc_download, svc_playerinfo,
    svc_packetentities, svc_deltapacketentities, svc_frame,
    // rerelease (KEX)
    svc_splitclient, svc_configblast, svc_spawnbaselineblast, svc_level_restart, svc_damage,
    svc_locprint, svc_fog, svc_waitingforplayers, svc_bot_chat, svc_poi, svc_help_path,
    svc_muzzleflash3, svc_achievement,
    svc_last
};

// Packet transport between client and server. Loopback for now; an ENet
// implementation slots in behind the same interface.
struct NetChannel {
    virtual ~NetChannel() {}
    virtual void send(const std::vector<uint8_t> &packet, bool reliable) = 0;
    virtual bool recv(std::vector<uint8_t> &packet) = 0;
    virtual bool is_local() const { return false; }
};

struct LoopbackQueue {
    std::deque<std::vector<uint8_t>> q;
};

struct LoopbackChannel : NetChannel {
    std::shared_ptr<LoopbackQueue> out, in;
    void send(const std::vector<uint8_t> &p, bool) override { out->q.push_back(p); }
    bool recv(std::vector<uint8_t> &p) override {
        if (in->q.empty()) return false;
        p = std::move(in->q.front());
        in->q.pop_front();
        return true;
    }
    bool is_local() const override { return true; }
};

// create a connected pair: first = client side, second = server side
std::pair<std::shared_ptr<NetChannel>, std::shared_ptr<NetChannel>> Loopback_CreatePair();
