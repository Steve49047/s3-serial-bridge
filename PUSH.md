# 用你的 GitHub 编译（Termux 全套命令）

工程已经带好 GitHub Actions：**推上去就自动编译**，不用在手机上装 ESP-IDF（那玩意儿在 Termux 里基本装不动）。

## 0. 一次性依赖

```bash
pkg update -y && pkg install -y git gh tar curl
gh auth login          # 选 GitHub.com → HTTPS → 浏览器/Token 登录；勾选 repo + workflow 权限
```

## 1. 一键拉工程

```bash
mkdir -p ~/s3-serial-bridge && cd ~/s3-serial-bridge
curl -L -o p.tar.gz "<我给你的下载链接>"
tar xzf p.tar.gz --strip-components=1
ls        # 应看到 CMakeLists.txt main partitions.csv sdkconfig.defaults .github
```

## 2. 建仓库 + 推送（第一次）

```bash
git init -b main
git add -A
git commit -m "feat: esp32s3 wifi serial bridge"
gh repo create s3-serial-bridge --public --source=. --remote=origin --push
```

如果仓库已经存在，改用：

```bash
git remote add origin https://github.com/<你的用户名>/s3-serial-bridge.git
git push -u origin main
```

## 3. 看编译结果

```bash
gh run list --limit 3          # 看 status
gh run watch                   # 实时看日志（Ctrl-C 退出不影响云端）
```

编译成功时最后一步 `upload` 会显示 artifact 名字 `s3-serial-bridge-firmware`。

## 4. 下载固件

```bash
gh run download $(gh run list --limit 1 --json databaseId -q '.[0].databaseId') -n s3-serial-bridge-firmware
ls -l
```

会拿到：

| 文件 | 地址 |
|---|---|
| `s3-serial-bridge-merged.bin` | **0x0**（整片，最省事） |
| `s3-serial-bridge.bin` | 0x10000 |
| `bootloader.bin` | 0x0 |
| `partition-table.bin` | 0x8000 |

## 5. 烧录（Termux 直接烧也可以）

```bash
pkg install -y python
pip install esptool
# 手机 OTG 接开发板
esptool.py --chip esp32s3 -p /dev/ttyUSB0 -b 460800 write_flash 0x0 s3-serial-bridge-merged.bin
```

如果没有 OTG 线，就把 `merged.bin` 发到电脑上烧，地址还是 `0x0`。

## 6. 后面要改代码

我每次给你一条新的「一键下载命令」，你在仓库目录里执行，然后：

```bash
cd ~/s3-serial-bridge
curl -L -o p.tar.gz "<新的链接>" && tar xzf p.tar.gz --strip-components=1
git add -A && git commit -m "update" && git push
```

推送后 Actions 自动重编，重复第 3、4 步拿新固件。

## 7. 编译报错怎么办

```bash
gh run view --log-failed        # 只打印失败那段的日志
```

把这段输出发我，我改完再给你新的下载命令。
