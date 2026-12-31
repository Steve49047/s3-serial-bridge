// ESP32-S3 串口桥：UART ⇄ WiFi/HTTP，用 curl 就能看串口窗口、改波特率
#include <string.h>
#include <stdio.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

#include "uart_bridge.h"
#include "wifi_mgr.h"
#include "http_api.h"
#include "filter.h"
#include "mdns_adv.h"

static const char *TAG = "main";

void app_main(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    filter_init();
    ESP_ERROR_CHECK(uart_bridge_init());
    ESP_ERROR_CHECK(wifi_mgr_start());
    mdns_adv_start();          // 失败不影响其他功能
    ESP_ERROR_CHECK(http_api_start());

    ESP_LOGI(TAG, "启动完成，浏览器访问 http://%s.local/ ，文档 /api/help", mdns_adv_host());
    ESP_LOGI(TAG, "示例: curl http://<IP>/api/status");

    while (1) {
        vTaskDelay(pdMS_TO_TICKS(5000));
        char ip[20];
        wifi_mgr_get_ip(ip, sizeof(ip));
        ESP_LOGI(TAG, "IP=%s baud=%u RX=%llu TX=%llu 空闲堆=%u",
                 ip, (unsigned)uart_bridge_get_baud(),
                 (unsigned long long)uart_bridge_seq(),
                 (unsigned long long)uart_bridge_tx_bytes(),
                 (unsigned)esp_get_free_heap_size());
    }
}
