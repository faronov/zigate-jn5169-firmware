**English** | [Русский](HUB_COORDINATOR_AUDIT.ru.md)

# ZiGate JN5169 firmware as a zigbee-rs-hub coordinator: audit

What zigbee-rs-hub's coordinator contract needs from a radio, what this
firmware provides, and what changed on branch `hub-ncp-abi` to close the
gaps.

- **Contract**: read at zigbee-rs-hub `main` `21f8c687`:
  - `crates/hub-coord`: `Coordinator`, `NetworkAdmin`, `Capabilities`,
    `ApsRequest`/`ApsIndication`, `BackupItem`, `RestoreOptions`, testkit;
  - `crates/hub-ezsp`, `crates/hub-znp` (the NCP-NV backends) and
    `crates/hub-ncp` (ZRHP);
  - `docs/coordinator-boundary.md`, `coordinator-profiles.md`, `znp-backend.md`,
    `ezsp-backend.md`, `migration.md`, `install-codes.md`, `ota.md`,
    `linux.md`.
- **Firmware**: `main` `07f75cb` (rev18) plus this branch. Evidence is
  `file:line` in this branch (paths below `app/Source/`).
- **Hardware**: none. The lab inventory has no JN5169/ZiGate and no JN516x
  ROM programmer. The two unidentified USB-UART bridges were not probed:
  the lab's own notes identify one as a TI stick, and sending ZiGate frames
  to unknown targets can reset or reconfigure them. No flash backup was
  taken and nothing ran on a radio. See "Lab status" below.

## Summary

1. **Ownership model**: like EZSP and Z-Stack, the NCP keeps the network in
   its own NV (`OwnershipModel::NcpNv`). The hub's tag decides, from the
   extended PAN ID and the key ID.
2. **Blocking gap in stock firmware**: the firmware is a ZCL endpoint itself.
   Every APS indication runs through the NXP ZCL library even in raw mode.
   The firmware sends Default Responses, answers as an OTA server and
   deduplicates raw frames lossily. A hub that owns ZCL would double-answer
   and lose frames. **Fixed** by ZCL/ZDO passthrough in the hub image.
3. **Backup**: key and counter export existed only in a default-off
   experimental build, and restore was a stub. The hub image carries export
   plus an **experimental, unqualified** restore built from v2395 public
   APIs, following NXP's own JN5169-family coprocessor. Known limits:
   - the coordinator IEEE is kept;
   - per-device flash TCLK counters cannot be set;
   - children are not restored;
   - there is no atomic rollback.
4. **Raw APS**: `0x0530` works, but broadcasts always go to `0xFFFF` and its
   profile field is ignored. Delivery status exists (`0x8011`, `0x8012`,
   `0x8702`), correlated only by the 8-bit APS counter. **Fixed** by
   `0x0D32` with explicit broadcast classes, profile validation and a typed
   response carrying the APS counter.
5. **RF front end**: the stock image configures every JN5169 as a JN5168
   high-power module (HPM05: FEM control outputs on) and never sets TX
   limits. **Fixed** by `RF_MODULE` build variants (NXP's JN5169 module table,
   Ebyte E75, Aqara ZHWG11LM's SKY66112-11 FEM), which cap TX power per
   module and channel and report the variant
   ([`RF_MODULE_VARIANTS.md`](RF_MODULE_VARIANTS.md)). `LEGACY` stays the
   default.
6. **Not feasible on v2395 without private stack hooks**:
   - per-frame RSSI and MAC last hop;
   - Route Record relays;
   - child poll events;
   - child-table restore;
   - IEEE override.

   The hub contract already has "unknown" or "unsupported" for each, which
   EZSP and Z-Stack use too.

## Audit table

Legend: **yes**, **partial**, **no**. "Hub image" means `HUB_NCP=1` on this
branch ([`HUB_NCP_ABI.md`](HUB_NCP_ABI.md)). "Host" means work for the
phase-2 `hub-zigate` backend.

### Session, identity, transport

| Feature | Hub needs | Firmware (stock) | Evidence | Change |
|---|---|---|---|---|
| NCP version and capabilities | `NcpInfo` (fw, protocol, build ID, chip, IEEE, baud, flow), `Capabilities` per session | **partial**: `0x0010` returns a u32 version; `0x0D0F` negotiates diagnostic protocol 1.2, a build ID and a 64-bit capability map | `ZigbeeNodeControlBridge/app_Znc_cmds.c:495`, `custom_diag.c:399` | **done**: `0x0D30` HUB_INFO adds hub ABI, SDK build, IEEE, chip, baud/flow, APDU size, nominal ASDU and table sizes (`hub_ncp.c:331`) |
| Deterministic reset, ready event, session epoch | `SessionEvent::Up{epoch}`; requests in flight end `Unknown` on reset | **partial**: `0x0011` resets after 20 ms; boot sends `0x8006`/`0x8007` (and `0x8024` when running), but no epoch; reset reason via `0x0D2B` | `app_Znc_cmds.c:924`, `app_start.c:418`, `app_start.c:434` | **done**: `0x8D3F` HUB_READY once per boot with a random nonce and the reset reason; the nonce is also in `0x8D30` (`hub_ncp.c:195`, `app_start.c:453`) |
| Frame integrity | robust framing, resync | **partial**: XOR-8 checksum, `0x02` escaping, 270-byte frames; a short frame can pass with stale bytes of an earlier frame | `SerialLink.c:483`, `SerialLink.c:164`, `Common/app_common.h:127` | **partial**: strict length in the hub image (`SerialLink.c:164`). XOR-8 unchanged (wire compatibility). Host: detect ZiGate before sending other protocols' probe bytes, because `0x0012` erase has no confirmation |
| Flow control and baud | `baud`, `flow` options, write chunking | **yes**: 115200 default (`BAUD` build cell), RTS/CTS toggled by `0x002F` | `app_Znc_cmds.c:963`, `Common/uart.c:158` | none. Host: 115200, no flow control (ZiGate v1 RTS/CTS wiring unverified) |
| Buffer sizes, max payload, in flight | `max_asdu`, `max_in_flight`, `fragmentation` | **partial**: APDU 100 B × 6; 5 simultaneous APSDE requests, 3 acked; fragmentation pools (3/3) configured but unverified | `ZigbeeNodeControlBridge/ZigbeeNodeControlBridgeCoordinator_GP_Proxy.zpscfg:344`, `…zpscfg:125` | **done**: reported in HUB_INFO; fragmentation not claimed. Host: `max_in_flight = 3`, `max_asdu` from HUB_INFO |
| Identity for ownership | EPID, key ID (from the key), PAN, channel, key seq, coordinator IEEE | **partial**: `0x0009` gives NWK address, IEEE, PAN, EPID, channel; key seq via `0x0D19`; the key only in the experimental build | `app_general_events_handler.c:231`, `custom_diag.c:623`, `ocb_experimental.c:246` | **done**: `0x0D33` HUB_NET_STATE (`hub_ncp.c:645`); hub image always has `0x0D22` for the key ID |
| Persistence wear | no flash writes on routine host calls | **partial**: `0x0002` raw mode writes PDM on every call | `app_Znc_cmds.c:480`–`483` | **done**: hub modes are volatile, no PDM write. Host: never send `0x0002` |

### Network lifecycle and backup

| Feature | Hub needs | Firmware (stock) | Evidence | Change |
|---|---|---|---|---|
| Form | `form(FormParams)`: channel mask, optional PAN/EPID/key, TX power | **partial**: `0x0020` EPID, `0x0021` channel mask, `0x0024` start → `0x8024`; PAN ID and network key are random | `app_Znc_cmds.c:694`, `:712`, `:969` | host: let the NCP pick PAN and key, then read them back (`FormParams` allows it). Follow-up: fixed PAN/key before forming |
| Leave and reset | `leave_reset(announce)` | **partial**: `0x0012` erases PDM and resets (local wipe); no announced coordinator leave | `app_Znc_cmds.c:1095` | none; `announce` has no effect, as on Z-Stack |
| Held networks | adopt a stored network only on request (EZSP) | **no**: a stored network starts at boot | `app_start.c:408`–`426` | none; NcpNv ownership keeps the hub's records closed as for Z-Stack |
| Backup export with keys and counters | `BackupItem::{Node, Network, NetworkKey{tx_counter}, TcLinkKey{tx_counter}, Device{link{key, tx, rx}}}` | **partial**: default image exports metadata only; the network key, TC key with APS counters and flash TCLK keys exist only in the default-off experimental build; no per-key counters for flash TCLKs | `custom_diag.c:623`, `ocb_experimental.c:246`, `:382`, `:393` | **done**: hub image includes the export, plus `0x0D34` IEEE pages to enumerate devices. Limit: per-device TCLK counters (v2395) |
| Restore with keys and counter floors | `backup_restore(blob, RestoreOptions{nwk_margin, aps_margin, allow_ieee_change})`, `RestoreReport` notes | **no**: `0x0D24`–`0x0D28` return RESTORE_UNSUPPORTED; NXP network recovery compiled out | `ocb_experimental.c:430`, `app/Build/…/Makefile` (`NETWORK_RECOVERY ?= 0`) | **experimental**: `0x0D37`/`0x0D38`/`0x0D39` (`hub_ncp.c:871`, `:1048`). Only into a factory-new node, unlock-gated, counters raised never lowered. Limits listed in HUB_NCP_ABI.md; **not hardware-qualified** |
| IEEE change on restore | `allow_ieee_change`, notes 5–7 | **no** | none | none; restore reports `IEEE_KEPT`. Follow-up: MAC address override |
| Frame counters | `FrameCounters`, restore floors | **partial**: NWK outgoing counter in `0x0D19`; persisted every 2¹⁰ frames (resumes up to +1024 after power loss) | `custom_diag.c:623`, `…zpscfg:125` (`NwkFcSaveCountBitShift="10"`) | **done**: live NWK counter in `0x0D33`. Host: margins ≥ 1024 on top of the backup's |

### Data path

| Feature | Hub needs | Firmware (stock) | Evidence | Change |
|---|---|---|---|---|
| Raw APS send | `ApsRequest{dst Nwk/Ieee/Group, dst_ep, src_ep, profile, cluster, payload, ack, extended_timeout}`, broadcasts 0xFFFC/D/F | **partial**: `0x0530` short/IEEE/group/bound with ack through the address mode. Broadcast always `0xFFFF`. Profile parsed but ignored (ZPS uses the source endpoint's). The refused APDU is freed | `app_Znc_cmds.c:1143`, `:4878`, `:4918` | **done**: `0x0D32` (`hub_ncp.c:451`): honours 0xFFFF/0xFFFD/0xFFFC, validates the profile against the source endpoint, returns ZPS status and APS counter with a token |
| Delivery status | one terminal per request: Delivered / Sent / NotDelivered / Unknown | **yes/partial**: `0x8012` confirm, `0x8702` failure, `0x8011` APS ack, all with the APS counter; `0x8000` carries the counter | `app_general_events_handler.c:510`, `:534` | documented terminal rule (HUB_NCP_ABI.md). Host: correlate by APS counter, 60 s timeout |
| Extended APS timeout | `TxOptions.extended_timeout` (sleepy targets) | **no**: no per-request option; ZPS queues indirect frames for children | none | flag accepted and ignored; nothing to do |
| APS fragmentation | `fragmentation` | **partial**: pools configured, but the 100 B APDU caps payloads; unverified | `…zpscfg:125`, `:344` | not claimed |
| APS indication | `ApsIndication{src_nwk, src_ieee?, eps, group?, profile, cluster, payload, lqi, rssi, last_hop?, broadcast}` | **partial**: raw `0x8002` has status, profile, cluster, endpoints, address modes and addresses, payload, LQI trailer; no length field, no security status, no flags | `app_general_events_handler.c:1477` | **done**: `0x8D35` adds group/broadcast/ack-requested/frame-pending flags, security status, RX time, length. RSSI and last hop do not exist in the v2395 indication: host reports `RSSI_UNKNOWN`, `last_hop: None` |
| Firmware not owning ZCL | default responses, IAS enroll, OTA server, Basic/Time reads owned by the hub | **no switch**: all indications go through `vZCL_EventHandler` even in raw mode. Default Response SUCCESS is sent for every forwarded frame without DDR. The OTA server is live (`ALLOW_ALL`). IAS enroll is forwarded, not answered. Raw frames are deduplicated by `TSN + source` (loses frames) | `app_zcl_event_handler.c:337`, `app_general_events_handler.c:1553`, `app_ota_server.c:146`, `app_zcl_event_handler.c:1331`, `:506` | **done**: ZCL passthrough (`app_zcl_event_handler.c:1863` → `hub_ncp.c:291`) skips ZCL entirely; Green Power stays with the firmware |
| ZDO passthrough | `zdo_request(nwk, cluster, zdp, t)` with the raw response | **partial**: typed ZDO commands; raw `0x8002` for responses in raw mode except Device_annce; requests from endpoint 0 keep profile 0 | `app_general_events_handler.c:644` | **done**: `0x0D32` from endpoint 0, ZDO passthrough → `0x8D35` for all ZDO frames |
| Route Records | `CoordEvent::RouteRecord{src, relays}` | **no**: no event carries the relay list | none | not feasible without NWK hooks; `route_records: false` |

### Network operations and devices

| Feature | Hub needs | Firmware (stock) | Evidence | Change |
|---|---|---|---|---|
| Permit join with target | `PermitJoin{duration, target, install_codes_only}`, `permit_join_s` | **partial**: `0x0049` target + duration + TC significance; `0x0014` status bool; no remaining time; no install-code-only policy | `app_Znc_cmds.c:1303` | host tracks the remaining time (as ZNP); `only_policy: false` |
| Install codes | `install_code_add(ieee, key, ttl)`, remove | **partial**: `0x0029` builds OOB data for a joiner, `0x0028` sends an encrypted network key; neither installs a TC key for a joining IEEE | `app_Znc_cmds.c:1036`, `:1014` | **done**: `0x0D36` add/remove → `ZPS_eAplZdoAddReplaceLinkKey` (flash credentials) (`hub_ncp.c:814`). Join with it unverified |
| Joins, leaves, authorization | `DeviceJoined{kind}`, `DeviceLeft{rejoin}`, `DeviceAuthorized`, `JoinDenied` | **partial**: `0x004D` on a direct join with the rejoin flag; `0x8048` leave indication; joins through routers only via Device_annce; no authorized or denied events | `app_general_events_handler.c:1100`, `:1139` | host: joins from `0x004D` and Device_annce (as ZNP); others unsupported |
| Child table, sleepy delivery | children, `ChildPoll` hints | **partial**: `0x0D14` neighbour pages with relationship and RX-on; no poll events; indirect queue not observable | `custom_diag.c:829` | **done**: child count in `0x0D33`. Poll events not feasible without MAC hooks |
| Device inventory | devices known before adoption | **partial**: `0x0015` dumps the neighbour table | `app_Znc_cmds.c:797` | **done**: `0x0D34` address map, MAC table, flash TCLK IEEEs |
| Remove device | `RemoveDevice{ieee, nwk}` | **yes**: `0x0026` remove device, `0x004C` leave, `0x0047` mgmt leave | `app_Znc_cmds.c:864`, `:876`, `:1466` | host also removes the link key (`0x0D36` op 2) |
| Groups of hub endpoints | `Request::Group` | **yes**: `0x0D12`/`0x0D13` local APS group operations | `app_Znc_cmds.c:595` | none |
| Mgmt LQI, routes, bindings | `coordinator_tables`, network map | **yes**: `0x004E` Mgmt_Lqi, `0x0D14`, `0x0D15`; other Mgmt via raw ZDO | `app_Znc_cmds.c:1411`, `custom_diag.c:829`, `:938` | none |
| Energy scan, channel change | `energy_scan`, `change_channel` | **yes**: `0x004A` Mgmt_NWK_Update_req to 0x0000 (scan ≤ 5) or with 0xFE | `app_Znc_cmds.c:1340` | none |
| TX power | `set_tx_power(dBm)`, range | **partial**: `0x0806`/`0x0807` six-bit MiniMac codes, persisted, not calibrated dBm | `README.md` "TX-power fields" | host maps dBm to codes; `tx_power_range: None` |
| Manufacturer code | `Request::ManufacturerCode` | **yes**: `0x0D16` | `app_Znc_cmds.c:609` | none |
| Green Power | sink/proxy | **partial**: GP proxy basic, `0x0D17` commissioning | `custom_diag.h`, `README.md` | stays firmware-owned; `gp.proxy: true`, no sink |
| Diagnostics | counters, status | **yes**: `0x0D1F` general diagnostics, NPDU/APDU use in every `0x8000` | `custom_diag.c:443` | none |
| NCP firmware update | `fw_update` | **no** in-band; the JN5169 ROM bootloader needs its boot pin | none | `fw_update: None`; use the safe ROM flasher out of band |
| Active scan, PTA | `active_scan`, `coex` | **no** (scan only in router builds) | `app_Znc_cmds.c` (`FULL_FUNC_DEVICE`) | unsupported |

### RF front end and module variants

| Feature | Hub needs | Firmware (stock) | Evidence | Change |
|---|---|---|---|---|
| Module variant known and reported | `NcpInfo.board`, `RadioOps.tx_power_range` | **no**: no notion of the module; `0x0010`/`0x0D0F` say nothing about it | none | **done**: `RF_MODULE` build variants; `0x0D2D` → `0x8D2D` (diagnostic bit 21) and `0x8D30` bytes 57–60 report variant, flags and limits (`rf_module.h`, `rf_module.c`, `hub_ncp.c:331`) |
| PA/LNA front end configured for the module | FEM control on only with a FEM | **wrong for every JN5169 module**: boots with `vAppApiSetHighPowerMode(APP_API_MODULE_HPM05)`, a JN5168-M05 mode, which turns the RFTX/RFRX FEM-control outputs on (disassembly: the same register bits as `vAHI_HighPowerModuleEnable(TRUE, TRUE)`) | `ZigbeeNodeControlBridge/app_start.c:358` (`LEGACY` branch), `app_start.c:232` | **done** in variant builds: NXP's `vAHI_ModuleConfigure()` for JN5169-001-M00/M03 (ETSI, FCC) and M06 (FCC, FEM on); FEM off for modules without one; Aqara ZHWG11LM SKY66112-11 and Ebyte E75 variants. `LEGACY` unchanged |
| TX power limits per module, channel 26 | `set_tx_power` never exceeds the hardware's limits | **no**: compliance limits never set (MiniMac default unlimited), so +10 dBm drive is accepted even into a FEM | `app_ahi_commands.c:215` | **done**: variant limits via `vAppApiSetComplianceLimits` (the MiniMac clamps per channel, ch 26 too); `0x0806` and the persisted record refuse codes above the limit |
| Host cannot reconfigure the front end | – | **no**: `0x0019` switches the module mode unvalidated | `app_Znc_cmds.c:943` | **done** in variant builds: `0x0019` → `INCORRECT_PARAMETERS` |
| Antenna diversity | – | not used | none | none: no supported module has two antenna ports; NXP's table does not enable it |

## Decisions

- **The default image is unchanged** (BIN byte-identical, CI still pins
  `ef565829…`). Everything new is in the `HUB_NCP=1` image, which zigbee-rs-hub
  users flash. Zigbee2MQTT and zigpy users keep the qualified rev18 behaviour.
- **Key export**: this repository removed a TCLK diagnostic and keeps export
  default-off for good reasons: the stock image serves hosts that never need
  keys. A hub that owns the network needs them for backups and migration,
  exactly like EZSP's `getKey`/`exportKey` and Z-Stack's NV reads. The hub
  image therefore includes the existing experimental trusted-serial export
  unchanged, with its nonce guard, which is not authentication. Restore uses
  the same guard. The default image still has no key export.
- **Restore uses public v2395 APIs only**: `ZPS_vSetRestorePoint`,
  `ZPS_vSetNwkStateActive`, `ZPS_vSaveAllZpsRecords`,
  `ZPS_eAplZdoAddAddrMapEntry` and `ZPS_eAplZdoAddReplaceLinkKey`. Their
  order follows NXP's JN5189 coprocessor (`SET_RESTORE_POINT`). Disassembly
  of `libZPSAPL_LEGACY_JN516x.a` confirms that `AddReplaceLinkKey` writes the
  flash credential store when the flash-TCLK feature is on. No private
  symbol, PDM layout or linker wrap was added.
- **What is not claimed**:
  - BackupCapable (diagnostic bit 17) stays clear;
  - APS fragmentation is reserved, not set;
  - RSSI and last hop are reported unknown;
  - restore is marked experimental until the HIL plan passes.

## Phase 2: protocol the `hub-zigate` backend uses

Linux only. The hub image, 115200 Bd, no flow control.
`OwnershipModel::NcpNv`, `BackendKind::Zigate` (new).

| Contract | ZiGate command(s) |
|---|---|
| probe / `--probe` | `0x0D30` (a stock image answers only `0x8000` UNHANDLED: refuse as "not the hub image"), `0x0010` for the stock version string |
| session start | wait for `0x8D3F` or send `0x0D30`; `0x0D31` flags 3; `0x0D33`; unlock + `0x0D22` for the key ID when a network is up; TX power `0x0806` |
| `Request::Aps` | `0x0D32`; terminal from `0x8011`/`0x8012`/`0x8702` by APS counter |
| indications | `0x8D35` → `ApsIndication` (endpoint 0 → ZDO); `0x004D` → `DeviceJoined`; `0x8048` → `DeviceLeft`; `0x8024` / `0x8D33` → network state |
| `Request::Group` | `0x0D12` |
| `Request::PermitJoin` | `0x0049` (target 0xFFFC or a router); time tracked by the host |
| `Request::RemoveDevice` | `0x0026` / `0x004C`, then `0x0D36` op 2 |
| `Request::DeviceInventory` | `0x0D34` tables 0–2, `0x0D14` |
| `Request::ManufacturerCode` | `0x0D16` |
| `form` | `0x0021`, `0x0020`, `0x0024` → `0x8024`, then `0x0D33` |
| `leave_reset` | `0x0012` → `0x8007` + `0x8D3F` |
| `energy_scan`, `change_channel` | `0x004A` |
| `set_tx_power` | `0x0806`/`0x0807` |
| `coordinator_tables` | `0x0D14`, `0x0D15` |
| `zdo_request` | `0x0D32` from endpoint 0 + `0x8D35` |
| `diagnostics` | `0x0D1F`, `0x0D33`, `0x0D2B` |
| `backup_export` | `0x0D33`, `0x0D20`/`0x0D21`, `0x0D22`, `0x0D34` table 2 + `0x0D23` kind 2, `0x0D34` tables 0/1, `0x0D14` |
| `backup_restore` | `0x0012`, unlock, `0x0D37` (reset), unlock, `0x0D38` × devices, `0x0D39`, verify with `0x0D33` + `0x0D22` |
| `install_code_add/remove` | `0x0D36` |
| watchdog keepalive | `0x0D33` |

Capabilities: `max_in_flight 3`, `max_asdu` from HUB_INFO, no fragmentation,
`group_membership`, `radio {energy_scan, channel, tx_power}`,
`backup {export, export_keys, restore}` (restore marked experimental),
`install_codes.keys`, `manufacturer_code`, `gp.proxy`, `diagnostics`,
`route_records: false`, `coex: false`, `fw_update: None`,
`tx_power_range` and `NcpInfo.board` from `0x8D30` bytes 57–60.

## Effort estimate for the `hub-zigate` backend

Sized against `hub-znp` (MT host, NCP-NV ownership, simulator, contract
suite), which this backend resembles most.

| Part | Days |
|---|---|
| `hub-zigate` codec (escaping, XOR, LQI trailer, frame resync) and host (`0x8000` by type, typed responses by token, events) | 2 |
| Simulator of the hub image for `hub_coord::testkit` (session, APS + confirms, passthrough, tables, export, restore) | 4–5 |
| Coordinator worker: session start, ownership, requests, indications, watchdog | 5–6 |
| `NetworkAdmin`: form, leave, scans, channel, TX power, tables, ZDO, diagnostics, backup export and restore, install codes | 4–5 |
| hub-app wiring (feature `zigate`, Linux daemon `backend = "zigate"`, `auto` probe order), docs EN + RU, CI | 2–3 |
| HIL on a ZiGate v1 with the hub image, firmware fixes from it, qualification notes | 3–5 |
| **Total** | **20–26 working days** |

A minimum viable backend (session, APS, passthrough, joins, permit join,
groups, tables, export only) is about 12 days. Restore, install codes and
HIL of restore account for most of the rest.

## Lab status

The hwlab inventory was checked through its CLI. The MCP server was
configured but not exposed to this session.

- No JN5169, ZiGate or JN516x debug probe or ROM-programmer plugin.
- One unidentified CP2102 bridge, which the lab's notes identify as a TI
  CC2652P stick, and one CH340 bridge were not probed.

So: no flash backup, no HIL. The hardware plan is in HUB_NCP_ABI.md
("Hardware qualification plan").
