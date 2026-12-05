#pragma once

#include <cstdint>
#include <cstdio>
#include <string>

namespace spore_mp::net {

constexpr uint32_t kProtocolMagic = 0x53504D50;  // "SPMP"
constexpr uint16_t kProtocolVersion = 9;
constexpr uint16_t kDefaultPort = 27015;
constexpr size_t kMaxPlayerNameLen = 32;
constexpr size_t kMaxChatLen = 192;
constexpr size_t kMaxRoomIdLen = 48;
constexpr size_t kMaxPlanetNameLen = 48;
constexpr size_t kMaxPlayerPreviewLen = 96;
constexpr uint16_t kMaxRoomListEntries = 128;
constexpr uint32_t kMaxCellAssetBytes = 4u * 1024u * 1024u;
constexpr uint32_t kMaxGalaxyTemplateBytes = 12u * 1024u * 1024u;
constexpr uint16_t kMaxWorldEntitiesPerSnapshot = 96;

enum class PacketType : uint16_t {
    Hello               = 1,  // Client -> Host
    Welcome             = 2,  // Host -> Client
    PeerList            = 3,  // Host -> All Clients
    Chat                = 4,  // Bidirectional
    CellStateSnapshot   = 5,  // Reserved for Stage 4 (v0.1)
    CellSpawn           = 6,  // Reserved for Stage 4 (v0.1)
    CellDespawn         = 7,  // Reserved for Stage 4 (v0.1)
    CellDamage          = 8,  // Reserved for Stage 6 (PvP)
    CellDeath           = 9,  // Reserved for Stage 6 (PvP)
    CellAssetRequest    = 10,
    CellAssetData       = 11,
    WorldSnapshot       = 12,
    WorldDespawn        = 13,
    WorldInteract       = 14,
    JoinRoom            = 15,  // Client -> Server
    RoomState           = 16,  // Server -> Client
    RoomList            = 17,  // Server -> Client
    GalaxyTemplateMeta    = 18,  // Server -> Client
    GalaxyTemplateRequest = 19,  // Client -> Server
    GalaxyTemplateData    = 20,  // Bidirectional (Client -> Server upload / Server -> Client download)
};

#pragma pack(push, 1)

struct PacketHeader {
    uint32_t magic;
    uint16_t version;
    uint16_t type;
};

struct PktHello {
    PacketHeader hdr;
    char playerName[kMaxPlayerNameLen];
};

struct PktWelcome {
    PacketHeader hdr;
    uint32_t assignedPlayerId;
    uint32_t worldSeed;
    uint8_t isDedicatedServer;
    uint8_t pad[3];
};

struct PeerEntry {
    uint32_t playerId;
    uint32_t pingMs;
    char playerName[kMaxPlayerNameLen];
};

struct PktPeerList {
    PacketHeader hdr;
    uint16_t count;
    // Followed by `count` PeerEntry structs
};

struct PktChat {
    PacketHeader hdr;
    uint32_t senderId;
    char senderName[kMaxPlayerNameLen];
    char text[kMaxChatLen];
};

struct PktCellState {
    PacketHeader hdr;
    uint32_t playerId;
    uint32_t seq;
    uint32_t creatureInstanceID;
    uint32_t creatureTypeID;
    uint32_t creatureGroupID;
    float pos[3];
    float vel[3];
    float quat[4];  // x, y, z, w
    float scale;
    float elevation;
    float extentHalf;
    int32_t hp;
    int32_t animState;
    int32_t sourceLevel;
    int32_t levelPoints;
    uint8_t dead;
    uint8_t dying;
    uint8_t inCellStage;
    uint8_t flags;
};

struct PktCellDespawn {
    PacketHeader hdr;
    uint32_t playerId;
    uint8_t reason;  // 0 = exited cell stage, 1 = disconnected
};

struct PktCellDamage {
    PacketHeader hdr;
    uint32_t attackerPlayerId;
    uint32_t targetPlayerId;
    int32_t damage;
    int32_t attackerLevelPoints;
    int32_t interactType;
    int32_t param5;
    float dir[3];
    float dt;
};

struct PktCellDeath {
    PacketHeader hdr;
    uint32_t playerId;
    uint32_t killerPlayerId;
};

struct PktCellAssetRequest {
    PacketHeader hdr;
    uint32_t requesterId;
    uint32_t targetPlayerId;
    uint32_t instanceID;
    uint32_t typeID;
    uint32_t groupID;
};

struct PktCellAssetDataHeader {
    PacketHeader hdr;
    uint32_t ownerPlayerId;
    uint32_t targetPlayerId;
    uint32_t instanceID;
    uint32_t typeID;
    uint32_t groupID;
    uint32_t dataSize;
};

struct WorldEntityEntry {
    uint32_t netId;
    uint32_t defHash;
    uint32_t creatureInstanceID;
    uint32_t creatureTypeID;
    uint32_t creatureGroupID;
    float    pos[3];
    float    vel[3];
    float    quat[4];
    float    scale;
    float    elevation;
    int32_t  hp;
    int32_t  animState;
    int32_t  sourceLevel;
    uint8_t  flags;  // bit0=dying, bit1=eaten, bit2=invulnerable
};

struct PktWorldSnapshotHeader {
    PacketHeader hdr;
    uint32_t seq;
    int32_t  hostLevelPoints;
    float    hostExtentHalf;
    uint16_t count;
    uint16_t reserved;
};

struct PktWorldDespawn {
    PacketHeader hdr;
    uint32_t netId;
    uint8_t  reason;  // 0=out_of_range/removed, 1=eaten, 2=killed
    uint8_t  pad[3];
};

struct PktWorldInteract {
    PacketHeader hdr;
    uint32_t actorPlayerId;
    uint32_t entityNetId;
    uint8_t  kind;  // 1=Eat, 2=Damage
    uint8_t  pad[3];
    int32_t  damage;
    int32_t  interactType;
    int32_t  param5;
    float    dir[3];
    float    dt;
};

struct PktJoinRoom {
    PacketHeader hdr;
    char roomId[kMaxRoomIdLen];
    char planetName[kMaxPlanetNameLen];
    uint32_t planetKey;
};

struct PktRoomState {
    PacketHeader hdr;
    char roomId[kMaxRoomIdLen];
    char planetName[kMaxPlanetNameLen];
    uint32_t worldAuthorityPlayerId;
    uint32_t roomSeed;
    uint8_t isDedicatedServer;
    uint8_t pad[3];
};

struct RoomListEntry {
    char roomId[kMaxRoomIdLen];
    char planetName[kMaxPlanetNameLen];
    uint32_t starKey;
    uint32_t worldAuthorityPlayerId;
    char hostName[kMaxPlayerNameLen];
    char playerNamesPreview[kMaxPlayerPreviewLen];
    uint16_t playerCount;
    uint16_t maxPlayers;
    uint8_t highestStage;
    uint8_t flags;
    uint16_t reserved;
};

struct PktRoomList {
    PacketHeader hdr;
    uint16_t count;
    // Followed by `count` RoomListEntry structs
};

struct PktGalaxyTemplateMeta {
    PacketHeader hdr;
    uint32_t galaxyHash;
    uint16_t planetCount;
    uint8_t hasTemplate;
    uint8_t pad;
    uint32_t totalBytes;
};

struct PktGalaxyTemplateRequest {
    PacketHeader hdr;
    uint32_t clientGalaxyHash;
};

struct PktGalaxyTemplateDataHeader {
    PacketHeader hdr;
    uint32_t galaxyHash;
    uint16_t planetCount;
    uint16_t pad;
    uint32_t dataSize;
};

#pragma pack(pop)

inline PacketHeader MakeHeader(PacketType t) {
    return PacketHeader{kProtocolMagic, kProtocolVersion, static_cast<uint16_t>(t)};
}

inline std::string MakeCanonicalStarRoomId(uint32_t starKey) {
    const uint32_t cleanKey = starKey & 0x00FFFFFFu;
    char buf[24] = {};
    std::snprintf(buf, sizeof(buf), "star_%06x", cleanKey);
    return std::string(buf);
}

inline std::string NormalizeRoomId(const std::string& raw) {
    size_t start = 0;
    while (start < raw.size() && (raw[start] == ' ' || raw[start] == '\t' || raw[start] == '\r' || raw[start] == '\n')) {
        ++start;
    }
    size_t end = raw.size();
    while (end > start && (raw[end - 1] == ' ' || raw[end - 1] == '\t' || raw[end - 1] == '\r' || raw[end - 1] == '\n')) {
        --end;
    }

    const size_t trimmedLen = end - start;
    const size_t maxLen = kMaxRoomIdLen - 1;
    std::string out;
    out.reserve(trimmedLen < maxLen ? trimmedLen : maxLen);
    for (size_t i = start; i < end && out.size() < maxLen; ++i) {
        const unsigned char c = static_cast<unsigned char>(raw[i]);
        if (c < 0x20u) {
            out.push_back('_');
        } else if (c >= 'A' && c <= 'Z') {
            out.push_back(static_cast<char>(c - 'A' + 'a'));
        } else {
            out.push_back(static_cast<char>(c));
        }
    }
    if (out.empty()) {
        return "default";
    }
    return out;
}

}  // namespace spore_mp::net
