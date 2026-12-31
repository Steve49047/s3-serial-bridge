// 串口数据过滤：按行（\n 分隔）保留或屏蔽含指定关键字的行，规则存 NVS
#pragma once

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "esp_err.h"

#define FILTER_MAX_RULES 8
#define FILTER_RULE_LEN  32

void        filter_init(void);                 // 从 NVS 载入

bool        filter_enabled(void);
void        filter_set_enabled(bool on);
bool        filter_exclude_mode(void);         // true=屏蔽匹配行，false=只留匹配行
void        filter_set_exclude_mode(bool exclude);

int         filter_count(void);
const char *filter_rule(int idx);
esp_err_t   filter_add(const char *rule);
esp_err_t   filter_del(int idx);
void        filter_clear(void);

// 按行过滤：输入原始字节，输出通过过滤的行。返回写出字节数。
size_t      filter_apply(const uint8_t *in, size_t n, uint8_t *out, size_t outmax);

// 把行缓冲里还没遇到换行的残行按规则吐出（用于串口提示符 / 无换行输出）
size_t      filter_flush(uint8_t *out, size_t outmax);
size_t      filter_pending(void);              // 残行字节数
