#include "frame.h"

#include <string.h>

uint16_t frame_crc16(const uint8_t *data, size_t len)
{
    uint16_t crc = 0xFFFF;
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint16_t)data[i] << 8;
        for (int b = 0; b < 8; b++) {
            crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
        }
    }
    return crc;
}

int frame_probe(const uint8_t *d, size_t len)
{
    if (len < FRAME_MIN_LEN) return -1;
    size_t lim = (len < FRAME_MAX_LEN) ? len : FRAME_MAX_LEN;
    for (size_t L = FRAME_MIN_LEN; L <= lim; L++) {
        uint16_t tail = (uint16_t)(d[L - 2] | ((uint16_t)d[L - 1] << 8));
        if (frame_crc16(d + 2, L - 4) == tail) return (int)L;
    }
    // 数据还没到 FRAME_MAX_LEN：可能后面还有字节能让 CRC 成立，等下一批
    return (len < FRAME_MAX_LEN) ? -1 : 0;
}
