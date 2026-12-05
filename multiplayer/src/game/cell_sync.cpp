#include "game/cell_sync.h"
#include "core/hooks.h"
#include "core/log.h"
#include "game/cell_asset_cache.h"
#include "game/cell_inspector.h"
#include "net/galaxy_template.h"
#include "net/net_manager.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>

namespace spore_mp::game::sync {

namespace {

struct RemotePlayer {
    uint32_t playerId = 0;
    uint32_t localCellId = 0;
    uint32_t lastSeq = 0;
    bool hasState = false;
    bool inCellStage = false;
    bool inEditor = false;
    bool waitingAsset = false;
    bool assetRequested = false;
    bool markedForDespawn = false;
    bool checkedModel = false;
    bool useFallbackCreature = false;
    uint32_t lastRecvMs = 0;
    uint32_t assetReqMs = 0;

    ga::ResourceKey targetCreatureKey{};
    ga::ResourceKey spawnedCreatureKey{};
    ga::ResourceKey failedCreatureKey{};
    ga::ResourceKey requestedKey{};

    ga::Vec3 targetCanonicalPos{};
    ga::Vec3 targetCanonicalVel{};
    ga::Quat targetQuat{0.0f, 0.0f, 0.0f, 1.0f};
    float targetScale = 1.0f;
    float targetElevation = 0.0f;
    float targetExtentHalf = 1.0f;
    int32_t targetHp = 6;
    int32_t targetAnimState = 0;
    int32_t targetSourceLevel = 0;
    int32_t targetLevelPoints = 0;
    uint8_t targetDead = 0;
    uint8_t targetDying = 0;

    ga::Vec3 renderCanonicalPos{};
    ga::Quat renderQuat{0.0f, 0.0f, 0.0f, 1.0f};
    float renderScale = 1.0f;
    float appliedLocalScale = 1.0f;
    bool renderInit = false;
};

struct RemoteWorldEntity {
    uint32_t netId = 0;
    uint32_t localCellId = 0;
    uint32_t defHash = 0;
    ga::ResourceKey creatureKey{};

    ga::Vec3 targetCanonicalPos{};
    ga::Vec3 targetCanonicalVel{};
    ga::Quat targetQuat{0.0f, 0.0f, 0.0f, 1.0f};
    float targetCanonicalScale = 1.0f;
    float targetElevation = 0.0f;
    int32_t targetHp = 1;
    int32_t targetAnimState = 0;
    int32_t targetSourceLevel = 0;
    uint8_t flags = 0;

    ga::Vec3 renderCanonicalPos{};
    ga::Quat renderQuat{0.0f, 0.0f, 0.0f, 1.0f};
    float renderCanonicalScale = 1.0f;
    float appliedLocalScale = 1.0f;
    bool renderInit = false;
    uint32_t lastSeenMs = 0;
};

// Owned exclusively by the game simulation thread (no lock needed inside game hooks).
std::unordered_map<uint32_t, RemotePlayer> g_simPlayers;
std::unordered_map<uint32_t, RemoteWorldEntity> g_worldEntities;
std::unordered_map<uint32_t, uint32_t> g_worldLocalToNet;
std::unordered_map<uint32_t, uint32_t> g_consumedWorldNetIds;
std::vector<net::PktCellDamage> g_pendingDamages;
uint64_t g_lastSessionGen = 0;
uint64_t g_lastRoomGen = 0;
uint32_t g_localSeq = 0;
float g_sendAccum = 0.0f;
uint32_t g_worldSeq = 0;
uint32_t g_lastRecvWorldSeq = 0;
float g_worldSendAccum = 0.0f;
bool g_hasWorldSnapshot = false;
int32_t g_lastLocalLevelPoints = 0;
int32_t g_lastRecvWorldLevelPoints = -1;
bool g_worldTierMatched = false;
bool g_wasWorldAuthority = false;
float g_pvpDamageFracAccum = 0.0f;
bool g_wasInCellStage = false;
bool g_didAutoTeleport = false;
uint8_t g_lastDead = 0;
uint32_t g_loggedLocalCreatureInst = 0;
uint32_t g_lastAutoConnectAttemptMs = 0;
uint32_t g_lastRoomCheckMs = 0;
uint32_t g_lastLobbyReturnAttemptMs = 0;
uint32_t g_lastMenuSnapPublishMs = 0;
uint32_t g_detectedPlanetKey = 0;
std::string g_detectedPlanetName;
std::string g_detectedRoomId;
std::string g_lastSentRoomId;
ga::Vec3 g_canonicalOrigin{0.0f, 0.0f, 0.0f};
bool g_hasSavedEditorCanonicalPos = false;
bool g_restoreCanonicalAfterLevelLoad = false;
ga::Vec3 g_savedEditorCanonicalPos{0.0f, 0.0f, 0.0f};

thread_local bool t_applyingRemotePvP = false;

// UI <-> simulation thread controls & published snapshot.
std::atomic<bool> g_autoTeleportToHost{true};
std::atomic<bool> g_pvpEnabled{true};
std::atomic<bool> g_worldSyncEnabled{true};
std::atomic<bool> g_autoConnectEnabled{true};
std::atomic<bool> g_autoRoomByPlanet{true};
std::atomic<uint32_t> g_pendingTeleportPlayerId{0};
std::mutex g_manualRoomMutex;
bool g_hasPendingManualRoom = false;
std::string g_pendingManualRoomId;
std::string g_pendingManualPlanetName;

std::atomic<uint64_t> g_statesSent{0};
std::atomic<uint64_t> g_statesRecv{0};
std::atomic<uint64_t> g_pvpHitsSent{0};
std::atomic<uint64_t> g_pvpHitsRecv{0};
std::atomic<uint64_t> g_assetsSent{0};
std::atomic<uint64_t> g_assetsRecv{0};
std::atomic<uint64_t> g_assetsInstalled{0};
std::atomic<uint64_t> g_worldSnapshotsSent{0};
std::atomic<uint64_t> g_worldSnapshotsRecv{0};
std::atomic<uint64_t> g_worldInteracts{0};

std::mutex g_snapMutex;
SyncSnapshot g_cachedSnap;

// Background network + shared galaxy state (shared between ModInitThread and game thread).
std::mutex g_bgNetMutex;
std::vector<uint8_t> g_pendingGalaxyUploadBlob;
uint32_t g_pendingGalaxyUploadHash = 0;
uint16_t g_pendingGalaxyUploadPlanets = 0;
std::atomic<uint32_t> g_localGalaxyHash{0};
std::atomic<uint16_t> g_localGalaxyPlanetCount{0};
bool g_checkedLocalGalaxyHash = false;

// Autosave state (game simulation thread + UI controls).
std::atomic<bool> g_autoSaveConfigLoaded{false};
std::atomic<bool> g_autoSaveEnabled{true};
std::atomic<int32_t> g_autoSaveIntervalSec{45};
std::atomic<bool> g_pendingManualSave{false};
std::atomic<uint32_t> g_autoSaveCount{0};
std::atomic<bool> g_lastAutoSaveOk{true};
std::atomic<uint32_t> g_lastAutoSaveCompletedMs{0};
uint32_t g_lastAutoSaveAttemptMs = 0;
uint32_t g_stageEnteredMs = 0;
std::mutex g_autoSaveStatusMutex;
std::string g_lastAutoSaveStatus = "Idle";

void EnsureAutoSaveConfigLoaded() {
    bool expected = false;
    if (!g_autoSaveConfigLoaded.compare_exchange_strong(expected, true)) {
        return;
    }
    char buf[32] = {};
    const DWORD len = GetEnvironmentVariableA("SPORE_MP_AUTOSAVE_SEC", buf, sizeof(buf));
    if (len > 0 && len < sizeof(buf)) {
        const int v = std::atoi(buf);
        if (v <= 0) {
            g_autoSaveEnabled.store(false, std::memory_order_relaxed);
            g_autoSaveIntervalSec.store(45, std::memory_order_relaxed);
        } else {
            const int clamped = (std::max)(10, (std::min)(3600, v));
            g_autoSaveEnabled.store(true, std::memory_order_relaxed);
            g_autoSaveIntervalSec.store(clamped, std::memory_order_relaxed);
        }
    }
}

std::wstring HashToHexWide(uint32_t h) {
    wchar_t buf[16] = {};
    std::swprintf(buf, 16, L"%08x", h);
    return std::wstring(buf);
}

struct GalaxyHoverPOD {
    bool inGalaxyMenu;
    bool hasHoveredPlanet;
    bool isSelectedPending;
    bool isSaved;
    uint32_t starKey;
    int32_t stageLevel;
    wchar_t planetName[96];
    wchar_t starName[96];
};

std::atomic<uint32_t> g_lastGgeUpdateMs{0};

bool IsInGalaxyMenu() {
    const uint32_t last = g_lastGgeUpdateMs.load(std::memory_order_relaxed);
    return last != 0 && (GetTickCount() - last) < 500u;
}

void CopyEastlWStringPOD(const uint8_t* ptrBeginField, wchar_t* dst, size_t cap) {
    if (!dst || cap == 0) return;
    dst[0] = L'\0';
    const wchar_t* wBegin = *reinterpret_cast<const wchar_t* const*>(ptrBeginField);
    const wchar_t* wEnd   = *reinterpret_cast<const wchar_t* const*>(ptrBeginField + 4);
    if (reinterpret_cast<uintptr_t>(wBegin) > 0x10000u && wEnd > wBegin) {
        size_t len = static_cast<size_t>(wEnd - wBegin);
        if (len >= cap) len = cap - 1;
        std::memcpy(dst, wBegin, len * sizeof(wchar_t));
        dst[len] = L'\0';
    }
}

bool ReadGalaxyHoverPOD(bool inMenu, GalaxyHoverPOD* out) {
    std::memset(out, 0, sizeof(*out));
    out->inGalaxyMenu = inMenu;
    if (!inMenu) {
        return true;
    }
    __try {
        const auto* const* ppGge = reinterpret_cast<const uint8_t* const*>(RebaseGameAddr(ga::addr::gGalaxyGameEntry));
        if (!ppGge || reinterpret_cast<uintptr_t>(*ppGge) <= 0x10000u) {
            return true;
        }
        const uint8_t* hovered = *reinterpret_cast<const uint8_t* const*>(*ppGge + ga::gge::kHoveredGame);
        const uint8_t* pending = *reinterpret_cast<const uint8_t* const*>(*ppGge + ga::gge::kPendingGame);
        const bool haveHover = (reinterpret_cast<uintptr_t>(hovered) > 0x10000u);
        const bool havePending = (reinterpret_cast<uintptr_t>(pending) > 0x10000u);
        const uint8_t* target = haveHover ? hovered : (havePending ? pending : nullptr);
        if (!target) {
            return true;
        }

        out->hasHoveredPlanet = true;
        out->isSelectedPending = (!haveHover && havePending);
        out->starKey = *reinterpret_cast<const uint32_t*>(target + ga::gge::kGameInfo_StarKey) & 0x00FFFFFFu;
        out->stageLevel = *reinterpret_cast<const int32_t*>(target + ga::gge::kGameInfo_Level);
        out->isSaved = (*reinterpret_cast<const uint8_t*>(target + ga::gge::kGameInfo_Saved) != 0);
        CopyEastlWStringPOD(target + ga::gge::kGameInfo_PlanetNameBegin, out->planetName, 96);
        CopyEastlWStringPOD(target + ga::gge::kGameInfo_StarNameBegin, out->starName, 96);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        std::memset(out, 0, sizeof(*out));
        return false;
    }
}

uint32_t GetCurrentGameModePOD() {
    __try {
        auto fn = reinterpret_cast<ga::Fn_GetCurrentGameMode>(RebaseGameAddr(ga::addr::GetCurrentGameMode));
        return fn ? fn() : 0u;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0u;
    }
}

bool CallSporeSaveGamePOD() {
    __try {
        auto** ppGpm = reinterpret_cast<void**>(RebaseGameAddr(ga::addr::gGamePersistenceManager));
        if (!ppGpm || reinterpret_cast<uintptr_t>(*ppGpm) <= 0x10000u) {
            return false;
        }
        auto fnSave = reinterpret_cast<ga::Fn_SaveGame>(RebaseGameAddr(ga::addr::GamePersistenceManager_SaveGame));
        if (!fnSave) return false;
        return fnSave(*ppGpm, nullptr, true);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool IsFiniteFloat(float v) {
    return std::isfinite(v);
}

bool IsFiniteVec3(const ga::Vec3& v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

bool IsFiniteQuat(const ga::Quat& q) {
    return std::isfinite(q.x) && std::isfinite(q.y) && std::isfinite(q.z) && std::isfinite(q.w);
}

bool KeyEqual(const ga::ResourceKey& a, const ga::ResourceKey& b) {
    return a.instanceID == b.instanceID && a.typeID == b.typeID && a.groupID == b.groupID;
}

bool IsEditorTransitionAnim(int32_t anim) {
    return (anim >= 41 && anim <= 45) || anim == 67 || anim == 68;
}

int32_t SanitizeRemoteAnimState(int32_t anim) {
    if (anim < 0 || anim > 50) return 0;
    if ((anim >= 7 && anim <= 10) || anim == 29 || anim == 31 || (anim >= 41 && anim <= 45)) {
        return 0;
    }
    return anim;
}

bool IsLocalAvatarInCutscene(const ga::cCellGame* cg, const ga::cSPCell* avatar) {
    if (!cg || !avatar) return false;
    if (IsEditorTransitionAnim(avatar->mAnimState)) return true;
    if (cg->mbEditor != 0 || cg->mbCutsceneFade != 0 || cg->mbFreezePlayerCell != 0) return true;
    if (avatar->mInInteraction != 0 && avatar->mNoDamage17c != 0) return true;
    return false;
}

constexpr int32_t kMaxVisibleTierDelta = 3;

int32_t GetLocalLevelPoints(const ga::cCellGame* cg) {
    if (!cg || !cg->mpSerializableData) return 0;
    const int32_t pts = cg->mpSerializableData->mLevel;
    return (std::max)(0, (std::min)(1000, pts));
}

int32_t LevelPointsToTier(int32_t levelPoints) {
    const int32_t clamped = (std::max)(0, (std::min)(1000, levelPoints));
    return clamped / 100;
}

float ComputeRelativeScale(int32_t deltaTier) {
    switch (deltaTier) {
        case -3: return 0.22f;
        case -2: return 0.35f;
        case -1: return 0.55f;
        case  0: return 1.00f;
        case  1: return 1.85f;
        case  2: return 3.20f;
        case  3: return 5.00f;
        default: return 1.00f;
    }
}

float ComputeRelativeScaleFromExtent(float remoteExtent, float localExtent) {
    if (!IsFiniteFloat(remoteExtent) || !IsFiniteFloat(localExtent) ||
        remoteExtent <= 0.01f || localExtent <= 0.01f) {
        return 1.0f;
    }
    const float ratio = (std::max)(0.01f, (std::min)(100.0f, remoteExtent / localExtent));
    return (std::max)(0.20f, (std::min)(5.0f, std::pow(ratio, 0.55f)));
}

float SafeExtentHalf(const ga::cCellGame* cg) {
    return (cg && IsFiniteFloat(cg->mfExtentHalf) && cg->mfExtentHalf > 0.01f)
               ? cg->mfExtentHalf
               : 1.0f;
}

ga::Vec3 LocalToCanonicalPos(const ga::Vec3& localPos, float extentHalf) {
    return ga::Vec3{
        g_canonicalOrigin.x + localPos.x * extentHalf,
        g_canonicalOrigin.y + localPos.y * extentHalf,
        g_canonicalOrigin.z + localPos.z * extentHalf,
    };
}

ga::Vec3 CanonicalToLocalPos(const ga::Vec3& canonPos, float extentHalf) {
    const float inv = (extentHalf > 0.01f) ? (1.0f / extentHalf) : 1.0f;
    return ga::Vec3{
        (canonPos.x - g_canonicalOrigin.x) * inv,
        (canonPos.y - g_canonicalOrigin.y) * inv,
        (canonPos.z - g_canonicalOrigin.z) * inv,
    };
}

ga::Vec3 LocalToCanonicalVel(const ga::Vec3& localVel, float extentHalf) {
    return ga::Vec3{
        localVel.x * extentHalf,
        localVel.y * extentHalf,
        localVel.z * extentHalf,
    };
}

ga::Vec3 CanonicalToLocalVel(const ga::Vec3& canonVel, float extentHalf) {
    const float inv = (extentHalf > 0.01f) ? (1.0f / extentHalf) : 1.0f;
    return ga::Vec3{
        canonVel.x * inv,
        canonVel.y * inv,
        canonVel.z * inv,
    };
}

void LockCellScale(ga::cSPCell* cell, float scale) {
    if (!cell) return;
    cell->mTransform.mScale = scale;
    cell->mDesiredScale = scale;
    cell->mPreviousDesiredScale = scale;
    cell->mScaleSpeed = 0.0f;
    cell->mScaleSpeedMax = 0.0f;
    ++cell->mTransform.mModificationCount;
}

float ComputePvpDamageMultiplier(int32_t attackerTier, int32_t targetTier) {
    const int32_t d = attackerTier - targetTier;
    if (d > kMaxVisibleTierDelta || d < -kMaxVisibleTierDelta) return 0.0f;
    switch (d) {
        case  3: return 4.00f;
        case  2: return 2.50f;
        case  1: return 1.60f;
        case  0: return 1.00f;
        case -1: return 0.50f;
        case -2: return 0.30f;
        case -3: return 0.15f;
        default: return 1.00f;
    }
}

ga::Quat NormalizeQuat(ga::Quat q) {
    if (!IsFiniteQuat(q)) {
        return ga::Quat{0.0f, 0.0f, 0.0f, 1.0f};
    }
    const float lenSq = q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w;
    if (lenSq < 1e-8f) {
        return ga::Quat{0.0f, 0.0f, 0.0f, 1.0f};
    }
    const float invLen = 1.0f / std::sqrt(lenSq);
    return ga::Quat{q.x * invLen, q.y * invLen, q.z * invLen, q.w * invLen};
}

// Matches Spore GA's QuatToMat3 at 0x0059c190 (column-major storage inside cSPTransform::mRotation):
//   r00=m[0] r10=m[1] r20=m[2]
//   r01=m[3] r11=m[4] r21=m[5]
//   r02=m[6] r12=m[7] r22=m[8]
ga::Quat Mat3ToQuat(const float m[9]) {
    for (int i = 0; i < 9; ++i) {
        if (!IsFiniteFloat(m[i])) {
            return ga::Quat{0.0f, 0.0f, 0.0f, 1.0f};
        }
    }
    const float r00 = m[0], r10 = m[1], r20 = m[2];
    const float r01 = m[3], r11 = m[4], r21 = m[5];
    const float r02 = m[6], r12 = m[7], r22 = m[8];

    ga::Quat q{};
    const float trace = r00 + r11 + r22;
    if (trace > 0.0f) {
        const float s = std::sqrt(trace + 1.0f) * 2.0f;
        q.w = 0.25f * s;
        q.x = (r21 - r12) / s;
        q.y = (r02 - r20) / s;
        q.z = (r10 - r01) / s;
    } else if (r00 > r11 && r00 > r22) {
        const float s = std::sqrt(1.0f + r00 - r11 - r22) * 2.0f;
        q.w = (r21 - r12) / s;
        q.x = 0.25f * s;
        q.y = (r01 + r10) / s;
        q.z = (r02 + r20) / s;
    } else if (r11 > r22) {
        const float s = std::sqrt(1.0f + r11 - r00 - r22) * 2.0f;
        q.w = (r02 - r20) / s;
        q.x = (r01 + r10) / s;
        q.y = 0.25f * s;
        q.z = (r12 + r21) / s;
    } else {
        const float s = std::sqrt(1.0f + r22 - r00 - r11) * 2.0f;
        q.w = (r10 - r01) / s;
        q.x = (r02 + r20) / s;
        q.y = (r12 + r21) / s;
        q.z = 0.25f * s;
    }
    return NormalizeQuat(q);
}

ga::Quat NlerpQuat(ga::Quat a, ga::Quat b, float t) {
    const float dot = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
    if (dot < 0.0f) {
        b.x = -b.x; b.y = -b.y; b.z = -b.z; b.w = -b.w;
    }
    ga::Quat r{
        a.x + (b.x - a.x) * t,
        a.y + (b.y - a.y) * t,
        a.z + (b.z - a.z) * t,
        a.w + (b.w - a.w) * t
    };
    return NormalizeQuat(r);
}

float DistSq(const ga::Vec3& a, const ga::Vec3& b) {
    const float dx = a.x - b.x;
    const float dy = a.y - b.y;
    const float dz = a.z - b.z;
    return dx * dx + dy * dy + dz * dz;
}

void SyncCellVerletVelocities(ga::cCellGame* cg, const ga::cSPCell* cell, const ga::Vec3& vel) {
    if (!cg || !cg->mpFluidGrid || !cell || cell->mNumNodes <= 0) return;

    auto* gridBase = static_cast<uint8_t*>(cg->mpFluidGrid);
    const int32_t count = (std::min)(cell->mNumNodes, 64);
    for (int32_t i = 0; i < count; ++i) {
        const int32_t idx = cell->mNodeIndices[i];
        if (idx < 0 || idx >= ga::fluid_grid::kMaxParticles) continue;

        const size_t strideOff = static_cast<size_t>(idx) * sizeof(ga::Vec3);
        auto* pVel   = reinterpret_cast<ga::Vec3*>(gridBase + ga::fluid_grid::kVelOffset + strideOff);
        auto* pAccel = reinterpret_cast<ga::Vec3*>(gridBase + ga::fluid_grid::kAccelOffset + strideOff);
        auto* pDisp  = reinterpret_cast<ga::Vec3*>(gridBase + ga::fluid_grid::kDispOffset + strideOff);

        *pVel = vel;
        *pAccel = ga::Vec3{0.0f, 0.0f, 0.0f};
        *pDisp = ga::Vec3{0.0f, 0.0f, 0.0f};
    }
}

bool IsCellPoolValid(const ga::cSPObjectPool& pool) {
    const auto raw = reinterpret_cast<uintptr_t>(pool.mpData);
    return raw != 0 && raw != 0xbaadu && pool.mStride == static_cast<int32_t>(sizeof(ga::cSPCell));
}

ga::cSPCell* IndexCellPool(const ga::cSPObjectPool& pool, int32_t idx) {
    auto* base = static_cast<uint8_t*>(pool.mpData);
    return reinterpret_cast<ga::cSPCell*>(
        base + static_cast<size_t>(idx) * static_cast<size_t>(pool.mStride));
}

void DespawnProxy(ga::cCellGame* cg, RemotePlayer& rp) {
    if (rp.localCellId != 0) {
        if (cg && GetCellSafe(cg, rp.localCellId)) {
            auto fnKill = reinterpret_cast<ga::Fn_CellKillCleanup>(RebaseGameAddr(ga::addr::CellKillCleanup));
            fnKill(rp.localCellId, 0, 0.0f, 0);
            LogMsg("[Sync] Despawned remote player #%u proxy cell=0x%08x", rp.playerId, rp.localCellId);
        }
        rp.localCellId = 0;
        rp.checkedModel = false;
        rp.renderInit = false;
    }
}

void DespawnWorldProxy(ga::cCellGame* cg, RemoteWorldEntity& ent) {
    if (ent.localCellId != 0) {
        g_worldLocalToNet.erase(ent.localCellId);
        if (cg && GetCellSafe(cg, ent.localCellId)) {
            auto fnKill = reinterpret_cast<ga::Fn_CellKillCleanup>(RebaseGameAddr(ga::addr::CellKillCleanup));
            fnKill(ent.localCellId, 0, 0.0f, 0);
        }
        ent.localCellId = 0;
        ent.renderInit = false;
    }
}

void ClearAllWorldProxies(ga::cCellGame* cg) {
    for (auto& [netId, ent] : g_worldEntities) {
        DespawnWorldProxy(cg, ent);
    }
    g_worldEntities.clear();
    g_worldLocalToNet.clear();
    g_consumedWorldNetIds.clear();
    g_hasWorldSnapshot = false;
    g_lastRecvWorldSeq = 0;
}

void TeleportLocalAvatarTo(ga::cCellGame* cg, ga::cSPCell* avatar, const ga::Vec3& targetCanonicalPos, int32_t deltaTier, float relScale) {
    if (!cg || !avatar || !IsFiniteVec3(targetCanonicalPos) ||
        !IsFiniteVec3(avatar->mTransform.mTranslation)) {
        return;
    }
    if (std::abs(deltaTier) > kMaxVisibleTierDelta) return;

    const float localExtent = SafeExtentHalf(cg);
    const ga::Vec3 dstLocal = CanonicalToLocalPos(targetCanonicalPos, localExtent);
    const float safeOffset = (std::max)(3.5f, 3.0f + 2.5f * relScale);

    ga::Vec3 newPos{};
    if (dstLocal.x >= -150.0f && dstLocal.x <= 350.0f &&
        dstLocal.y >= -150.0f && dstLocal.y <= 350.0f) {
        // Normal case: physically teleport local avatar next to the target without moving the target.
        newPos = ga::Vec3{dstLocal.x + safeOffset, dstLocal.y, dstLocal.z};
    } else {
        // Extreme out-of-bounds fallback: center at Spore's playable center (100, 100) and re-anchor canonical origin.
        const ga::Vec3 centerLocal{100.0f, 100.0f, 0.0f};
        g_canonicalOrigin.x = targetCanonicalPos.x - centerLocal.x * localExtent;
        g_canonicalOrigin.y = targetCanonicalPos.y - centerLocal.y * localExtent;
        g_canonicalOrigin.z = targetCanonicalPos.z - centerLocal.z * localExtent;
        newPos = ga::Vec3{centerLocal.x + safeOffset, centerLocal.y, centerLocal.z};
        for (auto& [pid, rp] : g_simPlayers) {
            rp.renderInit = false;
        }
        for (auto& [nid, ent] : g_worldEntities) {
            ent.renderInit = false;
        }
    }

    avatar->mPrevPosition = newPos;
    avatar->mDestination = newPos;
    avatar->mVelocity = ga::Vec3{0.0f, 0.0f, 0.0f};

    auto fnSetPos = reinterpret_cast<ga::Fn_SetCellPosition>(RebaseGameAddr(ga::addr::SetCellPosition));
    fnSetPos(avatar, &newPos);
    SyncCellVerletVelocities(cg, avatar, ga::Vec3{0.0f, 0.0f, 0.0f});

    // Snap both gCellPosition and gspCellUI's internal camera vectors (+0x48/+0x54/+0x60/+0x6c) to prevent any camera offset.
    auto* cellPos = reinterpret_cast<ga::Vec3*>(RebaseGameAddr(ga::addr::gCellPosition));
    if (cellPos) {
        *cellPos = newPos;
    }
    auto** ppCellUI = reinterpret_cast<uint8_t**>(RebaseGameAddr(ga::addr::gspCellUI));
    if (ppCellUI && *ppCellUI) {
        uint8_t* ui = *ppCellUI;
        *reinterpret_cast<ga::Vec3*>(ui + 0x48) = newPos;  // mCameraPos
        *reinterpret_cast<ga::Vec3*>(ui + 0x54) = newPos;  // mCameraTarget
        *reinterpret_cast<ga::Vec3*>(ui + 0x60) = newPos;  // mCameraPrev
        *reinterpret_cast<ga::Vec3*>(ui + 0x6c) = ga::Vec3{0.0f, 0.0f, 0.0f};  // mCameraOffset
    }
    g_sendAccum = 1.0f;  // Immediately transmit updated local position.

    LogMsg("[Sync] Teleported local avatar (dTier=%d, offset=%.1f) to (%.2f, %.2f, %.2f)",
           deltaTier, safeOffset, newPos.x, newPos.y, newPos.z);
}

bool IsWorldAuthority(const net::NetStatusSnapshot& s) {
    if (!s.connected) return false;
    if (s.role == net::NetRole::Host) return true;
    return s.isDedicatedServer && s.localPlayerId != 0 && s.localPlayerId == s.worldAuthorityPlayerId;
}

bool ReadActivePlanetInfoPOD(uint32_t* outKey, wchar_t* outName, size_t cap) {
    *outKey = 0;
    if (cap > 0) outName[0] = L'\0';

    __try {
        auto** ppSpd = reinterpret_cast<uint8_t**>(RebaseGameAddr(ga::addr::gSpacePlayerData));
        uint8_t* planet = nullptr;
        if (ppSpd && reinterpret_cast<uintptr_t>(*ppSpd) > 0x10000u) {
            planet = *reinterpret_cast<uint8_t**>(*ppSpd + ga::planet::kSpacePlayerActivePlanetOffset);
        }

        uint8_t* record = nullptr;
        if (reinterpret_cast<uintptr_t>(planet) > 0x10000u) {
            record = *reinterpret_cast<uint8_t**>(planet + ga::planet::kPlanetToRecordOffset);
        }

        if (reinterpret_cast<uintptr_t>(record) <= 0x10000u) {
            auto** ppStarMgr = reinterpret_cast<uint8_t**>(RebaseGameAddr(ga::addr::gStarManager));
            if (ppStarMgr && reinterpret_cast<uintptr_t>(*ppStarMgr) > 0x10000u) {
                // cStarManager::mPlanets eastl::vector (+0x50..+0x58 -> [mpBegin, mpEnd))
                auto** vecBegin = *reinterpret_cast<uint8_t***>(*ppStarMgr + 0x50);
                auto** vecEnd = *reinterpret_cast<uint8_t***>(*ppStarMgr + 0x54);
                if (reinterpret_cast<uintptr_t>(vecBegin) > 0x10000u && vecEnd > vecBegin) {
                    uint8_t* firstPlanet = vecBegin[0];
                    if (reinterpret_cast<uintptr_t>(firstPlanet) > 0x10000u) {
                        record = *reinterpret_cast<uint8_t**>(firstPlanet + ga::planet::kPlanetToRecordOffset);
                    }
                }
            }
        }

        if (reinterpret_cast<uintptr_t>(record) <= 0x10000u) {
            return false;
        }

        *outKey = *reinterpret_cast<const uint32_t*>(record + ga::planet::kPlanetRecordKeyOffset);
        const wchar_t* nameBegin = *reinterpret_cast<const wchar_t* const*>(
            record + ga::planet::kPlanetRecordNameBeginOffset);
        const wchar_t* nameEnd = *reinterpret_cast<const wchar_t* const*>(
            record + ga::planet::kPlanetRecordNameEndOffset);
        if (reinterpret_cast<uintptr_t>(nameBegin) > 0x10000u && nameEnd > nameBegin && cap > 1) {
            size_t len = static_cast<size_t>(nameEnd - nameBegin);
            if (len >= cap) len = cap - 1;
            std::memcpy(outName, nameBegin, len * sizeof(wchar_t));
            outName[len] = L'\0';
        }
        return (*outKey != 0) || (outName[0] != L'\0');
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *outKey = 0;
        if (cap > 0) outName[0] = L'\0';
        return false;
    }
}

std::string WideToUtf8(const wchar_t* w) {
    if (!w || w[0] == L'\0') return std::string();
    const int needed = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (needed <= 1) return std::string();
    std::string out(static_cast<size_t>(needed - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, out.data(), needed, nullptr, nullptr);
    return out;
}

void ParseServerEndpointEnv(std::string& outHost, uint16_t& outPort) {
    outHost = "127.0.0.1";
    outPort = net::kDefaultPort;
    char buf[128] = {};
    DWORD len = GetEnvironmentVariableA("SPORE_MP_SERVER_ADDR", buf, sizeof(buf));
    if (len == 0 || len >= sizeof(buf)) return;
    std::string s(buf, len);
    const size_t colon = s.rfind(':');
    if (colon != std::string::npos) {
        std::string h = s.substr(0, colon);
        if (!h.empty()) outHost = h;
        const int p = std::atoi(s.substr(colon + 1).c_str());
        if (p >= 1024 && p <= 65535) {
            outPort = static_cast<uint16_t>(p);
        }
    } else if (!s.empty()) {
        outHost = s;
    }
}

bool ShouldLocalNpcsIgnoreRemotePlayer(uint32_t playerId, const ga::cCellGame* cg) {
    const auto netSnap = net::GetNetManager().GetStatusSnapshot();
    if (!netSnap.connected) return false;
    if (!IsWorldAuthority(netSnap)) return true;
    if (!g_worldSyncEnabled.load(std::memory_order_relaxed)) return true;
    auto it = g_simPlayers.find(playerId);
    if (it == g_simPlayers.end()) return true;
    const RemotePlayer& rp = it->second;
    if (!rp.inCellStage || rp.inEditor || rp.targetDead != 0) return true;
    if (!cg) return true;
    return LevelPointsToTier(rp.targetLevelPoints) != LevelPointsToTier(GetLocalLevelPoints(cg));
}

void PublishSyncSnapshot(uint32_t nowMs) {
    const bool inStage = IsInCellStage();
    const ga::cCellGame* cg = inStage ? GetCellGame() : nullptr;
    const float localExtent = SafeExtentHalf(cg);
    const auto netSnap = net::GetNetManager().GetStatusSnapshot();

    SyncSnapshot snap;
    snap.autoTeleportToHost = g_autoTeleportToHost.load(std::memory_order_relaxed);
    snap.pvpEnabled = g_pvpEnabled.load(std::memory_order_relaxed);
    snap.worldSyncEnabled = g_worldSyncEnabled.load(std::memory_order_relaxed);
    snap.autoConnectEnabled = g_autoConnectEnabled.load(std::memory_order_relaxed);
    snap.autoRoomByPlanet = g_autoRoomByPlanet.load(std::memory_order_relaxed);
    snap.isWorldAuthority = IsWorldAuthority(netSnap);
    snap.localLevelPoints = g_lastLocalLevelPoints;
    snap.localLevelTier = LevelPointsToTier(g_lastLocalLevelPoints);
    snap.worldHostLevelTier = (g_lastRecvWorldLevelPoints >= 0) ? LevelPointsToTier(g_lastRecvWorldLevelPoints) : -1;
    snap.worldTierMatched = g_worldTierMatched;
    snap.detectedPlanetKey = g_detectedPlanetKey;
    snap.detectedPlanetName = g_detectedPlanetName;
    snap.detectedRoomId = g_detectedRoomId;
    snap.worldSyncedCount = static_cast<uint32_t>(g_worldLocalToNet.size());
    snap.statesSent = g_statesSent.load(std::memory_order_relaxed);
    snap.statesRecv = g_statesRecv.load(std::memory_order_relaxed);
    snap.pvpHitsSent = g_pvpHitsSent.load(std::memory_order_relaxed);
    snap.pvpHitsRecv = g_pvpHitsRecv.load(std::memory_order_relaxed);
    snap.assetsSent = g_assetsSent.load(std::memory_order_relaxed);
    snap.assetsRecv = g_assetsRecv.load(std::memory_order_relaxed);
    snap.assetsInstalled = g_assetsInstalled.load(std::memory_order_relaxed);
    snap.worldSnapshotsSent = g_worldSnapshotsSent.load(std::memory_order_relaxed);
    snap.worldSnapshotsRecv = g_worldSnapshotsRecv.load(std::memory_order_relaxed);
    snap.worldInteracts = g_worldInteracts.load(std::memory_order_relaxed);
    snap.autoSaveEnabled = g_autoSaveEnabled.load(std::memory_order_relaxed);
    snap.autoSaveIntervalSec = g_autoSaveIntervalSec.load(std::memory_order_relaxed);
    snap.autoSaveCount = g_autoSaveCount.load(std::memory_order_relaxed);
    snap.lastAutoSaveOk = g_lastAutoSaveOk.load(std::memory_order_relaxed);
    const uint32_t lastComp = g_lastAutoSaveCompletedMs.load(std::memory_order_relaxed);
    snap.msSinceLastAutoSave = (lastComp > 0) ? (nowMs - lastComp) : 0xFFFFFFFFu;
    if (snap.autoSaveEnabled && snap.autoSaveIntervalSec > 0 && inStage && g_lastAutoSaveAttemptMs > 0) {
        const uint32_t intervalMs = static_cast<uint32_t>(snap.autoSaveIntervalSec) * 1000u;
        const uint32_t elapsed = nowMs - g_lastAutoSaveAttemptMs;
        snap.msUntilNextAutoSave = (elapsed < intervalMs) ? (intervalMs - elapsed) : 0u;
    } else {
        snap.msUntilNextAutoSave = 0;
    }
    {
        std::lock_guard<std::mutex> stLock(g_autoSaveStatusMutex);
        snap.lastAutoSaveStatus = g_lastAutoSaveStatus;
    }
    snap.localGalaxyHash = g_localGalaxyHash.load(std::memory_order_relaxed);
    snap.localGalaxyPlanetCount = g_localGalaxyPlanetCount.load(std::memory_order_relaxed);

    snap.players.reserve(g_simPlayers.size());
    for (const auto& [pid, rp] : g_simPlayers) {
        if (rp.localCellId != 0) {
            ++snap.remoteSpawnedCount;
        }
        RemotePlayerSummary s;
        s.playerId = pid;
        s.localCellId = rp.localCellId;
        s.inCellStage = rp.inCellStage && !rp.markedForDespawn;
        s.inEditor = rp.inEditor;
        s.waitingAsset = rp.waitingAsset;
        s.dead = (rp.targetDead != 0);
        s.pos = inStage ? CanonicalToLocalPos(rp.targetCanonicalPos, localExtent) : rp.targetCanonicalPos;
        s.hp = rp.targetHp;
        s.levelPoints = rp.targetLevelPoints;
        s.levelTier = LevelPointsToTier(rp.targetLevelPoints);
        s.tierDelta = s.levelTier - snap.localLevelTier;
        s.outOfLevelRange = (std::abs(s.tierDelta) > kMaxVisibleTierDelta);
        s.ageMs = rp.hasState ? (nowMs - rp.lastRecvMs) : 0;
        snap.players.push_back(s);
    }
    std::sort(snap.players.begin(), snap.players.end(),
              [](const RemotePlayerSummary& a, const RemotePlayerSummary& b) {
                  return a.playerId < b.playerId;
              });

    std::lock_guard<std::mutex> lock(g_snapMutex);
    g_cachedSnap = std::move(snap);
}

}  // namespace

void OnSimUpdate(float realDt, float simDt, ga::Fn_CellDamageOrInteract origDamageFn) {
    EnsureAutoSaveConfigLoaded();
    TickBackgroundNetwork();
    const uint32_t nowMs = GetTickCount();

    auto netSnap = net::GetNetManager().GetStatusSnapshot();
    const uint64_t sessionGen = net::GetNetManager().GetSessionGeneration();
    const uint64_t roomGen = net::GetNetManager().GetRoomGeneration();
    const bool inStage = IsInCellStage();
    ga::cCellGame* cg = inStage ? GetCellGame() : nullptr;

    if (!netSnap.connected || g_lastSessionGen != sessionGen || g_lastRoomGen != roomGen) {
        if (!g_simPlayers.empty()) {
            for (auto& [pid, rp] : g_simPlayers) {
                DespawnProxy(cg, rp);
            }
            g_simPlayers.clear();
        }
        ClearAllWorldProxies(cg);
        g_pendingDamages.clear();
        g_pendingTeleportPlayerId.store(0, std::memory_order_relaxed);
        g_sendAccum = 0.0f;
        g_localSeq = 0;
        g_worldSeq = 0;
        g_worldSendAccum = 0.0f;
        g_lastLocalLevelPoints = 0;
        g_lastRecvWorldLevelPoints = -1;
        g_worldTierMatched = false;
        g_wasWorldAuthority = false;
        g_pvpDamageFracAccum = 0.0f;
        g_didAutoTeleport = false;
        if (!netSnap.connected || g_lastSessionGen != sessionGen) {
            g_wasInCellStage = false;
            g_lastDead = 0;
            g_canonicalOrigin = ga::Vec3{0.0f, 0.0f, 0.0f};
            g_hasSavedEditorCanonicalPos = false;
            g_restoreCanonicalAfterLevelLoad = false;
            g_savedEditorCanonicalPos = ga::Vec3{0.0f, 0.0f, 0.0f};
            g_lastSentRoomId.clear();
        }
        g_lastSessionGen = sessionGen;
        g_lastRoomGen = roomGen;
    }

    // Active planet detection & Planet-as-World room binding
    if (inStage) {
        g_lastLobbyReturnAttemptMs = 0;
    }
    if (inStage && (g_lastRoomCheckMs == 0 || (nowMs - g_lastRoomCheckMs) >= 500u)) {
        g_lastRoomCheckMs = nowMs;
        uint32_t pKey = 0;
        wchar_t wName[96] = {};
        if (ReadActivePlanetInfoPOD(&pKey, wName, 96)) {
            std::string utfName = WideToUtf8(wName);
            const uint32_t cleanStarKey = (pKey & 0x00FFFFFFu);
            std::string candidate;
            if (cleanStarKey != 0) {
                candidate = net::MakeCanonicalStarRoomId(cleanStarKey);
                if (utfName.empty()) {
                    utfName = candidate;
                }
            } else if (!utfName.empty()) {
                candidate = net::NormalizeRoomId(utfName);
            }
            if (!candidate.empty()) {
                g_detectedPlanetKey = cleanStarKey;
                g_detectedPlanetName = utfName;
                g_detectedRoomId = candidate;
            }
        }
    }

    if (netSnap.connected && netSnap.isDedicatedServer) {
        std::string manualRoom, manualPlanet;
        bool hasManual = false;
        {
            std::lock_guard<std::mutex> lock(g_manualRoomMutex);
            if (g_hasPendingManualRoom) {
                manualRoom = g_pendingManualRoomId;
                manualPlanet = g_pendingManualPlanetName;
                g_hasPendingManualRoom = false;
                hasManual = true;
            }
        }
        if (hasManual) {
            const std::string norm = net::NormalizeRoomId(manualRoom);
            if (net::GetNetManager().JoinRoom(norm, manualPlanet.empty() ? norm : manualPlanet, g_detectedPlanetKey)) {
                g_lastSentRoomId = norm;
            }
        } else if (g_autoRoomByPlanet.load(std::memory_order_relaxed) && inStage &&
                   !g_detectedRoomId.empty() && g_detectedRoomId != g_lastSentRoomId) {
            const std::string pName = g_detectedPlanetName.empty() ? g_detectedRoomId : g_detectedPlanetName;
            if (net::GetNetManager().JoinRoom(g_detectedRoomId, pName, g_detectedPlanetKey)) {
                g_lastSentRoomId = g_detectedRoomId;
            }
        }
    }

    const bool worldAuthority = IsWorldAuthority(netSnap);
    if (worldAuthority && !g_wasWorldAuthority) {
        ClearAllWorldProxies(cg);
        g_worldTierMatched = true;
        LogMsg("[Sync] Promoted to World Authority for room '%s'", netSnap.currentRoomId.c_str());
    } else if (!worldAuthority && g_wasWorldAuthority) {
        g_hasWorldSnapshot = false;
        g_lastRecvWorldSeq = 0;
        g_lastRecvWorldLevelPoints = -1;
        g_worldTierMatched = false;
    }
    g_wasWorldAuthority = worldAuthority;

    const bool worldSyncOn = g_worldSyncEnabled.load(std::memory_order_relaxed);
    if (!worldSyncOn && (!g_worldEntities.empty() || g_hasWorldSnapshot)) {
        ClearAllWorldProxies(cg);
    }

    std::vector<net::PktCellState> states;
    std::vector<net::PktCellDespawn> despawns;
    std::vector<net::PktCellDamage> damages;
    std::vector<net::PktCellDeath> deaths;
    net::GetNetManager().DrainIncomingCellEvents(states, despawns, damages, deaths);

    std::vector<net::PktCellAssetRequest> assetReqs;
    std::vector<net::NetManager::IncomingCellAsset> incomingAssets;
    net::GetNetManager().DrainIncomingAssetEvents(assetReqs, incomingAssets);

    std::vector<net::NetManager::IncomingWorldSnapshot> worldSnaps;
    std::vector<net::PktWorldDespawn> worldDespawns;
    std::vector<net::PktWorldInteract> worldInteracts;
    net::GetNetManager().DrainIncomingWorldEvents(worldSnaps, worldDespawns, worldInteracts);

    for (const auto& req : assetReqs) {
        const ga::ResourceKey k{req.instanceID, req.typeID, req.groupID};
        std::vector<uint8_t> bytes;
        if (assets::ReadResourceBytes(k, bytes)) {
            if (net::GetNetManager().SendCellAssetData(req.requesterId, k.instanceID, k.typeID, k.groupID,
                                                       bytes.data(), static_cast<uint32_t>(bytes.size()))) {
                g_assetsSent.fetch_add(1, std::memory_order_relaxed);
                LogMsg("[Assets] Sent %zu bytes for key=(0x%08x, 0x%08x, 0x%08x) to P#%u",
                       bytes.size(), k.instanceID, k.typeID, k.groupID, req.requesterId);
            }
        } else {
            LogMsg("[Assets] Requested key=(0x%08x, 0x%08x, 0x%08x) not found locally for P#%u",
                   k.instanceID, k.typeID, k.groupID, req.requesterId);
        }
    }

    for (const auto& asset : incomingAssets) {
        g_assetsRecv.fetch_add(1, std::memory_order_relaxed);
        const ga::ResourceKey k{asset.instanceID, asset.typeID, asset.groupID};
        if (assets::InstallRemoteResource(k, asset.bytes.data(), static_cast<uint32_t>(asset.bytes.size()))) {
            g_assetsInstalled.fetch_add(1, std::memory_order_relaxed);
            for (auto& [pid, rp] : g_simPlayers) {
                if (KeyEqual(rp.targetCreatureKey, k) || KeyEqual(rp.failedCreatureKey, k) ||
                    KeyEqual(rp.requestedKey, k)) {
                    rp.useFallbackCreature = false;
                    rp.failedCreatureKey = {};
                    rp.waitingAsset = false;
                    rp.assetRequested = false;
                    if (rp.localCellId != 0 && !KeyEqual(rp.spawnedCreatureKey, k)) {
                        LogMsg("[Assets] Reloading P#%u proxy with newly installed creatureKey=0x%08x:0x%08x:0x%08x",
                               pid, k.instanceID, k.typeID, k.groupID);
                        DespawnProxy(cg, rp);
                    }
                }
            }
        }
    }

    for (const auto& st : states) {
        if (st.playerId == 0 || st.playerId == netSnap.localPlayerId) continue;
        const ga::Vec3 p{st.pos[0], st.pos[1], st.pos[2]};
        const ga::Vec3 v{st.vel[0], st.vel[1], st.vel[2]};
        const ga::Quat q = NormalizeQuat(ga::Quat{st.quat[0], st.quat[1], st.quat[2], st.quat[3]});
        if (!IsFiniteVec3(p) || !IsFiniteVec3(v)) continue;

        auto& rp = g_simPlayers[st.playerId];
        rp.playerId = st.playerId;
        if (rp.hasState && st.seq <= rp.lastSeq && (rp.lastSeq - st.seq) <= 60u) {
            continue;
        }
        rp.lastSeq = st.seq;
        rp.hasState = true;
        rp.inCellStage = (st.inCellStage != 0);
        if (rp.inCellStage) {
            rp.inEditor = false;
        }
        rp.markedForDespawn = false;
        rp.lastRecvMs = nowMs;

        const ga::ResourceKey newKey{st.creatureInstanceID, st.creatureTypeID, st.creatureGroupID};
        if (!KeyEqual(newKey, rp.targetCreatureKey)) {
            rp.assetRequested = false;
            rp.assetReqMs = 0;
            rp.waitingAsset = false;
        }
        if (rp.localCellId != 0 && !KeyEqual(newKey, rp.targetCreatureKey)) {
            if (!rp.useFallbackCreature || !KeyEqual(newKey, rp.failedCreatureKey)) {
                rp.useFallbackCreature = false;
                DespawnProxy(cg, rp);
            }
        }
        rp.targetCreatureKey = newKey;
        rp.targetCanonicalPos = p;
        rp.targetCanonicalVel = v;
        rp.targetQuat = q;
        rp.targetScale = (IsFiniteFloat(st.scale) && st.scale > 0.05f && st.scale < 20.0f) ? st.scale : 1.0f;
        rp.targetElevation = IsFiniteFloat(st.elevation) ? st.elevation : 0.0f;
        rp.targetExtentHalf = (IsFiniteFloat(st.extentHalf) && st.extentHalf > 0.01f) ? st.extentHalf : 1.0f;
        rp.targetHp = st.hp;
        rp.targetAnimState = st.animState;
        rp.targetSourceLevel = st.sourceLevel;
        rp.targetLevelPoints = st.levelPoints;
        rp.targetDead = st.dead;
        rp.targetDying = st.dying;
        g_statesRecv.fetch_add(1, std::memory_order_relaxed);
    }

    for (const auto& dp : despawns) {
        auto it = g_simPlayers.find(dp.playerId);
        if (it != g_simPlayers.end()) {
            it->second.markedForDespawn = true;
            it->second.inCellStage = false;
            it->second.inEditor = (dp.reason == 2);
            if (dp.reason == 2) {
                LogMsg("[Sync] P#%u entered Cell Editor", dp.playerId);
            }
            DespawnProxy(cg, it->second);
        }
    }

    for (const auto& d : deaths) {
        auto it = g_simPlayers.find(d.playerId);
        if (it != g_simPlayers.end()) {
            it->second.targetDead = 1;
            it->second.targetHp = 0;
        }
    }

    if (!damages.empty()) {
        g_pendingDamages.insert(g_pendingDamages.end(), damages.begin(), damages.end());
    }

    if (inStage && cg) {
        const int32_t localPts = GetLocalLevelPoints(cg);
        const int32_t localTier = LevelPointsToTier(localPts);
        const float localExtent = SafeExtentHalf(cg);
        g_lastLocalLevelPoints = localPts;

        ga::cSPCell* avatar = GetCellSafe(cg, cg->mAvatarCellIndex);
        if (avatar) {
            const bool localInCutscene = IsLocalAvatarInCutscene(cg, avatar);

            if (!localInCutscene && g_restoreCanonicalAfterLevelLoad && g_hasSavedEditorCanonicalPos &&
                IsFiniteVec3(avatar->mTransform.mTranslation)) {
                g_canonicalOrigin.x = g_savedEditorCanonicalPos.x - avatar->mTransform.mTranslation.x * localExtent;
                g_canonicalOrigin.y = g_savedEditorCanonicalPos.y - avatar->mTransform.mTranslation.y * localExtent;
                g_canonicalOrigin.z = g_savedEditorCanonicalPos.z - avatar->mTransform.mTranslation.z * localExtent;
                for (auto& [pid, rp] : g_simPlayers) {
                    rp.renderInit = false;
                }
                for (auto& [nid, ent] : g_worldEntities) {
                    ent.renderInit = false;
                }
                g_hasSavedEditorCanonicalPos = false;
                g_restoreCanonicalAfterLevelLoad = false;
            }

            if (avatar->mCreatureKey.instanceID != 0 &&
                avatar->mCreatureKey.instanceID != g_loggedLocalCreatureInst) {
                g_loggedLocalCreatureInst = avatar->mCreatureKey.instanceID;
                LogMsg("[Sync] Local avatar creatureKey=0x%08x:0x%08x:0x%08x def=0x%08x",
                       avatar->mCreatureKey.instanceID,
                       avatar->mCreatureKey.typeID,
                       avatar->mCreatureKey.groupID,
                       avatar->mDefId);
            }

            if (!localInCutscene) {
                const uint32_t tpTarget = g_pendingTeleportPlayerId.exchange(0, std::memory_order_relaxed);
                if (tpTarget != 0) {
                    auto it = g_simPlayers.find(tpTarget);
                    if (it != g_simPlayers.end() && it->second.hasState && it->second.inCellStage) {
                        const int32_t deltaTier = LevelPointsToTier(it->second.targetLevelPoints) - localTier;
                        if (std::abs(deltaTier) <= kMaxVisibleTierDelta) {
                            const float relScale = ComputeRelativeScaleFromExtent(it->second.targetExtentHalf, localExtent);
                            TeleportLocalAvatarTo(cg, avatar, it->second.targetCanonicalPos, deltaTier, relScale);
                        } else {
                            LogMsg("[Sync] Teleport blocked: P#%u is out of +/-3 level range (dTier=%d)",
                                   tpTarget, deltaTier);
                        }
                    }
                }

                if (netSnap.connected && !worldAuthority &&
                    netSnap.worldAuthorityPlayerId != 0 &&
                    netSnap.worldAuthorityPlayerId != netSnap.localPlayerId &&
                    !g_didAutoTeleport && g_autoTeleportToHost.load(std::memory_order_relaxed)) {
                    auto authIt = g_simPlayers.find(netSnap.worldAuthorityPlayerId);
                    if (authIt != g_simPlayers.end() && authIt->second.hasState &&
                        authIt->second.inCellStage && !authIt->second.targetDead) {
                        const int32_t hostDelta = LevelPointsToTier(authIt->second.targetLevelPoints) - localTier;
                        const ga::Vec3 localCanon = LocalToCanonicalPos(avatar->mTransform.mTranslation, localExtent);
                        const float autoTpThresh = 15.0f * localExtent;
                        if (std::abs(hostDelta) <= kMaxVisibleTierDelta &&
                            DistSq(localCanon, authIt->second.targetCanonicalPos) > autoTpThresh * autoTpThresh) {
                            const float relScale = ComputeRelativeScaleFromExtent(authIt->second.targetExtentHalf, localExtent);
                            TeleportLocalAvatarTo(cg, avatar, authIt->second.targetCanonicalPos, hostDelta, relScale);
                        }
                        g_didAutoTeleport = true;
                    }
                }
            }

            if (!g_pendingDamages.empty()) {
                if (g_pvpEnabled.load(std::memory_order_relaxed) &&
                    !avatar->mDead && !avatar->mDying && !avatar->mInvulnerable &&
                    !avatar->mNoDamage17c && !localInCutscene && cg->mPausedState == 0) {
                    for (const auto& dmg : g_pendingDamages) {
                        auto it = g_simPlayers.find(dmg.attackerPlayerId);
                        int32_t attackerPts = dmg.attackerLevelPoints;
                        if (attackerPts == 0 && it != g_simPlayers.end()) {
                            attackerPts = it->second.targetLevelPoints;
                        }
                        const int32_t attackerTier = LevelPointsToTier(attackerPts);
                        const float mult = ComputePvpDamageMultiplier(attackerTier, localTier);
                        if (mult <= 0.0f) {
                            continue;
                        }

                        g_pvpDamageFracAccum += static_cast<float>((std::max)(1, dmg.damage)) * mult;
                        const int32_t wholeDmg = static_cast<int32_t>(std::floor(g_pvpDamageFracAccum));
                        g_pvpDamageFracAccum -= static_cast<float>(wholeDmg);

                        ga::cSPCell* attackerCell = nullptr;
                        if (it != g_simPlayers.end() && it->second.localCellId != 0) {
                            attackerCell = GetCellSafe(cg, it->second.localCellId);
                        }
                        const int32_t hpBefore = avatar->mHP;
                        if (attackerCell && origDamageFn) {
                            ga::Vec3 dir{dmg.dir[0], dmg.dir[1], dmg.dir[2]};
                            t_applyingRemotePvP = true;
                            origDamageFn(avatar, attackerCell, &dir, dmg.interactType, dmg.param5,
                                         dmg.dt > 0.0f ? dmg.dt : 0.016f);
                            t_applyingRemotePvP = false;
                        }
                        if (wholeDmg <= 0) {
                            avatar->mHP = hpBefore;
                        } else {
                            avatar->mHP = (std::max)(0, hpBefore - wholeDmg);
                        }
                        g_pvpHitsRecv.fetch_add(1, std::memory_order_relaxed);
                        LogMsg("[PvP] Hit from P#%u raw=%d mult=%.2fx applied=%d (dTier=%d, HP: %d -> %d)",
                               dmg.attackerPlayerId, dmg.damage, mult, wholeDmg,
                               attackerTier - localTier, hpBefore, avatar->mHP);
                    }
                }
                g_pendingDamages.clear();
            }

            if (netSnap.connected) {
                if (localInCutscene) {
                    if (g_wasInCellStage) {
                        if (IsFiniteVec3(avatar->mTransform.mTranslation)) {
                            g_savedEditorCanonicalPos =
                                LocalToCanonicalPos(avatar->mTransform.mTranslation, localExtent);
                            g_hasSavedEditorCanonicalPos = true;
                        }
                        net::GetNetManager().SendCellDespawn(2);
                        LogMsg("[Sync] Local avatar entered cutscene/editor (anim=%d, fade=%u, freeze=%u, nodmg=%u); sent Editing status",
                               avatar->mAnimState,
                               static_cast<unsigned>(cg->mbCutsceneFade),
                               static_cast<unsigned>(cg->mbFreezePlayerCell),
                               static_cast<unsigned>(avatar->mNoDamage17c));
                        g_wasInCellStage = false;
                    }
                } else {
                    const float safeDt = (realDt > 0.0f && realDt < 0.25f) ? realDt : 0.016f;
                    g_sendAccum += safeDt;
                    const bool deadChanged = (avatar->mDead != g_lastDead);
                    if (!g_wasInCellStage || deadChanged || g_sendAccum >= 0.04f) {
                        g_sendAccum = 0.0f;
                        const ga::Quat q = Mat3ToQuat(avatar->mTransform.mRotation);
                        const ga::Vec3 canonPos = LocalToCanonicalPos(avatar->mTransform.mTranslation, localExtent);
                        const ga::Vec3 canonVel = LocalToCanonicalVel(avatar->mVelocity, localExtent);
                        net::PktCellState pkt{};
                        pkt.seq = ++g_localSeq;
                        pkt.creatureInstanceID = avatar->mCreatureKey.instanceID;
                        pkt.creatureTypeID = avatar->mCreatureKey.typeID;
                        pkt.creatureGroupID = avatar->mCreatureKey.groupID;
                        pkt.pos[0] = canonPos.x;
                        pkt.pos[1] = canonPos.y;
                        pkt.pos[2] = canonPos.z;
                        pkt.vel[0] = canonVel.x;
                        pkt.vel[1] = canonVel.y;
                        pkt.vel[2] = canonVel.z;
                        pkt.quat[0] = q.x;
                        pkt.quat[1] = q.y;
                        pkt.quat[2] = q.z;
                        pkt.quat[3] = q.w;
                        pkt.scale = avatar->mTransform.mScale;
                        pkt.elevation = avatar->mRelativeElevation;
                        pkt.extentHalf = localExtent;
                        pkt.hp = avatar->mHP;
                        pkt.animState = SanitizeRemoteAnimState(avatar->mAnimState);
                        pkt.sourceLevel = avatar->mSourceLevel;
                        pkt.levelPoints = localPts;
                        pkt.dead = avatar->mDead;
                        pkt.dying = avatar->mDying;
                        pkt.inCellStage = 1;
                        if (net::GetNetManager().SendCellState(pkt)) {
                            g_statesSent.fetch_add(1, std::memory_order_relaxed);
                        }
                    }
                    g_lastDead = avatar->mDead;
                }
            }
            if (!localInCutscene) {
                if (!g_wasInCellStage) {
                    g_stageEnteredMs = nowMs;
                    if (g_lastAutoSaveAttemptMs == 0) {
                        g_lastAutoSaveAttemptMs = nowMs;
                    }
                }
                g_wasInCellStage = true;
            }

            // Periodic & manual Cell Stage autosave on the main game thread
            {
                const bool manualReq = g_pendingManualSave.exchange(false, std::memory_order_relaxed);
                const bool autoOn = g_autoSaveEnabled.load(std::memory_order_relaxed);
                const int32_t intervalSec = g_autoSaveIntervalSec.load(std::memory_order_relaxed);
                const bool inCellMode = !IsInGalaxyMenu() &&
                                        (GetCurrentGameModePOD() == ga::game_mode::kCell);
                const bool safeAuto = inCellMode && !localInCutscene &&
                                      !avatar->mDead && !avatar->mDying && avatar->mHP > 0 &&
                                      cg->mPausedState == 0 && simDt > 0.0f &&
                                      (nowMs - g_stageEnteredMs) >= 10000u &&
                                      g_detectedPlanetKey != 0;
                const bool intervalElapsed =
                    autoOn && intervalSec > 0 &&
                    (nowMs - g_lastAutoSaveAttemptMs) >= static_cast<uint32_t>(intervalSec) * 1000u;

                if ((manualReq && inCellMode && !avatar->mDead) || (safeAuto && intervalElapsed)) {
                    g_lastAutoSaveAttemptMs = nowMs;
                    const bool saved = CallSporeSaveGamePOD();
                    g_lastAutoSaveCompletedMs.store(nowMs, std::memory_order_relaxed);
                    g_lastAutoSaveOk.store(saved, std::memory_order_relaxed);
                    if (saved) {
                        const uint32_t n = g_autoSaveCount.fetch_add(1, std::memory_order_relaxed) + 1;
                        {
                            std::lock_guard<std::mutex> stLock(g_autoSaveStatusMutex);
                            g_lastAutoSaveStatus = "OK (#" + std::to_string(n) + ")";
                        }
                        LogMsg("[AutoSave] Saved game (#%u, %s)", n, manualReq ? "manual" : "auto");
                    } else {
                        {
                            std::lock_guard<std::mutex> stLock(g_autoSaveStatusMutex);
                            g_lastAutoSaveStatus = "Skipped (CanSave=false)";
                        }
                        LogMsg("[AutoSave] SaveGame returned false (%s)", manualReq ? "manual" : "auto");
                    }
                }
            }
        }
    } else {
        g_pendingDamages.clear();
        if (g_wasInCellStage && netSnap.connected) {
            net::GetNetManager().SendCellDespawn(0);
        }
        g_wasInCellStage = false;
    }

    // World-Authority World Sync (food, interactive objects, NPC creatures)
    if (netSnap.connected && worldAuthority && worldSyncOn && inStage && cg) {
        ga::cSPCell* avatar = GetCellSafe(cg, cg->mAvatarCellIndex);

        if (!worldInteracts.empty()) {
            auto fnKill = reinterpret_cast<ga::Fn_CellKillCleanup>(RebaseGameAddr(ga::addr::CellKillCleanup));
            for (const auto& wi : worldInteracts) {
                ga::cSPCell* hostCell = GetCellSafe(cg, wi.entityNetId);
                if (!hostCell || hostCell->id == cg->mAvatarCellIndex ||
                    FindRemotePlayerByCellId(hostCell->id) != 0 || IsTestCell(hostCell->id)) {
                    continue;
                }
                if (wi.kind == 1) {  // Eat
                    fnKill(hostCell->id, 0, 0.0f, 0);
                    net::GetNetManager().SendWorldDespawn(wi.entityNetId, 1);
                    g_worldInteracts.fetch_add(1, std::memory_order_relaxed);
                } else if (wi.kind == 2 && !hostCell->mDead && !hostCell->mInvulnerable) {  // Damage
                    ga::cSPCell* attackerCell = nullptr;
                    auto it = g_simPlayers.find(wi.actorPlayerId);
                    if (it != g_simPlayers.end() && it->second.localCellId != 0) {
                        attackerCell = GetCellSafe(cg, it->second.localCellId);
                    }
                    const int32_t hpBefore = hostCell->mHP;
                    if (attackerCell && origDamageFn) {
                        ga::Vec3 dir{wi.dir[0], wi.dir[1], wi.dir[2]};
                        t_applyingRemotePvP = true;
                        origDamageFn(hostCell, attackerCell, &dir, wi.interactType, wi.param5,
                                     wi.dt > 0.0f ? wi.dt : 0.016f);
                        t_applyingRemotePvP = false;
                    }
                    if (hostCell->mHP >= hpBefore) {
                        const int32_t amount = (std::max)(1, wi.damage);
                        hostCell->mHP = (std::max)(0, hostCell->mHP - amount);
                    }
                    g_worldInteracts.fetch_add(1, std::memory_order_relaxed);
                }
            }
        }

        const float safeWorldDt = (realDt > 0.0f && realDt < 0.25f) ? realDt : 0.016f;
        g_worldSendAccum += safeWorldDt;
        if (avatar && !IsLocalAvatarInCutscene(cg, avatar) && g_worldSendAccum >= 0.066f) {
            g_worldSendAccum = 0.0f;

            const auto* avatarHandle =
                (avatar->mDefId > 0x10000u && (avatar->mDefId & 3u) == 0)
                    ? reinterpret_cast<const ga::cResourceHandle*>(avatar->mDefId)
                    : nullptr;

            if (avatarHandle && avatarHandle->pType && IsCellPoolValid(cg->mCells)) {
                const float hostExtent = SafeExtentHalf(cg);
                std::vector<ga::Vec3> refPts;
                refPts.push_back(avatar->mTransform.mTranslation);
                for (const auto& [pid, rp] : g_simPlayers) {
                    if (rp.hasState && rp.inCellStage && !rp.inEditor) {
                        refPts.push_back(CanonicalToLocalPos(rp.targetCanonicalPos, hostExtent));
                    }
                }

                struct Candidate {
                    float distSq;
                    int32_t idx;
                };
                std::vector<Candidate> cands;
                const int32_t capLimit = cg->mCells.mCapacity > 0 ? cg->mCells.mCapacity : 4096;
                const int32_t maxUsed = (std::min)(cg->mCells.mMaxUsed, (std::min)(capLimit, 4096));
                cands.reserve(256);

                for (int32_t idx = 0; idx < maxUsed; ++idx) {
                    const ga::cSPCell& c = *IndexCellPool(cg->mCells, idx);
                    if (c.id == 0 || static_cast<int32_t>(c.id & 0xffffu) != idx) continue;
                    if (c.mGroup != cg->mForegroundGroup || c.mDefId <= 0x10000u || (c.mDefId & 3u) != 0) continue;
                    if (c.mDead || c.mEaten) continue;
                    if (c.id == cg->mAvatarCellIndex || FindRemotePlayerByCellId(c.id) != 0 || IsTestCell(c.id)) {
                        continue;
                    }
                    if (!IsFiniteVec3(c.mTransform.mTranslation)) continue;

                    const auto* h = reinterpret_cast<const ga::cResourceHandle*>(c.mDefId);
                    if (h->id == 0 || h->pType != avatarHandle->pType) continue;

                    float bestD2 = DistSq(c.mTransform.mTranslation, refPts[0]);
                    for (size_t r = 1; r < refPts.size(); ++r) {
                        const float d2 = DistSq(c.mTransform.mTranslation, refPts[r]);
                        if (d2 < bestD2) bestD2 = d2;
                    }
                    cands.push_back(Candidate{bestD2, idx});
                }

                const size_t sendCount = (std::min)(
                    cands.size(), static_cast<size_t>(net::kMaxWorldEntitiesPerSnapshot));
                if (cands.size() > sendCount) {
                    std::partial_sort(cands.begin(), cands.begin() + static_cast<ptrdiff_t>(sendCount), cands.end(),
                                      [](const Candidate& a, const Candidate& b) { return a.distSq < b.distSq; });
                }

                std::vector<net::WorldEntityEntry> entries;
                entries.reserve(sendCount);
                for (size_t i = 0; i < sendCount; ++i) {
                    const ga::cSPCell& c = *IndexCellPool(cg->mCells, cands[i].idx);
                    const auto* h = reinterpret_cast<const ga::cResourceHandle*>(c.mDefId);
                    const ga::Quat q = Mat3ToQuat(c.mTransform.mRotation);
                    const ga::Vec3 canonPos = LocalToCanonicalPos(c.mTransform.mTranslation, hostExtent);
                    const ga::Vec3 canonVel = LocalToCanonicalVel(c.mVelocity, hostExtent);
                    const float safeLocalScale = (IsFiniteFloat(c.mTransform.mScale) &&
                                                  c.mTransform.mScale > 0.005f && c.mTransform.mScale < 30.0f)
                                                     ? c.mTransform.mScale
                                                     : 1.0f;
                    net::WorldEntityEntry e{};
                    e.netId = c.id;
                    e.defHash = h->id;
                    e.creatureInstanceID = c.mCreatureKey.instanceID;
                    e.creatureTypeID = c.mCreatureKey.typeID;
                    e.creatureGroupID = c.mCreatureKey.groupID;
                    e.pos[0] = canonPos.x;
                    e.pos[1] = canonPos.y;
                    e.pos[2] = canonPos.z;
                    e.vel[0] = canonVel.x;
                    e.vel[1] = canonVel.y;
                    e.vel[2] = canonVel.z;
                    e.quat[0] = q.x;
                    e.quat[1] = q.y;
                    e.quat[2] = q.z;
                    e.quat[3] = q.w;
                    e.scale = safeLocalScale * hostExtent;
                    e.elevation = c.mRelativeElevation;
                    e.hp = c.mHP;
                    e.animState = SanitizeRemoteAnimState(c.mAnimState);
                    e.sourceLevel = c.mSourceLevel;
                    e.flags = static_cast<uint8_t>((c.mDying ? 1u : 0u) |
                                                   (c.mEaten ? 2u : 0u) |
                                                   (c.mInvulnerable ? 4u : 0u));
                    entries.push_back(e);
                }

                const int32_t hostPts = GetLocalLevelPoints(cg);
                g_worldTierMatched = true;
                g_lastRecvWorldLevelPoints = hostPts;
                if (net::GetNetManager().SendWorldSnapshot(++g_worldSeq, hostPts, hostExtent, entries)) {
                    g_worldSnapshotsSent.fetch_add(1, std::memory_order_relaxed);
                }
            }
        }
    } else if (netSnap.connected && !worldAuthority && worldSyncOn) {
        const int32_t clientLocalTier = inStage && cg
                                            ? LevelPointsToTier(GetLocalLevelPoints(cg))
                                            : LevelPointsToTier(g_lastLocalLevelPoints);

        for (auto it = g_consumedWorldNetIds.begin(); it != g_consumedWorldNetIds.end();) {
            if (static_cast<int32_t>(nowMs - it->second) >= 0) {
                it = g_consumedWorldNetIds.erase(it);
            } else {
                ++it;
            }
        }

        for (const auto& wd : worldDespawns) {
            auto it = g_worldEntities.find(wd.netId);
            if (it != g_worldEntities.end()) {
                DespawnWorldProxy(cg, it->second);
                g_worldEntities.erase(it);
            }
            g_consumedWorldNetIds[wd.netId] = nowMs + 800u;
        }

        if (!worldSnaps.empty()) {
            const auto& snap = worldSnaps.back();
            if (!g_hasWorldSnapshot || snap.seq > g_lastRecvWorldSeq ||
                (g_lastRecvWorldSeq - snap.seq) > 100u) {
                g_lastRecvWorldSeq = snap.seq;
                g_hasWorldSnapshot = true;
                g_lastRecvWorldLevelPoints = snap.hostLevelPoints;
                g_worldTierMatched = (inStage && cg &&
                                      LevelPointsToTier(snap.hostLevelPoints) == clientLocalTier);
                g_worldSnapshotsRecv.fetch_add(1, std::memory_order_relaxed);

                if (!g_worldTierMatched) {
                    for (auto& [netId, ent] : g_worldEntities) {
                        DespawnWorldProxy(cg, ent);
                    }
                    g_worldEntities.clear();
                    g_worldLocalToNet.clear();
                } else {
                    const float localExtent = SafeExtentHalf(cg);
                    for (const auto& e : snap.entities) {
                        if (e.netId == 0 || e.defHash == 0) continue;
                        if (g_consumedWorldNetIds.find(e.netId) != g_consumedWorldNetIds.end()) continue;

                        const ga::Vec3 p{e.pos[0], e.pos[1], e.pos[2]};
                        const ga::Vec3 v{e.vel[0], e.vel[1], e.vel[2]};
                        if (!IsFiniteVec3(p) || !IsFiniteVec3(v)) continue;

                        auto& ent = g_worldEntities[e.netId];
                        ent.netId = e.netId;
                        ent.defHash = e.defHash;
                        ent.creatureKey = ga::ResourceKey{e.creatureInstanceID, e.creatureTypeID, e.creatureGroupID};
                        ent.targetCanonicalPos = p;
                        ent.targetCanonicalVel = v;
                        ent.targetQuat = NormalizeQuat(ga::Quat{e.quat[0], e.quat[1], e.quat[2], e.quat[3]});
                        ent.targetCanonicalScale = (IsFiniteFloat(e.scale) && e.scale > 0.005f && e.scale < 500000.0f)
                                                       ? e.scale
                                                       : localExtent;
                        ent.targetElevation = IsFiniteFloat(e.elevation) ? e.elevation : 0.0f;
                        ent.targetHp = e.hp;
                        ent.targetAnimState = e.animState;
                        ent.targetSourceLevel = e.sourceLevel;
                        ent.flags = e.flags;
                        ent.lastSeenMs = nowMs;
                    }
                }
            }
        } else if (g_lastRecvWorldLevelPoints >= 0) {
            const bool matched = (inStage && cg &&
                                  LevelPointsToTier(g_lastRecvWorldLevelPoints) == clientLocalTier);
            if (!matched && g_worldTierMatched) {
                for (auto& [netId, ent] : g_worldEntities) {
                    DespawnWorldProxy(cg, ent);
                }
                g_worldEntities.clear();
                g_worldLocalToNet.clear();
            }
            g_worldTierMatched = matched;
        }
    }

    PublishSyncSnapshot(nowMs);
}

void OnPreUpdateCells(float dt) {
    if (!IsInCellStage()) return;
    ga::cCellGame* cg = GetCellGame();
    ga::cSPCell* avatar = GetCellSafe(cg, cg->mAvatarCellIndex);
    if (!cg) return;

    const uint32_t nowMs = GetTickCount();
    const float safeDt = (dt > 0.001f && dt < 0.1f) ? dt : 0.016f;
    const float alpha = 1.0f - std::exp(-16.0f * safeDt);
    const bool pvpOn = g_pvpEnabled.load(std::memory_order_relaxed);
    const int32_t localTier = LevelPointsToTier(GetLocalLevelPoints(cg));
    const float localExtent = SafeExtentHalf(cg);
    const float snapThreshSq = (15.0f * localExtent) * (15.0f * localExtent);

    auto fnCreate   = reinterpret_cast<ga::Fn_CreateCell>(RebaseGameAddr(ga::addr::CreateCell));
    auto fnSetPos   = reinterpret_cast<ga::Fn_SetCellPosition>(RebaseGameAddr(ga::addr::SetCellPosition));
    auto fnSetOrient = reinterpret_cast<ga::Fn_SetCellOrientation>(RebaseGameAddr(ga::addr::SetCellOrientation));

    std::vector<uint32_t> ignoredProxyIds;
    for (auto& [pid, rp] : g_simPlayers) {
        const bool stale = rp.hasState && ((nowMs - rp.lastRecvMs) > 1500u);
        if (rp.markedForDespawn || !rp.inCellStage || rp.targetDead != 0 || stale) {
            DespawnProxy(cg, rp);
            if (stale) {
                rp.inCellStage = false;
            }
            continue;
        }

        const bool recentlyUpdated = rp.hasState && ((nowMs - rp.lastRecvMs) <= 400u);

        if (!rp.hasState || !avatar) continue;

        const int32_t remoteTier = LevelPointsToTier(rp.targetLevelPoints);
        const int32_t deltaTier = remoteTier - localTier;
        if (std::abs(deltaTier) > kMaxVisibleTierDelta) {
            DespawnProxy(cg, rp);
            continue;
        }

        const float relScale = ComputeRelativeScaleFromExtent(rp.targetExtentHalf, localExtent);
        const float baseScale = (rp.targetScale > 0.05f && rp.targetScale < 20.0f)
                                    ? rp.targetScale
                                    : avatar->mTransform.mScale;
        const float effectiveScale = (std::max)(0.08f, (std::min)(8.0f, baseScale * relScale));

        ga::cSPCell* cell = GetCellSafe(cg, rp.localCellId);
        if (!cell) {
            const ga::Vec3 spawnLocalPos = CanonicalToLocalPos(rp.targetCanonicalPos, localExtent);
            const uint32_t newId = fnCreate(
                cg->mForegroundGroup,
                &spawnLocalPos,
                rp.targetElevation,
                avatar->mDefId,  // Must use a valid local cCellDef handle pointer!
                rp.targetSourceLevel,
                1.0f,
                effectiveScale,
                1,
                &rp.targetQuat,
                -1);

            cell = GetCellSafe(cg, newId);
            if (!cell) {
                LogMsg("[Sync] Failed to spawn proxy cell for P#%u (ret=0x%08x)", pid, newId);
                continue;
            }

            bool useTargetKey = false;
            if (!rp.useFallbackCreature &&
                rp.targetCreatureKey.instanceID != 0 &&
                rp.targetCreatureKey.typeID != 0) {
                if (assets::HasResource(rp.targetCreatureKey)) {
                    rp.waitingAsset = false;
                    useTargetKey = true;
                } else {
                    rp.waitingAsset = true;
                    if (!rp.assetRequested || !KeyEqual(rp.requestedKey, rp.targetCreatureKey) ||
                        (nowMs - rp.assetReqMs > 2000u)) {
                        net::GetNetManager().SendCellAssetRequest(
                            pid,
                            rp.targetCreatureKey.instanceID,
                            rp.targetCreatureKey.typeID,
                            rp.targetCreatureKey.groupID);
                        rp.assetRequested = true;
                        rp.assetReqMs = nowMs;
                        rp.requestedKey = rp.targetCreatureKey;
                        LogMsg("[Assets] Requesting missing creatureKey=0x%08x:0x%08x:0x%08x from P#%u",
                               rp.targetCreatureKey.instanceID,
                               rp.targetCreatureKey.typeID,
                               rp.targetCreatureKey.groupID,
                               pid);
                    }
                }
            }

            if (useTargetKey) {
                cell->mCreatureKey = rp.targetCreatureKey;
                rp.spawnedCreatureKey = rp.targetCreatureKey;
            } else {
                cell->mCreatureKey = avatar->mCreatureKey;
                rp.spawnedCreatureKey = avatar->mCreatureKey;
            }

            rp.localCellId = newId;
            rp.checkedModel = false;
            rp.renderInit = false;
            LogMsg("[Sync] Spawned remote player #%u cell=0x%08x creatureKey=0x%08x:0x%08x:0x%08x at (%.2f, %.2f)%s",
                   pid, newId,
                   rp.spawnedCreatureKey.instanceID, rp.spawnedCreatureKey.typeID, rp.spawnedCreatureKey.groupID,
                   spawnLocalPos.x, spawnLocalPos.y,
                   useTargetKey ? "" : (rp.waitingAsset ? " [temp fallback: syncing .cll]" : " [fallback]"));
        }

        if (rp.waitingAsset && !rp.useFallbackCreature &&
            rp.targetCreatureKey.instanceID != 0 && rp.targetCreatureKey.typeID != 0) {
            if (assets::HasResource(rp.targetCreatureKey)) {
                rp.waitingAsset = false;
                DespawnProxy(cg, rp);
                continue;
            }
            if ((nowMs - rp.assetReqMs) > 2500u) {
                net::GetNetManager().SendCellAssetRequest(
                    pid,
                    rp.targetCreatureKey.instanceID,
                    rp.targetCreatureKey.typeID,
                    rp.targetCreatureKey.groupID);
                rp.assetReqMs = nowMs;
            }
        }

        if (ShouldLocalNpcsIgnoreRemotePlayer(pid, cg)) {
            ignoredProxyIds.push_back(cell->id);
        }

        const float ageSec = (std::min)(static_cast<float>(nowMs - rp.lastRecvMs) * 0.001f, 0.15f);
        const ga::Vec3 extCanonTarget{
            rp.targetCanonicalPos.x + rp.targetCanonicalVel.x * ageSec,
            rp.targetCanonicalPos.y + rp.targetCanonicalVel.y * ageSec,
            rp.targetCanonicalPos.z + rp.targetCanonicalVel.z * ageSec,
        };

        if (!rp.renderInit || DistSq(rp.renderCanonicalPos, extCanonTarget) > snapThreshSq) {
            rp.renderCanonicalPos = extCanonTarget;
            rp.renderScale = effectiveScale;
            rp.renderQuat = rp.targetQuat;
            rp.renderInit = true;
        } else {
            rp.renderCanonicalPos.x += (extCanonTarget.x - rp.renderCanonicalPos.x) * alpha;
            rp.renderCanonicalPos.y += (extCanonTarget.y - rp.renderCanonicalPos.y) * alpha;
            rp.renderCanonicalPos.z += (extCanonTarget.z - rp.renderCanonicalPos.z) * alpha;
            rp.renderScale += (effectiveScale - rp.renderScale) * alpha;
            rp.renderQuat = NlerpQuat(rp.renderQuat, rp.targetQuat, alpha);
        }

        const ga::Vec3 localRenderPos = CanonicalToLocalPos(rp.renderCanonicalPos, localExtent);
        const ga::Vec3 localVel = CanonicalToLocalVel(rp.targetCanonicalVel, localExtent);
        rp.appliedLocalScale = (std::max)(0.08f, (std::min)(8.0f, rp.renderScale));

        cell->mSkipDispatch = 1;
        cell->mNeverOutOfRange = 1;
        cell->mInvulnerable = (pvpOn && recentlyUpdated && !rp.inEditor) ? 0 : 1;
        cell->mPrevPosition = cell->mTransform.mTranslation;

        // Sync both cSPTransform and all Verlet nodes in cg->mpFluidGrid.
        fnSetPos(cell, &localRenderPos);
        fnSetOrient(cell, &rp.renderQuat);
        SyncCellVerletVelocities(cg, cell, localVel);

        cell->mDestination = localRenderPos;
        LockCellScale(cell, rp.appliedLocalScale);
        cell->mRelativeElevation = rp.targetElevation;
        cell->mVelocity = localVel;
        cell->mAnimState = SanitizeRemoteAnimState(rp.targetAnimState);
        cell->mHP = (std::max)(1, rp.targetHp);
    }

    if (!ignoredProxyIds.empty() && IsCellPoolValid(cg->mCells)) {
        const auto isIgnoredProxy = [&ignoredProxyIds](uint32_t id) -> bool {
            if (id == 0) return false;
            return std::find(ignoredProxyIds.begin(), ignoredProxyIds.end(), id) != ignoredProxyIds.end();
        };
        const int32_t capLimit = cg->mCells.mCapacity > 0 ? cg->mCells.mCapacity : 4096;
        const int32_t maxUsed = (std::min)(cg->mCells.mMaxUsed, (std::min)(capLimit, 4096));
        for (int32_t idx = 0; idx < maxUsed; ++idx) {
            ga::cSPCell& c = *IndexCellPool(cg->mCells, idx);
            if (c.id == 0 || static_cast<int32_t>(c.id & 0xffffu) != idx) continue;
            if (c.mGroup != cg->mForegroundGroup || c.mSkipDispatch != 0) continue;
            if (c.id == cg->mAvatarCellIndex || FindRemotePlayerByCellId(c.id) != 0 ||
                g_worldLocalToNet.find(c.id) != g_worldLocalToNet.end()) {
                continue;
            }
            if (isIgnoredProxy(c.mInteractTarget)) c.mInteractTarget = 0;
            if (isIgnoredProxy(c.mLastThreatId)) c.mLastThreatId = 0;
            if (isIgnoredProxy(c.mAIPredatorId)) c.mAIPredatorId = 0;
            if (isIgnoredProxy(c.mAIFoodId)) c.mAIFoodId = 0;
            if (isIgnoredProxy(c.mAIPreyId)) c.mAIPreyId = 0;
            if (isIgnoredProxy(c.mPursueTargetId)) {
                c.mPursueTargetId = 0;
                c.mPursueTimer = 0.0f;
            }
            if (isIgnoredProxy(c.mAvoidTargetId)) {
                c.mAvoidTargetId = 0;
                c.mAvoidTimer = 0.0f;
            }
        }
    }

    // Client-side World Sync (tier-matched) + rogue foreground suppression
    const auto netSnap = net::GetNetManager().GetStatusSnapshot();
    const bool worldAuthority = IsWorldAuthority(netSnap);
    if (netSnap.connected && !worldAuthority) {
        if (g_lastRecvWorldLevelPoints >= 0) {
            g_worldTierMatched = (LevelPointsToTier(g_lastRecvWorldLevelPoints) == localTier);
        }
        if (!g_worldTierMatched && !g_worldEntities.empty()) {
            for (auto& [nid, ent] : g_worldEntities) {
                DespawnWorldProxy(cg, ent);
            }
            g_worldEntities.clear();
            g_worldLocalToNet.clear();
        }
    }

    if (netSnap.connected && !worldAuthority &&
        g_worldSyncEnabled.load(std::memory_order_relaxed) &&
        g_hasWorldSnapshot && g_worldTierMatched && avatar) {
        const bool localInCutscene = IsLocalAvatarInCutscene(cg, avatar);
        const auto* avatarHandle =
            (avatar->mDefId > 0x10000u && (avatar->mDefId & 3u) == 0)
                ? reinterpret_cast<const ga::cResourceHandle*>(avatar->mDefId)
                : nullptr;
        auto fnGetHandle = reinterpret_cast<ga::Fn_GetOrCreateResourceHandle>(
            RebaseGameAddr(ga::addr::GetOrCreateResourceHandle));

        for (auto it = g_worldEntities.begin(); it != g_worldEntities.end();) {
            auto& ent = it->second;
            if ((nowMs - ent.lastSeenMs) > 900u || (ent.flags & 2u) != 0) {
                DespawnWorldProxy(cg, ent);
                it = g_worldEntities.erase(it);
                continue;
            }

            ga::cSPCell* cell = GetCellSafe(cg, ent.localCellId);
            if (!cell && !localInCutscene && avatarHandle && avatarHandle->pType && fnGetHandle) {
                ga::cResourceHandle* localHandle = fnGetHandle(ent.defHash, avatarHandle->pType);
                if (localHandle) {
                    const ga::Vec3 spawnLocalPos = CanonicalToLocalPos(ent.targetCanonicalPos, localExtent);
                    const float spawnScale = (std::max)(0.02f, (std::min)(10.0f, ent.targetCanonicalScale / localExtent));
                    const uint32_t newId = fnCreate(
                        cg->mForegroundGroup,
                        &spawnLocalPos,
                        ent.targetElevation,
                        static_cast<uint32_t>(reinterpret_cast<uintptr_t>(localHandle)),
                        ent.targetSourceLevel,
                        1.0f,
                        spawnScale,
                        1,
                        &ent.targetQuat,
                        -1);
                    cell = GetCellSafe(cg, newId);
                    if (cell) {
                        if (ent.creatureKey.instanceID != 0 && ent.creatureKey.typeID != 0 &&
                            assets::HasResource(ent.creatureKey)) {
                            cell->mCreatureKey = ent.creatureKey;
                        }
                        LockCellScale(cell, spawnScale);
                        ent.localCellId = newId;
                        g_worldLocalToNet[newId] = ent.netId;
                        ent.renderInit = false;
                    }
                }
            }

            if (cell) {
                const float ageSec = (std::min)(static_cast<float>(nowMs - ent.lastSeenMs) * 0.001f, 0.15f);
                const ga::Vec3 extCanonTarget{
                    ent.targetCanonicalPos.x + ent.targetCanonicalVel.x * ageSec,
                    ent.targetCanonicalPos.y + ent.targetCanonicalVel.y * ageSec,
                    ent.targetCanonicalPos.z + ent.targetCanonicalVel.z * ageSec,
                };

                if (!ent.renderInit || DistSq(ent.renderCanonicalPos, extCanonTarget) > snapThreshSq) {
                    ent.renderCanonicalPos = extCanonTarget;
                    ent.renderCanonicalScale = ent.targetCanonicalScale;
                    ent.renderQuat = ent.targetQuat;
                    ent.renderInit = true;
                } else {
                    ent.renderCanonicalPos.x += (extCanonTarget.x - ent.renderCanonicalPos.x) * alpha;
                    ent.renderCanonicalPos.y += (extCanonTarget.y - ent.renderCanonicalPos.y) * alpha;
                    ent.renderCanonicalPos.z += (extCanonTarget.z - ent.renderCanonicalPos.z) * alpha;
                    ent.renderCanonicalScale += (ent.targetCanonicalScale - ent.renderCanonicalScale) * alpha;
                    ent.renderQuat = NlerpQuat(ent.renderQuat, ent.targetQuat, alpha);
                }

                const ga::Vec3 localPos = CanonicalToLocalPos(ent.renderCanonicalPos, localExtent);
                const ga::Vec3 localVel = CanonicalToLocalVel(ent.targetCanonicalVel, localExtent);
                ent.appliedLocalScale = (std::max)(0.02f, (std::min)(10.0f, ent.renderCanonicalScale / localExtent));

                cell->mSkipDispatch = 1;
                cell->mNeverOutOfRange = 1;
                cell->mInvulnerable = (ent.flags & 4u) ? 1 : 0;
                cell->mPrevPosition = cell->mTransform.mTranslation;

                fnSetPos(cell, &localPos);
                fnSetOrient(cell, &ent.renderQuat);
                SyncCellVerletVelocities(cg, cell, localVel);

                cell->mDestination = localPos;
                LockCellScale(cell, ent.appliedLocalScale);
                cell->mRelativeElevation = ent.targetElevation;
                cell->mVelocity = localVel;
                cell->mAnimState = SanitizeRemoteAnimState(ent.targetAnimState);
                cell->mHP = (std::max)(1, ent.targetHp);
            }

            ++it;
        }

        if (!localInCutscene && IsCellPoolValid(cg->mCells)) {
            std::vector<uint32_t> rogueIds;
            const int32_t capLimit = cg->mCells.mCapacity > 0 ? cg->mCells.mCapacity : 4096;
            const int32_t maxUsed = (std::min)(cg->mCells.mMaxUsed, (std::min)(capLimit, 4096));
            for (int32_t idx = 0; idx < maxUsed; ++idx) {
                const ga::cSPCell& c = *IndexCellPool(cg->mCells, idx);
                if (c.id == 0 || static_cast<int32_t>(c.id & 0xffffu) != idx) continue;
                if (c.mGroup != cg->mForegroundGroup) continue;
                if (c.id == cg->mAvatarCellIndex || c.id == cg->mGatherCellId || c.id == cg->mSpecialCellId) {
                    continue;
                }
                if (FindRemotePlayerByCellId(c.id) != 0) continue;
                if (g_worldLocalToNet.find(c.id) != g_worldLocalToNet.end()) continue;
                if (IsTestCell(c.id)) continue;
                rogueIds.push_back(c.id);
            }
            if (!rogueIds.empty()) {
                auto fnKill = reinterpret_cast<ga::Fn_CellKillCleanup>(RebaseGameAddr(ga::addr::CellKillCleanup));
                for (uint32_t id : rogueIds) {
                    if (GetCellSafe(cg, id)) {
                        fnKill(id, 0, 0.0f, 0);
                    }
                }
            }
        }
    }
}

void OnPostUpdateCells() {
    if (!IsInCellStage()) return;
    ga::cCellGame* cg = GetCellGame();
    ga::cSPCell* avatar = GetCellSafe(cg, cg->mAvatarCellIndex);
    if (!cg || !avatar) return;

    // Re-lock proxy scales AFTER SP_sUpdateCells to prevent engine desiredScale interpolation from fighting us.
    for (const auto& [pid, rp] : g_simPlayers) {
        if (rp.localCellId == 0) continue;
        if (ga::cSPCell* cell = GetCellSafe(cg, rp.localCellId)) {
            LockCellScale(cell, rp.appliedLocalScale);
        }
    }
    for (const auto& [netId, ent] : g_worldEntities) {
        if (ent.localCellId == 0) continue;
        if (ga::cSPCell* cell = GetCellSafe(cg, ent.localCellId)) {
            LockCellScale(cell, ent.appliedLocalScale);
        }
    }

    auto** ppGfx = reinterpret_cast<uint8_t**>(RebaseGameAddr(ga::addr::gspCellGfx));
    if (!ppGfx || !*ppGfx) return;

    auto* partPool = reinterpret_cast<ga::cSPObjectPool*>(*ppGfx + ga::kCellGfxPartPoolOffset);
    const uintptr_t rawData = reinterpret_cast<uintptr_t>(partPool->mpData);
    if (rawData == 0 || rawData == 0xbaadu || partPool->mStride < 0x30) return;

    for (auto& [pid, rp] : g_simPlayers) {
        if (rp.localCellId == 0 || rp.checkedModel) continue;

        ga::cSPCell* cell = GetCellSafe(cg, rp.localCellId);
        if (!cell || cell->mGfxID == 0) continue;

        rp.checkedModel = true;
        if (rp.useFallbackCreature || KeyEqual(rp.spawnedCreatureKey, avatar->mCreatureKey)) {
            continue;
        }

        const uint32_t idx = cell->mGfxID & 0xffffu;
        if (static_cast<int32_t>(idx) > partPool->mMaxUsed) continue;
        if (partPool->mCapacity > 0 && static_cast<int32_t>(idx) >= partPool->mCapacity) continue;

        const uint8_t* entry = static_cast<const uint8_t*>(partPool->mpData) +
                               static_cast<size_t>(idx) * static_cast<size_t>(partPool->mStride);
        const uint32_t entryId = *reinterpret_cast<const uint32_t*>(entry);
        if (entryId != cell->mGfxID) continue;

        const void* model24 = *reinterpret_cast<const void* const*>(entry + 0x24);
        const void* model28 = *reinterpret_cast<const void* const*>(entry + 0x28);
        if (model24 == nullptr && model28 == nullptr) {
            LogMsg("[Sync] WARNING: P#%u creatureKey=0x%08x:0x%08x:0x%08x failed to load locally; falling back to local appearance",
                   pid, rp.spawnedCreatureKey.instanceID,
                   rp.spawnedCreatureKey.typeID, rp.spawnedCreatureKey.groupID);
            rp.useFallbackCreature = true;
            rp.failedCreatureKey = rp.spawnedCreatureKey;
            DespawnProxy(cg, rp);
        }
    }
}

void OnLevelLoad(bool bEditor) {
    if (!g_hasSavedEditorCanonicalPos && IsInCellStage()) {
        if (ga::cCellGame* cg = GetCellGame()) {
            if (ga::cSPCell* avatar = GetCellSafe(cg, cg->mAvatarCellIndex)) {
                if (IsFiniteVec3(avatar->mTransform.mTranslation)) {
                    g_savedEditorCanonicalPos =
                        LocalToCanonicalPos(avatar->mTransform.mTranslation, SafeExtentHalf(cg));
                    g_hasSavedEditorCanonicalPos = true;
                }
            }
        }
    }
    if (g_hasSavedEditorCanonicalPos) {
        g_restoreCanonicalAfterLevelLoad = true;
    }
    for (auto& [pid, rp] : g_simPlayers) {
        rp.localCellId = 0;
        rp.checkedModel = false;
        rp.renderInit = false;
    }
    ClearAllWorldProxies(IsInCellStage() ? GetCellGame() : nullptr);
    g_worldSendAccum = 0.0f;
    g_pvpDamageFracAccum = 0.0f;
    g_pendingDamages.clear();
    g_didAutoTeleport = false;
    if (bEditor && net::GetNetManager().GetStatusSnapshot().connected) {
        net::GetNetManager().SendCellDespawn(2);
        g_wasInCellStage = false;
    }
}

uint32_t FindRemotePlayerByCellId(uint32_t cellId) {
    if (cellId == 0) return 0;
    for (const auto& [pid, rp] : g_simPlayers) {
        if (rp.localCellId == cellId) {
            return pid;
        }
    }
    return 0;
}

uint32_t FindWorldEntityNetIdByLocalCell(uint32_t cellId) {
    if (cellId == 0) return 0;
    auto it = g_worldLocalToNet.find(cellId);
    return (it != g_worldLocalToNet.end()) ? it->second : 0;
}

void HandleEatenHook(ga::Fn_sEaten origFn, ga::cSPCell* eater, ga::cSPCell* eaten, int eatType) {
    if (!origFn) return;
    const auto netSnap = net::GetNetManager().GetStatusSnapshot();
    const bool clientWorldActive = (netSnap.connected && !IsWorldAuthority(netSnap) &&
                                    g_worldSyncEnabled.load(std::memory_order_relaxed) &&
                                    g_hasWorldSnapshot && g_worldTierMatched);
    if (clientWorldActive && reinterpret_cast<uintptr_t>(eaten) > 0x10000u) {
        const uint32_t netId = FindWorldEntityNetIdByLocalCell(eaten->id);
        if (netId != 0) {
            ga::cCellGame* cg = IsInCellStage() ? GetCellGame() : nullptr;
            if (cg && reinterpret_cast<uintptr_t>(eater) > 0x10000u && eater->id == cg->mAvatarCellIndex) {
                net::PktWorldInteract wi{};
                wi.entityNetId = netId;
                wi.kind = 1;  // Eat
                if (net::GetNetManager().SendWorldInteract(wi)) {
                    g_worldInteracts.fetch_add(1, std::memory_order_relaxed);
                }
                g_consumedWorldNetIds[netId] = GetTickCount() + 1000u;
                g_worldLocalToNet.erase(eaten->id);
                g_worldEntities.erase(netId);
                origFn(eater, eaten, eatType);
                return;
            }
            return;  // Suppress local NPC eating synced world entity on Client
        }
    }
    origFn(eater, eaten, eatType);
}

void HandleZoomUpdateHook(ga::Fn_ZoomUpdate origFn, float dt) {
    if (!origFn) return;

    bool havePre = false;
    float preExtent = 1.0f;
    ga::Vec3 prePos{};
    if (IsInCellStage()) {
        if (ga::cCellGame* cg = GetCellGame()) {
            if (ga::cSPCell* avatar = GetCellSafe(cg, cg->mAvatarCellIndex)) {
                if (IsFiniteFloat(cg->mfExtentHalf) && cg->mfExtentHalf > 0.01f &&
                    IsFiniteVec3(avatar->mTransform.mTranslation)) {
                    havePre = true;
                    preExtent = cg->mfExtentHalf;
                    prePos = avatar->mTransform.mTranslation;
                }
            }
        }
    }

    origFn(dt);

    if (havePre && IsInCellStage()) {
        if (ga::cCellGame* cg = GetCellGame()) {
            if (ga::cSPCell* avatar = GetCellSafe(cg, cg->mAvatarCellIndex)) {
                const float postExtent = cg->mfExtentHalf;
                const ga::Vec3& postPos = avatar->mTransform.mTranslation;
                if (IsFiniteFloat(postExtent) && postExtent > 0.01f &&
                    IsFiniteVec3(postPos) && std::fabs(postExtent - preExtent) > 1e-6f) {
                    g_canonicalOrigin.x += prePos.x * preExtent - postPos.x * postExtent;
                    g_canonicalOrigin.y += prePos.y * preExtent - postPos.y * postExtent;
                    g_canonicalOrigin.z += prePos.z * preExtent - postPos.z * postExtent;
                }
            }
        }
    }
}

bool HandleIsCellPredatorHook(ga::Fn_IsCellPredatorOrPrey origFn,
                              ga::cSPCell* self,
                              ga::cSPCell* candidate,
                              const void* params) {
    if (!origFn) return false;
    if (reinterpret_cast<uintptr_t>(candidate) > 0x10000u) {
        const uint32_t pid = FindRemotePlayerByCellId(candidate->id);
        if (pid != 0 && ShouldLocalNpcsIgnoreRemotePlayer(pid, IsInCellStage() ? GetCellGame() : nullptr)) {
            return false;
        }
    }
    return origFn(self, candidate, params);
}

bool HandleIsCellPreyHook(ga::Fn_IsCellPredatorOrPrey origFn,
                          ga::cSPCell* self,
                          ga::cSPCell* candidate,
                          const void* params) {
    if (!origFn) return false;
    if (reinterpret_cast<uintptr_t>(candidate) > 0x10000u) {
        const uint32_t pid = FindRemotePlayerByCellId(candidate->id);
        if (pid != 0 && ShouldLocalNpcsIgnoreRemotePlayer(pid, IsInCellStage() ? GetCellGame() : nullptr)) {
            return false;
        }
    }
    return origFn(self, candidate, params);
}

bool HandleDamageOrInteractHook(ga::Fn_CellDamageOrInteract origFn,
                                ga::cSPCell* target,
                                ga::cSPCell* attacker,
                                const ga::Vec3* dir,
                                int interactType,
                                int p5,
                                float dt) {
    if (!origFn) return false;
    if (t_applyingRemotePvP || !target) {
        return origFn(target, attacker, dir, interactType, p5, dt);
    }

    const uint32_t targetPid = FindRemotePlayerByCellId(target->id);
    if (targetPid != 0) {
        auto targetIt = g_simPlayers.find(targetPid);
        if (targetIt == g_simPlayers.end() || !targetIt->second.inCellStage ||
            targetIt->second.inEditor || targetIt->second.markedForDespawn ||
            (GetTickCount() - targetIt->second.lastRecvMs) > 400u) {
            return false;
        }

        ga::cCellGame* cg = IsInCellStage() ? GetCellGame() : nullptr;
        const bool fromLocalAvatar = (cg && attacker && attacker->id == cg->mAvatarCellIndex);
        if (!fromLocalAvatar || !g_pvpEnabled.load(std::memory_order_relaxed)) {
            return false;
        }
        const int32_t localPts = GetLocalLevelPoints(cg);
        const int32_t localTier = LevelPointsToTier(localPts);
        const int32_t targetTier = LevelPointsToTier(targetIt->second.targetLevelPoints);
        if (std::abs(localTier - targetTier) > kMaxVisibleTierDelta) {
            return false;
        }

        const int32_t hpBefore = target->mHP;
        const bool res = origFn(target, attacker, dir, interactType, p5, dt);
        const int32_t dmg = hpBefore - target->mHP;
        if (target->mHP < 1) {
            target->mHP = 1;
        }
        if (dmg > 0) {
            net::PktCellDamage pkt{};
            pkt.targetPlayerId = targetPid;
            pkt.damage = dmg;
            pkt.attackerLevelPoints = localPts;
            pkt.interactType = interactType;
            pkt.param5 = p5;
            if (dir) {
                pkt.dir[0] = dir->x;
                pkt.dir[1] = dir->y;
                pkt.dir[2] = dir->z;
            }
            pkt.dt = dt;
            if (net::GetNetManager().SendCellDamage(pkt)) {
                g_pvpHitsSent.fetch_add(1, std::memory_order_relaxed);
                LogMsg("[PvP] Sent hit to P#%u dmg=%d type=%d", targetPid, dmg, interactType);
            }
        }
        return res;
    }

    const uint32_t worldNetId = FindWorldEntityNetIdByLocalCell(target->id);
    if (worldNetId != 0) {
        ga::cCellGame* cg = IsInCellStage() ? GetCellGame() : nullptr;
        const bool fromLocalAvatar = (cg && attacker && attacker->id == cg->mAvatarCellIndex);
        if (!fromLocalAvatar) {
            return false;
        }

        const int32_t hpBefore = target->mHP;
        const bool res = origFn(target, attacker, dir, interactType, p5, dt);
        const int32_t dmg = hpBefore - target->mHP;
        if (target->mHP < 1 && !target->mEaten) {
            target->mHP = 1;
        }
        if (dmg > 0) {
            net::PktWorldInteract wi{};
            wi.entityNetId = worldNetId;
            wi.kind = 2;  // Damage
            wi.damage = dmg;
            wi.interactType = interactType;
            wi.param5 = p5;
            if (dir) {
                wi.dir[0] = dir->x;
                wi.dir[1] = dir->y;
                wi.dir[2] = dir->z;
            }
            wi.dt = dt;
            if (net::GetNetManager().SendWorldInteract(wi)) {
                g_worldInteracts.fetch_add(1, std::memory_order_relaxed);
            }
        }
        return res;
    }

    return origFn(target, attacker, dir, interactType, p5, dt);
}

bool HandleDeathHook(ga::Fn_CellDeathHandler origFn,
                     ga::cSPCell* cell,
                     int p2,
                     int p3,
                     int p4,
                     int p5,
                     float dt) {
    if (!origFn) return false;
    if (cell && FindRemotePlayerByCellId(cell->id) != 0) {
        return false;  // Remote player proxy death is driven by remote CellDeath / dead state.
    }
    if (cell && FindWorldEntityNetIdByLocalCell(cell->id) != 0 && !cell->mEaten) {
        return false;  // Host drops authoritative loot when synced NPC dies.
    }

    ga::cCellGame* cg = IsInCellStage() ? GetCellGame() : nullptr;
    const bool isLocalAvatar = (cg && cell && cell->id == cg->mAvatarCellIndex);
    const bool res = origFn(cell, p2, p3, p4, p5, dt);
    if (isLocalAvatar) {
        g_pvpDamageFracAccum = 0.0f;
        net::GetNetManager().SendCellDeath(0);
    }
    return res;
}

void TickBackgroundNetwork() {
    EnsureAutoSaveConfigLoaded();
    std::lock_guard<std::mutex> lock(g_bgNetMutex);
    const uint32_t nowMs = GetTickCount();

    if (!g_checkedLocalGalaxyHash) {
        g_checkedLocalGalaxyHash = true;
        const uint32_t h = net::ReadGalaxyMarkerHashW(GetActiveGame0DirW());
        if (h != 0) {
            g_localGalaxyHash.store(h, std::memory_order_relaxed);
        }
    }

    if (g_autoConnectEnabled.load(std::memory_order_relaxed)) {
        const auto preSnap = net::GetNetManager().GetStatusSnapshot();
        if (preSnap.role == net::NetRole::Offline && preSnap.initialized &&
            (g_lastAutoConnectAttemptMs == 0 || (nowMs - g_lastAutoConnectAttemptMs) >= 5000u)) {
            g_lastAutoConnectAttemptMs = nowMs;
            std::string srvHost;
            uint16_t srvPort = net::kDefaultPort;
            ParseServerEndpointEnv(srvHost, srvPort);
            net::GetNetManager().Connect(srvHost, srvPort, "CellPlayer");
        }
    }

    std::vector<net::NetManager::IncomingGalaxyTemplate> incomingTemplates;
    net::GetNetManager().DrainIncomingGalaxyTemplates(incomingTemplates);
    if (!incomingTemplates.empty()) {
        const std::wstring cacheDir = net::GetSharedGalaxyCacheDirW();
        net::EnsureDirRecursiveW(cacheDir);
        for (const auto& t : incomingTemplates) {
            if (t.bytes.empty() || t.galaxyHash == 0) continue;
            net::WriteFileBytesW(cacheDir + L"\\" + HashToHexWide(t.galaxyHash) + L".spg",
                                 t.bytes.data(), t.bytes.size());
            net::WriteFileBytesW(cacheDir + L"\\latest.spg", t.bytes.data(), t.bytes.size());
            LogMsg("[Galaxy] Cached galaxy template 0x%08x (%u planets, %zu bytes)",
                   t.galaxyHash, t.planetCount, t.bytes.size());
        }
    }

    const auto netSnap = net::GetNetManager().GetStatusSnapshot();
    if (netSnap.connected && netSnap.isDedicatedServer && !netSnap.serverHasGalaxyTemplate &&
        !g_pendingGalaxyUploadBlob.empty()) {
        if (net::GetNetManager().UploadGalaxyTemplate(g_pendingGalaxyUploadHash,
                                                      g_pendingGalaxyUploadPlanets,
                                                      g_pendingGalaxyUploadBlob.data(),
                                                      static_cast<uint32_t>(g_pendingGalaxyUploadBlob.size()))) {
            LogMsg("[Galaxy] Uploaded fresh canonical galaxy 0x%08x (%u planets, %zu bytes) to server",
                   g_pendingGalaxyUploadHash, g_pendingGalaxyUploadPlanets, g_pendingGalaxyUploadBlob.size());
            g_pendingGalaxyUploadBlob.clear();
        }
    }
}

void OnFreshGalaxyGenerated(uint16_t planetCount) {
    const std::wstring game0Dir = GetActiveGame0DirW();
    std::vector<uint8_t> blob;
    uint32_t hash = 0;
    if (!net::PackGalaxyTemplateFromGameDir(game0Dir, planetCount, blob, hash)) {
        LogMsg("[Galaxy] Failed to pack fresh Game0 template");
        return;
    }

    net::WriteGalaxyMarkerHashW(game0Dir, hash);
    const std::wstring cacheDir = net::GetSharedGalaxyCacheDirW();
    net::EnsureDirRecursiveW(cacheDir);
    net::WriteFileBytesW(cacheDir + L"\\" + HashToHexWide(hash) + L".spg", blob.data(), blob.size());
    net::WriteFileBytesW(cacheDir + L"\\latest.spg", blob.data(), blob.size());

    g_localGalaxyHash.store(hash, std::memory_order_relaxed);
    g_localGalaxyPlanetCount.store(planetCount, std::memory_order_relaxed);

    {
        std::lock_guard<std::mutex> lock(g_bgNetMutex);
        g_pendingGalaxyUploadBlob = std::move(blob);
        g_pendingGalaxyUploadHash = hash;
        g_pendingGalaxyUploadPlanets = planetCount;
    }
    LogMsg("[Galaxy] Packed canonical galaxy template hash=0x%08x (planets=%u)", hash, planetCount);
}

void OnGalaxyMenuTick() {
    const uint32_t nowMs = GetTickCount();
    g_lastGgeUpdateMs.store(nowMs, std::memory_order_relaxed);

    if (IsInCellStage()) {
        return;
    }

    if (!g_simPlayers.empty()) {
        g_simPlayers.clear();
    }
    if (!g_worldEntities.empty() || !g_worldLocalToNet.empty()) {
        ClearAllWorldProxies(nullptr);
    }
    g_pendingDamages.clear();
    g_pendingTeleportPlayerId.store(0, std::memory_order_relaxed);
    g_didAutoTeleport = false;
    g_lastDead = 0;
    g_pvpDamageFracAccum = 0.0f;
    g_hasSavedEditorCanonicalPos = false;
    g_restoreCanonicalAfterLevelLoad = false;

    const auto netSnap = net::GetNetManager().GetStatusSnapshot();
    if (g_wasInCellStage) {
        g_wasInCellStage = false;
        if (netSnap.connected) {
            net::GetNetManager().SendCellDespawn(0);
        }
        LogMsg("[Sync] Returned to Galaxy Main Menu; left active planet session");
    }

    g_detectedPlanetKey = 0;
    g_detectedPlanetName.clear();
    g_detectedRoomId.clear();
    g_lastRoomCheckMs = 0;

    if (netSnap.connected && netSnap.isDedicatedServer) {
        std::string manualRoom, manualPlanet;
        bool hasManual = false;
        {
            std::lock_guard<std::mutex> lock(g_manualRoomMutex);
            if (g_hasPendingManualRoom) {
                manualRoom = g_pendingManualRoomId;
                manualPlanet = g_pendingManualPlanetName;
                g_hasPendingManualRoom = false;
                hasManual = true;
            }
        }
        if (hasManual) {
            const std::string norm = net::NormalizeRoomId(manualRoom);
            if (net::GetNetManager().JoinRoom(norm, manualPlanet.empty() ? norm : manualPlanet, 0)) {
                g_lastSentRoomId = norm;
            }
        } else if (g_autoRoomByPlanet.load(std::memory_order_relaxed)) {
            if (!netSnap.currentRoomId.empty() && netSnap.currentRoomId != "lobby" &&
                (g_lastLobbyReturnAttemptMs == 0 || (nowMs - g_lastLobbyReturnAttemptMs) >= 500u)) {
                g_lastLobbyReturnAttemptMs = nowMs;
                if (net::GetNetManager().JoinRoom("lobby", "Lobby", 0)) {
                    g_lastSentRoomId = "lobby";
                    LogMsg("[Sync] Left planet room '%s' -> returned to 'lobby'",
                           netSnap.currentRoomId.c_str());
                }
            }
        }
    }

    if (g_lastMenuSnapPublishMs == 0 || (nowMs - g_lastMenuSnapPublishMs) >= 200u) {
        g_lastMenuSnapPublishMs = nowMs;
        PublishSyncSnapshot(nowMs);
    }
}

GalaxyHoverInfo ReadGalaxyHoverInfo() {
    GalaxyHoverPOD pod{};
    GalaxyHoverInfo info;
    if (!ReadGalaxyHoverPOD(IsInGalaxyMenu(), &pod)) {
        return info;
    }
    info.inGalaxyMenu = pod.inGalaxyMenu;
    info.hasHoveredPlanet = pod.hasHoveredPlanet;
    info.isSelectedPending = pod.isSelectedPending;
    info.isSaved = pod.isSaved;
    info.starKey = pod.starKey;
    info.stageLevel = pod.stageLevel;
    info.planetName = WideToUtf8(pod.planetName);
    info.starName = WideToUtf8(pod.starName);
    if (pod.starKey != 0) {
        info.roomId = net::MakeCanonicalStarRoomId(pod.starKey);
    } else if (!info.planetName.empty()) {
        info.roomId = net::NormalizeRoomId(info.planetName);
    } else if (!info.starName.empty()) {
        info.roomId = net::NormalizeRoomId(info.starName);
    }
    return info;
}

SyncSnapshot GetSyncSnapshot() {
    EnsureAutoSaveConfigLoaded();
    SyncSnapshot copy;
    {
        std::lock_guard<std::mutex> lock(g_snapMutex);
        copy = g_cachedSnap;
    }
    copy.autoSaveEnabled = g_autoSaveEnabled.load(std::memory_order_relaxed);
    copy.autoSaveIntervalSec = g_autoSaveIntervalSec.load(std::memory_order_relaxed);
    copy.autoSaveCount = g_autoSaveCount.load(std::memory_order_relaxed);
    copy.lastAutoSaveOk = g_lastAutoSaveOk.load(std::memory_order_relaxed);
    const uint32_t lastComp = g_lastAutoSaveCompletedMs.load(std::memory_order_relaxed);
    copy.msSinceLastAutoSave = (lastComp > 0) ? (GetTickCount() - lastComp) : 0xFFFFFFFFu;
    copy.localGalaxyHash = g_localGalaxyHash.load(std::memory_order_relaxed);
    if (copy.localGalaxyPlanetCount == 0) {
        copy.localGalaxyPlanetCount = g_localGalaxyPlanetCount.load(std::memory_order_relaxed);
    }
    {
        std::lock_guard<std::mutex> stLock(g_autoSaveStatusMutex);
        copy.lastAutoSaveStatus = g_lastAutoSaveStatus;
    }
    return copy;
}

void SetAutoTeleportToHost(bool v) {
    g_autoTeleportToHost.store(v, std::memory_order_relaxed);
}

void SetPvpEnabled(bool v) {
    g_pvpEnabled.store(v, std::memory_order_relaxed);
}

void SetWorldSyncEnabled(bool enabled) {
    g_worldSyncEnabled.store(enabled, std::memory_order_relaxed);
}

void RequestTeleportToPlayer(uint32_t playerId) {
    g_pendingTeleportPlayerId.store(playerId, std::memory_order_relaxed);
}

void SetAutoConnectEnabled(bool v) {
    g_autoConnectEnabled.store(v, std::memory_order_relaxed);
}

void SetAutoRoomByPlanet(bool v) {
    g_autoRoomByPlanet.store(v, std::memory_order_relaxed);
}

void RequestManualRoomJoin(const std::string& roomId, const std::string& planetName) {
    g_autoRoomByPlanet.store(false, std::memory_order_relaxed);
    std::lock_guard<std::mutex> lock(g_manualRoomMutex);
    g_pendingManualRoomId = roomId;
    g_pendingManualPlanetName = planetName;
    g_hasPendingManualRoom = true;
}

void SetAutoSaveEnabled(bool v) {
    EnsureAutoSaveConfigLoaded();
    g_autoSaveEnabled.store(v, std::memory_order_relaxed);
}

void SetAutoSaveIntervalSec(int sec) {
    EnsureAutoSaveConfigLoaded();
    if (sec <= 0) {
        g_autoSaveEnabled.store(false, std::memory_order_relaxed);
    } else {
        const int clamped = (std::max)(10, (std::min)(3600, sec));
        g_autoSaveIntervalSec.store(clamped, std::memory_order_relaxed);
        g_autoSaveEnabled.store(true, std::memory_order_relaxed);
    }
}

void RequestManualSaveNow() {
    g_pendingManualSave.store(true, std::memory_order_relaxed);
}

}  // namespace spore_mp::game::sync
