#include "filter.h"

#include <string.h>
#include <ctype.h>
#include "nvs.h"
#include "esp_log.h"

static const char *TAG = "filter";

#define NVS_NS   "s3ser"
#define NVS_KEY  "flt"
#define LINE_BUF 512

typedef struct {
    uint8_t ver;
    uint8_t enabled;
    uint8_t exclude;
    uint8_t count;
    char    rules[FILTER_MAX_RULES][FILTER_RULE_LEN];
} flt_blob_t;

static flt_blob_t s_flt;            // 当前生效配置
static uint8_t    s_line[LINE_BUF];
static size_t     s_line_len;

static void save(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    s_flt.ver = 1;
    if (nvs_set_blob(h, NVS_KEY, &s_flt, sizeof(s_flt)) == ESP_OK) nvs_commit(h);
    nvs_close(h);
}

void filter_init(void)
{
    memset(&s_flt, 0, sizeof(s_flt));
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        size_t len = sizeof(s_flt);
        if (nvs_get_blob(h, NVS_KEY, &s_flt, &len) != ESP_OK || s_flt.ver != 1) {
            memset(&s_flt, 0, sizeof(s_flt));
        }
        if (s_flt.count > FILTER_MAX_RULES) s_flt.count = FILTER_MAX_RULES;
        nvs_close(h);
    }
    ESP_LOGI(TAG, "过滤规则 %d 条，%s，模式=%s", s_flt.count,
             s_flt.enabled ? "启用" : "关闭",
             s_flt.exclude ? "屏蔽匹配" : "只留匹配");
}

bool filter_enabled(void) { return s_flt.enabled != 0; }

void filter_set_enabled(bool on)
{
    s_flt.enabled = on ? 1 : 0;
    s_line_len = 0;
    save();
}

bool filter_exclude_mode(void) { return s_flt.exclude != 0; }

void filter_set_exclude_mode(bool exclude)
{
    s_flt.exclude = exclude ? 1 : 0;
    save();
}

int filter_count(void) { return s_flt.count; }

const char *filter_rule(int idx)
{
    if (idx < 0 || idx >= s_flt.count) return "";
    return s_flt.rules[idx];
}

esp_err_t filter_add(const char *rule)
{
    if (!rule || !rule[0] || strlen(rule) >= FILTER_RULE_LEN) return ESP_ERR_INVALID_ARG;
    if (s_flt.count >= FILTER_MAX_RULES) return ESP_ERR_NO_MEM;
    strncpy(s_flt.rules[s_flt.count], rule, FILTER_RULE_LEN - 1);
    s_flt.rules[s_flt.count][FILTER_RULE_LEN - 1] = 0;
    s_flt.count++;
    save();
    return ESP_OK;
}

esp_err_t filter_del(int idx)
{
    if (idx < 0 || idx >= s_flt.count) return ESP_ERR_INVALID_ARG;
    for (int i = idx; i + 1 < s_flt.count; i++) {
        memcpy(s_flt.rules[i], s_flt.rules[i + 1], FILTER_RULE_LEN);
    }
    s_flt.count--;
    memset(s_flt.rules[s_flt.count], 0, FILTER_RULE_LEN);
    save();
    return ESP_OK;
}

void filter_clear(void)
{
    memset(&s_flt, 0, sizeof(s_flt));
    s_flt.ver = 1;
    s_flt.exclude = 1;      // 清空后默认"屏蔽匹配"，配合空规则表即全放行
    s_flt.enabled = 1;
    s_line_len = 0;
    save();
}

// 忽略大小写的子串查找
static bool contains_ci(const char *hay, size_t hlen, const char *needle)
{
    size_t nlen = strlen(needle);
    if (nlen == 0 || nlen > hlen) return false;
    for (size_t i = 0; i + nlen <= hlen; i++) {
        size_t j = 0;
        while (j < nlen && tolower((unsigned char)hay[i + j]) == tolower((unsigned char)needle[j])) j++;
        if (j == nlen) return true;
    }
    return false;
}

static bool line_pass(const uint8_t *line, size_t len)
{
    if (s_flt.count == 0) return true;       // 没规则 = 全放行

    size_t n = 0;
    while (n < len && line[n] != 0) n++;     // 遇到 NUL 只比到那
    bool match = false;
    for (int i = 0; i < s_flt.count && !match; i++) {
        if (contains_ci((const char *)line, n, s_flt.rules[i])) match = true;
    }
    return s_flt.exclude ? !match : match;
}

size_t filter_apply(const uint8_t *in, size_t n, uint8_t *out, size_t outmax)
{
    size_t o = 0;
    for (size_t i = 0; i < n; i++) {
        uint8_t c = in[i];
        if (s_line_len < LINE_BUF) s_line[s_line_len++] = c;

        bool complete = (c == '\n') || (s_line_len >= LINE_BUF);
        if (!complete) continue;

        if (line_pass(s_line, s_line_len)) {
            size_t l = s_line_len;
            bool need_nl = (s_line[l - 1] != '\n');
            if (o + l + (need_nl ? 1 : 0) <= outmax) {
                memcpy(out + o, s_line, l);
                o += l;
                if (need_nl) out[o++] = '\n';
            }
        }
        s_line_len = 0;
    }
    return o;
}

size_t filter_flush(uint8_t *out, size_t outmax)
{
    if (s_line_len == 0) return 0;
    size_t o = 0;
    if (line_pass(s_line, s_line_len) && s_line_len + 1 <= outmax) {
        memcpy(out, s_line, s_line_len);
        o = s_line_len;
        out[o++] = '\n';
    }
    s_line_len = 0;
    return o;
}

size_t filter_pending(void) { return s_line_len; }
