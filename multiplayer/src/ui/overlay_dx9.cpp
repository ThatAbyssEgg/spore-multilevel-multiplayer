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

#include <algorithm>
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
ImFont* g_fontRegular = nullptr;
ImFont* g_fontBold    = nullptr;
ImFont* g_fontSmall   = nullptr;

// UI state
char g_playerNameBuf[32] = "CellPlayer";
char g_hostIpBuf[64]     = "127.0.0.1";
int  g_port              = 27015;
char g_roomInputBuf[48]  = "";
char g_chatInputBuf[192] = "";
bool g_serverEnvLoaded   = false;

void EnsureServerEnvDefaultsLoaded() {
    if (g_serverEnvLoaded) return;
    g_serverEnvLoaded = true;
    char buf[128] = {};
    DWORD len = GetEnvironmentVariableA("SPORE_MP_SERVER_ADDR", buf, sizeof(buf));
    if (len == 0 || len >= sizeof(buf)) return;
    std::string s(buf, len);
    const size_t colon = s.rfind(':');
    std::string host = (colon != std::string::npos) ? s.substr(0, colon) : s;
    if (!host.empty()) {
        std::strncpy(g_hostIpBuf, host.c_str(), sizeof(g_hostIpBuf) - 1);
        g_hostIpBuf[sizeof(g_hostIpBuf) - 1] = '\0';
    }
    if (colon != std::string::npos) {
        const int p = std::atoi(s.substr(colon + 1).c_str());
        if (p >= 1024 && p <= 65535) {
            g_port = p;
        }
    }
}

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
    if (msg == WM_DESTROY) {
        game::sync::SetAutoConnectEnabled(false);
        net::GetNetManager().Disconnect();
    }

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
    EnsureServerEnvDefaultsLoaded();
    auto snap = net::GetNetManager().GetStatusSnapshot();
    auto syncSnap = game::sync::GetSyncSnapshot();

    const char* roleStr = "Offline";
    if (snap.role == net::NetRole::Host) {
        roleStr = "Host (Local P2P)";
    } else if (snap.role == net::NetRole::Client) {
        if (!snap.connected) roleStr = "Connecting...";
        else roleStr = snap.isDedicatedServer ? "Server (Connected)" : "Client (P2P)";
    }

    ImGui::Text("Status: %s | ID: %u | Role: %s | ENet: %s",
                roleStr,
                snap.localPlayerId,
                syncSnap.isWorldAuthority ? "World Leader" : "Peer",
                snap.initialized ? "OK" : "ERR");
    if (snap.role == net::NetRole::Client) {
        ImGui::SameLine();
        ImGui::Text("| RTT: %u ms", snap.pingMs);
    }
    if (!snap.lastError.empty()) {
        ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.35f, 1.0f), "Error: %s", snap.lastError.c_str());
    }

    ImGui::Separator();
    ImGui::TextColored(ImVec4(0.98f, 0.82f, 0.34f, 1.0f), u8"Подключение к серверу");
    ImGui::InputText("Player Name", g_playerNameBuf, sizeof(g_playerNameBuf));
    ImGui::InputText("Server IP", g_hostIpBuf, sizeof(g_hostIpBuf));
    ImGui::InputInt("UDP Port", &g_port);
    if (g_port < 1024) g_port = 1024;
    if (g_port > 65535) g_port = 65535;

    if (snap.role == net::NetRole::Offline) {
        if (ImGui::Button("Connect to Server")) {
            net::GetNetManager().Connect(g_hostIpBuf, static_cast<uint16_t>(g_port), g_playerNameBuf);
        }
        ImGui::SameLine();
        if (ImGui::Button("Host Local (P2P)")) {
            net::GetNetManager().StartHost(static_cast<uint16_t>(g_port), g_playerNameBuf);
        }
    } else {
        if (ImGui::Button("Disconnect")) {
            game::sync::SetAutoConnectEnabled(false);
            net::GetNetManager().Disconnect();
        }
    }
    ImGui::SameLine();
    bool autoConn = syncSnap.autoConnectEnabled;
    if (ImGui::Checkbox("Auto-connect", &autoConn)) {
        game::sync::SetAutoConnectEnabled(autoConn);
    }

    ImGui::Separator();
    ImGui::TextColored(ImVec4(0.55f, 0.88f, 1.0f, 1.0f), u8"Галактика и комнаты");
    ImGui::Text("Shared Galaxy: %s (0x%08x, %u pl.) | Detected: %s (0x%08x) | Room: %s",
                syncSnap.localGalaxyHash != 0 ? "Synced" : (snap.serverHasGalaxyTemplate ? "ServerReady" : "Pending"),
                syncSnap.localGalaxyHash != 0 ? syncSnap.localGalaxyHash : snap.serverGalaxyHash,
                syncSnap.localGalaxyPlanetCount != 0 ? syncSnap.localGalaxyPlanetCount : snap.serverGalaxyPlanetCount,
                syncSnap.detectedPlanetName.empty() ? "-" : syncSnap.detectedPlanetName.c_str(),
                syncSnap.detectedPlanetKey,
                snap.currentRoomId.empty() ? "-" : snap.currentRoomId.c_str());
    bool autoRoom = syncSnap.autoRoomByPlanet;
    if (ImGui::Checkbox("Auto-bind to Current Planet", &autoRoom)) {
        game::sync::SetAutoRoomByPlanet(autoRoom);
    }

    ImGui::Separator();
    ImGui::TextColored(ImVec4(0.50f, 0.96f, 0.72f, 1.0f), u8"Автосохранение");
    bool autoSave = syncSnap.autoSaveEnabled;
    if (ImGui::Checkbox(u8"Автосохранение", &autoSave)) {
        game::sync::SetAutoSaveEnabled(autoSave);
    }
    ImGui::SameLine();
    int autoSec = syncSnap.autoSaveIntervalSec;
    ImGui::SetNextItemWidth(90.0f);
    if (ImGui::InputInt(u8"Интервал (сек)", &autoSec, 15, 60)) {
        game::sync::SetAutoSaveIntervalSec(autoSec);
    }
    if (ImGui::SmallButton(u8"Тест 30с")) game::sync::SetAutoSaveIntervalSec(30);
    ImGui::SameLine();
    if (ImGui::SmallButton(u8"45с")) game::sync::SetAutoSaveIntervalSec(45);
    ImGui::SameLine();
    if (ImGui::SmallButton(u8"Норм 3м")) game::sync::SetAutoSaveIntervalSec(180);
    ImGui::SameLine();
    if (ImGui::SmallButton(u8"5м")) game::sync::SetAutoSaveIntervalSec(300);
    ImGui::SameLine();
    if (ImGui::SmallButton(u8"Сохранить сейчас")) {
        game::sync::RequestManualSaveNow();
    }
    ImGui::Text(u8"Сохранений: %u | Статус: %s | До след.: %u с",
                syncSnap.autoSaveCount,
                syncSnap.lastAutoSaveStatus.c_str(),
                syncSnap.msUntilNextAutoSave / 1000u);
    if (snap.connected && snap.isDedicatedServer) {
        ImGui::InputText("Room Name", g_roomInputBuf, sizeof(g_roomInputBuf));
        ImGui::SameLine();
        if (ImGui::Button("Join Room") && g_roomInputBuf[0] != '\0') {
            game::sync::RequestManualRoomJoin(g_roomInputBuf, g_roomInputBuf);
        }
        if (!snap.rooms.empty()) {
            if (ImGui::BeginTable("rooms_tbl", 4,
                                  ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY,
                                  ImVec2(0, 74))) {
                ImGui::TableSetupColumn("Room (Planet)");
                ImGui::TableSetupColumn("Host", ImGuiTableColumnFlags_WidthFixed, 95.0f);
                ImGui::TableSetupColumn("Players", ImGuiTableColumnFlags_WidthFixed, 58.0f);
                ImGui::TableSetupColumn("Action", ImGuiTableColumnFlags_WidthFixed, 64.0f);
                ImGui::TableHeadersRow();
                for (const auto& r : snap.rooms) {
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    if (r.planetName != r.roomId && !r.planetName.empty()) {
                        ImGui::Text("%s (%s)", r.planetName.c_str(), r.roomId.c_str());
                    } else {
                        ImGui::TextUnformatted(r.roomId.c_str());
                    }
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted(r.hostName.empty() ? "-" : r.hostName.c_str());
                    ImGui::TableNextColumn();
                    ImGui::Text("%u/%u", r.playerCount, r.maxPlayers);
                    ImGui::TableNextColumn();
                    if (r.roomId == snap.currentRoomId) {
                        ImGui::TextUnformatted("Current");
                    } else {
                        std::string joinBtn = "Join##" + r.roomId;
                        if (ImGui::SmallButton(joinBtn.c_str())) {
                            game::sync::RequestManualRoomJoin(r.roomId, r.planetName);
                        }
                    }
                }
                ImGui::EndTable();
            }
        }
    }

    ImGui::Separator();
    bool autoTp = syncSnap.autoTeleportToHost;
    if (ImGui::Checkbox("Auto-teleport to Leader on join", &autoTp)) {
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
        } else if (!syncSnap.isWorldAuthority && syncSnap.worldHostLevelTier >= 0) {
            ImGui::Text("World: Local Lvl %d (Leader Lvl %d) | Snap RX: %llu",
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
        if (!syncSnap.isWorldAuthority && snap.worldAuthorityPlayerId != 0) {
            ImGui::SameLine();
            if (ImGui::SmallButton("Teleport to Leader")) {
                game::sync::RequestTeleportToPlayer(snap.worldAuthorityPlayerId);
            }
        }
    }

    ImGui::Separator();
    ImGui::Text("Room Peers (%zu):", snap.peers.size());
    if (ImGui::BeginTable("peers_tbl", 4, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg)) {
        ImGui::TableSetupColumn("ID", ImGuiTableColumnFlags_WidthFixed, 34.0f);
        ImGui::TableSetupColumn("Name");
        ImGui::TableSetupColumn("Ping", ImGuiTableColumnFlags_WidthFixed, 56.0f);
        ImGui::TableSetupColumn("Cell Stage", ImGuiTableColumnFlags_WidthFixed, 220.0f);
        ImGui::TableHeadersRow();
        for (const auto& p : snap.peers) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn(); ImGui::Text("%u", p.playerId);
            ImGui::TableNextColumn();
            if (p.playerId == snap.worldAuthorityPlayerId) {
                ImGui::Text("%s [Leader]", p.name.c_str());
            } else {
                ImGui::TextUnformatted(p.name.c_str());
            }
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

const char* StageLevelToRuName(int32_t lvl, bool isSaved) {
    if (!isSaved) return u8"Новая планета (Старт)";
    switch (lvl) {
        case 0: return u8"Клетка (Cell Stage)";
        case 1: return u8"Существо (Creature)";
        case 2: return u8"Племя (Tribe)";
        case 3: return u8"Цивилизация (Civ)";
        case 4: return u8"Космос (Space)";
        default: return u8"Сохранённая игра";
    }
}

void ApplySporeImGuiTheme() {
    ImGui::StyleColorsDark();
    ImGuiStyle& st = ImGui::GetStyle();
    st.WindowRounding    = 10.0f;
    st.ChildRounding     = 7.0f;
    st.PopupRounding     = 8.0f;
    st.FrameRounding     = 6.0f;
    st.ScrollbarRounding = 7.0f;
    st.GrabRounding      = 6.0f;
    st.TabRounding       = 6.0f;
    st.WindowBorderSize  = 1.2f;
    st.ChildBorderSize   = 1.0f;
    st.PopupBorderSize   = 1.2f;
    st.FrameBorderSize   = 1.0f;
    st.TabBorderSize     = 0.0f;
    st.WindowPadding     = ImVec2(12.0f, 10.0f);
    st.FramePadding      = ImVec2(8.0f, 5.0f);
    st.ItemSpacing       = ImVec2(8.0f, 6.0f);
    st.ItemInnerSpacing  = ImVec2(6.0f, 4.0f);

    ImVec4* c = st.Colors;
    c[ImGuiCol_Text]                 = ImVec4(0.93f, 0.96f, 1.00f, 1.00f);
    c[ImGuiCol_TextDisabled]         = ImVec4(0.58f, 0.74f, 0.90f, 0.85f);
    c[ImGuiCol_WindowBg]             = ImVec4(0.055f, 0.125f, 0.245f, 0.90f);
    c[ImGuiCol_ChildBg]              = ImVec4(0.045f, 0.105f, 0.210f, 0.65f);
    c[ImGuiCol_PopupBg]              = ImVec4(0.050f, 0.120f, 0.240f, 0.95f);
    c[ImGuiCol_Border]               = ImVec4(0.36f, 0.72f, 0.98f, 0.72f);
    c[ImGuiCol_BorderShadow]         = ImVec4(0.01f, 0.03f, 0.08f, 0.55f);
    c[ImGuiCol_FrameBg]              = ImVec4(0.075f, 0.180f, 0.340f, 0.85f);
    c[ImGuiCol_FrameBgHovered]       = ImVec4(0.115f, 0.280f, 0.500f, 0.92f);
    c[ImGuiCol_FrameBgActive]        = ImVec4(0.150f, 0.350f, 0.600f, 0.96f);
    c[ImGuiCol_TitleBg]              = ImVec4(0.040f, 0.095f, 0.200f, 0.95f);
    c[ImGuiCol_TitleBgActive]        = ImVec4(0.080f, 0.220f, 0.440f, 0.96f);
    c[ImGuiCol_TitleBgCollapsed]     = ImVec4(0.040f, 0.095f, 0.200f, 0.78f);
    c[ImGuiCol_MenuBarBg]            = ImVec4(0.050f, 0.125f, 0.250f, 0.92f);
    c[ImGuiCol_ScrollbarBg]          = ImVec4(0.035f, 0.085f, 0.175f, 0.65f);
    c[ImGuiCol_ScrollbarGrab]        = ImVec4(0.200f, 0.460f, 0.760f, 0.80f);
    c[ImGuiCol_ScrollbarGrabHovered] = ImVec4(0.280f, 0.600f, 0.920f, 0.92f);
    c[ImGuiCol_ScrollbarGrabActive]  = ImVec4(0.360f, 0.700f, 1.000f, 1.00f);
    c[ImGuiCol_CheckMark]            = ImVec4(0.400f, 0.950f, 0.680f, 1.00f);
    c[ImGuiCol_SliderGrab]           = ImVec4(0.340f, 0.740f, 0.980f, 0.90f);
    c[ImGuiCol_SliderGrabActive]     = ImVec4(0.980f, 0.800f, 0.300f, 1.00f);
    c[ImGuiCol_Button]               = ImVec4(0.110f, 0.340f, 0.640f, 0.88f);
    c[ImGuiCol_ButtonHovered]        = ImVec4(0.170f, 0.460f, 0.820f, 0.96f);
    c[ImGuiCol_ButtonActive]         = ImVec4(0.100f, 0.540f, 0.900f, 1.00f);
    c[ImGuiCol_Header]               = ImVec4(0.110f, 0.310f, 0.560f, 0.80f);
    c[ImGuiCol_HeaderHovered]        = ImVec4(0.160f, 0.420f, 0.720f, 0.92f);
    c[ImGuiCol_HeaderActive]         = ImVec4(0.200f, 0.490f, 0.800f, 1.00f);
    c[ImGuiCol_Separator]            = ImVec4(0.340f, 0.680f, 0.940f, 0.45f);
    c[ImGuiCol_SeparatorHovered]     = ImVec4(0.450f, 0.780f, 1.000f, 0.75f);
    c[ImGuiCol_SeparatorActive]      = ImVec4(0.980f, 0.800f, 0.300f, 0.95f);
    c[ImGuiCol_ResizeGrip]           = ImVec4(0.300f, 0.650f, 0.950f, 0.35f);
    c[ImGuiCol_ResizeGripHovered]    = ImVec4(0.450f, 0.780f, 1.000f, 0.75f);
    c[ImGuiCol_ResizeGripActive]     = ImVec4(0.980f, 0.800f, 0.300f, 0.95f);
    c[ImGuiCol_Tab]                  = ImVec4(0.070f, 0.185f, 0.355f, 0.85f);
    c[ImGuiCol_TabHovered]           = ImVec4(0.165f, 0.430f, 0.740f, 0.95f);
    c[ImGuiCol_TabSelected]          = ImVec4(0.145f, 0.405f, 0.715f, 1.00f);
    c[ImGuiCol_TabSelectedOverline]  = ImVec4(0.980f, 0.800f, 0.280f, 0.95f);
    c[ImGuiCol_TabDimmed]            = ImVec4(0.055f, 0.140f, 0.270f, 0.80f);
    c[ImGuiCol_TabDimmedSelected]    = ImVec4(0.105f, 0.280f, 0.500f, 0.92f);
    c[ImGuiCol_TableHeaderBg]        = ImVec4(0.080f, 0.215f, 0.405f, 0.92f);
    c[ImGuiCol_TableBorderStrong]    = ImVec4(0.280f, 0.580f, 0.860f, 0.60f);
    c[ImGuiCol_TableBorderLight]     = ImVec4(0.220f, 0.480f, 0.740f, 0.35f);
    c[ImGuiCol_TableRowBg]           = ImVec4(0.055f, 0.135f, 0.265f, 0.35f);
    c[ImGuiCol_TableRowBgAlt]        = ImVec4(0.080f, 0.185f, 0.345f, 0.35f);
    c[ImGuiCol_TextSelectedBg]       = ImVec4(0.220f, 0.580f, 0.920f, 0.45f);
}

ImU32 ScaleAlpha(ImU32 col, float alpha) {
    const float clamped = (alpha < 0.0f) ? 0.0f : (alpha > 1.0f ? 1.0f : alpha);
    const unsigned int origA = (col >> IM_COL32_A_SHIFT) & 0xFFu;
    const unsigned int newA = static_cast<unsigned int>(static_cast<float>(origA) * clamped + 0.5f);
    return (col & ~(0xFFu << IM_COL32_A_SHIFT)) | ((newA & 0xFFu) << IM_COL32_A_SHIFT);
}

void DrawShadowText(ImDrawList* dl,
                    ImFont* font,
                    float size,
                    const ImVec2& pos,
                    ImU32 col,
                    const char* text,
                    float wrapWidth = 0.0f,
                    float alpha = 1.0f) {
    if (!dl || !text || text[0] == '\0') return;
    ImFont* f = font ? font : ImGui::GetFont();
    const float fs = (size > 0.0f) ? size : f->FontSize;
    dl->AddText(f, fs, ImVec2(pos.x + 1.0f, pos.y + 1.2f),
                ScaleAlpha(IM_COL32(3, 8, 20, 215), alpha),
                text, nullptr, wrapWidth);
    dl->AddText(f, fs, pos, ScaleAlpha(col, alpha), text, nullptr, wrapWidth);
}

void DrawSporeGlassPanel(ImDrawList* dl,
                         const ImVec2& pMin,
                         const ImVec2& pMax,
                         float rounding,
                         float alpha,
                         ImU32 accentRim) {
    // Soft ambient outer shadow
    dl->AddRectFilled(ImVec2(pMin.x - 4.0f, pMin.y - 2.0f),
                      ImVec2(pMax.x + 6.0f, pMax.y + 9.0f),
                      ScaleAlpha(IM_COL32(2, 6, 16, 85), alpha),
                      rounding + 4.0f);
    dl->AddRectFilled(ImVec2(pMin.x - 1.0f, pMin.y + 1.0f),
                      ImVec2(pMax.x + 3.0f, pMax.y + 5.0f),
                      ScaleAlpha(IM_COL32(2, 8, 20, 145), alpha),
                      rounding + 2.0f);

    // Subtle cosmic outer aura
    dl->AddRect(ImVec2(pMin.x - 1.5f, pMin.y - 1.5f),
                ImVec2(pMax.x + 1.5f, pMax.y + 1.5f),
                ScaleAlpha(IM_COL32(90, 185, 255, 65), alpha),
                rounding + 1.5f, 0, 2.0f);

    // Deep sapphire cosmic glass base
    dl->AddRectFilled(pMin, pMax, ScaleAlpha(IM_COL32(11, 27, 54, 232), alpha), rounding);

    // Lower cosmic depth tint
    const float midY = pMin.y + (pMax.y - pMin.y) * 0.48f;
    dl->AddRectFilled(ImVec2(pMin.x + 1.0f, midY),
                      ImVec2(pMax.x - 1.0f, pMax.y - 1.0f),
                      ScaleAlpha(IM_COL32(6, 16, 36, 95), alpha),
                      (rounding > 1.0f) ? (rounding - 1.0f) : 0.0f,
                      ImDrawFlags_RoundCornersBottom);

    // Glossy Frutiger Aero top specular glass sheen
    const float glossBottomY = (std::min)(pMax.y - 2.0f, pMin.y + (pMax.y - pMin.y) * 0.36f);
    if (glossBottomY > pMin.y + 4.0f) {
        dl->AddRectFilled(ImVec2(pMin.x + 1.5f, pMin.y + 1.5f),
                          ImVec2(pMax.x - 1.5f, glossBottomY),
                          ScaleAlpha(IM_COL32(170, 222, 255, 32), alpha),
                          (rounding > 1.5f) ? (rounding - 1.5f) : 0.0f,
                          ImDrawFlags_RoundCornersTop);
    }

    // Top inner ice highlight line
    dl->AddLine(ImVec2(pMin.x + rounding, pMin.y + 2.0f),
                ImVec2(pMax.x - rounding, pMin.y + 2.0f),
                ScaleAlpha(IM_COL32(215, 242, 255, 110), alpha), 1.0f);

    // Outer dark navy frame + crisp luminous sky-blue inner glass rim
    dl->AddRect(pMin, pMax, ScaleAlpha(IM_COL32(5, 13, 28, 245), alpha), rounding, 0, 1.5f);
    dl->AddRect(ImVec2(pMin.x + 1.2f, pMin.y + 1.2f),
                ImVec2(pMax.x - 1.2f, pMax.y - 1.2f),
                ScaleAlpha(accentRim, alpha),
                (rounding > 1.2f) ? (rounding - 1.2f) : 0.0f, 0, 1.1f);
}

void DrawStatusOrb(ImDrawList* dl, const ImVec2& center, float radius, ImU32 coreCol, ImU32 glowCol, float alpha) {
    dl->AddCircleFilled(center, radius + 3.5f, ScaleAlpha(glowCol, alpha * 0.30f), 20);
    dl->AddCircleFilled(center, radius + 1.5f, ScaleAlpha(glowCol, alpha * 0.55f), 20);
    dl->AddCircleFilled(center, radius, ScaleAlpha(coreCol, alpha), 20);
    dl->AddCircleFilled(ImVec2(center.x - radius * 0.28f, center.y - radius * 0.28f),
                        radius * 0.36f, ScaleAlpha(IM_COL32(255, 255, 255, 200), alpha), 12);
}

void DrawGalaxyPlanetHoverCard(const game::sync::GalaxyHoverInfo& hover,
                               const net::NetStatusSnapshot& netSnap) {
    const net::RoomInfo* matched = nullptr;
    for (const auto& r : netSnap.rooms) {
        if ((hover.starKey != 0 && r.starKey == hover.starKey) ||
            (!hover.roomId.empty() && r.roomId == hover.roomId)) {
            matched = &r;
            break;
        }
    }

    ImDrawList* dl = ImGui::GetForegroundDrawList();
    if (!dl) return;

    ImFont* fontReg   = g_fontRegular ? g_fontRegular : ImGui::GetFont();
    ImFont* fontBold  = g_fontBold ? g_fontBold : fontReg;
    ImFont* fontSmall = g_fontSmall ? g_fontSmall : fontReg;
    const float szReg   = fontReg->FontSize;
    const float szBold  = fontBold->FontSize;
    const float szSmall = fontSmall->FontSize;

    const std::string title = !hover.planetName.empty()
                                  ? hover.planetName
                                  : (!hover.starName.empty() ? hover.starName : hover.roomId);
    std::string stageLine;
    if (hover.isSelectedPending) {
        stageLine = std::string(u8"Выбранная планета  •  ") + StageLevelToRuName(hover.stageLevel, hover.isSaved);
    } else {
        stageLine = StageLevelToRuName(hover.stageLevel, hover.isSaved);
    }
    if (!hover.starName.empty() && hover.starName != title) {
        stageLine += "  (" + hover.starName + ")";
    }

    char badgeBuf[48] = {};
    ImU32 badgeBgCol = IM_COL32(45, 130, 210, 125);
    ImU32 badgeRimCol = IM_COL32(115, 205, 255, 180);
    ImU32 badgeTxtCol = IM_COL32(215, 245, 255, 255);
    ImU32 orbCoreCol  = IM_COL32(105, 212, 255, 255);
    ImU32 orbGlowCol  = IM_COL32(85, 195, 255, 255);
    if (!netSnap.connected) {
        std::snprintf(badgeBuf, sizeof(badgeBuf), u8"Офлайн");
        badgeBgCol  = IM_COL32(165, 105, 25, 130);
        badgeRimCol = IM_COL32(255, 190, 85, 190);
        badgeTxtCol = IM_COL32(255, 226, 165, 255);
        orbCoreCol  = IM_COL32(255, 185, 75, 255);
        orbGlowCol  = IM_COL32(255, 165, 50, 255);
    } else if (matched && matched->playerCount > 0) {
        std::snprintf(badgeBuf, sizeof(badgeBuf), "%u / %u", matched->playerCount, matched->maxPlayers);
        badgeBgCol  = IM_COL32(28, 138, 86, 145);
        badgeRimCol = IM_COL32(96, 242, 164, 200);
        badgeTxtCol = IM_COL32(195, 255, 222, 255);
        orbCoreCol  = IM_COL32(80, 244, 155, 255);
        orbGlowCol  = IM_COL32(60, 235, 145, 255);
    } else {
        std::snprintf(badgeBuf, sizeof(badgeBuf), u8"Свободна");
    }

    constexpr float kCardW = 336.0f;
    constexpr float kPadX = 15.0f;
    constexpr float kPadY = 13.0f;
    const float innerW = kCardW - kPadX * 2.0f;

    const ImVec2 badgeTextSz = fontSmall->CalcTextSizeA(szSmall, 160.0f, 0.0f, badgeBuf);
    const float badgeW = badgeTextSz.x + 16.0f;
    const float badgeH = szSmall + 7.0f;
    const float titleWrapW = (std::max)(110.0f, innerW - badgeW - 26.0f);
    const ImVec2 titleSz = fontBold->CalcTextSizeA(szBold, titleWrapW, titleWrapW, title.c_str());
    const ImVec2 stageSz = fontSmall->CalcTextSizeA(szSmall, innerW, innerW, stageLine.c_str());

    char line1Buf[160] = {};
    char line2Buf[320] = {};
    bool hasLine2 = false;
    if (!netSnap.connected) {
        std::snprintf(line1Buf, sizeof(line1Buf), u8"Сервер: подключение (%s)...",
                      netSnap.remoteAddress.empty() ? "offline" : netSnap.remoteAddress.c_str());
    } else if (matched && matched->playerCount > 0) {
        std::snprintf(line1Buf, sizeof(line1Buf), u8"Хост: %s",
                      matched->hostName.empty() ? "-" : matched->hostName.c_str());
        if (!matched->playerNamesPreview.empty()) {
            std::snprintf(line2Buf, sizeof(line2Buf), u8"Игроки: %s", matched->playerNamesPreview.c_str());
            hasLine2 = true;
        }
    } else {
        std::snprintf(line1Buf, sizeof(line1Buf), u8"Хост: свободно — вы станете лидером");
    }

    const ImVec2 line1Sz = fontReg->CalcTextSizeA(szReg, innerW - 14.0f, innerW - 14.0f, line1Buf);
    const ImVec2 line2Sz = hasLine2
                               ? fontReg->CalcTextSizeA(szReg, innerW, innerW, line2Buf)
                               : ImVec2(0.0f, 0.0f);

    const float headerH = (std::max)(titleSz.y, badgeH) + 3.0f + stageSz.y;
    const float bodyH   = line1Sz.y + (hasLine2 ? (5.0f + line2Sz.y) : 0.0f);
    const float footerH = szSmall + 2.0f;
    const float cardH   = kPadY + headerH + 10.0f + 1.0f + 9.0f + bodyH + 10.0f + 1.0f + 8.0f + footerH + kPadY;

    const ImGuiIO& io = ImGui::GetIO();
    float x = 0.0f;
    float y = 0.0f;
    if (hover.isSelectedPending) {
        x = (io.DisplaySize.x > kCardW + 32.0f) ? (io.DisplaySize.x - kCardW - 22.0f) : 12.0f;
        y = 22.0f;
    } else {
        // Offset below-right so we stay clear of the planet orb, left title banner, and right creature sprite.
        x = io.MousePos.x + 32.0f;
        y = io.MousePos.y + 58.0f;
        if (io.DisplaySize.x > kCardW + 24.0f && x + kCardW + 12.0f > io.DisplaySize.x) {
            x = io.MousePos.x - kCardW - 26.0f;
        }
        if (io.DisplaySize.y > cardH + 24.0f && y + cardH + 12.0f > io.DisplaySize.y) {
            y = io.MousePos.y - cardH - 22.0f;
        }
    }
    if (io.DisplaySize.x > kCardW + 20.0f) {
        x = (std::max)(10.0f, (std::min)(x, io.DisplaySize.x - kCardW - 10.0f));
    } else {
        x = 8.0f;
    }
    if (io.DisplaySize.y > cardH + 20.0f) {
        y = (std::max)(10.0f, (std::min)(y, io.DisplaySize.y - cardH - 10.0f));
    } else {
        y = 8.0f;
    }

    const ImVec2 pMin(x, y);
    const ImVec2 pMax(x + kCardW, y + cardH);
    DrawSporeGlassPanel(dl, pMin, pMax, 13.0f, 0.96f, IM_COL32(105, 196, 255, 195));

    // Top row: status orb + golden planet title + right-aligned pill badge
    float curY = y + kPadY;
    const float leftX = x + kPadX;
    DrawStatusOrb(dl, ImVec2(leftX + 5.5f, curY + szBold * 0.50f), 4.5f, orbCoreCol, orbGlowCol, 1.0f);
    DrawShadowText(dl, fontBold, szBold, ImVec2(leftX + 16.0f, curY),
                   IM_COL32(255, 224, 102, 255), title.c_str(), titleWrapW, 1.0f);

    const ImVec2 badgeMin(pMax.x - kPadX - badgeW, curY + 1.0f);
    const ImVec2 badgeMax(pMax.x - kPadX, curY + 1.0f + badgeH);
    dl->AddRectFilled(badgeMin, badgeMax, badgeBgCol, badgeH * 0.5f);
    dl->AddRect(badgeMin, badgeMax, badgeRimCol, badgeH * 0.5f, 0, 1.0f);
    DrawShadowText(dl, fontSmall, szSmall, ImVec2(badgeMin.x + 8.0f, badgeMin.y + 3.0f),
                   badgeTxtCol, badgeBuf, 0.0f, 1.0f);

    curY += (std::max)(titleSz.y, badgeH) + 3.0f;
    DrawShadowText(dl, fontSmall, szSmall, ImVec2(leftX, curY),
                   IM_COL32(168, 219, 255, 240), stageLine.c_str(), innerW, 1.0f);

    // Upper glass divider
    curY += stageSz.y + 10.0f;
    dl->AddLine(ImVec2(leftX, curY), ImVec2(pMax.x - kPadX, curY), IM_COL32(94, 191, 255, 95), 1.0f);
    curY += 10.0f;

    // Body: Host + players
    const ImU32 line1DotCol = !netSnap.connected
                                  ? IM_COL32(255, 185, 75, 255)
                                  : ((matched && matched->playerCount > 0)
                                         ? IM_COL32(255, 214, 92, 255)
                                         : IM_COL32(115, 215, 255, 255));
    const ImU32 line1TxtCol = !netSnap.connected
                                  ? IM_COL32(255, 205, 120, 255)
                                  : IM_COL32(236, 246, 255, 255);
    dl->AddCircleFilled(ImVec2(leftX + 4.0f, curY + szReg * 0.52f), 3.0f, line1DotCol, 12);
    DrawShadowText(dl, fontReg, szReg, ImVec2(leftX + 13.0f, curY),
                   line1TxtCol, line1Buf, innerW - 14.0f, 1.0f);
    curY += line1Sz.y;

    if (hasLine2) {
        curY += 5.0f;
        DrawShadowText(dl, fontReg, szReg, ImVec2(leftX, curY),
                       IM_COL32(204, 228, 252, 245), line2Buf, innerW, 1.0f);
        curY += line2Sz.y;
    }

    // Lower subtle divider + footer
    curY += 10.0f;
    dl->AddLine(ImVec2(leftX, curY), ImVec2(pMax.x - kPadX, curY), IM_COL32(94, 191, 255, 65), 1.0f);
    curY += 9.0f;

    char roomLeftBuf[96] = {};
    char pingRightBuf[48] = {};
    std::snprintf(roomLeftBuf, sizeof(roomLeftBuf), u8"Комната: %s",
                  hover.roomId.empty() ? "-" : hover.roomId.c_str());
    std::snprintf(pingRightBuf, sizeof(pingRightBuf), u8"Пинг: %u мс", netSnap.pingMs);
    DrawShadowText(dl, fontSmall, szSmall, ImVec2(leftX, curY),
                   IM_COL32(138, 178, 220, 220), roomLeftBuf, 0.0f, 1.0f);
    const ImVec2 pingSz = fontSmall->CalcTextSizeA(szSmall, 140.0f, 0.0f, pingRightBuf);
    DrawShadowText(dl, fontSmall, szSmall, ImVec2(pMax.x - kPadX - pingSz.x, curY),
                   IM_COL32(150, 210, 248, 235), pingRightBuf, 0.0f, 1.0f);
}

void DrawAutoSaveToast(const game::sync::SyncSnapshot& syncSnap) {
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    if (!dl) return;

    float alpha = 1.0f;
    if (syncSnap.msSinceLastAutoSave < 220u) {
        alpha = static_cast<float>(syncSnap.msSinceLastAutoSave) / 220.0f;
    } else if (syncSnap.msSinceLastAutoSave > 2900u) {
        const uint32_t remain = (syncSnap.msSinceLastAutoSave < 3500u) ? (3500u - syncSnap.msSinceLastAutoSave) : 0u;
        alpha = static_cast<float>(remain) / 600.0f;
    }
    if (alpha <= 0.02f) return;

    ImFont* font = g_fontRegular ? g_fontRegular : ImGui::GetFont();
    const float sz = font->FontSize;

    char msg[160] = {};
    ImU32 orbCore = IM_COL32(80, 244, 155, 255);
    ImU32 orbGlow = IM_COL32(60, 235, 145, 255);
    ImU32 rimCol  = IM_COL32(95, 228, 165, 195);
    ImU32 txtCol  = IM_COL32(210, 255, 230, 255);
    if (syncSnap.lastAutoSaveOk) {
        std::snprintf(msg, sizeof(msg), u8"Автосохранение выполнено (#%u)", syncSnap.autoSaveCount);
    } else {
        std::snprintf(msg, sizeof(msg), u8"Автосохранение отложено (%s)", syncSnap.lastAutoSaveStatus.c_str());
        orbCore = IM_COL32(255, 185, 75, 255);
        orbGlow = IM_COL32(255, 155, 45, 255);
        rimCol  = IM_COL32(255, 190, 95, 195);
        txtCol  = IM_COL32(255, 230, 175, 255);
    }

    const ImVec2 txtSz = font->CalcTextSizeA(sz, 420.0f, 0.0f, msg);
    const float pillW = 34.0f + txtSz.x + 16.0f;
    const float pillH = sz + 16.0f;
    const ImGuiIO& io = ImGui::GetIO();
    const float x = (io.DisplaySize.x > pillW + 24.0f) ? (io.DisplaySize.x - pillW - 20.0f) : 12.0f;
    const float y = (io.DisplaySize.y > pillH + 24.0f) ? (io.DisplaySize.y - pillH - 20.0f) : 12.0f;

    const ImVec2 pMin(x, y);
    const ImVec2 pMax(x + pillW, y + pillH);
    DrawSporeGlassPanel(dl, pMin, pMax, pillH * 0.5f, alpha * 0.96f, rimCol);
    DrawStatusOrb(dl, ImVec2(x + 17.0f, y + pillH * 0.5f), 4.5f, orbCore, orbGlow, alpha);
    DrawShadowText(dl, font, sz, ImVec2(x + 29.0f, y + (pillH - txtSz.y) * 0.5f - 0.5f),
                   txtCol, msg, 0.0f, alpha);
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
        ApplySporeImGuiTheme();

        const ImWchar* cyrRanges = io.Fonts->GetGlyphRangesCyrillic();
        if (GetFileAttributesA("C:\\Windows\\Fonts\\segoeui.ttf") != INVALID_FILE_ATTRIBUTES) {
            g_fontRegular = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segoeui.ttf", 15.5f, nullptr, cyrRanges);
            g_fontSmall   = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segoeui.ttf", 13.5f, nullptr, cyrRanges);
        } else if (GetFileAttributesA("C:\\Windows\\Fonts\\arial.ttf") != INVALID_FILE_ATTRIBUTES) {
            g_fontRegular = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\arial.ttf", 15.5f, nullptr, cyrRanges);
            g_fontSmall   = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\arial.ttf", 13.5f, nullptr, cyrRanges);
        } else {
            g_fontRegular = io.Fonts->AddFontDefault();
            g_fontSmall   = g_fontRegular;
        }
        if (GetFileAttributesA("C:\\Windows\\Fonts\\segoeuib.ttf") != INVALID_FILE_ATTRIBUTES) {
            g_fontBold = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segoeuib.ttf", 18.5f, nullptr, cyrRanges);
        } else if (GetFileAttributesA("C:\\Windows\\Fonts\\arialbd.ttf") != INVALID_FILE_ATTRIBUTES) {
            g_fontBold = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\arialbd.ttf", 18.5f, nullptr, cyrRanges);
        } else {
            g_fontBold = g_fontRegular;
        }
        if (!g_fontBold) g_fontBold = g_fontRegular;
        if (!g_fontSmall) g_fontSmall = g_fontRegular;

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

    if (dev != g_device) {
        return;
    }

    const auto hover = game::sync::ReadGalaxyHoverInfo();
    const auto syncSnap = game::sync::GetSyncSnapshot();
    const bool showHoverCard = hover.inGalaxyMenu && hover.hasHoveredPlanet;
    const bool showAutoSaveToast = (syncSnap.msSinceLastAutoSave < 3500u) &&
                                   (syncSnap.autoSaveCount > 0 || !syncSnap.lastAutoSaveOk);

    if (!g_showOverlay && !showHoverCard && !showAutoSaveToast) {
        return;
    }

    ImGui_ImplDX9_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();

    if (g_showOverlay) {
        ImGui::SetNextWindowSize(ImVec2(610, 560), ImGuiCond_FirstUseEver);
        if (ImGui::Begin("Spore Multiplayer (v0.6)  [F9 / Insert]", &g_showOverlay)) {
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
    }

    if (showHoverCard) {
        const auto netSnap = net::GetNetManager().GetStatusSnapshot();
        DrawGalaxyPlanetHoverCard(hover, netSnap);
    }
    if (showAutoSaveToast) {
        DrawAutoSaveToast(syncSnap);
    }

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
        g_fontRegular = nullptr;
        g_fontBold    = nullptr;
        g_fontSmall   = nullptr;
        g_imguiInited = false;
    }
    g_overlayInstalled.store(false);
}

}  // namespace spore_mp::ui
