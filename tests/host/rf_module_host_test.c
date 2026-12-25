/*
 * Host test of the RF module variants (rf_module.c), built once per
 * RF_MODULE value by tests/host/run.sh together with NXP's own
 * Components/HardwareAPI/Source/AHI_ModuleConfiguration.c. The radio API is
 * faked and records what reaches it, so the test proves that:
 *  - the limits this firmware reports and enforces equal the limits that
 *    actually reach vAppApiSetComplianceLimits() (NXP's table for NXP
 *    modules, our constants otherwise);
 *  - the PA/LNA control outputs are on exactly for front-end variants;
 *  - TX power codes above the variant's limit are refused;
 *  - 0x0D2D/0x8D2D has its documented layout.
 */
#include <stdio.h>
#include <string.h>

#include <jendefs.h>
#include "AppApi.h"
#include "AppHardwareApi.h"
#include "AHI_ModuleConfiguration.h"
#include "SerialLink.h"
#include "rf_module.h"
#include "tx_power_code.h"
#include "custom_diag.h"

static int g_failures, g_checks;
#define CHECK(cond) do { g_checks++; if (!(cond)) { g_failures++; \
    fprintf(stderr, "FAIL %s:%d [%s] %s\n", __FILE__, __LINE__, RFMODULE_NAME, #cond); } } while (0)
#define CHECK_EQ(a, b) do { long long _a = (long long)(a), _b = (long long)(b); \
    g_checks++; if (_a != _b) { g_failures++; fprintf(stderr, \
    "FAIL %s:%d [%s] %s == %s (%lld != %lld)\n", __FILE__, __LINE__, \
    RFMODULE_NAME, #a, #b, _a, _b); } } while (0)

static int   g_limitCalls, g_hpmModeCalls;
static int8  g_txMax = 127, g_txMax26 = 127;
static uint8 g_cca;
static int   g_rftx = -1, g_rfrx = -1;

PUBLIC void vAppApiSetComplianceLimits(int8 a, int8 b, uint8 c)
{ g_txMax = a; g_txMax26 = b; g_cca = c; g_limitCalls++; }
PUBLIC void vAHI_HighPowerModuleEnable(bool_t tx, bool_t rx) { g_rftx = tx; g_rfrx = rx; }
PUBLIC void vAppApiSetHighPowerMode(uint8 m, bool_t on) { (void)m; (void)on; g_hpmModeCalls++; }
PUBLIC uint8 PDUM_u8GetNpduUse(void) { return 0; }
PUBLIC uint8 u8GetApduUse(void) { return 0; }

static uint16 g_types[4]; static uint16 g_lens[4]; static uint8 g_data[4][64]; static int g_n;
PUBLIC void vSL_WriteMessage(uint16 t, uint16 n, const uint8 *p, uint8 lqi)
{ (void)lqi; if (g_n < 4) { g_types[g_n] = t; g_lens[g_n] = n; memcpy(g_data[g_n], p, n); } g_n++; }

static uint8 code_of(int dbm) { return (uint8)(dbm >= 0 ? dbm : dbm + 64); }

/* The PHY's TX power PIB and the operating channel. */
static uint32 g_pib; static uint8 g_channel = 11; static int g_pibSets;
PUBLIC PHY_Enum_e eAppApiPlmeGet(PHY_PibAttr_e a, uint32 *v)
{ if (a != PHY_PIB_ATTR_TX_POWER) return PHY_ENUM_INVALID_PARAMETER; *v = g_pib; return PHY_ENUM_SUCCESS; }
PUBLIC PHY_Enum_e eAppApiPlmeSet(PHY_PibAttr_e a, uint32 v)
{ if (a != PHY_PIB_ATTR_TX_POWER) return PHY_ENUM_INVALID_PARAMETER; g_pib = v; g_pibSets++; return PHY_ENUM_SUCCESS; }
static int g_aplHandle;
PUBLIC void *ZPS_pvAplZdoGetAplHandle(void) { return &g_aplHandle; }
PUBLIC uint8 zps_u8AplZdoGetRadioChannel(void *a) { (void)a; return g_channel; }

int main(void)
{
    int dbm;

    RFMODULE_vConfigure();
    CHECK_EQ(g_limitCalls, 1);
    CHECK_EQ(g_hpmModeCalls, 0);              /* no stock HPM05 call */
    CHECK_EQ(g_txMax, RFMODULE_TX_MAX);
    CHECK_EQ(g_txMax26, RFMODULE_TX_MAX_CH26);
    CHECK_EQ(g_cca, RFMODULE_CCA);
    CHECK_EQ(g_rftx, (RFMODULE_FLAGS & RFMODULE_FLAG_FEM) ? 1 : 0);
    CHECK_EQ(g_rfrx, (RFMODULE_FLAGS & RFMODULE_FLAG_FEM) ? 1 : 0);

    for (dbm = -32; dbm <= 10; dbm++) {
        CHECK_EQ(RFMODULE_bTxPowerAllowed(code_of(dbm)), dbm <= RFMODULE_TX_MAX);
    }
    CHECK_EQ(RFMODULE_bTxPowerAllowed(0x0B), 0);
    CHECK_EQ(RFMODULE_bTxPowerAllowed(0x1F), 0);
    CHECK_EQ(RFMODULE_bTxPowerAllowed(0x40), 0);

    CHECK((DIAG_CAP_BITMAP & DIAG_CAP_BIT_RF_MODULE) != 0);

    /* 0x0806 as the stock image takes it (any byte, its low six bits as
     * dBm), clamped to an exact code the module allows. */
    {
        int b;
        for (b = 0; b <= 0xFF; b++) {
            uint8 c = TXPOWER_u8Clamp((uint8)b, RFMODULE_TX_MAX);
            int want = b & 0x3F;
            if (want >= 0x20) want -= 64;
            if (want > 10) want = 10;
            if (want > RFMODULE_TX_MAX) want = RFMODULE_TX_MAX;
            CHECK(RFMODULE_bTxPowerAllowed(c));
            CHECK_EQ(c, code_of(want));
        }
        CHECK_EQ(TXPOWER_u8Clamp(20, RFMODULE_TX_MAX), code_of(RFMODULE_TX_MAX < 10 ? RFMODULE_TX_MAX : 10));
        CHECK_EQ(TXPOWER_u8Clamp((uint8)-5, RFMODULE_TX_MAX), code_of(-5));
        CHECK_EQ(TXPOWER_u8Clamp(0x40, RFMODULE_TX_MAX), code_of(RFMODULE_TX_MAX < 0 ? RFMODULE_TX_MAX : 0));
        for (dbm = -32; dbm <= RFMODULE_TX_MAX; dbm++) {
            CHECK_EQ(TXPOWER_u8Clamp(code_of(dbm), RFMODULE_TX_MAX), code_of(dbm));
        }
    }

    /* After a network start: whatever the PHY runs with is brought down to
     * the limit of the operating channel; lower values stay. */
    for (dbm = -32; dbm <= 10; dbm++) {
        int ch;
        for (ch = 25; ch <= 26; ch++) {
            int max = (ch == 26) ? RFMODULE_TX_MAX_CH26 : RFMODULE_TX_MAX;
            g_channel = (uint8)ch;
            g_pib = 0xC0U | code_of(dbm);    /* bits above the code ignored */
            g_pibSets = 0;
            RFMODULE_vEnforceTxLimit();
            if (dbm > max) {
                CHECK_EQ(g_pibSets, 1);
                CHECK_EQ(g_pib, code_of(max));
            } else {
                CHECK_EQ(g_pibSets, 0);
            }
        }
    }

    g_n = 0;
    RFMODULE_vHandleInfo(1);
    CHECK_EQ(g_n, 1);
    CHECK_EQ(g_types[0], E_SL_MSG_STATUS);
    CHECK_EQ(g_data[0][0], E_SL_MSG_STATUS_INCORRECT_PARAMETERS);

    g_n = 0;
    RFMODULE_vHandleInfo(0);
    CHECK_EQ(g_n, 2);
    CHECK_EQ(g_data[0][0], E_SL_MSG_STATUS_SUCCESS);
    CHECK_EQ((g_data[0][2] << 8) | g_data[0][3], E_SL_MSG_RF_MODULE_REQ);
    CHECK_EQ(g_types[1], E_SL_MSG_RF_MODULE_RSP);
    CHECK_EQ(g_lens[1], RFMODULE_RSP_LEN);
    CHECK_EQ(g_data[1][0], 1);
    CHECK_EQ(g_data[1][1], 0);
    CHECK_EQ(g_data[1][2], RF_MODULE_ID);
    CHECK_EQ(g_data[1][3], RFMODULE_FLAGS);
    CHECK_EQ((int8)g_data[1][4], RFMODULE_TX_MAX);
    CHECK_EQ((int8)g_data[1][5], RFMODULE_TX_MAX_CH26);
    CHECK_EQ(g_data[1][6], RFMODULE_CCA);
    CHECK_EQ(memcmp(&g_data[1][7], RFMODULE_NAME, sizeof(RFMODULE_NAME) - 1), 0);
    CHECK_EQ(g_data[1][7 + RFMODULE_NAME_LEN - 1], 0);

    printf("rf_module host tests [%s]: %d checks, %d failures\n",
           RFMODULE_NAME, g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
