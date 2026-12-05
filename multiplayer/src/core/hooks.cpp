#include "core/hooks.h"
#include "core/log.h"
#include "game/cell_inspector.h"
#include "game/cell_stage_abi.h"
#include "game/cell_sync.h"
#include "net/galaxy_template.h"
#include "net/net_manager.h"

#include <MinHook.h>
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <cwctype>
#include <string>

namespace spore_mp {

namespace {

std::atomic<bool> g_mhInitialized{false};
std::atomic<bool> g_cellHooksInstalled{false};
std::atomic<uint64_t> g_updateCalls{0};
std::atomic<uint64_t> g_updateCellsCalls{0};
std::atomic<uint64_t> g_damageEvents{0};
std::atomic<uint64_t> g_deathEvents{0};

HANDLE g_slotMutex = nullptr;
std::wstring g_profileRoamingDir;
std::wstring g_profileLocalDir;
std::wstring g_profileDocsDir;
std::atomic<bool> g_loggedRoamingRedirect{false};
std::atomic<bool> g_loggedLocalRedirect{false};
std::atomic<bool> g_loggedDocsRedirect{false};
std::atomic<int>  g_offlineDnsLogs{0};

constexpr int kCsidlPersonal     = 0x0005;
constexpr int kCsidlAppData      = 0x001a;
constexpr int kCsidlLocalAppData = 0x001c;

using Fn_CreateMutexA     = HANDLE(WINAPI*)(LPSECURITY_ATTRIBUTES, BOOL, LPCSTR);
using Fn_CreateMutexW     = HANDLE(WINAPI*)(LPSECURITY_ATTRIBUTES, BOOL, LPCWSTR);
using Fn_SHGetFolderPathW = HRESULT(WINAPI*)(HWND, int, HANDLE, DWORD, LPWSTR);
using Fn_getaddrinfo      = int(WSAAPI*)(PCSTR, PCSTR, const ADDRINFOA*, PADDRINFOA*);
using Fn_gethostbyname    = hostent*(WSAAPI*)(const char*);

Fn_CreateMutexA     g_origCreateMutexA     = nullptr;
Fn_CreateMutexW     g_origCreateMutexW     = nullptr;
Fn_SHGetFolderPathW g_origSHGetFolderPathW = nullptr;
Fn_getaddrinfo      g_origGetAddrInfo      = nullptr;
Fn_gethostbyname    g_origGetHostByName    = nullptr;

ga::Fn_sUpdate              g_origUpdate = nullptr;
ga::Fn_sUpdateCells         g_origUpdateCells = nullptr;
ga::Fn_sLoadLevel           g_origLoadLevel = nullptr;
ga::Fn_CellDamageOrInteract g_origDamageOrInteract = nullptr;
ga::Fn_CellDeathHandler     g_origDeathHandler = nullptr;
ga::Fn_sEaten               g_origSEaten = nullptr;
ga::Fn_ZoomUpdate           g_origZoomUpdate = nullptr;
ga::Fn_IsCellPredatorOrPrey g_origIsCellPredator = nullptr;
ga::Fn_IsCellPredatorOrPrey g_origIsCellPrey = nullptr;
ga::Fn_StarManager_Void     g_origStarManagerReadDB = nullptr;
ga::Fn_StarManager_Void     g_origStarManagerGenStarter = nullptr;
ga::Fn_GGE_Update           g_origGgeUpdate = nullptr;

bool ContainsCaseInsensitiveA(const char* hay, const char* needle) {
    if (!hay || !needle) return false;
    std::string h(hay);
    std::string n(needle);
    for (char& c : h) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    for (char& c : n) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return h.find(n) != std::string::npos;
}

bool ContainsCaseInsensitiveW(const wchar_t* hay, const wchar_t* needle) {
    if (!hay || !needle) return false;
    std::wstring h(hay);
    std::wstring n(needle);
    for (wchar_t& c : h) c = static_cast<wchar_t>(std::towlower(c));
    for (wchar_t& c : n) c = static_cast<wchar_t>(std::towlower(c));
    return h.find(n) != std::wstring::npos;
}

HANDLE WINAPI Hook_CreateMutexA(LPSECURITY_ATTRIBUTES sa, BOOL initialOwner, LPCSTR name) {
    if (name && ContainsCaseInsensitiveA(name, "spore")) {
        std::string scoped = std::string(name) + "_mp_" + std::to_string(GetCurrentProcessId());
        LogMsg("[Mutex] Redirected CreateMutexA('%s' -> '%s')", name, scoped.c_str());
        return g_origCreateMutexA(sa, initialOwner, scoped.c_str());
    }
    return g_origCreateMutexA(sa, initialOwner, name);
}

HANDLE WINAPI Hook_CreateMutexW(LPSECURITY_ATTRIBUTES sa, BOOL initialOwner, LPCWSTR name) {
    if (name && ContainsCaseInsensitiveW(name, L"spore")) {
        std::wstring scoped = std::wstring(name) + L"_mp_" + std::to_wstring(GetCurrentProcessId());
        LogMsg("[Mutex] Redirected CreateMutexW (pid=%lu)", GetCurrentProcessId());
        return g_origCreateMutexW(sa, initialOwner, scoped.c_str());
    }
    return g_origCreateMutexW(sa, initialOwner, name);
}

bool IsBlockedSporeOnlineHost(const char* name) {
    if (!name || !*name) return false;
    return ContainsCaseInsensitiveA(name, "spore.com") ||
           ContainsCaseInsensitiveA(name, "ea.com") ||
           ContainsCaseInsensitiveA(name, "eacdn.com") ||
           ContainsCaseInsensitiveA(name, "pollinator") ||
           ContainsCaseInsensitiveA(name, "maxis.com");
}

int WSAAPI Hook_getaddrinfo(PCSTR pNodeName, PCSTR pServiceName, const ADDRINFOA* pHints, PADDRINFOA* ppResult) {
    if (pNodeName && IsBlockedSporeOnlineHost(pNodeName)) {
        if (g_offlineDnsLogs.fetch_add(1, std::memory_order_relaxed) < 10) {
            LogMsg("[Offline] Blocked getaddrinfo('%s')", pNodeName);
        }
        return WSAHOST_NOT_FOUND;
    }
    return g_origGetAddrInfo(pNodeName, pServiceName, pHints, ppResult);
}

hostent* WSAAPI Hook_gethostbyname(const char* name) {
    if (name && IsBlockedSporeOnlineHost(name)) {
        if (g_offlineDnsLogs.fetch_add(1, std::memory_order_relaxed) < 10) {
            LogMsg("[Offline] Blocked gethostbyname('%s')", name);
        }
        WSASetLastError(WSAHOST_NOT_FOUND);
        return nullptr;
    }
    return g_origGetHostByName(name);
}

HRESULT WINAPI Hook_SHGetFolderPathW(HWND hwnd, int csidl, HANDLE hToken, DWORD dwFlags, LPWSTR pszPath) {
    const int folder = csidl & 0x00FF;
    if (pszPath && folder == kCsidlPersonal && !g_profileDocsDir.empty()) {
        wcsncpy_s(pszPath, MAX_PATH, g_profileDocsDir.c_str(), _TRUNCATE);
        if (!g_loggedDocsRedirect.exchange(true)) {
            LogMsg("[Profile] Redirected SHGetFolderPathW(CSIDL_PERSONAL, flags=0x%x) -> %ls",
                   csidl, g_profileDocsDir.c_str());
        }
        return S_OK;
    }
    if (pszPath && folder == kCsidlAppData && !g_profileRoamingDir.empty()) {
        wcsncpy_s(pszPath, MAX_PATH, g_profileRoamingDir.c_str(), _TRUNCATE);
        if (!g_loggedRoamingRedirect.exchange(true)) {
            LogMsg("[Profile] Redirected SHGetFolderPathW(CSIDL_APPDATA, flags=0x%x) -> %ls",
                   csidl, g_profileRoamingDir.c_str());
        }
        return S_OK;
    }
    if (pszPath && folder == kCsidlLocalAppData && !g_profileLocalDir.empty()) {
        wcsncpy_s(pszPath, MAX_PATH, g_profileLocalDir.c_str(), _TRUNCATE);
        if (!g_loggedLocalRedirect.exchange(true)) {
            LogMsg("[Profile] Redirected SHGetFolderPathW(CSIDL_LOCAL_APPDATA, flags=0x%x) -> %ls",
                   csidl, g_profileLocalDir.c_str());
        }
        return S_OK;
    }
    return g_origSHGetFolderPathW(hwnd, csidl, hToken, dwFlags, pszPath);
}

void __cdecl Hook_sUpdate(float realDt, float simDt) {
    g_updateCalls.fetch_add(1, std::memory_order_relaxed);
    net::GetNetManager().Poll();
    game::ProcessPendingGameThreadCommands();
    game::sync::OnSimUpdate(realDt, simDt, g_origDamageOrInteract);
    game::RefreshInspectorSnapshotOnGameThread();
    g_origUpdate(realDt, simDt);
}

void __cdecl Hook_sUpdateCells(float dt) {
    g_updateCellsCalls.fetch_add(1, std::memory_order_relaxed);
    game::EnforceRemoteCellsNoAIOnGameThread();
    game::sync::OnPreUpdateCells(dt);
    g_origUpdateCells(dt);
    game::sync::OnPostUpdateCells();
}

void __cdecl Hook_sLoadLevel(int level, int p2, int p3, int p4, bool bEditor, uint32_t p6, bool bHatch) {
    LogMsg("[Cell] sLoadLevel(level=%d, bEditor=%d, p6=0x%x, bHatch=%d)", level, bEditor ? 1 : 0, p6, bHatch ? 1 : 0);
    game::OnLevelLoadOnGameThread();
    game::sync::OnLevelLoad(bEditor);
    g_origLoadLevel(level, p2, p3, p4, bEditor, p6, bHatch);
}

bool __cdecl Hook_CellDamageOrInteract(ga::cSPCell* target, ga::cSPCell* attacker,
                                       const ga::Vec3* dir, int interactType, int p5, float dt) {
    g_damageEvents.fetch_add(1, std::memory_order_relaxed);
    return game::sync::HandleDamageOrInteractHook(g_origDamageOrInteract, target, attacker, dir, interactType, p5, dt);
}

bool __cdecl Hook_CellDeathHandler(ga::cSPCell* cell, int p2, int p3, int p4, int p5, float dt) {
    g_deathEvents.fetch_add(1, std::memory_order_relaxed);
    if (cell) {
        LogMsg("[Cell] CellDeathHandler id=0x%08x def=0x%08x hp=%d", cell->id, cell->mDefId, cell->mHP);
    }
    return game::sync::HandleDeathHook(g_origDeathHandler, cell, p2, p3, p4, p5, dt);
}

void __cdecl Hook_sEaten(ga::cSPCell* eater, ga::cSPCell* eaten, int eatType) {
    game::sync::HandleEatenHook(g_origSEaten, eater, eaten, eatType);
}

void __cdecl Hook_ZoomUpdate(float dt) {
    game::sync::HandleZoomUpdateHook(g_origZoomUpdate, dt);
}

bool __cdecl Hook_IsCellPredator(ga::cSPCell* self, ga::cSPCell* candidate, const void* params) {
    return game::sync::HandleIsCellPredatorHook(g_origIsCellPredator, self, candidate, params);
}

bool __cdecl Hook_IsCellPrey(ga::cSPCell* self, ga::cSPCell* candidate, const void* params) {
    return game::sync::HandleIsCellPreyHook(g_origIsCellPrey, self, candidate, params);
}

bool FileExistsW(const std::wstring& path) {
    const DWORD attr = GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY);
}

uint16_t GetConfiguredMaxPlanets() {
    char buf[32] = {};
    const DWORD len = GetEnvironmentVariableA("SPORE_MP_MAX_PLANETS", buf, sizeof(buf));
    if (len > 0 && len < sizeof(buf)) {
        const int v = std::atoi(buf);
        if (v >= 6 && v <= 150) {
            return static_cast<uint16_t>(v);
        }
    }
    return 100;
}

bool WriteMaxPlanetsGlobalsPOD(uint16_t count) {
    __try {
        *reinterpret_cast<int32_t*>(RebaseGameAddr(ga::addr::kMaxStarterWorlds)) = static_cast<int32_t>(count);
        *reinterpret_cast<int32_t*>(RebaseGameAddr(ga::addr::kMaxTotalGames)) = static_cast<int32_t>(count);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void ReadStarManagerCountsPOD(void* starMgr, int32_t* outStarter, int32_t* outSaved) {
    *outStarter = 0;
    *outSaved = 0;
    __try {
        if (!starMgr) return;
        const auto* base = reinterpret_cast<const uint8_t*>(starMgr);
        const auto sBegin = *reinterpret_cast<const uintptr_t*>(base + ga::star_mgr::kStarterStarRecordsBegin);
        const auto sEnd   = *reinterpret_cast<const uintptr_t*>(base + ga::star_mgr::kStarterStarRecordsEnd);
        const auto gBegin = *reinterpret_cast<const uintptr_t*>(base + ga::star_mgr::kSavedGameStarRecordsBegin);
        const auto gEnd   = *reinterpret_cast<const uintptr_t*>(base + ga::star_mgr::kSavedGameStarRecordsEnd);
        if (sEnd >= sBegin) *outStarter = static_cast<int32_t>((sEnd - sBegin) / sizeof(void*));
        if (gEnd >= gBegin) *outSaved   = static_cast<int32_t>((gEnd - gBegin) / sizeof(void*));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

void __fastcall Hook_StarManager_GenerateStarterStarRecords(void* self, void* /*edx*/) {
    const uint16_t target = GetConfiguredMaxPlanets();
    WriteMaxPlanetsGlobalsPOD(target);
    g_origStarManagerGenStarter(self);

    int32_t starter = 0;
    int32_t saved = 0;
    ReadStarManagerCountsPOD(self, &starter, &saved);
    LogMsg("[Galaxy] GenerateStarterStarRecords(target=%u) -> starter=%d, saved=%d",
           target, starter, saved);
}

void __fastcall Hook_StarManager_ReadDB(void* self, void* /*edx*/) {
    const std::wstring game0Dir = GetActiveGame0DirW();
    const std::wstring starsPath = game0Dir + L"\\stars.db";
    const bool existedBefore = FileExistsW(starsPath);
    const uint16_t target = GetConfiguredMaxPlanets();
    WriteMaxPlanetsGlobalsPOD(target);

    g_origStarManagerReadDB(self);

    char pubBuf[16] = {};
    const DWORD pubLen = GetEnvironmentVariableA("SPORE_MP_PUBLISH_GALAXY", pubBuf, sizeof(pubBuf));
    const bool publishEnv = (pubLen > 0 && pubBuf[0] == '1');
    const bool missingMarker = (net::ReadGalaxyMarkerHashW(game0Dir) == 0);

    if ((!existedBefore || (publishEnv && missingMarker)) && FileExistsW(starsPath)) {
        int32_t starter = 0;
        int32_t saved = 0;
        ReadStarManagerCountsPOD(self, &starter, &saved);
        const uint16_t actualCount = (starter > 0) ? static_cast<uint16_t>(starter) : target;
        LogMsg("[Galaxy] ReadDB finished fresh galaxy (starter=%d, saved=%d) -> packing shared template",
               starter, saved);
        game::sync::OnFreshGalaxyGenerated(actualCount);
    }
}

void __fastcall Hook_GGE_Update(void* self, void* /*edx*/, float dt1, float dt2) {
    game::sync::OnGalaxyMenuTick();
    g_origGgeUpdate(self, dt1, dt2);
}

bool IsAddressExecutable(uintptr_t addr) {
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(reinterpret_cast<const void*>(addr), &mbi, sizeof(mbi)) == 0) {
        return false;
    }
    if (mbi.State != MEM_COMMIT) {
        return false;
    }
    if ((mbi.Protect & PAGE_GUARD) != 0 || (mbi.Protect & PAGE_NOACCESS) != 0) {
        return false;
    }
    constexpr DWORD kExecMask =
        PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    return (mbi.Protect & kExecMask) != 0;
}

bool CheckBytes(uintptr_t addr, const uint8_t* expected, size_t len) {
    __try {
        return std::memcmp(reinterpret_cast<const void*>(addr), expected, len) == 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

template <typename Fn>
bool CreateAndEnableHook(uintptr_t target, void* detour, Fn* origOut, const char* name) {
    MH_STATUS st = MH_CreateHook(reinterpret_cast<void*>(target), detour, reinterpret_cast<void**>(origOut));
    if (st != MH_OK) {
        LogMsg("[Hooks] MH_CreateHook(%s @ 0x%08x) failed: %d", name, static_cast<unsigned>(target), st);
        return false;
    }
    st = MH_EnableHook(reinterpret_cast<void*>(target));
    if (st != MH_OK) {
        LogMsg("[Hooks] MH_EnableHook(%s @ 0x%08x) failed: %d", name, static_cast<unsigned>(target), st);
        return false;
    }
    LogMsg("[Hooks] Enabled %s @ 0x%08x", name, static_cast<unsigned>(target));
    return true;
}

}  // namespace

uintptr_t GetGameImageBase() {
    static const uintptr_t base = []() -> uintptr_t {
        HMODULE hMod = GetModuleHandleA(nullptr);
        return hMod ? reinterpret_cast<uintptr_t>(hMod) : ga::addr::kPreferredImageBase;
    }();
    return base;
}

uintptr_t RebaseGameAddr(uintptr_t staticVa) {
    return GetGameImageBase() + (staticVa - ga::addr::kPreferredImageBase);
}

std::wstring GetActiveGame0DirW() {
    if (!g_profileRoamingDir.empty()) {
        return g_profileRoamingDir + L"\\SPORE\\Games\\Game0";
    }
    wchar_t appData[MAX_PATH] = {};
    const DWORD len = GetEnvironmentVariableW(L"APPDATA", appData, MAX_PATH);
    if (len > 0 && len < MAX_PATH) {
        return std::wstring(appData, len) + L"\\SPORE\\Games\\Game0";
    }
    return L"Game0";
}

bool InstallEarlyHooks() {
    if (!g_mhInitialized.load()) {
        if (MH_Initialize() != MH_OK) {
            LogMsg("[Hooks] MH_Initialize failed");
            return false;
        }
        g_mhInitialized.store(true);
    }

    wchar_t slotBuf[128] = {};
    DWORD slotLen = GetEnvironmentVariableW(L"SPORE_MP_PROFILE_SLOT", slotBuf, 128);
    std::wstring slot = (slotLen > 0 && slotLen < 128) ? std::wstring(slotBuf) : std::wstring(L"instance_1");
    std::wstring slotMutexName = L"Local\\SporeMpSlot_" + slot;
    g_slotMutex = CreateMutexW(nullptr, FALSE, slotMutexName.c_str());
    LogMsg("[Profile] Slot mutex '%ls' handle=0x%p (err=%lu)",
           slotMutexName.c_str(), g_slotMutex, GetLastError());

    wchar_t profileBuf[MAX_PATH] = {};
    DWORD profileLen = GetEnvironmentVariableW(L"SPORE_MP_PROFILE_DIR", profileBuf, MAX_PATH);
    if (profileLen > 0 && profileLen < MAX_PATH) {
        std::wstring profileDir(profileBuf);
        while (!profileDir.empty() && (profileDir.back() == L'\\' || profileDir.back() == L'/')) {
            profileDir.pop_back();
        }
        g_profileRoamingDir = profileDir + L"\\AppData\\Roaming";
        g_profileLocalDir   = profileDir + L"\\AppData\\Local";
        g_profileDocsDir    = profileDir + L"\\Documents";

        HMODULE shell32 = GetModuleHandleW(L"shell32.dll");
        if (shell32) {
            void* pSHGetFolderPathW = reinterpret_cast<void*>(GetProcAddress(shell32, "SHGetFolderPathW"));
            if (pSHGetFolderPathW) {
                CreateAndEnableHook(reinterpret_cast<uintptr_t>(pSHGetFolderPathW),
                                    &Hook_SHGetFolderPathW,
                                    &g_origSHGetFolderPathW,
                                    "SHGetFolderPathW");
            } else {
                LogMsg("[Profile] WARNING: SHGetFolderPathW export missing in shell32.dll");
            }
        } else {
            LogMsg("[Profile] WARNING: shell32.dll not loaded at InstallEarlyHooks");
        }
    }

    char envBuf[16] = {};
    DWORD envLen = GetEnvironmentVariableA("SPORE_MP_MULTI_INSTANCE", envBuf, sizeof(envBuf));
    if (envLen > 0 && envBuf[0] == '1') {
        HMODULE k32 = GetModuleHandleA("kernel32.dll");
        if (k32) {
            void* pA = reinterpret_cast<void*>(GetProcAddress(k32, "CreateMutexA"));
            void* pW = reinterpret_cast<void*>(GetProcAddress(k32, "CreateMutexW"));
            if (pA) CreateAndEnableHook(reinterpret_cast<uintptr_t>(pA), &Hook_CreateMutexA, &g_origCreateMutexA, "CreateMutexA");
            if (pW) CreateAndEnableHook(reinterpret_cast<uintptr_t>(pW), &Hook_CreateMutexW, &g_origCreateMutexW, "CreateMutexW");
        }
    }

    char offlineBuf[16] = {};
    DWORD offlineLen = GetEnvironmentVariableA("SPORE_MP_OFFLINE", offlineBuf, sizeof(offlineBuf));
    if (offlineLen > 0 && offlineBuf[0] == '1') {
        HMODULE ws2 = LoadLibraryA("ws2_32.dll");
        if (ws2) {
            void* pGetAddrInfo = reinterpret_cast<void*>(GetProcAddress(ws2, "getaddrinfo"));
            void* pGetHostByName = reinterpret_cast<void*>(GetProcAddress(ws2, "gethostbyname"));
            if (pGetAddrInfo) {
                CreateAndEnableHook(reinterpret_cast<uintptr_t>(pGetAddrInfo),
                                    &Hook_getaddrinfo,
                                    &g_origGetAddrInfo,
                                    "getaddrinfo");
            }
            if (pGetHostByName) {
                CreateAndEnableHook(reinterpret_cast<uintptr_t>(pGetHostByName),
                                    &Hook_gethostbyname,
                                    &g_origGetHostByName,
                                    "gethostbyname");
            }
        }
    }
    return true;
}

bool WaitForGameUnpackedAndInstallCellHooks() {
    const uintptr_t base = GetGameImageBase();
    const uintptr_t addrUpdate = RebaseGameAddr(ga::addr::sUpdate);
    const uintptr_t addrSim    = RebaseGameAddr(ga::addr::cCellMode_HandleSimulationUpdate);

    LogMsg("[Hooks] Game image base=0x%08X (preferred=0x%08X, sUpdate=0x%08X)",
           static_cast<unsigned>(base),
           static_cast<unsigned>(ga::addr::kPreferredImageBase),
           static_cast<unsigned>(addrUpdate));

    // Verified GA prologues from SporeGA.analysis.bin:
    // sUpdate:                83 EC 0C E8 ... (sub esp, 0xc; call ...)
    // HandleSimulationUpdate: D9 44 24 08 ... (fld dword ptr [esp+8])
    const uint8_t sigUpdate[4] = {0x83, 0xEC, 0x0C, 0xE8};
    const uint8_t sigSim[4]    = {0xD9, 0x44, 0x24, 0x08};

    LogMsg("[Hooks] Waiting for SteamStub .text decryption & RX protection...");
    bool unpacked = false;
    for (int i = 0; i < 600; ++i) {  // up to 30 seconds
        if (IsAddressExecutable(addrUpdate) &&
            IsAddressExecutable(addrSim) &&
            CheckBytes(addrUpdate, sigUpdate, sizeof(sigUpdate)) &&
            CheckBytes(addrSim, sigSim, sizeof(sigSim))) {
            unpacked = true;
            break;
        }
        Sleep(50);
    }

    if (!unpacked) {
        const auto* b = reinterpret_cast<const uint8_t*>(addrUpdate);
        LogMsg("[Hooks] ERROR: GA signature mismatch at 0x%08X (%02x %02x %02x %02x). Wrong game version?",
               static_cast<unsigned>(addrUpdate), b[0], b[1], b[2], b[3]);
        return false;
    }

    LogMsg("[Hooks] GA signatures verified! Installing Cell Stage hooks...");
    bool ok = true;
    ok &= CreateAndEnableHook(addrUpdate, &Hook_sUpdate, &g_origUpdate, "SP::sUpdate");
    ok &= CreateAndEnableHook(RebaseGameAddr(ga::addr::sUpdateCells), &Hook_sUpdateCells, &g_origUpdateCells, "SP_sUpdateCells");
    ok &= CreateAndEnableHook(RebaseGameAddr(ga::addr::sLoadLevel), &Hook_sLoadLevel, &g_origLoadLevel, "SP::sLoadLevel");
    ok &= CreateAndEnableHook(RebaseGameAddr(ga::addr::CellDamageOrInteract), &Hook_CellDamageOrInteract, &g_origDamageOrInteract, "CellDamageOrInteract");
    ok &= CreateAndEnableHook(RebaseGameAddr(ga::addr::CellDeathHandler), &Hook_CellDeathHandler, &g_origDeathHandler, "CellDeathHandler");
    ok &= CreateAndEnableHook(RebaseGameAddr(ga::addr::sEaten), &Hook_sEaten, &g_origSEaten, "SP::sEaten");
    ok &= CreateAndEnableHook(RebaseGameAddr(ga::addr::ZoomUpdate), &Hook_ZoomUpdate, &g_origZoomUpdate, "ZoomUpdate");
    ok &= CreateAndEnableHook(RebaseGameAddr(ga::addr::IsCellPredator), &Hook_IsCellPredator, &g_origIsCellPredator, "IsCellPredator");
    ok &= CreateAndEnableHook(RebaseGameAddr(ga::addr::IsCellPrey), &Hook_IsCellPrey, &g_origIsCellPrey, "IsCellPrey");
    ok &= CreateAndEnableHook(RebaseGameAddr(ga::addr::StarManager_ReadDB), &Hook_StarManager_ReadDB, &g_origStarManagerReadDB, "StarManager::ReadDB");
    ok &= CreateAndEnableHook(RebaseGameAddr(ga::addr::StarManager_GenerateStarterStarRecords), &Hook_StarManager_GenerateStarterStarRecords, &g_origStarManagerGenStarter, "StarManager::GenerateStarterStarRecords");
    ok &= CreateAndEnableHook(RebaseGameAddr(ga::addr::GGE_Update), &Hook_GGE_Update, &g_origGgeUpdate, "cGalaxyGameEntryImpl::Update");

    g_cellHooksInstalled.store(ok);
    return ok;
}

void ShutdownAllHooks() {
    if (g_mhInitialized.exchange(false)) {
        MH_DisableHook(MH_ALL_HOOKS);
        MH_Uninitialize();
        LogMsg("[Hooks] MinHook uninitialized");
    }
    if (g_slotMutex) {
        CloseHandle(g_slotMutex);
        g_slotMutex = nullptr;
    }
    g_cellHooksInstalled.store(false);
}

HookStats GetHookStats() {
    HookStats st;
    st.cellHooksInstalled = g_cellHooksInstalled.load(std::memory_order_relaxed);
    st.updateCalls = g_updateCalls.load(std::memory_order_relaxed);
    st.updateCellsCalls = g_updateCellsCalls.load(std::memory_order_relaxed);
    st.damageEvents = g_damageEvents.load(std::memory_order_relaxed);
    st.deathEvents = g_deathEvents.load(std::memory_order_relaxed);
    return st;
}

}  // namespace spore_mp
