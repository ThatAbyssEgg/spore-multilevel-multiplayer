#include <windows.h>
#include <tlhelp32.h>
#include <cstdio>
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
        "  spore_mp_launcher.exe [--windowed] [--no-multi] [--profile <name>] [--use-main-profile] [--allow-ea-online] [--exe <path>] [-- <args...>]\n"
        "  spore_mp_launcher.exe --attach [pid]\n");
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    bool attachMode = false;
    DWORD attachPid = 0;
    bool windowed = false;
    bool multiInstance = true;
    bool useMainProfile = false;
    bool allowEaOnline = false;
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
