// WiFi：上电自动连 STA，同时常开一个 AP 作为兜底入口
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"

esp_err_t wifi_mgr_start(void);

bool wifi_mgr_connected(void);
void wifi_mgr_get_ip(char *buf, size_t len);      // STA IP；未连接返回 "0.0.0.0"
void wifi_mgr_get_ssid(char *buf, size_t len);    // 当前 STA SSID
void wifi_mgr_get_ap_ssid(char *buf, size_t len);

// 保存到 NVS 并立即重连
esp_err_t wifi_mgr_set_credentials(const char *ssid, const char *pass);
