/****************************************************************************
 *
 * RF module variants (docs/RF_MODULE_VARIANTS.md).
 *
 * A build-time choice of the radio module the coordinator runs on, so the
 * TX power limits match the hardware and an external PA/LNA front end is
 * never overdriven. Select it with RF_MODULE=<name> (scripts/build.sh); the
 * default RF_MODULE=LEGACY keeps the stock behaviour and image unchanged.
 *
 * Limits are passed to vAppApiSetComplianceLimits(): the maximum PHY drive
 * code on channels 11-25 and on channel 26, and the raw CCA energy
 * threshold. The MiniMac applies them on every channel/power change
 * (vMMAC_SetChannelAndPower clamps the requested power to the limit of the
 * current channel). They are radio drive levels, not measured EIRP.
 *
 * Sources:
 *  - NXP JN5169-001 modules: NXP's own table in
 *    Components/HardwareAPI/Source/AHI_ModuleConfiguration.c, called through
 *    vAHI_ModuleConfigure(); scripts/check.sh pins that the constants below
 *    equal NXP's.
 *  - Ebyte E75-2G4M10S: a JN5169 module without a front end; NXP's standard
 *    module limits for the chosen region (Ebyte's own certification limits
 *    were not available).
 *  - Aqara ZHWG11LM gateway module with a Skyworks SKY66112-11 FEM: limits
 *    as documented by igorlistopad/Lumi-Router-JN5169 (Apache-2.0),
 *    src/app_router_node.c, which matched the original module firmware.
 *    Reimplemented here from those published values and the NXP API; no
 *    code was copied.
 *
 ****************************************************************************/
#ifndef RF_MODULE_H_
#define RF_MODULE_H_

#include <jendefs.h>

/* Report flags (0x8D2D, 0x8D30). */
#define RFMODULE_FLAG_FEM              (0x01U)  /* RFTX/RFRX FEM control on */
#define RFMODULE_FLAG_ETSI             (0x02U)
#define RFMODULE_FLAG_FCC              (0x04U)
#define RFMODULE_FLAG_NXP_TABLE        (0x08U)  /* vAHI_ModuleConfigure() */
#define RFMODULE_FLAG_LEGACY_HPM       (0x80U)  /* stock HPM05 call, no limits */

#if defined(RF_MODULE_JN5169_M00_ETSI)
#define RF_MODULE_ID                   (1U)
#define RFMODULE_NAME                  "JN5169-001-M00 ETSI"
#define RFMODULE_NXP_MODULE            E_MODULE_JN5169_001_M00_ETSI
#define RFMODULE_TX_MAX                (8)
#define RFMODULE_TX_MAX_CH26           (8)
#define RFMODULE_CCA                   (48U)
#define RFMODULE_FLAGS                 (RFMODULE_FLAG_ETSI | RFMODULE_FLAG_NXP_TABLE)
#elif defined(RF_MODULE_JN5169_M03_ETSI)
#define RF_MODULE_ID                   (2U)
#define RFMODULE_NAME                  "JN5169-001-M03 ETSI"
#define RFMODULE_NXP_MODULE            E_MODULE_JN5169_001_M03_ETSI
#define RFMODULE_TX_MAX                (8)
#define RFMODULE_TX_MAX_CH26           (8)
#define RFMODULE_CCA                   (48U)
#define RFMODULE_FLAGS                 (RFMODULE_FLAG_ETSI | RFMODULE_FLAG_NXP_TABLE)
#elif defined(RF_MODULE_JN5169_M00_FCC)
#define RF_MODULE_ID                   (3U)
#define RFMODULE_NAME                  "JN5169-001-M00 FCC"
#define RFMODULE_NXP_MODULE            E_MODULE_JN5169_001_M00_FCC
#define RFMODULE_TX_MAX                (8)
#define RFMODULE_TX_MAX_CH26           (4)
#define RFMODULE_CCA                   (48U)
#define RFMODULE_FLAGS                 (RFMODULE_FLAG_FCC | RFMODULE_FLAG_NXP_TABLE)
#elif defined(RF_MODULE_JN5169_M03_FCC)
#define RF_MODULE_ID                   (4U)
#define RFMODULE_NAME                  "JN5169-001-M03 FCC"
#define RFMODULE_NXP_MODULE            E_MODULE_JN5169_001_M03_FCC
#define RFMODULE_TX_MAX                (8)
#define RFMODULE_TX_MAX_CH26           (4)
#define RFMODULE_CCA                   (48U)
#define RFMODULE_FLAGS                 (RFMODULE_FLAG_FCC | RFMODULE_FLAG_NXP_TABLE)
#elif defined(RF_MODULE_JN5169_M06_FCC)
#define RF_MODULE_ID                   (5U)
#define RFMODULE_NAME                  "JN5169-001-M06 FCC"
#define RFMODULE_NXP_MODULE            E_MODULE_JN5169_001_M06_FCC
#define RFMODULE_TX_MAX                (0)
#define RFMODULE_TX_MAX_CH26           (-10)
#define RFMODULE_CCA                   (81U)
#define RFMODULE_FLAGS                 (RFMODULE_FLAG_FCC | RFMODULE_FLAG_NXP_TABLE | \
                                        RFMODULE_FLAG_FEM)
#elif defined(RF_MODULE_EBYTE_E75_ETSI)
#define RF_MODULE_ID                   (6U)
#define RFMODULE_NAME                  "E75-2G4M10S ETSI"
#define RFMODULE_NXP_MODULE            E_MODULE_JN5169_001_M00_ETSI
#define RFMODULE_TX_MAX                (8)
#define RFMODULE_TX_MAX_CH26           (8)
#define RFMODULE_CCA                   (48U)
#define RFMODULE_FLAGS                 (RFMODULE_FLAG_ETSI | RFMODULE_FLAG_NXP_TABLE)
#elif defined(RF_MODULE_EBYTE_E75_FCC)
#define RF_MODULE_ID                   (7U)
#define RFMODULE_NAME                  "E75-2G4M10S FCC"
#define RFMODULE_NXP_MODULE            E_MODULE_JN5169_001_M00_FCC
#define RFMODULE_TX_MAX                (8)
#define RFMODULE_TX_MAX_CH26           (4)
#define RFMODULE_CCA                   (48U)
#define RFMODULE_FLAGS                 (RFMODULE_FLAG_FCC | RFMODULE_FLAG_NXP_TABLE)
#elif defined(RF_MODULE_ZHWG11LM_SKY66112)
/* SKY66112-11 FEM: -2 dBm drive on channels 11-25 (Skyworks' recommendation
 * against high TX current; about +20 dBm at the FEM output per its
 * datasheet), -10 dBm on channel 26; CCA 97 for the ~11 dB LNA gain. */
#define RF_MODULE_ID                   (8U)
#define RFMODULE_NAME                  "ZHWG11LM SKY66112"
#define RFMODULE_TX_MAX                (-2)
#define RFMODULE_TX_MAX_CH26           (-10)
#define RFMODULE_CCA                   (97U)
#define RFMODULE_FLAGS                 (RFMODULE_FLAG_FEM)
#else
/* LEGACY (default): the stock firmware calls
 * vAppApiSetHighPowerMode(APP_API_MODULE_HPM05) at boot and never sets
 * compliance limits, so the MiniMac's limits stay at their unlimited
 * default and the PHY maximum (+10) applies. Reported, not changed. */
#define RFMODULE_LEGACY
#define RFMODULE_NAME                  "legacy"
#define RFMODULE_TX_MAX                (10)
#define RFMODULE_TX_MAX_CH26           (10)
#define RFMODULE_CCA                   (0U)
#define RFMODULE_FLAGS                 (RFMODULE_FLAG_LEGACY_HPM)
#endif

#ifdef RFMODULE_LEGACY
#define RFMODULE_ID_VALUE              (0U)
#else
#define RFMODULE_ID_VALUE              RF_MODULE_ID
#endif

/* 0x0D2D / 0x8D2D RF module report, variant builds only (capability bit 21).
 * Request empty. Response: version, status, variant, flags, tx_max:i8,
 * tx_max_ch26:i8, cca, name[20] (ASCII, NUL padded). */
#define E_SL_MSG_RF_MODULE_REQ         (0x0D2DU)
#define E_SL_MSG_RF_MODULE_RSP         (0x8D2DU)
#define RFMODULE_RSP_VERSION           (1U)
#define RFMODULE_NAME_LEN              (20U)
#define RFMODULE_RSP_LEN               (7U + RFMODULE_NAME_LEN)

#ifdef RF_MODULE_ID
/* Boot: configure the module's limits and front end (replaces the stock
 * vAppApiSetHighPowerMode(HPM05) call). */
PUBLIC void RFMODULE_vConfigure(void);
/* A six-bit MiniMac TX power code within this module's channel 11-25 limit;
 * channel 26 is clamped further by the MiniMac itself. */
PUBLIC bool_t RFMODULE_bTxPowerAllowed(uint8 u8SixBitCode);
/* After every network start (the stack's MAC/PHY reset behind it): the TX
 * power the PHY runs with brought down to this module's limit for the
 * operating channel, whatever set it (the reset's default, a persisted
 * value). */
PUBLIC void RFMODULE_vEnforceTxLimit(void);
PUBLIC void RFMODULE_vHandleInfo(uint16 u16Len);
#endif

#endif /* RF_MODULE_H_ */
