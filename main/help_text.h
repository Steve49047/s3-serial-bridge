#pragma once

// /api/help 的技术文档正文（纯文本）
static const char HELP_TEXT[] =
R"rawliteral(ESP32-S3 串口桥 —— 接口技术文档
=========================================

访问方式
--------
  http://s3serial.local/            浏览器图形串口窗口（mDNS 域名，IP 变了也不用改）
  http://s3serial.local/api/...     curl 接口
  http://192.168.4.1/               兜底热点模式（AP：S3Serial-XXXX / 密码 12345678）

一、状态
--------
GET /api/status
  {
    "wifi": {"connected":true,"ip":"192.168.1.50","ssid":"CMCC-E5FR","ap":"S3Serial-3F21"},
    "uart": {"port":1,"baud":115200,"data":8,"parity":"N","stop":1,"tx":17,"rx":18},
    "rx_total":12345,"tx_total":6,"buffered":0,"dropped":0,
    "filter":{"enabled":false,"mode":"exclude","rules":0},
    "mdns":"s3serial.local","uptime_s":120,"heap_free":150000
  }

二、串口参数（改完写进 NVS，掉电/重启不丢）
----------------------------------------
GET /api/baud                 查看波特率
GET /api/baud?value=9600      设置波特率（50..4000000）
GET /api/format               查看帧格式
GET /api/format?data=8&parity=N&stop=1   设置帧格式
GET /api/pins                 查看 TX/RX 引脚
GET /api/pins?tx=17&rx=18     运行时改引脚（会重装 UART，存 NVS）

三、读数据（序号式增量读取，不会重复也不会丢同步）
----------------------------------------
GET /api/rx?since=0&max=4096
  返回 {"ok":true,"seq":0,"next":4096,"len":4096,"lost":0,"text":"...","hex":"..."}
  since 是上次返回的 next；lost>0 说明缓冲溢出丢了这么多字节（缓冲 64 KB）

  fmt=raw   返回裸二进制，响应头带 X-Seq-Next / X-Len / X-Lost
  fmt=hex   返回 JSON，text 里是十六进制
  nf=1      本次绕过过滤规则（看原始数据）
  flush=1   把还没遇到换行的残行也吐出来

GET /api/stream[?since=0][&fmt=hex]
  chunked 持续推流，等价于 tail -f：curl -N "http://s3serial.local/api/stream"
  空闲 500 ms 会把残行（比如没有换行的提示符）刷出来
  单次连接最长 600 秒，断开重连即可

四、过滤（只抓你要的值 / 屏蔽噪音，规则存 NVS）
----------------------------------------
过滤按“行”生效（\n 分隔），大小写不敏感，最多 8 条规则，每条 <= 31 字符。

GET /api/filter
  {"ok":true,"enabled":true,"mode":"exclude","rules":["DEBUG","heartbeat"]}

  on=1|0                 启用 / 关闭过滤
  mode=include|exclude   include=只显示命中规则的行；exclude=屏蔽命中规则的行
  add=关键字             追加一条规则（URL 编码，空格用 + 或 %20）
  del=序号               删掉第 N 条（从 0 开始，见 GET 返回的数组下标）
  clear=1                清空全部规则

常见用法：
  # 只看含 ERROR 的行
  curl "http://s3serial.local/api/filter?mode=include&on=1&add=ERROR"
  curl -N "http://s3serial.local/api/stream"

  # 屏蔽一堆噪音
  curl "http://s3serial.local/api/filter?on=1&mode=exclude&add=DEBUG"
  curl "http://s3serial.local/api/filter?add=heartbeat"
  curl "http://s3serial.local/api/filter?add=AT%2BCSQ"
  curl -N "http://s3serial.local/api/stream"

  # 临时看原始数据（不影响已存规则）
  curl "http://s3serial.local/api/rx?since=0&nf=1"

五、发数据
----------
GET  /api/tx?text=help%0A          文本（%0A 换行，%2B 是 +）
GET  /api/tx?hex=1b5b41            十六进制
POST /api/tx                       裸 body 直接透传：printf 'ls\n' | curl -X POST --data-binary @- ...

六、其他
--------
GET /api/clear        清空接收缓冲并把序号归零
GET /api/wifi         查看当前 STA/AP
GET /api/wifi?ssid=CMCC-E5FR&pass=密码    改 WiFi 并存 NVS，立即重连
GET /api/restart      软重启
GET /api/help         本文档（纯文本）
GET /help             本文档（网页版）

七、写进 NVS、不会再丢的东西
--------------------------
  波特率、数据位/校验/停止位、TX/RX 引脚、过滤规则与开关、WiFi 账号密码
  （接收缓冲是内存环形区，重启清空，这是正常的）

八、排错
--------
  连不上：先连热点 S3Serial-XXXX（192.168.4.1）确认设备活着
  扫描找 IP：
    for ip in $(seq 1 254); do (curl -s -m 1 "http://192.168.1.$ip/api/status" \
      | grep -q '"ok":true' && echo "FOUND 192.168.1.$ip") & done; wait
  收到乱码：波特率不对，curl "/api/baud?value=9600" 逐个试
  一直是 0 字节：TX/RX 接反了（S3 的 TX 接目标 RX），或者目标没发数据
  只有半行没有换行：用 /api/stream（会自动 flush）或加 flush=1
  过滤后啥都没有：确认 mode=include 时关键字真的在输出里；规则含空格要 URL 编码
  域名解析不了：Android/Termux 对 .local 支持差，改用 IP 或装 avahi/用 PC 访问
)rawliteral";
