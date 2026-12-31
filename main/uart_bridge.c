#include "uart_bridge.h"

#include <string.h>
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "driver/uart.h"
#include "driver/gpio.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "nvs.h"
#include "sdkconfig.h"

static const char *TAG = "uart_bridge";

#define NVS_NS        "s3ser"

#define RING_CAP      65536
#define RX_DRV_BUF    8192
#define TX_DRV_BUF    2048
#define UART_PORT     ((uart_port_t)CONFIG_SERIAL_UART_PORT)

static SemaphoreHandle_t s_lock;
static TaskHandle_t      s_task;
static volatile bool     s_paused;

static uint8_t  s_ring[RING_CAP];
static size_t   s_head;      // 下一个写入位置
static size_t   s_count;     // 有效字节数
static uint64_t s_total;     // 累计接收字节数
static uint64_t s_dropped;
static uint64_t s_tx_total;

static uint32_t          s_baud    = CONFIG_SERIAL_DEFAULT_BAUD;
static uart_word_length_t s_wl     = UART_DATA_8_BITS;
static uart_parity_t      s_parity = UART_PARITY_DISABLE;
static uart_stop_bits_t   s_stop   = UART_STOP_BITS_1;
static int s_tx_pin = CONFIG_SERIAL_TX_GPIO;
static int s_rx_pin = CONFIG_SERIAL_RX_GPIO;

static inline void lock(void)   { xSemaphoreTake(s_lock, portMAX_DELAY); }
static inline void unlock(void) { xSemaphoreGive(s_lock); }

// 波特率/引脚记到 NVS，重启后保持
static void cfg_load(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) return;
    int32_t v = 0;
    if (nvs_get_i32(h, "baud", &v) == ESP_OK && v >= 50 && v <= 4000000) s_baud = (uint32_t)v;
    if (nvs_get_i32(h, "tx", &v) == ESP_OK && v >= 0 && v <= 48) s_tx_pin = (int)v;
    if (nvs_get_i32(h, "rx", &v) == ESP_OK && v >= 0 && v <= 48) s_rx_pin = (int)v;
    nvs_close(h);
}

static void cfg_save(const char *key, int32_t val)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    if (nvs_set_i32(h, key, val) == ESP_OK) nvs_commit(h);
    nvs_close(h);
}

static void ring_push(const uint8_t *data, size_t n)
{
    if (n > RING_CAP) {                       // 单次超长：只保留尾部
        s_dropped += (uint64_t)(n - RING_CAP);
        data += (n - RING_CAP);
        n = RING_CAP;
    }
    for (size_t i = 0; i < n; i++) {
        if (s_count == RING_CAP) {            // 满了就覆盖最旧数据
            s_head = (s_head + 1) % RING_CAP;
            s_count--;
            s_dropped++;
        }
        s_ring[(s_head + s_count) % RING_CAP] = data[i];
        s_count++;
    }
    s_total += n;
}

static esp_err_t uart_install_pins(int tx, int rx)
{
    esp_err_t err = uart_driver_install(UART_PORT, RX_DRV_BUF, TX_DRV_BUF, 0, NULL, 0);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "driver_install 失败: %s", esp_err_to_name(err));
        return err;
    }
    uart_config_t cfg = {
        .baud_rate  = (int)s_baud,
        .data_bits  = s_wl,
        .parity     = s_parity,
        .stop_bits  = s_stop,
        .flow_ctrl  = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    err = uart_param_config(UART_PORT, &cfg);
    if (err != ESP_OK) return err;
    err = uart_set_pin(UART_PORT, tx, rx, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    if (err != ESP_OK) ESP_LOGE(TAG, "set_pin 失败: %s", esp_err_to_name(err));
    return err;
}

static esp_err_t uart_install(void)
{
    return uart_install_pins(s_tx_pin, s_rx_pin);
}

static void rx_task(void *arg)
{
    uint8_t tmp[512];
    int64_t last_log = 0;
    while (1) {
        lock();
        if (s_paused) {
            unlock();
            vTaskDelay(pdMS_TO_TICKS(30));
            continue;
        }
        int n = uart_read_bytes(UART_PORT, tmp, sizeof(tmp), pdMS_TO_TICKS(10));
        if (n > 0) {
            ring_push(tmp, (size_t)n);
            // 串口日志里也能看到收到的原始字节，方便没有 WiFi 时直接排障
            int64_t now = esp_timer_get_time();
            if (now - last_log > 500000) {
                last_log = now;
                char hex[3 * 12 + 1];
                size_t m = (size_t)n > 12 ? 12 : (size_t)n;
                for (size_t i = 0; i < m; i++) sprintf(hex + i * 3, "%02x ", tmp[i]);
                hex[m * 3] = 0;
                ESP_LOGI(TAG, "收到 %d 字节: %s", n, hex);
            }
        }
        unlock();
        if (n == 0) vTaskDelay(1);   // 让出 CPU
    }
}

esp_err_t uart_bridge_init(void)
{
    s_lock = xSemaphoreCreateMutex();
    if (!s_lock) return ESP_ERR_NO_MEM;

    cfg_load();

    esp_err_t err = uart_install();
    if (err != ESP_OK) return err;

    if (xTaskCreate(rx_task, "uart_rx", 4096, NULL, 10, &s_task) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "UART%d 就绪 TX=%d RX=%d %u bps",
             CONFIG_SERIAL_UART_PORT, s_tx_pin, s_rx_pin, (unsigned)s_baud);
    return ESP_OK;
}

esp_err_t uart_bridge_set_baud(uint32_t baud)
{
    if (baud < 50 || baud > 4000000) return ESP_ERR_INVALID_ARG;
    lock();
    esp_err_t err = uart_set_baudrate(UART_PORT, baud);
    if (err == ESP_OK) s_baud = baud;
    unlock();
    if (err == ESP_OK) {
        cfg_save("baud", (int32_t)baud);
        ESP_LOGI(TAG, "波特率 -> %u", (unsigned)baud);
    }
    return err;
}

uint32_t uart_bridge_get_baud(void)
{
    lock();
    uint32_t b = s_baud;
    unlock();
    return b;
}

esp_err_t uart_bridge_set_format(uint8_t data_bits, char parity, uint8_t stop_bits)
{
    uart_word_length_t wl;
    uart_parity_t par;
    uart_stop_bits_t sb;

    switch (data_bits) {
    case 5: wl = UART_DATA_5_BITS; break;
    case 6: wl = UART_DATA_6_BITS; break;
    case 7: wl = UART_DATA_7_BITS; break;
    case 8: wl = UART_DATA_8_BITS; break;
    default: return ESP_ERR_INVALID_ARG;
    }
    switch (parity) {
    case 'N': case 'n': par = UART_PARITY_DISABLE; break;
    case 'E': case 'e': par = UART_PARITY_EVEN;   break;
    case 'O': case 'o': par = UART_PARITY_ODD;    break;
    default: return ESP_ERR_INVALID_ARG;
    }
    switch (stop_bits) {
    case 1: sb = UART_STOP_BITS_1; break;
    case 2: sb = UART_STOP_BITS_2; break;
    default: return ESP_ERR_INVALID_ARG;
    }

    lock();
    esp_err_t err = uart_set_word_length(UART_PORT, wl);
    if (err == ESP_OK) err = uart_set_parity(UART_PORT, par);
    if (err == ESP_OK) err = uart_set_stop_bits(UART_PORT, sb);
    if (err == ESP_OK) {
        s_wl = wl; s_parity = par; s_stop = sb;
    }
    unlock();
    return err;
}

void uart_bridge_get_format(uint8_t *data_bits, char *parity, uint8_t *stop_bits)
{
    lock();
    if (data_bits) *data_bits = (uint8_t)(5 + (int)s_wl);
    if (stop_bits) {
        switch (s_stop) {
        case UART_STOP_BITS_2:   *stop_bits = 2; break;
        default:                 *stop_bits = 1; break;
        }
    }
    if (parity) {
        switch (s_parity) {
        case UART_PARITY_EVEN: *parity = 'E'; break;
        case UART_PARITY_ODD:  *parity = 'O'; break;
        default:               *parity = 'N'; break;
        }
    }
    unlock();
}

esp_err_t uart_bridge_set_pins(int tx_gpio, int rx_gpio)
{
    if (tx_gpio < 0 || tx_gpio > 48 || rx_gpio < 0 || rx_gpio > 48) return ESP_ERR_INVALID_ARG;
    if (tx_gpio == rx_gpio) return ESP_ERR_INVALID_ARG;
    if (tx_gpio == 19 || tx_gpio == 20 || rx_gpio == 19 || rx_gpio == 20) return ESP_ERR_INVALID_ARG; // USB

    lock();
    s_paused = true;               // 让接收任务停在锁外
    vTaskDelay(1);                 // 给它一个时间片退出去
    uart_driver_delete(UART_PORT);
    s_tx_pin = tx_gpio;
    s_rx_pin = rx_gpio;
    esp_err_t err = uart_install();
    s_paused = false;
    unlock();
    if (err == ESP_OK) {
        cfg_save("tx", tx_gpio);
        cfg_save("rx", rx_gpio);
        ESP_LOGI(TAG, "引脚 -> TX=%d RX=%d", tx_gpio, rx_gpio);
    }
    return err;
}

void uart_bridge_get_pins(int *tx_gpio, int *rx_gpio)
{
    lock();
    if (tx_gpio) *tx_gpio = s_tx_pin;
    if (rx_gpio) *rx_gpio = s_rx_pin;
    unlock();
}

esp_err_t uart_bridge_write(const uint8_t *data, size_t len)
{
    if (!data || len == 0) return ESP_OK;
    lock();
    int n = uart_write_bytes(UART_PORT, (const char *)data, len);
    if (n > 0) s_tx_total += (uint64_t)n;
    unlock();
    return (n == (int)len) ? ESP_OK : ESP_FAIL;
}

size_t uart_bridge_read_since(uint64_t since, uint8_t *out, size_t max,
                              uint64_t *next_seq, uint64_t *lost)
{
    lock();
    if (since > s_total) since = s_total;

    uint64_t oldest = s_total - (uint64_t)s_count;
    uint64_t l = 0;
    if (since < oldest) {
        l = oldest - since;
        since = oldest;
    }
    size_t avail = (size_t)(s_total - since);
    size_t n = avail < max ? avail : max;

    size_t base   = (s_head + RING_CAP - s_count) % RING_CAP;
    size_t start  = (size_t)(since - oldest);
    for (size_t i = 0; i < n; i++) {
        out[i] = s_ring[(base + start + i) % RING_CAP];
    }
    if (next_seq) *next_seq = since + (uint64_t)n;
    if (lost)     *lost = l;
    unlock();
    return n;
}

esp_err_t uart_bridge_wire_probe(int *rx_when_tx_high, int *rx_when_tx_low,
                                 int *rx_pullup, int *rx_pulldown)
{
    int hi = -1, lo = -1, pu = -1, pd = -1;

    lock();
    s_paused = true;                 // 持锁即可保证 rx_task 不在读
    uart_driver_delete(UART_PORT);

    gpio_reset_pin((gpio_num_t)s_tx_pin);
    gpio_set_direction((gpio_num_t)s_tx_pin, GPIO_MODE_OUTPUT);
    gpio_reset_pin((gpio_num_t)s_rx_pin);
    gpio_set_direction((gpio_num_t)s_rx_pin, GPIO_MODE_INPUT);
    gpio_set_pull_mode((gpio_num_t)s_rx_pin, GPIO_FLOATING);

    gpio_set_level((gpio_num_t)s_tx_pin, 1);          // TX 输出高
    vTaskDelay(pdMS_TO_TICKS(3));
    hi = gpio_get_level((gpio_num_t)s_rx_pin);

    gpio_set_level((gpio_num_t)s_tx_pin, 0);          // TX 输出低
    vTaskDelay(pdMS_TO_TICKS(3));
    lo = gpio_get_level((gpio_num_t)s_rx_pin);

    gpio_set_direction((gpio_num_t)s_tx_pin, GPIO_MODE_INPUT);   // TX 变高阻，只测 RX 自身
    gpio_set_pull_mode((gpio_num_t)s_rx_pin, GPIO_PULLUP_ONLY);
    vTaskDelay(pdMS_TO_TICKS(3));
    pu = gpio_get_level((gpio_num_t)s_rx_pin);
    gpio_set_pull_mode((gpio_num_t)s_rx_pin, GPIO_PULLDOWN_ONLY);
    vTaskDelay(pdMS_TO_TICKS(3));
    pd = gpio_get_level((gpio_num_t)s_rx_pin);
    gpio_set_pull_mode((gpio_num_t)s_rx_pin, GPIO_FLOATING);

    esp_err_t err = uart_install();   // 恢复 UART 引脚
    s_paused = false;
    unlock();

    if (rx_when_tx_high) *rx_when_tx_high = hi;
    if (rx_when_tx_low)  *rx_when_tx_low  = lo;
    if (rx_pullup)       *rx_pullup       = pu;
    if (rx_pulldown)     *rx_pulldown     = pd;

    ESP_LOGW(TAG, "硬件探测 TX%d/RX%d: TX高→RX=%d TX低→RX=%d 上拉=%d 下拉=%d",
             s_tx_pin, s_rx_pin, hi, lo, pu, pd);
    return err;
}

size_t uart_bridge_pad_loopback(const uint8_t *payload, size_t len,
                                uint8_t *out, size_t max)
{
    size_t got = 0;
    if (!payload || len == 0 || !out || max == 0) return 0;

    lock();
    s_paused = true;
    uart_driver_delete(UART_PORT);

    // TX、RX 用同一个引脚：GPIO 矩阵内部回环，验证 UART 驱动本身
    esp_err_t err = uart_install_pins(s_tx_pin, s_tx_pin);
    if (err == ESP_OK) {
        uart_flush_input(UART_PORT);
        uart_write_bytes(UART_PORT, (const char *)payload, len);
        vTaskDelay(pdMS_TO_TICKS(30));
        int n = uart_read_bytes(UART_PORT, out, max, pdMS_TO_TICKS(200));
        if (n > 0) got = (size_t)n;
        uart_driver_delete(UART_PORT);
    }

    uart_install();                  // 恢复成正常的两脚
    s_paused = false;
    unlock();
    ESP_LOGW(TAG, "片内回环: 发 %u 字节，回 %u 字节", (unsigned)len, (unsigned)got);
    return got;
}

uint64_t uart_bridge_seq(void)
{
    lock();
    uint64_t v = s_total;
    unlock();
    return v;
}

uint64_t uart_bridge_tx_bytes(void)
{
    lock();
    uint64_t v = s_tx_total;
    unlock();
    return v;
}

uint64_t uart_bridge_dropped(void)
{
    lock();
    uint64_t v = s_dropped;
    unlock();
    return v;
}

size_t uart_bridge_buffered(void)
{
    lock();
    size_t v = s_count;
    unlock();
    return v;
}

void uart_bridge_clear(void)
{
    lock();
    s_head = 0;
    s_count = 0;
    s_total = 0;
    s_dropped = 0;
    unlock();
}
