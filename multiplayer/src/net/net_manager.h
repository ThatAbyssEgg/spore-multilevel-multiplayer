#pragma once

#include "net/protocol.h"

#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

typedef struct _ENetHost ENetHost;
typedef struct _ENetPeer ENetPeer;

namespace spore_mp::net {

enum class NetRole {
    Offline = 0,
    Host    = 1,
    Client  = 2,
};

struct PeerInfo {
    uint32_t playerId = 0;
    uint32_t pingMs = 0;
    std::string name;
};

struct RoomInfo {
    std::string roomId;
    std::string planetName;
    uint32_t starKey = 0;
    uint32_t worldAuthorityPlayerId = 0;
    std::string hostName;
    std::string playerNamesPreview;
    uint16_t playerCount = 0;
    uint16_t maxPlayers = 32;
};

struct ChatMessage {
    uint32_t senderId = 0;
    std::string senderName;
    std::string text;
};

struct NetStatusSnapshot {
    NetRole role = NetRole::Offline;
    bool initialized = false;
    bool connected = false;
    bool isDedicatedServer = false;
    bool serverHasGalaxyTemplate = false;
    uint32_t serverGalaxyHash = 0;
    uint16_t serverGalaxyPlanetCount = 0;
    uint32_t localPlayerId = 0;
    uint32_t worldAuthorityPlayerId = 0;
    uint64_t roomGeneration = 0;
    uint16_t port = kDefaultPort;
    uint32_t pingMs = 0;
    std::string localName;
    std::string remoteAddress;
    std::string currentRoomId;
    std::string currentPlanetName;
    std::string lastError;
    std::vector<PeerInfo> peers;
    std::vector<RoomInfo> rooms;
    std::vector<ChatMessage> chat;
};

class NetManager {
public:
    NetManager() = default;
    ~NetManager();

    NetManager(const NetManager&) = delete;
    NetManager& operator=(const NetManager&) = delete;

    bool Init();
    void Shutdown();

    bool StartHost(uint16_t port, const std::string& playerName);
    bool Connect(const std::string& host, uint16_t port, const std::string& playerName);
    void Disconnect();
    void DisconnectForProcessExit();
    bool JoinRoom(const std::string& roomId, const std::string& planetName, uint32_t planetKey);

    // Should be called regularly from the game update hook (non-blocking).
    void Poll();

    bool SendChat(const std::string& text);
    bool BroadcastReliable(const void* data, size_t len, uint8_t channel = 0);
    bool SendToPeerReliable(ENetPeer* peer, const void* data, size_t len, uint8_t channel = 0);

    bool SendCellState(const PktCellState& pkt);
    bool SendCellDespawn(uint8_t reason);
    bool SendCellDamage(const PktCellDamage& pkt);
    bool SendCellDeath(uint32_t killerPlayerId);

    void DrainIncomingCellEvents(std::vector<PktCellState>& states,
                                 std::vector<PktCellDespawn>& despawns,
                                 std::vector<PktCellDamage>& damages,
                                 std::vector<PktCellDeath>& deaths);
    uint64_t GetSessionGeneration() const;
    uint64_t GetRoomGeneration() const;

    NetStatusSnapshot GetStatusSnapshot() const;

    struct IncomingCellAsset {
        uint32_t ownerPlayerId = 0;
        uint32_t instanceID = 0;
        uint32_t typeID = 0;
        uint32_t groupID = 0;
        std::vector<uint8_t> bytes;
    };

    bool SendCellAssetRequest(uint32_t targetPlayerId, uint32_t instanceID, uint32_t typeID, uint32_t groupID);
    bool SendCellAssetData(uint32_t targetPlayerId,
                           uint32_t instanceID,
                           uint32_t typeID,
                           uint32_t groupID,
                           const void* bytes,
                           uint32_t size);
    void DrainIncomingAssetEvents(std::vector<PktCellAssetRequest>& requests,
                                  std::vector<IncomingCellAsset>& assets);

    struct IncomingWorldSnapshot {
        uint32_t seq = 0;
        int32_t hostLevelPoints = 0;
        float hostExtentHalf = 1.0f;
        std::vector<WorldEntityEntry> entities;
    };

    bool SendWorldSnapshot(uint32_t seq, int32_t hostLevelPoints, float hostExtentHalf, const std::vector<WorldEntityEntry>& entities);
    bool SendWorldDespawn(uint32_t netId, uint8_t reason);
    bool SendWorldInteract(const PktWorldInteract& pkt);
    void DrainIncomingWorldEvents(std::vector<IncomingWorldSnapshot>& snapshots,
                                  std::vector<PktWorldDespawn>& despawns,
                                  std::vector<PktWorldInteract>& interacts);

    struct IncomingGalaxyTemplate {
        uint32_t galaxyHash = 0;
        uint16_t planetCount = 0;
        std::vector<uint8_t> bytes;
    };

    bool UploadGalaxyTemplate(uint32_t galaxyHash, uint16_t planetCount, const void* bytes, uint32_t size);
    bool RequestGalaxyTemplate(uint32_t clientGalaxyHash);
    void DrainIncomingGalaxyTemplates(std::vector<IncomingGalaxyTemplate>& out);

private:
    struct PeerSlot {
        ENetPeer* peer = nullptr;
        uint32_t playerId = 0;
        std::string name;
    };

    void HandleReceive(ENetPeer* from, const uint8_t* data, size_t len);
    void BroadcastPeerListLocked();
    void PushChatLocked(uint32_t senderId, const std::string& name, const std::string& text);
    void PushIncomingStateLocked(const PktCellState& pkt);
    void DisconnectLocked();

    mutable std::mutex mutex_;
    bool enetInited_ = false;
    NetRole role_ = NetRole::Offline;
    ENetHost* host_ = nullptr;
    ENetPeer* serverPeer_ = nullptr;
    bool clientWelcomed_ = false;
    bool isDedicatedServer_ = false;
    bool serverHasGalaxyTemplate_ = false;
    uint32_t serverGalaxyHash_ = 0;
    uint16_t serverGalaxyPlanetCount_ = 0;
    uint32_t localPlayerId_ = 0;
    uint32_t nextPlayerId_ = 2;
    uint32_t worldAuthorityPlayerId_ = 0;
    uint64_t sessionGen_ = 1;
    uint64_t roomGen_ = 1;
    uint16_t port_ = kDefaultPort;
    std::string localName_ = "Player";
    std::string remoteAddr_;
    std::string currentRoomId_;
    std::string currentPlanetName_;
    std::string lastError_;

    std::vector<PeerSlot> hostPeers_;
    std::vector<PeerInfo> clientKnownPeers_;
    std::vector<RoomInfo> clientKnownRooms_;
    std::deque<ChatMessage> chat_;

    std::vector<PktCellState> incomingStates_;
    std::vector<PktCellDespawn> incomingDespawns_;
    std::vector<PktCellDamage> incomingDamages_;
    std::vector<PktCellDeath> incomingDeaths_;
    std::vector<PktCellAssetRequest> incomingAssetReqs_;
    std::vector<IncomingCellAsset> incomingAssets_;
    std::vector<IncomingWorldSnapshot> incomingWorldSnapshots_;
    std::vector<PktWorldDespawn> incomingWorldDespawns_;
    std::vector<PktWorldInteract> incomingWorldInteracts_;
    std::vector<IncomingGalaxyTemplate> incomingGalaxyTemplates_;
};

NetManager& GetNetManager();

}  // namespace spore_mp::net
