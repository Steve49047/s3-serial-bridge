// UART 桥：把 UART 收发转成可被 HTTP 访问的环形缓冲
#pragma once

#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"

esp_err_t uart_bridge_init(void);

esp_err_t uart_bridge_set_baud(uint32_t baud);
uint32_t  uart_bridge_get_baud(void);

esp_err_t uart_bridge_set_format(uint8_t data_bits, char parity, uint8_t stop_bits);
void      uart_bridge_get_format(uint8_t *data_bits, char *parity, uint8_t *stop_bits);

esp_err_t uart_bridge_set_pins(int tx_gpio, int rx_gpio);
void      uart_bridge_get_pins(int *tx_gpio, int *rx_gpio);

esp_err_t uart_bridge_write(const uint8_t *data, size_t len);

// 从序号 since 开始取数据；next_seq 为下一次调用应传的 since
size_t    uart_bridge_read_since(uint64_t since, uint8_t *out, size_t max,
                                 uint64_t *next_seq, uint64_t *lost);

// 硬件自检：把 TX 当普通 GPIO 拉高/拉低，读 RX 电平；再给 RX 加上/下拉看是否悬空
esp_err_t uart_bridge_wire_probe(int *rx_when_tx_high, int *rx_when_tx_low,
                                 int *rx_pullup, int *rx_pulldown);

// 片内回环：TX/RX 同一引脚，发 payload 再读回来，验证 UART 驱动本身是否正常
size_t    uart_bridge_pad_loopback(const uint8_t *payload, size_t len,
                                   uint8_t *out, size_t max);

uint64_t uart_bridge_seq(void);        // 累计接收字节数（同时也是"下一条"序号）
uint64_t uart_bridge_tx_bytes(void);
uint64_t uart_bridge_dropped(void);    // 因缓冲溢出被覆盖丢弃的字节数
size_t   uart_bridge_buffered(void);   // 当前缓冲内可读字节数

void     uart_bridge_clear(void);      // 清空缓冲并把序号归零
