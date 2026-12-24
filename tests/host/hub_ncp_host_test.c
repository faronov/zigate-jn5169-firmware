/*
 * Host test of the Hub NCP ABI (app/Source/ZigbeeNodeControlBridge/hub_ncp.c).
 *
 * Compiles the firmware's hub_ncp.c unchanged against the JN-SW-4170 v2395
 * headers on the build host, with the ZPS/PDUM/PDM/serial calls it makes
 * replaced by the fakes below. Each test checks the exact wire layout of
 * docs/HUB_NCP_ABI.md and what reached the (fake) stack. This is not
 * hardware qualification: it proves framing, parsing, validation, APDU
 * ownership and the restore bookkeeping, not the radio or ZPS behaviour.
 *
 * Run: tests/host/run.sh (after a HUB_NCP=1 build generated zps_gen.h).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <jendefs.h>
#include "SerialLink.h"
#include "app_common.h"
#include "PDM.h"
#include "PDM_IDs.h"
#include "pdum_apl.h"
#include "pdum_nwk.h"
#include "pdum_gen.h"
#include "zps_apl.h"
#include "zps_apl_zdo.h"
#include "zps_apl_aib.h"
#include "zps_apl_af.h"
#include "zps_nwk_nib.h"
#include "zps_nwk_sec.h"
#include "zps_nwk_pub.h"
#include "bdb_api.h"
#include "ZTimer.h"
#include "AHI_AES.h"
#include "rnd_pub.h"
#include "zcl_options.h"
#include "custom_diag.h"
#include "ocb_experimental.h"
#include "zigate_apdu_diag.h"
#include "hub_ncp.h"

/* ------------------------------------------------------------------------ */
/* Test framework                                                           */
/* ------------------------------------------------------------------------ */

static int g_failures;
static int g_checks;
static const char *g_test = "";

#define CHECK(cond) do { g_checks++; if (!(cond)) { g_failures++; \
    fprintf(stderr, "FAIL %s:%d [%s] %s\n", __FILE__, __LINE__, g_test, #cond); } } while (0)
#define CHECK_EQ(a, b) do { unsigned long long _a = (unsigned long long)(a), \
    _b = (unsigned long long)(b); g_checks++; if (_a != _b) { g_failures++; \
    fprintf(stderr, "FAIL %s:%d [%s] %s == %s (0x%llx != 0x%llx)\n", __FILE__, \
            __LINE__, g_test, #a, #b, _a, _b); } } while (0)

/* ------------------------------------------------------------------------ */
/* Captured serial frames                                                   */
/* ------------------------------------------------------------------------ */

typedef struct { uint16 type; uint16 len; uint8 data[300]; uint8 lqi; } Frame;
static Frame g_frames[16];
static int g_nframes;

PUBLIC void vSL_WriteMessage(uint16 u16Type, uint16 u16Length,
                             const uint8 *pu8Data, uint8 u8LinkQuality)
{
    if (g_nframes < 16) {
        g_frames[g_nframes].type = u16Type;
        g_frames[g_nframes].len = u16Length;
        memcpy(g_frames[g_nframes].data, pu8Data, u16Length);
        g_frames[g_nframes].lqi = u8LinkQuality;
    }
    g_nframes++;
}

static uint16 be16(const uint8 *p) { return (uint16)((p[0] << 8) | p[1]); }
static uint32 be32(const uint8 *p) { return ((uint32)be16(p) << 16) | be16(p + 2); }
static uint64 be64(const uint8 *p) { return ((uint64)be32(p) << 32) | be32(p + 4); }
static void put16(uint8 *p, uint16 v) { p[0] = (uint8)(v >> 8); p[1] = (uint8)v; }
static void put32(uint8 *p, uint32 v) { put16(p, (uint16)(v >> 16)); put16(p + 2, (uint16)v); }
static void put64(uint8 *p, uint64 v) { put32(p, (uint32)(v >> 32)); put32(p + 4, (uint32)v); }

/* The outer 0x8000: status, seq, type, request_sent, aps_seq, npdu, apdu. */
static void check_outer(const Frame *f, uint16 type, uint8 status)
{
    CHECK_EQ(f->type, E_SL_MSG_STATUS);
    CHECK_EQ(f->len, 8);
    CHECK_EQ(f->data[0], status);
    CHECK_EQ(be16(&f->data[2]), type);
}

/* ------------------------------------------------------------------------ */
/* Fake stack state                                                         */
/* ------------------------------------------------------------------------ */

#define IEEE_SELF   0xAAAAAAAA00000001ULL
#define IEEE_DEV    0xBBBBBBBB000000A1ULL
#define NT_SIZE     4
#define MAP_SIZE    4
#define MAC_SIZE    6

static ZPS_tsNwkNib            g_nib;
static ZPS_tsNwkActvNtEntry    g_nt[NT_SIZE];
static uint16                  g_mapNwk[MAP_SIZE];
static uint16                  g_mapLookup[MAP_SIZE];
static uint64                  g_mac[MAC_SIZE];
static uint32                  g_inFc[NT_SIZE];
static ZPS_tsNwkSecMaterialSet g_secMat[2];
static ZPS_tsAplAib            g_aib;
static ZPS_tsAplApsKeyDescriptorEntry g_tcKey, g_keyTable[1];
static ZPS_tsAplApsKeyDescriptorTable g_keyPairTable;
static ZPS_tsAplApsmeAIBGroupTable    g_groupTable;
static uint64                  g_flashTclk[ZNC_MAX_TCLK_DEVICES];
/* Slots whose credential is gone (the flash sector erased, the mapping kept). */
static bool_t                  g_flashNoKey[ZNC_MAX_TCLK_DEVICES];
static bool_t                  g_permitJoin;

/* Globals the firmware owns elsewhere. */
bool_t bCtrlFlow;
bool_t bResetIssued;
uint8  u8ResetReason;
uint8  u8IdTimer = 7;
tsZllState sZllState;
tsBDB sBDB;
struct pdum_tsAPdu_tag { int unused; };
const struct pdum_tsAPdu_tag pdum_apduZDP;

/* APDU pool of 2, payload 100 bytes like the zpscfg. */
static pdum_tsAPduInstance g_apdu[2];
static uint8 g_apduStore[2][100];
static bool_t g_apduUsed[2];
static int g_apduFrees;

static uint8  g_diagTx[DIAG_TX_BUFFER_SIZE];
static uint8  g_bootReason = DIAG_RESET_REASON_HOST_RESET;
static bool_t g_unlocked;
static uint32 g_unlockTxn;
static int    g_lockCalls;

/* What reached the stack. */
static struct {
    const char *fn; uint32 clEpEp; uint64 dst; uint16 secRad; int bcast; uint8 status;
    uint8 payload[100]; uint16 len;
} g_tx;
static ZPS_tsAfRestorePointStruct g_restore;
static uint8 g_restoreKey[16];
static bool_t g_restoreSetsFc = TRUE;
static int g_restoreCalls, g_saveCalls, g_activeCalls, g_pdmSaves, g_timerStarts;
static uint32 g_chanMask; static uint64 g_useEpid;
static uint64 g_linkKeyIeee; static uint8 g_linkKey[16]; static int g_linkKeyAdds, g_linkKeyRemoves;
static uint8 g_linkKeyStatus;
static uint16 g_mapAddNwk; static uint64 g_mapAddIeee; static bool_t g_mapAddResult = TRUE;

static void reset_fakes(void)
{
    int i;
    memset(&g_nib, 0, sizeof g_nib);
    memset(g_nt, 0, sizeof g_nt);
    for (i = 0; i < MAP_SIZE; i++) { g_mapNwk[i] = 0xFFFF; g_mapLookup[i] = 0xFFFF; }
    memset(g_mac, 0xFF, sizeof g_mac);
    memset(g_inFc, 0xAA, sizeof g_inFc);
    memset(g_secMat, 0, sizeof g_secMat);
    g_nib.sTblSize.u16NtActv = NT_SIZE;
    g_nib.sTblSize.u8ChildTable = 10;
    g_nib.sTblSize.u16Rt = 70;
    g_nib.sTblSize.u16AddrMap = MAP_SIZE;
    g_nib.sTblSize.u16MacAddTableSize = MAC_SIZE;
    g_nib.sTblSize.u8SecMatSet = 2;
    g_nib.sTbl.psNtActv = g_nt;
    g_nib.sTbl.pu16AddrMapNwk = g_mapNwk;
    g_nib.sTbl.pu16AddrLookup = g_mapLookup;
    g_nib.sTbl.pu64AddrExtAddrMap = g_mac;
    g_nib.sTbl.pu32InFCSet = g_inFc;
    g_nib.sTbl.psSecMatSet = g_secMat;
    g_nib.sTbl.u32OutFC = 5000;
    g_nib.sPersist.u8CapabilityInformation = 0x8F;
    g_nib.sPersist.u16VsPanId = 0x1234;
    g_nib.sPersist.u64ExtPanId = 0x1111222233334444ULL;
    g_nib.sPersist.u8VsChannel = 11;
    g_nib.sPersist.u8UpdateId = 3;
    g_nib.sPersist.u8ActiveKeySeqNumber = 1;

    memset(&g_aib, 0, sizeof g_aib);
    memset(&g_tcKey, 0, sizeof g_tcKey);
    memset(g_keyTable, 0, sizeof g_keyTable);
    g_tcKey.u32OutgoingFrameCounter = 700;
    g_keyTable[0].u32OutgoingFrameCounter = 9;
    g_keyPairTable.psAplApsKeyDescriptorEntry = g_keyTable;
    g_keyPairTable.u16SizeOfKeyDescriptorTable = 1;
    g_groupTable.u32SizeOfGroupTable = 5;
    g_aib.psAplDeviceKeyPairTable = &g_keyPairTable;
    g_aib.psAplDefaultTCAPSLinkKey = &g_tcKey;
    g_aib.psAplApsmeGroupTable = &g_groupTable;
    g_aib.u8KeyType = 2;

    memset(g_flashTclk, 0xFF, sizeof g_flashTclk);
    memset(g_flashNoKey, 0, sizeof g_flashNoKey);
    g_permitJoin = FALSE;
    memset(&sZllState, 0, sizeof sZllState);
    sZllState.eState = FACTORY_NEW;
    sZllState.eNodeState = E_STARTUP;
    memset(&sBDB, 0, sizeof sBDB);
    bResetIssued = FALSE; u8ResetReason = 0; bCtrlFlow = FALSE;

    memset(g_apduUsed, 0, sizeof g_apduUsed);
    g_apduFrees = 0;
    g_unlocked = FALSE; g_unlockTxn = 0; g_lockCalls = 0;
    memset(&g_tx, 0, sizeof g_tx);
    memset(&g_restore, 0, sizeof g_restore);
    g_restoreCalls = g_saveCalls = g_activeCalls = g_pdmSaves = g_timerStarts = 0;
    g_chanMask = 0; g_useEpid = 0;
    g_linkKeyIeee = 0; g_linkKeyAdds = g_linkKeyRemoves = 0; g_linkKeyStatus = ZPS_E_SUCCESS;
    g_mapAddNwk = 0; g_mapAddIeee = 0; g_mapAddResult = TRUE;
    g_nframes = 0;
}

/* ------------------------------------------------------------------------ */
/* Stubs (signatures come from the SDK headers included above)              */
/* ------------------------------------------------------------------------ */

PUBLIC uint8 *CUSTOMDIAG_pu8SharedTxBuffer(void) { return g_diagTx; }
PUBLIC uint8 CUSTOMDIAG_u8BootResetReason(void) { return g_bootReason; }
PUBLIC bool_t OCBEXP_bIsUnlocked(uint32 t) { return g_unlocked && t == g_unlockTxn; }
PUBLIC void OCBEXP_vLock(void) { g_unlocked = FALSE; g_lockCalls++; }
PUBLIC uint8 u8GetApduUse(void) { return (uint8)(g_apduUsed[0] + g_apduUsed[1]); }
PUBLIC uint8 PDUM_u8GetNpduUse(void) { return 1; }
PUBLIC uint32 RND_u32GetRand(uint32 lo, uint32 hi) { (void)lo; (void)hi; return 0xC0FFEE01UL; }

PUBLIC PDM_teStatus PDM_eSaveRecordData(uint16 id, void *p, uint16 n)
{ (void)p; (void)n; if (id == PDM_ID_APP_ZLL_CMSSION) g_pdmSaves++; return PDM_E_STATUS_OK; }

/* One stored record, read as libPDM_EEPROM does: the stored length is
 * copied whatever the buffer's length (iPDM_ReadDataWithIdFromFileSystem). */
static uint16 g_pdmRecId = 0xFFFF;
static uint16 g_pdmRecLen;
static uint8  g_pdmRec[512];
PUBLIC bool_t PDM_bDoesDataExist(uint16 id, uint16 *len)
{ if (id != g_pdmRecId) return FALSE; *len = g_pdmRecLen; return TRUE; }
PUBLIC PDM_teStatus PDM_eReadDataFromRecord(uint16 id, void *p, uint16 n, uint16 *read)
{
    if (id != g_pdmRecId || n == 0) { *read = 0; return PDM_E_STATUS_INVLD_PARAM; }
    memcpy(p, g_pdmRec, g_pdmRecLen);
    *read = g_pdmRecLen;
    return PDM_E_STATUS_OK;
}

/* The firmware links hub_ncp.c's __wrap_PDM_eReadDataFromRecord in place
 * of every PDM_eReadDataFromRecord call (-Wl,--wrap); here the wrapper is
 * called directly and its __real_ is the fake above. */
static int g_realReads;
PUBLIC PDM_teStatus __real_PDM_eReadDataFromRecord(uint16 id, void *p, uint16 n, uint16 *read)
{ g_realReads++; return PDM_eReadDataFromRecord(id, p, n, read); }
PUBLIC PDM_teStatus __wrap_PDM_eReadDataFromRecord(uint16 id, void *p, uint16 n, uint16 *read);
static int g_realSaves;
PUBLIC PDM_teStatus __real_PDM_eSaveRecordData(uint16 id, void *p, uint16 n)
{ g_realSaves++; return PDM_eSaveRecordData(id, p, n); }
PUBLIC PDM_teStatus __wrap_PDM_eSaveRecordData(uint16 id, void *p, uint16 n);

PUBLIC PDUM_thAPduInstance PDUM_hAPduAllocateAPduInstance(PDUM_thAPdu h)
{
    int i; (void)h;
    for (i = 0; i < 2; i++) if (!g_apduUsed[i]) {
        g_apduUsed[i] = TRUE; g_apdu[i].au8Storage = g_apduStore[i];
        g_apdu[i].u16Size = 0; return (PDUM_thAPduInstance)&g_apdu[i];
    }
    return PDUM_INVALID_HANDLE;
}
PUBLIC PDUM_teStatus PDUM_eAPduFreeAPduInstance(PDUM_thAPduInstance h)
{ int i; for (i = 0; i < 2; i++) if (h == (PDUM_thAPduInstance)&g_apdu[i]) g_apduUsed[i] = FALSE;
  g_apduFrees++; return PDUM_E_OK; }
PUBLIC void *PDUM_pvAPduInstanceGetPayload(PDUM_thAPduInstance h)
{ return ((pdum_tsAPduInstance *)h)->au8Storage; }
PUBLIC uint16 PDUM_u16APduInstanceGetPayloadSize(PDUM_thAPduInstance h)
{ return ((pdum_tsAPduInstance *)h)->u16Size; }
PUBLIC PDUM_teStatus PDUM_eAPduInstanceSetPayloadSize(PDUM_thAPduInstance h, uint16 n)
{ if (n > 100) return PDUM_E_BAD_PARAM; ((pdum_tsAPduInstance *)h)->u16Size = n; return PDUM_E_OK; }
PUBLIC uint16 PDUM_u16APduGetSize(PDUM_thAPdu h) { (void)h; return 100; }

static int g_aplHandle, g_nwkHandle;
PUBLIC void *ZPS_pvAplZdoGetAplHandle(void) { return &g_aplHandle; }
PUBLIC void *zps_pvAplZdoGetNwkHandle(void *apl) { (void)apl; return &g_nwkHandle; }
PUBLIC ZPS_tsNwkNib *ZPS_psNwkNibGetHandle(void *nwk) { (void)nwk; return &g_nib; }
PUBLIC ZPS_tsAplAib *zps_psAplAibGetAib(void *apl) { (void)apl; return &g_aib; }
PUBLIC uint16 ZPS_u16NwkNibGetMacPanId(void *n) { (void)n; return g_nib.sPersist.u16VsPanId; }
PUBLIC uint16 ZPS_u16NwkNibGetNwkAddr(void *n) { (void)n; return 0x0000; }
PUBLIC uint64 ZPS_u64NwkNibGetEpid(void *n) { (void)n; return g_nib.sPersist.u64ExtPanId; }
PUBLIC uint64 ZPS_u64NwkNibGetExtAddr(void *n) { (void)n; return IEEE_SELF; }
PUBLIC uint64 ZPS_u64NwkNibGetMappedIeeeAddr(void *n, uint16 i)
{ (void)n; return i < MAC_SIZE ? g_mac[i] : 0xFFFFFFFFFFFFFFFFULL; }
PUBLIC uint16 ZPS_u16NwkNibFindNwkAddr(void *n, uint64 ieee)
{ (void)n; return ieee == IEEE_DEV ? 0x4321 : 0xFFFE; }
PUBLIC uint64 ZPS_u64GetFlashMappedIeeeAddress(uint16 i) { return g_flashTclk[i]; }
PUBLIC bool_t zps_bGetFlashCredential(uint64 ieee, AESSW_Block_u *k, uint16 *idx,
                                      bool_t tc, bool_t upd)
{
    uint16 i;
    (void)tc; (void)upd;
    for (i = 0; i < ZNC_MAX_TCLK_DEVICES; i++)
    {
        if (g_flashTclk[i] == ieee && !g_flashNoKey[i])
        {
            memset(k, 0x5A, sizeof *k);
            *idx = i;
            return TRUE;
        }
    }
    return FALSE;
}
PUBLIC uint8 ZPS_u8AplGetMaxPayloadSize(void *a, uint16 d) { (void)a; (void)d; return 82; }
PUBLIC bool_t ZPS_vNwkGetPermitJoiningStatus(void *n) { (void)n; return g_permitJoin; }
PUBLIC uint8 zps_u8AplZdoGetRadioChannel(void *a) { (void)a; return g_nib.sPersist.u8VsChannel; }
PUBLIC void ZPS_vSetNwkStateActive(void *n) { (void)n; g_activeCalls++; }
PUBLIC void zps_vSaveAllZpsRecords(void *a) { (void)a; g_saveCalls++; }
PUBLIC ZTIMER_teStatus ZTIMER_eStart(uint8 id, uint32 t)
{ (void)t; if (id == u8IdTimer) g_timerStarts++; return E_ZTIMER_OK; }
PUBLIC ZPS_teStatus zps_eAplAibSetApsChannelMask(void *a, uint32 m) { (void)a; g_chanMask = m; return 0; }
PUBLIC ZPS_teStatus zps_eAplAibSetApsUseExtendedPanId(void *a, uint64 e) { (void)a; g_useEpid = e; return 0; }

PUBLIC void ZPS_vSetRestorePoint(ZPS_tsAfRestorePointStruct *p)
{
    g_restore = *p;
    memcpy(g_restoreKey, p->psSecMatSet[0].au8Key, 16);
    g_restoreCalls++;
    /* Like the stack: the restore point carries the NWK outgoing counter
     * (unless a test models a stack that ignores it). */
    if (g_restoreSetsFc) g_nib.sTbl.u32OutFC = p->u32OutgoingFrameCounter;
    g_nib.sPersist = p->sPersist;
}

PUBLIC bool_t ZPS_bNwkNibAddrMapAddEntry(void *n, uint16 nwk, uint64 ieee, bool_t chk)
{ (void)n; (void)chk; g_mapAddNwk = nwk; g_mapAddIeee = ieee; return g_mapAddResult; }

PUBLIC ZPS_teStatus zps_eAplZdoAddReplaceLinkKey(void *a, uint64 ieee, uint8 key[ZPS_SEC_KEY_LENGTH],
                                                 ZPS_teApsLinkKeyType t)
{ (void)a; (void)t; g_linkKeyIeee = ieee; memcpy(g_linkKey, key, 16); g_linkKeyAdds++; return g_linkKeyStatus; }
PUBLIC ZPS_teStatus zps_eAplZdoRemoveLinkKey(void *a, uint64 ieee)
{ (void)a; g_linkKeyIeee = ieee; g_linkKeyRemoves++; return ZPS_E_SUCCESS; }

PUBLIC ZPS_teStatus zps_eAplAfGetSimpleDescriptor(void *a, uint8 ep, ZPS_tsAplAfSimpleDescriptor *d)
{
    (void)a;
    memset(d, 0, sizeof *d);
    if (ep == 1) { d->u16ApplicationProfileId = 0x0104; return ZPS_E_SUCCESS; }
    if (ep == 242) { d->u16ApplicationProfileId = 0xA1E0; return ZPS_E_SUCCESS; }
    return ZPS_APL_APS_E_INVALID_PARAMETER;
}

static uint8 g_stackStatus = ZPS_E_SUCCESS;
static ZPS_teStatus record_tx(const char *fn, PDUM_thAPduInstance h, uint32 c, uint64 dst,
                              uint16 sr, int bcast, uint8 *seq)
{
    g_tx.fn = fn; g_tx.clEpEp = c; g_tx.dst = dst; g_tx.secRad = sr; g_tx.bcast = bcast;
    g_tx.len = PDUM_u16APduInstanceGetPayloadSize(h);
    memcpy(g_tx.payload, PDUM_pvAPduInstanceGetPayload(h), g_tx.len);
    if (g_stackStatus != ZPS_E_SUCCESS) return g_stackStatus;
    *seq = 0x5A;
    /* The stack owns an accepted APDU (frees it after the confirm). */
    {
        int i; for (i = 0; i < 2; i++) if (h == (PDUM_thAPduInstance)&g_apdu[i]) g_apduUsed[i] = FALSE;
    }
    return ZPS_E_SUCCESS;
}
PUBLIC ZPS_teStatus zps_eAplAfUnicastAckDataReq(void *a, PDUM_thAPduInstance h, uint32 c, uint16 d, uint16 sr, uint8 *s)
{ (void)a; return record_tx("ucast_ack", h, c, d, sr, -1, s); }
PUBLIC ZPS_teStatus zps_eAplAfUnicastDataReq(void *a, PDUM_thAPduInstance h, uint32 c, uint16 d, uint16 sr, uint8 *s)
{ (void)a; return record_tx("ucast", h, c, d, sr, -1, s); }
PUBLIC ZPS_teStatus zps_eAplAfUnicastIeeeAckDataReq(void *a, PDUM_thAPduInstance h, uint32 c, uint64 *d, uint16 sr, uint8 *s)
{ (void)a; return record_tx("ieee_ack", h, c, *d, sr, -1, s); }
PUBLIC ZPS_teStatus zps_eAplAfUnicastIeeeDataReq(void *a, PDUM_thAPduInstance h, uint32 c, uint64 *d, uint16 sr, uint8 *s)
{ (void)a; return record_tx("ieee", h, c, *d, sr, -1, s); }
PUBLIC ZPS_teStatus zps_eAplAfGroupDataReq(void *a, PDUM_thAPduInstance h, uint32 c, uint16 g, uint16 sr, uint8 *s)
{ (void)a; return record_tx("group", h, c, g, sr, -1, s); }
PUBLIC ZPS_teStatus zps_eAplAfBroadcastDataReq(void *a, PDUM_thAPduInstance h, uint32 c, ZPS_teAplAfBroadcastMode m, uint16 sr, uint8 *s)
{ (void)a; return record_tx("bcast", h, c, 0, sr, (int)m, s); }

/* ------------------------------------------------------------------------ */
/* Helpers                                                                  */
/* ------------------------------------------------------------------------ */

static void make_running(void)
{
    sZllState.eState = NOT_FACTORY_NEW;
    sZllState.eNodeState = E_RUNNING;
    sBDB.sAttrib.bbdbNodeIsOnANetwork = TRUE;
    {
        ZPS_tsAfEvent ev; memset(&ev, 0, sizeof ev);
        ev.eType = ZPS_EVENT_NWK_STARTED;
        HUBNCP_vObserveStackEvent(&ev);
    }
}

static void cmd(uint16 type, const uint8 *p, uint16 n)
{
    g_nframes = 0;
    CHECK(HUBNCP_bHandleCommand(type, n, p));
}

static uint16 aps_req(uint8 *r, uint8 flags, uint8 mode, uint64 dst, uint8 dep, uint8 sep,
                      uint16 prof, uint16 cl, const uint8 *pl, uint8 n)
{
    r[0] = 1; put16(&r[1], 0xBEEF); r[3] = flags; r[4] = mode; put64(&r[5], dst);
    r[13] = dep; r[14] = sep; put16(&r[15], prof); put16(&r[17], cl);
    r[19] = 0; r[20] = ZPS_E_APL_AF_SECURE_NWK; r[21] = n; memcpy(&r[22], pl, n);
    return (uint16)(22 + n);
}

/* ------------------------------------------------------------------------ */
/* Tests                                                                    */
/* ------------------------------------------------------------------------ */

static void test_ready(void)
{
    g_test = "ready";
    reset_fakes();
    HUBNCP_vBoot();
    CHECK_EQ(g_nframes, 1);
    CHECK_EQ(g_frames[0].type, E_SL_MSG_HUB_READY);
    CHECK_EQ(g_frames[0].len, HUBNCP_READY_LEN);
    CHECK_EQ(g_frames[0].data[0], 1);
    CHECK_EQ(g_frames[0].data[1], HUBNCP_ABI_MAJOR);
    CHECK_EQ(g_frames[0].data[2], HUBNCP_ABI_MINOR);
    CHECK_EQ(be32(&g_frames[0].data[3]), 0xC0FFEE01UL);
    CHECK_EQ(g_frames[0].data[7], DIAG_RESET_REASON_HOST_RESET);
    CHECK_EQ(g_frames[0].data[8], HUBNCP_NODE_NO_NETWORK);
}

static void test_unknown_type(void)
{
    uint8 r[1] = {0};
    g_test = "dispatch";
    reset_fakes();
    CHECK(!HUBNCP_bHandleCommand(0x0D2F, 1, r));
    CHECK(!HUBNCP_bHandleCommand(0x0D3A, 1, r));
    CHECK(!HUBNCP_bHandleCommand(0x0530, 1, r));
    CHECK_EQ(g_nframes, 0);
}

static void test_info(void)
{
    uint8 r[5] = {1, 0x12, 0x34, 1, 0};
    const uint8 *d;
    g_test = "info";
    reset_fakes();
    HUBNCP_vBoot();
    cmd(E_SL_MSG_HUB_INFO_REQ, r, 4);
    CHECK_EQ(g_nframes, 1);
    check_outer(&g_frames[0], E_SL_MSG_HUB_INFO_REQ, E_SL_MSG_STATUS_INCORRECT_PARAMETERS);

    cmd(E_SL_MSG_HUB_INFO_REQ, r, 5);
    CHECK_EQ(g_nframes, 2);
    check_outer(&g_frames[0], E_SL_MSG_HUB_INFO_REQ, E_SL_MSG_STATUS_SUCCESS);
    CHECK_EQ(g_frames[1].type, E_SL_MSG_HUB_INFO_RSP);
    CHECK_EQ(g_frames[1].len, HUBNCP_INFO_RSP_LEN);
    d = g_frames[1].data;
    CHECK_EQ(d[0], 1);
    CHECK_EQ(be16(&d[1]), 0x1234);
    CHECK_EQ(d[3], HUBNCP_STATUS_OK);
    CHECK_EQ(d[4], 1); CHECK_EQ(d[5], 0);
    CHECK_EQ(d[6], DIAG_PROTO_MAJOR); CHECK_EQ(d[7], DIAG_PROTO_MINOR);
    CHECK_EQ(be16(&d[8]), 2395);
    CHECK_EQ(be32(&d[10]), DIAG_FW_BUILD_ID);
    CHECK_EQ(be64(&d[14]), DIAG_CAP_BITMAP);
    CHECK((be64(&d[14]) & DIAG_CAP_BIT_HUB_NCP) != 0);
    CHECK((be64(&d[14]) & DIAG_CAP_BIT_OCB_BACKUP_QUALIFIED) == 0);
    CHECK_EQ(be32(&d[22]), HUBNCP_CAP_BITMAP);
    CHECK((be32(&d[22]) & HUBNCP_CAP_FRAGMENTATION) == 0);
    CHECK_EQ(be32(&d[26]), 0xC0FFEE01UL);
    CHECK_EQ(d[30], DIAG_RESET_REASON_HOST_RESET);
    CHECK_EQ(be64(&d[31]), IEEE_SELF);
    CHECK_EQ(be16(&d[39]), 0x5169);
    CHECK_EQ(be32(&d[41]), 115200);
    CHECK_EQ(d[45], 0);                 /* flow control */
    CHECK_EQ(d[46], 100);               /* APDU size */
    CHECK_EQ(d[47], 82);                /* nominal max ASDU */
    CHECK_EQ(d[48], NT_SIZE);
    CHECK_EQ(d[49], 10);
    CHECK_EQ(d[50], 70);
    CHECK_EQ(d[51], MAP_SIZE);
    CHECK_EQ(d[52], MAC_SIZE);
    CHECK_EQ(d[53], ZNC_MAX_TCLK_DEVICES);
    CHECK_EQ(d[54], 1);
    CHECK_EQ(d[55], 5);
    CHECK_EQ(d[56], 0);                 /* mode */
    CHECK_EQ(d[57], RFMODULE_ID_VALUE);
    CHECK_EQ(d[58], RFMODULE_FLAGS);
    CHECK_EQ((int8)d[59], RFMODULE_TX_MAX);
    CHECK_EQ((int8)d[60], RFMODULE_TX_MAX_CH26);
#ifndef RF_MODULE_ID
    /* The default build reports the legacy, unlimited configuration. */
    CHECK_EQ(d[57], 0);
    CHECK_EQ(d[58], RFMODULE_FLAG_LEGACY_HPM);
    CHECK_EQ(d[59], 10);
#endif
}

static void test_set_mode(void)
{
    uint8 r[4] = {1, 0, 7, HUBNCP_MODE_PASSTHROUGH_ZCL | HUBNCP_MODE_PASSTHROUGH_ZDO};
    g_test = "set_mode";
    reset_fakes();
    HUBNCP_vBoot();
    cmd(E_SL_MSG_HUB_SET_MODE_REQ, r, 4);
    CHECK_EQ(g_nframes, 2);
    CHECK_EQ(g_frames[1].type, E_SL_MSG_HUB_SET_MODE_RSP);
    CHECK_EQ(g_frames[1].len, HUBNCP_SET_MODE_RSP_LEN);
    CHECK_EQ(be16(&g_frames[1].data[1]), 7);
    CHECK_EQ(g_frames[1].data[3], HUBNCP_STATUS_OK);
    CHECK_EQ(g_frames[1].data[4], 3);
    r[3] = 0x04;
    cmd(E_SL_MSG_HUB_SET_MODE_REQ, r, 4);
    CHECK_EQ(g_frames[1].data[3], HUBNCP_STATUS_INVALID_PARAMETER);
    CHECK_EQ(g_frames[1].data[4], 3);   /* unchanged */
    r[0] = 2;
    cmd(E_SL_MSG_HUB_SET_MODE_REQ, r, 4);
    CHECK_EQ(g_nframes, 1);
    check_outer(&g_frames[0], E_SL_MSG_HUB_SET_MODE_REQ, E_SL_MSG_STATUS_INCORRECT_PARAMETERS);
    /* A reset clears the modes. */
    HUBNCP_vBoot();
    r[0] = 1; r[3] = 0;
    cmd(E_SL_MSG_HUB_INFO_REQ, (const uint8 *)"\x01\x00\x00\x01\x00", 5);
    CHECK_EQ(g_frames[1].data[56], 0);
}

static const uint8 *aps_rsp(void)
{
    CHECK_EQ(g_nframes, 2);
    CHECK_EQ(g_frames[0].type, E_SL_MSG_STATUS);
    CHECK_EQ(g_frames[1].type, E_SL_MSG_HUB_APS_SEND_RSP);
    CHECK_EQ(g_frames[1].len, HUBNCP_APS_SEND_RSP_LEN);
    CHECK_EQ(be16(&g_frames[1].data[1]), 0xBEEF);
    return g_frames[1].data;
}

static void test_aps_send(void)
{
    uint8 r[160], pl[3] = {0x10, 0x20, 0x30};
    uint16 n;
    const uint8 *d;
    g_test = "aps_send";
    reset_fakes();
    HUBNCP_vBoot();

    /* No network: refused before the stack. */
    n = aps_req(r, HUBNCP_TX_ACK, HUBNCP_DST_NWK, 0x4321, 1, 1, 0x0104, 0x0006, pl, 3);
    cmd(E_SL_MSG_HUB_APS_SEND_REQ, r, n);
    d = aps_rsp();
    CHECK_EQ(d[3], HUBNCP_STATUS_NOT_READY);
    CHECK(g_tx.fn == NULL);

    /* Stored network not reported up yet: the stack decides, not the ABI. */
    {
        ZPS_tsAfEvent ev; memset(&ev, 0, sizeof ev);
        sZllState.eNodeState = E_RUNNING;
        ev.eType = ZPS_EVENT_NWK_FAILED_TO_START;
        HUBNCP_vObserveStackEvent(&ev);
        cmd(E_SL_MSG_HUB_APS_SEND_REQ, r, n);
        CHECK_EQ(aps_rsp()[3], HUBNCP_STATUS_OK);
    }

    make_running();
    /* NWK + ACK. */
    cmd(E_SL_MSG_HUB_APS_SEND_REQ, r, n);
    d = aps_rsp();
    CHECK_EQ(d[3], HUBNCP_STATUS_OK);
    CHECK_EQ(d[4], ZPS_E_SUCCESS);
    CHECK_EQ(d[5], 0x5A);               /* APS counter */
    CHECK_EQ(d[6], 82);
    CHECK_EQ(g_frames[0].data[0], E_SL_MSG_STATUS_SUCCESS);
    CHECK_EQ(g_frames[0].data[1], 0x5A);/* outer seq = APS counter */
    CHECK_EQ(g_frames[0].data[4], 1);   /* request sent */
    CHECK(strcmp(g_tx.fn, "ucast_ack") == 0);
    CHECK_EQ(g_tx.clEpEp, (0x0006UL << 16) | (1 << 8) | 1);
    CHECK_EQ(g_tx.dst, 0x4321);
    CHECK_EQ(g_tx.secRad, (ZPS_E_APL_AF_SECURE_NWK << 8) | 0);
    CHECK_EQ(g_tx.len, 3);
    CHECK(memcmp(g_tx.payload, pl, 3) == 0);
    CHECK_EQ(u8GetApduUse(), 0);

    /* NWK, no ACK. */
    n = aps_req(r, 0, HUBNCP_DST_NWK, 0x4321, 1, 1, 0x0104, 0x0006, pl, 3);
    cmd(E_SL_MSG_HUB_APS_SEND_REQ, r, n);
    CHECK(strcmp(g_tx.fn, "ucast") == 0);

    /* IEEE + ACK, ZDO from endpoint 0 with profile 0. */
    n = aps_req(r, HUBNCP_TX_ACK, HUBNCP_DST_IEEE, IEEE_DEV, 0, 0, 0x0000, 0x0005, pl, 3);
    cmd(E_SL_MSG_HUB_APS_SEND_REQ, r, n);
    d = aps_rsp();
    CHECK_EQ(d[3], HUBNCP_STATUS_OK);
    CHECK(strcmp(g_tx.fn, "ieee_ack") == 0);
    CHECK_EQ(g_tx.dst, IEEE_DEV);

    /* Group. */
    n = aps_req(r, HUBNCP_TX_ACK, HUBNCP_DST_GROUP, 0x0101, 0xFF, 1, 0x0104, 0x0006, pl, 1);
    cmd(E_SL_MSG_HUB_APS_SEND_REQ, r, n);
    CHECK(strcmp(g_tx.fn, "group") == 0);
    CHECK_EQ(g_tx.dst, 0x0101);

    /* Broadcasts honour the address. */
    n = aps_req(r, 0, HUBNCP_DST_BROADCAST, 0xFFFC, 0, 0, 0x0000, 0x0036, pl, 2);
    cmd(E_SL_MSG_HUB_APS_SEND_REQ, r, n);
    CHECK(strcmp(g_tx.fn, "bcast") == 0);
    CHECK_EQ(g_tx.bcast, ZPS_E_APL_AF_BROADCAST_ZC_ZR);
    n = aps_req(r, 0, HUBNCP_DST_BROADCAST, 0xFFFD, 0xFF, 1, 0x0104, 0x0006, pl, 2);
    cmd(E_SL_MSG_HUB_APS_SEND_REQ, r, n);
    CHECK_EQ(g_tx.bcast, ZPS_E_APL_AF_BROADCAST_RX_ON);
    n = aps_req(r, 0, HUBNCP_DST_BROADCAST, 0xFFFF, 0xFF, 1, 0x0104, 0x0006, pl, 2);
    cmd(E_SL_MSG_HUB_APS_SEND_REQ, r, n);
    CHECK_EQ(g_tx.bcast, ZPS_E_APL_AF_BROADCAST_ALL);

    /* Validation. */
    g_tx.fn = NULL;
    n = aps_req(r, 0, HUBNCP_DST_BROADCAST, 0xFFFE, 0xFF, 1, 0x0104, 0x0006, pl, 2);
    cmd(E_SL_MSG_HUB_APS_SEND_REQ, r, n);
    CHECK_EQ(aps_rsp()[3], HUBNCP_STATUS_INVALID_PARAMETER);
    n = aps_req(r, 0, HUBNCP_DST_NWK, 0xFFFD, 1, 1, 0x0104, 0x0006, pl, 2);
    cmd(E_SL_MSG_HUB_APS_SEND_REQ, r, n);
    CHECK_EQ(aps_rsp()[3], HUBNCP_STATUS_INVALID_PARAMETER);
    n = aps_req(r, 0, HUBNCP_DST_NWK, 0x10001, 1, 1, 0x0104, 0x0006, pl, 2);
    cmd(E_SL_MSG_HUB_APS_SEND_REQ, r, n);
    CHECK_EQ(aps_rsp()[3], HUBNCP_STATUS_INVALID_PARAMETER);
    n = aps_req(r, 0, HUBNCP_DST_NWK, 0x4321, 1, 1, 0xC05E, 0x0006, pl, 2); /* profile != EP1 */
    cmd(E_SL_MSG_HUB_APS_SEND_REQ, r, n);
    CHECK_EQ(aps_rsp()[3], HUBNCP_STATUS_INVALID_PARAMETER);
    n = aps_req(r, 0, HUBNCP_DST_NWK, 0x4321, 1, 9, 0x0104, 0x0006, pl, 2); /* no EP 9 */
    cmd(E_SL_MSG_HUB_APS_SEND_REQ, r, n);
    CHECK_EQ(aps_rsp()[3], HUBNCP_STATUS_INVALID_PARAMETER);
    n = aps_req(r, 0x08, HUBNCP_DST_NWK, 0x4321, 1, 1, 0x0104, 0x0006, pl, 2); /* flag */
    cmd(E_SL_MSG_HUB_APS_SEND_REQ, r, n);
    CHECK_EQ(aps_rsp()[3], HUBNCP_STATUS_INVALID_PARAMETER);
    n = aps_req(r, 0, 0x05, 0x4321, 1, 1, 0x0104, 0x0006, pl, 2); /* mode */
    cmd(E_SL_MSG_HUB_APS_SEND_REQ, r, n);
    CHECK_EQ(aps_rsp()[3], HUBNCP_STATUS_INVALID_PARAMETER);
    CHECK(g_tx.fn == NULL);

    /* Length field must match the frame exactly. */
    n = aps_req(r, 0, HUBNCP_DST_NWK, 0x4321, 1, 1, 0x0104, 0x0006, pl, 3);
    cmd(E_SL_MSG_HUB_APS_SEND_REQ, r, (uint16)(n - 1));
    CHECK_EQ(g_nframes, 1);
    check_outer(&g_frames[0], E_SL_MSG_HUB_APS_SEND_REQ, E_SL_MSG_STATUS_INCORRECT_PARAMETERS);

    /* Larger than the APDU. */
    {
        uint8 big[101]; memset(big, 0x55, sizeof big);
        n = aps_req(r, 0, HUBNCP_DST_NWK, 0x4321, 1, 1, 0x0104, 0x0006, big, 101);
        cmd(E_SL_MSG_HUB_APS_SEND_REQ, r, n);
        CHECK_EQ(aps_rsp()[3], HUBNCP_STATUS_TOO_LARGE);
    }

    /* A refused request frees its APDU and reports the ZPS status. */
    g_stackStatus = ZPS_APL_APS_E_ILLEGAL_REQUEST;
    g_apduFrees = 0;
    n = aps_req(r, HUBNCP_TX_ACK, HUBNCP_DST_NWK, 0x4321, 1, 1, 0x0104, 0x0001, pl, 3);
    cmd(E_SL_MSG_HUB_APS_SEND_REQ, r, n);
    d = aps_rsp();
    CHECK_EQ(d[3], HUBNCP_STATUS_STACK_REFUSED);
    CHECK_EQ(d[4], ZPS_APL_APS_E_ILLEGAL_REQUEST);
    CHECK_EQ(d[5], 0);
    CHECK_EQ(g_frames[0].data[4], 0);   /* not sent */
    CHECK_EQ(g_apduFrees, 1);
    CHECK_EQ(u8GetApduUse(), 0);
    g_stackStatus = ZPS_E_SUCCESS;

    /* Pool exhausted. */
    g_apduUsed[0] = g_apduUsed[1] = TRUE;
    cmd(E_SL_MSG_HUB_APS_SEND_REQ, r, n);
    CHECK_EQ(aps_rsp()[3], HUBNCP_STATUS_NO_BUFFER);
    g_apduUsed[0] = g_apduUsed[1] = FALSE;
}

static void test_net_state(void)
{
    uint8 r[3] = {1, 0, 9};
    const uint8 *d;
    g_test = "net_state";
    reset_fakes();
    HUBNCP_vBoot();
    make_running();
    g_nt[0].uAncAttrs.bfBitfields.u1Used = 1;
    g_nt[0].uAncAttrs.bfBitfields.u2Relationship = 1;
    g_nt[1].uAncAttrs.bfBitfields.u1Used = 1;
    g_nt[1].uAncAttrs.bfBitfields.u2Relationship = 2;
    g_mapNwk[2] = 0x2222;
    g_flashTclk[5] = IEEE_DEV;
    g_permitJoin = TRUE;
    cmd(E_SL_MSG_HUB_NET_STATE_REQ, r, 3);
    CHECK_EQ(g_nframes, 2);
    CHECK_EQ(g_frames[1].type, E_SL_MSG_HUB_NET_STATE_RSP);
    CHECK_EQ(g_frames[1].len, HUBNCP_NET_STATE_RSP_LEN);
    d = g_frames[1].data;
    CHECK_EQ(be16(&d[1]), 9);
    CHECK_EQ(d[4], HUBNCP_NODE_NETWORK_UP);
    CHECK_EQ(be64(&d[6]), IEEE_SELF);
    CHECK_EQ(be16(&d[14]), 0x0000);
    CHECK_EQ(be16(&d[16]), 0x1234);
    CHECK_EQ(be64(&d[18]), 0x1111222233334444ULL);
    CHECK_EQ(d[26], 11);
    CHECK_EQ(d[27], 3);
    CHECK_EQ(d[28], 1);
    CHECK_EQ(be32(&d[29]), 5000);
    CHECK_EQ(d[33], 1);
    CHECK_EQ(d[34], 2);                 /* neighbours */
    CHECK_EQ(d[35], 1);                 /* children */
    CHECK_EQ(d[36], 1);                 /* address map */
    CHECK_EQ(d[37], 1);                 /* flash TCLK */
    {
        ZPS_tsAfEvent ev; memset(&ev, 0, sizeof ev);
        ev.eType = ZPS_EVENT_NWK_FAILED_TO_START;
        HUBNCP_vObserveStackEvent(&ev);
    }
    cmd(E_SL_MSG_HUB_NET_STATE_REQ, r, 3);
    CHECK_EQ(g_frames[1].data[4], HUBNCP_NODE_NETWORK_DOWN);
}

/* The persisted application state is checked at boot: another firmware's
 * record (a router's, a wrong size, a corrupt one) is reported as node
 * state 3 and refuses a restore; a network the host forms clears it. */
/* A record larger than the buffer is not read: the library would copy all
 * of it over what follows the buffer. */
static void test_read_record_exact(void)
{
    struct { tsZllState st; uint8 canary[32]; } b;
    uint16 n = 0xBEEF;
    g_test = "read_record_exact";
    memset(&b, 0x5A, sizeof b);
    g_pdmRecId = PDM_ID_APP_ZLL_CMSSION;
    g_pdmRecLen = (uint16)(sizeof b.st + 16);
    memset(g_pdmRec, 0xC3, sizeof g_pdmRec);
    CHECK_EQ(HUBNCP_eReadRecordExact(PDM_ID_APP_ZLL_CMSSION, &b.st, sizeof b.st, &n), PDM_E_STATUS_USER_BUFFER_SIZE);
    CHECK_EQ(n, sizeof b.st + 16);
    CHECK_EQ(b.canary[0], 0x5A);
    CHECK_EQ(b.canary[15], 0x5A);
    CHECK_EQ(((uint8 *)&b.st)[0], 0x5A);
    CHECK_EQ(HUBNCP_u8CheckPersistedState(PDM_E_STATUS_USER_BUFFER_SIZE, n, &b.st), HUBNCP_PERSIST_BAD_SIZE);
    /* The right size is read. */
    g_pdmRecLen = (uint16)sizeof b.st;
    CHECK_EQ(HUBNCP_eReadRecordExact(PDM_ID_APP_ZLL_CMSSION, &b.st, sizeof b.st, &n), PDM_E_STATUS_OK);
    CHECK_EQ(n, sizeof b.st);
    CHECK_EQ(((uint8 *)&b.st)[0], 0xC3);
    CHECK_EQ(b.canary[0], 0x5A);
    /* No record. */
    CHECK_EQ(HUBNCP_eReadRecordExact(PDM_ID_APP_TX_POWER, &b.st, sizeof b.st, &n), PDM_E_STATUS_INVLD_PARAM);
    CHECK_EQ(n, 0);
    g_pdmRecId = 0xFFFF;
    CHECK_EQ(HUBNCP_u8CheckPersistedState(PDM_E_STATUS_INVLD_PARAM, 0, &b.st), HUBNCP_PERSIST_OK);
}

static void test_persisted_state(void)
{
    uint8 r[3] = {1, 0, 9};
    tsZllState st;
    g_test = "persisted_state";
    reset_fakes();
    memset(&st, 0, sizeof st);
    /* No record: a factory-new node. */
    CHECK_EQ(HUBNCP_u8CheckPersistedState(PDM_E_STATUS_INVLD_PARAM, 0, &st), HUBNCP_PERSIST_OK);
    /* This image's coordinator, running. */
    st.eState = NOT_FACTORY_NEW;
    st.eNodeState = E_RUNNING;
    st.u8DeviceType = ZPS_ZDO_DEVICE_COORD;
    CHECK_EQ(HUBNCP_u8CheckPersistedState(PDM_E_STATUS_OK, sizeof st, &st), HUBNCP_PERSIST_OK);
    CHECK_EQ(HUBNCP_u8CheckPersistedState(PDM_E_STATUS_RECOVERED, sizeof st, &st), HUBNCP_PERSIST_OK);
    /* Rejected. */
    CHECK_EQ(HUBNCP_u8CheckPersistedState(PDM_E_STATUS_OK, sizeof st - 1, &st), HUBNCP_PERSIST_BAD_SIZE);
    CHECK_EQ(HUBNCP_u8CheckPersistedState(PDM_E_STATUS_USER_BUFFER_SIZE, sizeof st, &st), HUBNCP_PERSIST_BAD_SIZE);
    CHECK_EQ(HUBNCP_u8CheckPersistedState(PDM_E_STATUS_PDM_FULL, sizeof st, &st), HUBNCP_PERSIST_READ_FAILED);
    st.u8DeviceType = 1;    /* a router's state */
    CHECK_EQ(HUBNCP_u8CheckPersistedState(PDM_E_STATUS_OK, sizeof st, &st), HUBNCP_PERSIST_NOT_COORDINATOR);
    st.u8DeviceType = ZPS_ZDO_DEVICE_COORD;
    st.eState = FACTORY_NEW;
    CHECK_EQ(HUBNCP_u8CheckPersistedState(PDM_E_STATUS_OK, sizeof st, &st), HUBNCP_PERSIST_NOT_COORDINATOR);
    st.eState = (typeof(st.eState))0x42;
    CHECK_EQ(HUBNCP_u8CheckPersistedState(PDM_E_STATUS_OK, sizeof st, &st), HUBNCP_PERSIST_BAD_STATE);
    st.eState = NOT_FACTORY_NEW;
    st.eNodeState = (teNODE_STATES)7;
    CHECK_EQ(HUBNCP_u8CheckPersistedState(PDM_E_STATUS_OK, sizeof st, &st), HUBNCP_PERSIST_BAD_STATE);
    /* Reported until a network starts. */
    cmd(E_SL_MSG_HUB_NET_STATE_REQ, r, 3);
    CHECK_EQ(g_frames[1].data[4], HUBNCP_NODE_PERSIST_REJECTED);
    HUBNCP_vBoot();
    CHECK_EQ(g_frames[g_nframes - 1].data[8], HUBNCP_NODE_PERSIST_REJECTED);
    /* Until then the stack's records stay as they are (the boot's save of
     * all of them, the factory-new NIB); the application's are saved. */
    {
        uint8 rec[8] = {0};
        g_realSaves = 0;
        CHECK_EQ(__wrap_PDM_eSaveRecordData(0xF100, rec, sizeof rec), PDM_E_STATUS_NOT_SAVED);
        CHECK_EQ(__wrap_PDM_eSaveRecordData(0xF005, rec, sizeof rec), PDM_E_STATUS_NOT_SAVED);
        CHECK_EQ(g_realSaves, 0);
        CHECK_EQ(__wrap_PDM_eSaveRecordData(PDM_ID_APP_TX_POWER, rec, 1), PDM_E_STATUS_OK);
        CHECK_EQ(g_realSaves, 1);
    }
    {
        ZPS_tsAfEvent ev; memset(&ev, 0, sizeof ev);
        ev.eType = ZPS_EVENT_NWK_STARTED;
        HUBNCP_vObserveStackEvent(&ev);
    }
    cmd(E_SL_MSG_HUB_NET_STATE_REQ, r, 3);
    CHECK(g_frames[1].data[4] != HUBNCP_NODE_PERSIST_REJECTED);
    /* The network the host started is saved. */
    {
        uint8 rec[8] = {0};
        CHECK_EQ(__wrap_PDM_eSaveRecordData(0xF100, rec, sizeof rec), PDM_E_STATUS_OK);
        CHECK_EQ(g_realSaves, 2);
    }
    /* Back to a clean state for the other tests. */
    CHECK_EQ(HUBNCP_u8CheckPersistedState(PDM_E_STATUS_INVLD_PARAM, 0, &st), HUBNCP_PERSIST_OK);
    {
        ZPS_tsAfEvent ev; memset(&ev, 0, sizeof ev);
        ev.eType = ZPS_EVENT_NWK_FAILED_TO_START;
        HUBNCP_vObserveStackEvent(&ev);
    }
}

/* A coordinator that resumes its stored network at boot: BDB_vStart()
 * reports BDB_EVENT_INIT_SUCCESS, ZPS no ZPS_EVENT_NWK_STARTED. */
static void test_resumed_network(void)
{
    uint8 r[3] = {1, 0, 9};
    g_test = "resumed_network";
    reset_fakes();
    sZllState.eState = NOT_FACTORY_NEW;
    sZllState.eNodeState = E_RUNNING;
    sBDB.sAttrib.bbdbNodeIsOnANetwork = TRUE;
    cmd(E_SL_MSG_HUB_NET_STATE_REQ, r, 3);
    CHECK_EQ(g_frames[1].data[4], HUBNCP_NODE_NETWORK_DOWN);
    /* BDB reports INIT_SUCCESS even when the stack refused to start. */
    HUBNCP_vObserveStackStart((uint8)ZPS_APL_APS_E_ILLEGAL_REQUEST);
    HUBNCP_vObserveBdbInit();
    cmd(E_SL_MSG_HUB_NET_STATE_REQ, r, 3);
    CHECK_EQ(g_frames[1].data[4], HUBNCP_NODE_NETWORK_DOWN);
    HUBNCP_vObserveStackStart((uint8)ZPS_E_SUCCESS);
    HUBNCP_vObserveBdbInit();
    HUBNCP_vBoot();
    CHECK_EQ(g_frames[g_nframes - 1].type, E_SL_MSG_HUB_READY);
    CHECK_EQ(g_frames[g_nframes - 1].data[8], HUBNCP_NODE_NETWORK_UP);
    cmd(E_SL_MSG_HUB_NET_STATE_REQ, r, 3);
    CHECK_EQ(g_frames[1].data[4], HUBNCP_NODE_NETWORK_UP);
    /* A later failed start takes it down. */
    HUBNCP_vObserveStackStart((uint8)ZPS_APL_APS_E_ILLEGAL_REQUEST);
    cmd(E_SL_MSG_HUB_NET_STATE_REQ, r, 3);
    CHECK_EQ(g_frames[1].data[4], HUBNCP_NODE_NETWORK_DOWN);

    /* A factory-new coordinator's INIT_SUCCESS changes nothing. */
    reset_fakes();
    {
        ZPS_tsAfEvent ev; memset(&ev, 0, sizeof ev);
        ev.eType = ZPS_EVENT_NWK_FAILED_TO_START;
        HUBNCP_vObserveStackEvent(&ev);
    }
    HUBNCP_vObserveBdbInit();
    cmd(E_SL_MSG_HUB_NET_STATE_REQ, r, 3);
    CHECK_EQ(g_frames[1].data[4], HUBNCP_NODE_NO_NETWORK);
    sZllState.eNodeState = E_RUNNING;
    cmd(E_SL_MSG_HUB_NET_STATE_REQ, r, 3);
    CHECK_EQ(g_frames[1].data[4], HUBNCP_NODE_NETWORK_DOWN);
}

/* The 0x8024 start report: a failure is sent without latching, so a later
 * success of the same boot is still reported; after a success only status
 * 4 is. */
static void test_start_report(void)
{
    g_test = "start_report";
    CHECK_EQ(HUBNCP_eStartReport(0xC4), HUBNCP_START_REPORT_FAILURE);
    CHECK_EQ(HUBNCP_eStartReport(0xC4), HUBNCP_START_REPORT_FAILURE);
    CHECK_EQ(HUBNCP_eStartReport(4), HUBNCP_START_REPORT_SEND);
    CHECK_EQ(HUBNCP_eStartReport(1), HUBNCP_START_REPORT_SEND);
    CHECK_EQ(HUBNCP_eStartReport(1), HUBNCP_START_REPORT_DROP);
    CHECK_EQ(HUBNCP_eStartReport(0), HUBNCP_START_REPORT_DROP);
    CHECK_EQ(HUBNCP_eStartReport(0xC4), HUBNCP_START_REPORT_DROP);
    CHECK_EQ(HUBNCP_eStartReport(4), HUBNCP_START_REPORT_SEND);
}

/* Flash TCLK slots whose credential is gone are neither counted nor listed. */
static void test_flash_slots_without_keys(void)
{
    uint8 r[5] = {1, 0, 9, HUBNCP_TABLE_FLASH_TCLK_EUI, 0};
    uint8 s[3] = {1, 0, 9};
    uint16 i;
    g_test = "flash_slots_without_keys";
    reset_fakes();
    make_running();
    for (i = 0; i < 5; i++) { g_flashTclk[i] = IEEE_DEV; g_flashNoKey[i] = TRUE; }
    g_flashTclk[6] = IEEE_DEV + 6;
    cmd(E_SL_MSG_HUB_NET_STATE_REQ, s, 3);
    CHECK_EQ(g_frames[1].data[37], 1);
    cmd(E_SL_MSG_HUB_TABLE_PAGE_REQ, r, 5);
    CHECK_EQ(g_frames[1].data[8], 1);
    CHECK_EQ(g_frames[1].data[9], 6);
    CHECK_EQ(be64(&g_frames[1].data[12]), IEEE_DEV + 6);
}

static void test_table_page(void)
{
    uint8 r[5] = {1, 0, 1, HUBNCP_TABLE_ADDRESS_MAP, 0};
    const uint8 *d;
    int i;
    g_test = "table_page";
    reset_fakes();
    g_mapNwk[1] = 0x1001; g_mapLookup[1] = 3; g_mac[3] = IEEE_DEV;
    g_mapNwk[3] = 0x1003; g_mapLookup[3] = 0xFFFF;
    cmd(E_SL_MSG_HUB_TABLE_PAGE_REQ, r, 5);
    CHECK_EQ(g_nframes, 2);
    d = g_frames[1].data;
    CHECK_EQ(g_frames[1].type, E_SL_MSG_HUB_TABLE_PAGE_RSP);
    CHECK_EQ(g_frames[1].len, HUBNCP_TABLE_PAGE_HDR_LEN + 2 * 11);
    CHECK_EQ(d[3], HUBNCP_STATUS_OK);
    CHECK_EQ(d[4], HUBNCP_TABLE_ADDRESS_MAP);
    CHECK_EQ(d[5], MAP_SIZE);
    CHECK_EQ(d[6], 0);
    CHECK_EQ(d[7], 0xFF);
    CHECK_EQ(d[8], 2);
    CHECK_EQ(d[9], 1); CHECK_EQ(be16(&d[10]), 0x1001); CHECK_EQ(be64(&d[12]), IEEE_DEV);
    CHECK_EQ(d[20], 3); CHECK_EQ(be16(&d[21]), 0x1003); CHECK_EQ(be64(&d[23]), 0xFFFFFFFFFFFFFFFFULL);

    /* Flash TCLK EUIs page in 12-row pages. */
    for (i = 0; i < 20; i++) g_flashTclk[i] = IEEE_DEV + (uint64)i;
    r[3] = HUBNCP_TABLE_FLASH_TCLK_EUI;
    cmd(E_SL_MSG_HUB_TABLE_PAGE_REQ, r, 5);
    d = g_frames[1].data;
    CHECK_EQ(d[5], ZNC_MAX_TCLK_DEVICES);
    CHECK_EQ(d[8], HUBNCP_TABLE_PAGE_MAX_ROWS);
    CHECK_EQ(d[7], 12);
    CHECK_EQ(g_frames[1].len, HUBNCP_TABLE_PAGE_HDR_LEN + 12 * 11);
    r[4] = 12;
    cmd(E_SL_MSG_HUB_TABLE_PAGE_REQ, r, 5);
    d = g_frames[1].data;
    CHECK_EQ(d[8], 8);
    CHECK_EQ(d[7], 0xFF);
    CHECK_EQ(d[9], 12);
    CHECK_EQ(be64(&d[12]), IEEE_DEV + 12);

    r[3] = 9;
    cmd(E_SL_MSG_HUB_TABLE_PAGE_REQ, r, 5);
    CHECK_EQ(g_frames[1].data[3], HUBNCP_STATUS_INVALID_PARAMETER);
    CHECK_EQ(g_frames[1].data[8], 0);
}

static void test_link_key(void)
{
    uint8 r[28];
    const uint8 *d;
    g_test = "link_key";
    reset_fakes();
    r[0] = 1; put16(&r[1], 0x0102); r[3] = HUBNCP_LINK_KEY_ADD; put64(&r[4], IEEE_DEV);
    memset(&r[12], 0x77, 16);
    cmd(E_SL_MSG_HUB_LINK_KEY_REQ, r, 28);
    CHECK_EQ(g_nframes, 2);
    d = g_frames[1].data;
    CHECK_EQ(g_frames[1].len, HUBNCP_LINK_KEY_RSP_LEN);
    CHECK_EQ(d[3], HUBNCP_STATUS_OK);
    CHECK_EQ(be64(&d[5]), IEEE_DEV);
    CHECK_EQ(g_linkKeyAdds, 1);
    CHECK_EQ(g_linkKeyIeee, IEEE_DEV);
    CHECK_EQ(g_linkKey[0], 0x77);

    g_linkKeyStatus = 0x80;
    cmd(E_SL_MSG_HUB_LINK_KEY_REQ, r, 28);
    CHECK_EQ(g_frames[1].data[3], HUBNCP_STATUS_STACK_REFUSED);
    CHECK_EQ(g_frames[1].data[4], 0x80);

    memset(&r[12], 0, 16);
    cmd(E_SL_MSG_HUB_LINK_KEY_REQ, r, 28);
    CHECK_EQ(g_frames[1].data[3], HUBNCP_STATUS_INVALID_PARAMETER);

    r[3] = HUBNCP_LINK_KEY_REMOVE;
    cmd(E_SL_MSG_HUB_LINK_KEY_REQ, r, 28);
    CHECK_EQ(g_frames[1].data[3], HUBNCP_STATUS_OK);
    CHECK_EQ(g_linkKeyRemoves, 1);

    put64(&r[4], 0xFFFFFFFFFFFFFFFFULL);
    cmd(E_SL_MSG_HUB_LINK_KEY_REQ, r, 28);
    CHECK_EQ(g_frames[1].data[3], HUBNCP_STATUS_INVALID_PARAMETER);
}

static void make_data_ind(ZPS_tsAfEvent *ev, uint8 dstEp, uint8 dstMode, uint16 dst,
                          const uint8 *pl, uint16 n)
{
    PDUM_thAPduInstance h;
    memset(ev, 0, sizeof *ev);
    ev->eType = ZPS_EVENT_APS_DATA_INDICATION;
    h = PDUM_hAPduAllocateAPduInstance(apduZDP);
    memcpy(PDUM_pvAPduInstanceGetPayload(h), pl, n);
    ((pdum_tsAPduInstance *)h)->u16Size = n;
    ev->uEvent.sApsDataIndEvent.hAPduInst = h;
    ev->uEvent.sApsDataIndEvent.u16ProfileId = dstEp ? 0x0104 : 0x0000;
    ev->uEvent.sApsDataIndEvent.u16ClusterId = 0x0402;
    ev->uEvent.sApsDataIndEvent.u8SrcEndpoint = dstEp ? 3 : 0;
    ev->uEvent.sApsDataIndEvent.u8DstEndpoint = dstEp;
    ev->uEvent.sApsDataIndEvent.u8SrcAddrMode = ZPS_E_ADDR_MODE_SHORT;
    ev->uEvent.sApsDataIndEvent.uSrcAddress.u16Addr = 0x4321;
    ev->uEvent.sApsDataIndEvent.u8DstAddrMode = dstMode;
    ev->uEvent.sApsDataIndEvent.uDstAddress.u16Addr = dst;
    ev->uEvent.sApsDataIndEvent.u8ApsAckMode = 1;
    ev->uEvent.sApsDataIndEvent.eSecurityStatus = 0xAF;
    ev->uEvent.sApsDataIndEvent.u8LinkQuality = 200;
    ev->uEvent.sApsDataIndEvent.u32RxTime = 0x01020304;
}

static void test_passthrough(void)
{
    ZPS_tsAfEvent ev;
    uint8 pl[5] = {0x18, 0x22, 0x0A, 0x00, 0x00};
    uint8 mode[4] = {1, 0, 0, HUBNCP_MODE_PASSTHROUGH_ZCL};
    const uint8 *d;
    g_test = "passthrough";
    reset_fakes();
    HUBNCP_vBoot();

    /* Off by default: the stock path keeps the APDU. */
    make_data_ind(&ev, 1, ZPS_E_ADDR_MODE_SHORT, 0x0000, pl, 5);
    g_nframes = 0;
    CHECK(!HUBNCP_bPassthrough(1, &ev));
    CHECK_EQ(g_nframes, 0);
    CHECK_EQ(u8GetApduUse(), 1);
    PDUM_eAPduFreeAPduInstance(ev.uEvent.sApsDataIndEvent.hAPduInst);

    cmd(E_SL_MSG_HUB_SET_MODE_REQ, mode, 4);
    make_data_ind(&ev, 1, ZPS_E_ADDR_MODE_SHORT, 0x0000, pl, 5);
    g_nframes = 0;
    CHECK(HUBNCP_bPassthrough(1, &ev));
    CHECK_EQ(g_nframes, 1);
    CHECK_EQ(u8GetApduUse(), 0);        /* freed */
    CHECK_EQ(g_frames[0].type, E_SL_MSG_HUB_APS_IND);
    CHECK_EQ(g_frames[0].len, HUBNCP_APS_IND_HDR_LEN + 5);
    CHECK_EQ(g_frames[0].lqi, 200);
    d = g_frames[0].data;
    CHECK_EQ(d[0], 1);
    CHECK_EQ(d[1], HUBNCP_IND_ACK_REQUESTED);
    CHECK_EQ(d[3], 0xAF);
    CHECK_EQ(be16(&d[4]), 0x0104);
    CHECK_EQ(be16(&d[6]), 0x0402);
    CHECK_EQ(d[8], 3); CHECK_EQ(d[9], 1);
    CHECK_EQ(d[10], ZPS_E_ADDR_MODE_SHORT);
    CHECK_EQ(be64(&d[11]), 0x4321);
    CHECK_EQ(d[19], ZPS_E_ADDR_MODE_SHORT);
    CHECK_EQ(be64(&d[20]), 0x0000);
    CHECK_EQ(be32(&d[28]), 0x01020304);
    CHECK_EQ(d[32], 5);
    CHECK(memcmp(&d[33], pl, 5) == 0);

    /* Broadcast and group flags. */
    make_data_ind(&ev, 1, ZPS_E_ADDR_MODE_SHORT, 0xFFFD, pl, 1);
    CHECK(HUBNCP_bPassthrough(1, &ev));
    CHECK_EQ(g_frames[g_nframes - 1].data[1] & HUBNCP_IND_BROADCAST, HUBNCP_IND_BROADCAST);
    make_data_ind(&ev, 1, ZPS_E_ADDR_MODE_GROUP, 0x0101, pl, 1);
    CHECK(HUBNCP_bPassthrough(1, &ev));
    CHECK_EQ(g_frames[g_nframes - 1].data[1] & HUBNCP_IND_GROUP, HUBNCP_IND_GROUP);

#ifdef GREENPOWER_END_POINT_ID
    /* GP stays with the firmware. */
    make_data_ind(&ev, GREENPOWER_END_POINT_ID, ZPS_E_ADDR_MODE_SHORT, 0, pl, 1);
    CHECK(!HUBNCP_bPassthrough(GREENPOWER_END_POINT_ID, &ev));
    PDUM_eAPduFreeAPduInstance(ev.uEvent.sApsDataIndEvent.hAPduInst);
#endif

    /* ZDO needs its own flag. */
    make_data_ind(&ev, 0, ZPS_E_ADDR_MODE_SHORT, 0, pl, 1);
    CHECK(!HUBNCP_bPassthrough(0, &ev));
    mode[3] = HUBNCP_MODE_PASSTHROUGH_ZDO;
    cmd(E_SL_MSG_HUB_SET_MODE_REQ, mode, 4);
    g_nframes = 0;
    CHECK(HUBNCP_bPassthrough(0, &ev));
    CHECK_EQ(g_frames[0].type, E_SL_MSG_HUB_APS_IND);
    CHECK_EQ(u8GetApduUse(), 0);

    /* Other events pass through untouched. */
    memset(&ev, 0, sizeof ev);
    ev.eType = ZPS_EVENT_APS_DATA_CONFIRM;
    CHECK(!HUBNCP_bPassthrough(0, &ev));
}

static uint16 restore_core_req(uint8 *r, uint32 txn, uint8 channel)
{
    memset(r, 0, 44);
    r[0] = OCBEXP_ABI_VERSION; r[1] = OCBEXP_SCHEMA_VERSION; put32(&r[2], txn);
    put16(&r[6], 0x6A6A);
    put64(&r[8], 0xDDDDDDDDDDDDDDDDULL);
    r[16] = channel; r[17] = 9; r[18] = 4;
    memset(&r[19], 0x42, 16);
    put32(&r[35], 100000);
    put32(&r[39], 20000);
    r[43] = HUBNCP_RESTORE_FLAG_RESET;
    return 44;
}

static void test_restore_core(void)
{
    uint8 r[44];
    const uint8 *d;
    g_test = "restore_core";
    reset_fakes();
    HUBNCP_vBoot();

    restore_core_req(r, 0xA5A5A5A5, 15);
    cmd(E_SL_MSG_HUB_RESTORE_CORE_REQ, r, 44);
    CHECK_EQ(g_nframes, 2);
    CHECK_EQ(g_frames[1].type, E_SL_MSG_HUB_RESTORE_CORE_RSP);
    CHECK_EQ(g_frames[1].len, HUBNCP_RESTORE_CORE_RSP_LEN);
    CHECK_EQ(be32(&g_frames[1].data[2]), 0xA5A5A5A5);
    CHECK_EQ(g_frames[1].data[6], OCBEXP_STATUS_LOCKED);
    CHECK_EQ(g_restoreCalls, 0);

    g_unlocked = TRUE; g_unlockTxn = 0xA5A5A5A5;
    r[0] = 9;
    cmd(E_SL_MSG_HUB_RESTORE_CORE_REQ, r, 44);
    CHECK_EQ(g_frames[1].data[6], OCBEXP_STATUS_BAD_VERSION);

    restore_core_req(r, 0xA5A5A5A5, 27);
    cmd(E_SL_MSG_HUB_RESTORE_CORE_REQ, r, 44);
    CHECK_EQ(g_frames[1].data[6], HUBNCP_RESTORE_STATUS_INVALID_PARAMETER);
    restore_core_req(r, 0xA5A5A5A5, 15);
    memset(&r[19], 0, 16);
    cmd(E_SL_MSG_HUB_RESTORE_CORE_REQ, r, 44);
    CHECK_EQ(g_frames[1].data[6], HUBNCP_RESTORE_STATUS_INVALID_PARAMETER);
    CHECK_EQ(g_restoreCalls, 0);

    /* Never over a network. */
    restore_core_req(r, 0xA5A5A5A5, 15);
    sZllState.eNodeState = E_RUNNING;
    cmd(E_SL_MSG_HUB_RESTORE_CORE_REQ, r, 44);
    CHECK_EQ(g_frames[1].data[6], HUBNCP_RESTORE_STATUS_NOT_FACTORY_NEW);
    sZllState.eNodeState = E_STARTUP;
    sBDB.sAttrib.bbdbNodeIsOnANetwork = TRUE;
    cmd(E_SL_MSG_HUB_RESTORE_CORE_REQ, r, 44);
    CHECK_EQ(g_frames[1].data[6], HUBNCP_RESTORE_STATUS_NOT_FACTORY_NEW);
    sBDB.sAttrib.bbdbNodeIsOnANetwork = FALSE;
    CHECK_EQ(g_restoreCalls, 0);
    /* Nor over another firmware's persisted state (node state 3). */
    {
        tsZllState st;
        memset(&st, 0, sizeof st);
        st.eState = NOT_FACTORY_NEW; st.eNodeState = E_RUNNING; st.u8DeviceType = 1;
        CHECK_EQ(HUBNCP_u8CheckPersistedState(PDM_E_STATUS_OK, sizeof st, &st), HUBNCP_PERSIST_NOT_COORDINATOR);
        cmd(E_SL_MSG_HUB_RESTORE_CORE_REQ, r, 44);
        CHECK_EQ(g_frames[1].data[6], HUBNCP_RESTORE_STATUS_NOT_FACTORY_NEW);
        CHECK_EQ(g_restoreCalls, 0);
        CHECK_EQ(HUBNCP_u8CheckPersistedState(PDM_E_STATUS_INVLD_PARAM, 0, &st), HUBNCP_PERSIST_OK);
    }

    /* Wrong length: outer status only. */
    cmd(E_SL_MSG_HUB_RESTORE_CORE_REQ, r, 43);
    CHECK_EQ(g_nframes, 1);
    check_outer(&g_frames[0], E_SL_MSG_HUB_RESTORE_CORE_REQ, E_SL_MSG_STATUS_INCORRECT_PARAMETERS);

    /* Success. */
    cmd(E_SL_MSG_HUB_RESTORE_CORE_REQ, r, 44);
    d = g_frames[1].data;
    CHECK_EQ(d[6], OCBEXP_STATUS_OK);
    CHECK_EQ(g_restoreCalls, 1);
    CHECK_EQ(g_restore.sPersist.u16VsPanId, 0x6A6A);
    CHECK_EQ(g_restore.sPersist.u64ExtPanId, 0xDDDDDDDDDDDDDDDDULL);
    CHECK_EQ(g_restore.sPersist.u8VsChannel, 15);
    CHECK_EQ(g_restore.sPersist.u8UpdateId, 9);
    CHECK_EQ(g_restore.sPersist.u8ActiveKeySeqNumber, 4);
    CHECK_EQ(g_restore.sPersist.u16NwkAddr, 0x0000);
    CHECK_EQ(g_restore.sPersist.u8CapabilityInformation, 0x8F); /* kept */
    CHECK_EQ(g_restore.u64TcAddress, IEEE_SELF);
    CHECK_EQ(g_restore.u32OutgoingFrameCounter, 100000);
    CHECK_EQ(g_restore.u16NtTable, 0);
    CHECK_EQ(g_restore.u16AddressLkmp, 0);
    CHECK_EQ(g_restore.u16KeyDescTableSize, 0);
    CHECK(g_restore.psAplDefaultApsKeyDescriptorEntry == NULL);
    CHECK_EQ(g_restore.u8KeyType, 2);
    CHECK_EQ(g_restoreKey[0], 0x42);
    CHECK_EQ(g_restoreKey[15], 0x42);
    CHECK_EQ(g_nib.sTbl.u32OutFC, 100000);
    CHECK_EQ(g_inFc[0], 0); CHECK_EQ(g_inFc[NT_SIZE - 1], 0);
    CHECK_EQ(g_tcKey.u32OutgoingFrameCounter, 20000);
    CHECK_EQ(g_keyTable[0].u32OutgoingFrameCounter, 20000);
    CHECK_EQ(g_chanMask, 1UL << 15);
    CHECK_EQ(g_useEpid, 0xDDDDDDDDDDDDDDDDULL);
    CHECK_EQ(g_activeCalls, 1);
    CHECK_EQ(g_saveCalls, 1);
    CHECK_EQ(g_pdmSaves, 1);
    CHECK_EQ(sZllState.eNodeState, E_RUNNING);
    CHECK_EQ(sZllState.eState, NOT_FACTORY_NEW);
    CHECK_EQ(sZllState.u8DeviceType, 0);
    CHECK_EQ(sZllState.u8MyChannel, 15);
    CHECK(sBDB.sAttrib.bbdbNodeIsOnANetwork);
    CHECK_EQ(be32(&d[7]), 100000);
    CHECK_EQ(be32(&d[11]), 20000);
    CHECK_EQ(d[15], HUBNCP_RESTORE_NOTE_IEEE_KEPT);
    /* Reset scheduled and the unlock dropped. */
    CHECK(bResetIssued);
    CHECK_EQ(u8ResetReason, DIAG_RESET_REASON_HUB_RESTORE);
    CHECK_EQ(g_timerStarts, 1);
    CHECK_EQ(g_lockCalls, 1);

    /* An APS counter above the floor is kept; a stack that ignored the
     * restore point's NWK counter still gets the floor from the firmware. */
    reset_fakes();
    g_unlocked = TRUE; g_unlockTxn = 1;
    g_tcKey.u32OutgoingFrameCounter = 50000;
    g_restoreSetsFc = FALSE;
    restore_core_req(r, 1, 20);
    r[43] = 0; /* no reset */
    cmd(E_SL_MSG_HUB_RESTORE_CORE_REQ, r, 44);
    CHECK_EQ(g_frames[1].data[6], OCBEXP_STATUS_OK);
    CHECK_EQ(g_tcKey.u32OutgoingFrameCounter, 50000);
    CHECK_EQ(g_nib.sTbl.u32OutFC, 100000);
    CHECK(!bResetIssued);
    CHECK_EQ(g_lockCalls, 0);
    g_restoreSetsFc = TRUE;
}

static void test_restore_device_and_finish(void)
{
    uint8 r[33], f[6];
    const uint8 *d;
    g_test = "restore_device";
    reset_fakes();
    HUBNCP_vBoot();
    g_unlocked = TRUE; g_unlockTxn = 77;
    memset(r, 0, sizeof r);
    r[0] = OCBEXP_ABI_VERSION; r[1] = OCBEXP_SCHEMA_VERSION; put32(&r[2], 77);
    put64(&r[6], IEEE_DEV); put16(&r[14], 0x4321);
    r[16] = HUBNCP_RESTORE_DEV_HAS_KEY | HUBNCP_RESTORE_DEV_IS_CHILD;
    memset(&r[17], 0x99, 16);

    cmd(E_SL_MSG_HUB_RESTORE_DEVICE_REQ, r, 33);
    CHECK_EQ(g_frames[1].len, HUBNCP_RESTORE_DEVICE_RSP_LEN);
    CHECK_EQ(g_frames[1].data[6], HUBNCP_RESTORE_STATUS_NOT_RUNNING);
    CHECK_EQ(g_linkKeyAdds, 0);

    make_running();
    cmd(E_SL_MSG_HUB_RESTORE_DEVICE_REQ, r, 33);
    d = g_frames[1].data;
    CHECK_EQ(d[6], OCBEXP_STATUS_OK);
    CHECK_EQ(be64(&d[7]), IEEE_DEV);
    CHECK_EQ(d[15], HUBNCP_RESTORE_NOTE_CHILD_DEMOTED);
    CHECK_EQ(d[16], ZPS_E_SUCCESS);
    CHECK_EQ(d[17], ZPS_E_SUCCESS);
    CHECK_EQ(g_mapAddNwk, 0x4321);
    CHECK_EQ(g_mapAddIeee, IEEE_DEV);
    CHECK_EQ(g_linkKeyIeee, IEEE_DEV);
    CHECK_EQ(g_linkKey[0], 0x99);

    /* Full address map and a refused key are reported, not fatal. */
    g_mapAddResult = FALSE;
    g_linkKeyStatus = 0x80;
    r[16] = HUBNCP_RESTORE_DEV_HAS_KEY;
    cmd(E_SL_MSG_HUB_RESTORE_DEVICE_REQ, r, 33);
    d = g_frames[1].data;
    CHECK_EQ(d[6], OCBEXP_STATUS_OK);
    CHECK_EQ(d[15], HUBNCP_RESTORE_NOTE_MAP_IGNORED | HUBNCP_RESTORE_NOTE_KEY_FAILED);
    CHECK_EQ(d[17], 0x80);

    /* Key flag with a zero key is invalid. */
    memset(&r[17], 0, 16);
    cmd(E_SL_MSG_HUB_RESTORE_DEVICE_REQ, r, 33);
    CHECK_EQ(g_frames[1].data[6], HUBNCP_RESTORE_STATUS_INVALID_PARAMETER);

    /* Locked: nothing applied. */
    g_unlocked = FALSE;
    g_linkKeyAdds = 0;
    memset(&r[17], 0x99, 16);
    cmd(E_SL_MSG_HUB_RESTORE_DEVICE_REQ, r, 33);
    CHECK_EQ(g_frames[1].data[6], OCBEXP_STATUS_LOCKED);
    CHECK_EQ(g_linkKeyAdds, 0);

    g_test = "restore_finish";
    g_unlocked = TRUE;
    g_flashTclk[0] = IEEE_DEV;
    g_mapNwk[0] = 0x4321;
    f[0] = OCBEXP_ABI_VERSION; f[1] = OCBEXP_SCHEMA_VERSION; put32(&f[2], 77);
    g_saveCalls = 0;
    cmd(E_SL_MSG_HUB_RESTORE_FINISH_REQ, f, 6);
    CHECK_EQ(g_frames[1].type, E_SL_MSG_HUB_RESTORE_FINISH_RSP);
    CHECK_EQ(g_frames[1].len, HUBNCP_RESTORE_FINISH_RSP_LEN);
    CHECK_EQ(g_frames[1].data[6], OCBEXP_STATUS_OK);
    CHECK_EQ(g_frames[1].data[7], 1);
    CHECK_EQ(g_frames[1].data[8], 1);
    CHECK_EQ(g_saveCalls, 1);
    CHECK(!g_unlocked);
}

static uint8 mode_now(void)
{
    cmd(E_SL_MSG_HUB_INFO_REQ, (const uint8 *)"\x01\x00\x00\x01\x00", 5);
    return g_frames[1].data[56];
}

/* A stock host's first command turns the hub modes off; the hub's own
 * commands (crates/hub-zigate src/msg.rs) never do. */
static void test_stock_host_clears_modes(void)
{
    static const uint16 stock[] = {0x0002, 0x0009, 0x0015, 0x0016, 0x0022, 0x0023, 0x0530};
    static const uint16 hub[] = {0x0010, 0x0011, 0x0012, 0x0020, 0x0021, 0x0024, 0x0049, 0x004A,
                                 0x0806, 0x0807, 0x0D12, 0x0D14, 0x0D15, 0x0D16, 0x0D20, 0x0D21,
                                 0x0D22, 0x0D23, 0x0D30, 0x0D31, 0x0D32, 0x0D33, 0x0D34, 0x0D36};
    uint8 r[4] = {1, 0, 7, HUBNCP_MODE_PASSTHROUGH_ZCL | HUBNCP_MODE_PASSTHROUGH_ZDO};
    unsigned i;
    g_test = "stock_host_clears_modes";
    reset_fakes();
    HUBNCP_vBoot();
    cmd(E_SL_MSG_HUB_SET_MODE_REQ, r, 4);
    for (i = 0; i < sizeof hub / sizeof hub[0]; i++) {
        HUBNCP_vObserveHostCommand(hub[i]);
        CHECK_EQ(mode_now(), 3);
    }
    for (i = 0; i < sizeof stock / sizeof stock[0]; i++) {
        cmd(E_SL_MSG_HUB_SET_MODE_REQ, r, 4);
        CHECK_EQ(mode_now(), 3);
        HUBNCP_vObserveHostCommand(stock[i]);
        CHECK_EQ(mode_now(), 0);
    }
}

/* Last: the refusal latches for the rest of the boot. */
static void test_stack_records(void)
{
    uint8 buf[256];
    uint16 n = 0xFFFF;
    uint8 r[3] = {1, 0, 9};
    g_test = "stack_records";
    reset_fakes();
    /* This image's own record, at the length its stack reads: read, and
     * saved back. */
    g_pdmRecId = 0xF101; g_pdmRecLen = 120; memset(g_pdmRec, 0x5A, sizeof g_pdmRec);
    g_realReads = 0;
    g_realSaves = 0;
    CHECK_EQ(__wrap_PDM_eReadDataFromRecord(0xF101, buf, 120, &n), PDM_E_STATUS_OK);
    CHECK_EQ(g_realReads, 1);
    CHECK_EQ(n, 120);
    CHECK(!HUBNCP_bStackRecordsRejected());
    CHECK_EQ(__wrap_PDM_eSaveRecordData(0xF101, buf, 120), PDM_E_STATUS_OK);
    CHECK_EQ(g_realSaves, 1);
    /* No record: the read goes on (the library answers it). */
    CHECK_EQ(__wrap_PDM_eReadDataFromRecord(0xF105, buf, 32, &n), PDM_E_STATUS_INVLD_PARAM);
    CHECK_EQ(g_realReads, 2);
    CHECK(!HUBNCP_bStackRecordsRejected());
    /* Another firmware's longer table: nothing copied. */
    g_pdmRecLen = 200;
    memset(buf, 0xA5, sizeof buf); n = 0xFFFF;
    CHECK_EQ(__wrap_PDM_eReadDataFromRecord(0xF101, buf, 120, &n), PDM_E_STATUS_USER_BUFFER_SIZE);
    CHECK_EQ(g_realReads, 2);
    CHECK_EQ(n, 0);
    CHECK_EQ(buf[0], 0xA5); CHECK_EQ(buf[255], 0xA5);
    /* Every later stack record too, even one of the right length. */
    g_pdmRecId = 0xF105; g_pdmRecLen = 32;
    CHECK_EQ(__wrap_PDM_eReadDataFromRecord(0xF105, buf, 32, &n), PDM_E_STATUS_USER_BUFFER_SIZE);
    CHECK_EQ(g_realReads, 2);
    /* Application records are read as before. */
    g_pdmRecId = PDM_ID_APP_TX_POWER; g_pdmRecLen = 5;
    CHECK_EQ(__wrap_PDM_eReadDataFromRecord(PDM_ID_APP_TX_POWER, buf, 5, &n), PDM_E_STATUS_OK);
    CHECK_EQ(g_realReads, 3);
    /* From the refusal on (inside zps_eAplAfInit, before its save of all
     * records) no stack record is written; application records are. */
    CHECK_EQ(__wrap_PDM_eSaveRecordData(0xF101, buf, 120), PDM_E_STATUS_NOT_SAVED);
    CHECK_EQ(__wrap_PDM_eSaveRecordData(0xF100, buf, 24), PDM_E_STATUS_NOT_SAVED);
    CHECK_EQ(__wrap_PDM_eSaveRecordData(0xF000, buf, 8), PDM_E_STATUS_NOT_SAVED);
    CHECK_EQ(g_realSaves, 1);
    CHECK_EQ(__wrap_PDM_eSaveRecordData(PDM_ID_APP_TX_POWER, buf, 1), PDM_E_STATUS_OK);
    CHECK_EQ(g_realSaves, 2);
    /* Node state 3 until an erase; a network start does not clear it. */
    CHECK(HUBNCP_bStackRecordsRejected());
    cmd(E_SL_MSG_HUB_NET_STATE_REQ, r, 3);
    CHECK_EQ(g_frames[1].data[4], HUBNCP_NODE_PERSIST_REJECTED);
    {
        ZPS_tsAfEvent ev; memset(&ev, 0, sizeof ev);
        ev.eType = ZPS_EVENT_NWK_STARTED;
        HUBNCP_vObserveStackEvent(&ev);
    }
    cmd(E_SL_MSG_HUB_NET_STATE_REQ, r, 3);
    CHECK_EQ(g_frames[1].data[4], HUBNCP_NODE_PERSIST_REJECTED);
    CHECK_EQ(__wrap_PDM_eSaveRecordData(0xF100, buf, 24), PDM_E_STATUS_NOT_SAVED);
    CHECK_EQ(g_realSaves, 2);
    HUBNCP_vBoot();
    CHECK_EQ(g_frames[g_nframes - 1].data[8], HUBNCP_NODE_PERSIST_REJECTED);
    cmd(E_SL_MSG_HUB_INFO_REQ, (const uint8 *)"\x01\x00\x00\x01\x00", 5);
}

int main(void)
{
    test_ready();
    test_unknown_type();
    test_info();
    test_set_mode();
    test_aps_send();
    test_net_state();
    test_read_record_exact();
    test_persisted_state();
    test_resumed_network();
    test_start_report();
    test_flash_slots_without_keys();
    test_table_page();
    test_link_key();
    test_passthrough();
    test_restore_core();
    test_restore_device_and_finish();
    test_stock_host_clears_modes();
    test_stack_records();
    printf("hub_ncp host tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
