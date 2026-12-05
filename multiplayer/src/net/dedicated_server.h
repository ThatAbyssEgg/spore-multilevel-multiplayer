#pragma once

#include "net/protocol.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

typedef struct _ENetHost ENetHost;
typedef struct _ENetPeer ENetPeer;

namespace spore_mp::net {

struct DedicatedServerStats {
    bool running = false;
    uint16_t port = kDefaultPort;
    size_t clientCount = 0;
    size_t roomCount = 0;
    size_t cachedAssetCount = 0;
    bool hasGalaxyTemplate = false;
    uint32_t galaxyHash = 0;
    uint16_t galaxyPlanetCount = 0;
};

class DedicatedServer {
public:
    DedicatedServer() = default;
    ~DedicatedServer();

    DedicatedServer(const DedicatedServer&) = delete;
    DedicatedServer& operator=(const DedicatedServer&) = delete;

    void SetGalaxyTemplatePath(const std::wstring& path);

    bool Init();
    bool Start(uint16_t port = kDefaultPort, size_t maxClients = 32);
    void Stop();
    void Shutdown();

    void Poll(uint32_t timeoutMs = 0);
    DedicatedServerStats GetStatsSnapshot() const;

    static std::string NormalizeRoomId(const std::string& raw);

private:
    struct ClientSlot {
        ENetPeer* peer = nullptr;
        uint32_t playerId = 0;
        std::string name;
        std::string roomId;
        std::string planetName;
        uint32_t planetKey = 0;
        bool inCellStage = false;
        bool welcomed = false;
    };

    struct PlanetRoom {
        std::string roomId;
        std::string planetName;
        uint32_t starKey = 0;
        uint32_t worldSeed = 0;
        uint32_t worldAuthorityPlayerId = 0;
    };

    struct AssetCacheKey {
        uint32_t instanceID = 0;
        uint32_t typeID = 0;
        uint32_t groupID = 0;
        bool operator==(const AssetCacheKey& o) const {
            return instanceID == o.instanceID && typeID == o.typeID && groupID == o.groupID;
        }
    };

    struct AssetCacheKeyHash {
        size_t operator()(const AssetCacheKey& k) const {
            size_t h = static_cast<size_t>(k.instanceID);
            h = h * 1315423911u ^ static_cast<size_t>(k.typeID);
            h = h * 1315423911u ^ static_cast<size_t>(k.groupID);
            return h;
        }
    };

    struct CachedAsset {
        uint32_t ownerPlayerId = 0;
        std::vector<uint8_t> bytes;
    };

    void HandleReceiveLocked(ENetPeer* from, const uint8_t* data, size_t len);
    ClientSlot* FindSlotLocked(ENetPeer* peer);
    ClientSlot* FindSlotByIdLocked(uint32_t playerId);
    void RemoveClientLocked(ENetPeer* peer, bool notifyRoom);
    void ElectRoomAuthorityLocked(const std::string& roomId, bool forceBroadcast);
    void SendRoomStateToPeerLocked(ENetPeer* peer, const PlanetRoom& room);
    void BroadcastRoomStateLocked(const PlanetRoom& room);
    void BroadcastPeerListForRoomLocked(const std::string& roomId);
    void BroadcastRoomListLocked(ENetPeer* singleTarget = nullptr);
    void BroadcastGalaxyTemplateMetaLocked(ENetPeer* singleTarget = nullptr);
    void StoreAssetCacheLocked(const AssetCacheKey& key, uint32_t ownerPid, const uint8_t* bytes, uint32_t size);

    mutable std::mutex mutex_;
    bool enetInited_ = false;
    ENetHost* host_ = nullptr;
    uint16_t port_ = kDefaultPort;
    size_t maxClients_ = 32;
    uint32_t nextPlayerId_ = 1;
    std::vector<ClientSlot> clients_;
    std::unordered_map<std::string, PlanetRoom> rooms_;
    std::unordered_map<AssetCacheKey, CachedAsset, AssetCacheKeyHash> assetCache_;
    std::deque<AssetCacheKey> cacheOrder_;
    std::wstring galaxyTemplatePath_;
    std::vector<uint8_t> galaxyTemplateBlob_;
    uint32_t galaxyHash_ = 0;
    uint16_t galaxyPlanetCount_ = 0;
};

}  // namespace spore_mp::net
