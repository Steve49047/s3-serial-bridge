// 车辆串口帧解析：AA 55 | 01 | CMD | SEQ | PAYLOAD | CRC16(小端)
// CRC16 = CCITT-FALSE(poly 0x1021, init 0xFFFF)，覆盖 CMD 起至 PAYLOAD 末
#pragma once

#include <stdint.h>
#include <stddef.h>

#define FRAME_HEADER0     0xAA
#define FRAME_HEADER1     0x55
#define FRAME_MIN_LEN     6
#define FRAME_MAX_LEN     64
#define FRAME_CMD_HB      0x70     // 心跳帧

uint16_t frame_crc16(const uint8_t *data, size_t len);

// 在 d[0..len) 上尝试取一帧：
//   >0  找到帧长（含帧头与 CRC）
//   -1  数据不足，可能是帧还没收全
//    0  这个位置不是合法帧（CRC 全不匹配）
int frame_probe(const uint8_t *d, size_t len);
