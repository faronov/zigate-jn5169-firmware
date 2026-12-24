**English** | [Русский](HUB_NCP_ABI.ru.md)

# Hub NCP ABI 1.0 (`HUB_NCP=1` image)

Status: **source, build and host-tested; not hardware-qualified.** No
JN5169 board was available in the lab, so nothing in this document has run
on a radio. Every claim below is either a wire layout that the host tests
check (`tests/host/run.sh`) or a statement about which v2395 API the firmware
calls. What the stack then does on the air still needs HIL ("Hardware
qualification plan" below).

The Hub NCP ABI is an additive serial interface for a host that owns ZCL,
ZDO client traffic, OTA, IAS and the device database itself, the way an
EmberZNet or Z-Stack host does. Its first user is zigbee-rs-hub's planned
`hub-zigate` backend. Stock ZiGate behaviour is left unchanged. Every hub
mode is off after each reset until the host enables it.

## Image

The ABI is compiled only into a separate image:

```sh
HUB_NCP=1 sh scripts/build.sh all
```

`HUB_NCP=1` requires `OCB_KEY_EXPORT_RESTORE_EXPERIMENTAL=1`, which the
wrapper turns on with it, so a hub image always carries the trusted-serial
key export of [`OCB_UART_ABI.md`](OCB_UART_ABI.md). The Makefile refuses
`HUB_NCP=1` without it. The default image is byte-identical with and
without this source change: its BIN SHA-256 stays
`ef565829060fe3899870ee0e9ada0695d2f659324068d6cd283372e46f1ca341`.

Two clean pinned-BA2 builds of the hub image produced:

```
text=269120 data=2104 bss=30589; linker RAM margin=76 bytes
BIN size 271232 bytes (ends 23680 bytes below the flash TCLK sector at 0x48000)
BIN sha256 19d339e78aa438440b0a9f7a5ef06c0bc318d3e18dd774458e6a12b926c91eb9
DIAG capability bitmap 0x00000000001DC60F, DIAG_FW_BUILD_ID=0x011CC53E
hub capability bitmap 0x00003BFF
```

The hub layer adds 8 bytes of state (the stack-record check's 2 fit in padding: bss unchanged). Responses go into
the existing diagnostic TX buffer or the caller's stack.

## Conventions

- ZiGate framing is unchanged: `0x01`, type, length, XOR checksum, payload,
  `0x03`, with `0x02` escaping. Every firmware frame carries one trailing
  LQI byte after the payload. That byte is not counted in the payload
  lengths below.
- All multi-byte integers are **big-endian**.
- Requests 0x0D30…0x0D36 start with `version:u8 (=1)` and `token:u16`.
  The token is echoed in the typed response.
- Requests 0x0D37…0x0D39 use the experimental OCB prefix instead:
  `abi:u8 (=1), schema:u8 (=1), transaction:u32`. They require the 30-second
  unlock (`0x0D20`/`0x0D21`) bound to that transaction.
- A request with the wrong length or (for 0x0D30…0x0D36) the wrong version
  gets only the outer `0x8000` with status `INCORRECT_PARAMETERS` (1). It gets
  no typed response.
- An accepted request gets the outer `0x8000` with status `SUCCESS` (0), then
  its typed response. The `0x8000` of `0x0D32` carries the APS counter in its
  sequence field.
- Unknown opcodes keep their stock handling.

## Command summary

| Request → response | Lengths (req / rsp) | Purpose |
|---|---|---|
| `0x0D30` → `0x8D30` HUB_INFO | 5 / 61 | ABI, build, capabilities, session nonce, IEEE, link, table sizes, RF module variant |
| `0x0D31` → `0x8D31` HUB_SET_MODE | 4 / 5 | passthrough of ZCL and/or ZDO indications |
| `0x0D32` → `0x8D32` HUB_APS_SEND | 22+n / 7 | APS data with explicit addressing, broadcast class, ack, profile check |
| `0x0D33` → `0x8D33` HUB_NET_STATE | 3 / 41 | network parameters, NWK frame counter, table usage |
| `0x0D34` → `0x8D34` HUB_TABLE_PAGE | 5 / 9+11·k | address map, MAC (IEEE) table, flash TCLK IEEEs |
| `0x0D36` → `0x8D36` HUB_LINK_KEY | 28 / 13 | add or remove a device's TC link key (install codes) |
| `0x0D37` → `0x8D37` HUB_RESTORE_CORE | 44 / 16 | EXPERIMENTAL: restore the network into a factory-new coordinator |
| `0x0D38` → `0x8D38` HUB_RESTORE_DEVICE | 33 / 18 | EXPERIMENTAL: restore one device's address and link key |
| `0x0D39` → `0x8D39` HUB_RESTORE_FINISH | 6 / 9 | EXPERIMENTAL: persist and lock |
| unsolicited `0x8D35` HUB_APS_IND | 33+n | an APS indication in passthrough mode |
| unsolicited `0x8D3F` HUB_READY | 9 | once per boot, after the stock `0x8006`/`0x8007` |

Typed statuses of 0x0D30…0x0D36: `0 OK`, `2 INVALID_PARAMETER`,
`3 NOT_READY` (no stored network), `4 STACK_REFUSED` (the ZPS status follows
in the response), `5 TOO_LARGE`, `6 NO_BUFFER` (APDU pool empty).

Restore statuses: the OCB ones (`0 OK`, `1 BAD_VERSION`, `2 LOCKED`) plus
`6 NOT_FACTORY_NEW`, `7 INVALID_PARAMETER` and `8 NOT_RUNNING`.

## 0x0D30 / 0x8D30 HUB_INFO

Request: `version, token:u16, host_abi_major, host_abi_minor`.

| Offset | Field |
|---|---|
| 0 | version (1) |
| 1 | token:u16 |
| 3 | status |
| 4 | hub ABI major (1), 5 minor (0) |
| 6 | diagnostic protocol major (1), 7 minor (2) |
| 8 | SDK build:u16 (2395) |
| 10 | `DIAG_FW_BUILD_ID`:u32 |
| 14 | diagnostic capability bitmap:u64 (bit 20 = this ABI) |
| 22 | hub capability bitmap:u32 (below) |
| 26 | boot nonce:u32: random per boot, the host's session epoch |
| 30 | retained reset reason (as `0x8D2B`; `0x14` = restore reset) |
| 31 | coordinator IEEE:u64 |
| 39 | chip:u16 (`0x5169`) |
| 41 | UART baud:u32 |
| 45 | RTS/CTS flow control on (stock `0x002F`) |
| 46 | APDU size (100: the largest APS payload accepted) |
| 47 | stack's nominal unfragmented payload (`ZPS_u8AplGetMaxPayloadSize`) |
| 48 | table sizes: neighbours, 49 children, 50 routes, 51 address map, 52 MAC table, 53 flash TCLK slots, 54 APS key table, 55 groups |
| 56 | current mode flags |
| 57 | RF module variant (`RF_MODULE`, [RF_MODULE_VARIANTS.md](RF_MODULE_VARIANTS.md)); 0 = `LEGACY` |
| 58 | module flags (bit0 FEM control, bit1 ETSI, bit2 FCC, bit3 NXP table, bit7 legacy HPM05 without limits) |
| 59 | TX limit on channels 11–25:i8 (dBm chip drive), 60 on channel 26:i8 |

Hub capability bits: 0 ZCL passthrough, 1 ZDO passthrough, 2 HUB_APS_SEND,
3 broadcast classes, 4 table pages, 5 link keys, 6 restore core, 7 restore
devices, 8 strict serial length, 9 ready event, 11 persisted-state check
(node state 3, below; and END completes a serial frame only while one is
being received: a stray END never runs the previous command again), 12 a
network resumed at boot is reported up (node state 2) without a host's
`0x0024`, once the stack accepted its start (BDB reports
`BDB_EVENT_INIT_SUCCESS` whatever `ZPS_eAplZdoStartStack()` returned; a
refused start leaves it at 1, and a later refused start brings it back to
1), 13 the stack-record length check (below), the modes off at a stock
host's first command (`0x0D31`) and `0x0806` clamped to the module's limit
([RF_MODULE_VARIANTS.md](RF_MODULE_VARIANTS.md)). Bit 10
is reserved for APS fragmentation, which this image does **not** claim.
Diagnostic bit 17 (BackupCapable) stays clear.

The start report `0x8024`: the stock image sends one per boot (status 4,
already on a network, always), so a failed start (`0xC4`, a join failure)
swallowed a later successful formation of the same boot. This image
latches only a success (0 joined, 1 formed); a failure is sent without
saving records or starting the LED and OTA, and a later success is still
reported. Hosts should not rely on the report alone: HUB_NET_STATE's node
state is authoritative (the zigbee-rs hub reads it every second while a
formation is pending).

At boot, before the stack starts, the image checks the application's
persisted state (PDM record `0x0001`): read status, size, state ranges and
the coordinator role of a running node. Another firmware's record (a
router's, Lumi-Router's) or a corrupt one is not used: the node runs
factory new, reports node state 3 in HUB_NET_STATE and HUB_READY, and
refuses a restore (`HUB_RESTORE_CORE` answers not factory new); the record
stays until the host erases the persistent data (`0x0012`). A network the
host forms clears the state. The application's records (this one, the
endpoint and group tables, the GP tables, the TX power) are read only when
they hold exactly the expected size: NXP's PDM library copies a record's
stored length whatever the buffer's, so another firmware's larger record
would overrun it. A record of another size is not read; for record `0x0001`
that is a rejection (node state 3). The stack's own records (ZPS) are read
inside the stack, at the lengths of this build's tables (the loaders
`vLoadNwkRecord`, `vLoadAplRecord` and `ZPS_vTcInitFlash` use the same size
tables when they save): every PDM read goes through a length check
(`-Wl,--wrap=PDM_eReadDataFromRecord`, `hub_ncp.c`). A stack record
(`0xF000`–`0xF1FF`) stored at another length (another firmware's table
sizes or SDK layout: OpenLumi's standard `COORDINATOR` image, OPDM builds)
is not read, nor any stack record after it, so nothing is copied into a
smaller table and the stack never runs from a mix: the node runs factory
new, reports node state 3, and refuses a start (`0x0024`, status 1) and a
restore until the host erases the persistent data (`0x0012`). An
application record of another size is not read either (above).

While the persisted state is rejected (node state 3, for either reason),
no stack record is written either: every PDM save goes through a hold
(`-Wl,--wrap=PDM_eSaveRecordData`, `hub_ncp.c`). Without it the stack would
overwrite the rejected records at the same boot: `zps_eAplAfInit()` saves
all its records back from RAM at every boot, and the factory-new start
sets the NIB's channel and PAN, which saves the NIB. After a rejected stack
record the hold lasts until the erase (`0x0012`, a reset follows); after a
rejected application record, until a network the host starts
(`ZPS_EVENT_NWK_STARTED`, after which all records are saved). Application
records are saved as before, and the stack's outgoing frame counter
(a PDM bitmap) may still move forward, as at any boot. So the previous
firmware can still read its records after this image refused them.

## 0x0D31 / 0x8D31 HUB_SET_MODE

Request: `version, token:u16, flags`. Flags: bit0 ZCL passthrough, bit1 ZDO
passthrough. Other bits give `INVALID_PARAMETER` and the mode is unchanged.
Response: `version, token, status, flags_now`. The modes are volatile: every
reset clears them. A stock host started after a hub without a reset
(zigpy-zigate, ZHA's, sends none) would inherit them and receive its frames
as `0x8D35`, which it does not know; so the image also clears them at the
first command only a stock host sends: `0x0002` (raw mode), `0x0009`,
`0x0015`, `0x0016`, `0x0022`, `0x0023` and `0x0530` (Zigbee2MQTT starts
with `0x0011` and `0x0002`, zigpy-zigate with `0x0002` and `0x0016`). The
zigbee-rs hub never sends these (its `msg::mode::STOCK_HOST_ONLY`, checked
by its tests), and turns the modes off itself when it stops.

With **ZCL passthrough** on, every APS data indication for a local endpoint
other than Green Power's goes to the host as `0x8D35` and is freed at once.
It does not reach the NXP ZCL library, the typed `0x81xx` formatters or the
legacy raw `0x8002` path. The firmware therefore sends **no** ZCL answer of
its own:

- no Default Responses (stock: `Znc_vSendDataIndicationToHost` sends one);
- no Read Attributes answers for the coordinator's Basic, Identify or Time;
- no OTA server answers (stock: a live OTA server, `ALLOW_ALL`);
- no lossy `TSN + source` deduplication of raw frames.

The host must answer everything a coordinator is expected to answer. The
Time cluster write veto is moot in this mode, because remote writes never
reach the local attribute.

With **ZDO passthrough** on, endpoint-0 indications (responses to the host's
ZDO requests, Device_annce and others) go to the host as `0x8D35` in place
of the typed `0x80xx` frames. The stack has already processed them; ZDO
requests addressed to the coordinator are still answered by ZPS.

Green Power (local endpoint 2, 242 on air) stays with the firmware's GP proxy.

## 0x0D32 / 0x8D32 HUB_APS_SEND

| Offset | Field |
|---|---|
| 0 | version |
| 1 | token:u16 |
| 3 | flags: bit0 APS ack; bit1 fragmentation hint, bit2 extended-timeout hint (both accepted and ignored by ABI 1.0) |
| 4 | destination mode: 1 group, 2 NWK, 3 IEEE, 0x0F broadcast |
| 5 | destination:u64 (group/NWK/broadcast in the low 16 bits, the rest zero) |
| 13 | destination endpoint (ignored for groups) |
| 14 | source endpoint (0 = ZDO) |
| 15 | profile:u16. It must equal the source endpoint's profile (0x0000 for endpoint 0); ZPS takes the profile from the endpoint |
| 17 | cluster:u16 |
| 19 | radius (0 = default) |
| 20 | security: `ZPS_teAplAfSecurityMode` bits (0x02 NWK, 0x01 APS, 0x10 extended nonce, 0x20 wild profile) |
| 21 | payload length n (≤ APDU size, 100) |
| 22 | payload |

Broadcast addresses: `0xFFFF` all, `0xFFFD` RX-on-when-idle, `0xFFFC` routers
and coordinator. Other values give `INVALID_PARAMETER`. The stock `0x0530`
always broadcasts to `0xFFFF`. A NWK destination ≥ `0xFFF8` is invalid; use
mode 0x0F.

Response: `version, token, status, zps_status, aps_counter, max_payload`.

- `aps_counter` (also in the `0x8000` sequence field) is the APS counter ZPS
  assigned. It correlates the later stock events:
  - `0x8012` APS data confirm and `0x8702` confirm failure: local or next-hop
    result;
  - `0x8011` APS ack: `status, dst:u16, dst_ep, cluster:u16, aps_counter`
    (status 0 means delivered).
- `max_payload` is informational. An over-long ASDU is refused by the stack
  (`STACK_REFUSED` with its status).
- A refused request frees its APDU. Nothing is lost from the six-instance pool.
- Only `NOT_READY` (no stored network) is decided by the ABI. While a stored
  network is still starting, ZPS itself refuses.

Terminal rule for a host: acked unicast, terminal on `0x8011` (status 0 →
delivered, else not delivered) or on `0x8702`; unacked unicast, group or
broadcast, terminal on `0x8012` (sent) or `0x8702`. Time out after 60 s as
unknown. The APS counter is 8 bits, so keep fewer than ~100 requests in
flight. ZPS allows 5 APSDE requests at once, 3 of them acked
(`MaxNumSimultaneousApsdeReq`, `…AckReq`).

## 0x8D35 HUB_APS_IND (unsolicited)

| Offset | Field |
|---|---|
| 0 | version (1) |
| 1 | flags: bit0 group, bit1 broadcast (NWK destination ≥ 0xFFF8), bit2 APS ack requested, bit3 frame pending, bit4 payload truncated (never with a 100-byte APDU) |
| 2 | APS status |
| 3 | security status (`eSecurityStatus`: which key secured it) |
| 4 | profile:u16 |
| 6 | cluster:u16 |
| 8 | source endpoint, 9 destination endpoint |
| 10 | source address mode (2 NWK, 3 IEEE), 11 source:u64 |
| 19 | destination address mode (1 group, 2 NWK, 3 IEEE), 20 destination:u64 |
| 28 | RX time:u32 (ZPS ticks) |
| 32 | payload length n |
| 33 | payload |
| trailer | LQI (framing byte) |

v2395's indication carries no RSSI and no MAC last hop; the host reports
them as unknown.

## 0x0D33 / 0x8D33 HUB_NET_STATE

Request: `version, token:u16`. Response:

| Offset | Field |
|---|---|
| 0 | version, 1 token:u16, 3 status |
| 4 | node state: 0 no network, 1 stored network not reported up, 2 up (`ZPS_EVENT_NWK_STARTED` seen, or BDB init resumed the stored network at boot and the stack accepted the start), 3 persisted state rejected (another firmware's or corrupt; erase first) |
| 5 | device type (0 coordinator) |
| 6 | IEEE:u64 |
| 14 | NWK address:u16 |
| 16 | PAN ID:u16 |
| 18 | extended PAN ID:u64 |
| 26 | channel, 27 NWK update ID, 28 active key sequence |
| 29 | NWK outgoing frame counter:u32 (live; JN516x keeps one for all key sets) |
| 33 | permit joining (0/1; ZPS reports no remaining time) |
| 34 | neighbours used, 35 children, 36 address-map entries, 37 flash TCLK entries |
| 38 | NPDUs in use, 39 APDUs in use |
| 40 | mode flags |

## 0x0D34 / 0x8D34 HUB_TABLE_PAGE

Request: `version, token:u16, table, start`. Tables: 0 address map
(NWK ↔ IEEE, 10 entries), 1 MAC table (IEEE of every known device, 36),
2 flash TCLK IEEEs (devices holding a unique TC link key, 70; no keys).
A slot is listed and counted only while its key is readable: after a flash
erase the stack can keep mapping slots to an IEEE whose key is gone.
Response header: `version, token:u16, status, table, total, start, next,
count`, then `count` rows of `index:u8, nwk:u16 (0xFFFF n/a), ieee:u64
(all-FF n/a)`, at most 12 per page. Unused entries are skipped. `next` is
the index to ask for next, `0xFF` at the end. Neighbours and routes keep
their stock pages, `0x0D14` and `0x0D15`.

## 0x0D36 / 0x8D36 HUB_LINK_KEY

Request: `version, token:u16, op, ieee:u64, key[16]`. Op 1 adds or
replaces the device's TC link key (`ZPS_eAplZdoAddReplaceLinkKey`,
`ZPS_APS_UNIQUE_LINK_KEY`). With the flash-TCLK feature on, this stores it in
the flash credential area (disassembly: `zps_eAddCredToFlash`). Op 2 removes
it (`ZPS_eAplZdoRemoveLinkKey`). The host derives an install code's key
itself (MMO hash). Response: `version, token, status, zps_status, ieee`.
The key copy is wiped.

## Backup with this image

All reads, no reset, network keeps running:

1. `0x0D33` for the network parameters and the live NWK frame counter.
2. `0x0D20`/`0x0D21` unlock, then `0x0D22` SECRET_CORE: network key and
   sequence, NWK outgoing counter, global TC link key with its APS counters.
3. `0x0D34` table 2 for the IEEEs with unique link keys, then `0x0D23`
   LINK_KEY kind 2 per slot for the key (no per-key counters in v2395).
4. `0x0D34` tables 0 and 1 and the stock neighbour page `0x0D14`
   (relationship 1 = child) for addresses and children.

## Restore with this image (EXPERIMENTAL)

Restore only ever writes into a factory-new coordinator:

1. Erase: stock `0x0012`. The device resets and reports `0x8007`
   (factory new), then `0x8D3F`.
2. Unlock (`0x0D20`, `0x0D21`).
3. `0x0D37` RESTORE_CORE:

   | Offset | Field |
   |---|---|
   | 0 | abi (1), 1 schema (1), 2 transaction:u32 |
   | 6 | PAN ID:u16 |
   | 8 | extended PAN ID:u64 |
   | 16 | channel (11–26), 17 NWK update ID, 18 key sequence |
   | 19 | network key[16] |
   | 35 | NWK outgoing frame counter:u32 (the host adds its margin) |
   | 39 | APS outgoing frame counter:u32 (the host adds its margin) |
   | 43 | flags: bit0 reset after commit |

   The firmware refuses with `NOT_FACTORY_NEW` if a network is stored
   (`E_RUNNING` or `bbdbNodeIsOnANetwork`) and validates the parameters. It
   then:

   - applies `ZPS_vSetRestorePoint()`: the persisted NIB (keeping the node's
     own capability and MAC fields), the active key in security set 0 and
     set 1 invalid, TC address = own IEEE, the NWK counter, no neighbour,
     address-map or key-table entries;
   - raises the NWK counter to the floor if the stack kept a lower one;
   - zeroes the incoming NWK counters (a new trust center has seen nothing);
   - raises the global TC key's and the key-pair table's APS outgoing
     counters to the floor, never lowering them;
   - sets the APS channel mask and extended PAN ID;
   - calls `ZPS_vSetNwkStateActive()` and `ZPS_vSaveAllZpsRecords()`;
   - saves the application record as a running coordinator.

   This sequence follows NXP's own JN5189 coprocessor (`SET_RESTORE_POINT`,
   `SET_NWK_STATE_ACTIVE`, `ZPS_SAVE_ALL_RECORDS`). Response: prefix, status,
   NWK counter applied:u32, APS counter applied:u32, notes (bit0 = the
   coordinator kept its own IEEE). With flag bit0 the device then resets
   (reason `0x14`) and boots into the restored network (`0x8006`, `0x8024`,
   `0x8D3F`).
4. Unlock again (the reset dropped it). Then `0x0D38` RESTORE_DEVICE per
   device: `prefix, ieee:u64, nwk:u16, flags (bit0 has key, bit1 child),
   key[16]`. It adds the address-map entry (`ZPS_eAplZdoAddAddrMapEntry`)
   and the unique TC link key (`ZPS_eAplZdoAddReplaceLinkKey` → flash
   credentials). Response: prefix, status, `ieee`, notes (bit0 address map
   full or no address, bit1 key refused, bit2 child demoted), map status,
   key status.
5. `0x0D39` RESTORE_FINISH: saves all ZPS records, locks. Response: prefix,
   status, flash TCLK entries, address-map entries.

### Restore limits

- **IEEE**: the coordinator keeps its own IEEE (note bit0). Devices that use
  a unique TC link key address the trust center by the old IEEE, so APS
  link-key traffic to them needs the old IEEE. Restoring onto the same
  ZiGate, or one whose IEEE matches the backup, has no such gap. IEEE
  override would change the MAC PIB and is not implemented.
- **Flash TCLK counters**: v2395 stores the per-device unique keys without
  APS frame counters that an application could set. Restored keys start
  with the stack's own counters, while the global TC key and the key-pair
  table get the floor.
- **Children**: no public v2395 API restores a child-table entry (note
  bit2). End-device children of the coordinator rejoin on their next poll
  failure. Routers keep their own children.
- **Address map**: only 10 entries. Others are relearnt from traffic and
  announcements (note bit0).
- **No atomic rollback**: a failure part-way leaves a partial network. The
  recovery is always `0x0012` erase and a new restore. The host must never
  restore over a network it has not backed up.
- **Unqualified**: `ZPS_vSetRestorePoint` on a factory-new JN5169
  coordinator, the boot into the restored network and rejoins against
  restored keys have not run on hardware.

## Robustness changes in the hub image

- **Strict frame length**: a frame whose data bytes do not match its length
  field is dropped. Stock firmware checks only the XOR over the declared
  length, so a short frame can complete with stale bytes from an earlier one.
- **Session nonce**: `0x8D3F` and `0x8D30` carry a per-boot random value, so
  the host detects a reset even if it missed the restart frames.

The 8-bit XOR checksum and the unconfirmed destructive commands (`0x0011`
reset, `0x0012` erase) are unchanged. A host should identify the radio
before sending other protocols' probe bytes to it.

## Security

The trust boundary is possession of the local UART, as for EZSP and Z-Stack
NCPs. The unlock of `OCB_UART_ABI.md` is an accidental-invocation guard, not
authentication. Restore and key export require it; key writes for install
codes (`0x0D36`) do not, as the stock `0x0028` and `0x0022` do not. Key
copies on the stack are wiped after use. The default image contains none of
this.

## Verification done

- `tests/host/run.sh` compiles the firmware's `hub_ncp.c` unchanged with the
  host compiler, against the same SDK headers, defines and generated
  configuration. It runs 427 checks of every layout, length, validation path,
  APDU ownership, broadcast class, the restore bookkeeping and the counter
  floors. CI runs it after the hub build.
- `scripts/check.sh` pins the invariants:
  - the hub image is default-off and requires experimental key export;
  - bit 17 stays clear and fragmentation is not claimed;
  - GP is excluded from passthrough and the passthrough hook sits before
    endpoint routing;
  - refused APDUs are freed and keys wiped;
  - restore is unlock-gated and never runs over a network;
  - every opcode is documented and the image ends below the flash TCLK
    sector.

## Hardware qualification plan

On a ZiGate v1 (JN5169) with a sniffer:

1. Boot: `0x8007`/`0x8006` then `0x8D3F`; `0x0D30` fields; a second boot
   changes the nonce.
2. Passthrough: a Read Attributes to endpoint 1 yields `0x8D35` and **no**
   default response or answer on air; OTA Query Next Image gets no answer
   from the firmware.
3. `0x0D32`: acked unicast → `0x8011` status 0 with the same APS counter;
   to a powered-off device → `0x8011`/`0x8702` failure; `0xFFFC` broadcast
   seen with that destination on air; profile mismatch refused locally.
4. Backup of a formed network with joined Z3.0 devices, erase, restore onto
   the same stick: network up on the same PAN, extended PAN ID, channel and
   key; NWK counter on air above the backup's; routers and sleepy devices
   keep working without re-pairing; a TC rejoin of a device with a unique
   key succeeds.
5. Restore onto a second ZiGate (other IEEE): the same, and record what
   breaks for unique-key devices.
6. RAM: stack low-water mark after a long passthrough burst.
