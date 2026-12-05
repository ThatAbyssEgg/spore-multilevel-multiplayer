#include "net/galaxy_template.h"
#include "net/protocol.h"

#include <enet/enet.h>
#include <windows.h>
#include <tlhelp32.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

namespace {

constexpr const wchar_t* kDefaultExe =
    L"E:\\SteamLibrary\\steamapps\\common\\spore 24720\\SporebinEP1\\SporeApp.exe";

std::wstring GetExeDirectory() {
    wchar_t buf[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    std::wstring path(buf);
    size_t pos = path.find_last_of(L"\\/");
    return (pos == std::wstring::npos) ? L"." : path.substr(0, pos);
}

std::wstring DirName(const std::wstring& path) {
    size_t pos = path.find_last_of(L"\\/");
    return (pos == std::wstring::npos) ? L"." : path.substr(0, pos);
}

bool FileExistsW(const std::wstring& path) {
    DWORD attr = GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY);
}

bool IsSlotTaken(const std::wstring& slot) {
    std::wstring mutexName = L"Local\\SporeMpSlot_" + slot;
    HANDLE h = OpenMutexW(SYNCHRONIZE, FALSE, mutexName.c_str());
    if (h) {
        CloseHandle(h);
        return true;
    }
    return false;
}

void EnsureDirRecursive(const std::wstring& dir) {
    if (dir.empty()) return;
    size_t pos = 0;
    if (dir.size() >= 2 && dir[1] == L':') {
        pos = 2;
    }
    while (true) {
        pos = dir.find_first_of(L"\\/", pos + 1);
        std::wstring sub = (pos == std::wstring::npos) ? dir : dir.substr(0, pos);
        if (!sub.empty()) {
            CreateDirectoryW(sub.c_str(), nullptr);
        }
        if (pos == std::wstring::npos) break;
    }
}

void SeedPreferencesIfMissing(const std::wstring& dstPrefsDir) {
    // Never retain or copy Spore online auto-login credentials into isolated profiles.
    DeleteFileW((dstPrefsDir + L"\\login.prop").c_str());

    wchar_t appDataBuf[MAX_PATH] = {};
    DWORD len = GetEnvironmentVariableW(L"APPDATA", appDataBuf, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) return;

    std::wstring srcPrefsDir = std::wstring(appDataBuf) + L"\\SPORE\\Preferences";
    WIN32_FIND_DATAW fd{};
    HANDLE hFind = FindFirstFileW((srcPrefsDir + L"\\*.prop").c_str(), &fd);
    if (hFind == INVALID_HANDLE_VALUE) return;

    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        if (_wcsicmp(fd.cFileName, L"login.prop") == 0) continue;
        std::wstring src = srcPrefsDir + L"\\" + fd.cFileName;
        std::wstring dst = dstPrefsDir + L"\\" + fd.cFileName;
        CopyFileW(src.c_str(), dst.c_str(), TRUE);
    } while (FindNextFileW(hFind, &fd));
    FindClose(hFind);
}

DWORD FindSporePid() {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;

    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    DWORD found = 0;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, L"SporeApp.exe") == 0) {
                found = pe.th32ProcessID;
                break;
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return found;
}

bool InjectDll(HANDLE hProcess, const std::wstring& dllPath) {
    const size_t bytes = (dllPath.size() + 1) * sizeof(wchar_t);
    void* remoteMem = VirtualAllocEx(hProcess, nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!remoteMem) {
        std::printf("[Launcher] VirtualAllocEx failed (%lu)\n", GetLastError());
        return false;
    }

    if (!WriteProcessMemory(hProcess, remoteMem, dllPath.c_str(), bytes, nullptr)) {
        std::printf("[Launcher] WriteProcessMemory failed (%lu)\n", GetLastError());
        VirtualFreeEx(hProcess, remoteMem, 0, MEM_RELEASE);
        return false;
    }

    HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
    auto pLoadLibraryW = reinterpret_cast<LPTHREAD_START_ROUTINE>(GetProcAddress(k32, "LoadLibraryW"));
    if (!pLoadLibraryW) {
        std::printf("[Launcher] GetProcAddress(LoadLibraryW) failed\n");
        VirtualFreeEx(hProcess, remoteMem, 0, MEM_RELEASE);
        return false;
    }

    HANDLE hThread = CreateRemoteThread(hProcess, nullptr, 0, pLoadLibraryW, remoteMem, 0, nullptr);
    if (!hThread) {
        std::printf("[Launcher] CreateRemoteThread failed (%lu)\n", GetLastError());
        VirtualFreeEx(hProcess, remoteMem, 0, MEM_RELEASE);
        return false;
    }

    WaitForSingleObject(hThread, 15000);
    DWORD exitCode = 0;
    GetExitCodeThread(hThread, &exitCode);
    CloseHandle(hThread);
    VirtualFreeEx(hProcess, remoteMem, 0, MEM_RELEASE);

    if (exitCode == 0) {
        std::printf("[Launcher] Remote LoadLibraryW returned NULL!\n");
        return false;
    }
    std::printf("[Launcher] Injected DLL successfully (HMODULE=0x%08lX)\n", exitCode);
    return true;
}

void PrintUsage() {
    std::printf(
        "spore_mp_launcher.exe - Safe launcher & injector for Spore Multiplayer (GA)\n"
        "Usage:\n"
        "  spore_mp_launcher.exe [--windowed] [--no-multi] [--no-server] [--server <ip[:port]>] [--max-planets <6..150>] [--autosave <sec>] [--profile <name>] [--use-main-profile] [--allow-ea-online] [--exe <path>] [-- <args...>]\n"
        "  spore_mp_launcher.exe --attach [pid]\n");
}

std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return std::string();
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return std::string();
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), out.data(), n, nullptr, nullptr);
    return out;
}

bool SplitServerAddr(const std::wstring& addr, std::string& outHost, uint16_t& outPort) {
    outHost = "127.0.0.1";
    outPort = spore_mp::net::kDefaultPort;
    const size_t colon = addr.rfind(L':');
    std::wstring host = addr;
    if (colon != std::wstring::npos) {
        host = addr.substr(0, colon);
        const int p = _wtoi(addr.substr(colon + 1).c_str());
        if (p >= 1024 && p <= 65535) {
            outPort = static_cast<uint16_t>(p);
        }
    }
    if (!host.empty()) {
        outHost = WideToUtf8(host);
    }
    return host.empty() || host == L"127.0.0.1" || _wcsicmp(host.c_str(), L"localhost") == 0;
}

bool DirExistsW(const std::wstring& path) {
    const DWORD attr = GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY);
}

void BackupGame0IfNeeded(const std::wstring& game0Dir) {
    if (!DirExistsW(game0Dir)) return;
    wchar_t buf[64] = {};
    std::swprintf(buf, 64, L".backup_%llu", static_cast<unsigned long long>(std::time(nullptr)));
    std::wstring dst = game0Dir + buf;
    if (!MoveFileW(game0Dir.c_str(), dst.c_str())) {
        std::swprintf(buf, 64, L".backup_%lu_%lu", GetCurrentProcessId(), GetTickCount());
        dst = game0Dir + buf;
        MoveFileW(game0Dir.c_str(), dst.c_str());
    }
}

std::wstring HashHexW(uint32_t h) {
    wchar_t buf[16] = {};
    std::swprintf(buf, 16, L"%08x", h);
    return std::wstring(buf);
}

void SyncSharedGalaxyForProfile(const std::string& serverHost,
                                uint16_t serverPort,
                                const std::wstring& profileRoamingDir,
                                uint16_t targetPlanets) {
    using namespace spore_mp::net;

    const std::wstring gamesDir = profileRoamingDir + L"\\SPORE\\Games";
    const std::wstring game0Dir = gamesDir + L"\\Game0";
    const std::wstring cacheDir = GetSharedGalaxyCacheDirW();
    EnsureDirRecursiveW(gamesDir);
    EnsureDirRecursiveW(cacheDir);

    if (enet_initialize() != 0) {
        return;
    }

    ENetHost* client = enet_host_create(nullptr, 1, 2, 0, 0);
    if (!client) {
        enet_deinitialize();
        return;
    }

    ENetAddress addr{};
    if (enet_address_set_host(&addr, serverHost.c_str()) != 0) {
        enet_host_destroy(client);
        enet_deinitialize();
        return;
    }
    addr.port = serverPort;

    ENetPeer* peer = enet_host_connect(client, &addr, 2, 0);
    if (!peer) {
        enet_host_destroy(client);
        enet_deinitialize();
        return;
    }

    bool connected = false;
    bool gotMeta = false;
    bool gotTemplateData = false;
    PktGalaxyTemplateMeta meta{};
    std::vector<uint8_t> downloadedBlob;

    auto pumpEvents = [&](uint32_t maxMs, auto&& stopPred) {
        const uint32_t start = GetTickCount();
        while ((GetTickCount() - start) < maxMs && !stopPred()) {
            ENetEvent ev{};
            if (enet_host_service(client, &ev, 25) > 0) {
                if (ev.type == ENET_EVENT_TYPE_CONNECT) {
                    connected = true;
                    PktHello hello{};
                    hello.hdr = MakeHeader(PacketType::Hello);
                    std::strncpy(hello.playerName, "LauncherSync", kMaxPlayerNameLen - 1);
                    ENetPacket* hp = enet_packet_create(&hello, sizeof(hello), ENET_PACKET_FLAG_RELIABLE);
                    enet_peer_send(peer, 0, hp);
                } else if (ev.type == ENET_EVENT_TYPE_RECEIVE) {
                    const uint8_t* data = ev.packet->data;
                    const size_t len = ev.packet->dataLength;
                    if (len >= sizeof(PacketHeader)) {
                        PacketHeader hdr{};
                        std::memcpy(&hdr, data, sizeof(hdr));
                        if (hdr.magic == kProtocolMagic && hdr.version == kProtocolVersion) {
                            const auto type = static_cast<PacketType>(hdr.type);
                            if (type == PacketType::GalaxyTemplateMeta && len >= sizeof(PktGalaxyTemplateMeta)) {
                                std::memcpy(&meta, data, sizeof(meta));
                                gotMeta = true;
                            } else if (type == PacketType::GalaxyTemplateData && len >= sizeof(PktGalaxyTemplateDataHeader)) {
                                PktGalaxyTemplateDataHeader dh{};
                                std::memcpy(&dh, data, sizeof(dh));
                                if (dh.dataSize > 0 && dh.dataSize <= kMaxGalaxyTemplateBytes &&
                                    len >= sizeof(PktGalaxyTemplateDataHeader) + dh.dataSize) {
                                    downloadedBlob.assign(data + sizeof(PktGalaxyTemplateDataHeader),
                                                          data + sizeof(PktGalaxyTemplateDataHeader) + dh.dataSize);
                                    gotTemplateData = true;
                                }
                            }
                        }
                    }
                    enet_packet_destroy(ev.packet);
                } else if (ev.type == ENET_EVENT_TYPE_DISCONNECT) {
                    break;
                }
            }
        }
    };

    pumpEvents(1500, [&]() { return gotMeta; });

    if (connected && gotMeta) {
        const uint32_t localMarker = ReadGalaxyMarkerHashW(game0Dir);
        const bool hasLocalStars = FileExistsW(game0Dir + L"\\stars.db");

        if (meta.hasTemplate != 0 && meta.galaxyHash != 0) {
            if (localMarker == meta.galaxyHash && hasLocalStars) {
                std::printf("[Launcher] Galaxy  : matched shared galaxy 0x%08x (%u planets)\n",
                            meta.galaxyHash, meta.planetCount);
            } else {
                const std::wstring cachedPath = cacheDir + L"\\" + HashHexW(meta.galaxyHash) + L".spg";
                std::vector<uint8_t> blob;
                GalaxyTemplateHeader parsed{};
                if (!ReadFileSharedW(cachedPath, blob) || !ParseGalaxyTemplateHeader(blob.data(), blob.size(), parsed)) {
                    PktGalaxyTemplateRequest req{};
                    req.hdr = MakeHeader(PacketType::GalaxyTemplateRequest);
                    req.clientGalaxyHash = localMarker;
                    ENetPacket* rp = enet_packet_create(&req, sizeof(req), ENET_PACKET_FLAG_RELIABLE);
                    enet_peer_send(peer, 0, rp);
                    pumpEvents(8000, [&]() { return gotTemplateData; });
                    if (gotTemplateData && ParseGalaxyTemplateHeader(downloadedBlob.data(), downloadedBlob.size(), parsed)) {
                        blob = std::move(downloadedBlob);
                        WriteFileBytesW(cachedPath, blob.data(), blob.size());
                        WriteFileBytesW(cacheDir + L"\\latest.spg", blob.data(), blob.size());
                    }
                }

                if (!blob.empty()) {
                    if (DirExistsW(game0Dir) && localMarker != meta.galaxyHash) {
                        BackupGame0IfNeeded(game0Dir);
                    }
                    uint32_t outHash = 0;
                    uint16_t outPlanets = 0;
                    if (UnpackGalaxyTemplateToGameDir(blob.data(), blob.size(), game0Dir, outHash, outPlanets)) {
                        std::printf("[Launcher] Galaxy  : synced shared galaxy 0x%08x (%u planets, %zu bytes)\n",
                                    outHash, outPlanets, blob.size());
                    }
                }
            }
        } else {
            // Server has no canonical galaxy yet: try local SharedGalaxy\latest.spg or local marked Game0.
            std::vector<uint8_t> uploadBlob;
            GalaxyTemplateHeader hdr{};
            const std::wstring latestPath = cacheDir + L"\\latest.spg";
            if (ReadFileSharedW(latestPath, uploadBlob) &&
                ParseGalaxyTemplateHeader(uploadBlob.data(), uploadBlob.size(), hdr) &&
                hdr.planetCount >= targetPlanets) {
                if (localMarker != hdr.galaxyHash || !hasLocalStars) {
                    if (DirExistsW(game0Dir) && localMarker != hdr.galaxyHash) {
                        BackupGame0IfNeeded(game0Dir);
                    }
                    uint32_t outHash = 0;
                    uint16_t outPlanets = 0;
                    UnpackGalaxyTemplateToGameDir(uploadBlob.data(), uploadBlob.size(), game0Dir, outHash, outPlanets);
                }
            } else if (hasLocalStars && localMarker != 0) {
                uint32_t packedHash = 0;
                if (PackGalaxyTemplateFromGameDir(game0Dir, targetPlanets, uploadBlob, packedHash)) {
                    WriteFileBytesW(cacheDir + L"\\" + HashHexW(packedHash) + L".spg", uploadBlob.data(), uploadBlob.size());
                    WriteFileBytesW(latestPath, uploadBlob.data(), uploadBlob.size());
                    hdr.galaxyHash = packedHash;
                    hdr.planetCount = targetPlanets;
                }
            } else {
                if (hasLocalStars && localMarker == 0) {
                    BackupGame0IfNeeded(game0Dir);
                }
                SetEnvironmentVariableW(L"SPORE_MP_PUBLISH_GALAXY", L"1");
                std::printf("[Launcher] Galaxy  : will generate & publish canonical %u-planet galaxy\n",
                            targetPlanets);
            }

            if (!uploadBlob.empty()) {
                std::vector<uint8_t> pktBuf(sizeof(PktGalaxyTemplateDataHeader) + uploadBlob.size());
                PktGalaxyTemplateDataHeader dh{};
                dh.hdr = MakeHeader(PacketType::GalaxyTemplateData);
                dh.galaxyHash = hdr.galaxyHash;
                dh.planetCount = hdr.planetCount;
                dh.dataSize = static_cast<uint32_t>(uploadBlob.size());
                std::memcpy(pktBuf.data(), &dh, sizeof(dh));
                std::memcpy(pktBuf.data() + sizeof(PktGalaxyTemplateDataHeader), uploadBlob.data(), uploadBlob.size());
                ENetPacket* ep = enet_packet_create(pktBuf.data(), pktBuf.size(), ENET_PACKET_FLAG_RELIABLE);
                enet_peer_send(peer, 1, ep);
                gotMeta = false;
                pumpEvents(600, [&]() { return gotMeta && meta.hasTemplate != 0; });
                std::printf("[Launcher] Galaxy  : uploaded cached canonical galaxy 0x%08x (%zu bytes)\n",
                            hdr.galaxyHash, uploadBlob.size());
            }
        }
    }

    if (connected) {
        enet_peer_disconnect(peer, 0);
        ENetEvent ev{};
        const uint32_t start = GetTickCount();
        while ((GetTickCount() - start) < 150 && enet_host_service(client, &ev, 10) > 0) {
            if (ev.type == ENET_EVENT_TYPE_RECEIVE) {
                enet_packet_destroy(ev.packet);
            } else if (ev.type == ENET_EVENT_TYPE_DISCONNECT) {
                break;
            }
        }
    }
    enet_host_destroy(client);
    enet_deinitialize();
}

void EnsureLocalDedicatedServer(const std::wstring& exeDir, uint16_t port) {
    std::wstring mutexName = L"Local\\SporeMpDedicatedServer_" + std::to_wstring(port);
    HANDLE hMutex = OpenMutexW(SYNCHRONIZE, FALSE, mutexName.c_str());
    if (hMutex) {
        CloseHandle(hMutex);
        std::printf("[Launcher] Server  : local dedicated server already running (UDP %u)\n", port);
        return;
    }

    std::wstring srvExe = exeDir + L"\\spore_mp_server.exe";
    if (!FileExistsW(srvExe)) {
        std::printf("[Launcher] WARNING: spore_mp_server.exe not found (%ls)\n", srvExe.c_str());
        return;
    }

    std::wstring cmd = L"\"" + srvExe + L"\" --port " + std::to_wstring(port);
    std::vector<wchar_t> cmdBuf(cmd.begin(), cmd.end());
    cmdBuf.push_back(L'\0');

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_SHOWMINNOACTIVE;
    PROCESS_INFORMATION pi{};

    if (CreateProcessW(srvExe.c_str(), cmdBuf.data(), nullptr, nullptr, FALSE,
                       CREATE_NEW_CONSOLE, nullptr, exeDir.c_str(), &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        Sleep(150);
        std::printf("[Launcher] Server  : started spore_mp_server.exe (UDP %u, PID=%lu)\n",
                    port, pi.dwProcessId);
    } else {
        std::printf("[Launcher] WARNING: failed to start spore_mp_server.exe (%lu)\n", GetLastError());
    }
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    bool attachMode = false;
    DWORD attachPid = 0;
    bool windowed = false;
    bool multiInstance = true;
    bool useMainProfile = false;
    bool allowEaOnline = false;
    bool noServer = false;
    uint16_t maxPlanets = 100;
    int autoSaveSec = 45;
    std::wstring serverAddr = L"127.0.0.1:27015";
    std::wstring explicitProfile;
    std::wstring exePath = kDefaultExe;
    std::wstring extraArgs;

    for (int i = 1; i < argc; ++i) {
        std::wstring a = argv[i];
        if (a == L"--help" || a == L"-h") {
            PrintUsage();
            return 0;
        } else if (a == L"--windowed" || a == L"-w") {
            windowed = true;
        } else if (a == L"--no-multi") {
            multiInstance = false;
        } else if (a == L"--no-server") {
            noServer = true;
        } else if (a == L"--server" && i + 1 < argc) {
            serverAddr = argv[++i];
        } else if (a == L"--max-planets" && i + 1 < argc) {
            const int mp = (std::clamp)(_wtoi(argv[++i]), 6, 150);
            maxPlanets = static_cast<uint16_t>(mp);
        } else if (a == L"--autosave" && i + 1 < argc) {
            const int as = _wtoi(argv[++i]);
            autoSaveSec = (as <= 0) ? 0 : (std::clamp)(as, 10, 3600);
        } else if (a == L"--use-main-profile") {
            useMainProfile = true;
        } else if (a == L"--allow-ea-online") {
            allowEaOnline = true;
        } else if (a == L"--profile" && i + 1 < argc) {
            explicitProfile = argv[++i];
        } else if (a == L"--exe" && i + 1 < argc) {
            exePath = argv[++i];
        } else if (a == L"--attach") {
            attachMode = true;
            if (i + 1 < argc && argv[i + 1][0] != L'-') {
                attachPid = static_cast<DWORD>(_wtoi(argv[++i]));
            }
        } else if (a == L"--") {
            for (int j = i + 1; j < argc; ++j) {
                if (!extraArgs.empty()) extraArgs += L" ";
                extraArgs += argv[j];
            }
            break;
        } else {
            if (!extraArgs.empty()) extraArgs += L" ";
            extraArgs += a;
        }
    }

    std::wstring dllPath = GetExeDirectory() + L"\\spore_mp.dll";
    if (!FileExistsW(dllPath)) {
        std::printf("[Launcher] Missing DLL: %ls\n", dllPath.c_str());
        return 1;
    }

    if (attachMode) {
        if (attachPid == 0) attachPid = FindSporePid();
        if (attachPid == 0) {
            std::printf("[Launcher] No running SporeApp.exe found.\n");
            return 1;
        }
        std::printf("[Launcher] Attaching to SporeApp.exe PID=%lu...\n", attachPid);
        HANDLE hProc = OpenProcess(PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION |
                                   PROCESS_VM_OPERATION | PROCESS_VM_WRITE | PROCESS_VM_READ,
                                   FALSE, attachPid);
        if (!hProc) {
            std::printf("[Launcher] OpenProcess failed (%lu)\n", GetLastError());
            return 1;
        }
        bool ok = InjectDll(hProc, dllPath);
        CloseHandle(hProc);
        return ok ? 0 : 1;
    }

    if (!FileExistsW(exePath)) {
        std::printf("[Launcher] SporeApp.exe not found: %ls\n", exePath.c_str());
        return 1;
    }

    if (multiInstance) {
        SetEnvironmentVariableW(L"SPORE_MP_MULTI_INSTANCE", L"1");
    }

    std::wstring slot;
    bool useIsolated = !useMainProfile;
    if (!explicitProfile.empty()) {
        slot = explicitProfile;
        useIsolated = true;
    } else if (useMainProfile) {
        slot = L"instance_1";
        useIsolated = false;
    } else {
        for (int idx = 1; idx <= 16; ++idx) {
            std::wstring candidate = L"instance_" + std::to_wstring(idx);
            if (!IsSlotTaken(candidate)) {
                slot = candidate;
                break;
            }
        }
        if (slot.empty()) {
            slot = L"instance_" + std::to_wstring(GetCurrentProcessId());
        }
        useIsolated = true;
    }

    SetEnvironmentVariableW(L"SPORE_MP_PROFILE_SLOT", slot.c_str());
    std::wstring profileDir;
    if (useIsolated) {
        profileDir = GetExeDirectory() + L"\\profiles\\" + slot;
        std::wstring prefsDir = profileDir + L"\\AppData\\Roaming\\SPORE\\Preferences";
        std::wstring localDir = profileDir + L"\\AppData\\Local";
        std::wstring docsDir = profileDir + L"\\Documents";
        EnsureDirRecursive(prefsDir);
        EnsureDirRecursive(localDir);
        EnsureDirRecursive(docsDir);
        SeedPreferencesIfMissing(prefsDir);
        SetEnvironmentVariableW(L"SPORE_MP_PROFILE_DIR", profileDir.c_str());
        std::printf("[Launcher] Profile : %ls (isolated: %ls)\n", slot.c_str(), profileDir.c_str());
    } else {
        SetEnvironmentVariableW(L"SPORE_MP_PROFILE_DIR", nullptr);
        std::printf("[Launcher] Profile : default (%%APPDATA%%\\SPORE)\n");
    }

    if (!allowEaOnline) {
        SetEnvironmentVariableW(L"SPORE_MP_OFFLINE", L"1");
        std::printf("[Launcher] Offline : EA/Spore.com auto-login blocked\n");
    } else {
        SetEnvironmentVariableW(L"SPORE_MP_OFFLINE", nullptr);
    }

    uint16_t srvPort = 27015;
    std::string srvHost = "127.0.0.1";
    const bool isLocalSrv = SplitServerAddr(serverAddr, srvHost, srvPort);
    if (!noServer && isLocalSrv) {
        EnsureLocalDedicatedServer(GetExeDirectory(), srvPort);
    }
    SetEnvironmentVariableW(L"SPORE_MP_SERVER_ADDR", noServer ? nullptr : serverAddr.c_str());

    const std::wstring maxPlanetsW = std::to_wstring(maxPlanets);
    const std::wstring autoSaveW = std::to_wstring(autoSaveSec);
    SetEnvironmentVariableW(L"SPORE_MP_MAX_PLANETS", maxPlanetsW.c_str());
    SetEnvironmentVariableW(L"SPORE_MP_AUTOSAVE_SEC", autoSaveW.c_str());

    if (!noServer && useIsolated && !profileDir.empty()) {
        SyncSharedGalaxyForProfile(srvHost, srvPort, profileDir + L"\\AppData\\Roaming", maxPlanets);
    }

    std::wstring workDir = DirName(exePath);
    std::wstring cmdLine = L"\"" + exePath + L"\"";
    if (windowed) cmdLine += L" -w";
    if (multiInstance) cmdLine += L" -multipleInstances";
    if (!extraArgs.empty()) cmdLine += L" " + extraArgs;

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};

    std::vector<wchar_t> cmdBuf(cmdLine.begin(), cmdLine.end());
    cmdBuf.push_back(L'\0');

    std::printf("[Launcher] Starting: %ls\n", cmdLine.c_str());
    std::printf("[Launcher] WorkDir : %ls\n", workDir.c_str());
    std::printf("[Launcher] DLL     : %ls\n", dllPath.c_str());

    if (!CreateProcessW(exePath.c_str(), cmdBuf.data(), nullptr, nullptr, FALSE,
                        CREATE_SUSPENDED, nullptr, workDir.c_str(), &si, &pi)) {
        std::printf("[Launcher] CreateProcessW failed (%lu)\n", GetLastError());
        return 1;
    }

    std::printf("[Launcher] Created suspended process PID=%lu\n", pi.dwProcessId);
    bool ok = InjectDll(pi.hProcess, dllPath);
    if (!ok) {
        std::printf("[Launcher] Terminating process due to injection failure.\n");
        TerminateProcess(pi.hProcess, 1);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return 1;
    }

    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    std::printf("[Launcher] Process resumed. Press F9 or Insert in-game to toggle overlay.\n");
    return 0;
}
