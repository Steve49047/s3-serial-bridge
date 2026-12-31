#pragma once
#include "esp_err.h"

// 启动 HTTP 服务（端口 80），注册所有 /api/* 端点
esp_err_t http_api_start(void);
