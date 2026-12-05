#include "net/net_manager.h"
#include "core/log.h"

#include <enet/enet.h>
#include <algorithm>
#include <cstring>

namespace spore_mp::net {

namespace {
constexpr size_t kMaxChatHistory = 64;

void CopyStrFixed(char* dst, size_t dstSize, const std::string& src) {
    if (dstSize == 0) return;
    std::memset(dst, 0, dstSize);
    size_t n = (std::min)(src.size(), dstSize - 1);
    std::memcpy(dst, src.data(), n);
}

std::string ReadStrFixed(const char* src, size_t maxLen) {
    size_t len = 0;
    while (len < maxLen && src[len] != '\0') {
        ++len;
    }
    return std::string(src, len);
}
}  // namespace

NetManager& GetNetManager() {
    static NetManager instance;
    return instance;
}

NetManager::~NetManager() {
    Shutdown();
}

bool NetManager::Init() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (enetInited_) {
        return true;
    }
    if (enet_initialize() != 0) {
        lastError_ = "enet_initialize() failed";
        LogMsg("[Net] %s", lastError_.c_str());
        return false;
    }
    enetInited_ = true;
    LogMsg("[Net] ENet initialized");
    return true;
}

void NetManager::Shutdown() {
    std::lock_guard<std::mutex> lock(mutex_);
    DisconnectLocked();
    if (enetInited_) {
        enet_deinitialize();
        enetInited_ = false;
        LogMsg("[Net] ENet deinitialized");
    }
}

bool NetManager::StartHost(uint16_t port, const std::string& playerName) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!enetInited_) {
        lastError_ = "ENet not initialized";
        return false;
    }
    DisconnectLocked();

    ENetAddress addr{};
    addr.host = ENET_HOST_ANY;
    addr.port = port;

    host_ = enet_host_create(&addr, 16, 2, 0, 0);
    if (!host_) {
        lastError_ = "Failed to bind UDP host port " + std::to_string(port);
        LogMsg("[Net] %s", lastError_.c_str());
        return false;
    }

    role_ = NetRole::Host;
    isDedicatedServer_ = false;
    port_ = port;
    localPlayerId_ = 1;
    nextPlayerId_ = 2;
    worldAuthorityPlayerId_ = 1;
    ++sessionGen_;
    ++roomGen_;
    localName_ = playerName.empty() ? "Host" : playerName;
    remoteAddr_ = "0.0.0.0:" + std::to_string(port);
    currentRoomId_ = "local";
    currentPlanetName_ = "Local Host";
    lastError_.clear();
    LogMsg("[Net] Hosting on UDP port %u as '%s' (playerId=1)", port, localName_.c_str());
    return true;
}

bool NetManager::Connect(const std::string& host, uint16_t port, const std::string& playerName) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!enetInited_) {
        lastError_ = "ENet not initialized";
        return false;
    }
    DisconnectLocked();

    host_ = enet_host_create(nullptr, 1, 2, 0, 0);
    if (!host_) {
        lastError_ = "Failed to create ENet client host";
        LogMsg("[Net] %s", lastError_.c_str());
        return false;
    }

    ENetAddress addr{};
    if (enet_address_set_host(&addr, host.c_str()) != 0) {
        enet_host_destroy(host_);
        host_ = nullptr;
        lastError_ = "Failed to resolve host: " + host;
        LogMsg("[Net] %s", lastError_.c_str());
        return false;
    }
    addr.port = port;

    serverPeer_ = enet_host_connect(host_, &addr, 2, 0);
    if (!serverPeer_) {
        enet_host_destroy(host_);
        host_ = nullptr;
        lastError_ = "enet_host_connect failed";
        LogMsg("[Net] %s", lastError_.c_str());
        return false;
    }
    enet_peer_ping_interval(serverPeer_, 500);
    enet_peer_timeout(serverPeer_, 16, 3000, 6000);

    role_ = NetRole::Client;
    isDedicatedServer_ = false;
    serverHasGalaxyTemplate_ = false;
    serverGalaxyHash_ = 0;
    serverGalaxyPlanetCount_ = 0;
    port_ = port;
    localPlayerId_ = 0;
    worldAuthorityPlayerId_ = 0;
    clientWelcomed_ = false;
    ++sessionGen_;
    ++roomGen_;
    localName_ = playerName.empty() ? "Player" : playerName;
    remoteAddr_ = host + ":" + std::to_string(port);
    currentRoomId_.clear();
    currentPlanetName_.clear();
    clientKnownPeers_.clear();
    clientKnownRooms_.clear();
    lastError_.clear();
    LogMsg("[Net] Connecting to %s as '%s'...", remoteAddr_.c_str(), localName_.c_str());
    return true;
}

void NetManager::Disconnect() {
    std::lock_guard<std::mutex> lock(mutex_);
    DisconnectLocked();
}

void NetManager::DisconnectForProcessExit() {
    std::unique_lock<std::mutex> lock(mutex_, std::try_to_lock);
    if (!lock.owns_lock()) {
        return;
    }
    DisconnectLocked();
}

bool NetManager::JoinRoom(const std::string& roomId, const std::string& planetName, uint32_t planetKey) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!host_ || role_ != NetRole::Client || !serverPeer_ || !clientWelcomed_) {
        return false;
    }

    PktJoinRoom pkt{};
    pkt.hdr = MakeHeader(PacketType::JoinRoom);
    CopyStrFixed(pkt.roomId, kMaxRoomIdLen, roomId);
    CopyStrFixed(pkt.planetName, kMaxPlanetNameLen, planetName);
    pkt.planetKey = planetKey;

    ENetPacket* ep = enet_packet_create(&pkt, sizeof(pkt), ENET_PACKET_FLAG_RELIABLE);
    return enet_peer_send(serverPeer_, 0, ep) == 0;
}

void NetManager::DisconnectLocked() {
    if (serverPeer_) {
        enet_peer_disconnect_now(serverPeer_, 0);
        serverPeer_ = nullptr;
    }
    for (auto& slot : hostPeers_) {
        if (slot.peer) {
            enet_peer_disconnect_now(slot.peer, 0);
        }
    }
    hostPeers_.clear();
    clientKnownPeers_.clear();
    clientKnownRooms_.clear();
    if (host_) {
        enet_host_destroy(host_);
        host_ = nullptr;
    }
    if (role_ != NetRole::Offline) {
        LogMsg("[Net] Disconnected");
    }
    role_ = NetRole::Offline;
    clientWelcomed_ = false;
    isDedicatedServer_ = false;
    serverHasGalaxyTemplate_ = false;
    serverGalaxyHash_ = 0;
    serverGalaxyPlanetCount_ = 0;
    localPlayerId_ = 0;
    worldAuthorityPlayerId_ = 0;
    currentRoomId_.clear();
    currentPlanetName_.clear();
    ++sessionGen_;
    ++roomGen_;
    incomingStates_.clear();
    incomingDespawns_.clear();
    incomingDamages_.clear();
    incomingDeaths_.clear();
    incomingAssetReqs_.clear();
    incomingAssets_.clear();
    incomingWorldSnapshots_.clear();
    incomingWorldDespawns_.clear();
    incomingWorldInteracts_.clear();
    incomingGalaxyTemplates_.clear();
}

void NetManager::Poll() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!host_) {
        return;
    }

    ENetEvent ev{};
    while (enet_host_service(host_, &ev, 0) > 0) {
        switch (ev.type) {
            case ENET_EVENT_TYPE_CONNECT: {
                if (role_ == NetRole::Host) {
                    enet_peer_ping_interval(ev.peer, 500);
                    enet_peer_timeout(ev.peer, 16, 3000, 6000);
                    PeerSlot slot;
                    slot.peer = ev.peer;
                    slot.playerId = nextPlayerId_++;
                    slot.name = "Player" + std::to_string(slot.playerId);
                    ev.peer->data = reinterpret_cast<void*>(static_cast<uintptr_t>(slot.playerId));
                    hostPeers_.push_back(slot);
                    LogMsg("[Net] Peer connected (assigned playerId=%u)", slot.playerId);
                } else if (role_ == NetRole::Client) {
                    PktHello pkt{};
                    pkt.hdr = MakeHeader(PacketType::Hello);
                    CopyStrFixed(pkt.playerName, kMaxPlayerNameLen, localName_);
                    ENetPacket* ep = enet_packet_create(&pkt, sizeof(pkt), ENET_PACKET_FLAG_RELIABLE);
                    enet_peer_send(serverPeer_, 0, ep);
                    LogMsg("[Net] Transport connected, sent Hello");
                }
                break;
            }
            case ENET_EVENT_TYPE_RECEIVE: {
                HandleReceive(ev.peer, ev.packet->data, ev.packet->dataLength);
                enet_packet_destroy(ev.packet);
                break;
            }
            case ENET_EVENT_TYPE_DISCONNECT: {
                if (role_ == NetRole::Host) {
                    auto it = std::remove_if(hostPeers_.begin(), hostPeers_.end(),
                                             [&](const PeerSlot& s) { return s.peer == ev.peer; });
                    if (it != hostPeers_.end()) {
                        const uint32_t gonePid = it->playerId;
                        LogMsg("[Net] Peer playerId=%u disconnected", gonePid);
                        hostPeers_.erase(it, hostPeers_.end());
                        BroadcastPeerListLocked();

                        PktCellDespawn dp{};
                        dp.hdr = MakeHeader(PacketType::CellDespawn);
                        dp.playerId = gonePid;
                        dp.reason = 1;
                        incomingDespawns_.push_back(dp);
                        if (!hostPeers_.empty()) {
                            ENetPacket* ep = enet_packet_create(&dp, sizeof(dp), ENET_PACKET_FLAG_RELIABLE);
                            enet_host_broadcast(host_, 0, ep);
                        }
                    }
                } else if (role_ == NetRole::Client) {
                    LogMsg("[Net] Disconnected from host");
                    lastError_ = "Disconnected from host";
                    serverPeer_ = nullptr;
                    DisconnectLocked();
                }
                break;
            }
            default:
                break;
        }
    }
}

void NetManager::HandleReceive(ENetPeer* from, const uint8_t* data, size_t len) {
    if (len < sizeof(PacketHeader)) {
        return;
    }
    PacketHeader hdr{};
    std::memcpy(&hdr, data, sizeof(hdr));
    if (hdr.magic != kProtocolMagic || hdr.version != kProtocolVersion) {
        return;
    }

    const auto type = static_cast<PacketType>(hdr.type);
    if (role_ == NetRole::Host) {
        if (type == PacketType::Hello && len >= sizeof(PktHello)) {
            PktHello hello{};
            std::memcpy(&hello, data, sizeof(hello));
            uint32_t pid = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(from->data));
            std::string pname = ReadStrFixed(hello.playerName, kMaxPlayerNameLen);
            if (pname.empty()) pname = "Player" + std::to_string(pid);

            for (auto& s : hostPeers_) {
                if (s.peer == from) {
                    s.name = pname;
                    break;
                }
            }

            PktWelcome w{};
            w.hdr = MakeHeader(PacketType::Welcome);
            w.assignedPlayerId = pid;
            w.worldSeed = 0;
            w.isDedicatedServer = 0;
            ENetPacket* wp = enet_packet_create(&w, sizeof(w), ENET_PACKET_FLAG_RELIABLE);
            enet_peer_send(from, 0, wp);

            PktRoomState rs{};
            rs.hdr = MakeHeader(PacketType::RoomState);
            CopyStrFixed(rs.roomId, kMaxRoomIdLen, currentRoomId_.empty() ? "local" : currentRoomId_);
            CopyStrFixed(rs.planetName, kMaxPlanetNameLen, currentPlanetName_.empty() ? "Local Host" : currentPlanetName_);
            rs.worldAuthorityPlayerId = 1;
            rs.isDedicatedServer = 0;
            ENetPacket* rsp = enet_packet_create(&rs, sizeof(rs), ENET_PACKET_FLAG_RELIABLE);
            enet_peer_send(from, 0, rsp);

            LogMsg("[Net] Hello from '%s' -> Welcome(id=%u)", pname.c_str(), pid);
            BroadcastPeerListLocked();
        } else if (type == PacketType::Chat && len >= sizeof(PktChat)) {
            PktChat chat{};
            std::memcpy(&chat, data, sizeof(chat));
            uint32_t pid = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(from->data));
            std::string sender = "Player" + std::to_string(pid);
            for (const auto& s : hostPeers_) {
                if (s.peer == from) {
                    sender = s.name;
                    break;
                }
            }
            std::string text = ReadStrFixed(chat.text, kMaxChatLen);
            PushChatLocked(pid, sender, text);

            // Re-broadcast authoritative sender info to all clients
            chat.senderId = pid;
            CopyStrFixed(chat.senderName, kMaxPlayerNameLen, sender);
            ENetPacket* ep = enet_packet_create(&chat, sizeof(chat), ENET_PACKET_FLAG_RELIABLE);
            enet_host_broadcast(host_, 0, ep);
        } else if (type == PacketType::CellStateSnapshot && len >= sizeof(PktCellState)) {
            PktCellState st{};
            std::memcpy(&st, data, sizeof(st));
            st.playerId = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(from->data));
            PushIncomingStateLocked(st);
            for (const auto& s : hostPeers_) {
                if (s.peer && s.peer != from) {
                    ENetPacket* ep = enet_packet_create(&st, sizeof(st), 0);
                    enet_peer_send(s.peer, 1, ep);
                }
            }
        } else if (type == PacketType::CellDespawn && len >= sizeof(PktCellDespawn)) {
            PktCellDespawn dp{};
            std::memcpy(&dp, data, sizeof(dp));
            dp.playerId = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(from->data));
            incomingDespawns_.push_back(dp);
            for (const auto& s : hostPeers_) {
                if (s.peer && s.peer != from) {
                    ENetPacket* ep = enet_packet_create(&dp, sizeof(dp), ENET_PACKET_FLAG_RELIABLE);
                    enet_peer_send(s.peer, 0, ep);
                }
            }
        } else if (type == PacketType::CellDamage && len >= sizeof(PktCellDamage)) {
            PktCellDamage dmg{};
            std::memcpy(&dmg, data, sizeof(dmg));
            dmg.attackerPlayerId = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(from->data));
            if (dmg.targetPlayerId == localPlayerId_) {
                incomingDamages_.push_back(dmg);
            } else {
                for (const auto& s : hostPeers_) {
                    if (s.peer && s.playerId == dmg.targetPlayerId) {
                        ENetPacket* ep = enet_packet_create(&dmg, sizeof(dmg), ENET_PACKET_FLAG_RELIABLE);
                        enet_peer_send(s.peer, 0, ep);
                        break;
                    }
                }
            }
        } else if (type == PacketType::CellDeath && len >= sizeof(PktCellDeath)) {
            PktCellDeath d{};
            std::memcpy(&d, data, sizeof(d));
            d.playerId = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(from->data));
            incomingDeaths_.push_back(d);
            for (const auto& s : hostPeers_) {
                if (s.peer && s.peer != from) {
                    ENetPacket* ep = enet_packet_create(&d, sizeof(d), ENET_PACKET_FLAG_RELIABLE);
                    enet_peer_send(s.peer, 0, ep);
                }
            }
        } else if (type == PacketType::CellAssetRequest && len >= sizeof(PktCellAssetRequest)) {
            PktCellAssetRequest req{};
            std::memcpy(&req, data, sizeof(req));
            req.requesterId = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(from->data));
            if (req.targetPlayerId == localPlayerId_ || req.targetPlayerId == 0) {
                incomingAssetReqs_.push_back(req);
            }
            if (req.targetPlayerId != localPlayerId_) {
                for (const auto& s : hostPeers_) {
                    if (s.peer && s.peer != from &&
                        (req.targetPlayerId == 0 || s.playerId == req.targetPlayerId)) {
                        ENetPacket* ep = enet_packet_create(&req, sizeof(req), ENET_PACKET_FLAG_RELIABLE);
                        enet_peer_send(s.peer, 0, ep);
                        if (req.targetPlayerId != 0) break;
                    }
                }
            }
        } else if (type == PacketType::CellAssetData && len >= sizeof(PktCellAssetDataHeader)) {
            PktCellAssetDataHeader dh{};
            std::memcpy(&dh, data, sizeof(dh));
            if (dh.dataSize == 0 || dh.dataSize > kMaxCellAssetBytes ||
                len < sizeof(PktCellAssetDataHeader) + dh.dataSize) {
                return;
            }
            const uint32_t senderPid = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(from->data));
            dh.ownerPlayerId = senderPid;

            if (dh.targetPlayerId == localPlayerId_ || dh.targetPlayerId == 0) {
                IncomingCellAsset asset;
                asset.ownerPlayerId = senderPid;
                asset.instanceID = dh.instanceID;
                asset.typeID = dh.typeID;
                asset.groupID = dh.groupID;
                asset.bytes.assign(data + sizeof(PktCellAssetDataHeader),
                                   data + sizeof(PktCellAssetDataHeader) + dh.dataSize);
                incomingAssets_.push_back(std::move(asset));
            }
            if (dh.targetPlayerId != localPlayerId_) {
                std::vector<uint8_t> relay(sizeof(PktCellAssetDataHeader) + dh.dataSize);
                std::memcpy(relay.data(), &dh, sizeof(dh));
                std::memcpy(relay.data() + sizeof(PktCellAssetDataHeader),
                            data + sizeof(PktCellAssetDataHeader), dh.dataSize);
                for (const auto& s : hostPeers_) {
                    if (s.peer && s.peer != from &&
                        (dh.targetPlayerId == 0 || s.playerId == dh.targetPlayerId)) {
                        ENetPacket* ep = enet_packet_create(relay.data(), relay.size(), ENET_PACKET_FLAG_RELIABLE);
                        enet_peer_send(s.peer, 0, ep);
                        if (dh.targetPlayerId != 0) break;
                    }
                }
            }
        } else if (type == PacketType::WorldInteract && len >= sizeof(PktWorldInteract)) {
            PktWorldInteract wi{};
            std::memcpy(&wi, data, sizeof(wi));
            wi.actorPlayerId = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(from->data));
            incomingWorldInteracts_.push_back(wi);
        }
    } else if (role_ == NetRole::Client) {
        if (type == PacketType::Welcome && len >= sizeof(PktWelcome)) {
            PktWelcome w{};
            std::memcpy(&w, data, sizeof(w));
            localPlayerId_ = w.assignedPlayerId;
            isDedicatedServer_ = (w.isDedicatedServer != 0);
            clientWelcomed_ = true;
            if (!isDedicatedServer_) {
                worldAuthorityPlayerId_ = 1;
                if (currentRoomId_ != "local") {
                    currentRoomId_ = "local";
                    currentPlanetName_ = "Local Host";
                    ++roomGen_;
                }
            }
            LogMsg("[Net] Received Welcome: assigned playerId=%u dedicated=%d",
                   localPlayerId_, isDedicatedServer_ ? 1 : 0);
        } else if (type == PacketType::RoomState && len >= sizeof(PktRoomState)) {
            PktRoomState rs{};
            std::memcpy(&rs, data, sizeof(rs));
            const std::string newRoom = ReadStrFixed(rs.roomId, kMaxRoomIdLen);
            const std::string newPlanet = ReadStrFixed(rs.planetName, kMaxPlanetNameLen);
            const bool roomChanged = (newRoom != currentRoomId_);
            currentRoomId_ = newRoom;
            currentPlanetName_ = newPlanet;
            worldAuthorityPlayerId_ = rs.worldAuthorityPlayerId;
            isDedicatedServer_ = (rs.isDedicatedServer != 0);
            if (roomChanged) {
                ++roomGen_;
                incomingStates_.clear();
                incomingDespawns_.clear();
                incomingDamages_.clear();
                incomingDeaths_.clear();
                incomingWorldSnapshots_.clear();
                incomingWorldDespawns_.clear();
                incomingWorldInteracts_.clear();
                LogMsg("[Net] Entered room '%s' (planet='%s', authority=P#%u)",
                       currentRoomId_.c_str(), currentPlanetName_.c_str(), worldAuthorityPlayerId_);
            } else {
                LogMsg("[Net] Room '%s' authority -> P#%u",
                       currentRoomId_.c_str(), worldAuthorityPlayerId_);
            }
        } else if (type == PacketType::RoomList && len >= sizeof(PktRoomList)) {
            PktRoomList rl{};
            std::memcpy(&rl, data, sizeof(rl));
            const size_t needed = sizeof(PktRoomList) + static_cast<size_t>(rl.count) * sizeof(RoomListEntry);
            if (len < needed) return;

            clientKnownRooms_.clear();
            const uint8_t* ptr = data + sizeof(PktRoomList);
            for (uint16_t i = 0; i < rl.count; ++i) {
                RoomListEntry e{};
                std::memcpy(&e, ptr + i * sizeof(RoomListEntry), sizeof(e));
                RoomInfo info;
                info.roomId = ReadStrFixed(e.roomId, kMaxRoomIdLen);
                info.planetName = ReadStrFixed(e.planetName, kMaxPlanetNameLen);
                info.starKey = e.starKey;
                info.worldAuthorityPlayerId = e.worldAuthorityPlayerId;
                info.hostName = ReadStrFixed(e.hostName, kMaxPlayerNameLen);
                info.playerNamesPreview = ReadStrFixed(e.playerNamesPreview, kMaxPlayerPreviewLen);
                info.playerCount = e.playerCount;
                info.maxPlayers = (e.maxPlayers > 0) ? e.maxPlayers : 32;
                clientKnownRooms_.push_back(std::move(info));
            }
        } else if (type == PacketType::GalaxyTemplateMeta && len >= sizeof(PktGalaxyTemplateMeta)) {
            PktGalaxyTemplateMeta meta{};
            std::memcpy(&meta, data, sizeof(meta));
            serverHasGalaxyTemplate_ = (meta.hasTemplate != 0);
            serverGalaxyHash_ = meta.galaxyHash;
            serverGalaxyPlanetCount_ = meta.planetCount;
            LogMsg("[Net] GalaxyTemplateMeta: has=%u hash=0x%08x planets=%u bytes=%u",
                   meta.hasTemplate, meta.galaxyHash, meta.planetCount, meta.totalBytes);
        } else if (type == PacketType::GalaxyTemplateData && len >= sizeof(PktGalaxyTemplateDataHeader)) {
            PktGalaxyTemplateDataHeader dh{};
            std::memcpy(&dh, data, sizeof(dh));
            if (dh.dataSize == 0 || dh.dataSize > kMaxGalaxyTemplateBytes ||
                len < sizeof(PktGalaxyTemplateDataHeader) + dh.dataSize) {
                return;
            }
            IncomingGalaxyTemplate tmpl;
            tmpl.galaxyHash = dh.galaxyHash;
            tmpl.planetCount = dh.planetCount;
            tmpl.bytes.assign(data + sizeof(PktGalaxyTemplateDataHeader),
                              data + sizeof(PktGalaxyTemplateDataHeader) + dh.dataSize);
            incomingGalaxyTemplates_.push_back(std::move(tmpl));
        } else if (type == PacketType::PeerList && len >= sizeof(PktPeerList)) {
            PktPeerList pl{};
            std::memcpy(&pl, data, sizeof(pl));
            size_t needed = sizeof(PktPeerList) + static_cast<size_t>(pl.count) * sizeof(PeerEntry);
            if (len < needed) return;

            clientKnownPeers_.clear();
            const uint8_t* ptr = data + sizeof(PktPeerList);
            for (uint16_t i = 0; i < pl.count; ++i) {
                PeerEntry e{};
                std::memcpy(&e, ptr + i * sizeof(PeerEntry), sizeof(e));
                PeerInfo info;
                info.playerId = e.playerId;
                info.pingMs = e.pingMs;
                info.name = ReadStrFixed(e.playerName, kMaxPlayerNameLen);
                clientKnownPeers_.push_back(std::move(info));
            }
        } else if (type == PacketType::Chat && len >= sizeof(PktChat)) {
            PktChat chat{};
            std::memcpy(&chat, data, sizeof(chat));
            PushChatLocked(chat.senderId,
                           ReadStrFixed(chat.senderName, kMaxPlayerNameLen),
                           ReadStrFixed(chat.text, kMaxChatLen));
        } else if (type == PacketType::CellStateSnapshot && len >= sizeof(PktCellState)) {
            PktCellState st{};
            std::memcpy(&st, data, sizeof(st));
            if (st.playerId != 0 && st.playerId != localPlayerId_) {
                PushIncomingStateLocked(st);
            }
        } else if (type == PacketType::CellDespawn && len >= sizeof(PktCellDespawn)) {
            PktCellDespawn dp{};
            std::memcpy(&dp, data, sizeof(dp));
            if (dp.playerId != 0 && dp.playerId != localPlayerId_) {
                incomingDespawns_.push_back(dp);
            }
        } else if (type == PacketType::CellDamage && len >= sizeof(PktCellDamage)) {
            PktCellDamage dmg{};
            std::memcpy(&dmg, data, sizeof(dmg));
            if (dmg.targetPlayerId == localPlayerId_) {
                incomingDamages_.push_back(dmg);
            }
        } else if (type == PacketType::CellDeath && len >= sizeof(PktCellDeath)) {
            PktCellDeath d{};
            std::memcpy(&d, data, sizeof(d));
            if (d.playerId != 0 && d.playerId != localPlayerId_) {
                incomingDeaths_.push_back(d);
            }
        } else if (type == PacketType::CellAssetRequest && len >= sizeof(PktCellAssetRequest)) {
            PktCellAssetRequest req{};
            std::memcpy(&req, data, sizeof(req));
            if (req.targetPlayerId == localPlayerId_ || req.targetPlayerId == 0) {
                incomingAssetReqs_.push_back(req);
            }
        } else if (type == PacketType::CellAssetData && len >= sizeof(PktCellAssetDataHeader)) {
            PktCellAssetDataHeader dh{};
            std::memcpy(&dh, data, sizeof(dh));
            if (dh.dataSize == 0 || dh.dataSize > kMaxCellAssetBytes ||
                len < sizeof(PktCellAssetDataHeader) + dh.dataSize) {
                return;
            }
            if (dh.targetPlayerId == localPlayerId_ || dh.targetPlayerId == 0) {
                IncomingCellAsset asset;
                asset.ownerPlayerId = dh.ownerPlayerId;
                asset.instanceID = dh.instanceID;
                asset.typeID = dh.typeID;
                asset.groupID = dh.groupID;
                asset.bytes.assign(data + sizeof(PktCellAssetDataHeader),
                                   data + sizeof(PktCellAssetDataHeader) + dh.dataSize);
                incomingAssets_.push_back(std::move(asset));
            }
        } else if (type == PacketType::WorldSnapshot && len >= sizeof(PktWorldSnapshotHeader)) {
            PktWorldSnapshotHeader wh{};
            std::memcpy(&wh, data, sizeof(wh));
            if (wh.count > kMaxWorldEntitiesPerSnapshot) return;
            const size_t needed = sizeof(PktWorldSnapshotHeader) +
                                  static_cast<size_t>(wh.count) * sizeof(WorldEntityEntry);
            if (len < needed) return;

            IncomingWorldSnapshot snap;
            snap.seq = wh.seq;
            snap.hostLevelPoints = wh.hostLevelPoints;
            snap.hostExtentHalf = wh.hostExtentHalf;
            snap.entities.resize(wh.count);
            if (wh.count > 0) {
                std::memcpy(snap.entities.data(),
                            data + sizeof(PktWorldSnapshotHeader),
                            static_cast<size_t>(wh.count) * sizeof(WorldEntityEntry));
            }
            // Keep only the newest snapshot if multiple arrived between simulation ticks.
            incomingWorldSnapshots_.clear();
            incomingWorldSnapshots_.push_back(std::move(snap));
        } else if (type == PacketType::WorldDespawn && len >= sizeof(PktWorldDespawn)) {
            PktWorldDespawn wd{};
            std::memcpy(&wd, data, sizeof(wd));
            incomingWorldDespawns_.push_back(wd);
        } else if (type == PacketType::WorldInteract && len >= sizeof(PktWorldInteract)) {
            PktWorldInteract wi{};
            std::memcpy(&wi, data, sizeof(wi));
            incomingWorldInteracts_.push_back(wi);
        }
    }
}

void NetManager::BroadcastPeerListLocked() {
    if (!host_ || role_ != NetRole::Host) return;

    std::vector<PeerEntry> entries;
    entries.reserve(1 + hostPeers_.size());

    PeerEntry hostEntry{};
    hostEntry.playerId = localPlayerId_;
    hostEntry.pingMs = 0;
    CopyStrFixed(hostEntry.playerName, kMaxPlayerNameLen, localName_);
    entries.push_back(hostEntry);

    for (const auto& s : hostPeers_) {
        PeerEntry e{};
        e.playerId = s.playerId;
        e.pingMs = s.peer ? s.peer->roundTripTime : 0;
        CopyStrFixed(e.playerName, kMaxPlayerNameLen, s.name);
        entries.push_back(e);
    }

    std::vector<uint8_t> buf(sizeof(PktPeerList) + entries.size() * sizeof(PeerEntry));
    PktPeerList pl{};
    pl.hdr = MakeHeader(PacketType::PeerList);
    pl.count = static_cast<uint16_t>(entries.size());
    std::memcpy(buf.data(), &pl, sizeof(pl));
    std::memcpy(buf.data() + sizeof(PktPeerList), entries.data(), entries.size() * sizeof(PeerEntry));

    ENetPacket* ep = enet_packet_create(buf.data(), buf.size(), ENET_PACKET_FLAG_RELIABLE);
    enet_host_broadcast(host_, 0, ep);
}

void NetManager::PushChatLocked(uint32_t senderId, const std::string& name, const std::string& text) {
    chat_.push_back(ChatMessage{senderId, name, text});
    if (chat_.size() > kMaxChatHistory) {
        chat_.pop_front();
    }
    LogMsg("[Chat] %s (#%u): %s", name.c_str(), senderId, text.c_str());
}

bool NetManager::SendChat(const std::string& text) {
    if (text.empty()) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    if (!host_ || role_ == NetRole::Offline) return false;

    PktChat pkt{};
    pkt.hdr = MakeHeader(PacketType::Chat);
    pkt.senderId = localPlayerId_;
    CopyStrFixed(pkt.senderName, kMaxPlayerNameLen, localName_);
    CopyStrFixed(pkt.text, kMaxChatLen, text);

    if (role_ == NetRole::Host) {
        PushChatLocked(localPlayerId_, localName_, text);
        ENetPacket* ep = enet_packet_create(&pkt, sizeof(pkt), ENET_PACKET_FLAG_RELIABLE);
        enet_host_broadcast(host_, 0, ep);
        return true;
    }
    if (role_ == NetRole::Client && serverPeer_ && clientWelcomed_) {
        ENetPacket* ep = enet_packet_create(&pkt, sizeof(pkt), ENET_PACKET_FLAG_RELIABLE);
        enet_peer_send(serverPeer_, 0, ep);
        return true;
    }
    return false;
}

void NetManager::PushIncomingStateLocked(const PktCellState& pkt) {
    constexpr size_t kMaxQueuedStates = 256;
    if (incomingStates_.size() >= kMaxQueuedStates) {
        incomingStates_.erase(incomingStates_.begin());
    }
    incomingStates_.push_back(pkt);
}

bool NetManager::SendCellState(const PktCellState& pkt) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!host_ || role_ == NetRole::Offline) return false;

    PktCellState out = pkt;
    out.hdr = MakeHeader(PacketType::CellStateSnapshot);
    out.playerId = localPlayerId_;

    if (role_ == NetRole::Host) {
        if (hostPeers_.empty()) return true;
        ENetPacket* ep = enet_packet_create(&out, sizeof(out), 0);
        enet_host_broadcast(host_, 1, ep);
        return true;
    }
    if (role_ == NetRole::Client && serverPeer_ && clientWelcomed_) {
        ENetPacket* ep = enet_packet_create(&out, sizeof(out), 0);
        return enet_peer_send(serverPeer_, 1, ep) == 0;
    }
    return false;
}

bool NetManager::SendCellDespawn(uint8_t reason) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!host_ || role_ == NetRole::Offline) return false;

    PktCellDespawn pkt{};
    pkt.hdr = MakeHeader(PacketType::CellDespawn);
    pkt.playerId = localPlayerId_;
    pkt.reason = reason;

    if (role_ == NetRole::Host) {
        if (hostPeers_.empty()) return true;
        ENetPacket* ep = enet_packet_create(&pkt, sizeof(pkt), ENET_PACKET_FLAG_RELIABLE);
        enet_host_broadcast(host_, 0, ep);
        return true;
    }
    if (role_ == NetRole::Client && serverPeer_ && clientWelcomed_) {
        ENetPacket* ep = enet_packet_create(&pkt, sizeof(pkt), ENET_PACKET_FLAG_RELIABLE);
        return enet_peer_send(serverPeer_, 0, ep) == 0;
    }
    return false;
}

bool NetManager::SendCellDamage(const PktCellDamage& pkt) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!host_ || role_ == NetRole::Offline) return false;

    PktCellDamage out = pkt;
    out.hdr = MakeHeader(PacketType::CellDamage);
    out.attackerPlayerId = localPlayerId_;

    if (role_ == NetRole::Host) {
        if (out.targetPlayerId == localPlayerId_) {
            incomingDamages_.push_back(out);
            return true;
        }
        for (const auto& s : hostPeers_) {
            if (s.peer && s.playerId == out.targetPlayerId) {
                ENetPacket* ep = enet_packet_create(&out, sizeof(out), ENET_PACKET_FLAG_RELIABLE);
                return enet_peer_send(s.peer, 0, ep) == 0;
            }
        }
        return false;
    }
    if (role_ == NetRole::Client && serverPeer_ && clientWelcomed_) {
        ENetPacket* ep = enet_packet_create(&out, sizeof(out), ENET_PACKET_FLAG_RELIABLE);
        return enet_peer_send(serverPeer_, 0, ep) == 0;
    }
    return false;
}

bool NetManager::SendCellDeath(uint32_t killerPlayerId) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!host_ || role_ == NetRole::Offline) return false;

    PktCellDeath pkt{};
    pkt.hdr = MakeHeader(PacketType::CellDeath);
    pkt.playerId = localPlayerId_;
    pkt.killerPlayerId = killerPlayerId;

    if (role_ == NetRole::Host) {
        if (hostPeers_.empty()) return true;
        ENetPacket* ep = enet_packet_create(&pkt, sizeof(pkt), ENET_PACKET_FLAG_RELIABLE);
        enet_host_broadcast(host_, 0, ep);
        return true;
    }
    if (role_ == NetRole::Client && serverPeer_ && clientWelcomed_) {
        ENetPacket* ep = enet_packet_create(&pkt, sizeof(pkt), ENET_PACKET_FLAG_RELIABLE);
        return enet_peer_send(serverPeer_, 0, ep) == 0;
    }
    return false;
}

void NetManager::DrainIncomingCellEvents(std::vector<PktCellState>& states,
                                         std::vector<PktCellDespawn>& despawns,
                                         std::vector<PktCellDamage>& damages,
                                         std::vector<PktCellDeath>& deaths) {
    std::lock_guard<std::mutex> lock(mutex_);
    states.clear();
    despawns.clear();
    damages.clear();
    deaths.clear();
    states.swap(incomingStates_);
    despawns.swap(incomingDespawns_);
    damages.swap(incomingDamages_);
    deaths.swap(incomingDeaths_);
}

bool NetManager::SendCellAssetRequest(uint32_t targetPlayerId, uint32_t instanceID, uint32_t typeID, uint32_t groupID) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!host_ || role_ == NetRole::Offline) return false;

    PktCellAssetRequest pkt{};
    pkt.hdr = MakeHeader(PacketType::CellAssetRequest);
    pkt.requesterId = localPlayerId_;
    pkt.targetPlayerId = targetPlayerId;
    pkt.instanceID = instanceID;
    pkt.typeID = typeID;
    pkt.groupID = groupID;

    if (role_ == NetRole::Host) {
        if (targetPlayerId == localPlayerId_) {
            incomingAssetReqs_.push_back(pkt);
            return true;
        }
        if (targetPlayerId == 0) {
            if (hostPeers_.empty()) return true;
            ENetPacket* ep = enet_packet_create(&pkt, sizeof(pkt), ENET_PACKET_FLAG_RELIABLE);
            enet_host_broadcast(host_, 0, ep);
            return true;
        }
        for (const auto& s : hostPeers_) {
            if (s.peer && s.playerId == targetPlayerId) {
                ENetPacket* ep = enet_packet_create(&pkt, sizeof(pkt), ENET_PACKET_FLAG_RELIABLE);
                return enet_peer_send(s.peer, 0, ep) == 0;
            }
        }
        return false;
    }
    if (role_ == NetRole::Client && serverPeer_ && clientWelcomed_) {
        ENetPacket* ep = enet_packet_create(&pkt, sizeof(pkt), ENET_PACKET_FLAG_RELIABLE);
        return enet_peer_send(serverPeer_, 0, ep) == 0;
    }
    return false;
}

bool NetManager::SendCellAssetData(uint32_t targetPlayerId,
                                   uint32_t instanceID,
                                   uint32_t typeID,
                                   uint32_t groupID,
                                   const void* bytes,
                                   uint32_t size) {
    if (!bytes || size == 0 || size > kMaxCellAssetBytes) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    if (!host_ || role_ == NetRole::Offline) return false;

    std::vector<uint8_t> buf(sizeof(PktCellAssetDataHeader) + size);
    PktCellAssetDataHeader dh{};
    dh.hdr = MakeHeader(PacketType::CellAssetData);
    dh.ownerPlayerId = localPlayerId_;
    dh.targetPlayerId = targetPlayerId;
    dh.instanceID = instanceID;
    dh.typeID = typeID;
    dh.groupID = groupID;
    dh.dataSize = size;
    std::memcpy(buf.data(), &dh, sizeof(dh));
    std::memcpy(buf.data() + sizeof(PktCellAssetDataHeader), bytes, size);

    if (role_ == NetRole::Host) {
        if (targetPlayerId == localPlayerId_) {
            IncomingCellAsset asset;
            asset.ownerPlayerId = localPlayerId_;
            asset.instanceID = instanceID;
            asset.typeID = typeID;
            asset.groupID = groupID;
            asset.bytes.assign(static_cast<const uint8_t*>(bytes), static_cast<const uint8_t*>(bytes) + size);
            incomingAssets_.push_back(std::move(asset));
            return true;
        }
        if (targetPlayerId == 0) {
            if (hostPeers_.empty()) return true;
            ENetPacket* ep = enet_packet_create(buf.data(), buf.size(), ENET_PACKET_FLAG_RELIABLE);
            enet_host_broadcast(host_, 0, ep);
            return true;
        }
        for (const auto& s : hostPeers_) {
            if (s.peer && s.playerId == targetPlayerId) {
                ENetPacket* ep = enet_packet_create(buf.data(), buf.size(), ENET_PACKET_FLAG_RELIABLE);
                return enet_peer_send(s.peer, 0, ep) == 0;
            }
        }
        return false;
    }
    if (role_ == NetRole::Client && serverPeer_ && clientWelcomed_) {
        ENetPacket* ep = enet_packet_create(buf.data(), buf.size(), ENET_PACKET_FLAG_RELIABLE);
        return enet_peer_send(serverPeer_, 0, ep) == 0;
    }
    return false;
}

void NetManager::DrainIncomingAssetEvents(std::vector<PktCellAssetRequest>& requests,
                                          std::vector<IncomingCellAsset>& assets) {
    std::lock_guard<std::mutex> lock(mutex_);
    requests.clear();
    assets.clear();
    requests.swap(incomingAssetReqs_);
    assets.swap(incomingAssets_);
}

bool NetManager::SendWorldSnapshot(uint32_t seq, int32_t hostLevelPoints, float hostExtentHalf, const std::vector<WorldEntityEntry>& entities) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!host_ || role_ == NetRole::Offline) return false;

    const bool isHost = (role_ == NetRole::Host);
    const bool isServerAuth = (role_ == NetRole::Client && serverPeer_ && clientWelcomed_ &&
                               localPlayerId_ != 0 && localPlayerId_ == worldAuthorityPlayerId_);
    if (!isHost && !isServerAuth) return false;
    if (isHost && hostPeers_.empty()) return true;

    const uint16_t count = static_cast<uint16_t>(
        (std::min)(entities.size(), static_cast<size_t>(kMaxWorldEntitiesPerSnapshot)));
    std::vector<uint8_t> buf(sizeof(PktWorldSnapshotHeader) +
                             static_cast<size_t>(count) * sizeof(WorldEntityEntry));
    PktWorldSnapshotHeader wh{};
    wh.hdr = MakeHeader(PacketType::WorldSnapshot);
    wh.seq = seq;
    wh.hostLevelPoints = hostLevelPoints;
    wh.hostExtentHalf = hostExtentHalf;
    wh.count = count;
    std::memcpy(buf.data(), &wh, sizeof(wh));
    if (count > 0) {
        std::memcpy(buf.data() + sizeof(PktWorldSnapshotHeader),
                    entities.data(),
                    static_cast<size_t>(count) * sizeof(WorldEntityEntry));
    }

    ENetPacket* ep = enet_packet_create(buf.data(), buf.size(), 0);
    if (isHost) {
        enet_host_broadcast(host_, 1, ep);
        return true;
    }
    return enet_peer_send(serverPeer_, 1, ep) == 0;
}

bool NetManager::SendWorldDespawn(uint32_t netId, uint8_t reason) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!host_ || role_ == NetRole::Offline) return false;

    const bool isHost = (role_ == NetRole::Host);
    const bool isServerAuth = (role_ == NetRole::Client && serverPeer_ && clientWelcomed_ &&
                               localPlayerId_ != 0 && localPlayerId_ == worldAuthorityPlayerId_);
    if (!isHost && !isServerAuth) return false;
    if (isHost && hostPeers_.empty()) return true;

    PktWorldDespawn wd{};
    wd.hdr = MakeHeader(PacketType::WorldDespawn);
    wd.netId = netId;
    wd.reason = reason;
    ENetPacket* ep = enet_packet_create(&wd, sizeof(wd), ENET_PACKET_FLAG_RELIABLE);
    if (isHost) {
        enet_host_broadcast(host_, 0, ep);
        return true;
    }
    return enet_peer_send(serverPeer_, 0, ep) == 0;
}

bool NetManager::SendWorldInteract(const PktWorldInteract& pkt) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!host_ || role_ == NetRole::Offline) return false;

    PktWorldInteract out = pkt;
    out.hdr = MakeHeader(PacketType::WorldInteract);
    out.actorPlayerId = localPlayerId_;

    if (role_ == NetRole::Host) {
        incomingWorldInteracts_.push_back(out);
        return true;
    }
    if (role_ == NetRole::Client && serverPeer_ && clientWelcomed_) {
        ENetPacket* ep = enet_packet_create(&out, sizeof(out), ENET_PACKET_FLAG_RELIABLE);
        return enet_peer_send(serverPeer_, 0, ep) == 0;
    }
    return false;
}

void NetManager::DrainIncomingWorldEvents(std::vector<IncomingWorldSnapshot>& snapshots,
                                          std::vector<PktWorldDespawn>& despawns,
                                          std::vector<PktWorldInteract>& interacts) {
    std::lock_guard<std::mutex> lock(mutex_);
    snapshots.clear();
    despawns.clear();
    interacts.clear();
    snapshots.swap(incomingWorldSnapshots_);
    despawns.swap(incomingWorldDespawns_);
    interacts.swap(incomingWorldInteracts_);
}

bool NetManager::UploadGalaxyTemplate(uint32_t galaxyHash, uint16_t planetCount, const void* bytes, uint32_t size) {
    if (!bytes || size == 0 || size > kMaxGalaxyTemplateBytes) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    if (!host_ || role_ != NetRole::Client || !serverPeer_ || !clientWelcomed_) return false;

    std::vector<uint8_t> buf(sizeof(PktGalaxyTemplateDataHeader) + size);
    PktGalaxyTemplateDataHeader dh{};
    dh.hdr = MakeHeader(PacketType::GalaxyTemplateData);
    dh.galaxyHash = galaxyHash;
    dh.planetCount = planetCount;
    dh.dataSize = size;
    std::memcpy(buf.data(), &dh, sizeof(dh));
    std::memcpy(buf.data() + sizeof(PktGalaxyTemplateDataHeader), bytes, size);

    ENetPacket* ep = enet_packet_create(buf.data(), buf.size(), ENET_PACKET_FLAG_RELIABLE);
    return enet_peer_send(serverPeer_, 1, ep) == 0;
}

bool NetManager::RequestGalaxyTemplate(uint32_t clientGalaxyHash) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!host_ || role_ != NetRole::Client || !serverPeer_ || !clientWelcomed_) return false;

    PktGalaxyTemplateRequest req{};
    req.hdr = MakeHeader(PacketType::GalaxyTemplateRequest);
    req.clientGalaxyHash = clientGalaxyHash;
    ENetPacket* ep = enet_packet_create(&req, sizeof(req), ENET_PACKET_FLAG_RELIABLE);
    return enet_peer_send(serverPeer_, 0, ep) == 0;
}

void NetManager::DrainIncomingGalaxyTemplates(std::vector<IncomingGalaxyTemplate>& out) {
    std::lock_guard<std::mutex> lock(mutex_);
    out.clear();
    out.swap(incomingGalaxyTemplates_);
}

uint64_t NetManager::GetSessionGeneration() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return sessionGen_;
}

uint64_t NetManager::GetRoomGeneration() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return roomGen_;
}

bool NetManager::BroadcastReliable(const void* data, size_t len, uint8_t channel) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!host_) return false;
    ENetPacket* ep = enet_packet_create(data, len, ENET_PACKET_FLAG_RELIABLE);
    enet_host_broadcast(host_, channel, ep);
    return true;
}

bool NetManager::SendToPeerReliable(ENetPeer* peer, const void* data, size_t len, uint8_t channel) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!peer) return false;
    ENetPacket* ep = enet_packet_create(data, len, ENET_PACKET_FLAG_RELIABLE);
    return enet_peer_send(peer, channel, ep) == 0;
}

NetStatusSnapshot NetManager::GetStatusSnapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    NetStatusSnapshot snap;
    snap.role = role_;
    snap.initialized = enetInited_;
    snap.connected = (role_ == NetRole::Host) || (role_ == NetRole::Client && clientWelcomed_);
    snap.isDedicatedServer = isDedicatedServer_;
    snap.serverHasGalaxyTemplate = serverHasGalaxyTemplate_;
    snap.serverGalaxyHash = serverGalaxyHash_;
    snap.serverGalaxyPlanetCount = serverGalaxyPlanetCount_;
    snap.localPlayerId = localPlayerId_;
    snap.worldAuthorityPlayerId = worldAuthorityPlayerId_;
    snap.roomGeneration = roomGen_;
    snap.port = port_;
    snap.localName = localName_;
    snap.remoteAddress = remoteAddr_;
    snap.currentRoomId = currentRoomId_;
    snap.currentPlanetName = currentPlanetName_;
    snap.lastError = lastError_;

    if (role_ == NetRole::Host) {
        snap.peers.push_back(PeerInfo{localPlayerId_, 0, localName_ + " (Host)"});
        for (const auto& s : hostPeers_) {
            snap.peers.push_back(PeerInfo{s.playerId, s.peer ? s.peer->roundTripTime : 0, s.name});
        }
        RoomInfo localRoom;
        localRoom.roomId = currentRoomId_.empty() ? "local" : currentRoomId_;
        localRoom.planetName = currentPlanetName_.empty() ? "Local Host" : currentPlanetName_;
        localRoom.worldAuthorityPlayerId = 1;
        localRoom.hostName = localName_;
        localRoom.playerCount = static_cast<uint16_t>(snap.peers.size());
        localRoom.maxPlayers = 32;
        snap.rooms.push_back(std::move(localRoom));
    } else if (role_ == NetRole::Client) {
        snap.pingMs = serverPeer_ ? serverPeer_->roundTripTime : 0;
        snap.peers = clientKnownPeers_;
        snap.rooms = clientKnownRooms_;
    }

    snap.chat.assign(chat_.begin(), chat_.end());
    return snap;
}

}  // namespace spore_mp::net
