#pragma once
#include "esp_err.h"

// 启动 mDNS，广播 <hostname>.local 与 _http._tcp
esp_err_t   mdns_adv_start(void);
const char *mdns_adv_host(void);     // 例如 "s3serial"
