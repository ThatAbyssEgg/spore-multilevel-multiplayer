#pragma once
// Spore: Galactic Adventures (SporebinEP1/SporeApp.exe, Steam AppID 24720)
// Stage 0 verified Cell Stage addresses, struct layouts, and ABI definitions.
// Derived from SporeGA.analysis.bin (sha256: 2e8cab41ef1030d708705a746ca38ab70ec349501bf340ef8965af8ad5de0cff).

#include <cstddef>
#include <cstdint>

namespace spore_mp::ga {

struct Vec3 {
    float x, y, z;
};

struct Quat {
    float x, y, z, w;
};

struct ResourceKey {
    uint32_t instanceID;
    uint32_t typeID;
    uint32_t groupID;
};

struct cSPTransform {
    uint16_t mFlags;              // +0x00 (|=4 translation, |=2 rotation)
    uint16_t mModificationCount;  // +0x02
    Vec3     mTranslation;        // +0x04
    float    mScale;              // +0x10
    float    mRotation[9];        // +0x14 (3x3 row-major matrix, 36 bytes)
};
static_assert(sizeof(cSPTransform) == 0x38, "cSPTransform size mismatch");
static_assert(offsetof(cSPTransform, mTranslation) == 0x04);
static_assert(offsetof(cSPTransform, mScale) == 0x10);
static_assert(offsetof(cSPTransform, mRotation) == 0x14);

struct cSPObjectPool {
    void*    mpData;      // +0x00
    int32_t  mFirstFree;  // +0x04
    uint32_t mGeneration; // +0x08
    int32_t  mCount;      // +0x0c
    int32_t  mMaxUsed;    // +0x10
    int32_t  mStride;     // +0x14
    int32_t  mCapacity;   // +0x18
};
static_assert(sizeof(cSPObjectPool) == 0x1c, "cSPObjectPool size mismatch");

struct cSerializableData {
    uint8_t     pad00[0x10];
    ResourceKey mIntroKey;    // +0x10
    int32_t     mLevel;       // +0x1c
    uint32_t    mParam2;      // +0x20
    uint32_t    mParam3;      // +0x24
    uint32_t    mParam4;      // +0x28
    uint8_t     pad2c[0x48];
    int32_t     mClockMs;     // +0x74
    uint32_t    pad78;
    int32_t     mMode;        // +0x7c
    uint8_t     pad80[0x68];
    uint8_t     mGoldyFlag;   // +0xe8
};
static_assert(offsetof(cSerializableData, mIntroKey) == 0x10);
static_assert(offsetof(cSerializableData, mLevel) == 0x1c);
static_assert(offsetof(cSerializableData, mClockMs) == 0x74);
static_assert(offsetof(cSerializableData, mMode) == 0x7c);
static_assert(offsetof(cSerializableData, mGoldyFlag) == 0xe8);

struct cResourceHandle {
    uint32_t id;              // +0x000 deterministic .cell resource hash
    void*    pType;           // +0x004 SP::cTypeDef*
    void*    pResource;       // +0x008 EA::ResourceMan::Resource*
    int32_t  referenceCount;  // +0x00c
};
static_assert(sizeof(cResourceHandle) == 0x10, "cResourceHandle size mismatch");

struct cSPCell {
    uint32_t     id;                   // +0x000
    uint8_t      mActive;              // +0x004
    uint8_t      pad005[3];
    Vec3         mDestination;         // +0x008
    Quat         mDesiredOrientation;  // +0x014
    uint8_t      pad024[0x24];
    cSPTransform mTransform;           // +0x048 (0x38 bytes -> +0x080)
    float        mRelativeElevation;   // +0x080
    Vec3         mPrevPosition;        // +0x084
    Vec3         mVelocity;            // +0x090
    float        mFlagellaSpeedFactor; // +0x09c
    float        mAlpha;               // +0x0a0
    float        mDesiredAlpha;        // +0x0a4
    float        mScaleSpeed;          // +0x0a8
    float        mScaleSpeedMax;       // +0x0ac
    float        mPreviousDesiredScale;// +0x0b0
    float        mDesiredScale;        // +0x0b4
    float        mMass;                // +0x0b8
    float        mInvMass;             // +0x0bc
    uint8_t      pad0c0[0x3c];
    ResourceKey  mCreatureKey;         // +0x0fc
    uint32_t     mDefId;               // +0x108
    uint32_t     mField10c;            // +0x10c
    uint8_t      mFlag110;             // +0x110
    uint8_t      mInvulnerable;        // +0x111
    uint8_t      mDead;                // +0x112
    uint8_t      mDying;               // +0x113
    uint8_t      mEaten;               // +0x114
    uint8_t      pad115[0x57];
    uint8_t      mSkipDispatch;        // +0x16c (nonzero skips AI/CritterSync in MasterPerCellDispatch)
    uint8_t      pad16d[3];
    uint32_t     mInteractTarget;      // +0x170
    uint8_t      pad174[4];
    uint8_t      mInInteraction;       // +0x178
    uint8_t      pad179[3];
    uint8_t      mNoDamage17c;         // +0x17c
    uint8_t      pad17d[0x0f];
    int32_t      mAnimState;           // +0x18c
    uint8_t      pad190[0x34];
    Vec3         mAngularVelocity;     // +0x1c4
    float        mEvalTimer;           // +0x1d0
    uint8_t      pad1d4[0x34];
    uint32_t     mLastThreatId;        // +0x208
    uint32_t     mAIPredatorId;        // +0x20c
    uint32_t     mAIFoodId;            // +0x210
    uint32_t     mAIPreyId;            // +0x214
    float        mAIEvalTimer;         // +0x218
    float        mPursueTimer;         // +0x21c
    uint32_t     mPursueTargetId;      // +0x220
    float        mFleeTimer1;          // +0x224
    float        mFleeTimer2;          // +0x228
    uint32_t     mAvoidTargetId;       // +0x22c
    float        mAvoidTimer;          // +0x230
    uint8_t      pad234[0x10];
    int32_t      mHP;                  // +0x244
    uint32_t     mGfxID;               // +0x248
    int32_t      mTessellation;        // +0x24c
    int32_t      mNumNodes;            // +0x250
    int32_t      mNodeIndices[64];     // +0x254..+0x354
    uint8_t      mNeverOutOfRange;     // +0x354
    uint8_t      pad355[3];
    int32_t      mSourceLevel;         // +0x358
    uint32_t     mGroup;               // +0x35c
    int32_t      mSAPHandle;           // +0x360
    int32_t      mFluidHandle;         // +0x364
    float        mField368;            // +0x368
    uint32_t     mParentAttachment;    // +0x36c
    uint32_t     mLinkHandle;          // +0x370
    uint8_t      pad374[0x24];
};
static_assert(sizeof(cSPCell) == 0x398, "cSPCell size mismatch");
static_assert(offsetof(cSPCell, mTransform) == 0x048);
static_assert(offsetof(cSPCell, mVelocity) == 0x090);
static_assert(offsetof(cSPCell, mCreatureKey) == 0x0fc);
static_assert(offsetof(cSPCell, mDefId) == 0x108);
static_assert(offsetof(cSPCell, mDead) == 0x112);
static_assert(offsetof(cSPCell, mSkipDispatch) == 0x16c);
static_assert(offsetof(cSPCell, mInteractTarget) == 0x170);
static_assert(offsetof(cSPCell, mAnimState) == 0x18c);
static_assert(offsetof(cSPCell, mLastThreatId) == 0x208);
static_assert(offsetof(cSPCell, mAIPredatorId) == 0x20c);
static_assert(offsetof(cSPCell, mAIFoodId) == 0x210);
static_assert(offsetof(cSPCell, mAIPreyId) == 0x214);
static_assert(offsetof(cSPCell, mPursueTimer) == 0x21c);
static_assert(offsetof(cSPCell, mPursueTargetId) == 0x220);
static_assert(offsetof(cSPCell, mAvoidTargetId) == 0x22c);
static_assert(offsetof(cSPCell, mAvoidTimer) == 0x230);
static_assert(offsetof(cSPCell, mHP) == 0x244);
static_assert(offsetof(cSPCell, mGfxID) == 0x248);
static_assert(offsetof(cSPCell, mNeverOutOfRange) == 0x354);
static_assert(offsetof(cSPCell, mGroup) == 0x35c);
static_assert(offsetof(cSPCell, mFluidHandle) == 0x364);

struct cCellGame {
    uint8_t            pad0000[0x1c];
    cSPObjectPool      mCells;             // +0x001c
    cSPObjectPool      mGridSquares;       // +0x0038
    cSPObjectPool      mInteractions;      // +0x0054
    uint8_t            pad0070[0x1c];
    cSPObjectPool      mAttachments;       // +0x008c
    cSPObjectPool      mContacts;          // +0x00a8
    uint8_t            pad00c4[0x4038];
    uint32_t           mForegroundGroup;   // +0x40fc
    uint32_t           mBackgroundGroup;   // +0x4100
    void*              mpFluidParticles;   // +0x4104
    void*              mpFluidGrid;        // +0x4108
    uint8_t            mbEditor;           // +0x410c
    uint8_t            pad410d[3];
    uint32_t           mField4110;         // +0x4110
    uint32_t           mField4114;         // +0x4114
    uint32_t           mField4118;         // +0x4118
    uint32_t           mAvatarCellIndex;   // +0x411c
    uint8_t            pad4120[0x102c];
    float              mfExtentHalf;       // +0x514c
    float              mfExtentHalf2;      // +0x5150
    uint32_t           pad5154;
    int32_t            mState;             // +0x5158
    int32_t            mPausedState;       // +0x515c
    int32_t            mFrameCount;        // +0x5160
    uint8_t            pad5164[0x2c];
    cSerializableData* mpSerializableData; // +0x5190
    uint32_t           mGatherHandle;      // +0x5194
    uint8_t            pad5198[0x18];
    uint32_t           mSpecialCellId;     // +0x51b0
    int32_t            mSpecialState;      // +0x51b4
    uint8_t            pad51b8[0x1c];
    uint32_t           mGatherCellId;      // +0x51d4
    uint8_t            mbReloadLevel;      // +0x51d8
    uint8_t            mbHatch;            // +0x51d9
    uint8_t            mbFlag51da;         // +0x51da
    uint8_t            mbFreezePlayerCell; // +0x51db
    uint8_t            mbCutsceneFade;     // +0x51dc (1 during mating/editor fade cutscene)
    uint8_t            pad51dd[3];
    int32_t            mUpdateState;       // +0x51e0
};
static_assert(offsetof(cCellGame, mCells) == 0x001c);
static_assert(offsetof(cCellGame, mForegroundGroup) == 0x40fc);
static_assert(offsetof(cCellGame, mpFluidParticles) == 0x4104);
static_assert(offsetof(cCellGame, mbEditor) == 0x410c);
static_assert(offsetof(cCellGame, mAvatarCellIndex) == 0x411c);
static_assert(offsetof(cCellGame, mfExtentHalf) == 0x514c);
static_assert(offsetof(cCellGame, mbFreezePlayerCell) == 0x51db);
static_assert(offsetof(cCellGame, mbCutsceneFade) == 0x51dc);
static_assert(offsetof(cCellGame, mPausedState) == 0x515c);
static_assert(offsetof(cCellGame, mpSerializableData) == 0x5190);
static_assert(offsetof(cCellGame, mbFreezePlayerCell) == 0x51db);
static_assert(offsetof(cCellGame, mUpdateState) == 0x51e0);

namespace addr {
    constexpr uintptr_t kPreferredImageBase = 0x00400000u;

    // Globals
    constexpr uintptr_t gspCellGame        = 0x016b3c04;
    constexpr uintptr_t gspCellGfx         = 0x016b3c08;
    constexpr uintptr_t gspCellUI          = 0x016b3c0c;
    constexpr uintptr_t gCellPosition      = 0x015a7d3c;
    constexpr uintptr_t gCellGameExtents   = 0x016b3c88;
    constexpr uintptr_t vtable_cCellMode   = 0x01485490;

    // Lifecycle & Update
    constexpr uintptr_t cCellMode_Activate = 0x00e552f0;
    constexpr uintptr_t cCellMode_Deactivate = 0x00e7fc00;
    constexpr uintptr_t cCellMode_HandleSimulationUpdate = 0x00e80980;
    constexpr uintptr_t sUpdate            = 0x00e806b0;
    constexpr uintptr_t sUpdateGame        = 0x00e7f3a0;
    constexpr uintptr_t sLoadLevel         = 0x00e7fd00;
    constexpr uintptr_t sUpdateCells       = 0x00e7c8c0;
    constexpr uintptr_t sUpdateActiveBlocks = 0x00e7d370;
    constexpr uintptr_t ZoomUpdate         = 0x00e73e50;
    constexpr uintptr_t IsCellPredator     = 0x00e68870;
    constexpr uintptr_t IsCellPrey         = 0x00e68910;

    // Cells & Pool
    constexpr uintptr_t CreateCell         = 0x00e74a20;
    constexpr uintptr_t CellKillCleanup    = 0x00e780a0;
    constexpr uintptr_t CellDeathHandler   = 0x00e7a4a0;
    constexpr uintptr_t CellDamageOrInteract = 0x00e7a7c0;
    constexpr uintptr_t sEaten             = 0x00e7d880;
    constexpr uintptr_t AttachEatLeak      = 0x00e7b0a0;
    constexpr uintptr_t CellAttachGfx      = 0x00e78c00;
    constexpr uintptr_t CellCreateGfx      = 0x00e6d8f0;
    constexpr uintptr_t SetCellPosition    = 0x00e5e590;
    constexpr uintptr_t SetCellOrientation = 0x00e5e850;
    constexpr uintptr_t Pool_New           = 0x00b72270;

    // ResourceMan / DatabasePackedFile (Stage 5)
    constexpr uintptr_t GetResourceManager      = 0x0067dc90;
    constexpr uintptr_t SporeAlloc              = 0x00f47240;
    constexpr uintptr_t DatabasePackedFile_Ctor = 0x008da2a0;
    constexpr uintptr_t GetOrCreateResourceHandle = 0x00e82420;
    constexpr uintptr_t Pool_GetSafe       = 0x00b722e0;
    constexpr uintptr_t Pool_Get           = 0x00b72320;
    constexpr uintptr_t Pool_Next          = 0x00b72340;
    constexpr uintptr_t Pool_Free          = 0x00b72370;

    // Planet / SpacePlayerData (Stage 8)
    constexpr uintptr_t gStarManager          = 0x0167eb24;
    constexpr uintptr_t gSpacePlayerData      = 0x016dda8c;
    constexpr uintptr_t GetActivePlanetRecord = 0x01021150;

    // Galaxy / GGE / Persistence (v0.6)
    constexpr uintptr_t StarManager_ReadDB                     = 0x00bb8c90;
    constexpr uintptr_t StarManager_GenerateStarterStarRecords = 0x00bb61c0;
    constexpr uintptr_t kMaxStarterWorlds                      = 0x0156c508;
    constexpr uintptr_t kMaxTotalGames                         = 0x0156c518;
    constexpr uintptr_t gGalaxyGameEntry                       = 0x016a1344;
    constexpr uintptr_t gIsGalaxyGameEntryActive               = 0x016a1348;
    constexpr uintptr_t GGE_Update                             = 0x00de8710;
    constexpr uintptr_t gGamePersistenceManager                = 0x0167eaf4;
    constexpr uintptr_t GamePersistenceManager_SaveGame        = 0x00b29600;
    constexpr uintptr_t GetCurrentGameMode                     = 0x00b5b910;
}  // namespace addr

namespace planet {
    constexpr size_t kSpacePlayerActivePlanetOffset = 0x04;
    constexpr size_t kPlanetToRecordOffset          = 0x13c;
    constexpr size_t kPlanetRecordNameBeginOffset   = 0x18;
    constexpr size_t kPlanetRecordNameEndOffset     = 0x1c;
    constexpr size_t kPlanetRecordKeyOffset         = 0x184;
}  // namespace planet

namespace gge {
    constexpr size_t kHoveredGame              = 0xf8;
    constexpr size_t kPendingGame              = 0xfc;
    constexpr size_t kGameInfo_PlanetNameBegin = 0x00;
    constexpr size_t kGameInfo_PlanetNameEnd   = 0x04;
    constexpr size_t kGameInfo_StarNameBegin   = 0x10;
    constexpr size_t kGameInfo_StarNameEnd     = 0x14;
    constexpr size_t kGameInfo_StarKey         = 0x7c;
    constexpr size_t kGameInfo_Level           = 0xa8;
    constexpr size_t kGameInfo_Saved           = 0xac;
    constexpr size_t kGameInfo_Visible         = 0xad;
}  // namespace gge

namespace star_mgr {
    constexpr size_t kStarterStarRecordsBegin   = 0xdc;
    constexpr size_t kStarterStarRecordsEnd     = 0xe0;
    constexpr size_t kSavedGameStarRecordsBegin = 0xf0;
    constexpr size_t kSavedGameStarRecordsEnd   = 0xf4;
}  // namespace star_mgr

namespace game_mode {
    constexpr uint32_t kCell     = 0x01654c00u;
    constexpr uint32_t kCreature = 0x01654c01u;
    constexpr uint32_t kTribe    = 0x01654c02u;
    constexpr uint32_t kCiv      = 0x01654c03u;
    constexpr uint32_t kSpace    = 0x01654c04u;
    constexpr uint32_t kScenario = 0x01654c05u;
}  // namespace game_mode

namespace fluid_grid {
    constexpr int32_t kMaxParticles = 1500;
    constexpr size_t  kPosOffset    = 0x00004;
    constexpr size_t  kVelOffset    = 0x04654;
    constexpr size_t  kAccelOffset  = 0x0d2f4;
    constexpr size_t  kDispOffset   = 0x11944;
}  // namespace fluid_grid

constexpr size_t kCellGfxPartPoolOffset = 0x168;

// Function pointer typedefs (x86)
using Fn_sUpdate               = void(__cdecl*)(float realDt, float simDt);
using Fn_sUpdateGame           = void(__cdecl*)(float dt);
using Fn_sUpdateCells          = void(__cdecl*)(float dt);
using Fn_ZoomUpdate            = void(__cdecl*)(float dt);
using Fn_IsCellPredatorOrPrey  = bool(__cdecl*)(cSPCell* self, cSPCell* candidate, const void* params);
using Fn_sUpdateActiveBlocks   = void(__cdecl*)(int levelKey, void* callbacksVec, uint8_t flag);
using Fn_sLoadLevel            = void(__cdecl*)(int level, int p2, int p3, int p4, bool bEditor, uint32_t p6, bool bHatch);
using Fn_CreateCell            = uint32_t(__cdecl*)(uint32_t group, const Vec3* pos, float elev, uint32_t defId, int level, float sizeScale, float size, uint8_t applyScale, const Quat* orient, int filter);
using Fn_CellKillCleanup       = void(__cdecl*)(uint32_t cellId, uint8_t dropLoot, float dt, uint8_t p4);
using Fn_CellDeathHandler      = bool(__cdecl*)(cSPCell* cell, int p2, int p3, int p4, int p5, float dt);
using Fn_CellDamageOrInteract  = bool(__cdecl*)(cSPCell* target, cSPCell* attacker, const Vec3* dir, int interactType, int p5, float dt);
using Fn_sEaten                = void(__cdecl*)(cSPCell* eater, cSPCell* eaten, int eatType);
using Fn_SetCellPosition       = void(__cdecl*)(cSPCell* cell, const Vec3* pos);
using Fn_SetCellOrientation    = void(__cdecl*)(cSPCell* cell, const Quat* quat);
using Fn_Pool_New              = uint32_t(__thiscall*)(cSPObjectPool* self);
using Fn_GetOrCreateResourceHandle = cResourceHandle*(__cdecl*)(uint32_t id, void* pTypeDef);

constexpr size_t kDatabasePackedFileSize = 0x388;
using Fn_GetResourceManager = void*(__cdecl*)();
using Fn_SporeAlloc         = void*(__cdecl*)(uint32_t size, const char* tag, int a, int b, int c, int d);
using Fn_DBPF_Ctor          = void*(__thiscall*)(void* self, const wchar_t* path, void* alloc);
using Fn_Pool_GetSafe          = void*(__thiscall*)(cSPObjectPool* self, uint32_t handle);
using Fn_Pool_Free             = void(__thiscall*)(cSPObjectPool* self, uint32_t handle);
using Fn_StarManager_Void      = void(__thiscall*)(void* starMgr);
using Fn_GGE_Update            = void(__thiscall*)(void* self, float dt1, float dt2);
using Fn_SaveGame              = bool(__thiscall*)(void* gpm, const wchar_t* filename, bool doBackup);
using Fn_GetCurrentGameMode    = uint32_t(__cdecl*)();

}  // namespace spore_mp::ga
