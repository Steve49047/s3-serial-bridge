#!/usr/bin/env python3
# hb.py —— 车辆串口帧解析：忽略心跳帧，只打印非心跳帧
# 用法:
#   curl -s -N "http://192.168.1.11/api/stream?fmt=raw" | python3 hb.py
#   curl -s -N "http://192.168.1.11/api/stream?fmt=raw" | python3 hb.py --all      # 连心跳一起打
#   curl -s -N "http://192.168.1.11/api/stream?fmt=raw" | python3 hb.py --hb-every 50
#
# 帧格式（已用实际数据验证）:
#   AA 55 | 01 | CMD | SEQ | PAYLOAD... | CRC16(小端)
#   CRC16 = CCITT-FALSE(poly 0x1021, init 0xFFFF)，覆盖 CMD 起至 PAYLOAD 末的所有字节
#   已知: CMD=0x70 心跳(14字节) / 0x81(15字节) / 0x90(9字节)
#   帧长不固定，靠 CRC 自校验定位边界

import sys
import time

HB_CMD = 0x70          # 心跳命令字
MAX_LEN = 64           # 单帧最大长度（扫描上限）
CRC_POLY = 0x1021
CRC_INIT = 0xFFFF


def crc16(data: bytes) -> int:
    c = CRC_INIT
    for b in data:
        c ^= b << 8
        for _ in range(8):
            c = ((c << 1) ^ CRC_POLY) & 0xFFFF if c & 0x8000 else (c << 1) & 0xFFFF
    return c


def frame_len(buf: bytearray, i: int):
    """从 i 开始扫描，返回 CRC 对得上的帧长；数据不够返回 None"""
    for L in range(6, MAX_LEN + 1):
        if i + L > len(buf):
            return None
        payload = bytes(buf[i + 2:i + L - 2])
        tail = int.from_bytes(bytes(buf[i + L - 2:i + L]), 'little')
        if crc16(payload) == tail:
            return L
    return None


def show(f: bytes, tag: str):
    cmd = f[3]
    seq = f[4] if len(f) > 4 else 0
    body = f[5:-2]
    txt = ''.join(chr(b) if 32 <= b < 127 else '.' for b in body)
    print(f"[{tag}] cmd={cmd:02x} seq={seq:02x} len={len(f)}  {f.hex(' ')}  |{txt}|", flush=True)


def main():
    args = sys.argv[1:]
    show_all = '--all' in args
    hb_every = 0
    if '--hb-every' in args:
        try:
            hb_every = int(args[args.index('--hb-every') + 1])
        except (IndexError, ValueError):
            hb_every = 50

    buf = bytearray()
    n_hb = n_other = n_bad = 0
    t_start = t_report = time.time()
    stdin = sys.stdin.buffer

    while True:
        chunk = stdin.read(4096)
        if not chunk:
            break
        buf += chunk
        while True:
            i = buf.find(b'\xaa\x55')          # 找帧头
            if i < 0:
                if len(buf) > 1:
                    del buf[:-1]
                break
            if i:
                del buf[:i]
            L = frame_len(buf, 0)              # 靠 CRC 定帧长
            if L is None:
                n_bad += 1
                if len(buf) > MAX_LEN:
                    del buf[:1]
                break
            f = bytes(buf[:L])
            if f[3] == HB_CMD:
                n_hb += 1
                if show_all:
                    show(f, "心跳")
                elif hb_every and n_hb % hb_every == 0:
                    print(f"...心跳 {n_hb} 帧（seq={f[4]:02x}），已运行 {time.time()-t_start:.0f}s",
                          flush=True)
            else:
                n_other += 1
                show(f, "非心跳")
            del buf[:L]

        if time.time() - t_report > 30:
            t_report = time.time()
            print(f"--- 统计: 心跳 {n_hb} 帧, 非心跳 {n_other} 帧, 未识别 {n_bad} 次, "
                  f"运行 {time.time()-t_start:.0f}s ---", flush=True)

    print(f"结束: 心跳 {n_hb} 帧，非心跳 {n_other} 帧，未识别 {n_bad} 次", flush=True)


if __name__ == '__main__':
    try:
        main()
    except KeyboardInterrupt:
        pass
