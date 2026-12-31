# ESP32-S3 串口桥（curl 可控）

把 ESP32-S3 做成一个"网络串口"：上电自动连 WiFi，然后用 `curl` 就能读串口输出、改波特率、改数据位/校验/停止位、发数据，也可以在浏览器里打开一个图形串口窗口。

> 说明：ESP32 才有 S3 这一档（STM32 没有 S3 系列），所以这里给的是 **ESP32-S3 / ESP-IDF v5** 固件。芯片是 ESP32-S3 才能烧，ESP32 普通版要重新 `set-target esp32`。

## 一、硬件接线

| ESP32-S3 | 目标板 |
|---|---|
| GPIO17（TX） | 目标 RX |
| GPIO18（RX） | 目标 TX |
| GND | GND |

- 电平 3.3V，别接 5V 目标；目标若是 5V 逻辑要加电平转换。
- 不给目标供电（S3 的 3.3V 带不动），目标自己上电。
- TX/RX 引脚可运行时改：`curl "http://IP/api/pins?tx=4&rx=5"`（会存 NVS，重启保留）。

## 二、上电后的网络

- **mDNS**：不管路由器分到哪个 IP，都能用 `http://s3serial.local/` 访问（同网段的 PC/Mac/iOS 直接可用；Android/Termux 对 .local 支持差，改用 IP）。

- **STA**：默认自动连 `CMCC-E5FR` / `zct79sb2`（可在 `menuconfig → S3 串口桥配置` 改，或 `curl "/api/wifi?ssid=..&pass=.."`）。连上后浏览器/终端访问 `http://<路由器分给它的IP>/`。
- **AP 兜底**：无论 STA 是否连上，都会开一个热点 `S3Serial-XXXX`，密码 `12345678`，网关 `192.168.4.1`。忘密码/换网时连这个热点，`curl http://192.168.4.1/api/status` 就能进去配置。

IP 在串口日志（115200，UART0）里会打印：`已连上 CMSS-E5FR，IP 192.168.x.x`。

## 三、烧录

```bash
# 一键（单个合并文件，整片从 0x0 烧）
esptool.py --chip esp32s3 -p /dev/ttyACM0 -b 460800 write_flash 0x0 s3-serial-bridge-merged.bin

# 或者分别烧
esptool.py --chip esp32s3 -p /dev/ttyACM0 -b 460800 write_flash \
  0x0     bootloader.bin \
  0x8000  partition-table.bin \
  0x10000 s3-serial-bridge.bin
```

## 四、看技术文档

设备自带文档，不用翻这个文件：

```bash
curl http://s3serial.local/api/help     # 纯文本
# 或者浏览器打开 http://s3serial.local/help
```

## 五、curl 手册

把 `IP` 换成实际地址（AP 模式就是 192.168.4.1）。

```bash
# 看整体状态：WiFi、IP、波特率、格式、引脚、收发字节数、剩余内存
curl http://IP/api/status

# 看/改波特率
curl "http://IP/api/baud"                    # {"ok":true,"baud":115200}
curl "http://IP/api/baud?value=9600"

# 数据位 / 校验 / 停止位
curl "http://IP/api/format?data=8&parity=N&stop=1"

# 读串口数据（从 since 序号往后取，max 最多 32768 字节）
curl "http://IP/api/rx?since=0&max=4096"          # JSON：text + hex 两份
curl "http://IP/api/rx?since=0&fmt=raw" -o dump.bin   # 裸二进制，响应头带 X-Seq-Next
curl "http://IP/api/rx?since=0&fmt=hex"

# 持续看（相当于 tail -f），Ctrl-C 退出
curl -N "http://IP/api/stream"
curl -N "http://IP/api/stream?fmt=hex&since=0"

# 发数据
curl "http://IP/api/tx?text=help%0A"          # %0A 换行
curl "http://IP/api/tx?hex=1b5b41"            # ESC [ A
printf 'ls -l\n' | curl -X POST --data-binary @- "http://IP/api/tx"

# 过滤：只留含 ERROR 的行（过滤按行、大小写不敏感，规则存 NVS）
curl "http://IP/api/filter?mode=include&on=1&add=ERROR"
curl "http://IP/api/filter?add=TIMEOUT"      # 再加一条
curl "http://IP/api/filter"                  # 看当前规则
curl -N "http://IP/api/stream"               # 之后推流就只有命中的行

# 过滤：屏蔽噪音
curl "http://IP/api/filter?on=1&mode=exclude&add=DEBUG"
curl "http://IP/api/filter?add=heartbeat&add=AT%2BCSQ"
curl "http://IP/api/filter?del=0"            # 删第 0 条
curl "http://IP/api/filter?on=0"             # 临时关掉

# 绕过过滤看原始数据
curl "http://IP/api/rx?since=0&nf=1"

# 清空缓冲（序号归零，之后 since=0 重新开始）
curl "http://IP/api/clear"

# 改 WiFi 并保存（立即重连）
curl "http://IP/api/wifi?ssid=CMCC-E5FR&pass=zct79sb2"

# 改串口引脚（保存）
curl "http://IP/api/pins?tx=17&rx=18"

# 重启
curl "http://IP/api/restart"
```

### 用 curl 边读边存的壳脚本

```bash
IP=192.168.1.50
seq=0
while :; do
  out=$(curl -s "http://$IP/api/rx?since=$seq&max=8192")
  seq=$(echo "$out" | sed -n 's/.*"next":\([0-9]*\).*/\1/p')
  echo "$out" | sed -n 's/.*"text":"\(.*\)","hex".*/\1/p'
  sleep 0.2
done
```

更省事：`curl -N "http://IP/api/stream" | tee uart.log`。

## 五、接口一览

| 方法 | 路径 | 参数 | 作用 |
|---|---|---|---|
| GET | `/` | - | 图形串口窗口 |
| GET | `/api/status` | - | 全部状态 JSON |
| GET | `/api/baud` | `value`（可选） | 查/设波特率，50~4000000 |
| GET | `/api/format` | `data=5..8 & parity=N\|E\|O & stop=1\|2` | 查/设帧格式 |
| GET | `/api/pins` | `tx`,`rx` | 查/设 GPIO（运行时重装 UART） |
| GET | `/api/rx` | `since`,`max`,`fmt=json\|raw\|hex` | 取增量数据 |
| GET | `/api/stream` | `since`,`fmt` | 持续推流（chunked） |
| GET/POST | `/api/tx` | `text` / `hex` / POST body | 发数据 |
| GET | `/api/clear` | - | 清缓冲 |
| GET | `/api/wifi` | `ssid`,`pass` | 查/设 WiFi |
| GET | `/api/restart` | - | 软重启 |
| GET | `/api/filter` | `on`,`mode`,`add`,`del`,`clear` | 行过滤规则（存 NVS） |
| GET | `/api/help` | - | 技术文档（纯文本） |
| GET | `/help` | - | 技术文档（网页） |

## 六、几个设计点

- **序号而不是偏移**：`/api/rx` 用累计字节序号 `since`，即使缓冲溢出也不丢同步；溢出会通过 `lost` / `X-Lost` 告诉你丢了多少。
- **环形缓冲 64 KB**：满了覆盖最旧数据，不会阻塞串口接收。
- **波特率/引脚存 NVS**：重启后保持上次的值，默认 115200、GPIO17/18。
- **AP 常开**：STA 掉线也有入口，适合调试远端设备。
- **mDNS**：`s3serial.local` 固定域名，路由器换 IP 也不影响。
- **过滤在服务端做**：只把命中的行发出去，省流量也省你 sed/grep；规则、波特率、引脚、WiFi 全部存 NVS，掉电不丢。
- **行过滤会等换行**：没有换行的残行在 stream 模式下空闲 500 ms 自动吐出；一次性读取加 `flush=1`。

## 七、自己编译

```bash
. ~/esp/esp-idf/export.sh      # 或你自己的 IDF 路径
idf.py set-target esp32s3
idf.py menuconfig              # 改 WiFi 默认值 / 引脚 / 波特率
idf.py build flash monitor
```

## 八、常见坑

- **UART0 别选**：UART0 是日志控制台，占用会导致日志刷到目标板。
- **GPIO19/20 是 USB**，`/api/pins` 已拒绝。
- 目标板只发不响应 → 先确认 TX/RX 是否接反（交叉接）。
- 波特率不对时读到的是乱码，先 `/api/baud?value=9600` 逐个试。
- 目标 5V 逻辑、或差分/RS485 → 需要外接收发器。
- 过滤后没数据：`mode=include` 时确认关键字真的出现在输出里；规则里的空格用 `%20` 或 `+`。
- `s3serial.local` 解析不了：Android/Termux 的 mDNS 支持不完整，用 IP；PC 上试试 `ping s3serial.local`。
