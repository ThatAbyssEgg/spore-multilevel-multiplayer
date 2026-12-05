#include "net/dedicated_server.h"
#include "net/galaxy_template.h"
#include "core/log.h"

#include <enet/enet.h>
#include <algorithm>
#include <cstring>

namespace spore_mp::net {

namespace {

constexpr size_t kMaxCachedAssets = 64;

void CopyStrFixed(char* dst, size_t dstSize, const std::string& src) {
    if (dstSize == 0) return;
    std::memset(dst, 0, dstSize);
    const size_t n = (std::min)(src.size(), dstSize - 1);
    std::memcpy(dst, src.data(), n);
}

std::string ReadStrFixed(const char* src, size_t maxLen) {
    size_t len = 0;
    while (len < maxLen && src[len] != '\0') {
        ++len;
    }
    return std::string(src, len);
}

uint32_t Fnv1a32(const std::string& s) {
    uint32_t h = 2166136261u;
    for (unsigned char c : s) {
        h ^= c;
        h *= 16777619u;
    }
    return h;
}

}  // namespace

std::string DedicatedServer::NormalizeRoomId(const std::string& raw) {
    return spore_mp::net::NormalizeRoomId(raw);
}

void DedicatedServer::SetGalaxyTemplatePath(const std::wstring& path) {
    std::lock_guard<std::mutex> lock(mutex_);
    galaxyTemplatePath_ = path;
}

DedicatedServer::~DedicatedServer() {
    Shutdown();
}

bool DedicatedServer::Init() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (enetInited_) return true;
    if (enet_initialize() != 0) {
        LogMsg("[Server] enet_initialize() failed");
        return false;
    }
    enetInited_ = true;
    return true;
}

bool DedicatedServer::Start(uint16_t port, size_t maxClients) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!enetInited_) {
        LogMsg("[Server] ENet not initialized");
        return false;
    }
    if (host_) {
        enet_host_destroy(host_);
        host_ = nullptr;
    }
    clients_.clear();
    rooms_.clear();
    assetCache_.clear();
    cacheOrder_.clear();
    nextPlayerId_ = 1;
    maxClients_ = maxClients;

    if (!galaxyTemplatePath_.empty() && galaxyTemplateBlob_.empty()) {
        std::vector<uint8_t> loaded;
        GalaxyTemplateHeader hdr{};
        if (ReadFileSharedW(galaxyTemplatePath_, loaded) &&
            ParseGalaxyTemplateHeader(loaded.data(), loaded.size(), hdr)) {
            galaxyTemplateBlob_ = std::move(loaded);
            galaxyHash_ = hdr.galaxyHash;
            galaxyPlanetCount_ = hdr.planetCount;
            LogMsg("[Server] Loaded persisted galaxy template (hash=0x%08x, planets=%u, %zu bytes)",
                   galaxyHash_, galaxyPlanetCount_, galaxyTemplateBlob_.size());
        }
    }

    ENetAddress addr{};
    addr.host = ENET_HOST_ANY;
    addr.port = port;
    host_ = enet_host_create(&addr, maxClients, 2, 0, 0);
    if (!host_) {
        LogMsg("[Server] Failed to bind UDP port %u", port);
        return false;
    }

    port_ = port;
    LogMsg("[Server] Dedicated Server listening on UDP port %u (maxClients=%zu)", port, maxClients);
    return true;
}

void DedicatedServer::Stop() {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& c : clients_) {
        if (c.peer) {
            enet_peer_disconnect_now(c.peer, 0);
        }
    }
    clients_.clear();
    rooms_.clear();
    if (host_) {
        enet_host_destroy(host_);
        host_ = nullptr;
        LogMsg("[Server] Dedicated Server stopped");
    }
}

void DedicatedServer::Shutdown() {
    Stop();
    std::lock_guard<std::mutex> lock(mutex_);
    assetCache_.clear();
    cacheOrder_.clear();
    if (enetInited_) {
        enet_deinitialize();
        enetInited_ = false;
    }
}

void DedicatedServer::Poll(uint32_t timeoutMs) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!host_) return;

    ENetEvent ev{};
    bool first = true;
    while (enet_host_service(host_, &ev, first ? timeoutMs : 0) > 0) {
        first = false;
        switch (ev.type) {
            case ENET_EVENT_TYPE_CONNECT: {
                enet_peer_ping_interval(ev.peer, 500);
                enet_peer_timeout(ev.peer, 16, 3000, 6000);
                ClientSlot slot;
                slot.peer = ev.peer;
                slot.playerId = nextPlayerId_++;
                slot.name = "Player" + std::to_string(slot.playerId);
                slot.roomId = "lobby";
                slot.planetName = "Lobby";
                ev.peer->data = reinterpret_cast<void*>(static_cast<uintptr_t>(slot.playerId));
                clients_.push_back(std::move(slot));
                LogMsg("[Server] Peer connected (assigned playerId=%u)", clients_.back().playerId);
                break;
            }
            case ENET_EVENT_TYPE_RECEIVE: {
                HandleReceiveLocked(ev.peer, ev.packet->data, ev.packet->dataLength);
                enet_packet_destroy(ev.packet);
                break;
            }
            case ENET_EVENT_TYPE_DISCONNECT: {
                RemoveClientLocked(ev.peer, true);
                break;
            }
            default:
                break;
        }
    }
}

DedicatedServerStats DedicatedServer::GetStatsSnapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    DedicatedServerStats st;
    st.running = (host_ != nullptr);
    st.port = port_;
    st.clientCount = clients_.size();
    st.roomCount = rooms_.size();
    st.cachedAssetCount = assetCache_.size();
    st.hasGalaxyTemplate = !galaxyTemplateBlob_.empty();
    st.galaxyHash = galaxyHash_;
    st.galaxyPlanetCount = galaxyPlanetCount_;
    return st;
}

DedicatedServer::ClientSlot* DedicatedServer::FindSlotLocked(ENetPeer* peer) {
    for (auto& c : clients_) {
        if (c.peer == peer) return &c;
    }
    return nullptr;
}

DedicatedServer::ClientSlot* DedicatedServer::FindSlotByIdLocked(uint32_t playerId) {
    if (playerId == 0) return nullptr;
    for (auto& c : clients_) {
        if (c.welcomed && c.playerId == playerId) return &c;
    }
    return nullptr;
}

void DedicatedServer::RemoveClientLocked(ENetPeer* peer, bool notifyRoom) {
    auto it = std::find_if(clients_.begin(), clients_.end(),
                           [peer](const ClientSlot& c) { return c.peer == peer; });
    if (it == clients_.end()) return;

    const uint32_t gonePid = it->playerId;
    const std::string oldRoom = it->roomId;
    const bool wasWelcomed = it->welcomed;
    LogMsg("[Server] Client P#%u ('%s') disconnected from room '%s'",
           gonePid, it->name.c_str(), oldRoom.c_str());
    clients_.erase(it);

    if (notifyRoom && wasWelcomed && !oldRoom.empty()) {
        PktCellDespawn dp{};
        dp.hdr = MakeHeader(PacketType::CellDespawn);
        dp.playerId = gonePid;
        dp.reason = 1;
        for (const auto& c : clients_) {
            if (c.welcomed && c.peer && c.roomId == oldRoom) {
                ENetPacket* ep = enet_packet_create(&dp, sizeof(dp), ENET_PACKET_FLAG_RELIABLE);
                enet_peer_send(c.peer, 0, ep);
            }
        }
        ElectRoomAuthorityLocked(oldRoom, false);
        BroadcastPeerListForRoomLocked(oldRoom);
        BroadcastRoomListLocked();
    }
}

void DedicatedServer::ElectRoomAuthorityLocked(const std::string& roomId, bool forceBroadcast) {
    if (roomId.empty()) return;

    uint32_t bestInStage = 0;
    uint32_t bestAny = 0;
    std::string fallbackPlanetName;

    for (const auto& c : clients_) {
        if (!c.welcomed || c.roomId != roomId) continue;
        if (bestAny == 0 || c.playerId < bestAny) {
            bestAny = c.playerId;
            if (!c.planetName.empty()) {
                fallbackPlanetName = c.planetName;
            }
        }
        if (c.inCellStage && (bestInStage == 0 || c.playerId < bestInStage)) {
            bestInStage = c.playerId;
        }
    }

    if (bestAny == 0) {
        rooms_.erase(roomId);
        return;
    }

    auto& room = rooms_[roomId];
    if (room.roomId.empty()) {
        room.roomId = roomId;
        room.worldSeed = Fnv1a32(roomId);
    }
    if (room.planetName.empty() && !fallbackPlanetName.empty()) {
        room.planetName = fallbackPlanetName;
    }

    const uint32_t chosen = (bestInStage != 0) ? bestInStage : bestAny;
    const bool changed = (room.worldAuthorityPlayerId != chosen);
    if (changed) {
        LogMsg("[Server] Room '%s' world authority: P#%u -> P#%u",
               roomId.c_str(), room.worldAuthorityPlayerId, chosen);
        room.worldAuthorityPlayerId = chosen;
    }
    if (changed || forceBroadcast) {
        BroadcastRoomStateLocked(room);
    }
    if (changed && !forceBroadcast) {
        BroadcastRoomListLocked();
    }
}

void DedicatedServer::SendRoomStateToPeerLocked(ENetPeer* peer, const PlanetRoom& room) {
    if (!peer) return;
    PktRoomState pkt{};
    pkt.hdr = MakeHeader(PacketType::RoomState);
    CopyStrFixed(pkt.roomId, kMaxRoomIdLen, room.roomId);
    CopyStrFixed(pkt.planetName, kMaxPlanetNameLen, room.planetName);
    pkt.worldAuthorityPlayerId = room.worldAuthorityPlayerId;
    pkt.roomSeed = room.worldSeed;
    pkt.isDedicatedServer = 1;
    ENetPacket* ep = enet_packet_create(&pkt, sizeof(pkt), ENET_PACKET_FLAG_RELIABLE);
    enet_peer_send(peer, 0, ep);
}

void DedicatedServer::BroadcastRoomStateLocked(const PlanetRoom& room) {
    for (const auto& c : clients_) {
        if (c.welcomed && c.peer && c.roomId == room.roomId) {
            SendRoomStateToPeerLocked(c.peer, room);
        }
    }
}

void DedicatedServer::BroadcastPeerListForRoomLocked(const std::string& roomId) {
    if (roomId.empty()) return;

    std::vector<PeerEntry> entries;
    for (const auto& c : clients_) {
        if (!c.welcomed || c.roomId != roomId) continue;
        PeerEntry e{};
        e.playerId = c.playerId;
        e.pingMs = c.peer ? c.peer->roundTripTime : 0;
        CopyStrFixed(e.playerName, kMaxPlayerNameLen, c.name);
        entries.push_back(e);
    }
    if (entries.empty()) return;

    std::vector<uint8_t> buf(sizeof(PktPeerList) + entries.size() * sizeof(PeerEntry));
    PktPeerList pl{};
    pl.hdr = MakeHeader(PacketType::PeerList);
    pl.count = static_cast<uint16_t>(entries.size());
    std::memcpy(buf.data(), &pl, sizeof(pl));
    std::memcpy(buf.data() + sizeof(PktPeerList), entries.data(), entries.size() * sizeof(PeerEntry));

    for (const auto& c : clients_) {
        if (c.welcomed && c.peer && c.roomId == roomId) {
            ENetPacket* ep = enet_packet_create(buf.data(), buf.size(), ENET_PACKET_FLAG_RELIABLE);
            enet_peer_send(c.peer, 0, ep);
        }
    }
}

void DedicatedServer::BroadcastRoomListLocked(ENetPeer* singleTarget) {
    std::vector<RoomListEntry> entries;
    entries.reserve(rooms_.size());

    for (const auto& [rid, room] : rooms_) {
        uint16_t count = 0;
        std::string hostName;
        std::string namesPreview;
        for (const auto& c : clients_) {
            if (!c.welcomed || c.roomId != rid) continue;
            ++count;
            if (c.playerId == room.worldAuthorityPlayerId && hostName.empty()) {
                hostName = c.name;
            }
            if (namesPreview.size() < kMaxPlayerPreviewLen - 4) {
                if (!namesPreview.empty()) {
                    namesPreview += ", ";
                }
                namesPreview += c.name;
            }
        }
        if (count == 0) continue;
        if (entries.size() >= kMaxRoomListEntries) break;

        RoomListEntry e{};
        CopyStrFixed(e.roomId, kMaxRoomIdLen, rid);
        CopyStrFixed(e.planetName, kMaxPlanetNameLen, room.planetName.empty() ? rid : room.planetName);
        e.starKey = room.starKey;
        e.worldAuthorityPlayerId = room.worldAuthorityPlayerId;
        CopyStrFixed(e.hostName, kMaxPlayerNameLen, hostName);
        CopyStrFixed(e.playerNamesPreview, kMaxPlayerPreviewLen, namesPreview);
        e.playerCount = count;
        e.maxPlayers = static_cast<uint16_t>((std::min)(maxClients_, static_cast<size_t>(0xFFFFu)));
        e.highestStage = 0;
        e.flags = (room.worldAuthorityPlayerId != 0) ? 1u : 0u;
        entries.push_back(e);
    }

    std::sort(entries.begin(), entries.end(),
              [](const RoomListEntry& a, const RoomListEntry& b) {
                  return std::strcmp(a.roomId, b.roomId) < 0;
              });

    std::vector<uint8_t> buf(sizeof(PktRoomList) + entries.size() * sizeof(RoomListEntry));
    PktRoomList rl{};
    rl.hdr = MakeHeader(PacketType::RoomList);
    rl.count = static_cast<uint16_t>(entries.size());
    std::memcpy(buf.data(), &rl, sizeof(rl));
    if (!entries.empty()) {
        std::memcpy(buf.data() + sizeof(PktRoomList), entries.data(), entries.size() * sizeof(RoomListEntry));
    }

    if (singleTarget) {
        ENetPacket* ep = enet_packet_create(buf.data(), buf.size(), ENET_PACKET_FLAG_RELIABLE);
        enet_peer_send(singleTarget, 0, ep);
        return;
    }

    for (const auto& c : clients_) {
        if (c.welcomed && c.peer) {
            ENetPacket* ep = enet_packet_create(buf.data(), buf.size(), ENET_PACKET_FLAG_RELIABLE);
            enet_peer_send(c.peer, 0, ep);
        }
    }
}

void DedicatedServer::BroadcastGalaxyTemplateMetaLocked(ENetPeer* singleTarget) {
    PktGalaxyTemplateMeta meta{};
    meta.hdr = MakeHeader(PacketType::GalaxyTemplateMeta);
    meta.galaxyHash = galaxyHash_;
    meta.planetCount = galaxyPlanetCount_;
    meta.hasTemplate = galaxyTemplateBlob_.empty() ? 0 : 1;
    meta.totalBytes = static_cast<uint32_t>(galaxyTemplateBlob_.size());

    if (singleTarget) {
        ENetPacket* ep = enet_packet_create(&meta, sizeof(meta), ENET_PACKET_FLAG_RELIABLE);
        enet_peer_send(singleTarget, 0, ep);
        return;
    }

    for (const auto& c : clients_) {
        if (c.welcomed && c.peer) {
            ENetPacket* ep = enet_packet_create(&meta, sizeof(meta), ENET_PACKET_FLAG_RELIABLE);
            enet_peer_send(c.peer, 0, ep);
        }
    }
}

void DedicatedServer::StoreAssetCacheLocked(const AssetCacheKey& key,
                                            uint32_t ownerPid,
                                            const uint8_t* bytes,
                                            uint32_t size) {
    if (!bytes || size == 0 || size > kMaxCellAssetBytes) return;

    auto it = assetCache_.find(key);
    if (it != assetCache_.end()) {
        it->second.ownerPlayerId = ownerPid;
        it->second.bytes.assign(bytes, bytes + size);
        return;
    }

    while (assetCache_.size() >= kMaxCachedAssets && !cacheOrder_.empty()) {
        assetCache_.erase(cacheOrder_.front());
        cacheOrder_.pop_front();
    }

    CachedAsset entry;
    entry.ownerPlayerId = ownerPid;
    entry.bytes.assign(bytes, bytes + size);
    assetCache_[key] = std::move(entry);
    cacheOrder_.push_back(key);
}

void DedicatedServer::HandleReceiveLocked(ENetPeer* from, const uint8_t* data, size_t len) {
    if (len < sizeof(PacketHeader)) return;

    PacketHeader hdr{};
    std::memcpy(&hdr, data, sizeof(hdr));
    if (hdr.magic != kProtocolMagic || hdr.version != kProtocolVersion) {
        return;
    }

    ClientSlot* sender = FindSlotLocked(from);
    if (!sender) return;

    const auto type = static_cast<PacketType>(hdr.type);
    if (type == PacketType::Hello && len >= sizeof(PktHello)) {
        PktHello hello{};
        std::memcpy(&hello, data, sizeof(hello));
        std::string pname = ReadStrFixed(hello.playerName, kMaxPlayerNameLen);
        if (pname.empty()) pname = "Player" + std::to_string(sender->playerId);

        sender->name = pname;
        sender->welcomed = true;
        if (sender->roomId.empty()) {
            sender->roomId = "lobby";
            sender->planetName = "Lobby";
        }

        PktWelcome w{};
        w.hdr = MakeHeader(PacketType::Welcome);
        w.assignedPlayerId = sender->playerId;
        w.worldSeed = kProtocolMagic;
        w.isDedicatedServer = 1;
        ENetPacket* wp = enet_packet_create(&w, sizeof(w), ENET_PACKET_FLAG_RELIABLE);
        enet_peer_send(from, 0, wp);

        LogMsg("[Server] Hello from '%s' -> Welcome(id=%u, room='%s')",
               sender->name.c_str(), sender->playerId, sender->roomId.c_str());

        auto& room = rooms_[sender->roomId];
        if (room.roomId.empty()) {
            room.roomId = sender->roomId;
            room.planetName = sender->planetName;
            room.worldSeed = Fnv1a32(sender->roomId);
        }
        ElectRoomAuthorityLocked(sender->roomId, false);
        SendRoomStateToPeerLocked(from, rooms_[sender->roomId]);
        BroadcastGalaxyTemplateMetaLocked(from);
        BroadcastPeerListForRoomLocked(sender->roomId);
        BroadcastRoomListLocked();
        return;
    }

    if (!sender->welcomed) return;

    if (type == PacketType::JoinRoom && len >= sizeof(PktJoinRoom)) {
        PktJoinRoom jr{};
        std::memcpy(&jr, data, sizeof(jr));
        const std::string newRoom = NormalizeRoomId(ReadStrFixed(jr.roomId, kMaxRoomIdLen));
        std::string newPlanetName = ReadStrFixed(jr.planetName, kMaxPlanetNameLen);
        if (newPlanetName.empty()) {
            newPlanetName = newRoom;
        }
        const uint32_t cleanKey = jr.planetKey & 0x00FFFFFFu;
        const std::string oldRoom = sender->roomId;

        if (oldRoom == newRoom) {
            sender->planetName = newPlanetName;
            sender->planetKey = jr.planetKey;
            auto& room = rooms_[newRoom];
            room.roomId = newRoom;
            if (!newPlanetName.empty()) room.planetName = newPlanetName;
            if (cleanKey != 0) room.starKey = cleanKey;
            if (room.worldSeed == 0) room.worldSeed = Fnv1a32(newRoom);
            ElectRoomAuthorityLocked(newRoom, true);
            BroadcastRoomListLocked();
            return;
        }

        if (!oldRoom.empty()) {
            PktCellDespawn dp{};
            dp.hdr = MakeHeader(PacketType::CellDespawn);
            dp.playerId = sender->playerId;
            dp.reason = 3;  // Left room for another planet
            for (const auto& c : clients_) {
                if (c.welcomed && c.peer && c.peer != from && c.roomId == oldRoom) {
                    ENetPacket* ep = enet_packet_create(&dp, sizeof(dp), ENET_PACKET_FLAG_RELIABLE);
                    enet_peer_send(c.peer, 0, ep);
                }
            }
        }

        sender->roomId = newRoom;
        sender->planetName = newPlanetName;
        sender->planetKey = jr.planetKey;
        sender->inCellStage = false;

        LogMsg("[Server] P#%u ('%s') moved room: '%s' -> '%s' (planet='%s', key=0x%08x)",
               sender->playerId, sender->name.c_str(), oldRoom.c_str(), newRoom.c_str(),
               newPlanetName.c_str(), jr.planetKey);

        if (!oldRoom.empty()) {
            ElectRoomAuthorityLocked(oldRoom, false);
            BroadcastPeerListForRoomLocked(oldRoom);
        }

        auto& room = rooms_[newRoom];
        room.roomId = newRoom;
        if (!newPlanetName.empty()) {
            room.planetName = newPlanetName;
        }
        if (cleanKey != 0) {
            room.starKey = cleanKey;
        }
        if (room.worldSeed == 0) {
            room.worldSeed = Fnv1a32(newRoom);
        }

        ElectRoomAuthorityLocked(newRoom, true);
        BroadcastPeerListForRoomLocked(newRoom);
        BroadcastRoomListLocked();
    } else if (type == PacketType::Chat && len >= sizeof(PktChat)) {
        PktChat chat{};
        std::memcpy(&chat, data, sizeof(chat));
        chat.senderId = sender->playerId;
        CopyStrFixed(chat.senderName, kMaxPlayerNameLen, sender->name);
        for (const auto& c : clients_) {
            if (c.welcomed && c.peer && c.roomId == sender->roomId) {
                ENetPacket* ep = enet_packet_create(&chat, sizeof(chat), ENET_PACKET_FLAG_RELIABLE);
                enet_peer_send(c.peer, 0, ep);
            }
        }
    } else if (type == PacketType::CellStateSnapshot && len >= sizeof(PktCellState)) {
        PktCellState st{};
        std::memcpy(&st, data, sizeof(st));
        st.playerId = sender->playerId;
        const bool nowInStage = (st.inCellStage != 0);
        if (nowInStage && !sender->inCellStage) {
            sender->inCellStage = true;
            ElectRoomAuthorityLocked(sender->roomId, false);
        } else if (!nowInStage && sender->inCellStage) {
            sender->inCellStage = false;
            ElectRoomAuthorityLocked(sender->roomId, false);
        }

        const std::string roomId = sender->roomId;
        for (const auto& c : clients_) {
            if (c.welcomed && c.peer && c.peer != from && c.roomId == roomId) {
                ENetPacket* ep = enet_packet_create(&st, sizeof(st), 0);
                enet_peer_send(c.peer, 1, ep);
            }
        }
    } else if (type == PacketType::CellDespawn && len >= sizeof(PktCellDespawn)) {
        PktCellDespawn dp{};
        std::memcpy(&dp, data, sizeof(dp));
        dp.playerId = sender->playerId;
        sender->inCellStage = false;
        const std::string roomId = sender->roomId;
        for (const auto& c : clients_) {
            if (c.welcomed && c.peer && c.peer != from && c.roomId == roomId) {
                ENetPacket* ep = enet_packet_create(&dp, sizeof(dp), ENET_PACKET_FLAG_RELIABLE);
                enet_peer_send(c.peer, 0, ep);
            }
        }
        ElectRoomAuthorityLocked(roomId, false);
    } else if (type == PacketType::CellDamage && len >= sizeof(PktCellDamage)) {
        PktCellDamage dmg{};
        std::memcpy(&dmg, data, sizeof(dmg));
        dmg.attackerPlayerId = sender->playerId;
        ClientSlot* target = FindSlotByIdLocked(dmg.targetPlayerId);
        if (target && target->peer && target->roomId == sender->roomId) {
            ENetPacket* ep = enet_packet_create(&dmg, sizeof(dmg), ENET_PACKET_FLAG_RELIABLE);
            enet_peer_send(target->peer, 0, ep);
        }
    } else if (type == PacketType::CellDeath && len >= sizeof(PktCellDeath)) {
        PktCellDeath d{};
        std::memcpy(&d, data, sizeof(d));
        d.playerId = sender->playerId;
        for (const auto& c : clients_) {
            if (c.welcomed && c.peer && c.peer != from && c.roomId == sender->roomId) {
                ENetPacket* ep = enet_packet_create(&d, sizeof(d), ENET_PACKET_FLAG_RELIABLE);
                enet_peer_send(c.peer, 0, ep);
            }
        }
    } else if (type == PacketType::WorldSnapshot && len >= sizeof(PktWorldSnapshotHeader)) {
        auto roomIt = rooms_.find(sender->roomId);
        if (roomIt == rooms_.end() || roomIt->second.worldAuthorityPlayerId != sender->playerId) {
            return;
        }
        PktWorldSnapshotHeader wh{};
        std::memcpy(&wh, data, sizeof(wh));
        if (wh.count > kMaxWorldEntitiesPerSnapshot) return;
        const size_t needed = sizeof(PktWorldSnapshotHeader) +
                              static_cast<size_t>(wh.count) * sizeof(WorldEntityEntry);
        if (len < needed) return;

        for (const auto& c : clients_) {
            if (c.welcomed && c.peer && c.peer != from && c.roomId == sender->roomId) {
                ENetPacket* ep = enet_packet_create(data, needed, 0);
                enet_peer_send(c.peer, 1, ep);
            }
        }
    } else if (type == PacketType::WorldDespawn && len >= sizeof(PktWorldDespawn)) {
        auto roomIt = rooms_.find(sender->roomId);
        if (roomIt == rooms_.end() || roomIt->second.worldAuthorityPlayerId != sender->playerId) {
            return;
        }
        for (const auto& c : clients_) {
            if (c.welcomed && c.peer && c.peer != from && c.roomId == sender->roomId) {
                ENetPacket* ep = enet_packet_create(data, sizeof(PktWorldDespawn), ENET_PACKET_FLAG_RELIABLE);
                enet_peer_send(c.peer, 0, ep);
            }
        }
    } else if (type == PacketType::WorldInteract && len >= sizeof(PktWorldInteract)) {
        auto roomIt = rooms_.find(sender->roomId);
        if (roomIt == rooms_.end()) return;
        const uint32_t authId = roomIt->second.worldAuthorityPlayerId;
        if (authId == 0 || authId == sender->playerId) return;

        PktWorldInteract wi{};
        std::memcpy(&wi, data, sizeof(wi));
        wi.actorPlayerId = sender->playerId;
        ClientSlot* authSlot = FindSlotByIdLocked(authId);
        if (authSlot && authSlot->peer && authSlot->roomId == sender->roomId) {
            ENetPacket* ep = enet_packet_create(&wi, sizeof(wi), ENET_PACKET_FLAG_RELIABLE);
            enet_peer_send(authSlot->peer, 0, ep);
        }
    } else if (type == PacketType::CellAssetRequest && len >= sizeof(PktCellAssetRequest)) {
        PktCellAssetRequest req{};
        std::memcpy(&req, data, sizeof(req));
        req.requesterId = sender->playerId;

        const AssetCacheKey ck{req.instanceID, req.typeID, req.groupID};
        auto cacheIt = assetCache_.find(ck);
        if (cacheIt != assetCache_.end() && !cacheIt->second.bytes.empty()) {
            const uint32_t sz = static_cast<uint32_t>(cacheIt->second.bytes.size());
            std::vector<uint8_t> buf(sizeof(PktCellAssetDataHeader) + sz);
            PktCellAssetDataHeader dh{};
            dh.hdr = MakeHeader(PacketType::CellAssetData);
            dh.ownerPlayerId = cacheIt->second.ownerPlayerId;
            dh.targetPlayerId = sender->playerId;
            dh.instanceID = req.instanceID;
            dh.typeID = req.typeID;
            dh.groupID = req.groupID;
            dh.dataSize = sz;
            std::memcpy(buf.data(), &dh, sizeof(dh));
            std::memcpy(buf.data() + sizeof(PktCellAssetDataHeader), cacheIt->second.bytes.data(), sz);
            ENetPacket* ep = enet_packet_create(buf.data(), buf.size(), ENET_PACKET_FLAG_RELIABLE);
            enet_peer_send(from, 0, ep);
            return;
        }

        for (const auto& c : clients_) {
            if (c.welcomed && c.peer && c.peer != from && c.roomId == sender->roomId &&
                (req.targetPlayerId == 0 || c.playerId == req.targetPlayerId)) {
                ENetPacket* ep = enet_packet_create(&req, sizeof(req), ENET_PACKET_FLAG_RELIABLE);
                enet_peer_send(c.peer, 0, ep);
                if (req.targetPlayerId != 0) break;
            }
        }
    } else if (type == PacketType::CellAssetData && len >= sizeof(PktCellAssetDataHeader)) {
        PktCellAssetDataHeader dh{};
        std::memcpy(&dh, data, sizeof(dh));
        if (dh.dataSize == 0 || dh.dataSize > kMaxCellAssetBytes ||
            len < sizeof(PktCellAssetDataHeader) + dh.dataSize) {
            return;
        }
        dh.ownerPlayerId = sender->playerId;
        const uint8_t* payload = data + sizeof(PktCellAssetDataHeader);
        StoreAssetCacheLocked(AssetCacheKey{dh.instanceID, dh.typeID, dh.groupID},
                              sender->playerId, payload, dh.dataSize);

        std::vector<uint8_t> relay(sizeof(PktCellAssetDataHeader) + dh.dataSize);
        std::memcpy(relay.data(), &dh, sizeof(dh));
        std::memcpy(relay.data() + sizeof(PktCellAssetDataHeader), payload, dh.dataSize);
        for (const auto& c : clients_) {
            if (c.welcomed && c.peer && c.peer != from && c.roomId == sender->roomId &&
                (dh.targetPlayerId == 0 || c.playerId == dh.targetPlayerId)) {
                ENetPacket* ep = enet_packet_create(relay.data(), relay.size(), ENET_PACKET_FLAG_RELIABLE);
                enet_peer_send(c.peer, 0, ep);
                if (dh.targetPlayerId != 0) break;
            }
        }
    } else if (type == PacketType::GalaxyTemplateRequest && len >= sizeof(PktGalaxyTemplateRequest)) {
        PktGalaxyTemplateRequest req{};
        std::memcpy(&req, data, sizeof(req));
        if (!galaxyTemplateBlob_.empty() && req.clientGalaxyHash != galaxyHash_) {
            const uint32_t sz = static_cast<uint32_t>(galaxyTemplateBlob_.size());
            std::vector<uint8_t> buf(sizeof(PktGalaxyTemplateDataHeader) + sz);
            PktGalaxyTemplateDataHeader dh{};
            dh.hdr = MakeHeader(PacketType::GalaxyTemplateData);
            dh.galaxyHash = galaxyHash_;
            dh.planetCount = galaxyPlanetCount_;
            dh.dataSize = sz;
            std::memcpy(buf.data(), &dh, sizeof(dh));
            std::memcpy(buf.data() + sizeof(PktGalaxyTemplateDataHeader), galaxyTemplateBlob_.data(), sz);
            ENetPacket* ep = enet_packet_create(buf.data(), buf.size(), ENET_PACKET_FLAG_RELIABLE);
            enet_peer_send(from, 1, ep);
            LogMsg("[Server] Sent canonical galaxy template (hash=0x%08x, %u bytes) to P#%u",
                   galaxyHash_, sz, sender->playerId);
        } else {
            BroadcastGalaxyTemplateMetaLocked(from);
        }
    } else if (type == PacketType::GalaxyTemplateData && len >= sizeof(PktGalaxyTemplateDataHeader)) {
        PktGalaxyTemplateDataHeader dh{};
        std::memcpy(&dh, data, sizeof(dh));
        if (dh.dataSize == 0 || dh.dataSize > kMaxGalaxyTemplateBytes ||
            len < sizeof(PktGalaxyTemplateDataHeader) + dh.dataSize) {
            return;
        }
        const uint8_t* payload = data + sizeof(PktGalaxyTemplateDataHeader);
        GalaxyTemplateHeader parsed{};
        if (!ParseGalaxyTemplateHeader(payload, dh.dataSize, parsed)) {
            return;
        }
        if (galaxyTemplateBlob_.empty()) {
            galaxyTemplateBlob_.assign(payload, payload + dh.dataSize);
            galaxyHash_ = parsed.galaxyHash;
            galaxyPlanetCount_ = parsed.planetCount;
            if (!galaxyTemplatePath_.empty()) {
                WriteFileBytesW(galaxyTemplatePath_, galaxyTemplateBlob_.data(), galaxyTemplateBlob_.size());
            }
            LogMsg("[Server] Accepted canonical galaxy template from P#%u (hash=0x%08x, planets=%u, %u bytes)",
                   sender->playerId, galaxyHash_, galaxyPlanetCount_, dh.dataSize);
            BroadcastGalaxyTemplateMetaLocked();
        } else {
            BroadcastGalaxyTemplateMetaLocked(from);
        }
    }
}

}  // namespace spore_mp::net
