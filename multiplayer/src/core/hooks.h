#pragma once

#include <cstdint>
#include <string>

namespace spore_mp {

// Runtime ASLR image base and rebasing helper for static GA addresses (0x00400000-based).
uintptr_t GetGameImageBase();
uintptr_t RebaseGameAddr(uintptr_t staticVa);
std::wstring GetActiveGame0DirW();

// Called during DLL_PROCESS_ATTACH (before SteamStub/WinMain resumes).
bool InstallEarlyHooks();

// Waits until SteamStub decrypts .text, verifies GA signatures, and installs Cell Stage hooks.
bool WaitForGameUnpackedAndInstallCellHooks();

void ShutdownAllHooks();

struct HookStats {
    bool cellHooksInstalled = false;
    uint64_t updateCalls = 0;
    uint64_t updateCellsCalls = 0;
    uint64_t damageEvents = 0;
    uint64_t deathEvents = 0;
};

HookStats GetHookStats();

}  // namespace spore_mp
