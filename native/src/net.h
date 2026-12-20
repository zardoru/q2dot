#pragma once
#include <deque>
#include <vector>
#include <stdint.h>
#include <memory>
#include <string>

#define Q2DOT_PROTOCOL 1002
#define CMD_REDUNDANCY 3  // clc_move carries this many most recent commands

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
    virtual bool alive() const { return true; }        // false once the peer is gone
    virtual bool connected() const { return true; }    // false while an outgoing connect is pending
    virtual std::string address() const { return "loopback"; }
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

// ENet transport (net_enet.cpp). Reliable and unreliable packets share channel 0,
// so ENet holds a frame until the reliable data sent before it has arrived (the
// ordering vanilla's netchan gets by putting both in one packet).
#define PORT_SERVER 27910
void NET_Init();
void NET_Shutdown();
void NET_Frame();   // pump both hosts: deliver received packets, accept connections
void NET_Flush();   // push queued sends out now
bool NET_ServerOpen(int port);
void NET_ServerClose();
bool NET_ServerIsOpen();
std::shared_ptr<NetChannel> NET_ServerAccept();  // next new incoming connection, or null
std::shared_ptr<NetChannel> NET_ClientConnect(const char *host, int port);
void NET_ClientClose();
double NET_ServerPopSent();
