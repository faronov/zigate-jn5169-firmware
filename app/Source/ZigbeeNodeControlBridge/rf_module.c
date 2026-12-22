/****************************************************************************
 *
 * RF module variants: see rf_module.h and docs/RF_MODULE_VARIANTS.md.
 * Compiled only when RF_MODULE is not LEGACY. No RAM: every value is a
 * compile-time constant.
 *
 ****************************************************************************/

#include <jendefs.h>
#include <string.h>
#include "AppApi.h"
#include "AppHardwareApi.h"
#include "AHI_ModuleConfiguration.h"
#include "SerialLink.h"
#include "app_common.h"
#include "pdum_apl.h"
#include "pdum_nwk.h"
#include "zigate_apdu_diag.h"
#include "zps_apl_zdo.h"
#include "rf_module.h"

#ifndef RF_MODULE_ID
#error "rf_module.c is only built for an RF_MODULE variant"
#endif

#define RFMODULE_STATIC_ASSERT(cond, tag) \
    typedef char rfmodule_static_assert_##tag[(cond) ? 1 : -1]

RFMODULE_STATIC_ASSERT(sizeof(RFMODULE_NAME) <= RFMODULE_NAME_LEN, name_fits_with_nul);
RFMODULE_STATIC_ASSERT(RFMODULE_TX_MAX <= 10 && RFMODULE_TX_MAX >= -32, tx_range);
RFMODULE_STATIC_ASSERT(RFMODULE_TX_MAX_CH26 <= RFMODULE_TX_MAX, ch26_not_above);

PUBLIC void RFMODULE_vConfigure(void)
{
#ifdef RFMODULE_NXP_MODULE
    /* NXP's own module table: compliance limits, and for the M06 its PA/LNA
     * control outputs. */
    vAHI_ModuleConfigure(RFMODULE_NXP_MODULE);
#else
    vAppApiSetComplianceLimits(RFMODULE_TX_MAX, RFMODULE_TX_MAX_CH26, RFMODULE_CCA);
#endif
#if (RFMODULE_FLAGS & RFMODULE_FLAG_FEM)
    /* RFTX and RFRX control outputs for the front end (also set by NXP's M06
     * entry; repeated so every FEM variant states it explicitly). */
    vAHI_HighPowerModuleEnable(TRUE, TRUE);
#else
    /* No front end: keep the control outputs off (the stock firmware turned
     * them on through vAppApiSetHighPowerMode(HPM05)). */
    vAHI_HighPowerModuleEnable(FALSE, FALSE);
#endif
}

PUBLIC bool_t RFMODULE_bTxPowerAllowed(uint8 u8SixBitCode)
{
    int16 i16Dbm;

    if (u8SixBitCode <= 0x0AU)
    {
        i16Dbm = (int16)u8SixBitCode;
    }
    else if (u8SixBitCode >= 0x20U && u8SixBitCode <= 0x3FU)
    {
        i16Dbm = (int16)u8SixBitCode - 64;
    }
    else
    {
        return FALSE;
    }
    return i16Dbm <= RFMODULE_TX_MAX;
}

PUBLIC void RFMODULE_vEnforceTxLimit(void)
{
    uint32 u32Pib;
    uint8 u8Code;
    int16 i16Dbm;
    int16 i16Max = (ZPS_u8AplZdoGetRadioChannel() == 26U) ?
                   (int16)RFMODULE_TX_MAX_CH26 : (int16)RFMODULE_TX_MAX;

    if (eAppApiPlmeGet(PHY_PIB_ATTR_TX_POWER, &u32Pib) != PHY_ENUM_SUCCESS)
    {
        return;
    }
    u8Code = (uint8)(u32Pib & PHY_PIB_TX_POWER_MASK);
    i16Dbm = (u8Code >= 0x20U) ? ((int16)u8Code - 64) : (int16)u8Code;
    if (i16Dbm > i16Max)
    {
        (void)eAppApiPlmeSet(PHY_PIB_ATTR_TX_POWER,
                             (uint32)((i16Max < 0) ? (i16Max + 64) : i16Max));
    }
}

PUBLIC void RFMODULE_vHandleInfo(uint16 u16Len)
{
    uint8 au8Status[8];
    uint8 au8Tx[RFMODULE_RSP_LEN];
    uint8 u8Length = 0;
    uint8 u8Status = (u16Len == 0U) ? E_SL_MSG_STATUS_SUCCESS :
                                      E_SL_MSG_STATUS_INCORRECT_PARAMETERS;

    ZNC_BUF_U8_UPD  (&au8Status[u8Length], u8Status,               u8Length);
    ZNC_BUF_U8_UPD  (&au8Status[u8Length], 0U,                     u8Length);
    ZNC_BUF_U16_UPD (&au8Status[u8Length], E_SL_MSG_RF_MODULE_REQ, u8Length);
    ZNC_BUF_U8_UPD  (&au8Status[u8Length], 0U,                     u8Length);
    ZNC_BUF_U8_UPD  (&au8Status[u8Length], 0U,                     u8Length);
    ZNC_BUF_U8_UPD  (&au8Status[u8Length], PDUM_u8GetNpduUse(),    u8Length);
    ZNC_BUF_U8_UPD  (&au8Status[u8Length], u8GetApduUse(),         u8Length);
    vSL_WriteMessage(E_SL_MSG_STATUS, u8Length, au8Status, 0);
    if (u8Status != E_SL_MSG_STATUS_SUCCESS)
    {
        return;
    }

    u8Length = 0;
    ZNC_BUF_U8_UPD (&au8Tx[u8Length], RFMODULE_RSP_VERSION,          u8Length);
    ZNC_BUF_U8_UPD (&au8Tx[u8Length], E_SL_MSG_STATUS_SUCCESS,       u8Length);
    ZNC_BUF_U8_UPD (&au8Tx[u8Length], RF_MODULE_ID,                  u8Length);
    ZNC_BUF_U8_UPD (&au8Tx[u8Length], RFMODULE_FLAGS,                u8Length);
    ZNC_BUF_U8_UPD (&au8Tx[u8Length], (uint8)(int8)RFMODULE_TX_MAX,  u8Length);
    ZNC_BUF_U8_UPD (&au8Tx[u8Length], (uint8)(int8)RFMODULE_TX_MAX_CH26, u8Length);
    ZNC_BUF_U8_UPD (&au8Tx[u8Length], RFMODULE_CCA,                  u8Length);
    memset(&au8Tx[u8Length], 0, RFMODULE_NAME_LEN);
    memcpy(&au8Tx[u8Length], RFMODULE_NAME, sizeof(RFMODULE_NAME) - 1U);
    u8Length += RFMODULE_NAME_LEN;
    vSL_WriteMessage(E_SL_MSG_RF_MODULE_RSP, u8Length, au8Tx, 0);
}
