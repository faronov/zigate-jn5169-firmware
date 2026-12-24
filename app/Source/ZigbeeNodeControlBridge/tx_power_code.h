/****************************************************************************
 *
 * MODULE:  tx_power_code.h
 *
 * The radio's TX power PIB (eAppApiPlmeSet PHY_PIB_ATTR_TX_POWER) takes a
 * six-bit two's-complement dBm code: 0x00..0x0A (0..+10 dBm) and
 * 0x20..0x3F (-32..-1 dBm) round-trip; a larger positive code is clamped by
 * the radio and does not read back. The stock image hands a host's 0x0806
 * byte to the radio as it is (its low six bits); the hub and RF module
 * images clamp it here, to the module's limit, and answer it as stock does.
 *
 * Original work for this repository (no NXP code).
 *
 ****************************************************************************/
#ifndef TX_POWER_CODE_H_
#define TX_POWER_CODE_H_

#include <jendefs.h>

/* The largest positive code that reads back as set. */
#define TXPOWER_MAX_EXACT_DBM   (10)
#define TXPOWER_MIN_DBM         (-32)

/* The six-bit code for a host's 0x0806 byte: its low six bits as dBm (as the
 * radio takes them), at most i16MaxDbm and +10 dBm. */
static inline uint8 TXPOWER_u8Clamp(uint8 u8Requested, int16 i16MaxDbm)
{
    int16 i16Dbm = (int16)(u8Requested & 0x3FU);

    if (i16Dbm >= 0x20)
    {
        i16Dbm -= 64;
    }
    if (i16Dbm > TXPOWER_MAX_EXACT_DBM)
    {
        i16Dbm = TXPOWER_MAX_EXACT_DBM;
    }
    if (i16Dbm > i16MaxDbm)
    {
        i16Dbm = i16MaxDbm;
    }
    if (i16Dbm < TXPOWER_MIN_DBM)
    {
        i16Dbm = TXPOWER_MIN_DBM;
    }
    return (uint8)((i16Dbm < 0) ? (i16Dbm + 64) : i16Dbm);
}

#endif /* TX_POWER_CODE_H_ */
