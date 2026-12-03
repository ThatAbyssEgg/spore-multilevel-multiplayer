#pragma once

#include <cstdint>

namespace spore_mp::net {

constexpr uint32_t kProtocolMagic = 0x53504D50;  // "SPMP"
constexpr uint16_t kProtocolVersion = 7;
constexpr uint16_t kDefaultPort = 27015;
constexpr size_t kMaxPlayerNameLen = 32;
constexpr size_t kMaxChatLen = 192;
constexpr uint32_t kMaxCellAssetBytes = 4u * 1024u * 1024u;
constexpr uint16_t kMaxWorldEntitiesPerSnapshot = 96;

enum class PacketType : uint16_t {
    Hello             = 1,  // Client -> Host
    Welcome           = 2,  // Host -> Client
    PeerList          = 3,  // Host -> All Clients
    Chat              = 4,  // Bidirectional
    CellStateSnapshot = 5,  // Reserved for Stage 4 (v0.1)
    CellSpawn         = 6,  // Reserved for Stage 4 (v0.1)
    CellDespawn       = 7,  // Reserved for Stage 4 (v0.1)
    CellDamage        = 8,  // Reserved for Stage 6 (PvP)
    CellDeath         = 9,  // Reserved for Stage 6 (PvP)
    CellAssetRequest  = 10,
    CellAssetData     = 11,
    WorldSnapshot     = 12,
    WorldDespawn      = 13,
    WorldInteract     = 14,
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

#pragma pack(pop)

inline PacketHeader MakeHeader(PacketType t) {
    return PacketHeader{kProtocolMagic, kProtocolVersion, static_cast<uint16_t>(t)};
}

}  // namespace spore_mp::net
