#include "core/log.h"
#include "game/cell_stage_abi.h"
#include "net/dedicated_server.h"
#include "net/galaxy_template.h"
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

    // 4. DedicatedServer + Planet Rooms + Authority Migration + Server Asset Cache
    {
        spore_mp::net::DedicatedServer srv;
        spore_mp::net::NetManager c1;
        spore_mp::net::NetManager c2;
        spore_mp::net::NetManager c3;

        if (!srv.Init() || !c1.Init() || !c2.Init() || !c3.Init()) {
            std::printf("FAIL: dedicated server test Init() failed\n");
            return 14;
        }

        constexpr uint16_t kSrvPort = 27201;
        if (!srv.Start(kSrvPort, 16)) {
            std::printf("FAIL: srv.Start failed\n");
            return 15;
        }

        if (!c1.Connect("127.0.0.1", kSrvPort, "Alice") ||
            !c2.Connect("127.0.0.1", kSrvPort, "Bob") ||
            !c3.Connect("127.0.0.1", kSrvPort, "Charlie")) {
            std::printf("FAIL: dedicated client Connect() failed\n");
            return 16;
        }

        bool allWelcomed = false;
        for (int tick = 0; tick < 200; ++tick) {
            srv.Poll(0);
            c1.Poll();
            c2.Poll();
            c3.Poll();
            auto s1 = c1.GetStatusSnapshot();
            auto s2 = c2.GetStatusSnapshot();
            auto s3 = c3.GetStatusSnapshot();
            if (s1.connected && s2.connected && s3.connected &&
                s1.isDedicatedServer && s2.isDedicatedServer && s3.isDedicatedServer &&
                s1.localPlayerId == 1 && s2.localPlayerId == 2 && s3.localPlayerId == 3) {
                allWelcomed = true;
                break;
            }
            Sleep(10);
        }
        if (!allWelcomed) {
            std::printf("FAIL: dedicated server welcome/IDs failed\n");
            return 17;
        }

        c1.JoinRoom("earth", "Earth", 0x11111111u);
        c2.JoinRoom("earth", "Earth", 0x11111111u);
        c3.JoinRoom("mars", "Mars", 0x22222222u);

        bool roomsReady = false;
        for (int tick = 0; tick < 200; ++tick) {
            srv.Poll(0);
            c1.Poll();
            c2.Poll();
            c3.Poll();
            auto s1 = c1.GetStatusSnapshot();
            auto s2 = c2.GetStatusSnapshot();
            auto s3 = c3.GetStatusSnapshot();
            bool hasEarth2 = false;
            bool hasMars1 = false;
            for (const auto& r : s1.rooms) {
                if (r.roomId == "earth" && r.playerCount == 2 &&
                    r.starKey == 0x00111111u && r.hostName == "Alice" &&
                    r.playerNamesPreview.find("Alice") != std::string::npos &&
                    r.playerNamesPreview.find("Bob") != std::string::npos) {
                    hasEarth2 = true;
                }
                if (r.roomId == "mars" && r.playerCount == 1 &&
                    r.starKey == 0x00222222u && r.hostName == "Charlie") {
                    hasMars1 = true;
                }
            }
            if (s1.currentRoomId == "earth" && s2.currentRoomId == "earth" && s3.currentRoomId == "mars" &&
                s1.worldAuthorityPlayerId == 1 && s2.worldAuthorityPlayerId == 1 && s3.worldAuthorityPlayerId == 3 &&
                hasEarth2 && hasMars1) {
                roomsReady = true;
                break;
            }
            Sleep(10);
        }
        if (!roomsReady) {
            std::printf("FAIL: room join / world authority election / RoomList failed\n");
            return 18;
        }

        // Room isolation: Chat + CellState + WorldSnapshot from c1 -> c2 (yes), c3 (no)
        c1.SendChat("earth-only");
        spore_mp::net::PktCellState cs{};
        cs.seq = 101;
        cs.pos[0] = 12.5f;
        cs.quat[3] = 1.0f;
        cs.extentHalf = 1.5f;
        cs.inCellStage = 1;
        c1.SendCellState(cs);

        std::vector<spore_mp::net::WorldEntityEntry> ents(1);
        ents[0].netId = 0x88000001u;
        ents[0].defHash = 0x12345678u;
        ents[0].pos[0] = 99.0f;
        ents[0].quat[3] = 1.0f;
        ents[0].scale = 1.0f;
        c1.SendWorldSnapshot(5, 100, 10.0f, ents);

        // WorldInteract from c2 -> c1 (authority) only
        spore_mp::net::PktWorldInteract wi{};
        wi.entityNetId = 0x88000001u;
        wi.kind = 1;
        c2.SendWorldInteract(wi);

        bool c2GotChat = false, c2GotState = false, c2GotWorld = false, c1GotInteract = false;
        bool c3Leaked = false;
        for (int tick = 0; tick < 200; ++tick) {
            srv.Poll(0);
            c1.Poll();
            c2.Poll();
            c3.Poll();

            auto s2 = c2.GetStatusSnapshot();
            for (const auto& m : s2.chat) {
                if (m.text == "earth-only") c2GotChat = true;
            }
            auto s3 = c3.GetStatusSnapshot();
            for (const auto& m : s3.chat) {
                if (m.text == "earth-only") c3Leaked = true;
            }

            std::vector<spore_mp::net::PktCellState> st1, st2, st3;
            std::vector<spore_mp::net::PktCellDespawn> dp1, dp2, dp3;
            std::vector<spore_mp::net::PktCellDamage> dm1, dm2, dm3;
            std::vector<spore_mp::net::PktCellDeath> dt1, dt2, dt3;
            c1.DrainIncomingCellEvents(st1, dp1, dm1, dt1);
            c2.DrainIncomingCellEvents(st2, dp2, dm2, dt2);
            c3.DrainIncomingCellEvents(st3, dp3, dm3, dt3);
            for (const auto& st : st2) {
                if (st.playerId == 1 && st.seq == 101) c2GotState = true;
            }
            if (!st3.empty()) c3Leaked = true;

            std::vector<spore_mp::net::NetManager::IncomingWorldSnapshot> ws1, ws2, ws3;
            std::vector<spore_mp::net::PktWorldDespawn> wd1, wd2, wd3;
            std::vector<spore_mp::net::PktWorldInteract> wi1, wi2, wi3;
            c1.DrainIncomingWorldEvents(ws1, wd1, wi1);
            c2.DrainIncomingWorldEvents(ws2, wd2, wi2);
            c3.DrainIncomingWorldEvents(ws3, wd3, wi3);
            for (const auto& w : ws2) {
                if (w.seq == 5 && w.entities.size() == 1 && w.entities[0].netId == 0x88000001u) {
                    c2GotWorld = true;
                }
            }
            for (const auto& it : wi1) {
                if (it.actorPlayerId == 2 && it.entityNetId == 0x88000001u && it.kind == 1) {
                    c1GotInteract = true;
                }
            }
            if (!ws3.empty() || !wi3.empty()) c3Leaked = true;

            if (c2GotChat && c2GotState && c2GotWorld && c1GotInteract) break;
            Sleep(10);
        }
        if (c3Leaked || !c2GotChat || !c2GotState || !c2GotWorld || !c1GotInteract) {
            std::printf("FAIL: room isolation/routing failed (leak=%d chat=%d state=%d world=%d interact=%d)\n",
                        c3Leaked ? 1 : 0, c2GotChat ? 1 : 0, c2GotState ? 1 : 0,
                        c2GotWorld ? 1 : 0, c1GotInteract ? 1 : 0);
            return 19;
        }

        // Server Asset Cache + Authority Migration
        constexpr uint32_t kAssetInst = 0xAABBCCDDu;
        constexpr uint32_t kAssetType = 0x2b978c46u;
        constexpr uint32_t kAssetGroup = 0x40626200u;
        std::vector<uint8_t> payload(2048);
        for (size_t i = 0; i < payload.size(); ++i) {
            payload[i] = static_cast<uint8_t>((i * 37u + 11u) & 0xFFu);
        }

        c2.SendCellAssetRequest(1, kAssetInst, kAssetType, kAssetGroup);
        bool c1SawReq = false;
        bool c2GotAsset = false;
        for (int tick = 0; tick < 200; ++tick) {
            srv.Poll(0);
            c1.Poll();
            c2.Poll();

            std::vector<spore_mp::net::PktCellAssetRequest> reqs1, reqs2;
            std::vector<spore_mp::net::NetManager::IncomingCellAsset> assets1, assets2;
            c1.DrainIncomingAssetEvents(reqs1, assets1);
            c2.DrainIncomingAssetEvents(reqs2, assets2);
            for (const auto& r : reqs1) {
                if (r.requesterId == 2 && r.instanceID == kAssetInst && !c1SawReq) {
                    c1SawReq = true;
                    c1.SendCellAssetData(2, kAssetInst, kAssetType, kAssetGroup,
                                         payload.data(), static_cast<uint32_t>(payload.size()));
                }
            }
            for (const auto& a : assets2) {
                if (a.instanceID == kAssetInst && a.bytes == payload) {
                    c2GotAsset = true;
                }
            }
            if (c2GotAsset) break;
            Sleep(10);
        }
        if (!c2GotAsset) {
            std::printf("FAIL: asset delivery through dedicated server failed\n");
            return 20;
        }

        // Disconnect c1 -> c2 becomes Earth authority & receives CellDespawn(1)
        c1.Disconnect();
        bool migratedToC2 = false;
        bool c2SawC1Despawn = false;
        for (int tick = 0; tick < 200; ++tick) {
            srv.Poll(0);
            c2.Poll();
            c3.Poll();

            std::vector<spore_mp::net::PktCellState> st2;
            std::vector<spore_mp::net::PktCellDespawn> dp2;
            std::vector<spore_mp::net::PktCellDamage> dm2;
            std::vector<spore_mp::net::PktCellDeath> dt2;
            c2.DrainIncomingCellEvents(st2, dp2, dm2, dt2);
            for (const auto& d : dp2) {
                if (d.playerId == 1 && d.reason == 1) c2SawC1Despawn = true;
            }
            auto s2 = c2.GetStatusSnapshot();
            bool roomListShowsBob = false;
            for (const auto& r : s2.rooms) {
                if (r.roomId == "earth" && r.hostName == "Bob" && r.playerCount == 1) {
                    roomListShowsBob = true;
                }
            }
            if (s2.worldAuthorityPlayerId == 2 && c2SawC1Despawn && roomListShowsBob) {
                migratedToC2 = true;
                break;
            }
            Sleep(10);
        }
        if (!migratedToC2) {
            std::printf("FAIL: world authority migration to c2 failed\n");
            return 21;
        }

        // c3 switches to Earth and requests the cached asset (even though c1 is offline!)
        c3.JoinRoom("earth", "Earth", 0x11111111u);
        bool c3InEarth = false;
        for (int tick = 0; tick < 200; ++tick) {
            srv.Poll(0);
            c2.Poll();
            c3.Poll();
            auto s3 = c3.GetStatusSnapshot();
            if (s3.currentRoomId == "earth" && s3.worldAuthorityPlayerId == 2) {
                c3InEarth = true;
                break;
            }
            Sleep(10);
        }
        if (!c3InEarth) {
            std::printf("FAIL: c3 switch to earth failed\n");
            return 22;
        }

        c3.SendCellAssetRequest(1, kAssetInst, kAssetType, kAssetGroup);
        bool c3GotCachedAsset = false;
        for (int tick = 0; tick < 200; ++tick) {
            srv.Poll(0);
            c2.Poll();
            c3.Poll();
            std::vector<spore_mp::net::PktCellAssetRequest> reqs3;
            std::vector<spore_mp::net::NetManager::IncomingCellAsset> assets3;
            c3.DrainIncomingAssetEvents(reqs3, assets3);
            for (const auto& a : assets3) {
                if (a.instanceID == kAssetInst && a.bytes == payload) {
                    c3GotCachedAsset = true;
                }
            }
            if (c3GotCachedAsset) break;
            Sleep(10);
        }
        auto stats = srv.GetStatsSnapshot();
        if (!c3GotCachedAsset || !stats.running || stats.cachedAssetCount < 1) {
            std::printf("FAIL: dedicated server asset cache hit failed (got=%d cached=%zu)\n",
                        c3GotCachedAsset ? 1 : 0, stats.cachedAssetCount);
            return 23;
        }

        // Return c2 from "earth" to "lobby" -> c3 becomes "earth" authority & receives CellDespawn(reason=3)
        c2.JoinRoom("lobby", "Lobby", 0);
        bool c3TookEarth = false;
        bool c3SawC2LeaveRoom = false;
        for (int tick = 0; tick < 200; ++tick) {
            srv.Poll(0);
            c2.Poll();
            c3.Poll();

            std::vector<spore_mp::net::PktCellState> st3;
            std::vector<spore_mp::net::PktCellDespawn> dp3;
            std::vector<spore_mp::net::PktCellDamage> dm3;
            std::vector<spore_mp::net::PktCellDeath> dt3;
            c3.DrainIncomingCellEvents(st3, dp3, dm3, dt3);
            for (const auto& d : dp3) {
                if (d.playerId == 2 && d.reason == 3) {
                    c3SawC2LeaveRoom = true;
                }
            }

            auto s3 = c3.GetStatusSnapshot();
            bool earthHasCharlieOnly = false;
            for (const auto& r : s3.rooms) {
                if (r.roomId == "earth" && r.playerCount == 1 && r.hostName == "Charlie") {
                    earthHasCharlieOnly = true;
                }
            }
            if (s3.currentRoomId == "earth" && s3.worldAuthorityPlayerId == 3 &&
                c3SawC2LeaveRoom && earthHasCharlieOnly) {
                c3TookEarth = true;
                break;
            }
            Sleep(10);
        }
        if (!c3TookEarth) {
            std::printf("FAIL: lobby return authority migration to c3 failed\n");
            return 24;
        }

        // Return c3 from "earth" to "lobby" -> "earth" room disappears from RoomList
        c3.JoinRoom("lobby", "Lobby", 0);
        bool earthCleared = false;
        for (int tick = 0; tick < 200; ++tick) {
            srv.Poll(0);
            c2.Poll();
            c3.Poll();

            auto s2 = c2.GetStatusSnapshot();
            auto s3 = c3.GetStatusSnapshot();
            bool earthFound = false;
            for (const auto& r : s3.rooms) {
                if (r.roomId == "earth") earthFound = true;
            }
            if (s3.currentRoomId == "lobby" && !earthFound && !s2.rooms.empty()) {
                earthCleared = true;
                break;
            }
            Sleep(10);
        }
        if (!earthCleared) {
            std::printf("FAIL: earth room was not cleared after all players returned to lobby\n");
            return 25;
        }

        c2.Disconnect();
        c3.Disconnect();
        bool allDisconnected = false;
        for (int tick = 0; tick < 100; ++tick) {
            srv.Poll(0);
            auto st = srv.GetStatsSnapshot();
            if (st.clientCount == 0 && st.roomCount == 0) {
                allDisconnected = true;
                break;
            }
            Sleep(10);
        }
        if (!allDisconnected) {
            auto st = srv.GetStatsSnapshot();
            std::printf("FAIL: server still has clients/rooms after disconnect (clients=%zu rooms=%zu)\n",
                        st.clientCount, st.roomCount);
            return 26;
        }

        c1.Shutdown();
        c2.Shutdown();
        c3.Shutdown();
        srv.Shutdown();
    }

    // 5. Shared Galaxy Template Pack / Upload / Download / Unpack roundtrip
    {
        wchar_t tempBase[MAX_PATH] = {};
        GetTempPathW(MAX_PATH, tempBase);
        const std::wstring testRoot = std::wstring(tempBase) + L"spore_mp_gxtest_" + std::to_wstring(GetCurrentProcessId());
        const std::wstring srcDir = testRoot + L"\\srcGame0";
        const std::wstring dstDir = testRoot + L"\\dstGame0";
        const std::wstring srvTmpl = testRoot + L"\\server_galaxy.spg";

        std::vector<uint8_t> stars(4096);
        std::vector<uint8_t> pkp(1024);
        std::vector<uint8_t> pld(512);
        for (size_t i = 0; i < stars.size(); ++i) stars[i] = static_cast<uint8_t>((i * 29u + 3u) & 0xffu);
        for (size_t i = 0; i < pkp.size(); ++i) pkp[i] = static_cast<uint8_t>((i * 17u + 7u) & 0xffu);
        for (size_t i = 0; i < pld.size(); ++i) pld[i] = static_cast<uint8_t>((i * 13u + 5u) & 0xffu);

        spore_mp::net::WriteFileBytesW(srcDir + L"\\stars.db", stars.data(), stars.size());
        spore_mp::net::WriteFileBytesW(srcDir + L"\\planetRecords.pkp", pkp.data(), pkp.size());
        spore_mp::net::WriteFileBytesW(srcDir + L"\\PlanetScripts.pld", pld.data(), pld.size());

        std::vector<uint8_t> packedBlob;
        uint32_t packedHash = 0;
        if (!spore_mp::net::PackGalaxyTemplateFromGameDir(srcDir, 100, packedBlob, packedHash) || packedHash == 0) {
            std::printf("FAIL: PackGalaxyTemplateFromGameDir failed\n");
            return 24;
        }

        spore_mp::net::DedicatedServer srv;
        srv.SetGalaxyTemplatePath(srvTmpl);
        spore_mp::net::NetManager upClient;
        spore_mp::net::NetManager dnClient;
        if (!srv.Init() || !upClient.Init() || !dnClient.Init()) {
            std::printf("FAIL: galaxy test Init() failed\n");
            return 25;
        }
        constexpr uint16_t kGxPort = 27202;
        if (!srv.Start(kGxPort, 8)) {
            std::printf("FAIL: galaxy test srv.Start failed\n");
            return 26;
        }
        if (!upClient.Connect("127.0.0.1", kGxPort, "Uploader") ||
            !dnClient.Connect("127.0.0.1", kGxPort, "Downloader")) {
            std::printf("FAIL: galaxy test Connect failed\n");
            return 27;
        }

        bool bothWelcomed = false;
        for (int tick = 0; tick < 200; ++tick) {
            srv.Poll(0);
            upClient.Poll();
            dnClient.Poll();
            if (upClient.GetStatusSnapshot().connected && dnClient.GetStatusSnapshot().connected) {
                bothWelcomed = true;
                break;
            }
            Sleep(10);
        }
        if (!bothWelcomed) {
            std::printf("FAIL: galaxy test clients not welcomed\n");
            return 28;
        }

        if (!upClient.UploadGalaxyTemplate(packedHash, 100, packedBlob.data(), static_cast<uint32_t>(packedBlob.size()))) {
            std::printf("FAIL: UploadGalaxyTemplate failed\n");
            return 29;
        }

        bool metaBroadcasted = false;
        for (int tick = 0; tick < 200; ++tick) {
            srv.Poll(0);
            upClient.Poll();
            dnClient.Poll();
            auto s = dnClient.GetStatusSnapshot();
            if (s.serverHasGalaxyTemplate && s.serverGalaxyHash == packedHash && s.serverGalaxyPlanetCount == 100) {
                metaBroadcasted = true;
                break;
            }
            Sleep(10);
        }
        if (!metaBroadcasted) {
            std::printf("FAIL: PktGalaxyTemplateMeta broadcast mismatch\n");
            return 30;
        }

        if (!dnClient.RequestGalaxyTemplate(0)) {
            std::printf("FAIL: RequestGalaxyTemplate failed\n");
            return 31;
        }

        std::vector<uint8_t> downloaded;
        bool gotTmpl = false;
        for (int tick = 0; tick < 200; ++tick) {
            srv.Poll(0);
            upClient.Poll();
            dnClient.Poll();
            std::vector<spore_mp::net::NetManager::IncomingGalaxyTemplate> tmpls;
            dnClient.DrainIncomingGalaxyTemplates(tmpls);
            if (!tmpls.empty() && tmpls[0].galaxyHash == packedHash &&
                tmpls[0].planetCount == 100 && tmpls[0].bytes == packedBlob) {
                downloaded = std::move(tmpls[0].bytes);
                gotTmpl = true;
                break;
            }
            Sleep(10);
        }
        if (!gotTmpl) {
            std::printf("FAIL: GalaxyTemplateData roundtrip failed\n");
            return 32;
        }

        uint32_t outHash = 0;
        uint16_t outPlanets = 0;
        if (!spore_mp::net::UnpackGalaxyTemplateToGameDir(downloaded.data(), downloaded.size(),
                                                          dstDir, outHash, outPlanets) ||
            outHash != packedHash || outPlanets != 100 ||
            spore_mp::net::ReadGalaxyMarkerHashW(dstDir) != packedHash) {
            std::printf("FAIL: UnpackGalaxyTemplateToGameDir failed\n");
            return 33;
        }

        std::vector<uint8_t> dstStars, dstPkp, dstPld;
        spore_mp::net::ReadFileSharedW(dstDir + L"\\stars.db", dstStars);
        spore_mp::net::ReadFileSharedW(dstDir + L"\\planetRecords.pkp", dstPkp);
        spore_mp::net::ReadFileSharedW(dstDir + L"\\PlanetScripts.pld", dstPld);
        if (dstStars != stars || dstPkp != pkp || dstPld != pld) {
            std::printf("FAIL: Unpacked galaxy file contents differ\n");
            return 34;
        }

        upClient.Disconnect();
        dnClient.Disconnect();
        upClient.Shutdown();
        dnClient.Shutdown();
        srv.Shutdown();

        // Cleanup temporary test files
        DeleteFileW((srcDir + L"\\stars.db").c_str());
        DeleteFileW((srcDir + L"\\planetRecords.pkp").c_str());
        DeleteFileW((srcDir + L"\\PlanetScripts.pld").c_str());
        DeleteFileW((dstDir + L"\\stars.db").c_str());
        DeleteFileW((dstDir + L"\\planetRecords.pkp").c_str());
        DeleteFileW((dstDir + L"\\PlanetScripts.pld").c_str());
        DeleteFileW((dstDir + L"\\valid").c_str());
        DeleteFileW((dstDir + L"\\mp_galaxy.txt").c_str());
        DeleteFileW(srvTmpl.c_str());
        RemoveDirectoryW(srcDir.c_str());
        RemoveDirectoryW(dstDir.c_str());
        RemoveDirectoryW(testRoot.c_str());
    }

    spore_mp::ShutdownLogger();

    std::printf("PASS: ABI static_asserts + ENet Host<->Client + DedicatedServer Planet Rooms + Shared Galaxy Template verified\n");
    return 0;
}
