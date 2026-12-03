#include "core/log.h"
#include "game/cell_stage_abi.h"
#include "net/net_manager.h"

#include <windows.h>
#include <cmath>
#include <cstdio>

int main() {
    spore_mp::InitLogger();
    spore_mp::LogMsg("[SelfTest] Starting ABI + ENet loopback self-test");

    // 1. Compile-time ABI checks are enforced via cell_stage_abi.h static_asserts.
    static_assert(sizeof(spore_mp::ga::cSPCell) == 0x398, "ABI check failed");

    // 2. ENet Host <-> Client loopback test
    spore_mp::net::NetManager host;
    spore_mp::net::NetManager client;

    if (!host.Init() || !client.Init()) {
        std::printf("FAIL: enet Init() failed\n");
        return 1;
    }

    constexpr uint16_t kTestPort = 27199;
    if (!host.StartHost(kTestPort, "TestHost")) {
        std::printf("FAIL: StartHost failed\n");
        return 2;
    }
    if (!client.Connect("127.0.0.1", kTestPort, "TestClient")) {
        std::printf("FAIL: Connect failed\n");
        return 3;
    }

    bool welcomed = false;
    bool peerListOk = false;
    for (int tick = 0; tick < 300; ++tick) {
        host.Poll();
        client.Poll();
        auto cs = client.GetStatusSnapshot();
        if (cs.connected && cs.localPlayerId == 2) {
            welcomed = true;
            if (cs.peers.size() == 2) {
                peerListOk = true;
                break;
            }
        }
        Sleep(10);
    }

    if (!welcomed || !peerListOk) {
        std::printf("FAIL: handshake timeout (welcomed=%d, peerListOk=%d)\n",
                    welcomed ? 1 : 0, peerListOk ? 1 : 0);
        return 4;
    }

    client.SendChat("ping from client");
    host.SendChat("pong from host");

    bool clientGotBoth = false;
    bool hostGotClient = false;
    for (int tick = 0; tick < 200; ++tick) {
        host.Poll();
        client.Poll();
        auto hs = host.GetStatusSnapshot();
        auto cs = client.GetStatusSnapshot();
        if (hs.chat.size() >= 2) hostGotClient = true;
        if (cs.chat.size() >= 2) clientGotBoth = true;
        if (hostGotClient && clientGotBoth) break;
        Sleep(10);
    }

    if (!hostGotClient || !clientGotBoth) {
        std::printf("FAIL: chat roundtrip failed (host=%d, client=%d)\n",
                    hostGotClient ? 1 : 0, clientGotBoth ? 1 : 0);
        return 5;
    }

    // 3. Cell Stage packet round-trip tests (State, Damage, Despawn)
    {
        spore_mp::net::PktCellState c2h{};
        c2h.playerId = 999;  // Must be overwritten by Host with sender's authoritative ID (2)
        c2h.seq = 42;
        c2h.creatureInstanceID = 0x12345678;
        c2h.creatureTypeID = 0x2b978c46;
        c2h.creatureGroupID = 0x40626200;
        c2h.pos[0] = 105.5f;
        c2h.pos[1] = 98.25f;
        c2h.vel[0] = 2.0f;
        c2h.quat[0] = 0.0f;
        c2h.quat[1] = 0.0f;
        c2h.quat[2] = 0.7071f;
        c2h.quat[3] = 0.7071f;
        c2h.scale = 1.75f;
        c2h.extentHalf = 3.0f;
        c2h.levelPoints = 350;
        c2h.hp = 6;
        c2h.inCellStage = 1;
        client.SendCellState(c2h);

        spore_mp::net::PktCellState h2c{};
        h2c.seq = 77;
        h2c.creatureInstanceID = 0x87654321;
        h2c.creatureTypeID = 0x2b978c46;
        h2c.creatureGroupID = 0x40626200;
        h2c.pos[0] = 110.0f;
        h2c.pos[1] = 100.0f;
        h2c.quat[3] = 1.0f;
        h2c.extentHalf = 1.73f;
        h2c.levelPoints = 120;
        h2c.hp = 5;
        h2c.inCellStage = 1;
        host.SendCellState(h2c);

        spore_mp::net::PktCellDamage dmg{};
        dmg.targetPlayerId = 1;
        dmg.damage = 2;
        dmg.attackerLevelPoints = 120;
        dmg.interactType = 3;
        client.SendCellDamage(dmg);

        std::vector<spore_mp::net::PktCellState> hStates, cStates;
        std::vector<spore_mp::net::PktCellDespawn> hDesp, cDesp;
        std::vector<spore_mp::net::PktCellDamage> hDmg, cDmg;
        std::vector<spore_mp::net::PktCellDeath> hDeath, cDeath;

        bool hostGotState = false;
        bool hostGotDamage = false;
        bool clientGotState = false;

        for (int tick = 0; tick < 200; ++tick) {
            host.Poll();
            client.Poll();

            host.DrainIncomingCellEvents(hStates, hDesp, hDmg, hDeath);
            client.DrainIncomingCellEvents(cStates, cDesp, cDmg, cDeath);

            for (const auto& s : hStates) {
                if (s.playerId == 2 && s.seq == 42 && s.pos[0] == 105.5f &&
                    s.creatureInstanceID == 0x12345678 && s.creatureTypeID == 0x2b978c46 &&
                    s.creatureGroupID == 0x40626200 && s.quat[2] == 0.7071f &&
                    std::fabs(s.extentHalf - 3.0f) < 0.01f &&
                    s.levelPoints == 350 && s.inCellStage == 1) {
                    hostGotState = true;
                }
            }
            for (const auto& d : hDmg) {
                if (d.attackerPlayerId == 2 && d.targetPlayerId == 1 &&
                    d.damage == 2 && d.attackerLevelPoints == 120) {
                    hostGotDamage = true;
                }
            }
            for (const auto& s : cStates) {
                if (s.playerId == 1 && s.seq == 77 && s.pos[0] == 110.0f &&
                    s.creatureInstanceID == 0x87654321 && s.quat[3] == 1.0f &&
                    std::fabs(s.extentHalf - 1.73f) < 0.01f && s.hp == 5) {
                    clientGotState = true;
                }
            }

            if (hostGotState && hostGotDamage && clientGotState) break;
            Sleep(10);
        }

        if (!hostGotState || !hostGotDamage || !clientGotState) {
            std::printf("FAIL: cell packet roundtrip failed (hState=%d hDmg=%d cState=%d)\n",
                        hostGotState ? 1 : 0, hostGotDamage ? 1 : 0, clientGotState ? 1 : 0);
            return 6;
        }
    }

    // Asset streaming roundtrip: Client -> Host CellAssetRequest, Host -> Client 4096-byte CellAssetData
    {
        constexpr uint32_t kInst = 0xDEADBEEFu;
        constexpr uint32_t kType = 0x3D97A8E4u;
        constexpr uint32_t kGroup = 0x40626200u;
        std::vector<uint8_t> payload(4096);
        for (size_t i = 0; i < payload.size(); ++i) {
            payload[i] = static_cast<uint8_t>((i * 37u + 13u) & 0xFFu);
        }

        if (!client.SendCellAssetRequest(1, kInst, kType, kGroup)) {
            std::printf("FAIL: client.SendCellAssetRequest failed\n");
            return 9;
        }

        bool hostGotReq = false;
        bool clientGotData = false;
        for (int tick = 0; tick < 200; ++tick) {
            client.Poll();
            host.Poll();

            std::vector<spore_mp::net::PktCellAssetRequest> hReqs, cReqs;
            std::vector<spore_mp::net::NetManager::IncomingCellAsset> hAssets, cAssets;
            host.DrainIncomingAssetEvents(hReqs, hAssets);
            client.DrainIncomingAssetEvents(cReqs, cAssets);

            for (const auto& r : hReqs) {
                if (r.requesterId == 2 && r.targetPlayerId == 1 &&
                    r.instanceID == kInst && r.typeID == kType && r.groupID == kGroup) {
                    hostGotReq = true;
                    host.SendCellAssetData(r.requesterId, kInst, kType, kGroup,
                                           payload.data(), static_cast<uint32_t>(payload.size()));
                }
            }
            for (const auto& a : cAssets) {
                if (a.ownerPlayerId == 1 && a.instanceID == kInst &&
                    a.typeID == kType && a.groupID == kGroup && a.bytes == payload) {
                    clientGotData = true;
                }
            }
            if (hostGotReq && clientGotData) break;
            Sleep(10);
        }

        if (!hostGotReq || !clientGotData) {
            std::printf("FAIL: cell asset streaming roundtrip failed (req=%d data=%d)\n",
                        hostGotReq ? 1 : 0, clientGotData ? 1 : 0);
            return 10;
        }
    }

    // World sync roundtrip: Host SendWorldSnapshot (3 entities) + SendWorldDespawn -> Client,
    // Client SendWorldInteract (Eat + Damage) -> Host
    {
        std::vector<spore_mp::net::WorldEntityEntry> sentEntities(3);
        for (uint32_t i = 0; i < 3; ++i) {
            sentEntities[i].netId = 0x90000001u + i;
            sentEntities[i].defHash = 0x11223344u + i;
            sentEntities[i].pos[0] = 50.0f + static_cast<float>(i);
            sentEntities[i].pos[1] = 60.0f - static_cast<float>(i);
            sentEntities[i].quat[3] = 1.0f;
            sentEntities[i].scale = 1.0f + 0.1f * static_cast<float>(i);
            sentEntities[i].hp = static_cast<int32_t>(3 + i);
        }

        if (!host.SendWorldSnapshot(7, 250, 17.3f, sentEntities)) {
            std::printf("FAIL: host.SendWorldSnapshot failed\n");
            return 11;
        }
        if (!host.SendWorldDespawn(0x90000002u, 1)) {
            std::printf("FAIL: host.SendWorldDespawn failed\n");
            return 12;
        }

        spore_mp::net::PktWorldInteract eat{};
        eat.entityNetId = 0x90000001u;
        eat.kind = 1;
        spore_mp::net::PktWorldInteract dmg{};
        dmg.entityNetId = 0x90000003u;
        dmg.kind = 2;
        dmg.damage = 4;
        dmg.interactType = 2;
        dmg.dir[0] = 1.0f;
        dmg.dt = 0.016f;
        client.SendWorldInteract(eat);
        client.SendWorldInteract(dmg);

        bool clientGotSnap = false;
        bool clientGotDespawn = false;
        bool hostGotEat = false;
        bool hostGotDmg = false;

        for (int tick = 0; tick < 200; ++tick) {
            host.Poll();
            client.Poll();

            std::vector<spore_mp::net::NetManager::IncomingWorldSnapshot> hSnaps, cSnaps;
            std::vector<spore_mp::net::PktWorldDespawn> hWd, cWd;
            std::vector<spore_mp::net::PktWorldInteract> hWi, cWi;
            host.DrainIncomingWorldEvents(hSnaps, hWd, hWi);
            client.DrainIncomingWorldEvents(cSnaps, cWd, cWi);

            for (const auto& s : cSnaps) {
                if (s.seq == 7 && s.hostLevelPoints == 250 &&
                    std::fabs(s.hostExtentHalf - 17.3f) < 0.01f &&
                    s.entities.size() == 3 &&
                    s.entities[0].netId == 0x90000001u &&
                    s.entities[1].defHash == 0x11223345u &&
                    s.entities[2].hp == 5) {
                    clientGotSnap = true;
                }
            }
            for (const auto& wd : cWd) {
                if (wd.netId == 0x90000002u && wd.reason == 1) {
                    clientGotDespawn = true;
                }
            }
            for (const auto& wi : hWi) {
                if (wi.actorPlayerId == 2 && wi.kind == 1 && wi.entityNetId == 0x90000001u) {
                    hostGotEat = true;
                }
                if (wi.actorPlayerId == 2 && wi.kind == 2 && wi.entityNetId == 0x90000003u && wi.damage == 4) {
                    hostGotDmg = true;
                }
            }
            if (clientGotSnap && clientGotDespawn && hostGotEat && hostGotDmg) break;
            Sleep(10);
        }

        if (!clientGotSnap || !clientGotDespawn || !hostGotEat || !hostGotDmg) {
            std::printf("FAIL: world sync roundtrip failed (snap=%d desp=%d eat=%d dmg=%d)\n",
                        clientGotSnap ? 1 : 0, clientGotDespawn ? 1 : 0,
                        hostGotEat ? 1 : 0, hostGotDmg ? 1 : 0);
            return 13;
        }
    }

    client.SendCellDespawn(0);
    bool hostGotExplicitDespawn = false;
    for (int tick = 0; tick < 100; ++tick) {
        client.Poll();
        host.Poll();
        std::vector<spore_mp::net::PktCellState> hs;
        std::vector<spore_mp::net::PktCellDespawn> hd;
        std::vector<spore_mp::net::PktCellDamage> hdmg;
        std::vector<spore_mp::net::PktCellDeath> hdt;
        host.DrainIncomingCellEvents(hs, hd, hdmg, hdt);
        for (const auto& d : hd) {
            if (d.playerId == 2 && d.reason == 0) {
                hostGotExplicitDespawn = true;
            }
        }
        if (hostGotExplicitDespawn) break;
        Sleep(10);
    }
    if (!hostGotExplicitDespawn) {
        std::printf("FAIL: explicit despawn not received\n");
        return 7;
    }

    client.Disconnect();
    bool hostGotDisconnectDespawn = false;
    for (int tick = 0; tick < 100; ++tick) {
        host.Poll();
        std::vector<spore_mp::net::PktCellState> hs;
        std::vector<spore_mp::net::PktCellDespawn> hd;
        std::vector<spore_mp::net::PktCellDamage> hdmg;
        std::vector<spore_mp::net::PktCellDeath> hdt;
        host.DrainIncomingCellEvents(hs, hd, hdmg, hdt);
        for (const auto& d : hd) {
            if (d.playerId == 2 && d.reason == 1) {
                hostGotDisconnectDespawn = true;
            }
        }
        if (hostGotDisconnectDespawn) break;
        Sleep(5);
    }
    if (!hostGotDisconnectDespawn) {
        std::printf("FAIL: disconnect despawn not generated\n");
        return 8;
    }

    host.Disconnect();
    client.Shutdown();
    host.Shutdown();
    spore_mp::ShutdownLogger();

    std::printf("PASS: ABI static_asserts + ENet Host<->Client handshake & Cell Stage packets verified\n");
    return 0;
}
