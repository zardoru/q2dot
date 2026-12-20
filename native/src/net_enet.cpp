// ENet transport through Godot's ENetConnection.
#include <godot_cpp/classes/e_net_connection.hpp>
#include <godot_cpp/classes/e_net_packet_peer.hpp>

#include <cstring>
#include <deque>
#include <map>

#include "common.h"
#include "net.h"

using namespace godot;

namespace {

cvar_t *net_droptest;
uint32_t drop_seed = 12345;

struct EnetChannel : NetChannel {
    Ref<ENetPacketPeer> peer;
    std::deque<std::vector<uint8_t>> in;
    bool dead = false, is_connected = false;
    std::string addr;

    ~EnetChannel() override {
        if (!dead && peer.is_valid()) peer->peer_disconnect_later();
    }
    void send(const std::vector<uint8_t> &p, bool reliable) override {
        if (dead || !is_connected || p.empty()) return;
        if (!reliable && net_droptest->value > 0) {  // testing: simulate loss of unreliable packets
            drop_seed = drop_seed * 1664525u + 1013904223u;
            if ((drop_seed >> 8) % 10000 < (uint32_t)(net_droptest->value * 100)) return;
        }
        PackedByteArray b;
        b.resize((int64_t)p.size());
        memcpy(b.ptrw(), p.data(), p.size());
        // big frames: fragment unreliably instead of ENet's default of sending them reliably
        int flags = reliable ? ENetPacketPeer::FLAG_RELIABLE : ENetPacketPeer::FLAG_UNRELIABLE_FRAGMENT;
        peer->send(0, b, flags);
    }
    bool recv(std::vector<uint8_t> &p) override {
        if (in.empty()) return false;
        p = std::move(in.front());
        in.pop_front();
        return true;
    }
    bool alive() const override { return !dead; }
    bool connected() const override { return is_connected; }
    std::string address() const override { return addr; }
};

struct Host {
    Ref<ENetConnection> conn;
    // peers are keyed by the ENetPacketPeer object; channels are owned by client/server code
    std::map<uint64_t, std::weak_ptr<EnetChannel>> chans;
    std::deque<std::shared_ptr<EnetChannel>> accepted;  // server: not yet picked up
    bool is_server = false;
};

Host sv_host, cl_host;
cvar_t *net_compress;

uint64_t PeerKey(const Ref<ENetPacketPeer> &p) { return p.is_valid() ? p->get_instance_id() : 0; }

std::shared_ptr<EnetChannel> MakeChannel(Host &h, const Ref<ENetPacketPeer> &peer) {
    auto c = std::make_shared<EnetChannel>();
    c->peer = peer;
    c->addr = std::string(peer->get_remote_address().utf8().get_data()) + ":" + std::to_string(peer->get_remote_port());
    peer->set_timeout(0, 5000, 15000);  // drop a silent peer after 5-15 s
    h.chans[PeerKey(peer)] = c;
    return c;
}

void Pump(Host &h) {
    if (h.conn.is_null()) return;
    for (int guard = 0; guard < 4096; guard++) {
        Array ev = h.conn->service(0);
        int type = (int)ev[0];
        if (type == ENetConnection::EVENT_NONE) break;
        if (type == ENetConnection::EVENT_ERROR) {
            Com_Printf("NET: ENet service error\n");
            break;
        }
        Ref<ENetPacketPeer> peer = ev[1];
        uint64_t key = PeerKey(peer);
        auto it = h.chans.find(key);
        std::shared_ptr<EnetChannel> c = it != h.chans.end() ? it->second.lock() : nullptr;
        if (type == ENetConnection::EVENT_CONNECT) {
            if (h.is_server) {
                c = MakeChannel(h, peer);
                h.accepted.push_back(c);
                Com_DPrintf("NET: %s connected\n", c->addr.c_str());
            }
            if (c) c->is_connected = true;
        } else if (type == ENetConnection::EVENT_DISCONNECT) {
            if (c) c->dead = true;
            h.chans.erase(key);
        } else if (type == ENetConnection::EVENT_RECEIVE) {
            PackedByteArray b = peer->get_packet();
            if (!c) continue;  // channel was dropped by its owner
            c->in.emplace_back(b.ptr(), b.ptr() + b.size());
        }
    }
    // forget channels whose owners let go
    for (auto it = h.chans.begin(); it != h.chans.end();)
        it = it->second.expired() ? h.chans.erase(it) : std::next(it);
}

void Compress(Host &h) {
    // both ends must agree; zstd shrinks the raw-struct frames a lot
    h.conn->compress(net_compress->integer ? ENetConnection::COMPRESS_ZSTD : ENetConnection::COMPRESS_NONE);
}

}  // namespace

// bytes put on the wire by the server host since the last call (after compression)
double NET_ServerPopSent() { return sv_host.conn.is_valid() ? sv_host.conn->pop_statistic(ENetConnection::HOST_TOTAL_SENT_DATA) : 0; }

void NET_Init() {
    net_compress = Cvar_Get("net_compress", "1", 0);
    net_droptest = Cvar_Get("net_droptest", "0", 0);  // percent of unreliable sends to drop
}

void NET_Shutdown() {
    NET_ClientClose();
    NET_ServerClose();
}

void NET_Frame() {
    Pump(sv_host);
    Pump(cl_host);
}

void NET_Flush() {
    if (sv_host.conn.is_valid()) sv_host.conn->flush();
    if (cl_host.conn.is_valid()) cl_host.conn->flush();
}

bool NET_ServerOpen(int port) {
    if (sv_host.conn.is_valid()) return true;
    Ref<ENetConnection> c;
    c.instantiate();
    Error err = c->create_host_bound("*", port, 64, 1);
    if (err != OK) {
        Com_Printf("NET: couldn't listen on UDP port %d (error %d)\n", port, (int)err);
        return false;
    }
    sv_host.conn = c;
    sv_host.is_server = true;
    Compress(sv_host);
    Com_Printf("Listening on UDP port %d\n", c->get_local_port());
    return true;
}

void NET_ServerClose() {
    if (sv_host.conn.is_null()) return;
    sv_host.conn->flush();
    sv_host.conn->destroy();
    sv_host = Host{};
}

bool NET_ServerIsOpen() { return sv_host.conn.is_valid(); }

std::shared_ptr<NetChannel> NET_ServerAccept() {
    while (!sv_host.accepted.empty()) {
        auto c = sv_host.accepted.front();
        sv_host.accepted.pop_front();
        if (!c->dead) return c;
    }
    return nullptr;
}

std::shared_ptr<NetChannel> NET_ClientConnect(const char *host, int port) {
    NET_ClientClose();
    Ref<ENetConnection> c;
    c.instantiate();
    if (c->create_host(1, 1) != OK) {
        Com_Printf("NET: couldn't create client host\n");
        return nullptr;
    }
    cl_host.conn = c;
    Compress(cl_host);
    Ref<ENetPacketPeer> peer = c->connect_to_host(String::utf8(host), port, 1);
    if (peer.is_null()) {
        Com_Printf("NET: bad address %s\n", host);
        NET_ClientClose();
        return nullptr;
    }
    return MakeChannel(cl_host, peer);
}

void NET_ClientClose() {
    if (cl_host.conn.is_null()) return;
    for (auto &kv : cl_host.chans)
        if (auto c = kv.second.lock()) {
            if (!c->dead && c->peer.is_valid()) c->peer->peer_disconnect_now();
            c->dead = true;
        }
    cl_host.conn->flush();
    cl_host.conn->destroy();
    cl_host = Host{};
}
