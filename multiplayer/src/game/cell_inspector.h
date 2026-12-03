#pragma once

#include "game/cell_stage_abi.h"

#include <cstdint>
#include <vector>

namespace spore_mp::game {

struct CellRow {
    uint32_t id = 0;
    uint32_t defId = 0;
    ga::Vec3 pos{};
    ga::Vec3 vel{};
    float scale = 0.0f;
    int32_t hp = 0;
    uint8_t dead = 0;
    uint8_t dying = 0;
    uint8_t skipDispatch = 0;
    uint32_t gfxId = 0;
    uint32_t group = 0;
    uint32_t remotePlayerId = 0;
    uint32_t worldNetId = 0;
    bool isAvatar = false;
    bool isRemoteTest = false;
};

struct InspectorSnapshot {
    bool inCellStage = false;
    uintptr_t cellGamePtr = 0;
    uint32_t avatarCellId = 0;
    uint32_t foregroundGroup = 0;
    int32_t levelPoints = 0;
    int32_t pausedState = 0;
    int32_t frameCount = 0;
    uint32_t totalActiveCells = 0;
    uint32_t remoteTestCount = 0;
    bool hasAvatar = false;
    CellRow avatar{};
    std::vector<CellRow> cells;
};

bool IsInCellStage();
ga::cCellGame* GetCellGame();
ga::cSPCell* GetCellSafe(ga::cCellGame* cg, uint32_t handle);

// Must only be called on the game simulation thread (inside sUpdate / sUpdateCells / sLoadLevel).
void RefreshInspectorSnapshotOnGameThread();
void ProcessPendingGameThreadCommands();
void EnforceRemoteCellsNoAIOnGameThread();
void OnLevelLoadOnGameThread();

// Thread-safe for UI / ImGui thread:
InspectorSnapshot GetInspectorSnapshot();
bool IsTestCell(uint32_t cellId);
void QueueTestSpawnDummy();
void QueueTestDespawnDummies();

}  // namespace spore_mp::game
