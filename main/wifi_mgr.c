#include "wifi_mgr.h"

#include <string.h>
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_wifi.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "nvs.h"
#include "sdkconfig.h"

static const char *TAG = "wifi";

#define NVS_NS "s3ser"

static esp_netif_t        *s_sta_netif;
static bool                s_connected;
static char                s_ip[20]    = "0.0.0.0";
static char                s_ssid[33];
static char                s_pass[65];
static char                s_ap_ssid[33];
static esp_timer_handle_t  s_retry_timer;
static bool                s_inited;

static void retry_cb(void *arg)
{
    esp_wifi_connect();
}

static void event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        if (s_ssid[0]) esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        s_connected = false;
        strcpy(s_ip, "0.0.0.0");
        if (s_ssid[0]) {
            esp_timer_stop(s_retry_timer);
            esp_timer_start_once(s_retry_timer, 5 * 1000 * 1000);
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *ev = (ip_event_got_ip_t *)data;
        snprintf(s_ip, sizeof(s_ip), IPSTR, IP2STR(&ev->ip_info.ip));
        s_connected = true;
        ESP_LOGI(TAG, "已连上 %s，IP %s", s_ssid, s_ip);
    }
}

static void load_creds(void)
{
    nvs_handle_t h;
    size_t len;

    strlcpy(s_ssid, CONFIG_SERIAL_DEFAULT_SSID, sizeof(s_ssid));
    strlcpy(s_pass, CONFIG_SERIAL_DEFAULT_PASS, sizeof(s_pass));

    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        len = sizeof(s_ssid);
        if (nvs_get_str(h, "ssid", s_ssid, &len) != ESP_OK) {
            strlcpy(s_ssid, CONFIG_SERIAL_DEFAULT_SSID, sizeof(s_ssid));
        }
        len = sizeof(s_pass);
        if (nvs_get_str(h, "pass", s_pass, &len) != ESP_OK) {
            strlcpy(s_pass, CONFIG_SERIAL_DEFAULT_PASS, sizeof(s_pass));
        }
        nvs_close(h);
    }
}

esp_err_t wifi_mgr_start(void)
{
    if (s_inited) return ESP_OK;

    load_creds();

    // 必须先初始化 netif 与默认事件循环，否则 esp_netif_create_default_wifi_* 会返回
    // ESP_ERR_INVALID_STATE（0x103），表现为开机 abort 重启
    esp_err_t e = esp_netif_init();
    if (e != ESP_OK && e != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "esp_netif_init: %s", esp_err_to_name(e));
        return e;
    }
    e = esp_event_loop_create_default();
    if (e != ESP_OK && e != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "event_loop_create_default: %s", esp_err_to_name(e));
        return e;
    }

    esp_timer_create_args_t targs = { .callback = retry_cb, .name = "wifi_retry" };
    ESP_ERROR_CHECK(esp_timer_create(&targs, &s_retry_timer));

    s_sta_netif = esp_netif_create_default_wifi_sta();
    if (!s_sta_netif) {
        ESP_LOGE(TAG, "创建 STA netif 失败");
        return ESP_FAIL;
    }
    if (!esp_netif_create_default_wifi_ap()) {
        ESP_LOGW(TAG, "创建 AP netif 失败，兜底热点不可用");
    }

    wifi_init_config_t init_cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init_cfg));

    ESP_ERROR_CHECK(esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                                        event_handler, NULL, NULL));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                                        event_handler, NULL, NULL));

    uint8_t mac[6] = {0};
    esp_wifi_get_mac(WIFI_IF_STA, mac);
    snprintf(s_ap_ssid, sizeof(s_ap_ssid), "S3Serial-%02X%02X", mac[4], mac[5]);

    wifi_config_t ap_cfg = {0};
    strlcpy((char *)ap_cfg.ap.ssid, s_ap_ssid, sizeof(ap_cfg.ap.ssid));
    ap_cfg.ap.ssid_len       = (uint8_t)strlen(s_ap_ssid);
    ap_cfg.ap.channel        = 6;
    ap_cfg.ap.max_connection = 4;
    ap_cfg.ap.authmode       = WIFI_AUTH_WPA2_PSK;
    if (strlen(CONFIG_SERIAL_AP_PASS) >= 8) {
        strlcpy((char *)ap_cfg.ap.password, CONFIG_SERIAL_AP_PASS, sizeof(ap_cfg.ap.password));
    } else {
        ap_cfg.ap.authmode = WIFI_AUTH_OPEN;
    }

    wifi_config_t sta_cfg = {0};
    strlcpy((char *)sta_cfg.sta.ssid, s_ssid, sizeof(sta_cfg.sta.ssid));
    strlcpy((char *)sta_cfg.sta.password, s_pass, sizeof(sta_cfg.sta.password));
    sta_cfg.sta.threshold.authmode = (strlen(s_pass) == 0) ? WIFI_AUTH_OPEN
                                                            : WIFI_AUTH_WPA2_PSK;

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap_cfg));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &sta_cfg));
    ESP_ERROR_CHECK(esp_wifi_start());

    s_inited = true;
    ESP_LOGI(TAG, "STA 目标 %s，兜底 AP %s（密码 %s）", s_ssid[0] ? s_ssid : "(未设置)",
             s_ap_ssid, CONFIG_SERIAL_AP_PASS);
    return ESP_OK;
}

bool wifi_mgr_connected(void)
{
    return s_connected;
}

void wifi_mgr_get_ip(char *buf, size_t len)
{
    snprintf(buf, len, "%s", s_ip);
}

void wifi_mgr_get_ssid(char *buf, size_t len)
{
    snprintf(buf, len, "%s", s_ssid);
}

void wifi_mgr_get_ap_ssid(char *buf, size_t len)
{
    snprintf(buf, len, "%s", s_ap_ssid);
}

esp_err_t wifi_mgr_set_credentials(const char *ssid, const char *pass)
{
    if (!ssid || strlen(ssid) == 0 || strlen(ssid) > 32) return ESP_ERR_INVALID_ARG;
    if (pass && strlen(pass) > 64) return ESP_ERR_INVALID_SIZE;

    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_set_str(h, "ssid", ssid);
    if (err == ESP_OK) err = nvs_set_str(h, "pass", pass ? pass : "");
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    if (err != ESP_OK) return err;

    strlcpy(s_ssid, ssid, sizeof(s_ssid));
    strlcpy(s_pass, pass ? pass : "", sizeof(s_pass));

    wifi_config_t sta_cfg = {0};
    strlcpy((char *)sta_cfg.sta.ssid, s_ssid, sizeof(sta_cfg.sta.ssid));
    strlcpy((char *)sta_cfg.sta.password, s_pass, sizeof(sta_cfg.sta.password));
    sta_cfg.sta.threshold.authmode = (strlen(s_pass) == 0) ? WIFI_AUTH_OPEN : WIFI_AUTH_WPA2_PSK;

    esp_timer_stop(s_retry_timer);
    esp_wifi_disconnect();
    esp_wifi_set_config(WIFI_IF_STA, &sta_cfg);
    esp_wifi_connect();
    ESP_LOGI(TAG, "切换到 %s", s_ssid);
    return ESP_OK;
}
