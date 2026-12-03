# Spore: Galactic Adventures — Cell Stage Reverse Engineering Reference (Stage 0)

Target binary: `SporebinEP1/SporeApp.exe` (Steam AppID `24720`, 25,066,744 bytes, x86, PE32, `ImageBase = 0x00400000`, `OEP = 0x011e11e1`).
Decrypted static analysis image: `analysis/images/SporeGA.analysis.bin` (`sha256 = 2e8cab41ef1030d708705a746ca38ab70ec349501bf340ef8965af8ad5de0cff`).
Base (`SporeBin/SporeApp.exe`, AppID `17390`) ↔ GA mapping (`analysis/images/ga_map.json`):
- **90,595 / 90,952** base functions are byte-identical (relocations masked) in GA (**99.61%**).
- **248 / 248** tracked `SPCellGame` functions and **52 / 52** key Cell Stage targets map identically (`unique` / `dup` / `scan`).

---

## 1. Verified GA Global Pointers & Vtables

Extracted directly from `SporeGA.analysis.bin` disassembly (`tools/verify_cell_ga.py`):

| Symbol | GA Address | Base Address | Notes / Evidence |
|---|---:|---:|---|
| `gspCellGame` | `0x016b3c04` | `0x016b3c04` | `SP::cCellGame*` (`0x00e806b8`, `0x00e7f3a0`, `0x00e74a9e`) |
| `gspCellGfx` | `0x016b3c08` | `0x016b3c08` | `SP::cCellGfx*` (`0x00e80045`, `0x00e53ae0`, `0x00e6da0b`) |
| `gspCellUI` | `0x016b3c0c` | `0x016b3c0c` | `SP::cCellUI*` (`0x00e55304`, `0x00e6f5b9`, `0x00e7f450`) |
| `gCellPosition` | `0x015a7d3c` | `0x015a7d3c` | `cSPVector3` camera/world center (`0x00e803a3`, `0x00e80525`) |
| `gCellGameExtents` | `0x016b3c88` | `0x016b3c88` | `cBoundingBox` (min `0x016b3c88`, max `0x016b3c94`; `0x00e5ce39`) |
| `gIntroState` | `0x016b3cb8` | `0x016b3cb8` | `cIntroState` (`0x00e80942`, `0x00e5ce69`) |
| `gMathRandom` | `0x01601760` | — | `EA::Random::RandomLinearCongruential` (`0x00e74b68`) |
| `gCellScaleInfos` | `0x01483b54` | — | `cCellScaleInfo[20]` (`0x00e7f4a7`), level 1000 entry at `0x01483da0` |
| `kLevelSize` | `0x01483b10` | — | `float[]` scale table (`0x00e74a67`, `0x00e6f03c`) |
| `gUILayouts[64]` | `0x016b4178` | `0x016b4178` | `cSPUILayout*[64]` (`0x00e7ff40`) |
| `gUILayoutUsed[64]` | `0x016b4278` | `0x016b4278` | `uint8_t[64]` (`0x00e7ff51`) |
| `vtable_cCellMode` | `0x01485490` | `0x01485558` | `SP::cIAppMode` vtable (`slot 15 (+0x3c)` = `0x00e80980`) |

---

## 2. Verified Base → GA Function Table & Calling Conventions

> **LTCG Warning:** MSVC 2008 `/GL` emitted custom register calling conventions for several internal TU-static helpers (`MasterPerCellDispatch`, `CellInRange_00e5cde0`, `ReleaseCellModel`, `CellPosUpdate_00e6dae0`, `cCellMessageDispatcher`). **Prefer hooking the standard `__cdecl` / `__thiscall` entry points listed below** (`sUpdate`, `sUpdateGame`, `SP_sUpdateCells`, `sUpdateActiveBlocks`, `CreateCell`, `CellKillCleanupDropLoot`, `CellDamageOrInteract`, `CellDeathHandler`, `sLoadLevel`).

| Function | Base VA | GA VA | Map | Calling Convention & Signature (GA Verified) |
|---|---:|---:|---|---|
| `SP::cCellMode::Init` | `0x00e81cf0` | `0x00e81cf0` | `unique` | `bool __thiscall (cCellMode* this, cIApp* app)` (`vtable+0x10`) |
| `SP::cCellMode::Shutdown` | `0x00e81f30` | `0x00e81f30` | `unique` | `bool __thiscall (cCellMode* this)` (`vtable+0x14`) |
| `SP::cCellMode::Activate` | `0x00e552f0` | `0x00e552f0` | `unique` | `bool __thiscall (cCellMode* this)` (`vtable+0x18`) |
| `SP::cCellMode::Deactivate` | `0x00e7fc00` | `0x00e7fc00` | `unique` | `void __thiscall (cCellMode* this)` (`vtable+0x1c`) |
| `SP::cCellMode::HandleSimulationUpdate` | `0x00e80980` | `0x00e80980` | `scan` | `void __stdcall (float realDt, float simDt)` (or `__thiscall` ignoring `this` via `ret 8`) |
| `SP::sUpdate` (`CellSimulationUpdate`) | `0x00e806b0` | `0x00e806b0` | `unique` | `void __cdecl (float realDt, float simDt)` |
| `SP::sUpdateGame` | `0x00e7f3a0` | `0x00e7f3a0` | `unique` | `void __cdecl (float dt)` |
| `SP::sLoadLevel` | `0x00e7fd00` | `0x00e7fd00` | `unique` | `void __cdecl (int level, int p2, int p3, int p4, bool bEditor, uint32_t p6, bool bHatch)` |
| `SP_sUpdateCells` | `0x00e7c8c0` | `0x00e7c8c0` | `unique` | `void __cdecl (float dt)` |
| `SP::sUpdateActiveBlocks` | `0x00e7d370` | `0x00e7d370` | `unique` | `void __cdecl (int levelKey, void* callbacksVec, uint8_t flag)` (clears via caller or `ret` — verify `ret` at `0x00e7d65a`: plain `ret`, caller does `add esp, 0xc` at `0x00e7f4bf`!) |
| `SP::sUpdateFluidParticles` | `0x00e59ee0` | `0x00e59ee0` | `unique` | `void __cdecl (float dt)` |
| `SP::sUpdateGfx` | `0x00e73f60` | `0x00e73f60` | `unique` | `void __cdecl ()` |
| `SP::sUpdateUI` | `0x00e6c9f0` | `0x00e6c9f0` | `unique` | `void __cdecl (float dt)` |
| `CellCamera_Update` | `0x00e600a0` | `0x00e600a0` | `unique` | `void __cdecl (float dt, uint8_t pausedMode)` |
| `CreateCell` (`sCreateCell`) | `0x00e74a20` | `0x00e74a20` | `unique` | `uint32_t __cdecl (uint32_t group, const Vec3* pos, float elev, uint32_t defId, int level, float sizeScale, float size, uint8_t applyScale, const Quat* orient, int filter)` |
| `CellKillCleanupDropLoot` | `0x00e780a0` | `0x00e780a0` | `unique` | `void __cdecl (uint32_t cellId, uint8_t dropLoot, float dt)` |
| `CellDeathHandler` | `0x00e7a4a0` | `0x00e7a4a0` | `unique` | `bool __cdecl (cSPCell* cell, int p2, int p3, int p4, int p5, float dt)` |
| `SP::sEaten` | `0x00e7d880` | `0x00e7d880` | `scan` | `void __cdecl (cSPCell* eater, int p2, cSPCell* eaten)` |
| `AttachEatLeakInteraction` | `0x00e7b0a0` | `0x00e7b0a0` | `unique` | `bool __cdecl (uint32_t cellA, uint32_t cellB, void* dirVec, int p4, int p5, float dt)` |
| `CellDamageOrInteract` | `0x00e7a7c0` | `0x00e7a7c0` | `unique` | `bool __cdecl (cSPCell* target, cSPCell* attacker, const Vec3* dir, int interactType, int p5, float dt)` |
| `CellAttachGfx` | `0x00e78c00` | `0x00e78c00` | `unique` | `bool __cdecl (cSPCell* cell, void* cellDef)` |
| `CellCreateGfx` | `0x00e6d8f0` | `0x00e6d8f0` | `unique` | `void __cdecl (uint32_t cellId, int flag)` |
| `SP::CellUpdateAnimation` | `0x00e6d340` | `0x00e6d340` | `unique` | `void __cdecl (cSPCell* cell, void* cellDef, float dt)` |
| `CellCollisionResponse` | `0x00e7f140` | `0x00e7f140` | `unique` | `void __cdecl (cSPCell* a, cSPCell* b, float dt)` |
| `GetCellDef` | `0x00e4cbf0` | `0x00e4cbf0` | — | `void* __cdecl (uint32_t defId, cHandleRef* outRef)` (`0x00e74a3a`, `0x00e7c90c`) |
| `cHandleRef::Ctor` | `0x00743bd0` | `0x00743bd0` | — | `void __thiscall (cHandleRef* this)` |
| `cHandleRef::Dtor` | `0x00e82130` | `0x00e82130` | — | `void __thiscall (cHandleRef* this)` |
| `cSPObjectPoolT::New` | — | `0x00b72270` | — | `uint32_t __thiscall (cSPObjectPool* this)` |
| `cSPObjectPoolT::GetSafe` | `0x00b721d0` | `0x00b722e0` | `unique` | `void* __thiscall (cSPObjectPool* this, uint32_t handle)` |
| `cSPObjectPoolT::Get` | `0x00b72210` | `0x00b72320` | `unique` | `void* __thiscall (cSPObjectPool* this, uint32_t handle)` |
| `cSPObjectPoolT::Next` | `0x00b72230` | `0x00b72340` | `unique` | `void* __thiscall (cSPObjectPool* this, int* pIter)` |
| `cSPObjectPoolT::Free` | `0x00b72260` | `0x00b72370` | `scan` | `void __thiscall (cSPObjectPool* this, uint32_t handle)` |
| `cSPObjectPoolT::Begin` | `0x00e31100` | `0x00e310c0` | `dup` | `int __thiscall (cSPObjectPool* this)` (returns `0`) |
| **Custom-ABI (Do Not Hook Directly)** | | | | |
| `MasterPerCellDispatch` | `0x00e7a190` | `0x00e7a190` | `unique` | `ECX = cSPCell*`, `EAX = cCellDef*`, stack `float dt`, caller `add esp, 4` (`0x00e7ca47`) |
| `CritterSync` | `0x00e6f5b0` | `0x00e6f5b0` | `unique` | `EAX = CritterWindow*`, stack `float dt` |
| `ReleaseCellModel` | `0x00e66010` | `0x00e66010` | `unique` | `EAX = uint32_t cellId`, stack `int flag` |
| `CellInRange` | `0x00e5cde0` | `0x00e5cde0` | — | `EAX = cSPCell*`, returns `bool` (`true` = out of range) |
| `cCellMessageDispatcher` | `0x00e7ba30` | `0x00e7ba30` | `unique` | `EAX = cCellMessage*`, stack `float dt` |

---

## 3. Verified Retail Struct Offsets (Resolving `cCellGame.h` & `cSPCell.h` Conflicts)

### 3.1 `cSPObjectPool` (`0x1c` bytes)
Verified from `0x00b72270`, `0x00b722e0`, `0x00b72320`, `0x00b72340`, `0x00b72370`:
- `+0x00`: `void* mpData`
- `+0x04`: `int32_t mFirstFree`
- `+0x08`: `uint32_t mGeneration` (incremented on `New`, shifted `<< 16` into handle)
- `+0x0c`: `int32_t mCount`
- `+0x10`: `int32_t mMaxUsed`
- `+0x14`: `int32_t mStride` (`0x398` for `cSPCell`)
- `+0x18`: `int32_t mCapacity`

### 3.2 `SP::cCellGame` (at `[0x016b3c04]`)
Resolves the 4 conflicts in `src/game/include/SP/cCellGame.h` (where dev-PDB re-lay had shifted fields):
- `+0x01c`: `cSPObjectPool mCells` (`4096` slots, stride `0x398`)
- `+0x038`: `cSPObjectPool mGridSquares` (`512` slots, active block/effect records)
- `+0x054`: `cSPObjectPool mInteractions` (`cCellMessage` / update event pool)
- `+0x08c`: `cSPObjectPool mAttachments` / `mLinkPool` (`2048` slots)
- `+0x0a8`: `cSPObjectPool mContacts` (`2048` slots)
- `+0x40fc`: `uint32_t mForegroundGroup` (player's foreground layer group ID — *not* the avatar cell handle!)
- `+0x4100`: `uint32_t mBackgroundGroup` (background layer group ID)
- `+0x4104`: `void* mpFluidParticles` *(resolved: `cCellGame.h` said `0x40ec` / view said `0x4108`, GA uses `0x4104` at `0x00e7f4ca`, `0x00e7fe48`, `0x00e74fee`)*
- `+0x4108`: `void* mpFluidGrid` *(resolved: accessed at `0x00e7c12f` & `0x00e5a4a8` for fluid node positions)*
- `+0x410c`: `bool mbEditor` *(resolved: `0x00e80871`, `0x00e80141`)*
- `+0x4110`: `uint32_t mUnknown4110`
- `+0x411c`: `uint32_t mAvatarCellIndex` *(resolved: active local player `cSPCell` handle, verified at `0x00e7f3a5`, `0x00e7a234`, `0x00e7a2f9`, `0x00e7a4c5`, `0x00e7d895`)*
- `+0x4128`: `eastl::vector<pair>` (`mCallbacks` / active block keys, `0x00e7f4b2`, `0x00e80021`)
- `+0x514c`: `float mfExtentHalf`
- `+0x5150`: `float mfExtentHalf2`
- `+0x5158`: `int32_t mState` (`3` / `5` checked in `CellDeathHandler`)
- `+0x515c`: `int32_t mPausedState` (`0` = running, nonzero = paused)
- `+0x5160`: `int32_t mFrameCount`
- `+0x5169`: `bool mbFlag5169`
- `+0x516c`: `uint32_t mFlag516c`
- `+0x5190`: `cSerializableData* mpSerializableData` *(resolved: `0x00e80816`, `0x00e7f470`)*
  - `cSerializableData + 0x10`: `ResourceKey mIntroKey` (`12` bytes)
  - `cSerializableData + 0x1c`: `int32_t mLevel` (food/evolution points)
  - `cSerializableData + 0x74`: `int32_t mClockMs`
  - `cSerializableData + 0x7c`: `int32_t mMode` (`0`, `1`, `2`, ...)
  - `cSerializableData + 0xe8`: `bool mGoldyFlag` (`0x00e7d8a7`)
- `+0x5194`: `uint32_t mGatherHandle`
- `+0x51b0`: `uint32_t mSpecialCellId`
- `+0x51b4`: `int32_t mSpecialState`
- `+0x51d4`: `uint32_t mGatherCellId`
- `+0x51d8`: `bool mbReloadLevel`
- `+0x51d9`: `bool mbHatch`
- `+0x51da`: `bool mbFlag51da`
- `+0x51db`: `bool mbFreezePlayerCell` (if `1`, skips `mAvatarCellIndex` in `MasterPerCellDispatch`)
- `+0x51e0`: `int32_t mUpdateState` (`0` = normal, `1` = win, `2` = quit)

### 3.3 `SP::cSPCell` (`0x398` bytes)
Verified from `CreateCell` (`0x00e74a20`), `SP_sUpdateCells` (`0x00e7c8c0`), `MasterPerCellDispatch` (`0x00e7a190`), `CellAbilityStep` (`0x00e7c080`), `CellDamageOrInteract` (`0x00e7a7c0`):
- `+0x000`: `uint32_t id` (pool handle)
- `+0x004`: `uint8_t mActive` (`mAtDestination` / active flag)
- `+0x008`: `Vec3 mDestination` (`float x, y, z`)
- `+0x014`: `Quat mDesiredOrientation` (`float x, y, z, w`)
- `+0x048`: `cSPTransform mTransform`
  - `+0x048`: `uint16_t mFlags` (`|= 4` translation dirty, `|= 2` rotation dirty)
  - `+0x04a`: `uint16_t mModificationCount`
  - `+0x04c`: `Vec3 mTranslation` *(world position!)*
  - `+0x058`: `float mScale`
  - `+0x05c`: `float mRotation[9]` (`3x3` matrix, `0x05c..0x080`)
- `+0x080`: `float mRelativeElevation`
- `+0x084`: `Vec3 mPrevPosition`
- `+0x090`: `Vec3 mVelocity`
- `+0x0a0`: `float mAlpha`
- `+0x0a4`: `float mDesiredAlpha`
- `+0x0a8`: `float mScaleSpeed`
- `+0x0ac`: `float mScaleSpeedMax`
- `+0x0b4`: `float mDesiredScale`
- `+0x0b8`: `float mMass`
- `+0x0bc`: `float mInvMass`
- `+0x0fc`: `ResourceKey mCreatureKey` (`12` bytes, shifted `+0x28` vs dev header `0x0d4`)
- `+0x108`: `uint32_t mDefId` (definition ID passed to `GetCellDef`)
- `+0x110`: `uint8_t mFlag110`
- `+0x111`: `uint8_t mInvulnerable` (`0x00e7a7f5`)
- `+0x112`: `uint8_t mDead` (`0x00e7a1f6`, `0x00e7a4a8`)
- `+0x113`: `uint8_t mDying` (`0x00e7a4b4`, `0x00e7a512`)
- `+0x114`: `uint8_t mEaten` (`0x00e7d997`)
- `+0x16c`: `uint8_t mSkipDispatch` (**checked at `0x00e7a218`! Setting `1` bypasses AI & `CritterSync` inside `MasterPerCellDispatch`**)
- `+0x178`: `uint8_t mInInteraction` (`0x00e7b0e2`)
- `+0x17c`: `uint8_t mNoDamage17c` (`0x00e7a7ed`)
- `+0x18c`: `int32_t mAnimState` (state machine `0`, `8`, `0xa`, `0x12..0x14`, `0x28`, `0x30`, `0x32`, `0x33`)
- `+0x1c4`: `Vec3 mAngularVelocity`
- `+0x1d0`: `float mEvalTimer`
- `+0x244`: `int32_t mHP` (initialized to `6` in `CreateCell` at `0x00e74efd`, decremented in `CellDamageOrInteract` at `0x00e7a84e`)
- `+0x248`: `uint32_t mGfxID` (`cPartGfx` pool handle in `gspCellGfx + 0x168`)
- `+0x24c`: `int32_t mTessellation`
- `+0x250`: `int32_t mNumNodes`
- `+0x254`: `int32_t mNodeIndices[64]`
- `+0x354`: `uint8_t mNeverOutOfRange`
- `+0x358`: `int32_t mSourceLevel`
- `+0x35c`: `uint32_t mGroup` (`mForegroundGroup` / `mBackgroundGroup`)
- `+0x360`: `int32_t mSAPHandle`
- `+0x364`: `int32_t mFluidHandle` (`-1` if not registered)
- `+0x36c`: `uint32_t mParentAttachment`
- `+0x370`: `uint32_t mLinkHandle`

---

## 4. Sandbox/PvP Multiplayer Architecture (Ready for Stage 1)

1. **Simulation Tick Hook**: Hook `SP::sUpdate` (`0x00e806b0`, `__cdecl(float, float)`) to drive network `ENet` polling, state interpolation, and ImGui/debug state sync.
2. **Remote Player Spawn**: Call `CreateCell` (`0x00e74a20`) with `group = gspCellGame->mForegroundGroup`, `defId` = remote player's creature/cell def (or synced custom creature key), `level`, `sizeScale`, `applyScale = 1`, `filter = -1`. Save the returned `uint32_t cellId`.
3. **Suppressing AI on Remote Cells (Keeping Physics, Animations, Collisions & PvP)**:
   Hook `SP_sUpdateCells` (`0x00e7c8c0`, `__cdecl(float dt)`). Before calling original `SP_sUpdateCells` (or via a lightweight pre-pass over `remotePlayerCellIds`):
   - Set `remoteCell->mSkipDispatch = 1` (`+0x16c`) so `MasterPerCellDispatch` (`0x00e7a190`) skips AI steering and `CritterSync`, while `SP_sUpdateCells` STILL runs `CellAttachGfx`, `CellUpdateAnimation`, `CellAbilityStep`, `CellPosUpdate`, and `CellStep`!
   - Interpolate `remoteCell->mTransform.mTranslation` (`+0x4c`), `mRotation` (`+0x5c`), `mVelocity` (`+0x90`), `mScale` (`+0x58`), `mDesiredScale` (`+0xb4`), `mAnimState` (`+0x18c`), and increment `mTransform.mModificationCount` (`+0x4a`) + set `mFlags |= 6`.
4. **PvP Damage & Death**:
   Hook `CellDamageOrInteract` (`0x00e7a7c0`) and `CellDeathHandler` (`0x00e7a4a0`) — both clean `__cdecl` — to authorize/broadcast PvP hits, HP updates, bites, electric shock, poison, and respawns.
5. **World/Block Sync (v0.3)**:
   Hook `SP::sUpdateActiveBlocks` (`0x00e7d370`, `__cdecl`) to suppress local random NPC/food spawning on clients while letting the host replicate world entities.
