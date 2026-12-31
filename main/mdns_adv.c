#include "mdns_adv.h"

#include <stdio.h>
#include "mdns.h"
#include "esp_log.h"
#include "sdkconfig.h"

static const char *TAG = "mdns";
static char s_host[40] = "s3serial";

esp_err_t mdns_adv_start(void)
{
    esp_err_t err = mdns_init();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "mdns_init 失败: %s", esp_err_to_name(err));
        return err;
    }

    snprintf(s_host, sizeof(s_host), "%s", CONFIG_SERIAL_MDNS_HOST);
    mdns_hostname_set(s_host);
    mdns_instance_name_set("ESP32-S3 Serial Bridge");

    err = mdns_service_add(NULL, "_http", "_tcp", 80, NULL, 0);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "service_add 失败: %s", esp_err_to_name(err));
        return err;
    }

    ESP_LOGI(TAG, "可用 http://%s.local/ 访问（STA/IP 变化也不影响这个域名）", s_host);
    return ESP_OK;
}

const char *mdns_adv_host(void)
{
    return s_host;
}
