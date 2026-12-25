/****************************************************************************
 *
 * Hub NCP ABI 1.0 (HUB_NCP=1 builds only).
 *
 * An additive host interface for a coordinator host that owns ZCL, ZDO
 * client traffic, OTA, IAS and the device database (zigbee-rs-hub's
 * planned `hub-zigate` backend). It does not change any stock ZiGate
 * command, and every feature here is off until the host enables it after
 * each reset. Wire format, statuses and limits: docs/HUB_NCP_ABI.md.
 *
 * All multi-byte integers are big-endian, as in the rest of the custom ABI.
 * Payload lengths exclude ZiGate framing and the trailing LQI byte that
 * vSL_WriteMessage() appends.
 *
 * RAM: the JN5169 image has tens of bytes of linker margin. This module
 * keeps a few bytes of state and writes its responses into the shared
 * diagnostic TX buffer or the caller's stack buffer.
 *
 ****************************************************************************/
#ifndef HUB_NCP_H_
#define HUB_NCP_H_

#include <jendefs.h>
#include "zps_apl_af.h"
#include "PDM.h"
#include "app_common.h"

#ifndef HUB_NCP
#error "hub_ncp.h must only be included in HUB_NCP=1 builds"
#endif

#define HUBNCP_ABI_MAJOR                  (1U)
#define HUBNCP_ABI_MINOR                  (0U)
#define HUBNCP_REQ_VERSION                (1U)

/* Requests 0x0D30..0x0D39 and their typed responses 0x8D30..0x8D39. */
#define E_SL_MSG_HUB_INFO_REQ             (0x0D30U)
#define E_SL_MSG_HUB_INFO_RSP             (0x8D30U)
#define E_SL_MSG_HUB_SET_MODE_REQ         (0x0D31U)
#define E_SL_MSG_HUB_SET_MODE_RSP         (0x8D31U)
#define E_SL_MSG_HUB_APS_SEND_REQ         (0x0D32U)
#define E_SL_MSG_HUB_APS_SEND_RSP         (0x8D32U)
#define E_SL_MSG_HUB_NET_STATE_REQ        (0x0D33U)
#define E_SL_MSG_HUB_NET_STATE_RSP        (0x8D33U)
#define E_SL_MSG_HUB_TABLE_PAGE_REQ       (0x0D34U)
#define E_SL_MSG_HUB_TABLE_PAGE_RSP       (0x8D34U)
/* Unsolicited: an APS indication in passthrough mode. */
#define E_SL_MSG_HUB_APS_IND              (0x8D35U)
#define E_SL_MSG_HUB_LINK_KEY_REQ         (0x0D36U)
#define E_SL_MSG_HUB_LINK_KEY_RSP         (0x8D36U)
#define E_SL_MSG_HUB_RESTORE_CORE_REQ     (0x0D37U)
#define E_SL_MSG_HUB_RESTORE_CORE_RSP     (0x8D37U)
#define E_SL_MSG_HUB_RESTORE_DEVICE_REQ   (0x0D38U)
#define E_SL_MSG_HUB_RESTORE_DEVICE_RSP   (0x8D38U)
#define E_SL_MSG_HUB_RESTORE_FINISH_REQ   (0x0D39U)
#define E_SL_MSG_HUB_RESTORE_FINISH_RSP   (0x8D39U)
/* Unsolicited: once per boot, after the stock 0x8006/0x8007 restart frame. */
#define E_SL_MSG_HUB_READY                (0x8D3FU)

/* Exact request lengths. */
#define HUBNCP_INFO_REQ_LEN               (5U)
#define HUBNCP_SET_MODE_REQ_LEN           (4U)
#define HUBNCP_APS_SEND_HDR_LEN           (22U)
#define HUBNCP_NET_STATE_REQ_LEN          (3U)
#define HUBNCP_TABLE_PAGE_REQ_LEN         (5U)
#define HUBNCP_LINK_KEY_REQ_LEN           (28U)
#define HUBNCP_RESTORE_CORE_REQ_LEN       (44U)
#define HUBNCP_RESTORE_DEVICE_REQ_LEN     (33U)
#define HUBNCP_RESTORE_FINISH_REQ_LEN     (6U)

/* Exact response lengths. */
#define HUBNCP_INFO_RSP_LEN               (61U)
#define HUBNCP_SET_MODE_RSP_LEN           (5U)
#define HUBNCP_APS_SEND_RSP_LEN           (7U)
#define HUBNCP_NET_STATE_RSP_LEN          (41U)
#define HUBNCP_TABLE_PAGE_HDR_LEN         (9U)
#define HUBNCP_TABLE_PAGE_MAX_ROWS        (12U)
#define HUBNCP_LINK_KEY_RSP_LEN           (13U)
#define HUBNCP_RESTORE_CORE_RSP_LEN       (16U)
#define HUBNCP_RESTORE_DEVICE_RSP_LEN     (18U)
#define HUBNCP_RESTORE_FINISH_RSP_LEN     (9U)
#define HUBNCP_READY_LEN                  (9U)
#define HUBNCP_APS_IND_HDR_LEN            (33U)

/* Typed statuses of the non-restore commands. */
#define HUBNCP_STATUS_OK                  (0U)
#define HUBNCP_STATUS_INVALID_PARAMETER   (2U)
#define HUBNCP_STATUS_NOT_READY           (3U)
#define HUBNCP_STATUS_STACK_REFUSED       (4U)
#define HUBNCP_STATUS_TOO_LARGE           (5U)
#define HUBNCP_STATUS_NO_BUFFER           (6U)

/* Restore statuses extend the experimental OCB statuses 0..5. */
#define HUBNCP_RESTORE_STATUS_NOT_FACTORY_NEW   (6U)
#define HUBNCP_RESTORE_STATUS_INVALID_PARAMETER (7U)
#define HUBNCP_RESTORE_STATUS_NOT_RUNNING       (8U)

/* SET_MODE flags; volatile, cleared by every reset. */
#define HUBNCP_MODE_PASSTHROUGH_ZCL       (0x01U)
#define HUBNCP_MODE_PASSTHROUGH_ZDO       (0x02U)
#define HUBNCP_MODE_MASK                  (0x03U)

/* APS_SEND flags. Bits 1 and 2 are accepted hints that ABI 1.0 ignores: the
 * stack decides fragmentation itself and has no per-request APS ack timeout
 * (sleepy children are served from the indirect queue regardless). */
#define HUBNCP_TX_ACK                     (0x01U)
#define HUBNCP_TX_FRAGMENTATION           (0x02U)
#define HUBNCP_TX_EXTENDED_TIMEOUT        (0x04U)
#define HUBNCP_TX_FLAG_MASK               (0x07U)

/* APS_SEND destination modes. */
#define HUBNCP_DST_GROUP                  (0x01U)
#define HUBNCP_DST_NWK                    (0x02U)
#define HUBNCP_DST_IEEE                   (0x03U)
#define HUBNCP_DST_BROADCAST              (0x0FU)

/* APS_IND flags. */
#define HUBNCP_IND_GROUP                  (0x01U)
#define HUBNCP_IND_BROADCAST              (0x02U)
#define HUBNCP_IND_ACK_REQUESTED          (0x04U)
#define HUBNCP_IND_FRAME_PENDING          (0x08U)

/* TABLE_PAGE tables. */
#define HUBNCP_TABLE_ADDRESS_MAP          (0U)
#define HUBNCP_TABLE_MAC_ADDRESSES        (1U)
#define HUBNCP_TABLE_FLASH_TCLK_EUI       (2U)

/* LINK_KEY operations. */
#define HUBNCP_LINK_KEY_ADD               (1U)
#define HUBNCP_LINK_KEY_REMOVE            (2U)

/* RESTORE_CORE flags. */
#define HUBNCP_RESTORE_FLAG_RESET         (0x01U)

/* RESTORE_DEVICE flags and notes. */
#define HUBNCP_RESTORE_DEV_HAS_KEY        (0x01U)
#define HUBNCP_RESTORE_DEV_IS_CHILD       (0x02U)
#define HUBNCP_RESTORE_NOTE_MAP_IGNORED   (0x01U)
#define HUBNCP_RESTORE_NOTE_KEY_FAILED    (0x02U)
#define HUBNCP_RESTORE_NOTE_CHILD_DEMOTED (0x04U)
#define HUBNCP_RESTORE_NOTE_IEEE_KEPT     (0x01U)

/* Node states reported by NET_STATE and READY. */
#define HUBNCP_NODE_NO_NETWORK            (0U)
#define HUBNCP_NODE_NETWORK_DOWN          (1U)
#define HUBNCP_NODE_NETWORK_UP            (2U)
/* The application's persisted state (PDM record 0x0001) was not this
 * image's coordinator state (another firmware's, or corrupt): the node runs
 * factory new, the record stays until the host erases it (0x0012). */
#define HUBNCP_NODE_PERSIST_REJECTED      (3U)

/* Why a persisted state was rejected (HUBNCP_u8CheckPersistedState). */
#define HUBNCP_PERSIST_OK                 (0U)
#define HUBNCP_PERSIST_READ_FAILED        (1U)
#define HUBNCP_PERSIST_BAD_SIZE           (2U)
#define HUBNCP_PERSIST_BAD_STATE          (3U)
#define HUBNCP_PERSIST_NOT_COORDINATOR    (4U)
/* A record of the stack's own (0xF000..0xF1FF) holds another length than
 * this image's stack reads: another firmware's table sizes or layout. */
#define HUBNCP_PERSIST_STACK_RECORD       (5U)

/* The stack's own persisted records (PDM_IDs.h PDM_ID_INTERNAL_*). */
#define HUBNCP_STACK_RECORD_FIRST         (0xF000U)
#define HUBNCP_STACK_RECORD_LAST          (0xF1FFU)

/* 32-bit hub capability bitmap in HUB_INFO. */
#define HUBNCP_CAP_PASSTHROUGH_ZCL        (1UL << 0)
#define HUBNCP_CAP_PASSTHROUGH_ZDO        (1UL << 1)
#define HUBNCP_CAP_APS_SEND               (1UL << 2)
#define HUBNCP_CAP_BROADCAST_MODES        (1UL << 3)
#define HUBNCP_CAP_TABLE_PAGES            (1UL << 4)
#define HUBNCP_CAP_LINK_KEYS              (1UL << 5)
#define HUBNCP_CAP_RESTORE_CORE           (1UL << 6)
#define HUBNCP_CAP_RESTORE_DEVICES        (1UL << 7)
#define HUBNCP_CAP_SERIAL_STRICT_LENGTH   (1UL << 8)
#define HUBNCP_CAP_READY_EVENT            (1UL << 9)
/* Bit 10 is reserved for APS fragmentation once it is verified on hardware;
 * this image does not claim it. */
#define HUBNCP_CAP_FRAGMENTATION          (1UL << 10)
/* The persisted state is checked at boot (node state 3 when rejected), and
 * END completes a serial frame only while one is being received. */
#define HUBNCP_CAP_PERSIST_CHECK          (1UL << 11)
/* A network resumed at boot is reported up (node state 2) once BDB has
 * restarted it, as one formed or started now: a host need not confirm a
 * stored network with 0x0024. */
#define HUBNCP_CAP_RESUMED_NETWORK_UP     (1UL << 12)
/* The stack's own records are read only at the length this image's stack
 * reads (else node state 3, nothing copied); a stock host's first command
 * turns the hub modes off; 0x0806 clamps to the module's limit. */
#define HUBNCP_CAP_STACK_RECORD_CHECK     (1UL << 13)
#define HUBNCP_CAP_BITMAP                 ( HUBNCP_CAP_PASSTHROUGH_ZCL    \
                                          | HUBNCP_CAP_PASSTHROUGH_ZDO    \
                                          | HUBNCP_CAP_APS_SEND           \
                                          | HUBNCP_CAP_BROADCAST_MODES    \
                                          | HUBNCP_CAP_TABLE_PAGES        \
                                          | HUBNCP_CAP_LINK_KEYS          \
                                          | HUBNCP_CAP_RESTORE_CORE       \
                                          | HUBNCP_CAP_RESTORE_DEVICES    \
                                          | HUBNCP_CAP_SERIAL_STRICT_LENGTH \
                                          | HUBNCP_CAP_READY_EVENT        \
                                          | HUBNCP_CAP_PERSIST_CHECK      \
                                          | HUBNCP_CAP_RESUMED_NETWORK_UP  \
                                          | HUBNCP_CAP_STACK_RECORD_CHECK )

#define HUBNCP_CHIP_JN5169                (0x5169U)
#define HUBNCP_SDK_BUILD                  (2395U)

/* Reads PDM record u16Id into pvBuffer only when it holds exactly u16Size
 * bytes. PDM_eReadDataFromRecord copies the record's stored length whatever
 * the buffer's (libPDM_EEPROM iPDM_ReadDataWithIdFromFileSystem loops over
 * the record's segments and checks the buffer length only for zero), so
 * another firmware's larger record would overrun the buffer. *pu16Stored is
 * the stored length (0: no record). PDM_E_STATUS_USER_BUFFER_SIZE: a record
 * of another size, nothing read. */
PUBLIC PDM_teStatus HUBNCP_eReadRecordExact(uint16 u16Id,
                                           void *pvBuffer,
                                           uint16 u16Size,
                                           uint16 *pu16Stored);

/* Boot, before the stack: checks the application's persisted state just
 * read (status, bytes read, the record); HUBNCP_PERSIST_OK or why not. A
 * rejected state is reported as node state 3 until a network starts. */
PUBLIC uint8 HUBNCP_u8CheckPersistedState(PDM_teStatus eStatus,
                                          uint16 u16BytesRead,
                                          const tsZllState *psState);

/* Boot, after ZPS_eAplAfInit(): whether the stack's read of one of its own
 * records was refused (stored length not the one it asked for; no byte
 * copied, and every later stack record refused too). Then the node runs
 * factory new and reports node state 3; the records stay until the host
 * erases them (0x0012), and a start (0x0024) is refused until then. */
PUBLIC bool_t HUBNCP_bStackRecordsRejected(void);

/* Every valid serial command, before its dispatch: a command only a stock
 * ZiGate host sends (Zigbee2MQTT, zigpy-zigate, the ZiGate plugins) turns
 * the hub modes off. The zigbee-rs hub never sends these. */
PUBLIC void HUBNCP_vObserveHostCommand(uint16 u16Type);

/* Boot: draws the session nonce and emits E_SL_MSG_HUB_READY. */
PUBLIC void HUBNCP_vBoot(void);

/* Observes stack events routed through APP_vBdbCallback (network up/down). */
PUBLIC void HUBNCP_vObserveStackEvent(const ZPS_tsAfEvent *psStackEvent);

/* BDB's coordinator start (bdb_nf.c): what ZPS_eAplZdoStartStack()
 * returned. */
PUBLIC void HUBNCP_vObserveStackStart(uint8 u8Status);

/* What APP_vSendJoinedFormEventToHost() does with a start report (0x8024):
 * send it in full (a success, or status 4), send it without saving records
 * or starting LED/OTA (a failure), or drop it. */
typedef enum
{
    HUBNCP_START_REPORT_SEND = 0,
    HUBNCP_START_REPORT_FAILURE,
    HUBNCP_START_REPORT_DROP
} teHubStartReport;

/* The stock image sends one 0x8024 per boot (plus status 4): a failed start
 * would swallow a later successful formation's report. Here only a success
 * (0 joined, 1 formed) latches. */
PUBLIC teHubStartReport HUBNCP_eStartReport(uint8 u8FormJoin);

/* BDB_EVENT_INIT_SUCCESS: a coordinator on a network resumed it from the PDM
 * (BDB started the stack; ZPS raises no ZPS_EVENT_NWK_STARTED for that). */
PUBLIC void HUBNCP_vObserveBdbInit(void);

/* Passthrough: TRUE when the indication was sent to the host and its APDU
 * freed; the caller must then not route the event any further. */
PUBLIC bool_t HUBNCP_bPassthrough(uint8 u8LocalEndpoint,
                                  ZPS_tsAfEvent *psStackEvent);

/* Serial command dispatch: TRUE when the packet type belongs to this ABI
 * (handled completely, including the outer 0x8000 status). */
PUBLIC bool_t HUBNCP_bHandleCommand(uint16 u16Type, uint16 u16Len,
                                    const uint8 *pu8Rx);

#endif /* HUB_NCP_H_ */
