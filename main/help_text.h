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
GET /api/rx?max=200
  不带 since 时只返回"从现在开始的新数据"（串口监视器的正常语义）
  返回 {"ok":true,"seq":1644,"next":1644+len,"len":N,"lost":0,"pending":0,"text":"...","hex":"..."}
  seq 是本次起点，next 是下一次该带的 since；pending 是缓冲里还剩多少没读
  lost>0 说明缓冲溢出丢了这么多字节（缓冲 64 KB）

GET /api/rx?since=0&max=4096
  since=0 显式指定时从缓冲最老的一字节开始回放（看历史用这个）

  fmt=raw   返回裸二进制，响应头带 X-Seq-Next / X-Len / X-Lost
  fmt=hex   返回 JSON，hex 里是十六进制
  nf=1      本次绕过过滤规则（看原始数据）
  flush=1   把还没遇到换行的残行也吐出来

GET /api/stream[&since=0][&fmt=hex]
  chunked 持续推流，等价于 tail -f：curl -N "http://s3serial.local/api/stream"
  不带 since 时只推新数据
  空闲 500 ms 会把残行（比如没有换行的提示符）刷出来
  单次连接最长 600 秒，断开重连即可

GET /api/selfcheck
  硬件自检，接线排不通时先跑这个：
  把 TX 脚当普通 GPIO 拉高 / 拉低，读 RX 脚电平，判断两脚之间到底有没有导线；
  再给 RX 加上拉 / 下拉，判断它是悬空还是被外部钳住。
  跑完会自动恢复 UART 引脚。
  返回 {"wire_ok":true,"rx_when_tx_high":1,"rx_when_tx_low":0,
        "rx_pullup":1,"rx_pulldown":0,"verdict":"线通 ..."}

  判定速查：
    rx_when_tx_high=1 且 rx_when_tx_low=0   → 两脚之间线是通的
    两者都 0                                → RX 被拉低（接错到 GND / 目标板没上电）
    两者都 1                                → RX 被拉高（接到 3V3/5V）

四、按帧解析（AA 55 帧头 + CRC16 定界，自动忽略心跳）
----------------------------------------
帧格式 AA 55 | 01 | CMD | SEQ | 载荷... | CRC16(小端)
CRC16 = CCITT-FALSE(poly 0x1021, init 0xFFFF)，覆盖 CMD 起到载荷结尾

GET /api/frames               只给上次解析之后的增量帧
GET /api/frames?since=0       从头回放缓冲里的帧
GET /api/frames?hb=0          不给心跳帧（CMD=70），只看其它帧
GET /api/frames?max=8192      单次取多少字节日志

返回
  {"ok":true,"from":1644,"next":1700,"pending":0,
   "stat":{"frames":120,"hb":118,"other":2,"gap":0,"crc_err":0,"junk":0,"lost":0},
   "frames":[{"cmd":"70","seq":32,"len":14,"hb":true,"hex":"aa 55 01 70 ..."}]}

  stat 说明：
    frames   累计有效帧
    hb/other 心跳帧 / 其它帧数量
    gap      心跳序号跳号次数（丢帧或线路问题）
    crc_err  帧头对但 CRC 不过的次数（线路干扰）
    junk     无法识别的字节数（别的设备/速率混进来）
    lost     环形缓冲溢出丢掉的字节数

  心跳载荷发生变化时会打日志：心跳载荷变化: 04 02 00 00 27 01

五、过滤（只抓你要的值 / 屏蔽噪音，规则存 NVS）
----------------------------------------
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

六、发数据
----------
GET  /api/tx?text=help%0A          文本（%0A 换行，%2B 是 +）
GET  /api/tx?hex=1b5b41            十六进制
POST /api/tx                       裸 body 直接透传：printf 'ls\n' | curl -X POST --data-binary @- ...

七、其他
--------
GET /api/clear        清空接收缓冲并把序号归零
GET /api/wifi         查看当前 STA/AP
GET /api/wifi?ssid=CMCC-E5FR&pass=密码    改 WiFi 并存 NVS，立即重连
GET /api/restart      软重启
GET /api/help         本文档（纯文本）
GET /help             本文档（网页版）

八、写进 NVS、不会再丢的东西
--------------------------
  波特率、数据位/校验/停止位、TX/RX 引脚、过滤规则与开关、WiFi 账号密码
  （接收缓冲是内存环形区，重启清空，这是正常的）

九、排错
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
