#include "ui/overlay_dx9.h"
#include "core/hooks.h"
#include "core/log.h"
#include "game/cell_inspector.h"
#include "game/cell_sync.h"
#include "net/net_manager.h"

#include <MinHook.h>
#include <d3d9.h>
#include <imgui.h>
#include <imgui_impl_dx9.h>
#include <imgui_impl_win32.h>
#include <windows.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace spore_mp::ui {

namespace {

using Fn_Present = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, const RECT*, const RECT*, HWND, const RGNDATA*);
using Fn_Reset   = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, D3DPRESENT_PARAMETERS*);

Fn_Present g_origPresent   = nullptr;
Fn_Reset   g_origReset     = nullptr;
void*      g_presentTarget = nullptr;
void*      g_resetTarget   = nullptr;

std::atomic<bool> g_overlayInstalled{false};
std::atomic<bool> g_shuttingDown{false};
bool    g_imguiInited = false;
bool    g_showOverlay = true;
HWND    g_gameHwnd = nullptr;
WNDPROC g_origWndProc = nullptr;
IDirect3DDevice9* g_device = nullptr;

// UI state
char g_playerNameBuf[32] = "CellPlayer";
char g_hostIpBuf[64]     = "127.0.0.1";
int  g_port              = 27015;
char g_chatInputBuf[192] = "";

bool IsMouseMessage(UINT msg) {
    return msg == WM_LBUTTONDOWN || msg == WM_LBUTTONUP || msg == WM_LBUTTONDBLCLK ||
           msg == WM_RBUTTONDOWN || msg == WM_RBUTTONUP || msg == WM_RBUTTONDBLCLK ||
           msg == WM_MBUTTONDOWN || msg == WM_MBUTTONUP || msg == WM_MBUTTONDBLCLK ||
           msg == WM_MOUSEWHEEL || msg == WM_MOUSEHWHEEL;
}

bool IsKeyMessage(UINT msg) {
    return msg == WM_KEYDOWN || msg == WM_KEYUP || msg == WM_SYSKEYDOWN || msg == WM_SYSKEYUP ||
           msg == WM_CHAR;
}

LRESULT CALLBACK Hook_WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_KEYDOWN && (wParam == VK_F9 || wParam == VK_INSERT) && ((lParam & (1 << 30)) == 0)) {
        g_showOverlay = !g_showOverlay;
        return 0;
    }

    if (g_imguiInited && g_showOverlay) {
        if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wParam, lParam)) {
            return 1;
        }
        const ImGuiIO& io = ImGui::GetIO();
        if (io.WantCaptureMouse && IsMouseMessage(msg)) {
            return 1;
        }
        if (io.WantCaptureKeyboard && IsKeyMessage(msg)) {
            return 1;
        }
    }

    return CallWindowProcA(g_origWndProc, hwnd, msg, wParam, lParam);
}

void DrawNetworkTab() {
    auto snap = net::GetNetManager().GetStatusSnapshot();
    auto syncSnap = game::sync::GetSyncSnapshot();

    const char* roleStr = "Offline";
    if (snap.role == net::NetRole::Host) roleStr = "Host";
    else if (snap.role == net::NetRole::Client) roleStr = snap.connected ? "Client (Connected)" : "Client (Connecting...)";

    ImGui::Text("Status: %s | Local ID: %u | ENet: %s",
                roleStr, snap.localPlayerId, snap.initialized ? "OK" : "ERR");
    if (snap.role == net::NetRole::Client) {
        ImGui::SameLine();
        ImGui::Text("| RTT: %u ms", snap.pingMs);
    }
    if (!snap.lastError.empty()) {
        ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.35f, 1.0f), "Error: %s", snap.lastError.c_str());
    }

    ImGui::Separator();
    ImGui::InputText("Player Name", g_playerNameBuf, sizeof(g_playerNameBuf));
    ImGui::InputInt("UDP Port", &g_port);
    if (g_port < 1024) g_port = 1024;
    if (g_port > 65535) g_port = 65535;

    if (snap.role == net::NetRole::Offline) {
        if (ImGui::Button("Host Session")) {
            net::GetNetManager().StartHost(static_cast<uint16_t>(g_port), g_playerNameBuf);
        }
        ImGui::Separator();
        ImGui::InputText("Host IP", g_hostIpBuf, sizeof(g_hostIpBuf));
        if (ImGui::Button("Join Host")) {
            net::GetNetManager().Connect(g_hostIpBuf, static_cast<uint16_t>(g_port), g_playerNameBuf);
        }
    } else {
        if (ImGui::Button("Disconnect")) {
            net::GetNetManager().Disconnect();
        }
    }

    ImGui::Separator();
    bool autoTp = syncSnap.autoTeleportToHost;
    if (ImGui::Checkbox("Auto-teleport to Host on join", &autoTp)) {
        game::sync::SetAutoTeleportToHost(autoTp);
    }
    ImGui::SameLine();
    bool pvp = syncSnap.pvpEnabled;
    if (ImGui::Checkbox("Sandbox PvP", &pvp)) {
        game::sync::SetPvpEnabled(pvp);
    }
    ImGui::SameLine();
    bool worldSync = syncSnap.worldSyncEnabled;
    if (ImGui::Checkbox("World Sync (Food & NPCs)", &worldSync)) {
        game::sync::SetWorldSyncEnabled(worldSync);
    }
    if (snap.connected) {
        ImGui::Text("Sync TX/RX: %llu / %llu | Remote Cells: %u | PvP Sent/Recv: %llu / %llu",
                    syncSnap.statesSent, syncSnap.statesRecv, syncSnap.remoteSpawnedCount,
                    syncSnap.pvpHitsSent, syncSnap.pvpHitsRecv);
        ImGui::Text("Assets TX/RX/Inst: %llu / %llu / %llu",
                    syncSnap.assetsSent, syncSnap.assetsRecv, syncSnap.assetsInstalled);
        if (syncSnap.worldTierMatched) {
            ImGui::Text("World: %u (Lvl %d synced) | Snap TX/RX: %llu / %llu | Int: %llu",
                        syncSnap.worldSyncedCount,
                        syncSnap.localLevelTier + 1,
                        syncSnap.worldSnapshotsSent,
                        syncSnap.worldSnapshotsRecv,
                        syncSnap.worldInteracts);
        } else if (snap.role == net::NetRole::Client && syncSnap.worldHostLevelTier >= 0) {
            ImGui::Text("World: Local Lvl %d (Host Lvl %d) | Snap RX: %llu",
                        syncSnap.localLevelTier + 1,
                        syncSnap.worldHostLevelTier + 1,
                        syncSnap.worldSnapshotsRecv);
        } else {
            ImGui::Text("World: %u | Snap TX/RX: %llu / %llu | Int: %llu",
                        syncSnap.worldSyncedCount,
                        syncSnap.worldSnapshotsSent,
                        syncSnap.worldSnapshotsRecv,
                        syncSnap.worldInteracts);
        }
        if (snap.role == net::NetRole::Client) {
            ImGui::SameLine();
            if (ImGui::SmallButton("Teleport to Host")) {
                game::sync::RequestTeleportToPlayer(1);
            }
        }
    }

    ImGui::Separator();
    ImGui::Text("Peers (%zu):", snap.peers.size());
    if (ImGui::BeginTable("peers_tbl", 4, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg)) {
        ImGui::TableSetupColumn("ID", ImGuiTableColumnFlags_WidthFixed, 34.0f);
        ImGui::TableSetupColumn("Name");
        ImGui::TableSetupColumn("Ping", ImGuiTableColumnFlags_WidthFixed, 56.0f);
        ImGui::TableSetupColumn("Cell Stage", ImGuiTableColumnFlags_WidthFixed, 220.0f);
        ImGui::TableHeadersRow();
        for (const auto& p : snap.peers) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn(); ImGui::Text("%u", p.playerId);
            ImGui::TableNextColumn(); ImGui::TextUnformatted(p.name.c_str());
            ImGui::TableNextColumn(); ImGui::Text("%u ms", p.pingMs);
            ImGui::TableNextColumn();
            if (p.playerId == snap.localPlayerId) {
                ImGui::Text("Local (Lvl %d)", syncSnap.localLevelTier + 1);
            } else if (snap.connected) {
                const game::sync::RemotePlayerSummary* found = nullptr;
                for (const auto& rp : syncSnap.players) {
                    if (rp.playerId == p.playerId) {
                        found = &rp;
                        break;
                    }
                }
                if (found && found->inCellStage) {
                    if (found->outOfLevelRange) {
                        ImGui::Text("Lvl %d (%s)",
                                    found->levelTier + 1,
                                    found->tierDelta > 0 ? "Too big" : "Too small");
                    } else {
                        if (found->tierDelta != 0) {
                            ImGui::Text("Lvl %d (%+d) (%.0f,%.0f) HP=%d%s",
                                        found->levelTier + 1,
                                        found->tierDelta,
                                        found->pos.x, found->pos.y,
                                        found->hp,
                                        found->waitingAsset ? " [.cll]" : "");
                        } else {
                            ImGui::Text("Lvl %d (%.0f,%.0f) HP=%d%s",
                                        found->levelTier + 1,
                                        found->pos.x, found->pos.y,
                                        found->hp,
                                        found->waitingAsset ? " [.cll]" : "");
                        }
                        ImGui::SameLine();
                        std::string btnLabel = "Warp##" + std::to_string(p.playerId);
                        if (ImGui::SmallButton(btnLabel.c_str())) {
                            game::sync::RequestTeleportToPlayer(p.playerId);
                        }
                    }
                } else if (found && found->inEditor) {
                    ImGui::TextUnformatted("Editing...");
                } else {
                    ImGui::TextUnformatted("Menu / Idle");
                }
            } else {
                ImGui::TextUnformatted("-");
            }
        }
        ImGui::EndTable();
    }

    ImGui::Separator();
    ImGui::Text("Chat:");
    if (ImGui::BeginChild("chat_scroll", ImVec2(0, 120), true)) {
        for (const auto& m : snap.chat) {
            ImGui::TextWrapped("[%s #%u]: %s", m.senderName.c_str(), m.senderId, m.text.c_str());
        }
        if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY()) {
            ImGui::SetScrollHereY(1.0f);
        }
    }
    ImGui::EndChild();

    bool sendPressed = ImGui::InputText("##chat_in", g_chatInputBuf, sizeof(g_chatInputBuf),
                                        ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine();
    sendPressed |= ImGui::Button("Send");
    if (sendPressed && g_chatInputBuf[0] != '\0') {
        net::GetNetManager().SendChat(g_chatInputBuf);
        g_chatInputBuf[0] = '\0';
    }
}

void DrawCellInspectorTab() {
    const auto hstats = GetHookStats();
    const auto snap = game::GetInspectorSnapshot();

    ImGui::Text("Hooks: %s | sUpdate: %llu | sUpdateCells: %llu | Dmg: %llu | Deaths: %llu",
                hstats.cellHooksInstalled ? "ACTIVE" : "OFF",
                hstats.updateCalls, hstats.updateCellsCalls,
                hstats.damageEvents, hstats.deathEvents);

    if (!snap.inCellStage) {
        ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.3f, 1.0f),
                           "Not in Cell Stage (enter Cell Stage to inspect cells).");
        return;
    }

    ImGui::Text("cCellGame: 0x%08X | Avatar ID: 0x%08X | LevelPts: %d | Paused: %d | ActiveCells: %u",
                static_cast<unsigned>(snap.cellGamePtr), snap.avatarCellId,
                snap.levelPoints, snap.pausedState, snap.totalActiveCells);

    if (snap.hasAvatar) {
        ImGui::Text("Avatar: pos=(%.2f, %.2f, %.2f) vel=(%.2f, %.2f) scale=%.2f hp=%d def=0x%08X",
                    snap.avatar.pos.x, snap.avatar.pos.y, snap.avatar.pos.z,
                    snap.avatar.vel.x, snap.avatar.vel.y,
                    snap.avatar.scale, snap.avatar.hp, snap.avatar.defId);
    }

    if (ImGui::Button("Spawn Test Remote Cell (No-AI)")) {
        game::QueueTestSpawnDummy();
    }
    ImGui::SameLine();
    if (ImGui::Button("Despawn Test Cells")) {
        game::QueueTestDespawnDummies();
    }
    ImGui::SameLine();
    ImGui::Text("Test cells: %u", snap.remoteTestCount);

    ImGui::Separator();
    if (ImGui::BeginTable("cells_tbl", 8,
                          ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY,
                          ImVec2(0, 220))) {
        ImGui::TableSetupColumn("ID", ImGuiTableColumnFlags_WidthFixed, 76.0f);
        ImGui::TableSetupColumn("Tag", ImGuiTableColumnFlags_WidthFixed, 56.0f);
        ImGui::TableSetupColumn("Def", ImGuiTableColumnFlags_WidthFixed, 76.0f);
        ImGui::TableSetupColumn("Pos (X, Y)");
        ImGui::TableSetupColumn("Scale", ImGuiTableColumnFlags_WidthFixed, 48.0f);
        ImGui::TableSetupColumn("HP", ImGuiTableColumnFlags_WidthFixed, 36.0f);
        ImGui::TableSetupColumn("NoAI", ImGuiTableColumnFlags_WidthFixed, 38.0f);
        ImGui::TableSetupColumn("Gfx", ImGuiTableColumnFlags_WidthFixed, 70.0f);
        ImGui::TableHeadersRow();

        for (const auto& c : snap.cells) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn(); ImGui::Text("0x%08X", c.id);
            ImGui::TableNextColumn();
            if (c.isAvatar) ImGui::TextColored(ImVec4(0.3f, 1.0f, 0.4f, 1.0f), "AVATAR");
            else if (c.remotePlayerId != 0) ImGui::TextColored(ImVec4(0.2f, 0.9f, 1.0f, 1.0f), "P#%u", c.remotePlayerId);
            else if (c.worldNetId != 0) ImGui::TextColored(ImVec4(0.4f, 0.9f, 1.0f, 1.0f), "WORLD");
            else if (c.isRemoteTest) ImGui::TextColored(ImVec4(0.3f, 0.8f, 1.0f, 1.0f), "REMOTE");
            else ImGui::TextUnformatted("NPC");
            ImGui::TableNextColumn(); ImGui::Text("0x%08X", c.defId);
            ImGui::TableNextColumn(); ImGui::Text("%.1f, %.1f", c.pos.x, c.pos.y);
            ImGui::TableNextColumn(); ImGui::Text("%.2f", c.scale);
            ImGui::TableNextColumn(); ImGui::Text("%d", c.hp);
            ImGui::TableNextColumn(); ImGui::Text("%u", c.skipDispatch);
            ImGui::TableNextColumn(); ImGui::Text("0x%X", c.gfxId);
        }
        ImGui::EndTable();
    }
}

void DrawLogTab() {
    const auto lines = GetLogSnapshot();
    if (ImGui::BeginChild("log_scroll", ImVec2(0, 320), true)) {
        for (const auto& line : lines) {
            ImGui::TextUnformatted(line.c_str());
        }
        if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY()) {
            ImGui::SetScrollHereY(1.0f);
        }
    }
    ImGui::EndChild();
}

void RenderOverlay(IDirect3DDevice9* dev) {
    if (g_shuttingDown.load()) return;

    if (!g_imguiInited) {
        D3DDEVICE_CREATION_PARAMETERS params{};
        if (FAILED(dev->GetCreationParameters(&params)) || !params.hFocusWindow) {
            return;
        }
        g_device = dev;
        g_gameHwnd = params.hFocusWindow;

        IMGUI_CHECKVERSION();
        ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;  // Do not drop imgui.ini into Steam folder!
        ImGui::StyleColorsDark();

        if (!ImGui_ImplWin32_Init(g_gameHwnd)) {
            LogMsg("[UI] ImGui_ImplWin32_Init failed");
            ImGui::DestroyContext();
            return;
        }
        if (!ImGui_ImplDX9_Init(dev)) {
            LogMsg("[UI] ImGui_ImplDX9_Init failed");
            ImGui_ImplWin32_Shutdown();
            ImGui::DestroyContext();
            return;
        }

        g_origWndProc = reinterpret_cast<WNDPROC>(
            SetWindowLongPtrA(g_gameHwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(Hook_WndProc)));
        g_imguiInited = true;
        LogMsg("[UI] ImGui DX9 overlay initialized (hwnd=0x%p, toggle F9/Insert)", g_gameHwnd);
    }

    if (!g_showOverlay || dev != g_device) {
        return;
    }

    ImGui_ImplDX9_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();

    ImGui::SetNextWindowSize(ImVec2(590, 470), ImGuiCond_FirstUseEver);
    if (ImGui::Begin("Spore Multiplayer (Cell Stage - v0.4.2)  [F9 / Insert]", &g_showOverlay)) {
        if (ImGui::BeginTabBar("mp_tabs")) {
            if (ImGui::BeginTabItem("Network")) {
                DrawNetworkTab();
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("Cell Inspector")) {
                DrawCellInspectorTab();
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("Log")) {
                DrawLogTab();
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }
    }
    ImGui::End();

    ImGui::EndFrame();
    ImGui::Render();
    ImGui_ImplDX9_RenderDrawData(ImGui::GetDrawData());
}

HRESULT STDMETHODCALLTYPE Hook_Present(IDirect3DDevice9* dev,
                                       const RECT* pSourceRect,
                                       const RECT* pDestRect,
                                       HWND hDestWindowOverride,
                                       const RGNDATA* pDirtyRegion) {
    static thread_local bool inPresent = false;
    if (!inPresent && dev && !g_shuttingDown.load()) {
        inPresent = true;

        IDirect3DSurface9* backBuf = nullptr;
        IDirect3DSurface9* prevRt = nullptr;
        D3DVIEWPORT9 prevVp{};
        const bool haveVp = SUCCEEDED(dev->GetViewport(&prevVp));

        if (SUCCEEDED(dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &backBuf)) && backBuf) {
            dev->GetRenderTarget(0, &prevRt);
            if (prevRt != backBuf) {
                dev->SetRenderTarget(0, backBuf);
            }

            D3DSURFACE_DESC desc{};
            if (SUCCEEDED(backBuf->GetDesc(&desc)) && desc.Width > 0 && desc.Height > 0) {
                D3DVIEWPORT9 fullVp{};
                fullVp.X = 0;
                fullVp.Y = 0;
                fullVp.Width = desc.Width;
                fullVp.Height = desc.Height;
                fullVp.MinZ = 0.0f;
                fullVp.MaxZ = 1.0f;
                dev->SetViewport(&fullVp);
            }

            if (SUCCEEDED(dev->BeginScene())) {
                RenderOverlay(dev);
                dev->EndScene();
            }

            if (prevRt && prevRt != backBuf) {
                dev->SetRenderTarget(0, prevRt);
            }
            if (haveVp) {
                dev->SetViewport(&prevVp);
            }
            if (prevRt) {
                prevRt->Release();
            }
            backBuf->Release();
        }

        inPresent = false;
    }
    return g_origPresent(dev, pSourceRect, pDestRect, hDestWindowOverride, pDirtyRegion);
}

HRESULT STDMETHODCALLTYPE Hook_Reset(IDirect3DDevice9* dev, D3DPRESENT_PARAMETERS* pPresentationParameters) {
    if (g_imguiInited && dev == g_device) {
        ImGui_ImplDX9_InvalidateDeviceObjects();
    }
    HRESULT hr = g_origReset(dev, pPresentationParameters);
    if (SUCCEEDED(hr) && g_imguiInited && dev == g_device) {
        ImGui_ImplDX9_CreateDeviceObjects();
    }
    return hr;
}

bool GetD3D9DeviceVtable(void** outReset, void** outPresent) {
    HMODULE hD3D9 = nullptr;
    for (int i = 0; i < 300; ++i) {
        hD3D9 = GetModuleHandleA("d3d9.dll");
        if (hD3D9) break;
        Sleep(100);
    }
    if (!hD3D9) {
        LogMsg("[UI] d3d9.dll did not load in time");
        return false;
    }

    using Fn_Direct3DCreate9 = IDirect3D9*(WINAPI*)(UINT);
    auto fnCreate = reinterpret_cast<Fn_Direct3DCreate9>(GetProcAddress(hD3D9, "Direct3DCreate9"));
    if (!fnCreate) {
        LogMsg("[UI] Direct3DCreate9 export missing");
        return false;
    }

    IDirect3D9* d3d = fnCreate(D3D_SDK_VERSION);
    if (!d3d) {
        LogMsg("[UI] Direct3DCreate9 failed");
        return false;
    }

    WNDCLASSEXA wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = DefWindowProcA;
    wc.hInstance = GetModuleHandleA(nullptr);
    wc.lpszClassName = "SporeMpDummyD3D9";
    RegisterClassExA(&wc);

    HWND hwnd = CreateWindowExA(0, wc.lpszClassName, "", WS_OVERLAPPEDWINDOW,
                                0, 0, 100, 100, nullptr, nullptr, wc.hInstance, nullptr);
    if (!hwnd) {
        d3d->Release();
        UnregisterClassA(wc.lpszClassName, wc.hInstance);
        return false;
    }

    D3DPRESENT_PARAMETERS pp{};
    pp.Windowed = TRUE;
    pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
    pp.hDeviceWindow = hwnd;

    IDirect3DDevice9* dev = nullptr;
    HRESULT hr = d3d->CreateDevice(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, hwnd,
                                   D3DCREATE_SOFTWARE_VERTEXPROCESSING, &pp, &dev);
    if (FAILED(hr)) {
        hr = d3d->CreateDevice(D3DADAPTER_DEFAULT, D3DDEVTYPE_NULLREF, hwnd,
                               D3DCREATE_SOFTWARE_VERTEXPROCESSING, &pp, &dev);
    }

    bool ok = false;
    if (SUCCEEDED(hr) && dev) {
        void** vtbl = *reinterpret_cast<void***>(dev);
        *outReset = vtbl[16];    // IDirect3DDevice9::Reset
        *outPresent = vtbl[17];  // IDirect3DDevice9::Present
        ok = true;
        dev->Release();
    } else {
        LogMsg("[UI] Dummy CreateDevice failed: 0x%08x", static_cast<unsigned>(hr));
    }

    d3d->Release();
    DestroyWindow(hwnd);
    UnregisterClassA(wc.lpszClassName, wc.hInstance);
    return ok;
}

}  // namespace

bool InstallD3D9Overlay() {
    if (g_overlayInstalled.load()) return true;

    void* resetPtr = nullptr;
    void* presentPtr = nullptr;
    if (!GetD3D9DeviceVtable(&resetPtr, &presentPtr)) {
        return false;
    }

    g_resetTarget = resetPtr;
    g_presentTarget = presentPtr;

    if (MH_CreateHook(resetPtr, reinterpret_cast<void*>(&Hook_Reset),
                      reinterpret_cast<void**>(&g_origReset)) != MH_OK ||
        MH_EnableHook(resetPtr) != MH_OK) {
        LogMsg("[UI] Failed to hook IDirect3DDevice9::Reset");
        return false;
    }

    if (MH_CreateHook(presentPtr, reinterpret_cast<void*>(&Hook_Present),
                      reinterpret_cast<void**>(&g_origPresent)) != MH_OK ||
        MH_EnableHook(presentPtr) != MH_OK) {
        LogMsg("[UI] Failed to hook IDirect3DDevice9::Present");
        return false;
    }

    g_overlayInstalled.store(true);
    LogMsg("[UI] Hooked D3D9 Reset @ 0x%p and Present @ 0x%p", resetPtr, presentPtr);
    return true;
}

void ShutdownD3D9Overlay() {
    g_shuttingDown.store(true);
    if (g_origWndProc && g_gameHwnd && IsWindow(g_gameHwnd)) {
        SetWindowLongPtrA(g_gameHwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(g_origWndProc));
        g_origWndProc = nullptr;
    }
    if (g_imguiInited) {
        ImGui_ImplDX9_Shutdown();
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();
        g_imguiInited = false;
    }
    g_overlayInstalled.store(false);
}

}  // namespace spore_mp::ui
