#include "game/cell_inspector.h"
#include "core/hooks.h"
#include "core/log.h"
#include "game/cell_sync.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <mutex>
#include <unordered_set>

namespace spore_mp::game {

namespace {
std::mutex g_inspMutex;
InspectorSnapshot g_cachedSnap;
std::unordered_set<uint32_t> g_testRemoteCellIds;
std::atomic<int> g_pendingSpawnCount{0};
std::atomic<bool> g_pendingDespawnAll{false};
std::atomic<bool> g_loggedBadPool{false};

bool IsPoolDataValid(const ga::cSPObjectPool& pool) {
    const auto raw = reinterpret_cast<uintptr_t>(pool.mpData);
    return raw != 0 && raw != 0xbaadu;
}

ga::cSPCell* IndexPoolCell(const ga::cSPObjectPool& pool, int32_t idx) {
    auto* base = static_cast<uint8_t*>(pool.mpData);
    return reinterpret_cast<ga::cSPCell*>(
        base + static_cast<size_t>(idx) * static_cast<size_t>(pool.mStride));
}
}  // namespace

ga::cCellGame* GetCellGame() {
    auto** pp = reinterpret_cast<ga::cCellGame**>(RebaseGameAddr(ga::addr::gspCellGame));
    return pp ? *pp : nullptr;
}

bool IsInCellStage() {
    ga::cCellGame* cg = GetCellGame();
    if (!cg) return false;
    if (!IsPoolDataValid(cg->mCells) ||
        cg->mCells.mStride != static_cast<int32_t>(sizeof(ga::cSPCell)) ||
        cg->mCells.mMaxUsed < 0 || cg->mCells.mMaxUsed > 8192) {
        if (!g_loggedBadPool.exchange(true)) {
            LogMsg("[Inspector] Bad mCells pool cg=0x%p mpData=0x%p stride=0x%x (expected 0x%x) maxUsed=%d cap=%d",
                   cg, cg->mCells.mpData, cg->mCells.mStride,
                   static_cast<unsigned>(sizeof(ga::cSPCell)),
                   cg->mCells.mMaxUsed, cg->mCells.mCapacity);
        }
        return false;
    }
    g_loggedBadPool.store(false);
    return true;
}

ga::cSPCell* GetCellSafe(ga::cCellGame* cg, uint32_t handle) {
    if (!cg || handle == 0 || !IsPoolDataValid(cg->mCells) || cg->mCells.mStride <= 0) return nullptr;
    uint32_t idx = handle & 0xffffu;
    if (static_cast<int32_t>(idx) > cg->mCells.mMaxUsed) return nullptr;
    if (cg->mCells.mCapacity > 0 && static_cast<int32_t>(idx) >= cg->mCells.mCapacity) return nullptr;
    ga::cSPCell* cell = IndexPoolCell(cg->mCells, static_cast<int32_t>(idx));
    if (cell->id != handle) return nullptr;
    return cell;
}

void QueueTestSpawnDummy() {
    g_pendingSpawnCount.fetch_add(1);
}

void QueueTestDespawnDummies() {
    g_pendingDespawnAll.store(true);
}

bool IsTestCell(uint32_t cellId) {
    if (cellId == 0) return false;
    std::lock_guard<std::mutex> lock(g_inspMutex);
    return g_testRemoteCellIds.find(cellId) != g_testRemoteCellIds.end();
}

void OnLevelLoadOnGameThread() {
    std::lock_guard<std::mutex> lock(g_inspMutex);
    g_testRemoteCellIds.clear();
    g_cachedSnap = InspectorSnapshot{};
}

void EnforceRemoteCellsNoAIOnGameThread() {
    if (!IsInCellStage()) return;
    ga::cCellGame* cg = GetCellGame();

    std::lock_guard<std::mutex> lock(g_inspMutex);
    for (auto it = g_testRemoteCellIds.begin(); it != g_testRemoteCellIds.end();) {
        ga::cSPCell* cell = GetCellSafe(cg, *it);
        if (!cell) {
            it = g_testRemoteCellIds.erase(it);
            continue;
        }
        cell->mSkipDispatch = 1;
        cell->mNeverOutOfRange = 1;
        ++it;
    }
}

void ProcessPendingGameThreadCommands() {
    if (!IsInCellStage()) {
        g_pendingSpawnCount.store(0);
        g_pendingDespawnAll.store(false);
        return;
    }

    ga::cCellGame* cg = GetCellGame();

    if (g_pendingDespawnAll.exchange(false)) {
        std::vector<uint32_t> toKill;
        {
            std::lock_guard<std::mutex> lock(g_inspMutex);
            toKill.assign(g_testRemoteCellIds.begin(), g_testRemoteCellIds.end());
            g_testRemoteCellIds.clear();
        }
        auto fnKill = reinterpret_cast<ga::Fn_CellKillCleanup>(RebaseGameAddr(ga::addr::CellKillCleanup));
        for (uint32_t id : toKill) {
            if (GetCellSafe(cg, id)) {
                fnKill(id, 0, 0.0f, 0);
                LogMsg("[Inspector] Despawned test remote cell 0x%08x", id);
            }
        }
    }

    int spawnCount = g_pendingSpawnCount.exchange(0);
    if (spawnCount > 0) {
        ga::cSPCell* avatar = GetCellSafe(cg, cg->mAvatarCellIndex);
        if (!avatar) {
            LogMsg("[Inspector] Cannot spawn test cell: avatar (0x%08x) not found", cg->mAvatarCellIndex);
            return;
        }

        auto fnCreate = reinterpret_cast<ga::Fn_CreateCell>(RebaseGameAddr(ga::addr::CreateCell));
        for (int i = 0; i < spawnCount; ++i) {
            ga::Vec3 spawnPos = avatar->mTransform.mTranslation;
            spawnPos.x += 2.5f + static_cast<float>(i) * 1.5f;

            uint32_t newId = fnCreate(
                avatar->mGroup,
                &spawnPos,
                avatar->mRelativeElevation,
                avatar->mDefId,
                avatar->mSourceLevel,
                1.0f,
                avatar->mTransform.mScale,
                1,
                nullptr,
                -1);

            ga::cSPCell* created = GetCellSafe(cg, newId);
            if (created) {
                created->mSkipDispatch = 1;
                created->mNeverOutOfRange = 1;
                std::lock_guard<std::mutex> lock(g_inspMutex);
                g_testRemoteCellIds.insert(newId);
                LogMsg("[Inspector] Spawned test no-AI cell id=0x%08x def=0x%08x at (%.2f, %.2f, %.2f)",
                       newId, avatar->mDefId, spawnPos.x, spawnPos.y, spawnPos.z);
            } else {
                LogMsg("[Inspector] CreateCell returned 0x%08x (GetCellSafe failed)", newId);
            }
        }
    }
}

void RefreshInspectorSnapshotOnGameThread() {
    InspectorSnapshot snap;
    if (!IsInCellStage()) {
        std::lock_guard<std::mutex> lock(g_inspMutex);
        g_cachedSnap = std::move(snap);
        return;
    }

    ga::cCellGame* cg = GetCellGame();
    snap.inCellStage = true;
    snap.cellGamePtr = reinterpret_cast<uintptr_t>(cg);
    snap.avatarCellId = cg->mAvatarCellIndex;
    snap.foregroundGroup = cg->mForegroundGroup;
    snap.levelPoints = cg->mpSerializableData ? cg->mpSerializableData->mLevel : 0;
    snap.pausedState = cg->mPausedState;
    snap.frameCount = cg->mFrameCount;

    std::unordered_set<uint32_t> remoteCopy;
    {
        std::lock_guard<std::mutex> lock(g_inspMutex);
        remoteCopy = g_testRemoteCellIds;
    }
    snap.remoteTestCount = static_cast<uint32_t>(remoteCopy.size());

    const int32_t capLimit = cg->mCells.mCapacity > 0 ? cg->mCells.mCapacity : 4096;
    const int32_t maxUsed = (std::min)(cg->mCells.mMaxUsed, (std::min)(capLimit, 4096));
    ga::Vec3 avatarPos{};
    if (ga::cSPCell* av = GetCellSafe(cg, cg->mAvatarCellIndex)) {
        avatarPos = av->mTransform.mTranslation;
    }

    for (int32_t idx = 0; idx < maxUsed; ++idx) {
        const ga::cSPCell& c = *IndexPoolCell(cg->mCells, idx);
        if (c.id == 0 || static_cast<int32_t>(c.id & 0xffffu) != idx) {
            continue;
        }
        ++snap.totalActiveCells;

        CellRow row;
        row.id = c.id;
        row.defId = c.mDefId;
        row.pos = c.mTransform.mTranslation;
        row.vel = c.mVelocity;
        row.scale = c.mTransform.mScale;
        row.hp = c.mHP;
        row.dead = c.mDead;
        row.dying = c.mDying;
        row.skipDispatch = c.mSkipDispatch;
        row.gfxId = c.mGfxID;
        row.group = c.mGroup;
        row.remotePlayerId = sync::FindRemotePlayerByCellId(c.id);
        row.worldNetId = sync::FindWorldEntityNetIdByLocalCell(c.id);
        row.isAvatar = (c.id == cg->mAvatarCellIndex);
        row.isRemoteTest = (remoteCopy.find(c.id) != remoteCopy.end());

        if (row.isAvatar) {
            snap.hasAvatar = true;
            snap.avatar = row;
        }

        // Keep up to 64 relevant cells (avatar, synced players, remote test cells, and nearest foreground cells)
        if (row.isAvatar || row.remotePlayerId != 0 || row.isRemoteTest || c.mGroup == cg->mForegroundGroup) {
            if (snap.cells.size() < 64 || row.isAvatar || row.remotePlayerId != 0 || row.isRemoteTest) {
                snap.cells.push_back(row);
            }
        }
    }

    // Sort so avatar, synced remote players, and remote test cells appear first, then by distance to avatar
    std::sort(snap.cells.begin(), snap.cells.end(), [&](const CellRow& a, const CellRow& b) {
        if (a.isAvatar != b.isAvatar) return a.isAvatar > b.isAvatar;
        const bool aNet = (a.remotePlayerId != 0);
        const bool bNet = (b.remotePlayerId != 0);
        if (aNet != bNet) return aNet > bNet;
        if (a.isRemoteTest != b.isRemoteTest) return a.isRemoteTest > b.isRemoteTest;
        auto dist2 = [&](const CellRow& r) {
            float dx = r.pos.x - avatarPos.x;
            float dy = r.pos.y - avatarPos.y;
            return dx * dx + dy * dy;
        };
        return dist2(a) < dist2(b);
    });
    if (snap.cells.size() > 64) {
        snap.cells.resize(64);
    }

    std::lock_guard<std::mutex> lock(g_inspMutex);
    g_cachedSnap = std::move(snap);
}

InspectorSnapshot GetInspectorSnapshot() {
    std::lock_guard<std::mutex> lock(g_inspMutex);
    return g_cachedSnap;
}

}  // namespace spore_mp::game
