#include "cell_asset_cache.h"
#include "core/hooks.h"
#include "core/log.h"
#include "net/protocol.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <cstring>
#include <cwchar>

namespace spore_mp::game::assets {
namespace {

wchar_t g_cachePkgPath[MAX_PATH] = {};
void* g_cacheDb = nullptr;
bool g_registeredInManager = false;
bool g_cacheInitFailed = false;

constexpr uint32_t kTypeAnimatedCell = 0x3d97a8e4u;
constexpr uint32_t kTypeCellModel    = 0x0f43029au;
constexpr uint32_t kTypeCellProp     = 0x00b1b104u;  // GraphicsCache bake manifest .prop
constexpr uint32_t kTypeBakedMesh    = 0x00e6bce5u;  // GraphicsCache baked .rw4 cell mesh
constexpr uint32_t kTypeBakedTex     = 0x2f4e681cu;  // GraphicsCache baked .rw4 skin texture
constexpr uint32_t kBundleMagic      = 0x4B424C43u;  // "CLBK"
constexpr uint32_t kCellCoreSubTypes[] = {
    0x0f43029au,  // .cll
    0x030bdee3u,  // .summary
    0x1a99b06bu,  // .pollen_metadata
    0x02d5c9afu,  // .bem
};

template <typename T>
inline T VSlot(void* obj, size_t slotIndex) {
    auto** vtbl = *reinterpret_cast<void***>(obj);
    return reinterpret_cast<T>(vtbl[slotIndex]);
}

// EA::ResourceMan::Manager vtable (GA 0x01436c70)
using Fn_Mgr_RegisterDatabase = uint8_t(__thiscall*)(void* mgr, uint8_t add, void* db, int priority);
using Fn_Mgr_FindDatabase     = void*(__thiscall*)(void* mgr, const ga::ResourceKey* key);

// EA::ResourceMan::Database / DatabasePackedFile vtable (GA 0x01436938)
using Fn_Db_Init        = uint8_t(__thiscall*)(void* db);
using Fn_Db_Open        = uint8_t(__thiscall*)(void* db, int access, int mode, uint8_t autoOpen);
using Fn_Db_Close       = uint8_t(__thiscall*)(void* db);
using Fn_Db_Flush       = uint8_t(__thiscall*)(void* db);
using Fn_Db_OpenRecord  = uint8_t(__thiscall*)(void* db,
                                             const ga::ResourceKey* key,
                                             void** ppRecord,
                                             int access,
                                             int cd,
                                             int share,
                                             void* pInfo);
using Fn_Db_CloseRecord = uint8_t(__thiscall*)(void* db, void* pRecord);

// EA::ResourceMan::Record vtable
using Fn_Rec_GetStream  = void*(__thiscall*)(void* rec);

// EA::IO::IStream vtable
using Fn_Stream_GetSize     = uint32_t(__thiscall*)(void* s);
using Fn_Stream_SetPosition = uint8_t(__thiscall*)(void* s, int32_t pos, int32_t posType);
using Fn_Stream_Read        = uint32_t(__thiscall*)(void* s, void* buf, uint32_t count);
using Fn_Stream_Write       = uint8_t(__thiscall*)(void* s, const void* buf, uint32_t count);

void* GetResourceManagerSafe() {
    auto fn = reinterpret_cast<ga::Fn_GetResourceManager>(RebaseGameAddr(ga::addr::GetResourceManager));
    return fn ? fn() : nullptr;
}

bool EnsureCachePackageMounted(void* mgr) {
    if (g_cacheDb && g_registeredInManager) return true;
    if (g_cacheInitFailed || !mgr || g_cachePkgPath[0] == L'\0') return false;

    if (!g_cacheDb) {
        // Delete any stale per-PID DBPF remnant before creating a clean netcache_<pid>.package
        DeleteFileW(g_cachePkgPath);

        auto allocFn = reinterpret_cast<ga::Fn_SporeAlloc>(RebaseGameAddr(ga::addr::SporeAlloc));
        auto ctorFn = reinterpret_cast<ga::Fn_DBPF_Ctor>(RebaseGameAddr(ga::addr::DatabasePackedFile_Ctor));
        if (!allocFn || !ctorFn) {
            g_cacheInitFailed = true;
            return false;
        }

        void* mem = allocFn(static_cast<uint32_t>(ga::kDatabasePackedFileSize), "netcache", 0, 0, 0, 0);
        if (!mem) {
            LogMsg("[Assets] SporeAlloc(%u) returned null", static_cast<unsigned>(ga::kDatabasePackedFileSize));
            g_cacheInitFailed = true;
            return false;
        }
        std::memset(mem, 0, ga::kDatabasePackedFileSize);

        void* db = ctorFn(mem, g_cachePkgPath, nullptr);
        if (!db || !*reinterpret_cast<void**>(db)) {
            LogMsg("[Assets] DatabasePackedFile_Ctor failed");
            g_cacheInitFailed = true;
            return false;
        }

        auto initFn = VSlot<Fn_Db_Init>(db, 1);
        if (!initFn || !initFn(db)) {
            LogMsg("[Assets] DatabasePackedFile::Init failed");
            g_cacheInitFailed = true;
            return false;
        }

        // Open(access=3 ReadWrite, mode=2 CreateAlways, autoOpen=0)
        auto openFn = VSlot<Fn_Db_Open>(db, 6);
        if (!openFn || !openFn(db, 3, 2, 0)) {
            LogMsg("[Assets] DatabasePackedFile::Open(RW, CreateAlways) failed for %ls", g_cachePkgPath);
            g_cacheInitFailed = true;
            return false;
        }

        g_cacheDb = db;
    }

    if (!g_registeredInManager && g_cacheDb) {
        auto regFn = VSlot<Fn_Mgr_RegisterDatabase>(mgr, 20);
        if (!regFn || !regFn(mgr, 1, g_cacheDb, 50000)) {
            LogMsg("[Assets] Manager::RegisterDatabase(priority=50000) failed");
            g_cacheInitFailed = true;
            return false;
        }
        g_registeredInManager = true;
        LogMsg("[Assets] Mounted writable netcache DBPF: %ls", g_cachePkgPath);
    }

    return g_registeredInManager;
}

bool ReadFromDatabasePOD(void* db, const ga::ResourceKey* key, uint8_t* dst, uint32_t dstCap, uint32_t* outSize) {
    *outSize = 0;
    if (!db || !key) return false;

    void* rec = nullptr;
    auto openRecFn = VSlot<Fn_Db_OpenRecord>(db, 13);
    auto closeRecFn = VSlot<Fn_Db_CloseRecord>(db, 15);
    if (!openRecFn || !closeRecFn) return false;

    // access=1 (Read), creationDisposition=6 (OpenExisting), share=1
    if (!openRecFn(db, key, &rec, 1, 6, 1, nullptr) || !rec) {
        return false;
    }

    bool ok = false;
    auto getStreamFn = VSlot<Fn_Rec_GetStream>(rec, 6);
    void* stream = getStreamFn ? getStreamFn(rec) : nullptr;
    if (stream) {
        auto getSizeFn = VSlot<Fn_Stream_GetSize>(stream, 7);
        auto setPosFn  = VSlot<Fn_Stream_SetPosition>(stream, 10);
        auto readFn    = VSlot<Fn_Stream_Read>(stream, 12);
        if (getSizeFn && setPosFn && readFn) {
            const uint32_t sz = getSizeFn(stream);
            *outSize = sz;
            if (sz > 0 && sz <= dstCap && dst != nullptr) {
                setPosFn(stream, 0, 0);
                const uint32_t got = readFn(stream, dst, sz);
                ok = (got == sz);
            }
        }
    }

    // CloseRecord internally invokes pRecord->Release(); do not release rec again.
    closeRecFn(db, rec);
    return ok;
}

bool WriteToCacheDatabasePOD(void* db, const ga::ResourceKey* key, const uint8_t* data, uint32_t size, bool doFlush) {
    if (!db || !key || !data || size == 0) return false;

    void* rec = nullptr;
    auto openRecFn  = VSlot<Fn_Db_OpenRecord>(db, 13);
    auto closeRecFn = VSlot<Fn_Db_CloseRecord>(db, 15);
    auto flushFn    = VSlot<Fn_Db_Flush>(db, 9);
    if (!openRecFn || !closeRecFn) return false;

    // access=3 (ReadWrite), creationDisposition=2 (CreateAlways), share=1
    if (!openRecFn(db, key, &rec, 3, 2, 1, nullptr) || !rec) {
        return false;
    }

    bool ok = false;
    auto getStreamFn = VSlot<Fn_Rec_GetStream>(rec, 6);
    void* stream = getStreamFn ? getStreamFn(rec) : nullptr;
    if (stream) {
        auto setPosFn = VSlot<Fn_Stream_SetPosition>(stream, 10);
        auto writeFn  = VSlot<Fn_Stream_Write>(stream, 14);
        if (setPosFn && writeFn) {
            setPosFn(stream, 0, 0);
            ok = (writeFn(stream, data, size) != 0);
        }
    }

    // CloseRecord internally invokes pRecord->Release(); do not release rec again.
    closeRecFn(db, rec);
    if (ok && doFlush && flushFn) {
        flushFn(db);
    }
    return ok;
}

bool FlushCacheDatabasePOD(void* db) {
    if (!db) return false;
    auto flushFn = VSlot<Fn_Db_Flush>(db, 9);
    return flushFn ? (flushFn(db) != 0) : false;
}

bool HasRawResource(void* mgr, const ga::ResourceKey& rawKey) {
    if (!mgr) return false;
    auto findDbFn = VSlot<Fn_Mgr_FindDatabase>(mgr, 22);
    return findDbFn && findDbFn(mgr, &rawKey) != nullptr;
}

bool ReadRawResource(void* mgr, const ga::ResourceKey& rawKey, std::vector<uint8_t>& outBytes) {
    outBytes.clear();
    if (!mgr) return false;
    auto findDbFn = VSlot<Fn_Mgr_FindDatabase>(mgr, 22);
    if (!findDbFn) return false;
    void* db = findDbFn(mgr, &rawKey);
    if (!db) return false;

    outBytes.resize(net::kMaxCellAssetBytes);
    uint32_t actualSize = 0;
    const bool ok = ReadFromDatabasePOD(db, &rawKey, outBytes.data(),
                                        static_cast<uint32_t>(outBytes.size()), &actualSize);
    if (!ok || actualSize == 0 || actualSize > net::kMaxCellAssetBytes) {
        outBytes.clear();
        return false;
    }
    outBytes.resize(actualSize);
    return true;
}

void ShutdownAssetCachePOD() {
    if (!g_cacheDb) return;
    __try {
        void* mgr = GetResourceManagerSafe();
        if (mgr && g_registeredInManager) {
            auto regFn = VSlot<Fn_Mgr_RegisterDatabase>(mgr, 20);
            if (regFn) regFn(mgr, 0, g_cacheDb, 0);
        }
        g_registeredInManager = false;
        auto closeFn = VSlot<Fn_Db_Close>(g_cacheDb, 7);
        if (closeFn) closeFn(g_cacheDb);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_registeredInManager = false;
    }
    g_cacheDb = nullptr;
    if (g_cachePkgPath[0] != L'\0') {
        DeleteFileW(g_cachePkgPath);
    }
}

}  // namespace

void InitAssetCacheDir(const wchar_t* dllPath) {
    wchar_t baseDir[MAX_PATH] = {};
    if (dllPath && dllPath[0] != L'\0') {
        wcsncpy_s(baseDir, dllPath, _TRUNCATE);
        wchar_t* slash = wcsrchr(baseDir, L'\\');
        if (!slash) slash = wcsrchr(baseDir, L'/');
        if (slash) {
            *slash = L'\0';
        }
    }
    if (baseDir[0] == L'\0') {
        GetCurrentDirectoryW(MAX_PATH, baseDir);
    }

    wchar_t profDir[MAX_PATH] = {};
    swprintf_s(profDir, L"%ls\\profiles", baseDir);
    CreateDirectoryW(profDir, nullptr);

    swprintf_s(g_cachePkgPath, L"%ls\\netcache_%lu.package", profDir, GetCurrentProcessId());
    g_cacheInitFailed = false;
    LogMsg("[Assets] Netcache DBPF path prepared: %ls", g_cachePkgPath);
}

void ShutdownAssetCache() {
    ShutdownAssetCachePOD();
}

bool HasResource(const ga::ResourceKey& key) {
    if (key.instanceID == 0 && key.typeID == 0 && key.groupID == 0) return false;
    void* mgr = GetResourceManagerSafe();
    if (!mgr) return false;
    if (key.typeID == kTypeAnimatedCell) {
        return HasRawResource(mgr, ga::ResourceKey{key.instanceID, kTypeCellModel, key.groupID});
    }
    return HasRawResource(mgr, key);
}

bool ReadResourceBytes(const ga::ResourceKey& key, std::vector<uint8_t>& outBytes) {
    outBytes.clear();
    if (key.instanceID == 0 && key.typeID == 0 && key.groupID == 0) return false;

    void* mgr = GetResourceManagerSafe();
    if (!mgr) return false;

    if (key.typeID != kTypeAnimatedCell) {
        return ReadRawResource(mgr, key, outBytes);
    }

    struct SubRec {
        uint32_t typeID;
        uint32_t groupID;
        std::vector<uint8_t> bytes;
    };

    std::vector<SubRec> records;
    bool hasModel = false;
    for (uint32_t subType : kCellCoreSubTypes) {
        std::vector<uint8_t> tmp;
        if (ReadRawResource(mgr, ga::ResourceKey{key.instanceID, subType, key.groupID}, tmp)) {
            if (subType == kTypeCellModel) {
                hasModel = true;
            }
            records.push_back(SubRec{subType, key.groupID, std::move(tmp)});
        }
    }
    if (!hasModel || records.empty()) {
        return false;
    }

    struct BakedSpec {
        uint32_t typeID;
        uint32_t groupID;
    };
    const BakedSpec bakedSpecs[] = {
        {kTypeBakedMesh, 0x40617100u},      // LOD0 baked .rw4 mesh
        {kTypeBakedMesh, key.groupID + 1u}, // LOD1 baked .rw4 mesh (0x40616201)
        {kTypeBakedMesh, key.groupID + 2u}, // LOD2 baked .rw4 mesh (0x40616202)
        {kTypeBakedTex,  0x40612900u},      // baked diffuse texture
        {kTypeBakedTex,  0x40612901u},      // baked normal/spec texture
    };
    bool hasBakedMesh = false;
    for (const auto& bs : bakedSpecs) {
        std::vector<uint8_t> tmp;
        if (ReadRawResource(mgr, ga::ResourceKey{key.instanceID, bs.typeID, bs.groupID}, tmp)) {
            if (bs.typeID == kTypeBakedMesh) {
                hasBakedMesh = true;
            }
            records.push_back(SubRec{bs.typeID, bs.groupID, std::move(tmp)});
        }
    }
    if (hasBakedMesh) {
        std::vector<uint8_t> tmp;
        if (ReadRawResource(mgr, ga::ResourceKey{key.instanceID, kTypeCellProp, key.groupID}, tmp)) {
            records.push_back(SubRec{kTypeCellProp, key.groupID, std::move(tmp)});
        }
    }

    auto computeSize = [&records]() -> size_t {
        size_t total = 8;
        for (const auto& r : records) {
            total += 12 + r.bytes.size();
        }
        return total;
    };

    auto purgeCellProp = [&records, &hasBakedMesh]() {
        for (size_t i = records.size(); i > 0; --i) {
            if (records[i - 1].typeID == kTypeCellProp) {
                records.erase(records.begin() + static_cast<ptrdiff_t>(i - 1));
            }
        }
        hasBakedMesh = false;
    };

    while (computeSize() > net::kMaxCellAssetBytes) {
        bool dropped = false;
        for (size_t i = records.size(); i > 0; --i) {
            const uint32_t t = records[i - 1].typeID;
            if (t != kTypeCellModel && t != 0x030bdee3u) {
                records.erase(records.begin() + static_cast<ptrdiff_t>(i - 1));
                if (t == kTypeBakedMesh || t == kTypeBakedTex || t == kTypeCellProp) {
                    purgeCellProp();
                }
                dropped = true;
                break;
            }
        }
        if (!dropped) {
            return false;
        }
    }

    const size_t totalSize = computeSize();
    outBytes.resize(totalSize);
    const uint32_t magic = kBundleMagic;
    const uint32_t count = static_cast<uint32_t>(records.size());
    std::memcpy(outBytes.data(), &magic, 4);
    std::memcpy(outBytes.data() + 4, &count, 4);

    size_t off = 8;
    for (const auto& r : records) {
        const uint32_t recSize = static_cast<uint32_t>(r.bytes.size());
        std::memcpy(outBytes.data() + off, &r.typeID, 4);
        std::memcpy(outBytes.data() + off + 4, &r.groupID, 4);
        std::memcpy(outBytes.data() + off + 8, &recSize, 4);
        std::memcpy(outBytes.data() + off + 12, r.bytes.data(), recSize);
        off += 12 + recSize;
    }

    LogMsg("[Assets] Packed %u sub-records (%zu bytes, bakedMesh=%d) for cell inst=0x%08x group=0x%08x",
           count, outBytes.size(), hasBakedMesh ? 1 : 0, key.instanceID, key.groupID);
    return true;
}

bool InstallRemoteResource(const ga::ResourceKey& key, const uint8_t* data, uint32_t size) {
    if (!data || size == 0 || size > net::kMaxCellAssetBytes) return false;
    if (key.instanceID == 0 && key.typeID == 0 && key.groupID == 0) return false;

    void* mgr = GetResourceManagerSafe();
    if (!mgr) return false;
    if (!EnsureCachePackageMounted(mgr) || !g_cacheDb) return false;

    uint32_t magic = 0;
    if (size >= 8) {
        std::memcpy(&magic, data, 4);
    }

    if (magic == kBundleMagic) {
        uint32_t count = 0;
        std::memcpy(&count, data + 4, 4);
        if (count == 0 || count > 32) {
            LogMsg("[Assets] Rejected invalid CLBK bundle (count=%u, size=%u)", count, size);
            return false;
        }

        bool bundleHasBakedMesh = false;
        size_t scanOff = 8;
        for (uint32_t i = 0; i < count; ++i) {
            if (scanOff + 12 > size) {
                LogMsg("[Assets] Truncated CLBK bundle header at rec %u/%u", i, count);
                return false;
            }
            uint32_t recType = 0;
            uint32_t recSize = 0;
            std::memcpy(&recType, data + scanOff, 4);
            std::memcpy(&recSize, data + scanOff + 8, 4);
            if (recSize == 0 || recSize > (size - (scanOff + 12))) {
                LogMsg("[Assets] Invalid CLBK record size %u at rec %u/%u", recSize, i, count);
                return false;
            }
            if (recType == kTypeBakedMesh) {
                bundleHasBakedMesh = true;
            }
            scanOff += 12 + recSize;
        }

        size_t off = 8;
        uint32_t installedCount = 0;
        bool installedModel = false;
        for (uint32_t i = 0; i < count; ++i) {
            uint32_t recType = 0;
            uint32_t recGroup = 0;
            uint32_t recSize = 0;
            std::memcpy(&recType, data + off, 4);
            std::memcpy(&recGroup, data + off + 4, 4);
            std::memcpy(&recSize, data + off + 8, 4);
            const uint8_t* recData = data + off + 12;
            if (recType == kTypeCellProp && !bundleHasBakedMesh) {
                off += 12 + recSize;
                continue;
            }
            const ga::ResourceKey subKey{key.instanceID, recType, recGroup};
            if (WriteToCacheDatabasePOD(g_cacheDb, &subKey, recData, recSize, false)) {
                ++installedCount;
                if (recType == kTypeCellModel) {
                    installedModel = true;
                }
            }
            off += 12 + recSize;
        }

        if (installedCount > 0) {
            FlushCacheDatabasePOD(g_cacheDb);
        }
        LogMsg("[Assets] Installed %u/%u sub-records (%u bytes, model=%d, bakedMesh=%d) into netcache for inst=0x%08x group=0x%08x",
               installedCount, count, size, installedModel ? 1 : 0, bundleHasBakedMesh ? 1 : 0, key.instanceID, key.groupID);
        return installedCount > 0;
    }

    const bool ok = WriteToCacheDatabasePOD(g_cacheDb, &key, data, size, true);
    if (ok) {
        LogMsg("[Assets] Installed %u bytes into netcache for key=(0x%08x, 0x%08x, 0x%08x)",
               size, key.instanceID, key.typeID, key.groupID);
    } else {
        LogMsg("[Assets] Failed to write %u bytes into netcache for key=(0x%08x, 0x%08x, 0x%08x)",
               size, key.instanceID, key.typeID, key.groupID);
    }
    return ok;
}

}  // namespace spore_mp::game::assets
