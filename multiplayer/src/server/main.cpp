#include "core/log.h"
#include "net/dedicated_server.h"

#include <windows.h>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace {

std::atomic<bool> g_stopRequested{false};

BOOL WINAPI ConsoleCtrlHandler(DWORD ctrlType) {
    if (ctrlType == CTRL_C_EVENT || ctrlType == CTRL_BREAK_EVENT ||
        ctrlType == CTRL_CLOSE_EVENT || ctrlType == CTRL_SHUTDOWN_EVENT) {
        g_stopRequested.store(true, std::memory_order_relaxed);
        return TRUE;
    }
    return FALSE;
}

void PrintUsage() {
    std::printf(
        "spore_mp_server.exe - Dedicated ENet Planet-Room Server for Spore Multiplayer\n"
        "Usage:\n"
        "  spore_mp_server.exe [--port <1024..65535>] [--max-clients <1..128>]\n");
}

}  // namespace

int main(int argc, char** argv) {
    uint16_t port = spore_mp::net::kDefaultPort;
    size_t maxClients = 32;

    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--help") == 0 || std::strcmp(argv[i], "-h") == 0) {
            PrintUsage();
            return 0;
        } else if (std::strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            int p = std::atoi(argv[++i]);
            if (p >= 1024 && p <= 65535) {
                port = static_cast<uint16_t>(p);
            }
        } else if (std::strcmp(argv[i], "--max-clients") == 0 && i + 1 < argc) {
            int mc = std::atoi(argv[++i]);
            if (mc >= 1 && mc <= 128) {
                maxClients = static_cast<size_t>(mc);
            }
        }
    }

    const std::string mutexName = "Local\\SporeMpDedicatedServer_" + std::to_string(port);
    HANDLE hMutex = CreateMutexA(nullptr, FALSE, mutexName.c_str());
    if (hMutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        std::printf("[Server] Dedicated server already running on port %u (%s).\n",
                    port, mutexName.c_str());
        CloseHandle(hMutex);
        return 0;
    }

    spore_mp::InitLogger();
    SetConsoleCtrlHandler(ConsoleCtrlHandler, TRUE);

    wchar_t exePathBuf[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exePathBuf, MAX_PATH);
    std::wstring exeDir(exePathBuf);
    const size_t sep = exeDir.find_last_of(L"\\/");
    exeDir = (sep == std::wstring::npos) ? L"." : exeDir.substr(0, sep);

    spore_mp::net::DedicatedServer server;
    server.SetGalaxyTemplatePath(exeDir + L"\\server_galaxy.spg");
    if (!server.Init()) {
        std::printf("[Server] Failed to initialize ENet.\n");
        if (hMutex) CloseHandle(hMutex);
        spore_mp::ShutdownLogger();
        return 1;
    }

    if (!server.Start(port, maxClients)) {
        std::printf("[Server] Failed to bind UDP port %u.\n", port);
        server.Shutdown();
        if (hMutex) CloseHandle(hMutex);
        spore_mp::ShutdownLogger();
        return 2;
    }

    const auto initStats = server.GetStatsSnapshot();
    std::printf("Spore Multiplayer Dedicated Server (v0.6, Proto v%u)\n",
                spore_mp::net::kProtocolVersion);
    std::printf("Listening on UDP 0.0.0.0:%u (maxClients=%zu). GalaxyTemplate=%s (hash=0x%08x, planets=%u). Press Ctrl+C to stop.\n",
                port, maxClients, initStats.hasGalaxyTemplate ? "yes" : "none",
                initStats.galaxyHash, initStats.galaxyPlanetCount);
    std::fflush(stdout);

    uint32_t lastReportTick = GetTickCount();
    size_t lastClients = 0;
    size_t lastRooms = 0;
    size_t lastCache = 0;

    while (!g_stopRequested.load(std::memory_order_relaxed)) {
        server.Poll(5);
        const uint32_t now = GetTickCount();
        const auto st = server.GetStatsSnapshot();
        if (st.clientCount != lastClients || st.roomCount != lastRooms ||
            st.cachedAssetCount != lastCache || (now - lastReportTick) > 30000u) {
            lastClients = st.clientCount;
            lastRooms = st.roomCount;
            lastCache = st.cachedAssetCount;
            lastReportTick = now;
            std::printf("[Status] Clients=%zu | Rooms=%zu | AssetCache=%zu\n",
                        st.clientCount, st.roomCount, st.cachedAssetCount);
            std::fflush(stdout);
        }
    }

    std::printf("\n[Server] Shutting down...\n");
    server.Shutdown();
    if (hMutex) CloseHandle(hMutex);
    spore_mp::ShutdownLogger();
    return 0;
}
