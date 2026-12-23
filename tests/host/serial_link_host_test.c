/*
 * Host test of the serial link's receive state machine (SerialLink.c,
 * HUB_NCP): a frame is accepted exactly once; END outside a frame and
 * frames whose data do not match their length are dropped.
 */
#include <stdio.h>
#include <string.h>

#include <jendefs.h>
#include "SerialLink.h"
#include "uart.h"

/* The transmit side is not under test. */
PUBLIC bool_t bPutChar(uint8 u8TxByte) { (void)u8TxByte; return TRUE; }

static int g_checks, g_failures;
#define CHECK_EQ(a, b) do { long long _a = (long long)(a), _b = (long long)(b); \
    g_checks++; if (_a != _b) { g_failures++; \
    fprintf(stderr, "FAIL %s:%d %s == %s (%lld != %lld)\n", \
            __FILE__, __LINE__, #a, #b, _a, _b); } } while (0)

static uint16 g_type, g_len;
static uint8 g_msg[64];

/* Bytes into the receiver; how many complete frames it reported. */
static int feed(const uint8 *b, int n)
{
    int frames = 0, i;
    for (i = 0; i < n; i++)
    {
        if (bSL_ReadMessage(&g_type, &g_len, sizeof g_msg, g_msg, b[i]))
        {
            frames++;
        }
    }
    return frames;
}

/* An encoded frame of TYPE with DATA (LEN bytes, the length field FIELD). */
static int frame(uint8 *out, uint16 type, const uint8 *data, uint16 len, uint16 field)
{
    uint8 raw[80];
    int n = 0, m = 0, i;
    uint8 crc = u8SL_CalculateCRC(type, field, data);
    raw[n++] = (uint8)(type >> 8);
    raw[n++] = (uint8)type;
    raw[n++] = (uint8)(field >> 8);
    raw[n++] = (uint8)field;
    raw[n++] = crc;
    memcpy(&raw[n], data, len);
    n += len;
    out[m++] = SL_START_CHAR;
    for (i = 0; i < n; i++)
    {
        if (raw[i] < 0x10)
        {
            out[m++] = SL_ESC_CHAR;
            out[m++] = raw[i] ^ 0x10;
        }
        else
        {
            out[m++] = raw[i];
        }
    }
    out[m++] = SL_END_CHAR;
    return m;
}

int main(void)
{
    static const uint8 data[3] = { 0x01, 0x00, 0x2A };
    static const uint8 end = SL_END_CHAR;
    uint8 buf[200];
    int n;

    /* END before any frame. */
    CHECK_EQ(feed(&end, 1), 0);

    /* A frame is accepted once; a stray END after it is not a frame. */
    n = frame(buf, 0x0D33, data, 3, 3);
    CHECK_EQ(feed(buf, n), 1);
    CHECK_EQ(g_type, 0x0D33);
    CHECK_EQ(g_len, 3);
    CHECK_EQ(feed(&end, 1), 0);
    CHECK_EQ(feed(&end, 1), 0);

    /* START, then END at once: nothing. */
    buf[0] = SL_START_CHAR;
    buf[1] = SL_END_CHAR;
    CHECK_EQ(feed(buf, 2), 0);

    /* Fewer data bytes than the length field: dropped. */
    n = frame(buf, 0x0D33, data, 2, 3);
    CHECK_EQ(feed(buf, n), 0);
    CHECK_EQ(feed(&end, 1), 0);

    /* The next good frame still goes through, once. */
    n = frame(buf, 0x0D31, data, 3, 3);
    CHECK_EQ(feed(buf, n), 1);
    CHECK_EQ(g_type, 0x0D31);
    CHECK_EQ(feed(&end, 1), 0);

    printf("serial_link host tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
