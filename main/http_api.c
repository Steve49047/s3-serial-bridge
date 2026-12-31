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
#include "filter.h"
#include "mdns_adv.h"
#include "webui.h"
#include "help_text.h"
#include "frame.h"

static const char *TAG = "http";

#define RX_MAX_CHUNK   32768
#define TX_BODY_MAX    8192
#define STREAM_CHUNK   2048
#define STREAM_MAX_SEC 600
#define FILT_SLACK     1024
#define FRAME_OUT_MAX   32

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

// 任意字节 → JSON 安全字符串（控制字符/非 ASCII 用 \u00XX）
static void json_escape(const uint8_t *in, size_t n, char *out, size_t outlen)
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
}

static int hex_nibble(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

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
    char buf[896];
    uint8_t db; char par; uint8_t sb;
    int tx, rx;

    wifi_mgr_get_ip(ip, sizeof(ip));
    wifi_mgr_get_ssid(ssid, sizeof(ssid));
    wifi_mgr_get_ap_ssid(ap, sizeof(ap));
    uart_bridge_get_format(&db, &par, &sb);
    uart_bridge_get_pins(&tx, &rx);

    snprintf(buf, sizeof(buf),
             "{\"ok\":true,"
             "\"wifi\":{\"connected\":%s,\"ip\":\"%s\",\"ssid\":\"%s\",\"ap\":\"%s\"},"
             "\"uart\":{\"port\":%d,\"baud\":%u,\"data\":%u,\"parity\":\"%c\",\"stop\":%u,\"tx\":%d,\"rx\":%d},"
             "\"filter\":{\"enabled\":%s,\"mode\":\"%s\",\"rules\":%d},"
             "\"rx_total\":%llu,\"tx_total\":%llu,\"buffered\":%u,\"dropped\":%llu,"
             "\"mdns\":\"%s.local\",\"uptime_s\":%lld,\"heap_free\":%u}",
             wifi_mgr_connected() ? "true" : "false", ip, ssid, ap,
             CONFIG_SERIAL_UART_PORT,
             (unsigned)uart_bridge_get_baud(), (unsigned)db, par, (unsigned)sb, tx, rx,
             filter_enabled() ? "true" : "false",
             filter_exclude_mode() ? "exclude" : "include", filter_count(),
             (unsigned long long)uart_bridge_seq(),
             (unsigned long long)uart_bridge_tx_bytes(),
             (unsigned)uart_bridge_buffered(),
             (unsigned long long)uart_bridge_dropped(),
             mdns_adv_host(),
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

static esp_err_t h_filter(httpd_req_t *req)
{
    char v[160];
    char dec[160];

    if (qp(req, "add", v, sizeof(v))) {
        url_decode(v, dec, sizeof(dec));
        esp_err_t e = filter_add(dec);
        if (e == ESP_ERR_NO_MEM) return send_err(req, "规则已满（最多 8 条）");
        if (e != ESP_OK) return send_err(req, "规则非法（1..31 字符）");
    }
    if (qp(req, "del", v, sizeof(v))) {
        if (filter_del(atoi(v)) != ESP_OK) return send_err(req, "索引越界");
    }
    if (qp(req, "clear", v, sizeof(v))) {
        if (atoi(v)) filter_clear();
    }
    if (qp(req, "mode", v, sizeof(v))) {
        if (!strcmp(v, "exclude")) filter_set_exclude_mode(true);
        else if (!strcmp(v, "include")) filter_set_exclude_mode(false);
        else return send_err(req, "mode=include|exclude");
    }
    if (qp(req, "on", v, sizeof(v))) {
        filter_set_enabled(atoi(v) != 0);
    }

    char buf[512];
    int o = snprintf(buf, sizeof(buf),
                     "{\"ok\":true,\"enabled\":%s,\"mode\":\"%s\",\"count\":%d,\"rules\":[",
                     filter_enabled() ? "true" : "false",
                     filter_exclude_mode() ? "exclude" : "include",
                     filter_count());
    for (int i = 0; i < filter_count(); i++) {
        const char *r = filter_rule(i);
        char esc[96];
        json_escape((const uint8_t *)r, strlen(r), esc, sizeof(esc));
        o += snprintf(buf + o, sizeof(buf) - o, "%s\"%s\"", i ? "," : "", esc);
    }
    snprintf(buf + o, sizeof(buf) - o, "]}");
    return send_json(req, buf);
}

static esp_err_t h_help_text(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    return httpd_resp_send(req, HELP_TEXT, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t h_help_html(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_sendstr_chunk(req,
        "<!DOCTYPE html><html><head><meta charset=\"utf-8\">"
        "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
        "<title>串口桥技术文档</title><style>"
        "body{background:#0e1116;color:#cfd8e3;margin:0;padding:14px;"
        "font:13px/1.6 ui-monospace,Menlo,Consolas,monospace}"
        "pre{white-space:pre-wrap;word-break:break-word;margin:0}"
        "a{color:#58a6ff}"
        "</style></head><body><pre>");
    httpd_resp_sendstr_chunk(req, HELP_TEXT);
    httpd_resp_sendstr_chunk(req, "</pre></body></html>");
    httpd_resp_sendstr_chunk(req, NULL);
    return ESP_OK;
}

static esp_err_t h_rx(httpd_req_t *req)
{
    char v[32];
    uint64_t since = 0, next = 0, lost = 0;
    size_t max = 4096;
    bool raw = false, nf = false, flush = false;
    bool since_given = false;

    if (qp(req, "since", v, sizeof(v))) { since = strtoull(v, NULL, 10); since_given = true; }
    if (qp(req, "max", v, sizeof(v))) {
        long m = strtol(v, NULL, 10);
        if (m > 0) max = ((size_t)m > RX_MAX_CHUNK) ? RX_MAX_CHUNK : (size_t)m;
    }
    if (qp(req, "fmt", v, sizeof(v))) {
        if (!strcmp(v, "raw")) raw = true;
    }
    if (qp(req, "nf", v, sizeof(v)))    nf = atoi(v) != 0;
    if (qp(req, "flush", v, sizeof(v))) flush = atoi(v) != 0;

    // 不传 since 时返回当前缓冲里全部可读数据（"现在窗口里有什么"），
    // 想连续 tail 就用上次的 next 当 since，或者用 /api/stream
    if (!since_given) {
        uint64_t total = uart_bridge_seq();
        uint64_t buffered = (uint64_t)uart_bridge_buffered();
        since = (total > buffered) ? (total - buffered) : 0;
    }

    uint8_t *data = malloc(max);
    if (!data) return send_err(req, "内存不足");
    size_t n = uart_bridge_read_since(since, data, max, &next, &lost);

    uint8_t *filt = NULL;
    size_t fn = n;
    bool use_filter = filter_enabled() && !nf && !raw;
    if (use_filter || (flush && filter_enabled())) {
        filt = malloc(max + FILT_SLACK);
        if (filt) {
            fn = filter_apply(data, n, filt, max);
            if (flush) fn += filter_flush(filt + fn, FILT_SLACK - 16);
        }
    } else if (flush) {
        // 无过滤时 flush 无意义（数据本来就有）
    }
    const uint8_t *src = filt ? filt : data;
    size_t src_len = filt ? fn : n;

    if (raw) {
        char h[32];
        snprintf(h, sizeof(h), "%llu", (unsigned long long)next);
        httpd_resp_set_hdr(req, "X-Seq-Next", h);
        snprintf(h, sizeof(h), "%u", (unsigned)n);
        httpd_resp_set_hdr(req, "X-Len", h);
        snprintf(h, sizeof(h), "%llu", (unsigned long long)lost);
        httpd_resp_set_hdr(req, "X-Lost", h);
        httpd_resp_set_hdr(req, "X-Filtered", "0");
        httpd_resp_set_type(req, "application/octet-stream");
        esp_err_t r = httpd_resp_send(req, (const char *)data, n);
        free(data); free(filt);
        return r;
    }

    char *text = malloc(src_len * 6 + 8);          // 非 ASCII 展开成 \u00XX 要 6 倍空间
    char *hexs = malloc(src_len * 3 + 8);
    if (!text || !hexs) { free(text); free(hexs); free(data); free(filt); return send_err(req, "内存不足"); }
    json_escape(src, src_len, text, src_len * 6 + 8);
    for (size_t i = 0; i < src_len; i++) sprintf(hexs + i * 3, "%02x ", src[i]);
    hexs[src_len * 3] = 0;

    size_t cap = src_len * 9 + 512;
    char *buf = malloc(cap);
    if (!buf) { free(text); free(hexs); free(data); free(filt); return send_err(req, "内存不足"); }
    snprintf(buf, cap,
             "{\"ok\":true,\"seq\":%llu,\"next\":%llu,\"len\":%u,\"lost\":%llu,\"pending\":%u,"
             "\"filtered\":%s,\"text\":\"%s\",\"hex\":\"%s\"}",
             (unsigned long long)since, (unsigned long long)next, (unsigned)src_len,
             (unsigned long long)lost, (unsigned)uart_bridge_buffered(),
             use_filter ? "true" : "false", text, hexs);

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    esp_err_t r = httpd_resp_sendstr(req, buf);
    free(buf); free(text); free(hexs); free(data); free(filt);
    return r;
}

// 持续推流：curl -N .../api/stream 等价于 tail -f 串口
static esp_err_t h_stream(httpd_req_t *req)
{
    char v[32];
    uint64_t since = 0;
    bool hex = false, nf = false;
    if (qp(req, "since", v, sizeof(v))) since = strtoull(v, NULL, 10);
    else {
        uint64_t total = uart_bridge_seq();
        uint64_t buffered = (uint64_t)uart_bridge_buffered();
        since = (total > buffered) ? (total - buffered) : 0;   // 先补当前缓冲，再跟着推
    }
    if (qp(req, "fmt", v, sizeof(v)))   hex = !strcmp(v, "hex");
    if (qp(req, "nf", v, sizeof(v)))    nf = atoi(v) != 0;

    const size_t chunk = STREAM_CHUNK;
    uint8_t *data = malloc(chunk);
    uint8_t *filt = malloc(chunk + FILT_SLACK);
    char    *out  = malloc((chunk + FILT_SLACK) * (hex ? 3 : 1) + 8);
    if (!data || !filt || !out) { free(data); free(filt); free(out); return send_err(req, "内存不足"); }

    bool use_filter = filter_enabled() && !nf;

    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");

    int64_t deadline = esp_timer_get_time() + (int64_t)STREAM_MAX_SEC * 1000000;
    int64_t last_data = esp_timer_get_time();

    while (1) {
        uint64_t next, lost;
        size_t n = uart_bridge_read_since(since, data, chunk, &next, &lost);

        const uint8_t *src;
        size_t src_len;

        if (n > 0) {
            last_data = esp_timer_get_time();
            if (use_filter) {
                src_len = filter_apply(data, n, filt, chunk);
                src = filt;
            } else {
                src_len = n;
                src = data;
            }
            since = next;
        } else {
            if (use_filter && filter_pending() && (esp_timer_get_time() - last_data) > 500000) {
                src_len = filter_flush(filt, FILT_SLACK);
                src = filt;
            } else {
                if (esp_timer_get_time() > deadline) break;
                vTaskDelay(pdMS_TO_TICKS(100));
                continue;
            }
        }

        if (src_len == 0) {
            if (esp_timer_get_time() > deadline) break;
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }

        size_t o = 0;
        if (hex) {
            for (size_t i = 0; i < src_len; i++) o += (size_t)snprintf(out + o, 4, "%02x ", src[i]);
        } else {
            memcpy(out, src, src_len);
            o = src_len;
        }
        if (httpd_resp_send_chunk(req, out, o) != ESP_OK) break;
        if (esp_timer_get_time() > deadline) break;
    }

    free(data); free(filt); free(out);
    httpd_resp_send_chunk(req, NULL, 0);
    return ESP_OK;
}

static esp_err_t h_tx(httpd_req_t *req)
{
    char *body = NULL;
    size_t body_len = 0;
    esp_err_t err = ESP_OK;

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
        }
    }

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

// 硬件自检：判断 TX/RX 之间到底有没有线、是不是被钳住
static esp_err_t h_selfcheck(httpd_req_t *req)
{
    int hi = -1, lo = -1, pu = -1, pd = -1;
    uart_bridge_wire_probe(&hi, &lo, &pu, &pd);

    const char *verdict;
    if (hi == 1 && lo == 0)      verdict = "线通: TX 高时 RX=1、TX 低时 RX=0，两脚之间确有导线";
    else if (hi == 0 && lo == 0) verdict = "RX 被恒定拉低: 线接到了 GND，或目标板未上电把 TX 钳在 0V";
    else if (hi == 1 && lo == 1) verdict = "RX 被恒定拉高: 接到了 3V3/5V，或对方一直输出高";
    else                         verdict = "RX 悬空: 两脚之间没有导线（杜邦线没接触上）";

    int tx, rx;
    uart_bridge_get_pins(&tx, &rx);

    char buf[512];
    snprintf(buf, sizeof(buf),
             "{\"ok\":true,\"tx\":%d,\"rx\":%d,"
             "\"rx_when_tx_high\":%d,\"rx_when_tx_low\":%d,"
             "\"rx_pullup\":%d,\"rx_pulldown\":%d,"
             "\"wire_ok\":%s,\"verdict\":\"%s\"}",
             tx, rx, hi, lo, pu, pd,
             (hi == 1 && lo == 0) ? "true" : "false", verdict);
    return send_json(req, buf);
}

/* ---------------- 帧解析 ---------------- */

typedef struct {
    uint64_t frames, hb, other, gap, crc_err, junk, lost;
    uint64_t parsed_upto;         // 已解析到的绝对序号（避免重复统计）
    uint8_t  last_seq;
    bool     have_last;
    uint8_t  last_payload[FRAME_MAX_LEN];
    size_t   last_plen;
} frame_stat_t;

static frame_stat_t s_fst;

static void fst_note_frame(uint8_t cmd, uint8_t seq, const uint8_t *pl, size_t plen)
{
    s_fst.frames++;
    if (cmd != FRAME_CMD_HB) { s_fst.other++; return; }
    s_fst.hb++;

    if (s_fst.have_last && seq != (uint8_t)(s_fst.last_seq + 1)) s_fst.gap++;
    s_fst.last_seq = seq;
    s_fst.have_last = true;

    if (plen > 0 && plen <= sizeof(s_fst.last_payload)) {
        if (s_fst.last_plen == plen && memcmp(s_fst.last_payload, pl, plen) != 0) {
            char h[3 * 32 + 1];
            size_t m = plen > 32 ? 32 : plen;
            for (size_t i = 0; i < m; i++) sprintf(h + i * 3, "%02x ", pl[i]);
            h[m * 3] = 0;
            ESP_LOGW(TAG, "心跳载荷变化: %s", h);
        }
        memcpy(s_fst.last_payload, pl, plen);
        s_fst.last_plen = plen;
    }
}

// 按帧解析：AA 55 帧头 + CRC 定界，可滤掉心跳，附累计统计
//   curl ".../api/frames"            只给上次之后的增量
//   curl ".../api/frames?since=0"    从头回放缓冲里的帧
//   curl ".../api/frames?hb=0"       不给心跳帧，只看别的
static esp_err_t h_frames(httpd_req_t *req)
{
    char v[32];
    uint64_t since = 0;
    bool since_given = false, skip_hb = false;
    size_t max = 4096;

    if (qp(req, "since", v, sizeof(v))) { since = strtoull(v, NULL, 10); since_given = true; }
    if (qp(req, "max", v, sizeof(v))) {
        long m = strtol(v, NULL, 10);
        if (m > 0) max = ((size_t)m > RX_MAX_CHUNK) ? RX_MAX_CHUNK : (size_t)m;
    }
    if (qp(req, "hb", v, sizeof(v))) skip_hb = (atoi(v) == 0);

    // 默认从"已解析到的位置"继续；显式 since 才回放历史
    uint64_t start = since_given ? since : s_fst.parsed_upto;
    if (start < s_fst.parsed_upto) start = s_fst.parsed_upto;   // 统计只算新解的部分

    uint8_t *data = malloc(max);
    char    *items = malloc(FRAME_OUT_MAX * 160 + 32);
    char    *out   = malloc(FRAME_OUT_MAX * 160 + 640);
    if (!data || !items || !out) {
        free(data); free(items); free(out);
        return send_err(req, "内存不足");
    }

    uint64_t next = start, lost = 0;
    size_t n = uart_bridge_read_since(start, data, max, &next, &lost);
    if (lost) { s_fst.lost += lost; }

    size_t pos = 0, nitem = 0;
    items[0] = 0;

    while (pos + 1 < n) {
        if (data[pos] != FRAME_HEADER0 || data[pos + 1] != FRAME_HEADER1) {
            s_fst.junk++;
            pos++;
            continue;
        }
        int L = frame_probe(data + pos, n - pos);
        if (L < 0) break;                        // 帧还没收全
        if (L == 0) { s_fst.crc_err++; pos++; continue; }

        const uint8_t *f = data + pos;
        uint8_t cmd = f[3];
        uint8_t seq = f[4];
        bool is_hb = (cmd == FRAME_CMD_HB);
        fst_note_frame(cmd, seq, f + 5, (size_t)(L - 7));

        if (!(is_hb && skip_hb)) {
            if (nitem < FRAME_OUT_MAX) {
                char hex[3 * FRAME_MAX_LEN + 1];
                size_t hl = (size_t)L > FRAME_MAX_LEN ? FRAME_MAX_LEN : (size_t)L;
                for (size_t k = 0; k < hl; k++) sprintf(hex + k * 3, "%02x ", f[k]);
                hex[hl * 3] = 0;
                if (nitem) strncat(items, ",", FRAME_OUT_MAX * 160);
                size_t used = strlen(items);
                snprintf(items + used, FRAME_OUT_MAX * 160 - used,
                         "{\"cmd\":\"%02x\",\"seq\":%u,\"len\":%d,\"hb\":%s,\"hex\":\"%s\"}",
                         cmd, (unsigned)seq, L, is_hb ? "true" : "false", hex);
                nitem++;
            }
        }
        pos += (size_t)L;

        if (nitem >= FRAME_OUT_MAX && pos + 2 < n) break;   // 一轮给够就先停
    }

    s_fst.parsed_upto = start + (uint64_t)pos;

    snprintf(out, FRAME_OUT_MAX * 160 + 640,
             "{\"ok\":true,\"from\":%llu,\"next\":%llu,\"pending\":%u,"
             "\"stat\":{\"frames\":%llu,\"hb\":%llu,\"other\":%llu,\"gap\":%llu,"
             "\"crc_err\":%llu,\"junk\":%llu,\"lost\":%llu},"
             "\"frames\":[%s]}",
             (unsigned long long)start,
             (unsigned long long)(start + (uint64_t)pos),
             (unsigned)uart_bridge_buffered(),
             (unsigned long long)s_fst.frames, (unsigned long long)s_fst.hb,
             (unsigned long long)s_fst.other, (unsigned long long)s_fst.gap,
             (unsigned long long)s_fst.crc_err, (unsigned long long)s_fst.junk,
             (unsigned long long)s_fst.lost, items);

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    esp_err_t r = httpd_resp_sendstr(req, out);
    free(data); free(items); free(out);
    return r;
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
    cfg.max_uri_handlers  = 24;
    cfg.stack_size        = 8192;
    cfg.lru_purge_enable  = true;

    httpd_handle_t srv = NULL;
    esp_err_t err = httpd_start(&srv, &cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "httpd 启动失败: %s", esp_err_to_name(err));
        return err;
    }

    static const httpd_uri_t uris[] = {
        { .uri = "/",           .method = HTTP_GET,  .handler = h_index      },
        { .uri = "/help",       .method = HTTP_GET,  .handler = h_help_html  },
        { .uri = "/api/help",   .method = HTTP_GET,  .handler = h_help_text  },
        { .uri = "/api/status", .method = HTTP_GET,  .handler = h_status     },
        { .uri = "/api/baud",   .method = HTTP_GET,  .handler = h_baud       },
        { .uri = "/api/format", .method = HTTP_GET,  .handler = h_format     },
        { .uri = "/api/pins",   .method = HTTP_GET,  .handler = h_pins       },
        { .uri = "/api/filter", .method = HTTP_GET,  .handler = h_filter     },
        { .uri = "/api/rx",     .method = HTTP_GET,  .handler = h_rx         },
        { .uri = "/api/selfcheck", .method = HTTP_GET, .handler = h_selfcheck },
        { .uri = "/api/frames",    .method = HTTP_GET,  .handler = h_frames     },
        { .uri = "/api/stream", .method = HTTP_GET,  .handler = h_stream     },
        { .uri = "/api/tx",     .method = HTTP_GET,  .handler = h_tx         },
        { .uri = "/api/tx",     .method = HTTP_POST, .handler = h_tx         },
        { .uri = "/api/clear",  .method = HTTP_GET,  .handler = h_clear      },
        { .uri = "/api/wifi",   .method = HTTP_GET,  .handler = h_wifi       },
        { .uri = "/api/restart",.method = HTTP_GET,  .handler = h_restart    },
    };
    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) {
        err = httpd_register_uri_handler(srv, &uris[i]);
        if (err != ESP_OK) ESP_LOGW(TAG, "注册 %s 失败", uris[i].uri);
    }

    ESP_LOGI(TAG, "HTTP :80 就绪，技术文档 /api/help 或 /help");
    return ESP_OK;
}
