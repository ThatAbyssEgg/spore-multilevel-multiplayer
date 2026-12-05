#include "core/hooks.h"
#include "core/log.h"
#include "game/cell_asset_cache.h"
#include "game/cell_sync.h"
#include "net/net_manager.h"
#include "ui/overlay_dx9.h"

#include <windows.h>
#include <atomic>

namespace {

HMODULE g_selfModule = nullptr;
HANDLE  g_initThread = nullptr;
std::atomic<bool> g_stopNetLoop{false};

DWORD WINAPI ModInitThread(LPVOID) {
    using namespace spore_mp;
    LogMsg("[Init] spore_mp.dll init thread started (pid=%lu)", GetCurrentProcessId());

    if (!net::GetNetManager().Init()) {
        LogMsg("[Init] NetManager::Init failed");
    }

    WaitForGameUnpackedAndInstallCellHooks();
    ui::InstallD3D9Overlay();

    LogMsg("[Init] Stage 1 initialization complete");
    while (!g_stopNetLoop.load(std::memory_order_relaxed)) {
        net::GetNetManager().Poll();
        game::sync::TickBackgroundNetwork();
        Sleep(10);
    }
    return 0;
}

}  // namespace

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID lpvReserved) {
    if (ul_reason_for_call == DLL_PROCESS_ATTACH) {
        g_selfModule = hModule;
        g_stopNetLoop.store(false, std::memory_order_relaxed);
        DisableThreadLibraryCalls(hModule);

        char dllPath[MAX_PATH] = {};
        GetModuleFileNameA(hModule, dllPath, MAX_PATH);
        wchar_t dllPathW[MAX_PATH] = {};
        GetModuleFileNameW(hModule, dllPathW, MAX_PATH);
        spore_mp::InitLogger(dllPath);
        spore_mp::game::assets::InitAssetCacheDir(dllPathW);
        spore_mp::LogMsg("[DllMain] Attached %s (pid=%lu)", dllPath, GetCurrentProcessId());

        spore_mp::InstallEarlyHooks();
        g_initThread = CreateThread(nullptr, 0, ModInitThread, nullptr, 0, nullptr);
    } else if (ul_reason_for_call == DLL_PROCESS_DETACH) {
        g_stopNetLoop.store(true, std::memory_order_relaxed);
        spore_mp::game::sync::SetAutoConnectEnabled(false);

        if (lpvReserved != nullptr) {
            // Process is exiting: flush ENet disconnect immediately before touching D3D9/MinHook.
            spore_mp::net::GetNetManager().DisconnectForProcessExit();
            if (g_initThread) {
                CloseHandle(g_initThread);
                g_initThread = nullptr;
            }
            spore_mp::LogMsg("[DllMain] Detached (process exit)");
            spore_mp::ShutdownLogger();
        } else {
            if (g_initThread) {
                CloseHandle(g_initThread);
                g_initThread = nullptr;
            }
            spore_mp::net::GetNetManager().Shutdown();
            spore_mp::ui::ShutdownD3D9Overlay();
            spore_mp::ShutdownAllHooks();
            spore_mp::game::assets::ShutdownAssetCache();
            spore_mp::LogMsg("[DllMain] Detached");
            spore_mp::ShutdownLogger();
        }
    }
    return TRUE;
}
