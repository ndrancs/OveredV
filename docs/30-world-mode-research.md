# Armored Core V (`BLUS30516` v01.03) — World Mode, Teams, Territory War & Mercenaries Research

> **Clean-room research note:** This document summarizes architectural findings from read-only static analysis of a locally owned `BLUS30516` v01.03 binary and configuration metadata. No copyrighted game bytes, keys, or assets are included.

---

## 1. Executive Summary

Armored Core V splits online play across **two completely separate network planes**:

| Plane | Transport & APIs | What It Powers | OveredV Status (`v0.3.5-beta`) |
|---|---|---|---|
| **Plane A: PSN / RPCN** | `sceNp`, `sceNp2` (`sceNpMatching2`), `sceNpScore`, `sceNpBasic`, `cellVoice`, `sys_net` `SOCK_DGRAM_P2P` (vports `7003, 7013, 6001, 6003, 6004`) | Sign-in identity, Friends/Invites, Free Battle (Ranked & Player Match), Leaderboards (Board `1`), Voice queues, P2P match transport | **Live & verified** (including live OveredV ↔ RPCS3 `0.0.43` crossplay on `v.overed.link:31313` and unlocked 60 FPS online) |
| **Plane B: `ACVSV` Game Server** | **TCP Gate** (`50017`, length-prefixed + OpenSSL 0.9.8o RSA-2048 **OAEP / X9.31** + real RPCN ECDSA **`secp224k1` / SHA-224** ticket verification) → **UDP Game Server** (`SOCK_DGRAM` **FSDP** + **AES-128-CWC** + **zlib** + **Protobuf 2.3.0** `ACVRequestMessage` / `ACVStructMessage`) | World Mode, Teams (Squads), Team Level & Shared Bank/Shop/Emblems, Territory Ownership & Defense Customizations, Conquest / Invasion Matchmaking, Mercenaries, Co-op Rendezvous, Mock Battle, Extra / World Bosses, Dynamic Regulations | **Phases 1–3, Full v01.03 Shop & Autonomous Seasons live** ([OveredLink](https://github.com/shameless-vibecoder/OveredLink) `overedlink` Go server + `patches/0060-rpcn-signed-ticket.patch` + opt-in launcher World Mode UI with pinned official `v.overed.link:50017` public key and automatic pre-session `GPROG.DAT` rolling backups) |

**Three major technical discoveries from `BLUS30516` v01.03 (verified in Phase 0):**

1. **No HTTP/HTTPS or Sony TUS dependency:** `EBOOT.elf` imports **zero** `cellHttp`, `cellHttps`, `cellSsl`, or `sceNpTus` functions. Its entire World Mode backend speaks a two-stage **TCP Gate → UDP FSDP + AES-128-CWC** Protobuf 2.3.0 protocol (`ACVSV`) secured with statically linked OpenSSL 0.9.8o — the same architectural lineage FromSoftware later evolved for *Armored Core: Verdict Day* and *Dark Souls II/III*.
2. **Runtime-loaded server address & RSA public key (zero disc patching needed):**
   - Server host, port, and environment ID are loaded at runtime into an in-memory login config struct (`sys_ps3_network.properties` / `game_bind:/system/PublicKey.pem`), **not** hardcoded into `EBOOT.elf`.
   - OveredV hooks `AcvServerClient::Initialize` (`0x016F4F2C`, virtual `vtable[2]`, zero direct callers) in `port/acv_world.cpp` to transparently override the Gate host, port, and `PublicKey.pem` bytes in guest memory without touching a single disc file or rebuilding `overedv_game.so`.
3. **Zero compiled-in EoS stubs — the full `ACVSV` client & `WorldMenuSceneContextImpl` are live in v01.03:**
   - All **329 `ACVRequestMessage.*`** classes (197 RPC bindings, 184 mapped across IDs `902, 1001..1162`) and **53 `ACVStructMessage.*`** regulation/parts structs remain intact in v01.03.
   - `Scr_IsServerConnected` (`OPD 0x01C5E4A8` → `0x0082BF80`) is **live** (calls `0x0020AAE4` → `AcvServerInterface::GetInstance()->vfn[6]` → `m_0x20->vfn[5]()`). (`0x006EACCC` was `Scr_IsMenuDebug`, a linker-folded generic `return 0` — never hook it!)
   - `WorldMenuSceneContextImpl` (`0x00904E98`) is unconditionally constructed at `0x007781E8` (`WorldMenuSceneContextFakeImpl` is only used by `DbMenuViewer`).
   - Patch `01.03` disabled World Mode via a single runtime state flag **`S+0x98` (`*(u32*)0x01F455D4 + 0xA4`)** initialized to `0` in `0x0097F6BC` / `0x0097F5D8`. Setting `S+0x98 = 1` in `TitleFlowInit` (`0x006DFDAC`) automatically activates the intact online `SetupJob` login flow, online `WelcomeTips` (`0x00996A98`), and online `LobbySceneManager` (`0x0088E368` → World Menu).

---

## 2. Network Import Inventory (`BLUS30516` v01.03)

Static inspection of the PS3 PRX import stub table in `EBOOT.elf` shows only **five** network-related modules:

- **`sys_net`** (30 imports, stubs at `0x01909460..0x0190AAC0`): BSD TCP/UDP/P2P sockets (`socket`, `connect`, `bind`, `listen`, `accept`, `send`, `sendto`, `recv`, `recvfrom`, `socketpoll`, `socketselect`, `gethostbyname`, `gethostbyaddr`, `inet_addr`, `inet_ntoa`, etc.).
- **`sceNp`** (61 imports, stubs at `0x01909880..0x0190BBA0`): NP manager & ticket (`sceNpManagerRequestTicket2`, `sceNpManagerGetTicket`, `sceNpManagerGetNpId`, `sceNpManagerGetOnlineName`, `sceNpManagerGetNetworkTime`), `sceNpBasic` (friends, block list, invites, presence, players history), `sceNpLookup`, `sceNpScore` (leaderboards), `sceNpProfileCallGui`, `sceNpDrmIsAvailable*`.
- **`sceNp2`** (35 imports, stubs at `0x0190B1E0..0x0190B620`): `sceNpMatching2` rooms, lobbies, attributes, room ownership, kickout, and P2P signaling status/ping.
- **`cellNetCtl`** (9 imports): Network interface connection state & IP info.
- **`sceNpCommerce2`** (2 imports): DLC / Compatibility Pack store checks.

Notably **absent**: `cellHttp`, `cellHttps`, `cellSsl`, `sceNpTus`, `sceNpSns`.

### Leaderboard Configuration (`nr2_ranking_ps3.properties`)
ACV uses a single Sony `sceNpScore` board for Free Battle rankings:
- Board ID `1` (`WRITE_AC5_TOTAL` / `READ_AC5_TOTAL`), 16 columns (`I64` primary score + 15 × `I32` metadata fields).
- Team, Area, and Mercenary leaderboards live on the `ACVSV` game server (`RequestGetAreaRanking`, `RequestGetTeamAreaRanking`, `RequestGetMercenaryRankingInfoList`), **not** on `sceNpScore`.

---

## 3. `ACVSV` Client Architecture & Key Addresses

### 3.1 Configuration Loading (`func_0024D960`)
`func_0024D960` (called by `func_0021FF78`) first loads `/dev_bdvd/PS3_GAME/USRDIR/system/sys_ps3_network.properties` (at `0x0024EA0C`) and `sys_ps3_debug.properties` (at `0x0024EC38`), and then **unconditionally overwrites** the Dantelion2 property store via `func_011F4FB0` with v01.03 hardcoded values from TOC offsets `-0x7D20` through `-0x7D08`:

| Property Key | Retail US Disc `sys_ps3_network.properties` (v01.00) | Hardcoded Override in v01.03 `EBOOT.elf` |
|---|---|---|
| `ACVGameServer.IP` | `ec2-50-18-136-254.us-west-1.compute.amazonaws.com` | `acv-ps3-us.fromsoftware.jp` (`0x01926178`) |
| `ACVGameServer.Port` | `50017` | `50011` (`0x019261D8`, `TOC[-0x7D14]`) |
| `Network.EnvironmentID` | `0` | `50011` (reuses `r26 = 0x019261D8` at `0x0024EDE8`; read by `func_00EF1768` into Matching2 room attr `0x4F`) |
| `ACVGameServer.UseDummy` | `false` | `false` (`0x01926218` key / `0x01926248` value) |

`ACVGameServer.UseDummy` is dead in retail v01.03 (registered at `0x0024EE5C`, never read; `dummyserverdata:/User.xml` has no code references). Because `Network.EnvironmentID` is pooled with `0x019261D8` (`"50011"`), retail PS3 v01.03, unpatched RPCS3, and OveredV all create and filter Matching2 rooms (Free Battle, Team Session, Mock Battle, Territory) with searchable int attr `0x4F = 50011`. Any RPCS3 Game Patch that redirects `ACVGameServer.Port` MUST preserve `0x019261D8 = "50011"` and `0x0024EDE8` (e.g. by redirecting `0x0024ED54` to the unused `0x01926218` slot) so RPCS3 stays on `0x4F = 50011`.

### 3.2 Verified Wire Framing, Crypto & Login Sequence (`0x01867000..0x018F2000`)

Phase 0 static analysis and Phase 1 live packet verification established the exact bit-level wire specification:

- **Stage 1 — TCP Gate (`50017`, `0x018DAB68` / `0x018C19A0`):**
  - Record framing: `[BE16 len]` wrapping the **12-byte ACV fragment header** (`BE32 asmID, BE32 total, BE16 idx, BE16 fragLen`) + **16-byte Gate envelope** (`[BE32 cmd][BE32 corrID][BE64 param]`) + `body` (`len = 28 + len(body)`). Server responses echo `corrID` and `param` with **`cmd = 0`**.
  - Server responses carry a **16-byte status prefix** (`[BE32 result][BE32 detail][BE32 rel_sec][BE32 ext_len]`) **outside** RSA.
  - Public key format: OpenSSL **PKCS#1** `BEGIN RSA PUBLIC KEY` (426 bytes for RSA-2048; `PEM_read_bio_RSAPublicKey` rejects PKIX/SPKI `BEGIN PUBLIC KEY`).
  - **Client → Server RSA:** OpenSSL 0.9.8o **RSA-2048 OAEP** (SHA-1, `padding = 4`).
  - **Server → Client RSA:** OpenSSL 0.9.8o **RSA-2048 X9.31** (`padding = 5`: `6A || data || CC` or `6B || BB..BB || BA || data || CC`, with `min(r, n-r)` low-nibble `0xC` recovery).
  - Exact login sequence (`0x018B3730`, state word at `+0x3C`, live-verified `0 → 2 → 3 → 4 → 5 → 6 → 7 → 8 → 10`):
    1. `cmd 2`: OAEP(`GetServiceStatus`) → X9.31(`GetServiceStatusResponse{f1 = 2}`).
    2. `cmd 1`: OAEP(`cfg[+0x70](8B) || client_challenge(8B)`) (`hdr = 0x0041435600010007` on `BLUS30516` v01.03) → X9.31(`client_challenge(8B) || server_half(8B)` = 16-byte symmetric session key).
    3. `sceNpManagerRequestTicket2` (33-byte cookie = `session_key[16] || rand[16] || flag[1]`; callback expects **event `255`**, `result = ticket_len > 0`; implemented in `patches/0059-scenp-online-ticket.patch`).
    4. `cmd 3`: raw PSN v3.0 ticket bytes (208 bytes with cookie) → fixed **48-byte Game Server handoff**: `[BE64 sessionID][4B ipv4][BE16 udp_port][BE16 0][8x BE32 FSDP options: 65536, 65536, 16384, 16384, 128, 300000, 25000, 12]`.
    5. Close TCP Gate and open UDP Game Server socket.
- **Stage 2 — UDP Game Server (`SOCK_DGRAM`, FSDP + AES-128-CWC):**
  - **Client → Server UDP:** `session[8] || nonce[11] || tag[16] || auth_flag[1] || ciphertext`, with `AAD = nonce || session || auth_flag`; when `auth_flag != 0`, plaintext is `NP_id[16] || FSDP_datagram`.
  - **Server → Client UDP:** `nonce[11] || tag[16] || ciphertext`, with `AAD = nonce`, `plaintext = FSDP_datagram`.
  - **AES-128-CWC (`0x018ED2E8` / `0x018ED3E8`):** `Z = BE128(AES_K(0xC0 || 0x00*15)) & (2^127 - 1)`, CTR starts at counter `1` (`Yi = 0x80 || nonce[11] || BE32(i)`), prime `p = 2^127 - 1` (preserving non-canonical `p`), and **word-internal byte reversal** (`reverse(b[0:4]) || reverse(b[4:8]) || reverse(b[8:12])`) on each 12-byte CWC-HASH input block.
  - **FSDP Header (7 bytes inside CWC plaintext):** `F5 02 | seq_lo | ((seq_hi<<4)|(ack_hi&0xF)) | ack_lo | type | win` (12-bit mod-4096 inclusive ACK; types `02` SYN, `32` SYN+ACK, `31` ACK, `03` accounting ACK, `05` heartbeat, `04/34` data end, `08/38` data cont, `06/36` FIN, `07` RST). Client SYN payload is 8 bytes: `12 10 <platform> <product> <BE32 recv_cap>` (`03 01` on PS3 US).
  - **Upper RPC Framing (inside FSDP data stream):** 12-byte ACV fragment header (`BE32 asmID, BE32 total, BE16 idx, BE16 len`) → 8-byte RPC envelope (`BE32 rpcID, BE32 corrID`; responses set `rpcID = 0` and echo `corrID`) → compression wrapper (`0x00 || raw` or `0x01 || BE32(origLen) || zlib`, `windowBits=15`) → (on responses) 16-byte status prefix + Protobuf.
  - **Live-discovered ACV `Z_SYNC_FLUSH` quirk (`func_018BCE7C`):** For compressed client requests (`>= 3072B`, e.g., `RPC 1075 RequestRegisterACData` at 26,126B), ACV calls `ZlibOutputStream::Flush()` (`Z_SYNC_FLUSH`, ending in `00 00 ff ff`) and snapshots the compressed byte count *before* calling `Close()`, omitting the `BFINAL=1` block and 4-byte Adler-32 trailer. `DecodeBody` accepts `io.ErrUnexpectedEOF` after reading the exact declared `origLen` bytes **only** when the compressed stream ends in `00 00 ff ff`.
  - **First Game Server RPC:** `902` (`WaitForUserLogin`, sent with `auth_flag = 1`).
  - **Protobuf 2.3.0 `required` fields:** ACV compiles against `libprotobuf-lite` 2.3.0 and rejects any response missing a `required` field (`IsInitialized()` bitmask check). Every World Mode response schema in [`OveredLink`](https://github.com/shameless-vibecoder/OveredLink) (`internal/world/proto*.go`) was verified against its compiled `IsInitialized()` / `MergePartialFromCodedStream()` routines in `EBOOT.elf`. Notably, `1088 RequestGetWorldDataForAreaMenu` requires all 8 retail ACV areas (`AreaInfo.F1=WorldID 13`, `F2=AreaID 1..8 -> client 100..107`) in `WorldDataForAreaMenu.F2` (empty/mismatched `F2` triggers assertions in `AcvServerDataGetter.cpp(1530)` or `WorldAreaListDialog.cpp(165)`).
- **Peer-to-Peer Session Layer (`FSDP` + `sceNpMatching2`):**
  - Once the Game Server assigns match participants and session keys (`RequestCreateBattleSession`, `RequestLockBattleSession`, `ArbitrationBattleSessionKey`), match transport flows over `sceNpMatching2` rooms + `sys_net` `SOCK_DGRAM_P2P` on Plane A.

### 3.3 The Patch `v01.03` End-of-Service Gate (Resolved)
Phase 0 static analysis proved there are **no compiled-in EoS stubs** on `Scr_IsServerConnected`, `WorldMenuSceneContextImpl`, or `AcvServerInterface`:
- `Scr_IsServerConnected` (`OPD 0x01C5E4A8` → `0x0082BF80`) is live and queries `AcvServerInterface::GetInstance()->vfn[6]` (`0x00FBE710`).
- `WorldMenuSceneContextImpl` (`0x00904E98`) is unconditionally constructed at `0x007781E8`.
- **The actual v01.03 EoS switch is `S+0x98` (`*(u32*)0x01F455D4 + 0xA4`)**, initialized to `0` in `0x0097F6BC` and `0x0097F5D8`.
- Setting `S+0x98 = 1` in `port/acv_world.cpp` (`TitleFlowInit` `0x006DFDAC`, gated behind `ACV_WORLD_SERVER` + `ACV_WORLD_PUBKEY`, default OFF) enables the full online `SetupJob` login, online `WelcomeTips` (`0x00996A98`), and online `LobbySceneManager` (`0x0088E368`) with zero `overedv_game.so` rebuild and zero impact on offline / OVERED Free Battle play.

---

## 4. Complete RPC Domain Taxonomy (`ACVRequestMessage.*`)

`EBOOT.elf` embeds **329 `ACVRequestMessage.*`** symbols (**155 distinct request/command RPCs**) plus **53 `ACVStructMessage.*`** regulation/balance structs. Grouping them by gameplay feature clarifies how much of the server is needed for each revival milestone:

### 4.1 Core Session, Auth, Time & Regulations (~14 RPCs)
- `GetServiceStatus` / `GetServiceStatusResponse`, `GetConnectGameServerPortIdResponse`
- `RequestGetSALTForACOPAuthentication`, `RequestACOPAuthentication`
- `RequestCheckValidPlayer`, `RequestRegisterPlayer`, `CreateUserInfo`, `GetUserInfo`, `GetUserInfoByPlayerID`, `GetUserInfoList`, `GetUserInfoListByPlayerID`
- `ServerPing`, `GetServerDateTime` (`ServerTime`)
- `RequestCheckRegulationData`, `RequestGetRegulationData` (delivers `ACVStructMessage.*` balance/parts tables)
- `RequestSyncOfflineData`, `RequestSyncMoney`, `RequestReportDisconnected`

### 4.2 World Map, Areas, Districts, Sections & Territory Blocks (~19 RPCs)
- Hierarchy: **World → Area → District → Section → Block (Territory)**
- `RequestGetWorldIDList`, `RequestGetWorldInfo`, `RequestGetWorldDataForAreaMenu`
- `RequestGetAreaIDList`, `RequestGetAreaDataForAreaMenu`, `GetAreaInfo`, `GetAreaInfoList`, `GetMilitaryInfo`, `GetMilitaryInfoList`
- `RequestGetDistrictIDList`, `RequestGetDistrictInfoList`, `RequestGetSectionIDList`, `RequestGetSectionInfoList`
- `RequestGetBlockIDList`, `RequestGetBlockStaticInfoList`, `RequestGetBlockDynamicInfoList`, `RequestGetTeamOwnBlockInfoList`
- `RequestGetBlockLandData`, `RequestUpdateBlockLandData` (custom defense emplacements: turrets, jammers, drones, choppers)
- `RequestUpdateChangableBlockDynamicInfo`, `RequestCheckAttackableBlock`, `RequestGetAttackableNPCBlock`, `RequestGetAvailableCannonList`

### 4.3 Teams (Squads), Rosters, Emblems, AC Data & Trading (~28 RPCs)
- `CreateTeam`, `GetTeamInfo`, `GetTeamInfoList`, `RequestSearchTeamIDList`, `GetJoiningTeamStatus`
- `RequestJoinTeam`, `RequestJoinTeamForAutoType`, `RequestJoinTeamForPasswordType`, `RequestLeaveTeam`, `RequestMoveTeam`, `AddTeamMember`, `CancelJoinTeam`
- `RequestUpdateMemberTeamInfo`, `RequestVoteKickTeamRequest`, `RequestGetVoteKickMember`, `GetOwnTeamVoteStatus`
- `RequestGetTeamRecord`, `RequestGetTeamAreaRanking`, `RequestGetAreaRanking`
- `RequestRegisterEmblem`, `RequestCheckValidUGCID`, `RequestReportBadUGCForEmblem`
- `RequestGetPlayerEmblem`, `RequestSetPlayerEmblem`, `RequestSetPlayerEmblemByUGCID`
- `RequestGetTeamEmblem`, `RequestSetTeamEmblem`, `RequestSetTeamEmblemByUGCID`
- `RequestGetACData`, `RequestRegisterACData`, `RequestGetGarageCustomInfo`, `RequestRegisterGarageCustomInfo`, `RequestGetGarageLineupInfo`
- `RequestTeamMemberTradeMoney`, `RequestTeamMemberTradeParts`

### 4.4 Mercenary System (~14 RPCs)
- `RequestRegisterMercenary`, `RequestUnregisterMercenary`, `RequestContinueMercenaryRegistrationTask`
- `RequestRegisterMercenaryData`, `RequestGetMercenaryData`, `RequestGetMercenaryInfoList`, `RequestSearchMercenary`
- `RequestSendMessageToMercenary`, `GetMercenaryMessageInfo`, `GetMercenaryMessageInfoList`, `RequestGetMercenaryMessageList`
- `RequestGetMercenaryRank`, `RequestGetMercenaryRankingInfoList`, `RequestGetSelfMercenaryRankingInfo`, `RequestGetUsableNpcMercenaryList`

### 4.5 Conquest, Territory Battles, Co-op Sessions & Arbitration (~19 RPCs)
- Battle & matching sessions (coordinate P2P rooms via `sceNpMatching2`):
  - `RequestCreateBattleSession`, `RequestLockBattleSession`, `RequestUnlockBattleSession`
  - `RequestRegisterMatchingSession`, `RequestContinueMatchingSessionRegistration`, `RequestUnregisterMatchingSession`, `RequestGetAreaMatchingStatus`
- Matchmaking lotteries & decisive battles:
  - `RequestDomainMissionBattleLot`, `RequestAttackMissionBattleLot`, `RequestDefenderDecisiveBattleLot`, `RequestNpcDecisiveBattleLot`, `RequestUnlockNpcDecisiveBattle`
- Result reporting & arbitration:
  - `RequestRegisterArbitrationBattlePrepare`, `RequestCancelArbitrationBattlePrepare`, `RequestArbitrationBattleStart`
  - `RequestCalcArbitrateBattleResult`, `RequestRegisterArbitrationBattleResult`
  - `RegisterBattleNormalResult`, `RequestRegisterAchievementSubQuest`

### 4.6 Extra / World Boss Missions (~1 RPC)
- `RequestGetAvailableBossMissionList` (`AvailableBossMissionList` / `BossMissionInfo`) — gates ACV's 5 retail online-only giant World Boss sorties (`3000` **Raijin**, `3001` **St. Elmo**, `3002` **Type D No. 5**, `3003` **L.L.L.**, `3004` **Exusia**) based on server availability windows! *(Note: LiV is Armored Core: Verdict Day only.)*

### 4.7 Online Shop, Parts Inventory, Junk Parts & DLC (~24 RPCs)
- `RequestGetPartsInventorySize`, `RequestGetMyItemIDList`, `RequestGetItemDataList`, `RequestCreateItem`, `RequestGrowItemList`
- `RequestGetPlayerShopLineupForParts`, `RequestGetPlayerShopLineupForJunkParts`, `RequestGetPlayerShopLineupForKeyItem`, `RequestGetPlayerShopUsableCategoryListForKeyItem`
- `RequestGetPlayerShopForPartsData*`, `RequestGetPlayerShopForJunkPartsData*`, `RequestBuyPlayerShopForParts`, `RequestBuyPlayerShopKeyItem`, `RequestSellPartsAtPlayerShop`
- `RequestGetPlayerKeyItem*`, `RequestGetTeamKeyItem*`
- `RequestGetDLCStatus`, `RequestGetDLCAdditionalInfo`, `RequestRegisterDLCPartsList`, `RequestSynchronizeDLCPartsLineup`, `RequestReserveDLCTicket`, `RequestUseReservedDLCTicket`, `RequestCancelReservedDLCTicket`, `RequestErrorPhaseDLCList`

### 4.8 News, Notices, Welcome Messages & Team Bulletins (~8 RPCs)
- `RequestGetWelcomeMessageIDList`, `RequestGetWelcomeMessageInfoList`, `RequestGetWelcomeMessageList`, `RequestGetWelcomeMessageImageList`
- `RequestGetTeamMemberCommentList`, `RequestGetTeamMemberCommentListForWelcomeMessage`, `RequestUpdateTeamMemberComment`
- `RequestGetHeadlineNewsList`, `RequestGetHeadlineNewsData`, `RequestGetNoticeList`

---

## 5. Phased Revival Roadmap

Because **RPCS3 + OveredV crossplay** already works over `OVERED` RPCN (`v.overed.link:31313`) for `sceNp` tickets, `sceNpMatching2` P2P rooms, and `SOCK_DGRAM_P2P` gameplay, reviving World Mode does **not** require replacing RPCN. Instead, the standalone **[OveredLink](https://github.com/shameless-vibecoder/OveredLink)** server (`overedlink`, pure Go stdlib with atomic persistent storage, automated Seasons, and World Boss rotation) implements Plane B (`ACVSV`) alongside the Independent relay and `overed.link` web portal, while P2P battles continue flowing over RPCN.

### Phase 0 — Wire Framing, Crypto Handshake & v01.03 Gate Audit (Complete)
1. Verified exact TCP Gate record framing, RSA-2048 OAEP/X9.31 handshake, 48-byte UDP handoff, FSDP 12-bit packed header, AES-128-CWC (with word-internal byte reversal on 12-byte CWC-HASH blocks), zlib framing, and 16-byte response status prefix.
2. Identified the exact v01.03 EoS flag (`S+0x98`) and confirmed `Scr_IsServerConnected` and `WorldMenuSceneContextImpl` are live.
3. Extracted 265 `ACVRequestMessage` Protobuf schemas and 184 RPC command ID bindings (`902, 1001..1162`).

### Phase 1 — MVP World Server ([OveredLink](https://github.com/shameless-vibecoder/OveredLink) `internal/world` + `port/acv_world.cpp`) — **Live Verified**
Clean-room Go server (stdlib only, now hosted in the standalone [OveredLink](https://github.com/shameless-vibecoder/OveredLink) repo) + opt-in OveredV runtime hooks:
- TCP Gate (`cmd 2` `GetServiceStatus`, `cmd 1` RSA challenge/key exchange, `cmd 3` PSN ticket with pluggable `TicketVerifier` → 48-byte UDP handoff) and UDP Game Server (FSDP + constant-time AES-128-CWC + zlib + Protobuf RPC dispatcher + atomic persistent state + automated Season & World Boss schedules).
- Core session & lobby boot RPCs (32 live RPC calls verified end-to-end with zero `libprotobuf` errors or panics):
  - Session & profile: `WaitForUserLogin` (`902`), `GetServerDateTime` (`1095`), `ServerPing` (`1103`), `RequestCheckValidPlayer` (`1136`), `GetUserInfo` (`1001`), `GetUserInfoByPlayerID` (`1002`), `CreateUserInfo` (`1003`), `ModifyUserInfo` (`1004`), `RequestRegisterPlayer` (`1073`), `RequestCheckRegulationData` (`1067`), `RequestSyncOfflineData` (`1144`), `RequestSyncMoney` (`1145`), `RequestReportDisconnected` (`1162`).
  - AC / Garage / Emblem / DLC / Lists: `RequestGetPlayerEmblem` (`1054`), `RequestGetACData` (`1074`), `RequestRegisterACData` (`1075`, 26 KB sync-flushed zlib), `RequestGetGarageCustomInfo` (`1110`), `RequestGetPartsInventorySize` (`1111`), `RequestGetDLCStatus` (`1146`), `RequestGetDLCAdditionalInfo` (`1153`), empty-valid list/ack RPCs (`1033`, `1061`, `1064`, `1093`, `1097`, `1109`, `1147`).
  - World & Teams: `CreateTeam` (`1006`), `GetTeamInfo` (`1005`), `RequestSearchTeamIDList` (`1019`), `RequestGetWorldIDList` (`1043`), `RequestGetWorldInfo` (`1044`), `RequestGetWorldDataForAreaMenu` (`1088`), `RequestGetAreaIDList` (`1010`), `RequestGetAvailableBossMissionList` (`1131`).
- Transparent in-memory OveredV override (`ACV_WORLD_SERVER=host:port` + `ACV_WORLD_PUBKEY=/path/to/PublicKey.pem`, default OFF) + online PSN v3.0 ticket support (`patches/0059-scenp-online-ticket.patch`).
- **Save-data protection:** Before World Mode arms, `port/acv_world.cpp` automatically writes an atomic, deduplicated rolling pre-session backup of `GPROG.DAT` into `<PS3_SAVEDATA_ROOT>/world_backups/` (retaining the latest 10 versions), and `OveredLink` atomically persists player IDs, teams, and ACData across restarts (`state.json` + fail-closed corrupt-state check).

### Phase 2 — Real RPCN ECDSA Tickets, Teams, Emblems, Mercenaries & Battle/Matching Sessions (**Implemented**)
- **Cryptographic RPCN ticket flow (`patches/0060-rpcn-signed-ticket.patch` + `OveredLink/internal/world/ticket.go`):**
  - OveredV requests real server-signed tickets over TLS via `RPCN_CMD_REQUEST_TICKET = 28` inside `sceNpManagerRequestTicket2()` (failing closed with `SCE_NP_ERROR_OFFLINE` and invalidating cached tickets on failure).
  - OveredLink cryptographically verifies `secp224k1` (and standard NIST `P-224..P-521`) ECDSA signatures over raw `0x3000` section bytes, service ID (`UP0700-BLUS30516_00`), expiration/skew limits, and constant-time 16-byte Gate `cmd 1` session-key cookie binding (`cookie[0:16]`).
  - Opt-in launcher World Mode toggle in `port/acv_menu.cpp` / `port/acv_config.cpp` (`OVERED` uses the pinned `builtin:overed` public key restricted to `v.overed.link:50017`; `CUSTOM / LAN` supports custom Gate host/port/`PublicKey.pem`; scrubbed in `OFFLINE`/`INDEPENDENT`).
- **Teams, Rosters, Emblems & UGC (`OveredLink/internal/world/teams.go`):** Full squad lifecycle (`1007..1009, 1014..1025, 1036..1042, 1053..1066, 1092, 1104..1105, 1125`) including PBKDF2-HMAC-SHA256 team passwords with brute-force throttling, leader-authorized emblem/UGC management with per-player quotas, join/kick voting, leader promotion, and team comments.
- **Mercenaries, Co-op Rendezvous & Battle/Matching Sessions (`mercenary.go`, `sessions.go`):** Mercenary live registration/search (`SearchMercenaryResultList.F8` CFG-verified), AC build inspection (`1099`), rate-limited inbox messaging (`1115..1116`), rankings (`1108, 1121..1122`), and ephemeral Game/Battle/Co-op Matching sessions (`1011..1013, 1100..1102, 1123..1124, 1132, 1160`) bridged onto `sceNpMatching2` P2P rooms on `OVERED` RPCN.

### Phase 3 — Full Conquest, Territory War, Shop & Autonomous Seasons (**Live Verified**)
Implemented across [OveredLink](https://github.com/shameless-vibecoder/OveredLink) `internal/world/`:
- Persistent **World / Area / District / Section / Block** database (8 retail Areas / 24 territory blocks) with team territory ownership, durability/AP decay, custom defense layouts (`RequestGetBlockLandData` / `RequestUpdateBlockLandData`), and **Invasion / Defense / Decisive Battle Matchmaking & Arbitration** (`1083..1090, 1096, 1113..1114, 1119..1120, 1128..1130, 1137..1139`).
- Full v01.03 **World Mode Shop, Parts Inventory, Used/Junk Shop, Garage Themes, Sync/Trade, Weapon Growth (`9/9`), Sub-Quest Rewards, and In-Game Server Notices / `@Welcome` Mail**.
- Autonomous **60-day `00:00:00Z` season rollover** (pre-reset backup, Conquest-ranked Hall of Fame archive, territory reset), **8-week Flashpoint Sector + 4-day Finale**, **Mon–Fri featured Extra Mission boss + Sat–Sun UTC All-5 Surge**, territory headlines (`RequestGetHeadlineNewsList`), and the live **World War Conquest Map** on `https://overed.link/`.

---

## 6. Crossplay Compatibility Note (OveredV + RPCS3)

Because `ACVSV` runs over standard `sys_net` TCP using the runtime login config + `PublicKey.pem`:
- **OveredV** players need zero manual file edits — OveredV overrides the Gate host, port, and public key in memory and enables the v01.03 gate automatically at runtime.
- **RPCS3** players can join the **exact same** [OveredLink](https://github.com/shameless-vibecoder/OveredLink) World server by importing the clean-room `overedlink_acv_world_patch.yml` (`/api/world/rpcs3-patch`, which re-enables the v01.03 gate and redirects `ACVGameServer.IP` / `Port` without touching `Network.EnvironmentID = 50011`) and replacing `PS3_GAME/USRDIR/system/publickey.pem` (`/api/world/pubkey`) — no `sys_ps3_network.properties` edit needed, preserving full OveredV ↔ RPCS3 crossplay across Free Battles, Teams, Mercenaries, World Bosses, Shop, and Territory War.
