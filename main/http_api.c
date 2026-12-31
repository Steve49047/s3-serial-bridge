#include "http_api.h"

#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <ctype.h>
#include "esp_http_server.h"
#include "esp_log.h"
#include "sdkconfig.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "uart_bridge.h"
#include "wifi_mgr.h"
#include "webui.h"

static const char *TAG = "http";

#define RX_MAX_CHUNK   32768
#define TX_BODY_MAX    8192
#define STREAM_CHUNK   2048
#define STREAM_MAX_SEC 600

/* ---------------- 工具函数 ---------------- */

static bool qp(httpd_req_t *req, const char *key, char *out, size_t outlen)
{
    size_t qlen = httpd_req_get_url_query_len(req);
    if (qlen == 0) return false;
    char *q = malloc(qlen + 1);
    if (!q) return false;
    bool ok = false;
    if (httpd_req_get_url_query_str(req, q, qlen + 1) == ESP_OK) {
        ok = (httpd_query_key_value(q, key, out, outlen) == ESP_OK);
    }
    free(q);
    return ok;
}

static void url_decode(const char *src, char *dst, size_t dstlen)
{
    size_t o = 0;
    for (size_t i = 0; src[i] && o + 1 < dstlen; i++) {
        if (src[i] == '%' && isxdigit((unsigned char)src[i + 1]) && isxdigit((unsigned char)src[i + 2])) {
            char h[3] = { src[i + 1], src[i + 2], 0 };
            dst[o++] = (char)strtol(h, NULL, 16);
            i += 2;
        } else if (src[i] == '+') {
            dst[o++] = ' ';
        } else {
            dst[o++] = src[i];
        }
    }
    dst[o] = 0;
}

// 把任意字节序列转成 JSON 安全字符串（控制字符/非 ASCII 用 \u00XX）
static size_t json_escape(const uint8_t *in, size_t n, char *out, size_t outlen)
{
    size_t o = 0;
    for (size_t i = 0; i < n && o + 8 < outlen; i++) {
        uint8_t c = in[i];
        if (c == '"' || c == '\\') { out[o++] = '\\'; out[o++] = (char)c; }
        else if (c == '\n') { out[o++] = '\\'; out[o++] = 'n'; }
        else if (c == '\r') { out[o++] = '\\'; out[o++] = 'r'; }
        else if (c == '\t') { out[o++] = '\\'; out[o++] = 't'; }
        else if (c >= 0x20 && c < 0x7f) { out[o++] = (char)c; }
        else { o += (size_t)snprintf(out + o, outlen - o, "\\u%04x", c); }
    }
    out[o] = 0;
    return o;
}

static int hex_nibble(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// "41 42 0a" / "41420a" → 字节流
static size_t parse_hex(const char *s, uint8_t *out, size_t max)
{
    size_t o = 0;
    int hi = -1;
    for (; *s; s++) {
        if (*s == ' ' || *s == ',' || *s == '-') continue;
        int v = hex_nibble(*s);
        if (v < 0) return 0;
        if (hi < 0) { hi = v; }
        else {
            if (o >= max) break;
            out[o++] = (uint8_t)((hi << 4) | v);
            hi = -1;
        }
    }
    return o;
}

static esp_err_t send_json(httpd_req_t *req, const char *json)
{
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    return httpd_resp_sendstr(req, json);
}

static esp_err_t send_err(httpd_req_t *req, const char *msg)
{
    char buf[192];
    snprintf(buf, sizeof(buf), "{\"ok\":false,\"error\":\"%s\"}", msg);
    httpd_resp_set_status(req, "400 Bad Request");
    return send_json(req, buf);
}

/* ---------------- 端点 ---------------- */

static esp_err_t h_index(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    return httpd_resp_send(req, WEBUI_HTML, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t h_status(httpd_req_t *req)
{
    char ip[20], ssid[33], ap[33];
    char buf[640];
    uint8_t db; char par; uint8_t sb;
    int tx, rx;

    wifi_mgr_get_ip(ip, sizeof(ip));
    wifi_mgr_get_ssid(ssid, sizeof(ssid));
    wifi_mgr_get_ap_ssid(ap, sizeof(ap));
    uart_bridge_get_format(&db, &par, &sb);
    uart_bridge_get_pins(&tx, &rx);

    snprintf(buf, sizeof(buf),
             "{\"ok\":true,\"wifi\":{\"connected\":%s,\"ip\":\"%s\",\"ssid\":\"%s\",\"ap\":\"%s\"},"
             "\"uart\":{\"port\":%d,\"baud\":%u,\"data\":%u,\"parity\":\"%c\",\"stop\":%u,\"tx\":%d,\"rx\":%d},"
             "\"rx_total\":%llu,\"tx_total\":%llu,\"buffered\":%u,\"dropped\":%llu,"
             "\"uptime_s\":%lld,\"heap_free\":%u}",
             wifi_mgr_connected() ? "true" : "false", ip, ssid, ap,
             CONFIG_SERIAL_UART_PORT,
             (unsigned)uart_bridge_get_baud(), (unsigned)db, par, (unsigned)sb, tx, rx,
             (unsigned long long)uart_bridge_seq(),
             (unsigned long long)uart_bridge_tx_bytes(),
             (unsigned)uart_bridge_buffered(),
             (unsigned long long)uart_bridge_dropped(),
             (long long)(esp_timer_get_time() / 1000000),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_DEFAULT));
    return send_json(req, buf);
}

static esp_err_t h_baud(httpd_req_t *req)
{
    char v[24];
    if (qp(req, "value", v, sizeof(v))) {
        long b = strtol(v, NULL, 10);
        if (b < 50 || b > 4000000) return send_err(req, "baud 范围 50..4000000");
        if (uart_bridge_set_baud((uint32_t)b) != ESP_OK) return send_err(req, "设置失败");
    }
    char buf[64];
    snprintf(buf, sizeof(buf), "{\"ok\":true,\"baud\":%u}", (unsigned)uart_bridge_get_baud());
    return send_json(req, buf);
}

static esp_err_t h_format(httpd_req_t *req)
{
    char a[8], b[8], c[8];
    bool any = false;
    uint8_t db; char par; uint8_t sb;
    uart_bridge_get_format(&db, &par, &sb);

    if (qp(req, "data", a, sizeof(a))) { db = (uint8_t)atoi(a); any = true; }
    if (qp(req, "parity", b, sizeof(b))) { par = b[0]; any = true; }
    if (qp(req, "stop", c, sizeof(c))) { sb = (uint8_t)atoi(c); any = true; }

    if (any && uart_bridge_set_format(db, par, sb) != ESP_OK) {
        return send_err(req, "data 5..8 / parity N|E|O / stop 1|2");
    }
    uart_bridge_get_format(&db, &par, &sb);
    char buf[80];
    snprintf(buf, sizeof(buf), "{\"ok\":true,\"data\":%u,\"parity\":\"%c\",\"stop\":%u}",
             (unsigned)db, par, (unsigned)sb);
    return send_json(req, buf);
}

static esp_err_t h_pins(httpd_req_t *req)
{
    char a[8], b[8];
    bool any = false;
    int tx, rx;
    uart_bridge_get_pins(&tx, &rx);

    if (qp(req, "tx", a, sizeof(a))) { tx = atoi(a); any = true; }
    if (qp(req, "rx", b, sizeof(b))) { rx = atoi(b); any = true; }
    if (any && uart_bridge_set_pins(tx, rx) != ESP_OK) {
        return send_err(req, "GPIO 非法（0..48，且不能是 19/20）");
    }
    uart_bridge_get_pins(&tx, &rx);
    char buf[64];
    snprintf(buf, sizeof(buf), "{\"ok\":true,\"tx\":%d,\"rx\":%d}", tx, rx);
    return send_json(req, buf);
}

static esp_err_t h_rx(httpd_req_t *req)
{
    char v[32];
    uint64_t since = 0, next = 0, lost = 0;
    size_t max = 4096;
    bool raw = false, hex = false;

    if (qp(req, "since", v, sizeof(v)))  since = strtoull(v, NULL, 10);
    if (qp(req, "max", v, sizeof(v))) {
        long m = strtol(v, NULL, 10);
        if (m > 0) max = ((size_t)m > RX_MAX_CHUNK) ? RX_MAX_CHUNK : (size_t)m;
    }
    if (qp(req, "fmt", v, sizeof(v))) {
        if (!strcmp(v, "raw")) raw = true;
        else if (!strcmp(v, "hex")) hex = true;
    }

    uint8_t *data = malloc(max);
    if (!data) return send_err(req, "内存不足");
    size_t n = uart_bridge_read_since(since, data, max, &next, &lost);

    if (raw) {
        char h[32];
        snprintf(h, sizeof(h), "%llu", (unsigned long long)next);
        httpd_resp_set_hdr(req, "X-Seq-Next", h);
        snprintf(h, sizeof(h), "%u", (unsigned)n);
        httpd_resp_set_hdr(req, "X-Len", h);
        snprintf(h, sizeof(h), "%llu", (unsigned long long)lost);
        httpd_resp_set_hdr(req, "X-Lost", h);
        httpd_resp_set_type(req, "application/octet-stream");
        esp_err_t r = httpd_resp_send(req, (const char *)data, n);
        free(data);
        return r;
    }

    // JSON：text + hex 两份都给，方便 curl 直接看
    char *text = malloc(n + 2);
    char *hexs = malloc(n * 3 + 2);
    if (!text || !hexs) { free(text); free(hexs); free(data); return send_err(req, "内存不足"); }
    json_escape(data, n, text, n + 2);
    for (size_t i = 0; i < n; i++) sprintf(hexs + i * 3, "%02x ", data[i]);
    hexs[n * 3] = 0;

    char *buf = malloc(n * 3 + n + 512);
    if (!buf) { free(text); free(hexs); free(data); return send_err(req, "内存不足"); }
    snprintf(buf, n * 3 + n + 512,
             "{\"ok\":true,\"seq\":%llu,\"next\":%llu,\"len\":%u,\"lost\":%llu,\"text\":\"%s\",\"hex\":\"%s\"}",
             (unsigned long long)since, (unsigned long long)next, (unsigned)n,
             (unsigned long long)lost, text, hexs);

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    esp_err_t r = httpd_resp_sendstr(req, buf);
    free(buf); free(text); free(hexs); free(data);
    return r;
}

// 持续推流：curl -N http://IP/api/stream 等价于 tail -f 串口
static esp_err_t h_stream(httpd_req_t *req)
{
    char v[32];
    uint64_t since = 0;
    bool hex = false;
    if (qp(req, "since", v, sizeof(v))) since = strtoull(v, NULL, 10);
    if (qp(req, "fmt", v, sizeof(v))) hex = !strcmp(v, "hex");

    uint8_t *data = malloc(STREAM_CHUNK);
    char    *out  = malloc(STREAM_CHUNK * (hex ? 3 : 1) + 8);
    if (!data || !out) { free(data); free(out); return send_err(req, "内存不足"); }

    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");

    int64_t deadline = esp_timer_get_time() + (int64_t)STREAM_MAX_SEC * 1000000;

    while (1) {
        uint64_t next, lost;
        size_t n = uart_bridge_read_since(since, data, STREAM_CHUNK, &next, &lost);
        if (n == 0) {
            if (esp_timer_get_time() > deadline) break;
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        size_t o = 0;
        if (hex) {
            for (size_t i = 0; i < n; i++) o += (size_t)snprintf(out + o, 4, "%02x ", data[i]);
        } else {
            memcpy(out, data, n);
            o = n;
        }
        if (httpd_resp_send_chunk(req, out, o) != ESP_OK) break;
        since = next;
        if (esp_timer_get_time() > deadline) break;
    }

    free(data);
    free(out);
    httpd_resp_send_chunk(req, NULL, 0);
    return ESP_OK;
}

static esp_err_t h_tx(httpd_req_t *req)
{
    char *body = NULL;
    size_t body_len = 0;
    esp_err_t err = ESP_OK;

    // 1) POST 裸 body 直接透传
    if (req->method == HTTP_POST) {
        size_t len = req->content_len;
        if (len > TX_BODY_MAX) return send_err(req, "body 超过 8192 字节");
        if (len > 0) {
            body = malloc(len + 1);
            if (!body) return send_err(req, "内存不足");
            size_t got = 0;
            while (got < len) {
                int r = httpd_req_recv(req, body + got, len - got);
                if (r <= 0) { free(body); return send_err(req, "读取 body 失败"); }
                got += (size_t)r;
            }
            body[len] = 0;
            body_len = len;
            err = uart_bridge_write((uint8_t *)body, body_len);
            free(body);
            body = NULL;
        }
    }

    // 2) 查询串：text=... 或 hex=...
    char *v = malloc(TX_BODY_MAX);
    char *dec = malloc(TX_BODY_MAX);
    if (!v || !dec) { free(v); free(dec); return send_err(req, "内存不足"); }

    if (qp(req, "text", v, TX_BODY_MAX)) {
        url_decode(v, dec, TX_BODY_MAX);
        body_len = strlen(dec);
        err = uart_bridge_write((uint8_t *)dec, body_len);
    } else if (qp(req, "hex", v, TX_BODY_MAX)) {
        size_t n = parse_hex(v, (uint8_t *)dec, TX_BODY_MAX);
        if (!n && v[0]) { free(v); free(dec); return send_err(req, "hex 非法"); }
        body_len = n;
        err = uart_bridge_write((uint8_t *)dec, n);
    }
    free(v);
    free(dec);

    char buf[96];
    snprintf(buf, sizeof(buf), "{\"ok\":%s,\"sent\":%u}",
             (err == ESP_OK) ? "true" : "false", (unsigned)body_len);
    return send_json(req, buf);
}

static esp_err_t h_clear(httpd_req_t *req)
{
    uart_bridge_clear();
    char buf[64];
    snprintf(buf, sizeof(buf), "{\"ok\":true,\"next\":%llu}", (unsigned long long)uart_bridge_seq());
    return send_json(req, buf);
}

static esp_err_t h_wifi(httpd_req_t *req)
{
    char ssid[64], pass[80];
    if (qp(req, "ssid", ssid, sizeof(ssid))) {
        char s_dec[64], p_dec[80] = "";
        url_decode(ssid, s_dec, sizeof(s_dec));
        if (qp(req, "pass", pass, sizeof(pass))) url_decode(pass, p_dec, sizeof(p_dec));
        if (wifi_mgr_set_credentials(s_dec, p_dec) != ESP_OK) {
            return send_err(req, "保存失败（SSID 1..32 字符）");
        }
    }
    char ip[20], cur[33], ap[33];
    wifi_mgr_get_ip(ip, sizeof(ip));
    wifi_mgr_get_ssid(cur, sizeof(cur));
    wifi_mgr_get_ap_ssid(ap, sizeof(ap));
    char buf[192];
    snprintf(buf, sizeof(buf),
             "{\"ok\":true,\"connected\":%s,\"ip\":\"%s\",\"ssid\":\"%s\",\"ap\":\"%s\"}",
             wifi_mgr_connected() ? "true" : "false", ip, cur, ap);
    return send_json(req, buf);
}

static void restart_task(void *arg)
{
    vTaskDelay(pdMS_TO_TICKS(500));
    esp_restart();
}

static esp_err_t h_restart(httpd_req_t *req)
{
    send_json(req, "{\"ok\":true,\"restarting\":true}");
    xTaskCreate(restart_task, "restart", 2048, NULL, 5, NULL);
    return ESP_OK;
}

esp_err_t http_api_start(void)
{
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.uri_match_fn      = httpd_uri_match_wildcard;
    cfg.max_uri_handlers  = 20;
    cfg.stack_size        = 8192;
    cfg.lru_purge_enable  = true;

    httpd_handle_t srv = NULL;
    esp_err_t err = httpd_start(&srv, &cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "httpd 启动失败: %s", esp_err_to_name(err));
        return err;
    }

    static const httpd_uri_t uris[] = {
        { .uri = "/",           .method = HTTP_GET,  .handler = h_index   },
        { .uri = "/api/status", .method = HTTP_GET,  .handler = h_status  },
        { .uri = "/api/baud",   .method = HTTP_GET,  .handler = h_baud    },
        { .uri = "/api/format", .method = HTTP_GET,  .handler = h_format  },
        { .uri = "/api/pins",   .method = HTTP_GET,  .handler = h_pins    },
        { .uri = "/api/rx",     .method = HTTP_GET,  .handler = h_rx      },
        { .uri = "/api/stream", .method = HTTP_GET,  .handler = h_stream  },
        { .uri = "/api/tx",     .method = HTTP_GET,  .handler = h_tx      },
        { .uri = "/api/tx",     .method = HTTP_POST, .handler = h_tx      },
        { .uri = "/api/clear",  .method = HTTP_GET,  .handler = h_clear   },
        { .uri = "/api/wifi",   .method = HTTP_GET,  .handler = h_wifi    },
        { .uri = "/api/restart",.method = HTTP_GET,  .handler = h_restart },
    };
    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) {
        err = httpd_register_uri_handler(srv, &uris[i]);
        if (err != ESP_OK) ESP_LOGW(TAG, "注册 %s 失败", uris[i].uri);
    }

    ESP_LOGI(TAG, "HTTP :80 已启动，端点 /api/status /api/baud /api/format "
                  "/api/pins /api/rx /api/stream /api/tx /api/clear /api/wifi /api/restart");
    return ESP_OK;
}
