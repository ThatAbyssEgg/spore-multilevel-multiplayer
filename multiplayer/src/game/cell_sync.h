#pragma once

#include "game/cell_stage_abi.h"

#include <cstdint>
#include <vector>

namespace spore_mp::game::sync {

struct RemotePlayerSummary {
    uint32_t playerId = 0;
    uint32_t localCellId = 0;
    bool inCellStage = false;
    bool inEditor = false;
    bool waitingAsset = false;
    bool dead = false;
    ga::Vec3 pos{};
    int32_t hp = 0;
    int32_t levelPoints = 0;
    int32_t levelTier = 0;
    int32_t tierDelta = 0;
    bool outOfLevelRange = false;
    uint32_t ageMs = 0;
};

struct SyncSnapshot {
    bool autoTeleportToHost = true;
    bool pvpEnabled = true;
    bool worldSyncEnabled = true;
    int32_t localLevelPoints = 0;
    int32_t localLevelTier = 0;
    int32_t worldHostLevelTier = -1;
    bool worldTierMatched = false;
    uint32_t remoteSpawnedCount = 0;
    uint32_t worldSyncedCount = 0;
    uint64_t statesSent = 0;
    uint64_t statesRecv = 0;
    uint64_t pvpHitsSent = 0;
    uint64_t pvpHitsRecv = 0;
    uint64_t assetsSent = 0;
    uint64_t assetsRecv = 0;
    uint64_t assetsInstalled = 0;
    uint64_t worldSnapshotsSent = 0;
    uint64_t worldSnapshotsRecv = 0;
    uint64_t worldInteracts = 0;
    std::vector<RemotePlayerSummary> players;
};

// Must be called strictly on the game simulation thread (inside sUpdate / sUpdateCells / sLoadLevel / damage / death).
void OnSimUpdate(float realDt, float simDt, ga::Fn_CellDamageOrInteract origDamageFn);
void OnPreUpdateCells(float dt);
void OnPostUpdateCells();
void OnLevelLoad(bool bEditor);

bool HandleDamageOrInteractHook(ga::Fn_CellDamageOrInteract origFn,
                                ga::cSPCell* target,
                                ga::cSPCell* attacker,
                                const ga::Vec3* dir,
                                int interactType,
                                int p5,
                                float dt);

bool HandleDeathHook(ga::Fn_CellDeathHandler origFn,
                     ga::cSPCell* cell,
                     int p2,
                     int p3,
                     int p4,
                     int p5,
                     float dt);

uint32_t FindRemotePlayerByCellId(uint32_t cellId);
uint32_t FindWorldEntityNetIdByLocalCell(uint32_t cellId);
void HandleEatenHook(ga::Fn_sEaten origFn, ga::cSPCell* eater, ga::cSPCell* eaten, int eatType);
void HandleZoomUpdateHook(ga::Fn_ZoomUpdate origFn, float dt);
bool HandleIsCellPredatorHook(ga::Fn_IsCellPredatorOrPrey origFn, ga::cSPCell* self, ga::cSPCell* candidate, const void* params);
bool HandleIsCellPreyHook(ga::Fn_IsCellPredatorOrPrey origFn, ga::cSPCell* self, ga::cSPCell* candidate, const void* params);

// Thread-safe for UI / ImGui thread:
SyncSnapshot GetSyncSnapshot();
void SetAutoTeleportToHost(bool v);
void SetPvpEnabled(bool v);
void SetWorldSyncEnabled(bool enabled);
void RequestTeleportToPlayer(uint32_t playerId);

}  // namespace spore_mp::game::sync
