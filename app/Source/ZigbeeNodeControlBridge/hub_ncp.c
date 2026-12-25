/****************************************************************************
 *
 * Hub NCP ABI 1.0 (HUB_NCP=1 builds only). See hub_ncp.h and
 * docs/HUB_NCP_ABI.md.
 *
 * Every handler runs synchronously in the application main loop (serial RX
 * dispatch or the BDB/ZPS event callback), never in an interrupt, so the
 * shared diagnostic TX buffer cannot be in use by another response while a
 * handler writes into it.
 *
 * Security-relevant writes (RESTORE_*) require the experimental
 * trusted-local-serial unlock of ocb_experimental.c. That unlock is an
 * accidental-invocation guard, not authentication: possession of the local
 * UART is the trust boundary, as for EZSP and Z-Stack NCPs.
 *
 ****************************************************************************/

#include <jendefs.h>
#include <string.h>
#include "SerialLink.h"
#include "app_common.h"
#include "AppApi.h"
#include "AppHardwareApi.h"
#include "AHI_AES.h"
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
#include "zps_gen.h"
#include "bdb_api.h"
#include "ZTimer.h"
#include "rnd_pub.h"
#include "zcl_options.h"
#include "custom_diag.h"
#include "rf_module.h"
#include "ocb_experimental.h"
#include "zigate_apdu_diag.h"
#include "hub_ncp.h"

#ifndef OCB_KEY_EXPORT_RESTORE_EXPERIMENTAL
#error "HUB_NCP requires OCB_KEY_EXPORT_RESTORE_EXPERIMENTAL"
#endif

#define HUBNCP_STATIC_ASSERT(cond, tag) \
    typedef char hubncp_static_assert_##tag[(cond) ? 1 : -1]

#define HUBNCP_IEEE_NA            (0xFFFFFFFFFFFFFFFFULL)
#define HUBNCP_IND_TRUNCATED      (0x10U)
#define HUBNCP_IND_PAYLOAD_MAX    (127U)
#define HUBNCP_RESTORE_RESET_MS   (100U)
#define HUBNCP_NT_REL_CHILD       (1U)

HUBNCP_STATIC_ASSERT(HUBNCP_INFO_RSP_LEN <= DIAG_TX_BUFFER_SIZE, info_fits);
HUBNCP_STATIC_ASSERT(HUBNCP_NET_STATE_RSP_LEN <= DIAG_TX_BUFFER_SIZE, net_fits);
HUBNCP_STATIC_ASSERT(HUBNCP_TABLE_PAGE_HDR_LEN + 11U * HUBNCP_TABLE_PAGE_MAX_ROWS
                         <= DIAG_TX_BUFFER_SIZE, page_fits);
HUBNCP_STATIC_ASSERT(HUBNCP_RESTORE_DEVICE_RSP_LEN <= DIAG_TX_BUFFER_SIZE, dev_fits);
/* Frames longer than MAX_PACKET_SIZE never reach a handler; the APDU size
 * (100 B in this configuration) bounds APS_SEND payloads at run time. */
HUBNCP_STATIC_ASSERT(HUBNCP_APS_SEND_HDR_LEN + HUBNCP_IND_PAYLOAD_MAX < MAX_PACKET_SIZE,
                     send_fits);
HUBNCP_STATIC_ASSERT(sizeof(((ZPS_tsNwkSecMaterialSet *)0)->au8Key) == 16U, nwk_key);

/* Exported by v2395 libZPSAPL_LEGACY_JN516x.a, omitted from the public
 * header; the same declaration as app_Znc_cmds.c and ocb_experimental.c. */
extern PUBLIC bool_t zps_bGetFlashCredential(uint64 u64IeeeAddr,
                                              AESSW_Block_u *puKey,
                                              uint16 *pu16Index,
                                              bool_t bTcCred,
                                              bool_t bUpdate);

/* Application state owned elsewhere. */
extern bool_t bResetIssued;
extern uint8  u8ResetReason;
extern uint8  u8IdTimer;
extern bool_t bCtrlFlow;

/* Six bytes of new RAM in total: the image has little linker margin. */
PRIVATE uint8  s_u8Mode;
PRIVATE bool_t s_bNwkUp;
/* The last ZPS_eAplZdoStartStack() of BDB's coordinator start returned
 * success (HUBNCP_vObserveStackStart). */
PRIVATE bool_t s_bStartOk;
PRIVATE uint32 s_u32BootNonce;
/* A successful start (0x8024 status 0 or 1) was reported in this boot. */
PRIVATE bool_t s_bStartReported;
/* Why the persisted state was rejected at boot (0: it was not). */
PRIVATE uint8  s_u8PersistReject;
/* The first stack record whose read was refused at its length (0: none). */
PRIVATE uint16 s_u16StackRecordRejected;

/****************************************************************************/
/***        Helpers                                                       ***/
/****************************************************************************/

PRIVATE void vHubWipe(void *pvData, uint16 u16Length)
{
    volatile uint8 *pu8 = (volatile uint8 *)pvData;
    while (u16Length-- != 0U)
    {
        *pu8++ = 0U;
    }
}

/* The stock correlated-by-command 0x8000 status frame. */
PRIVATE void vHubSendOuter(uint16 u16Type, uint8 u8Status, uint8 u8Seq,
                           uint8 u8RequestSent)
{
    uint8 au8Status[8];
    uint8 u8Length = 0;

    ZNC_BUF_U8_UPD  (&au8Status[u8Length], u8Status,            u8Length);
    ZNC_BUF_U8_UPD  (&au8Status[u8Length], u8Seq,               u8Length);
    ZNC_BUF_U16_UPD (&au8Status[u8Length], u16Type,             u8Length);
    ZNC_BUF_U8_UPD  (&au8Status[u8Length], u8RequestSent,       u8Length);
    ZNC_BUF_U8_UPD  (&au8Status[u8Length], u8Seq,               u8Length);
    ZNC_BUF_U8_UPD  (&au8Status[u8Length], PDUM_u8GetNpduUse(), u8Length);
    ZNC_BUF_U8_UPD  (&au8Status[u8Length], u8GetApduUse(),      u8Length);
    vSL_WriteMessage(E_SL_MSG_STATUS, u8Length, au8Status, 0);
}

PRIVATE void vHubReject(uint16 u16Type)
{
    vHubSendOuter(u16Type, E_SL_MSG_STATUS_INCORRECT_PARAMETERS, 0U, 0U);
}

PRIVATE uint8 u8HubSat(uint32 u32Value)
{
    return (u32Value > 0xFFUL) ? 0xFFU : (uint8)u32Value;
}

PRIVATE bool_t bHubIeeeValid(uint64 u64Ieee)
{
    return u64Ieee != 0ULL && u64Ieee != HUBNCP_IEEE_NA;
}

PRIVATE uint8 u8HubNodeState(void)
{
    if (s_u8PersistReject != HUBNCP_PERSIST_OK)
    {
        return HUBNCP_NODE_PERSIST_REJECTED;
    }
    if (sZllState.eNodeState != E_RUNNING)
    {
        return HUBNCP_NODE_NO_NETWORK;
    }
    return s_bNwkUp ? HUBNCP_NODE_NETWORK_UP : HUBNCP_NODE_NETWORK_DOWN;
}

/* The IEEE of flash TCLK slot i when the slot holds a link key, else
 * HUBNCP_IEEE_NA. The slot's IEEE mapping alone is not enough: after a
 * whole-flash erase (the credential sector at 0x48000 erased, the PDM in
 * EEPROM kept) ZPS_u64GetFlashMappedIeeeAddress() still returned a stale
 * IEEE for five slots on a JN5169 without any credential behind them. */
PRIVATE uint64 u64HubFlashTclkIeee(uint16 i)
{
    AESSW_Block_u uKey;
    uint16 u16Index = 0U;
    bool_t bKey;
    uint64 u64Ieee = ZPS_u64GetFlashMappedIeeeAddress(i);

    if (!bHubIeeeValid(u64Ieee))
    {
        return HUBNCP_IEEE_NA;
    }
    bKey = zps_bGetFlashCredential(u64Ieee, &uKey, &u16Index, FALSE, FALSE);
    vHubWipe(&uKey, sizeof(uKey));
    return bKey ? u64Ieee : HUBNCP_IEEE_NA;
}

PRIVATE uint8 u8HubFlashTclkUsed(void)
{
    uint8 u8Used = 0U;
    uint16 i;
    for (i = 0; i < ZNC_MAX_TCLK_DEVICES; i++)
    {
        if (bHubIeeeValid(u64HubFlashTclkIeee(i)))
        {
            u8Used++;
        }
    }
    return u8Used;
}

PRIVATE uint8 u8HubAddrMapUsed(ZPS_tsNwkNib *psNib)
{
    uint8 u8Used = 0U;
    uint16 i;
    for (i = 0; i < psNib->sTblSize.u16AddrMap; i++)
    {
        if (psNib->sTbl.pu16AddrMapNwk[i] < 0xFFF8U)
        {
            u8Used++;
        }
    }
    return u8Used;
}

/* An experimental-unlock-gated request's common prefix (OCB ABI 1 / schema
 * 1 / transaction). Returns the typed status the request gets. */
PRIVATE uint8 u8HubRestorePrefix(const uint8 *pu8Rx, uint32 *pu32Transaction)
{
    *pu32Transaction = ZNC_RTN_U32(pu8Rx, 2);
    if (pu8Rx[0] != OCBEXP_ABI_VERSION || pu8Rx[1] != OCBEXP_SCHEMA_VERSION)
    {
        return OCBEXP_STATUS_BAD_VERSION;
    }
    if (!OCBEXP_bIsUnlocked(*pu32Transaction))
    {
        return OCBEXP_STATUS_LOCKED;
    }
    return OCBEXP_STATUS_OK;
}

PRIVATE uint8 u8HubRestoreRspPrefix(uint8 *pu8Tx, uint32 u32Transaction,
                                    uint8 u8Status)
{
    uint8 u8Length = 0;
    ZNC_BUF_U8_UPD  (&pu8Tx[u8Length], OCBEXP_ABI_VERSION,    u8Length);
    ZNC_BUF_U8_UPD  (&pu8Tx[u8Length], OCBEXP_SCHEMA_VERSION, u8Length);
    ZNC_BUF_U32_UPD (&pu8Tx[u8Length], u32Transaction,        u8Length);
    ZNC_BUF_U8_UPD  (&pu8Tx[u8Length], u8Status,              u8Length);
    return u8Length; /* 7 */
}

/****************************************************************************/
/***        Boot and stack observation                                    ***/
/****************************************************************************/

PUBLIC PDM_teStatus HUBNCP_eReadRecordExact(uint16 u16Id,
                                           void *pvBuffer,
                                           uint16 u16Size,
                                           uint16 *pu16Stored)
{
    uint16 u16Length = 0U;

    *pu16Stored = 0U;
    if (!PDM_bDoesDataExist(u16Id, &u16Length))
    {
        return PDM_E_STATUS_INVLD_PARAM;
    }
    *pu16Stored = u16Length;
    if (u16Length != u16Size)
    {
        return PDM_E_STATUS_USER_BUFFER_SIZE;
    }
    return PDM_eReadDataFromRecord(u16Id, pvBuffer, u16Size, pu16Stored);
}

/* Every PDM read goes through here (-Wl,--wrap=PDM_eReadDataFromRecord):
 * the stack loads its own records (vLoadNwkRecord, vLoadAplRecord,
 * ZPS_vTcInitFlash) at the lengths of its tables in this build, and
 * PDM_eReadDataFromRecord copies the stored length whatever the buffer's
 * (HUBNCP_eReadRecordExact). Another firmware's tables (other sizes, another
 * SDK's layout) would overrun them or be half read: such a record is not
 * read, nor is any stack record after it, so the stack starts factory new
 * rather than from a mix. Application records are read as before. */
PUBLIC PDM_teStatus __real_PDM_eReadDataFromRecord(uint16 u16IdValue,
                                                   void *pvDataBuffer,
                                                   uint16 u16DataBufferLength,
                                                   uint16 *pu16DataBytesRead);
PUBLIC PDM_teStatus __wrap_PDM_eReadDataFromRecord(uint16 u16IdValue,
                                                   void *pvDataBuffer,
                                                   uint16 u16DataBufferLength,
                                                   uint16 *pu16DataBytesRead)
{
    uint16 u16Stored = 0U;

    if (u16IdValue >= HUBNCP_STACK_RECORD_FIRST &&
        u16IdValue <= HUBNCP_STACK_RECORD_LAST)
    {
        if (s_u16StackRecordRejected == 0U &&
            PDM_bDoesDataExist(u16IdValue, &u16Stored) &&
            u16Stored != u16DataBufferLength)
        {
            s_u16StackRecordRejected = u16IdValue;
        }
        if (s_u16StackRecordRejected != 0U)
        {
            if (pu16DataBytesRead != NULL)
            {
                *pu16DataBytesRead = 0U;
            }
            return PDM_E_STATUS_USER_BUFFER_SIZE;
        }
    }
    return __real_PDM_eReadDataFromRecord(u16IdValue, pvDataBuffer,
                                          u16DataBufferLength,
                                          pu16DataBytesRead);
}

/* Every PDM save goes through here (-Wl,--wrap=PDM_eSaveRecordData). Every
 * boot, zps_eAplAfInit() saves all the stack's records back from RAM, and
 * the factory-new start sets the NIB's channel and PAN, which saves it too:
 * after a refused read that would write this build's defaults over another
 * firmware's network. While the persisted state is rejected (node state 3)
 * no stack record is written: not before an erase (0x0012) after a refused
 * stack record, not before a network starts (ZPS_EVENT_NWK_STARTED, then
 * the full save of APP_vSendJoinedFormEventToHost) after a refused
 * application record. Application records are saved as before. */
PUBLIC PDM_teStatus __real_PDM_eSaveRecordData(uint16 u16IdValue,
                                               void *pvDataBuffer,
                                               uint16 u16Datalength);
PUBLIC PDM_teStatus __wrap_PDM_eSaveRecordData(uint16 u16IdValue,
                                               void *pvDataBuffer,
                                               uint16 u16Datalength)
{
    if (u16IdValue >= HUBNCP_STACK_RECORD_FIRST &&
        u16IdValue <= HUBNCP_STACK_RECORD_LAST &&
        (s_u16StackRecordRejected != 0U ||
         s_u8PersistReject != HUBNCP_PERSIST_OK))
    {
        return PDM_E_STATUS_NOT_SAVED;
    }
    return __real_PDM_eSaveRecordData(u16IdValue, pvDataBuffer,
                                      u16Datalength);
}

PUBLIC bool_t HUBNCP_bStackRecordsRejected(void)
{
    if (s_u16StackRecordRejected == 0U)
    {
        return FALSE;
    }
    s_u8PersistReject = HUBNCP_PERSIST_STACK_RECORD;
    return TRUE;
}

PUBLIC void HUBNCP_vObserveHostCommand(uint16 u16Type)
{
    switch (u16Type)
    {
        /* zigbee-herdsman (Zigbee2MQTT) starts with 0x0011 (a reset: the
         * modes are volatile anyway) then 0x0002; zigpy-zigate (ZHA) with
         * 0x0002, 0x0016, 0x0010, 0x0009, without a reset. The rest are the
         * stock state queries and the stock data request. 0x0010 is left
         * out: the zigbee-rs hub sends it to a radio without the hub ABI.
         * The hub never sends any of these (crates/hub-zigate src/msg.rs),
         * so they cannot come from the session that turned the modes on. */
        case E_SL_MSG_SET_RAWMODE:
        case E_SL_MSG_NETWORK_STATE_REQ:
        case E_SL_MSG_GET_DISPLAY_ADDRESS_MAP_TABLE:
        case E_SL_MSG_SET_TIMESERVER:
        case E_SL_MSG_SET_SECURITY:
        case E_SL_MSG_SET_DEVICETYPE:
        case E_SL_MSG_SEND_RAW_APS_DATA_PACKET:
            s_u8Mode = 0U;
            break;
        default:
            break;
    }
}

PUBLIC uint8 HUBNCP_u8CheckPersistedState(PDM_teStatus eStatus,
                                          uint16 u16BytesRead,
                                          const tsZllState *psState)
{
    uint8 u8Reason = HUBNCP_PERSIST_OK;

    if (eStatus == PDM_E_STATUS_USER_BUFFER_SIZE)
    {
        /* A record of another size, not read (HUBNCP_eReadRecordExact). */
        u8Reason = HUBNCP_PERSIST_BAD_SIZE;
    }
    else if (eStatus != PDM_E_STATUS_OK && eStatus != PDM_E_STATUS_RECOVERED)
    {
        /* No record (a factory-new node) reads nothing; anything else is a
         * record that could not be read. */
        if (u16BytesRead != 0U)
        {
            u8Reason = HUBNCP_PERSIST_READ_FAILED;
        }
    }
    else if (u16BytesRead != (uint16)sizeof(tsZllState))
    {
        u8Reason = HUBNCP_PERSIST_BAD_SIZE;
    }
    else if ((psState->eState != FACTORY_NEW &&
              psState->eState != NOT_FACTORY_NEW &&
              psState->eState != PDM_UPDATE) ||
             (psState->eNodeState != E_STARTUP &&
              psState->eNodeState != E_RUNNING))
    {
        u8Reason = HUBNCP_PERSIST_BAD_STATE;
    }
    else if (psState->eNodeState == E_RUNNING &&
             (psState->eState != NOT_FACTORY_NEW ||
              psState->u8DeviceType != ZPS_ZDO_DEVICE_COORD))
    {
        u8Reason = HUBNCP_PERSIST_NOT_COORDINATOR;
    }
    s_u8PersistReject = u8Reason;
    return u8Reason;
}

PUBLIC void HUBNCP_vBoot(void)
{
    uint8 au8Tx[HUBNCP_READY_LEN];
    uint8 u8Length = 0;

    s_u8Mode = 0U;
    /* s_bNwkUp is not cleared here: .bss starts zeroed after every reset,
     * and a NWK_STARTED observed before this call must not be lost. */
    s_u32BootNonce = RND_u32GetRand(1U, 0xFFFFFFFFUL);

    ZNC_BUF_U8_UPD  (&au8Tx[u8Length], HUBNCP_REQ_VERSION,               u8Length);
    ZNC_BUF_U8_UPD  (&au8Tx[u8Length], HUBNCP_ABI_MAJOR,                 u8Length);
    ZNC_BUF_U8_UPD  (&au8Tx[u8Length], HUBNCP_ABI_MINOR,                 u8Length);
    ZNC_BUF_U32_UPD (&au8Tx[u8Length], s_u32BootNonce,                   u8Length);
    ZNC_BUF_U8_UPD  (&au8Tx[u8Length], CUSTOMDIAG_u8BootResetReason(),   u8Length);
    ZNC_BUF_U8_UPD  (&au8Tx[u8Length], u8HubNodeState(),                 u8Length);
    vSL_WriteMessage(E_SL_MSG_HUB_READY, u8Length, au8Tx, 0);
}

PUBLIC teHubStartReport HUBNCP_eStartReport(uint8 u8FormJoin)
{
    if (u8FormJoin == (uint8)BDB_E_ERROR_NODE_IS_ON_A_NWK)
    {
        return HUBNCP_START_REPORT_SEND;
    }
    if (s_bStartReported)
    {
        return HUBNCP_START_REPORT_DROP;
    }
    /* Only a success latches: a failure must not swallow a later
     * formation of the same boot. */
    if (u8FormJoin != 0U && u8FormJoin != 1U)
    {
        return HUBNCP_START_REPORT_FAILURE;
    }
    s_bStartReported = TRUE;
    return HUBNCP_START_REPORT_SEND;
}

PUBLIC void HUBNCP_vObserveStackStart(uint8 u8Status)
{
    s_bStartOk = (u8Status == (uint8)ZPS_E_SUCCESS);
    if (!s_bStartOk)
    {
        s_bNwkUp = FALSE;
    }
}

PUBLIC void HUBNCP_vObserveBdbInit(void)
{
    /* BDB_vStart() of a node on a network: the coordinator's stored network
     * was resumed with ZPS_eAplZdoStartStack() and BDB reports
     * BDB_EVENT_INIT_SUCCESS at once. Only a formation raises
     * ZPS_EVENT_NWK_STARTED, so without this a resumed network stayed
     * "stored, not up" for the whole boot (seen on a JN5169: the NWK frame
     * counter kept rising). A later ZPS_EVENT_NWK_FAILED_TO_START still
     * clears it. */
    /* BDB reports INIT_SUCCESS whatever the stack start returned
     * (bdb_start.c, bdb_nf.c): only an accepted start counts. */
    if (sZllState.eNodeState == E_RUNNING && sBDB.sAttrib.bbdbNodeIsOnANetwork &&
        s_bStartOk)
    {
        s_bNwkUp = TRUE;
    }
}

PUBLIC void HUBNCP_vObserveStackEvent(const ZPS_tsAfEvent *psStackEvent)
{
    if (psStackEvent->eType == ZPS_EVENT_NWK_STARTED)
    {
        /* A network the host formed replaces what was rejected (not the
         * stack records: no start is accepted before an erase). */
        s_bNwkUp = TRUE;
        if (s_u8PersistReject != HUBNCP_PERSIST_STACK_RECORD)
        {
            s_u8PersistReject = HUBNCP_PERSIST_OK;
        }
    }
    else if (psStackEvent->eType == ZPS_EVENT_NWK_FAILED_TO_START)
    {
        s_bNwkUp = FALSE;
    }
}

/****************************************************************************/
/***        Passthrough indications (0x8D35)                              ***/
/****************************************************************************/

PRIVATE void vHubEmitIndication(const ZPS_tsAfDataIndEvent *psInd)
{
    uint8   au8Tx[HUBNCP_APS_IND_HDR_LEN + HUBNCP_IND_PAYLOAD_MAX];
    uint8  *pu8Payload = (uint8 *)PDUM_pvAPduInstanceGetPayload(psInd->hAPduInst);
    uint16  u16Payload = PDUM_u16APduInstanceGetPayloadSize(psInd->hAPduInst);
    uint16  u16Length = 0;
    uint8   u8Flags = 0U;
    uint64  u64Src;
    uint64  u64Dst;

    if (psInd->u8DstAddrMode == ZPS_E_ADDR_MODE_GROUP)
    {
        u8Flags |= HUBNCP_IND_GROUP;
    }
    else if (psInd->u8DstAddrMode == ZPS_E_ADDR_MODE_SHORT &&
             psInd->uDstAddress.u16Addr >= 0xFFF8U)
    {
        u8Flags |= HUBNCP_IND_BROADCAST;
    }
    if (psInd->u8ApsAckMode != 0U)
    {
        u8Flags |= HUBNCP_IND_ACK_REQUESTED;
    }
    if (psInd->bFramePending)
    {
        u8Flags |= HUBNCP_IND_FRAME_PENDING;
    }
    if (u16Payload > HUBNCP_IND_PAYLOAD_MAX)
    {
        u16Payload = HUBNCP_IND_PAYLOAD_MAX;
        u8Flags |= HUBNCP_IND_TRUNCATED;
    }

    u64Src = (psInd->u8SrcAddrMode == ZPS_E_ADDR_MODE_IEEE) ?
             psInd->uSrcAddress.u64Addr : (uint64)psInd->uSrcAddress.u16Addr;
    u64Dst = (psInd->u8DstAddrMode == ZPS_E_ADDR_MODE_IEEE) ?
             psInd->uDstAddress.u64Addr : (uint64)psInd->uDstAddress.u16Addr;

    ZNC_BUF_U8_UPD  (&au8Tx[u16Length], HUBNCP_REQ_VERSION,          u16Length);
    ZNC_BUF_U8_UPD  (&au8Tx[u16Length], u8Flags,                     u16Length);
    ZNC_BUF_U8_UPD  (&au8Tx[u16Length], psInd->eStatus,              u16Length);
    ZNC_BUF_U8_UPD  (&au8Tx[u16Length], psInd->eSecurityStatus,      u16Length);
    ZNC_BUF_U16_UPD (&au8Tx[u16Length], psInd->u16ProfileId,         u16Length);
    ZNC_BUF_U16_UPD (&au8Tx[u16Length], psInd->u16ClusterId,         u16Length);
    ZNC_BUF_U8_UPD  (&au8Tx[u16Length], psInd->u8SrcEndpoint,        u16Length);
    ZNC_BUF_U8_UPD  (&au8Tx[u16Length], psInd->u8DstEndpoint,        u16Length);
    ZNC_BUF_U8_UPD  (&au8Tx[u16Length], psInd->u8SrcAddrMode,        u16Length);
    ZNC_BUF_U64_UPD (&au8Tx[u16Length], u64Src,                      u16Length);
    ZNC_BUF_U8_UPD  (&au8Tx[u16Length], psInd->u8DstAddrMode,        u16Length);
    ZNC_BUF_U64_UPD (&au8Tx[u16Length], u64Dst,                      u16Length);
    ZNC_BUF_U32_UPD (&au8Tx[u16Length], psInd->u32RxTime,            u16Length);
    ZNC_BUF_U8_UPD  (&au8Tx[u16Length], (uint8)u16Payload,           u16Length);
    if (u16Payload != 0U && pu8Payload != NULL)
    {
        memcpy(&au8Tx[u16Length], pu8Payload, u16Payload);
        u16Length += u16Payload;
    }
    vSL_WriteMessage(E_SL_MSG_HUB_APS_IND, u16Length, au8Tx,
                     psInd->u8LinkQuality);
}

PUBLIC bool_t HUBNCP_bPassthrough(uint8 u8LocalEndpoint,
                                  ZPS_tsAfEvent *psStackEvent)
{
    if (psStackEvent->eType != ZPS_EVENT_APS_DATA_INDICATION)
    {
        return FALSE;
    }
    if (u8LocalEndpoint == 0U)
    {
        if ((s_u8Mode & HUBNCP_MODE_PASSTHROUGH_ZDO) == 0U)
        {
            return FALSE;
        }
    }
    else
    {
        if ((s_u8Mode & HUBNCP_MODE_PASSTHROUGH_ZCL) == 0U)
        {
            return FALSE;
        }
#ifdef GREENPOWER_END_POINT_ID
        /* Green Power stays with the firmware's GP proxy. */
        if (u8LocalEndpoint == GREENPOWER_END_POINT_ID)
        {
            return FALSE;
        }
#endif
    }

    vHubEmitIndication(&psStackEvent->uEvent.sApsDataIndEvent);
    /* Same per-event ownership as the stock handlers, which free the APDU
     * of every data indication they route. */
    PDUM_eAPduFreeAPduInstance(psStackEvent->uEvent.sApsDataIndEvent.hAPduInst);
    return TRUE;
}

/****************************************************************************/
/***        0x0D30 HUB_INFO                                               ***/
/****************************************************************************/

PRIVATE void vHubHandleInfo(uint16 u16Len, const uint8 *pu8Rx)
{
    uint8         *pu8Tx = CUSTOMDIAG_pu8SharedTxBuffer();
    uint8          u8Length = 0;
    uint16         u16Token;
    ZPS_tsNwkNib  *psNib;
    ZPS_tsAplAib  *psAib;
    uint8          u8Keys = 0U, u8Groups = 0U;

    if (u16Len != HUBNCP_INFO_REQ_LEN || pu8Rx[0] != HUBNCP_REQ_VERSION)
    {
        vHubReject(E_SL_MSG_HUB_INFO_REQ);
        return;
    }
    u16Token = ZNC_RTN_U16(pu8Rx, 1);
    vHubSendOuter(E_SL_MSG_HUB_INFO_REQ, E_SL_MSG_STATUS_SUCCESS, 0U, 0U);

    psNib = ZPS_psNwkNibGetHandle(ZPS_pvAplZdoGetNwkHandle());
    psAib = ZPS_psAplAibGetAib();
    if (psAib != NULL && psAib->psAplDeviceKeyPairTable != NULL)
    {
        u8Keys = u8HubSat(psAib->psAplDeviceKeyPairTable->u16SizeOfKeyDescriptorTable);
    }
    if (psAib != NULL && psAib->psAplApsmeGroupTable != NULL)
    {
        u8Groups = u8HubSat(psAib->psAplApsmeGroupTable->u32SizeOfGroupTable);
    }

    ZNC_BUF_U8_UPD  (&pu8Tx[u8Length], HUBNCP_REQ_VERSION,      u8Length);
    ZNC_BUF_U16_UPD (&pu8Tx[u8Length], u16Token,                u8Length);
    ZNC_BUF_U8_UPD  (&pu8Tx[u8Length], HUBNCP_STATUS_OK,        u8Length);
    ZNC_BUF_U8_UPD  (&pu8Tx[u8Length], HUBNCP_ABI_MAJOR,        u8Length);
    ZNC_BUF_U8_UPD  (&pu8Tx[u8Length], HUBNCP_ABI_MINOR,        u8Length);
    ZNC_BUF_U8_UPD  (&pu8Tx[u8Length], DIAG_PROTO_MAJOR,        u8Length);
    ZNC_BUF_U8_UPD  (&pu8Tx[u8Length], DIAG_PROTO_MINOR,        u8Length);
    ZNC_BUF_U16_UPD (&pu8Tx[u8Length], HUBNCP_SDK_BUILD,        u8Length);
    ZNC_BUF_U32_UPD (&pu8Tx[u8Length], DIAG_FW_BUILD_ID,        u8Length);
    ZNC_BUF_U64_UPD (&pu8Tx[u8Length], DIAG_CAP_BITMAP,         u8Length);
    ZNC_BUF_U32_UPD (&pu8Tx[u8Length], HUBNCP_CAP_BITMAP,       u8Length);
    ZNC_BUF_U32_UPD (&pu8Tx[u8Length], s_u32BootNonce,          u8Length);
    ZNC_BUF_U8_UPD  (&pu8Tx[u8Length], CUSTOMDIAG_u8BootResetReason(), u8Length);
    ZNC_BUF_U64_UPD (&pu8Tx[u8Length], ZPS_u64AplZdoGetIeeeAddr(), u8Length);
    ZNC_BUF_U16_UPD (&pu8Tx[u8Length], HUBNCP_CHIP_JN5169,      u8Length);
    ZNC_BUF_U32_UPD (&pu8Tx[u8Length], (uint32)UART_BAUD_RATE,  u8Length);
    ZNC_BUF_U8_UPD  (&pu8Tx[u8Length], bCtrlFlow ? 1U : 0U,     u8Length);
    ZNC_BUF_U8_UPD  (&pu8Tx[u8Length], u8HubSat(PDUM_u16APduGetSize(apduZDP)), u8Length);
    ZNC_BUF_U8_UPD  (&pu8Tx[u8Length],
                     ZPS_u8AplGetMaxPayloadSize(ZPS_pvAplZdoGetAplHandle(), 0x0000U),
                     u8Length);
    ZNC_BUF_U8_UPD  (&pu8Tx[u8Length], u8HubSat(psNib->sTblSize.u16NtActv),        u8Length);
    ZNC_BUF_U8_UPD  (&pu8Tx[u8Length], psNib->sTblSize.u8ChildTable,               u8Length);
    ZNC_BUF_U8_UPD  (&pu8Tx[u8Length], u8HubSat(psNib->sTblSize.u16Rt),            u8Length);
    ZNC_BUF_U8_UPD  (&pu8Tx[u8Length], u8HubSat(psNib->sTblSize.u16AddrMap),       u8Length);
    ZNC_BUF_U8_UPD  (&pu8Tx[u8Length], u8HubSat(psNib->sTblSize.u16MacAddTableSize), u8Length);
    ZNC_BUF_U8_UPD  (&pu8Tx[u8Length], u8HubSat(ZNC_MAX_TCLK_DEVICES),             u8Length);
    ZNC_BUF_U8_UPD  (&pu8Tx[u8Length], u8Keys,                  u8Length);
    ZNC_BUF_U8_UPD  (&pu8Tx[u8Length], u8Groups,                u8Length);
    ZNC_BUF_U8_UPD  (&pu8Tx[u8Length], s_u8Mode,                u8Length);
    /* RF module variant (rf_module.h): which limits this image enforces. */
    ZNC_BUF_U8_UPD  (&pu8Tx[u8Length], RFMODULE_ID_VALUE,       u8Length);
    ZNC_BUF_U8_UPD  (&pu8Tx[u8Length], RFMODULE_FLAGS,          u8Length);
    ZNC_BUF_U8_UPD  (&pu8Tx[u8Length], (uint8)(int8)RFMODULE_TX_MAX,      u8Length);
    ZNC_BUF_U8_UPD  (&pu8Tx[u8Length], (uint8)(int8)RFMODULE_TX_MAX_CH26, u8Length);
    vSL_WriteMessage(E_SL_MSG_HUB_INFO_RSP, u8Length, pu8Tx, 0);
}

/****************************************************************************/
/***        0x0D31 HUB_SET_MODE                                           ***/
/****************************************************************************/

PRIVATE void vHubHandleSetMode(uint16 u16Len, const uint8 *pu8Rx)
{
    uint8  au8Tx[HUBNCP_SET_MODE_RSP_LEN];
    uint8  u8Length = 0;
    uint8  u8Status = HUBNCP_STATUS_OK;
    uint16 u16Token;

    if (u16Len != HUBNCP_SET_MODE_REQ_LEN || pu8Rx[0] != HUBNCP_REQ_VERSION)
    {
        vHubReject(E_SL_MSG_HUB_SET_MODE_REQ);
        return;
    }
    u16Token = ZNC_RTN_U16(pu8Rx, 1);
    vHubSendOuter(E_SL_MSG_HUB_SET_MODE_REQ, E_SL_MSG_STATUS_SUCCESS, 0U, 0U);

    if ((pu8Rx[3] & (uint8)~HUBNCP_MODE_MASK) != 0U)
    {
        u8Status = HUBNCP_STATUS_INVALID_PARAMETER;
    }
    else
    {
        s_u8Mode = pu8Rx[3];
    }

    ZNC_BUF_U8_UPD  (&au8Tx[u8Length], HUBNCP_REQ_VERSION, u8Length);
    ZNC_BUF_U16_UPD (&au8Tx[u8Length], u16Token,           u8Length);
    ZNC_BUF_U8_UPD  (&au8Tx[u8Length], u8Status,           u8Length);
    ZNC_BUF_U8_UPD  (&au8Tx[u8Length], s_u8Mode,           u8Length);
    vSL_WriteMessage(E_SL_MSG_HUB_SET_MODE_RSP, u8Length, au8Tx, 0);
}

/****************************************************************************/
/***        0x0D32 HUB_APS_SEND                                           ***/
/****************************************************************************/

PRIVATE bool_t bHubProfileMatches(uint8 u8SrcEp, uint16 u16Profile)
{
    ZPS_tsAplAfSimpleDescriptor sDesc;

    if (u8SrcEp == 0U)
    {
        return u16Profile == 0x0000U;
    }
    if (ZPS_eAplAfGetSimpleDescriptor(u8SrcEp, &sDesc) != ZPS_E_SUCCESS)
    {
        return FALSE;
    }
    return sDesc.u16ApplicationProfileId == u16Profile;
}

PRIVATE void vHubHandleApsSend(uint16 u16Len, const uint8 *pu8Rx)
{
    uint8   au8Tx[HUBNCP_APS_SEND_RSP_LEN];
    uint8   u8Length = 0;
    uint8   u8Status = HUBNCP_STATUS_OK;
    uint8   u8ZpsStatus = ZPS_E_SUCCESS;
    uint8   u8ApsCounter = 0U;
    uint8   u8MaxPayload = 0U;
    uint16  u16Token, u16Profile, u16Cluster, u16Dst16, u16MaxAddr;
    uint8   u8Flags, u8Mode, u8DstEp, u8SrcEp, u8Radius, u8Security, u8DataLen;
    uint64  u64Dst;
    PDUM_thAPduInstance hAPdu = PDUM_INVALID_HANDLE;
    ZPS_teAplAfBroadcastMode eBroadcast = ZPS_E_APL_AF_BROADCAST_ALL;

    if (u16Len < HUBNCP_APS_SEND_HDR_LEN || pu8Rx[0] != HUBNCP_REQ_VERSION ||
        (uint16)pu8Rx[HUBNCP_APS_SEND_HDR_LEN - 1U] !=
            (uint16)(u16Len - HUBNCP_APS_SEND_HDR_LEN))
    {
        vHubReject(E_SL_MSG_HUB_APS_SEND_REQ);
        return;
    }

    u16Token   = ZNC_RTN_U16(pu8Rx, 1);
    u8Flags    = pu8Rx[3];
    u8Mode     = pu8Rx[4];
    u64Dst     = ZNC_RTN_U64(pu8Rx, 5);
    u8DstEp    = pu8Rx[13];
    u8SrcEp    = pu8Rx[14];
    u16Profile = ZNC_RTN_U16(pu8Rx, 15);
    u16Cluster = ZNC_RTN_U16(pu8Rx, 17);
    u8Radius   = pu8Rx[19];
    u8Security = pu8Rx[20];
    u8DataLen  = pu8Rx[21];
    u16Dst16   = (uint16)(u64Dst & 0xFFFFU);
    u16MaxAddr = 0x0000U;

    if ((u8Flags & (uint8)~HUBNCP_TX_FLAG_MASK) != 0U ||
        (u8Security & (uint8)~(ZPS_E_APL_AF_SECURE | ZPS_E_APL_AF_SECURE_NWK |
                               ZPS_E_APL_AF_EXT_NONCE | ZPS_E_APL_AF_WILD_PROFILE)) != 0U ||
        !bHubProfileMatches(u8SrcEp, u16Profile))
    {
        u8Status = HUBNCP_STATUS_INVALID_PARAMETER;
    }
    else if (u8Mode == HUBNCP_DST_NWK || u8Mode == HUBNCP_DST_GROUP)
    {
        if ((u64Dst >> 16) != 0ULL ||
            (u8Mode == HUBNCP_DST_NWK && u16Dst16 >= 0xFFF8U))
        {
            u8Status = HUBNCP_STATUS_INVALID_PARAMETER;
        }
        u16MaxAddr = (u8Mode == HUBNCP_DST_NWK) ? u16Dst16 : 0xFFFFU;
    }
    else if (u8Mode == HUBNCP_DST_IEEE)
    {
        if (!bHubIeeeValid(u64Dst))
        {
            u8Status = HUBNCP_STATUS_INVALID_PARAMETER;
        }
        u16MaxAddr = ZPS_u16AplZdoLookupAddr(u64Dst);
        if (u16MaxAddr >= 0xFFF8U)
        {
            u16MaxAddr = 0x0000U;
        }
    }
    else if (u8Mode == HUBNCP_DST_BROADCAST)
    {
        u16MaxAddr = 0xFFFFU;
        if ((u64Dst >> 16) != 0ULL)
        {
            u8Status = HUBNCP_STATUS_INVALID_PARAMETER;
        }
        else if (u16Dst16 == 0xFFFFU)
        {
            eBroadcast = ZPS_E_APL_AF_BROADCAST_ALL;
        }
        else if (u16Dst16 == 0xFFFDU)
        {
            eBroadcast = ZPS_E_APL_AF_BROADCAST_RX_ON;
        }
        else if (u16Dst16 == 0xFFFCU)
        {
            eBroadcast = ZPS_E_APL_AF_BROADCAST_ZC_ZR;
        }
        else
        {
            u8Status = HUBNCP_STATUS_INVALID_PARAMETER;
        }
    }
    else
    {
        u8Status = HUBNCP_STATUS_INVALID_PARAMETER;
    }

    /* Refuse only without a stored network. While a stored network is still
     * starting the stack refuses by itself (reported as STACK_REFUSED), so a
     * missed NWK_STARTED can never block traffic. */
    if (u8Status == HUBNCP_STATUS_OK && u8HubNodeState() == HUBNCP_NODE_NO_NETWORK)
    {
        u8Status = HUBNCP_STATUS_NOT_READY;
    }

    if (u8Status == HUBNCP_STATUS_OK)
    {
        /* Informational: the stack itself refuses an over-long ASDU, and
         * that status is reported as STACK_REFUSED with the ZPS code. */
        u8MaxPayload = ZPS_u8AplGetMaxPayloadSize(ZPS_pvAplZdoGetAplHandle(), u16MaxAddr);
        if ((uint16)u8DataLen > PDUM_u16APduGetSize(apduZDP))
        {
            u8Status = HUBNCP_STATUS_TOO_LARGE;
        }
    }

    if (u8Status == HUBNCP_STATUS_OK)
    {
        hAPdu = PDUM_hAPduAllocateAPduInstance(apduZDP);
        if (hAPdu == PDUM_INVALID_HANDLE)
        {
            u8Status = HUBNCP_STATUS_NO_BUFFER;
        }
    }

    if (u8Status == HUBNCP_STATUS_OK)
    {
        if (u8DataLen != 0U)
        {
            memcpy(PDUM_pvAPduInstanceGetPayload(hAPdu),
                   &pu8Rx[HUBNCP_APS_SEND_HDR_LEN], u8DataLen);
        }
        if (PDUM_eAPduInstanceSetPayloadSize(hAPdu, u8DataLen) != PDUM_E_OK)
        {
            PDUM_eAPduFreeAPduInstance(hAPdu);
            u8Status = HUBNCP_STATUS_TOO_LARGE;
        }
    }

    if (u8Status == HUBNCP_STATUS_OK)
    {
        switch (u8Mode)
        {
            case HUBNCP_DST_NWK:
                u8ZpsStatus = ((u8Flags & HUBNCP_TX_ACK) != 0U) ?
                    ZPS_eAplAfUnicastAckDataReq(hAPdu, u16Cluster, u8SrcEp, u8DstEp,
                                                u16Dst16, u8Security, u8Radius,
                                                &u8ApsCounter) :
                    ZPS_eAplAfUnicastDataReq(hAPdu, u16Cluster, u8SrcEp, u8DstEp,
                                             u16Dst16, u8Security, u8Radius,
                                             &u8ApsCounter);
                break;
            case HUBNCP_DST_IEEE:
                u8ZpsStatus = ((u8Flags & HUBNCP_TX_ACK) != 0U) ?
                    ZPS_eAplAfUnicastIeeeAckDataReq(hAPdu, u16Cluster, u8SrcEp, u8DstEp,
                                                    u64Dst, u8Security, u8Radius,
                                                    &u8ApsCounter) :
                    ZPS_eAplAfUnicastIeeeDataReq(hAPdu, u16Cluster, u8SrcEp, u8DstEp,
                                                 u64Dst, u8Security, u8Radius,
                                                 &u8ApsCounter);
                break;
            case HUBNCP_DST_GROUP:
                u8ZpsStatus = ZPS_eAplAfGroupDataReq(hAPdu, u16Cluster, u8SrcEp,
                                                     u16Dst16, u8Security, u8Radius,
                                                     &u8ApsCounter);
                break;
            default: /* HUBNCP_DST_BROADCAST, validated above */
                u8ZpsStatus = ZPS_eAplAfBroadcastDataReq(hAPdu, u16Cluster, u8SrcEp,
                                                         u8DstEp, eBroadcast,
                                                         u8Security, u8Radius,
                                                         &u8ApsCounter);
                break;
        }
        if (u8ZpsStatus != ZPS_E_SUCCESS)
        {
            /* The stack does not take ownership of a refused APDU. */
            PDUM_eAPduFreeAPduInstance(hAPdu);
            u8Status = HUBNCP_STATUS_STACK_REFUSED;
            u8ApsCounter = 0U;
        }
    }

    vHubSendOuter(E_SL_MSG_HUB_APS_SEND_REQ, E_SL_MSG_STATUS_SUCCESS,
                  u8ApsCounter, (u8Status == HUBNCP_STATUS_OK) ? 1U : 0U);

    ZNC_BUF_U8_UPD  (&au8Tx[u8Length], HUBNCP_REQ_VERSION, u8Length);
    ZNC_BUF_U16_UPD (&au8Tx[u8Length], u16Token,           u8Length);
    ZNC_BUF_U8_UPD  (&au8Tx[u8Length], u8Status,           u8Length);
    ZNC_BUF_U8_UPD  (&au8Tx[u8Length], u8ZpsStatus,        u8Length);
    ZNC_BUF_U8_UPD  (&au8Tx[u8Length], u8ApsCounter,       u8Length);
    ZNC_BUF_U8_UPD  (&au8Tx[u8Length], u8MaxPayload,       u8Length);
    vSL_WriteMessage(E_SL_MSG_HUB_APS_SEND_RSP, u8Length, au8Tx, 0);
}

/****************************************************************************/
/***        0x0D33 HUB_NET_STATE                                          ***/
/****************************************************************************/

PRIVATE void vHubHandleNetState(uint16 u16Len, const uint8 *pu8Rx)
{
    uint8         *pu8Tx = CUSTOMDIAG_pu8SharedTxBuffer();
    uint8          u8Length = 0;
    uint16         u16Token;
    void          *pvNwk;
    ZPS_tsNwkNib  *psNib;
    uint8          u8Neighbours = 0U, u8Children = 0U;
    uint16         i;

    if (u16Len != HUBNCP_NET_STATE_REQ_LEN || pu8Rx[0] != HUBNCP_REQ_VERSION)
    {
        vHubReject(E_SL_MSG_HUB_NET_STATE_REQ);
        return;
    }
    u16Token = ZNC_RTN_U16(pu8Rx, 1);
    vHubSendOuter(E_SL_MSG_HUB_NET_STATE_REQ, E_SL_MSG_STATUS_SUCCESS, 0U, 0U);

    pvNwk = ZPS_pvAplZdoGetNwkHandle();
    psNib = ZPS_psNwkNibGetHandle(pvNwk);
    for (i = 0; i < psNib->sTblSize.u16NtActv; i++)
    {
        if (psNib->sTbl.psNtActv[i].uAncAttrs.bfBitfields.u1Used != 0U)
        {
            u8Neighbours++;
            if (psNib->sTbl.psNtActv[i].uAncAttrs.bfBitfields.u2Relationship ==
                    HUBNCP_NT_REL_CHILD)
            {
                u8Children++;
            }
        }
    }

    ZNC_BUF_U8_UPD  (&pu8Tx[u8Length], HUBNCP_REQ_VERSION,             u8Length);
    ZNC_BUF_U16_UPD (&pu8Tx[u8Length], u16Token,                       u8Length);
    ZNC_BUF_U8_UPD  (&pu8Tx[u8Length], HUBNCP_STATUS_OK,               u8Length);
    ZNC_BUF_U8_UPD  (&pu8Tx[u8Length], u8HubNodeState(),               u8Length);
    ZNC_BUF_U8_UPD  (&pu8Tx[u8Length], sZllState.u8DeviceType,         u8Length);
    ZNC_BUF_U64_UPD (&pu8Tx[u8Length], ZPS_u64AplZdoGetIeeeAddr(),     u8Length);
    ZNC_BUF_U16_UPD (&pu8Tx[u8Length], ZPS_u16NwkNibGetNwkAddr(pvNwk), u8Length);
    ZNC_BUF_U16_UPD (&pu8Tx[u8Length], ZPS_u16NwkNibGetMacPanId(pvNwk), u8Length);
    ZNC_BUF_U64_UPD (&pu8Tx[u8Length], ZPS_u64NwkNibGetEpid(pvNwk),    u8Length);
    ZNC_BUF_U8_UPD  (&pu8Tx[u8Length], ZPS_u8AplZdoGetRadioChannel(),  u8Length);
    ZNC_BUF_U8_UPD  (&pu8Tx[u8Length], psNib->sPersist.u8UpdateId,     u8Length);
    ZNC_BUF_U8_UPD  (&pu8Tx[u8Length], psNib->sPersist.u8ActiveKeySeqNumber, u8Length);
    ZNC_BUF_U32_UPD (&pu8Tx[u8Length], psNib->sTbl.u32OutFC,           u8Length);
    ZNC_BUF_U8_UPD  (&pu8Tx[u8Length],
                     ZPS_vNwkGetPermitJoiningStatus(pvNwk) ? 1U : 0U, u8Length);
    ZNC_BUF_U8_UPD  (&pu8Tx[u8Length], u8Neighbours,                   u8Length);
    ZNC_BUF_U8_UPD  (&pu8Tx[u8Length], u8Children,                     u8Length);
    ZNC_BUF_U8_UPD  (&pu8Tx[u8Length], u8HubAddrMapUsed(psNib),        u8Length);
    ZNC_BUF_U8_UPD  (&pu8Tx[u8Length], u8HubFlashTclkUsed(),           u8Length);
    ZNC_BUF_U8_UPD  (&pu8Tx[u8Length], PDUM_u8GetNpduUse(),            u8Length);
    ZNC_BUF_U8_UPD  (&pu8Tx[u8Length], u8GetApduUse(),                 u8Length);
    ZNC_BUF_U8_UPD  (&pu8Tx[u8Length], s_u8Mode,                       u8Length);
    vSL_WriteMessage(E_SL_MSG_HUB_NET_STATE_RSP, u8Length, pu8Tx, 0);
}

/****************************************************************************/
/***        0x0D34 HUB_TABLE_PAGE                                         ***/
/****************************************************************************/

PRIVATE void vHubHandleTablePage(uint16 u16Len, const uint8 *pu8Rx)
{
    uint8         *pu8Tx = CUSTOMDIAG_pu8SharedTxBuffer();
    uint8          u8Length;
    uint8          u8Status = HUBNCP_STATUS_OK;
    uint8          u8Table, u8Start, u8Count = 0U, u8Next = 0xFFU;
    uint16         u16Token, u16Total = 0U, i;
    void          *pvNwk;
    ZPS_tsNwkNib  *psNib;

    if (u16Len != HUBNCP_TABLE_PAGE_REQ_LEN || pu8Rx[0] != HUBNCP_REQ_VERSION)
    {
        vHubReject(E_SL_MSG_HUB_TABLE_PAGE_REQ);
        return;
    }
    u16Token = ZNC_RTN_U16(pu8Rx, 1);
    u8Table  = pu8Rx[3];
    u8Start  = pu8Rx[4];
    vHubSendOuter(E_SL_MSG_HUB_TABLE_PAGE_REQ, E_SL_MSG_STATUS_SUCCESS, 0U, 0U);

    pvNwk = ZPS_pvAplZdoGetNwkHandle();
    psNib = ZPS_psNwkNibGetHandle(pvNwk);
    switch (u8Table)
    {
        case HUBNCP_TABLE_ADDRESS_MAP:   u16Total = psNib->sTblSize.u16AddrMap;         break;
        case HUBNCP_TABLE_MAC_ADDRESSES: u16Total = psNib->sTblSize.u16MacAddTableSize; break;
        case HUBNCP_TABLE_FLASH_TCLK_EUI: u16Total = ZNC_MAX_TCLK_DEVICES;              break;
        default: u8Status = HUBNCP_STATUS_INVALID_PARAMETER;                            break;
    }
    if (u16Total > 0xFEU)
    {
        u16Total = 0xFEU;
    }

    u8Length = HUBNCP_TABLE_PAGE_HDR_LEN;
    for (i = u8Start; u8Status == HUBNCP_STATUS_OK && i < u16Total; i++)
    {
        uint16 u16Nwk = 0xFFFFU;
        uint64 u64Ieee = HUBNCP_IEEE_NA;

        if (u8Count == HUBNCP_TABLE_PAGE_MAX_ROWS)
        {
            u8Next = (uint8)i;
            break;
        }
        if (u8Table == HUBNCP_TABLE_ADDRESS_MAP)
        {
            u16Nwk = psNib->sTbl.pu16AddrMapNwk[i];
            if (u16Nwk >= 0xFFF8U)
            {
                continue;
            }
            if (psNib->sTbl.pu16AddrLookup[i] < psNib->sTblSize.u16MacAddTableSize)
            {
                u64Ieee = ZPS_u64NwkNibGetMappedIeeeAddr(pvNwk, psNib->sTbl.pu16AddrLookup[i]);
            }
        }
        else if (u8Table == HUBNCP_TABLE_MAC_ADDRESSES)
        {
            u64Ieee = ZPS_u64NwkNibGetMappedIeeeAddr(pvNwk, i);
            if (!bHubIeeeValid(u64Ieee))
            {
                continue;
            }
        }
        else
        {
            u64Ieee = u64HubFlashTclkIeee(i);
            if (!bHubIeeeValid(u64Ieee))
            {
                continue;
            }
        }
        ZNC_BUF_U8_UPD  (&pu8Tx[u8Length], (uint8)i, u8Length);
        ZNC_BUF_U16_UPD (&pu8Tx[u8Length], u16Nwk,   u8Length);
        ZNC_BUF_U64_UPD (&pu8Tx[u8Length], u64Ieee,  u8Length);
        u8Count++;
    }

    {
        uint8 u8Hdr = 0;
        ZNC_BUF_U8_UPD  (&pu8Tx[u8Hdr], HUBNCP_REQ_VERSION, u8Hdr);
        ZNC_BUF_U16_UPD (&pu8Tx[u8Hdr], u16Token,           u8Hdr);
        ZNC_BUF_U8_UPD  (&pu8Tx[u8Hdr], u8Status,           u8Hdr);
        ZNC_BUF_U8_UPD  (&pu8Tx[u8Hdr], u8Table,            u8Hdr);
        ZNC_BUF_U8_UPD  (&pu8Tx[u8Hdr], (uint8)u16Total,    u8Hdr);
        ZNC_BUF_U8_UPD  (&pu8Tx[u8Hdr], u8Start,            u8Hdr);
        ZNC_BUF_U8_UPD  (&pu8Tx[u8Hdr], u8Next,             u8Hdr);
        ZNC_BUF_U8_UPD  (&pu8Tx[u8Hdr], u8Count,            u8Hdr);
    }
    vSL_WriteMessage(E_SL_MSG_HUB_TABLE_PAGE_RSP, u8Length, pu8Tx, 0);
}

/****************************************************************************/
/***        0x0D36 HUB_LINK_KEY (install-code keys)                       ***/
/****************************************************************************/

PRIVATE bool_t bHubKeyNonZero(const uint8 *pu8Key)
{
    uint8 i, u8Or = 0U;
    for (i = 0; i < 16U; i++)
    {
        u8Or |= pu8Key[i];
    }
    return u8Or != 0U;
}

PRIVATE void vHubHandleLinkKey(uint16 u16Len, const uint8 *pu8Rx)
{
    uint8  au8Tx[HUBNCP_LINK_KEY_RSP_LEN];
    uint8  au8Key[16];
    uint8  u8Length = 0;
    uint8  u8Status = HUBNCP_STATUS_OK;
    uint8  u8ZpsStatus = ZPS_E_SUCCESS;
    uint8  u8Op;
    uint16 u16Token;
    uint64 u64Ieee;

    if (u16Len != HUBNCP_LINK_KEY_REQ_LEN || pu8Rx[0] != HUBNCP_REQ_VERSION)
    {
        vHubReject(E_SL_MSG_HUB_LINK_KEY_REQ);
        return;
    }
    u16Token = ZNC_RTN_U16(pu8Rx, 1);
    u8Op     = pu8Rx[3];
    u64Ieee  = ZNC_RTN_U64(pu8Rx, 4);
    memcpy(au8Key, &pu8Rx[12], 16U);
    vHubSendOuter(E_SL_MSG_HUB_LINK_KEY_REQ, E_SL_MSG_STATUS_SUCCESS, 0U, 0U);

    if (!bHubIeeeValid(u64Ieee) ||
        (u8Op == HUBNCP_LINK_KEY_ADD && !bHubKeyNonZero(au8Key)) ||
        (u8Op != HUBNCP_LINK_KEY_ADD && u8Op != HUBNCP_LINK_KEY_REMOVE))
    {
        u8Status = HUBNCP_STATUS_INVALID_PARAMETER;
    }
    else if (u8Op == HUBNCP_LINK_KEY_ADD)
    {
        /* With the flash-TCLK feature on, this stores the key in the
         * 70-slot flash credential area (zps_eAddCredToFlash). */
        u8ZpsStatus = ZPS_eAplZdoAddReplaceLinkKey(u64Ieee, au8Key,
                                                   ZPS_APS_UNIQUE_LINK_KEY);
    }
    else
    {
        u8ZpsStatus = ZPS_eAplZdoRemoveLinkKey(u64Ieee);
    }
    vHubWipe(au8Key, sizeof(au8Key));
    if (u8Status == HUBNCP_STATUS_OK && u8ZpsStatus != ZPS_E_SUCCESS)
    {
        u8Status = HUBNCP_STATUS_STACK_REFUSED;
    }

    ZNC_BUF_U8_UPD  (&au8Tx[u8Length], HUBNCP_REQ_VERSION, u8Length);
    ZNC_BUF_U16_UPD (&au8Tx[u8Length], u16Token,           u8Length);
    ZNC_BUF_U8_UPD  (&au8Tx[u8Length], u8Status,           u8Length);
    ZNC_BUF_U8_UPD  (&au8Tx[u8Length], u8ZpsStatus,        u8Length);
    ZNC_BUF_U64_UPD (&au8Tx[u8Length], u64Ieee,            u8Length);
    vSL_WriteMessage(E_SL_MSG_HUB_LINK_KEY_RSP, u8Length, au8Tx, 0);
}

/****************************************************************************/
/***        0x0D37 HUB_RESTORE_CORE                                       ***/
/****************************************************************************/

PRIVATE void vHubHandleRestoreCore(uint16 u16Len, const uint8 *pu8Rx)
{
    uint8   au8Tx[HUBNCP_RESTORE_CORE_RSP_LEN];
    uint8   u8Length;
    uint8   u8Status;
    uint32  u32Transaction;
    uint16  u16Pan;
    uint64  u64Epid;
    uint8   u8Channel, u8UpdateId, u8KeySeq, u8Flags;
    uint32  u32NwkFc, u32ApsFc;
    uint32  u32NwkApplied = 0U, u32ApsApplied = 0U;
    void   *pvNwk;
    ZPS_tsNwkNib *psNib;
    ZPS_tsAplAib *psAib;
    ZPS_tsAfRestorePointStruct  sRestore;
    ZPS_tsNwkSecMaterialSet     asSecMat[2];
    zps_tsPersistNeighboursTable sNoNeighbour;

    if (u16Len != HUBNCP_RESTORE_CORE_REQ_LEN)
    {
        vHubReject(E_SL_MSG_HUB_RESTORE_CORE_REQ);
        return;
    }
    vHubSendOuter(E_SL_MSG_HUB_RESTORE_CORE_REQ, E_SL_MSG_STATUS_SUCCESS, 0U, 0U);

    u8Status   = u8HubRestorePrefix(pu8Rx, &u32Transaction);
    u16Pan     = ZNC_RTN_U16(pu8Rx, 6);
    u64Epid    = ZNC_RTN_U64(pu8Rx, 8);
    u8Channel  = pu8Rx[16];
    u8UpdateId = pu8Rx[17];
    u8KeySeq   = pu8Rx[18];
    /* network key: pu8Rx[19..34] */
    u32NwkFc   = ZNC_RTN_U32(pu8Rx, 35);
    u32ApsFc   = ZNC_RTN_U32(pu8Rx, 39);
    u8Flags    = pu8Rx[43];

    pvNwk = ZPS_pvAplZdoGetNwkHandle();
    psNib = ZPS_psNwkNibGetHandle(pvNwk);
    psAib = ZPS_psAplAibGetAib();

    if (u8Status == OCBEXP_STATUS_OK &&
        (sZllState.eNodeState == E_RUNNING || sBDB.sAttrib.bbdbNodeIsOnANetwork ||
         s_u8PersistReject != HUBNCP_PERSIST_OK))
    {
        /* Restore never overwrites a network, nor goes over another
         * firmware's persisted state (node state 3): erase (0x0012) first. */
        u8Status = HUBNCP_RESTORE_STATUS_NOT_FACTORY_NEW;
    }
    if (u8Status == OCBEXP_STATUS_OK &&
        (u8Channel < 11U || u8Channel > 26U ||
         u16Pan == 0xFFFFU || u16Pan == 0xFFFEU ||
         !bHubIeeeValid(u64Epid) ||
         !bHubKeyNonZero(&pu8Rx[19]) ||
         (u8Flags & (uint8)~HUBNCP_RESTORE_FLAG_RESET) != 0U ||
         psNib == NULL || psAib == NULL ||
         psNib->sTbl.psSecMatSet == NULL ||
         psNib->sTblSize.u8SecMatSet != 2U ||
         psAib->psAplDefaultTCAPSLinkKey == NULL))
    {
        u8Status = HUBNCP_RESTORE_STATUS_INVALID_PARAMETER;
    }

    if (u8Status == OCBEXP_STATUS_OK)
    {
        uint16 i;

        memset(&sRestore, 0, sizeof(sRestore));
        memset(asSecMat, 0, sizeof(asSecMat));
        memset(&sNoNeighbour, 0, sizeof(sNoNeighbour));

        /* Keep the factory-new node's own persisted fields (capability,
         * parent-timeout method, MAC mode) and overwrite the network's. */
        sRestore.sPersist = psNib->sPersist;
        sRestore.sPersist.u8UpdateId           = u8UpdateId;
        sRestore.sPersist.u8ActiveKeySeqNumber = u8KeySeq;
        sRestore.sPersist.u8VsDepth            = 0U;
        sRestore.sPersist.u8VsChannel          = u8Channel;
        sRestore.sPersist.u16VsPanId           = u16Pan;
        sRestore.sPersist.u16NwkAddr           = 0x0000U;
        sRestore.sPersist.u16VsParentAddr      = 0xFFFFU;
        sRestore.sPersist.u64ExtPanId          = u64Epid;

        memcpy(asSecMat[0].au8Key, &pu8Rx[19], 16U);
        asSecMat[0].u8KeySeqNum = u8KeySeq;
        asSecMat[0].u8KeyType   = ZPS_NWK_SEC_NETWORK_KEY;
        asSecMat[1].u8KeyType   = ZPS_NWK_SEC_KEY_INVALID_KEY;

        /* The coordinator is its own Trust Center; its IEEE is kept. */
        sRestore.u64TcAddress            = ZPS_u64AplZdoGetIeeeAddr();
        sRestore.psSecMatSet             = asSecMat;
        sRestore.psActvNtEntry           = &sNoNeighbour;
        sRestore.u16NtTable              = 0U;
        sRestore.psAplApsKeyDescriptorEntry        = NULL;
        sRestore.psAplDefaultApsKeyDescriptorEntry = NULL;
        sRestore.pRwAddressMap           = NULL;
        sRestore.u16AddressLkmp          = 0U;
        sRestore.u16KeyDescTableSize     = 0U;
        sRestore.u32OutgoingFrameCounter = u32NwkFc;
        sRestore.bEndDeviceOnly          = FALSE;
        sRestore.bRecoverJoiner          = FALSE;
        sRestore.u8KeyType               = psAib->u8KeyType;

        ZPS_vSetRestorePoint(&sRestore);

        /* JN516x keeps one NWK outgoing counter for all key sets. Never
         * lower it below what the host asked for. */
        if (psNib->sTbl.u32OutFC < u32NwkFc)
        {
            psNib->sTbl.u32OutFC = u32NwkFc;
        }
        u32NwkApplied = psNib->sTbl.u32OutFC;

        /* A new trust center has seen no frames: accept every counter. */
        if (psNib->sTbl.pu32InFCSet != NULL)
        {
            memset(psNib->sTbl.pu32InFCSet, 0,
                   sizeof(uint32) * psNib->sTblSize.u16NtActv);
        }

        /* APS outgoing counter floors: the global TC key and the live
         * key-pair table. Flash TCLK credentials carry no counter in
         * v2395 (docs/HUB_NCP_ABI.md, "Restore limits"). */
        if (psAib->psAplDefaultTCAPSLinkKey->u32OutgoingFrameCounter < u32ApsFc)
        {
            psAib->psAplDefaultTCAPSLinkKey->u32OutgoingFrameCounter = u32ApsFc;
        }
        u32ApsApplied = psAib->psAplDefaultTCAPSLinkKey->u32OutgoingFrameCounter;
        if (psAib->psAplDeviceKeyPairTable != NULL &&
            psAib->psAplDeviceKeyPairTable->psAplApsKeyDescriptorEntry != NULL)
        {
            for (i = 0; i < psAib->psAplDeviceKeyPairTable->u16SizeOfKeyDescriptorTable; i++)
            {
                ZPS_tsAplApsKeyDescriptorEntry *psKey =
                    &psAib->psAplDeviceKeyPairTable->psAplApsKeyDescriptorEntry[i];
                if (psKey->u32OutgoingFrameCounter < u32ApsFc)
                {
                    psKey->u32OutgoingFrameCounter = u32ApsFc;
                }
            }
        }

        (void)ZPS_eAplAibSetApsChannelMask(1UL << u8Channel);
        (void)ZPS_eAplAibSetApsUseExtendedPanId(u64Epid);
        ZPS_vSetNwkStateActive(pvNwk);
        ZPS_vSaveAllZpsRecords();

        /* The application's own record: boot as a running coordinator. */
        sZllState.eState       = NOT_FACTORY_NEW;
        sZllState.eNodeState   = E_RUNNING;
        sZllState.u8DeviceType = ZPS_ZDO_DEVICE_COORD;
        sZllState.u8MyChannel  = u8Channel;
        PDM_eSaveRecordData(PDM_ID_APP_ZLL_CMSSION, &sZllState, sizeof(tsZllState));
        sBDB.sAttrib.bbdbNodeIsOnANetwork = TRUE;

        vHubWipe(asSecMat, sizeof(asSecMat));
        vHubWipe(&sRestore, sizeof(sRestore));
    }

    u8Length = u8HubRestoreRspPrefix(au8Tx, u32Transaction, u8Status);
    ZNC_BUF_U32_UPD (&au8Tx[u8Length], u32NwkApplied, u8Length);
    ZNC_BUF_U32_UPD (&au8Tx[u8Length], u32ApsApplied, u8Length);
    ZNC_BUF_U8_UPD  (&au8Tx[u8Length],
                     (u8Status == OCBEXP_STATUS_OK) ? HUBNCP_RESTORE_NOTE_IEEE_KEPT : 0U,
                     u8Length);
    vSL_WriteMessage(E_SL_MSG_HUB_RESTORE_CORE_RSP, u8Length, au8Tx, 0);

    if (u8Status == OCBEXP_STATUS_OK && (u8Flags & HUBNCP_RESTORE_FLAG_RESET) != 0U)
    {
        OCBEXP_vLock();
        bResetIssued  = TRUE;
        u8ResetReason = DIAG_RESET_REASON_HUB_RESTORE;
        ZTIMER_eStart(u8IdTimer, ZTIMER_TIME_MSEC(HUBNCP_RESTORE_RESET_MS));
    }
}

/****************************************************************************/
/***        0x0D38 HUB_RESTORE_DEVICE / 0x0D39 HUB_RESTORE_FINISH         ***/
/****************************************************************************/

PRIVATE void vHubHandleRestoreDevice(uint16 u16Len, const uint8 *pu8Rx)
{
    uint8   au8Tx[HUBNCP_RESTORE_DEVICE_RSP_LEN];
    uint8   au8Key[16];
    uint8   u8Length;
    uint8   u8Status;
    uint8   u8Notes = 0U;
    uint8   u8MapStatus = 0xFFU, u8KeyStatus = 0xFFU;
    uint8   u8Flags;
    uint16  u16Nwk;
    uint32  u32Transaction;
    uint64  u64Ieee;

    if (u16Len != HUBNCP_RESTORE_DEVICE_REQ_LEN)
    {
        vHubReject(E_SL_MSG_HUB_RESTORE_DEVICE_REQ);
        return;
    }
    vHubSendOuter(E_SL_MSG_HUB_RESTORE_DEVICE_REQ, E_SL_MSG_STATUS_SUCCESS, 0U, 0U);

    u8Status = u8HubRestorePrefix(pu8Rx, &u32Transaction);
    u64Ieee  = ZNC_RTN_U64(pu8Rx, 6);
    u16Nwk   = ZNC_RTN_U16(pu8Rx, 14);
    u8Flags  = pu8Rx[16];
    memcpy(au8Key, &pu8Rx[17], 16U);

    if (u8Status == OCBEXP_STATUS_OK && sZllState.eNodeState != E_RUNNING)
    {
        u8Status = HUBNCP_RESTORE_STATUS_NOT_RUNNING;
    }
    if (u8Status == OCBEXP_STATUS_OK &&
        (!bHubIeeeValid(u64Ieee) ||
         (u8Flags & (uint8)~(HUBNCP_RESTORE_DEV_HAS_KEY | HUBNCP_RESTORE_DEV_IS_CHILD)) != 0U ||
         ((u8Flags & HUBNCP_RESTORE_DEV_HAS_KEY) != 0U && !bHubKeyNonZero(au8Key))))
    {
        u8Status = HUBNCP_RESTORE_STATUS_INVALID_PARAMETER;
    }

    if (u8Status == OCBEXP_STATUS_OK)
    {
        if (u16Nwk < 0xFFF8U && u16Nwk != 0x0000U)
        {
            u8MapStatus = ZPS_eAplZdoAddAddrMapEntry(u16Nwk, u64Ieee, FALSE);
        }
        if (u8MapStatus != ZPS_E_SUCCESS)
        {
            /* No room (the address map is small) or no address: the stack
             * relearns it from the device's traffic. */
            u8Notes |= HUBNCP_RESTORE_NOTE_MAP_IGNORED;
        }
        if ((u8Flags & HUBNCP_RESTORE_DEV_HAS_KEY) != 0U)
        {
            u8KeyStatus = ZPS_eAplZdoAddReplaceLinkKey(u64Ieee, au8Key,
                                                       ZPS_APS_UNIQUE_LINK_KEY);
            if (u8KeyStatus != ZPS_E_SUCCESS)
            {
                u8Notes |= HUBNCP_RESTORE_NOTE_KEY_FAILED;
            }
        }
        if ((u8Flags & HUBNCP_RESTORE_DEV_IS_CHILD) != 0U)
        {
            /* No public v2395 API restores a child-table entry: the child
             * rejoins (it polls a parent that no longer knows it). */
            u8Notes |= HUBNCP_RESTORE_NOTE_CHILD_DEMOTED;
        }
    }
    vHubWipe(au8Key, sizeof(au8Key));

    u8Length = u8HubRestoreRspPrefix(au8Tx, u32Transaction, u8Status);
    ZNC_BUF_U64_UPD (&au8Tx[u8Length], u64Ieee,     u8Length);
    ZNC_BUF_U8_UPD  (&au8Tx[u8Length], u8Notes,     u8Length);
    ZNC_BUF_U8_UPD  (&au8Tx[u8Length], u8MapStatus, u8Length);
    ZNC_BUF_U8_UPD  (&au8Tx[u8Length], u8KeyStatus, u8Length);
    vSL_WriteMessage(E_SL_MSG_HUB_RESTORE_DEVICE_RSP, u8Length, au8Tx, 0);
}

PRIVATE void vHubHandleRestoreFinish(uint16 u16Len, const uint8 *pu8Rx)
{
    uint8   au8Tx[HUBNCP_RESTORE_FINISH_RSP_LEN];
    uint8   u8Length;
    uint8   u8Status;
    uint8   u8Tclk = 0U, u8Map = 0U;
    uint32  u32Transaction;

    if (u16Len != HUBNCP_RESTORE_FINISH_REQ_LEN)
    {
        vHubReject(E_SL_MSG_HUB_RESTORE_FINISH_REQ);
        return;
    }
    vHubSendOuter(E_SL_MSG_HUB_RESTORE_FINISH_REQ, E_SL_MSG_STATUS_SUCCESS, 0U, 0U);

    u8Status = u8HubRestorePrefix(pu8Rx, &u32Transaction);
    if (u8Status == OCBEXP_STATUS_OK && sZllState.eNodeState != E_RUNNING)
    {
        u8Status = HUBNCP_RESTORE_STATUS_NOT_RUNNING;
    }
    if (u8Status == OCBEXP_STATUS_OK)
    {
        ZPS_vSaveAllZpsRecords();
        u8Tclk = u8HubFlashTclkUsed();
        u8Map  = u8HubAddrMapUsed(ZPS_psNwkNibGetHandle(ZPS_pvAplZdoGetNwkHandle()));
        OCBEXP_vLock();
    }

    u8Length = u8HubRestoreRspPrefix(au8Tx, u32Transaction, u8Status);
    ZNC_BUF_U8_UPD (&au8Tx[u8Length], u8Tclk, u8Length);
    ZNC_BUF_U8_UPD (&au8Tx[u8Length], u8Map,  u8Length);
    vSL_WriteMessage(E_SL_MSG_HUB_RESTORE_FINISH_RSP, u8Length, au8Tx, 0);
}

/****************************************************************************/
/***        Dispatch                                                      ***/
/****************************************************************************/

PUBLIC bool_t HUBNCP_bHandleCommand(uint16 u16Type, uint16 u16Len,
                                    const uint8 *pu8Rx)
{
    switch (u16Type)
    {
        case E_SL_MSG_HUB_INFO_REQ:           vHubHandleInfo(u16Len, pu8Rx);          return TRUE;
        case E_SL_MSG_HUB_SET_MODE_REQ:       vHubHandleSetMode(u16Len, pu8Rx);       return TRUE;
        case E_SL_MSG_HUB_APS_SEND_REQ:       vHubHandleApsSend(u16Len, pu8Rx);       return TRUE;
        case E_SL_MSG_HUB_NET_STATE_REQ:      vHubHandleNetState(u16Len, pu8Rx);      return TRUE;
        case E_SL_MSG_HUB_TABLE_PAGE_REQ:     vHubHandleTablePage(u16Len, pu8Rx);     return TRUE;
        case E_SL_MSG_HUB_LINK_KEY_REQ:       vHubHandleLinkKey(u16Len, pu8Rx);       return TRUE;
        case E_SL_MSG_HUB_RESTORE_CORE_REQ:   vHubHandleRestoreCore(u16Len, pu8Rx);   return TRUE;
        case E_SL_MSG_HUB_RESTORE_DEVICE_REQ: vHubHandleRestoreDevice(u16Len, pu8Rx); return TRUE;
        case E_SL_MSG_HUB_RESTORE_FINISH_REQ: vHubHandleRestoreFinish(u16Len, pu8Rx); return TRUE;
        default:                                                                      return FALSE;
    }
}
