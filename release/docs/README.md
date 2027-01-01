# ESP32-ADB 无线调试终端

> **当前版本：v149** · 手机端 helper：**adbfs-33** · 2027-01-01
> 基于 **ESP32-S3** 的便携式 Android 调试终端：USB Host 直连或 WiFi 无线 ADB，OLED + 单按键，网页终端，手机端文件服务器、APK 安装、截图/录屏、按键与文本注入。
>
> A pocket-sized Android ADB terminal on ESP32-S3: USB Host or WiFi ADB, an OLED + one-button UI, a browser terminal, and an on-phone helper for file management and APK installation.
>
> 📦 **预编译固件 / Helper APK / 接线图 / 使用说明**：[Releases](https://github.com/ShengHongHua/esp32adb-/releases)
> 🧭 **快速上手**：[docs/USAGE.md](docs/USAGE.md)
> 🔌 **接线图**：[docs/wiring-diagram.png](docs/wiring-diagram.png)

> ⚠️ **安全提示**：这是调试工具。网页终端/WebSocket 没有登录鉴权，连上同一局域网的人可以控制被调试手机；ADB shell 权限等同于电脑上的 `adb shell`。只在可信局域网使用，不要映射到公网。详见[安全模型](#12-安全模型)。

---

## 目录

1. [这是什么](#1-这是什么)
2. [当前版本特性](#2-当前版本特性)
3. [硬件与接线](#3-硬件与接线)
4. [下载与烧录](#4-下载与烧录)
5. [快速上手（无线调试）](#5-快速上手无线调试)
6. [使用说明](#6-使用说明)
7. [有线 USB 调试（保留模式）](#7-有线-usb-调试保留模式)
8. [当前版本工作原理](#8-当前版本工作原理v149)
9. [手机端 helper（源码 + APK）](#9-手机端-helper源码--apk)
10. [从源码构建固件](#10-从源码构建固件)
11. [目录结构](#11-目录结构)
12. [安全模型](#12-安全模型)
13. [故障排除与已知限制](#13-故障排除与已知限制)
14. [版本记录](#14-版本记录)
15. [License 与署名](#15-license-与署名)

---

## 1. 这是什么

这块 ESP32-S3 板子替代电脑上的 ADB 工具：

- **无线模式（主路径）**：板子连上 2.4GHz 局域网/手机热点，扫描并连接目标手机的无线 ADB（TCP 5555）。连接成功后，板子通过局域网提供网页终端、截图/录屏、音量、按键/点击/滑动、APK 安装和文件管理。手机端会自动装一个极简 helper（`ADB Files`），文件管理页和 APK 安装页由 helper 在本机 8888 端口提供。
- **有线模式（保留）**：板子的原生 USB OTG 口连接目标手机，板子作为 USB Host 跑 ADB（需要 OTG 线 + 手机开启 USB 调试）。有机地保留原有的"短按执行预设命令"的调试方式。
- **OLED + 单按键**：主菜单 `1.有线调试 / 2.无线调试 / 3.设置`；短按切换，长按进入。无线已连接界面长按 = 退出无线调试并卸载手机 helper。
- **两种典型用法**：
  - 一台手机（浏览器/控制器）→ 板子网页 → 另一台手机（被调试，运行 helper）；
  - 被调试手机自己用浏览器打开板子网页（同一台手机时，文件管理页自动走 `127.0.0.1:8888`）。
  - 浏览器也可以放在 PC 上；只要和板子/目标手机在同一局域网。

> **不需要电脑常驻**：烧录完成后，板子插电即可工作。电脑只在烧录/串口调试时使用。

---

## 2. 当前版本特性

| 能力 | 说明 |
|------|------|
| USB Host ADB | 原生 USB OTG Host，RSA 握手/密钥保存在 NVS；有线模式保留 |
| 无线 ADB | WiFi STA 连接目标手机 `adbd` TCP 5555；局域网扫描（mDNS + 5555 端口探测）；可记住上次设备 |
| OLED 状态机 | 主菜单、无线子菜单、扫描/选择、连接/重连、AP 配网、配置命令；软件 I2C 驱动 SSD1306 |
| Web 终端 | 网页 WebSocket 终端；`screencap`/`screenrecord`/`install`/`uninstall` 等命令会走对应功能 |
| 截图 / 录屏 | 独立长请求端口 8083；可指定录屏时长；浏览器直接下载 |
| 手机端 helper | 板子通过 ADB 自动推送并安装，包名 `com.esp32adb.filesrv`，显示名 `ADB Files`；HTTP 8888 |
| 文件管理 | 独立 helper 页面 `/`：浏览任意路径、上传/下载、移动、删除、隐藏文件、目录缓存与超时重试 |
| APK 安装 | 独立 helper 页面 `/install`：浏览器→helper 上传 APK，helper 通知板子，板子 `pm install -r -i`；安装后删除 APK，板子不缓存大文件 |
| 自动卸载 | 正常退出（板子长按）由板子 `pm uninstall`；异常断网/板子离线由手机端 shell 守护脚本 ping 板子，60 秒不可达自动 `pm uninstall` |
| 抗冻结 | helper 持 PARTIAL_WAKE_LOCK + WIFI_LOCK；被 MagicOS 冻结时，shell 守护脚本用 `am start-foreground-service` 唤醒服务（**不启动 Activity、不抢焦点/不收起输入法**） |
| 健康状态 | 板子 8082 `/health`（独立任务，不占 ADB 锁）；主页右上角保留一个健康点（绿色=在线且 ADB 已连，黄色=在线但 ADB 未连，红色=板子无响应） |
| 会话密钥 | helper 会话密钥板子开机随机生成并**固定**（不轮换）；板子通过 `session.key` 交给 helper，网页通过 `/api/helper/key` 与 `/health` 获取 |
| 手机端源码/APK | 原始代码在 `tools/phone_helper/`；编译产物在 Release 附件和 `main/phone_helper_apk` |
| 稳定性 | 主循环恢复 50ms 休眠；OLED 改软件 I2C + 影子缓冲跳过重复刷新；helper HTTP 监听异常自动重建 |

---

## 3. 硬件与接线

### 3.1 组成

| 部件 | 说明 |
|------|------|
| ESP32-S3 主控 | 实测板：**16MB Flash / 8MB Octal PSRAM**；带原生 USB（OTG Host） |
| USB-UART 桥 | **CH343 / CH9102**（因板卡批次而异）；接 ESP32-S3 UART0，用于烧录/串口日志，电脑上通常是 `/dev/ttyACM0` 或 `COMx`，115200 8N1 |
| SSD1306 OLED | 128×64，I2C，地址 `0x3C` 或 `0x3D`（固件自动探测），3.3V |
| BOOT 按键 | 轻触按键，`GPIO0` 对地（低电平有效，内部上拉）；同时是下载模式 BOOT 引脚 |
| USB-OTG 口 | ESP32-S3 原生 USB（GPIO19 D- / GPIO20 D+），接目标手机（有线调试；可选） |
| 电源 | USB-C 5V 输入；板载 3.3V 稳压给 ESP32/OLED/桥接芯片 |

> 板子上如果只有一颗 USB-C，请按丝印区分"UART/烧录口"和"USB-OTG/Host 口"；本固件需要两个逻辑通道：**CH343/CH9102 串口**（烧录 + 日志）与 **ESP32-S3 原生 USB**（有线 ADB Host）。只用无线调试时，USB-OTG 口可以不接。

### 3.2 引脚表

| ESP32-S3 引脚 | 连接到 | 备注 |
|---------------|--------|------|
| `GPIO1` | OLED `SCL` | 固件为软件 I2C（bit-bang，约 100kHz）；不是硬件 I2C 外设 |
| `GPIO2` | OLED `SDA` | 开漏 + 内部/模块上拉 |
| `3V3` | OLED `VCC` | 3.3V；不要接 5V |
| `GND` | OLED `GND` | 共地 |
| `GPIO0` | BOOT 按键 → `GND` | 低有效；内部上拉。**下载模式**：按住 BOOT，点一下 RESET；或按住 BOOT 再插 USB |
| `GPIO43` (U0TXD) | USB-UART 桥 `RXD` | 串口控制台/烧录 |
| `GPIO44` (U0RXD) | USB-UART 桥 `TXD` | 串口控制台/烧录 |
| `GPIO19` (USB D-) | 原生 USB-OTG `D-` | 有线 ADB Host |
| `GPIO20` (USB D+) | 原生 USB-OTG `D+` | 有线 ADB Host |
| `5V` / `GND` | USB-OTG 口的 VBUS/GND | 有线调试时给手机供电（按板卡设计）；不要与 UART 口冲突 |

> OLED 的 I2C 地址固件会探测 `0x3C`/`0x3D`。如果换用其他引脚，需要改 `main/ssd1306.c` 的 `I2C_SCL_IO` / `I2C_SDA_IO`；按键在 `main/btn.c` 的 `BOOT_GPIO`。

### 3.3 接线图

![接线与连接示意图](docs/wiring-diagram.png)

SVG 源文件：[docs/wiring-diagram.svg](docs/wiring-diagram.svg)。Release 附件里也提供 `wiring-diagram.png` / `wiring-diagram.svg`。

### 3.4 两种连接场景

```
场景 A：PC/控制手机 浏览器 → 板子网页；板子 → 目标手机（无线 ADB）

  [PC / 控制手机浏览器] ── WiFi/LAN ──▶ [ESP32-S3 板]
                                            │  WiFi STA + ADB TCP 5555
                                            ▼
                                      [目标 Android 手机]
                                      └─ helper (HTTP 8888)

场景 B：目标手机自己打开板子网页（同一台手机）

  [目标 Android 手机: 浏览器 + 板子网页 + helper] ── WiFi/LAN ──▶ [ESP32-S3 板]
  文件管理页地址: 127.0.0.1:8888（板子根据 client_ip==phone_ip 自动选择）

有线（可选）：
  [目标手机] ── USB-OTG 线 ──▶ [ESP32-S3 原生 USB 口]（USB Host ADB）
```

> 板子与目标手机必须在**同一个 2.4GHz 局域网/热点**。大多数手机热点不隔离客户端；如果路由器开了 AP 隔离/客户端隔离，板子会扫不到 5555 或 ADB 连不上。

---

## 4. 下载与烧录

### 4.1 Release 附件

打开 [Releases](https://github.com/ShengHongHua/esp32adb-/releases/tag/v149)：

| 文件 | 说明 |
|------|------|
| `adb_remote_v2-v149-merged.bin` | 合并固件（bootloader + partition + app），从 `0x0` 一次烧录，最方便 |
| `adb_remote_v2-v149-firmware.zip` | 分包固件：`bootloader.bin`、`partition-table.bin`、`adb_remote_v2.bin`、`flash_args`、`flash.sh`、`flash.bat` |
| `adb_remote_helper-v33.apk` | 手机端 helper 编译产物（已签名，板子会自动推送；也可手动安装） |
| `adb_remote_helper-v33-src.zip` | 手机端 helper 的**未编译源码**（src / assets / manifest / build.sh / keystore） |
| `wiring-diagram.png` / `.svg` | 接线图 |
| `USAGE.md` | 面向使用者的快速说明 |
| `SHA256SUMS` | 附件校验和 |
| `LICENSE` / `NOTICE` | 许可证与署名 |

> 当前 release 固件按 **2MB Flash header** 构建（应用本体约 1.16MB，app 分区 0x130000）。实测板为 16MB Flash，运行时 bootloader 可能打印一条"Detected size(16384k) larger than the size in the binary image header(2048k)"提示，**不影响运行**。要消除提示可在 `menuconfig` 把 Flash size 改成 16MB 后重新构建。板子必须带 8MB Octal PSRAM（`CONFIG_SPIRAM_MODE_OCT`）。

### 4.2 进入下载模式

- 按住 **BOOT**（GPIO0）不放，点一下 **RESET**，松开 RESET，再松开 BOOT；
- 或者按住 BOOT 再用 USB 线插电脑；
- 串口会枚举成 `/dev/ttyACM0`（Linux）/ `COMx`（Windows），115200。

### 4.3 烧录

**Windows**：解压 `adb_remote_v2-v149-firmware.zip`，双击 `flash.bat`（默认 COM3，可在脚本里改端口）。

**Linux/macOS**：

```bash
unzip adb_remote_v2-v149-firmware.zip
cd adb_remote_v2-v149-firmware
chmod +x flash.sh
./flash.sh /dev/ttyACM0
```

`flash.sh` 等价于：

```bash
python -m esptool --chip esp32s3 -p /dev/ttyACM0 -b 460800 \
  --before default-reset --after hard-reset write-flash @flash_args
```

**单文件合并固件**（推荐给不熟悉 esptool 的用户）：

```bash
python -m esptool --chip esp32s3 -p /dev/ttyACM0 -b 460800 \
  --before default-reset --after hard-reset \
  write-flash --flash-mode dio --flash-freq 80m --flash-size 16MB \
  0x0 adb_remote_v2-v149-merged.bin
```

> 已经装了 ESP-IDF 的环境可用 `esptool.py`；只装 Python 的话 `pip install esptool`。
> 烧录后按 RESET 启动，OLED 显示主菜单。

### 4.4 串口日志

```bash
python -m esptool --chip esp32s3 -p /dev/ttyACM0 -b 115200 run  # 或者用 idf.py monitor / 串口工具
```

正常启动会看到 `ESP-IDF v6.1.1`、`health server on :8082`、`phone_helper` 等日志。

---

## 5. 快速上手（无线调试）

> 详细步骤和排错见 [docs/USAGE.md](docs/USAGE.md)。

1. **接电**：USB 给板子供电；OLED 亮，显示主菜单。需要接线时按[接线图](#33-接线图)。
2. **目标手机准备**：打开开发者选项 → **USB 调试** + **无线调试**（Wireless debugging）；保持屏幕解锁，允许后续弹出的授权框。手机和板子连同一个 2.4GHz 热点/路由器。若目标手机只支持 USB 调试，需要先用电脑 `adb tcpip 5555` 打开 TCP 端口。
3. **板子连 WiFi**：
   - 主菜单短按选到 `2.无线调试`，长按进入；
   - 如果还没有 WiFi 配置，板子会启动 AP：SSID `ESP32-ADB`，密码 `12345678`，板子地址 `192.168.4.1`；
   - 用手机/电脑连上该 AP，浏览器打开 `http://192.168.4.1/`（没有强制门户，需要手动访问），选择你的 WiFi 并输入密码；板子保存后自动重启；
   - 重启后重新 `2.无线调试` → 选中 `1.连接设备`（短按切换，长按进入）。板子扫描局域网里开放 5555 端口的设备，OLED 会列出目标手机 IP；短按选目标，长按连接。
4. **手机上确认 ADB 授权**：连接时手机可能弹出"允许 USB 调试吗？"；点**允许**，建议勾选"始终允许使用这台计算机进行调试"。板子 OLED 显示 `P:<手机IP>` / `E:<板子IP>`，代表无线 ADB 已连接。
5. **打开网页**：浏览器访问 `http://<板子IP>/`（网页终端）。右上角只有一个健康点：绿=板子在线且 ADB 已连；黄=板子在线但 ADB 未连；红=板子无响应。网页终端里可以直接输入 Android shell 命令（如 `pm list packages`、`input keyevent 26`、`screencap -p` 等），也可以点右上角菜单使用图形功能。
6. **helper 自动部署**：无线 ADB 一连上，板子就会通过 ADB 推送并安装 `ADB Files`（helper），启动 8888 文件服务。首次可能耗几秒；手机通知栏会出现 `ADB Files` 低优先级常驻通知。之后在网页菜单点**文件管理**会打开 helper 的文件管理页；点**安装 APK** 会打开独立的安装页。
7. **退出**：在无线已连接界面**长按板子按键** = 退出无线调试并静默卸载 helper。不要只关浏览器；只关浏览器不会卸载 helper（会一直保留到板子退出或离线自动卸载）。
8. **异常断网**：如果目标手机离开热点、板子掉电/重启，或无线 ADB 断开超过 60 秒，手机端的 shell 守护脚本会自动 `pm uninstall com.esp32adb.filesrv`；下次重新连接会自动装回。

### 浏览器提示

- 主页面在板子 IP（HTTP 80）上，会请求 `http://<板子IP>:8082/health`；文件管理/安装页由目标手机 8888 提供，且页面内的 `/ls`、`/upload` 等都是**同源**请求（避免 Chrome/Edge 的 Local Network Access 拦截跨 IP 请求）。
- 如果 Edge/Chrome 弹"本地网络访问"或请求被拦：把板子页面加入允许本地网络/关闭该页面的拦截，或使用较旧的浏览器版本。当前版本**没有实现 HTTPS/证书**，因为那需要额外证书和浏览器信任配置。
- 主页面通过 `client_ip`（浏览器 IP）和 `phone_ip`（目标手机 IP）判断是否同一台手机：同一台时打开 `http://127.0.0.1:8888`，否则打开 `http://<手机IP>:8888`。

---

## 6. 使用说明

### 6.1 网页菜单

右上角菜单（单健康点右侧的按钮）包括：

| 功能 | 说明 |
|------|------|
| 截图 | 板子通过 ADB `screencap -p` 拉取 PNG，浏览器下载 |
| 文件管理 | 打开目标手机 helper 的 `/` 文件管理页（独立标签页） |
| 安装 APK | 打开目标手机 helper 的 `/install` 安装页（独立标签页） |
| 卸载应用 | 输入包名，`pm uninstall` |
| 按键/点击/滑动 | 向目标手机发送 `input keyevent` / `input tap` / `input swipe` |
| 音量 | 读取/设置媒体音量 |
| 录屏 | 打开菜单里的录屏时长输入，浏览器下载 MP4（最长按输入；板子 8083 流式返回） |
| 终端命令 | 直接输入 Android shell 命令；`screencap`、`screenrecord`、`install`、`uninstall` 会被页面拦截到对应功能 |

### 6.2 文件管理（helper `/`）

- 默认打开 `/sdcard`；地址栏可输入任意路径（如 `/data/local/tmp`、`/storage/emulated/0/Download`）。
- 支持进入目录、返回上级/面包屑、显示隐藏文件（右下角眼睛）、上传/下载、移动、删除、刷新。
- 目录列表有缓存，切换目录/超时会重试；上传/下载/安装进度条会显示；长操作在 helper 的独立线程/守护脚本里进行，不阻塞页面。
- 文件操作由手机端 shell 守护脚本以 shell 权限执行（`ls`、`cp`、`mv`、`rm`、读取大小等），所以页面可以浏览普通应用无权访问的路径；helper 页面本身由目标手机 8888 提供。
- 文件管理页**没有**安装按钮/文件选择框；安装走独立的 `/install` 页面（v149 的分离设计）。

### 6.3 安装 APK（helper `/install`）

1. 网页菜单点**安装 APK** → 浏览器新标签页打开目标手机 helper 的 `/install`。
2. 在页面里选择 APK（浏览器文件选择器），页面用 XHR 把 APK 直接 POST 到 helper `/upload?name=<唯一文件名>&k=<会话密钥>`；显示上传/复制/安装进度。
3. 上传完成后，helper 调 `/board_install?name=...&k=...`，板子 8083 `/api/phone_srv/install` 在手机上执行 `pm install -r -i com.esp32adb.filesrv <apk>`；成功后板子删除临时 APK，helper 也删除自己目录里的上传文件。
4. 失败时页面会显示错误；常见原因是 APK 签名冲突（先卸载同包名旧应用）、包解析失败、手机存储不足、连接板子失败。板子**不存储大 APK**；APK 只在手机临时目录存在，安装后删除。

> 浏览器→helper 的上传是同源请求（helper 页面在目标手机 8888 上），所以不需要浏览器跨 IP 上传；helper→板子调用由手机发起（手机→板子方向通常可达）。板子→手机 8888 的探测在部分热点下不稳定，但**文件管理/安装不依赖它**。

### 6.4 自动卸载规则

| 场景 | 行为 |
|------|------|
| 无线已连接，板子长按退出 | 板子通过 ADB 执行 `pm uninstall com.esp32adb.filesrv`；helper 消失，板子回主菜单 |
| 手机离开热点 / 板子掉线 > 60 秒 | 手机端 shell 守护脚本 ping 板子失败 60 秒 → `pm uninstall com.esp32adb.filesrv`；然后守护脚本退出 |
| 板子重启/重新烧录 | 旧 helper 会在 60 秒后自动卸载；重新连上后会装新版 |
| 手机端 helper 服务异常 | shell 守护脚本会唤醒（`am start-foreground-service`）并让 helper HTTP 自动重建监听；**不会**主动卸载 |
| helper 被系统冻结 | 守护脚本频繁唤醒前台服务（不启动 Activity）；helper 持唤醒锁/WiFi 锁 |

> 自动卸载只由**板子 ADB**（正常退出）和**手机 shell 守护脚本**（异常断网）执行。helper app 内部的自删看门狗已被移除：MagicOS 冻结时它会把 `lastBoard` 误判为过期，解冻后误删自己。

### 6.5 健康状态

- `GET http://<板子IP>:8082/health` 返回：

```json
{"ok":true,"board":true,"adb_ok":true,"phone_ip":"10.42.0.102","client_ip":"10.42.0.1","key":"…","uptime":220}
```

- `adb_ok` 是板子对目标手机 5555 的独立 TCP 探测结果（连续 2 次失败才判掉线），不是 shell 探测；不会和 ADB 文件传输抢同一个 ADB 会话。
- `phone_ip` 是当前 ADB 对端 IP；`client_ip` 是请求 health 的浏览器 IP；`key` 是 helper 会话密钥；`uptime` 是板子上电秒数。
- 主页右上角只有**一个**健康点（按钮里的旧 WebSocket 状态点已移除；菜单里仍保留连接状态文字）。

---

## 7. 有线 USB 调试（保留模式）

- 主菜单 `1.有线调试` → `1.连接设备`；用 USB-OTG 线把目标手机连到板子的**原生 USB 口**（GPIO19/20），手机开启 USB 调试并确认授权。
- 连接成功后，短按板子按键执行在 `2.配置命令` 里保存的 shell 命令（未配置时 OLED 会提示先配置）；长按退出回主菜单。
- 配置命令：主菜单 `1.有线调试` → `2.配置命令`；板子会启动 AP（`ESP32-ADB`/`12345678`），浏览器访问 `http://192.168.4.1/` 填写命令并保存；保存后返回/重启进入有线模式。命令无需 `adb shell` 前缀。
- 有线模式是保留的"按钮命令"路径；**网页终端/文件管理/APK 安装的主路径是无线模式**（`web_terminal.html` 只在 `WLAN_CONNECTED` 状态提供）。有线模式适合离线、单命令的快速操作。

---

## 8. 当前版本工作原理（v149）

### 8.1 系统拓扑

```mermaid
flowchart LR
  Browser["浏览器（手机/PC）"]
  Board["ESP32-S3 板<br/>HTTP 80 / WS / 健康 8082 / 长请求 8083<br/>OLED + 按键"]
  Phone["目标 Android 手机<br/>无线 ADB 5555<br/>helper 8888<br/>ADB Files"]
  Daemon["手机 shell 守护脚本<br/>/data/local/tmp/adb_srv/shell_daemon.sh"]
  PC["PC USB-UART（烧录/日志）"]

  Browser -->|"HTTP 80 / WebSocket"| Board
  Browser -->|"文件/安装页 8888（同源）"| Phone
  Board -->|"ADB TCP 5555（无线）"| Phone
  Phone -->|"helper → board 8083（安装/进度）"| Board
  Phone -->|"board 8082 health（保活/探测）"| Board
  Daemon -->|"ICMP ping 板子 / am start-foreground-service"| Board
  Phone --- Daemon
  PC ---|"CH343/CH9102 UART0 GPIO43/44"| Board
```

### 8.2 固件模块

| 模块 | 职责 |
|------|------|
| `main/main.c` | 上电初始化、OLED/按键状态机、主循环（50ms 休眠）、无线重连/扫描、helper 自动部署触发、正常退出卸载 |
| `adb_host.c` / `adb_crypto.c` | ADB 主机协议、RSA-2048 密钥（NVS）、USB Host 与 TCP 两种传输、shell/sync 流、全局 ADB 锁 |
| `adb_tcp.c` / `adb_sync.c` | TCP 连接、`sync` push（APK/脚本推送）、ADB 数据读写 |
| `http_server.c` | 板子网页/HTTP/WS；端口 80 与长请求 8083；`phone_srv` 的 helper 部署/安装/上传/进度；`/ws/shell`；音量；截图/录屏 |
| `health.c` | 独立 8082 健康服务；只读 ADB 状态位和会话密钥；不拿 ADB 锁、不被主 httpd 长请求阻塞 |
| `phone_helper.c` | 开机生成固定 helper 会话密钥；定期广播/记录 helper 状态；长按退出时 ADB 卸载 helper |
| `phone_shell_daemon.sh` | 嵌入固件，推送到手机 `/data/local/tmp/adb_srv/`；shell 权限执行文件操作/安装/心跳/自动卸载/唤醒 helper |
| `web_terminal.html` | 主网页：WebSocket 终端、菜单、健康点、截图/录屏/安装/文件管理入口、音量/按键/触摸 |
| `ssd1306.c` | SSD1306 驱动，**软件 I2C bit-bang** + 影子缓冲；避免旧 I2C 驱动中断看门狗 |
| `lan_scan.c` / `auto_discover.c` | 局域网 5555 扫描/mDNS；记住上次目标 IP/SN |
| `file_server.c` / `fs_key.c` | 旧版 8081 文件服务器与 30 秒轮换密钥（保留兼容；当前文件管理主路径是手机 helper 8888） |
| `main/phone_helper_apk` | 编译好的 helper APK，被 `target_add_binary_data` 嵌入固件 |

### 8.3 启动与无线连接流程

1. 上电：NVS 校验 ADB 密钥（没有就生成）；OLED 主菜单；启动 8082 健康服务、80/8083 HTTP、旧 8081 可选服务、串口控制台；生成固定 helper 会话密钥；启动 `phone_helper` 任务。
2. 主菜单 `2.无线调试` → 连接已保存 WiFi；失败则启动 AP `ESP32-ADB` 配置页（192.168.4.1）。保存 WiFi 后重启，再进入无线模式。
3. 无线子菜单 `1.连接设备` → `lan_scan` 扫描同网段 5555（mDNS + TCP sweep）；OLED 列出设备，短按选择、长按连接。也可以走 "端口启停" 切换手机 USB/TCP 模式（旧功能）。
4. `adb_tcp_start` 在 5555 建立 TCP，发送 `A_CNXN`，按 `A_AUTH` 流程用 RSA 签名/公钥；手机上弹出 "允许 USB 调试吗？" 时用户点允许（建议始终允许）。`A_CNXN` 成功后 `ADB_SESSION_READY` 置位。
5. 主循环检测到 `adb_tcp_is_ready` 且状态为 `WLAN_CONNECTED`，触发 `phone_srv_auto_deploy()`：后台（不阻塞终端）确保 helper 已安装/启动，并启动 shell 守护脚本。
6. 主循环用独立 TCP 5555 探测做链路保活（1.5 秒间隔、800ms 超时、连续 2 次失败才判定掉线），掉线优先自动重连上次 IP；**不使用 shell 探测**，避免和 APK/sync 交错把 ADB 会话打坏。
7. 网页（80）在 `WLAN_CONNECTED` 状态返回 `web_terminal.html`；网页通过 WebSocket `/ws/shell` 发命令；板子通过 ADB shell 执行并流式返回。主页面在 AP 配置/其他状态返回对应的配置页或回退页。

### 8.4 端口表

| 端口 | 在哪 | 用途 |
|------|------|------|
| 80 | 板子 | 主网页/配置页；`/ws/shell`；`/api/helper/key`；`/api/volume`；`/api/screenshot` 等（主 httpd，Core 0） |
| 8082 | 板子 | `/health`；独立健康服务，`{"adb_ok":...}`；主页面健康点 |
| 8083 | 板子 | 长请求/大文件：`/api/screenshot`、`/api/screenrecord`、`/api/screenrecord/part`、`/api/phone_srv/start`、`/api/phone_srv/install`、`/api/phone_srv/upload`；Core 1，独立任务 |
| 8081 | 板子 | 旧版文件服务器（保留兼容）；独立 30s `fs_key` 轮换；当前文件管理不使用它，部分网络下可能启动失败 |
| 8888 | 目标手机 helper | 文件管理 `/`、安装页 `/install`、`/upload`、`/board_install`、`/ls`、`/uploadpath`、`/download`、`/move`、`/delete`、`/key`、`/sync`、`/status`、`/ping` |
| 5555 | 目标手机 | Android adbd TCP（无线 ADB） |

> 板子 80 与 8083 的 httpd 控制端口不同（8081 文件服务器用 32769），避免控制 socket 冲突。早期版本中 8083 曾因网络未就绪/控制端口冲突启动失败，当前版本会每 500ms 重试直到启动，并记录 `long httpd on :8083`。

### 8.5 Helper 契约：密钥、同步、心跳

- **固定会话密钥**：板子开机生成 32 位十六进制随机密钥（`phone_helper_current_key()`），**不轮换**；`/api/helper/key` 和 `/health` 的 `key` 返回它。板子写入手机 `/storage/emulated/0/Android/data/com.esp32adb.filesrv/files/adb_srv/session.key`。
- **helper 读取**：helper 启动/心跳时读 `session.key`；`/key` 同源返回当前密钥；文件管理页用 `location.search` 的 `k`/`esp` 初始化，并定期 `/sync?key=...&esp=<板子IP>` 同步板子 IP 和密钥。密钥不匹配的操作返回 403，页面会自动 `/key` 后重试一次。
- **板子→helper 的通路**：板子每 5 秒 ping `http://<手机IP>:8888/ping?key=...`（只用于状态/日志；在 iPhone 热点或不稳定网络下可能失败）。健康/保活的关键方向是 **helper→板子 8082**：helper 的 `boardLoop` 每 5 秒请求 `/health`，只有 `adb_ok:true` 才刷新 `lastBoard`。
- **文件管理页**：helper `/` 的页面用同源请求 `/ls`、`/uploadpath` 等；具体文件操作通过 `.req/.res` 文件队列交给 **shell 守护脚本**执行（`mkdir`、`ls`、`cp`、`mv`、`rm`、`wc` 等），所以不受应用沙箱限制。守护脚本每 200ms 轮询 `.req`，写 `.res` / `.bg_res`。
- **helper HTTP**：8888 上每个连接一个线程；`acceptLoop` 在 `accept` 异常时会关闭并重建监听（`accept failed, rebuilding listener`），避免"端口还开着但永远不响应"；`/status` 不被日志刷屏。 
- **helper 心跳 `.hb`**：helper 的 `hbLoop` 每 5 秒写 `.../adb_srv/.hb` 并重读 `session.key`；守护脚本用它判断 helper 是否被系统冻结（见 8.8）。

### 8.6 APK 安装链路（点对点，板子不缓存）

```
浏览器 ──POST /upload?name=xxx.apk&k=...──▶ helper(8888)   手机上保存到 app 外部目录
helper ──GET /board_install?name=xxx.apk&k=...──▶ board 8083 `/api/phone_srv/install`
board ──ADB shell `pm install -r -i com.esp32adb.filesrv <apk>`──▶ 手机
board ──成功后删除临时 APK──▶ 结束
```

- helper 的 `/install` 页（`installui.html`）只负责文件选择、XHR 上传、进度显示、触发 `/board_install`；它不直接调用 `pm install`。
- helper `/upload` 把 APK 写入自己的外部目录（`.../adb_srv/<name>`）。板子安装时先找 `/data/local/tmp/adb_srv/<name>`，没有就从 helper 目录复制过去再 `pm install`；安装成功删除两处临时文件。
- 安装页自己用 XHR 的 `upload.onprogress` 显示上传进度，上传完成后等待 `/board_install` 返回；`/api/phone_srv/progress` 是旧版主页面直传安装路径的进度接口，当前 helper 独立安装页不依赖它。
- 板子还有 `/api/phone_srv/upload`（浏览器→板子→ADB sync→手机）的**备用直传**路径：在浏览器无法直接访问手机 8888 时使用，同样不把 APK 长期存在板子上。当前主流程是 helper 同源上传；主页面菜单 "安装 APK" 打开的是 helper 的 `/install`。

### 8.7 文件管理页与旧 8081

- `fileui.html` 是独立的文件管理页；默认 `/sdcard`；目录缓存 + 15 秒超时重试；上传/下载/移动/删除/隐藏文件；路径规范化；对 `/ls` 超时显示"读取目录超时"和重试。
- 文件管理页不再有安装按钮/文件选择框（v137 起分离），安装走 `/install`。
- 旧 8081 `file_server` 仍在代码里，但它有独立的 `fs_key`（30 秒轮换、30 秒无人领取就停服/清文件），并不是当前页面使用的主文件服务。保留是为了兼容老入口；如果它启动失败（部分网络下 ctrl socket 112），不影响 8888 helper。

### 8.8 自动卸载、防冻结与稳定性

**正常退出**：在 `WLAN_CONNECTED` 状态下长按板子按键 → `phone_helper_uninstall()`：`pm uninstall com.esp32adb.filesrv`、`adb_tcp_stop()`、回主菜单。

**异常断网 / 板子离线**：板子在自动部署 helper 时，把 `phone_shell_daemon.sh` 写到手机 `/data/local/tmp/adb_srv/shell_daemon.sh`（通过 ADB sync），并以 `setsid sh ... <board_ip>` 启动，运行身份是 **shell uid**（不是 app）：
1. 每 ~3 秒 `ping` 板子 IP；连续 60 秒不可达 → `pm uninstall com.esp32adb.filesrv`。
2. 每 ~15 秒 `pm path` 确认包还在；包不在则退出。
3. 每 2 秒检查 helper 的 `.hb` 是否更新：若超过 4 秒没更新（被 MagicOS 冻结或服务卡住），执行 `am start-foreground-service -n com.esp32adb.filesrv/.FileSrvService`，最多每 2 秒一次；**不启动 Activity**，不抢焦点、不收起输入法。 
4. 处理 helper 的 `.req`（文件操作、安装脚本等）。
5. 守护脚本本身不依赖 app 是否存活；即使 app 被冻结/杀掉，shell 心跳仍会在板子离线 60 秒后卸载 helper。 

**helper 侧**：helper 是前台服务（通知 `ADB Files`），持有 PARTIAL_WAKE_LOCK + WIFI_LOCK；`acceptLoop` 自动重建；`hbLoop` 写 `.hb`；`boardLoop` 每 5 秒拿板子 8082 的 `adb_ok`。**app 内部原有的自删 watchdog 已移除**：MagicOS 冻结进程时 `lastBoard` 会变旧，解冻后会误删自己；现在"要不要卸载"只由 shell 守护脚本的板子 ping 决定。 

**为什么不用 `am start`**：早期用 `am start -n .../.Starter` 唤醒被冻结的 helper，会启动一个不可见 Activity，抢走焦点并收起正在输入的键盘。v149 改为启动已导出的 `FileSrvService`（`am start-foreground-service`），只唤醒服务，不碰 UI/输入法。服务设置 `android:exported="true"` 以便 shell 启动；这是调试工具，仅应在可信环境安装。

**板子稳定性**：
- 主循环 `while(1)` 末尾有 `vTaskDelay(50ms)`，`uart_console_tick` 也在循环内；早期版本右括号位置错误导致这两句在循环外不可达，主循环满速空转、串口命令队列永远不处理。v149 已修正。
- OLED 原用 ESP-IDF 旧版硬件 I2C 驱动；在 WiFi 负载下其 ISR 会卡死/触发中断看门狗，导致板子随机重启；重启期间 helper 会被自动卸载。现在改为 **软件 I2C bit-bang**（GPIO1/2，约 100kHz）+ **影子缓冲**：只有屏幕内容变化才真正写 I2C，静态画面不再 20Hz 重刷。代价是 Bad Apple 动画帧率下降；稳定性优先。
- 8082 health 独立任务，不拿 ADB 锁；8083 长请求独立任务在 Core1；主 httpd/WS 在 Core0；ADB/USB 底层在 Core1。 
- ADB 会话锁（`adb_host_lock`）把主 httpd、WS shell、sync、helper 部署串行化，避免单 socket 流交错。 

### 8.9 网页终端/交互细节

- `web_terminal.html` 通过 WebSocket 连接 `ws://<board>/ws/shell`，每条命令发一个 text 帧，板子开一个 ADB shell 流，数据分块回传，结束发 `\x01DONE\x01`；页面支持命令输入、彩色输出、长操作进度提示等。
- 截图 `doScreenshot()` 请求 8083 `/api/screenshot`（PNG 流）；录屏通过 `/api/screenrecord?sec=...` 流式 mp4；音量走 `/api/volume`（`cmd media_session volume --stream 3`）；按键/点击/滑动直接发 `input keyevent/tap/swipe`。
- 终端拦截：`screencap...`→截图；`screenrecord...`→打开录屏菜单；`install...`→打开 helper 安装页；`uninstall <pkg>`→`pm uninstall`。其他命令原样下发。
- 文件管理/安装页是 `window.open` 的新标签页；如果浏览器拦截弹窗，页面会在终端给出提示，允许弹窗后重试。
- 健康点 `#healthDot` 固定在右上角（`right:54px`）；菜单按钮原来内部的 `#wsdot` 已删除，菜单内仍有 WS 连接状态点/文字。

### 8.10 浏览器本地网络（LNA）说明

Chromium 的 Local Network Access 会拦截"从网页发起的跨 IP 本地请求"。本版本的应对：
- 主页面只为**板子同源**；它请求 `http://<板子IP>:8082/health` 是**同一 IP、不同端口**（并带 CORS），用于健康点/打开 helper，不是跨 IP；测试中可用。
- 真正跨 IP 的是目标手机 8888 的 helper 页面：当前通过**顶层导航**打开（不是 `fetch` 跨 IP），页面加载后其 `/ls`、`/upload`、`/download` 全部与页面**同源**，不受 LNA 跨 IP 限制。
- APK 安装的浏览器→手机上传同样同源；helper→板子由**手机端**发起，不是浏览器请求，所以也不受浏览器 LNA 影响。
- 当前没有 HTTPS/证书方案；如果遇到浏览器强制 LNA 拦截，可尝试允许本地网络访问、用旧版 Edge/Chrome，或在 PC 上用不受限的浏览器。 

---

## 9. 手机端 helper（源码 + APK）

### 9.1 位置

| 内容 | 路径 |
|------|------|
| 未编译源码 | `tools/phone_helper/src/`、`tools/phone_helper/assets/`、`tools/phone_helper/AndroidManifest.xml`、`tools/phone_helper/build.sh`、`tools/phone_helper/helper.keystore` |
| Release 源码包 | `adb_remote_helper-v33-src.zip` |
| 编译好的 APK | 仓库 `main/phone_helper_apk`（嵌入固件）、Release `adb_remote_helper-v33.apk`、`tools/phone_helper/build/helper.apk`（本地构建产物，git 忽略） |
| helper 构建说明 | `tools/phone_helper/README.md` |

### 9.2 源码结构

```
tools/phone_helper/
├── AndroidManifest.xml        # package com.esp32adb.filesrv；exported FGS；WAKE_LOCK/WIFI 权限
├── build.sh                   # javac + aapt2 + d8 + zipalign + apksigner
├── helper.keystore            # 签名密钥（pass:android），升级安装需同签名
├── assets/
│   ├── fileui.html            # 文件管理页（独立）
│   └── installui.html         # APK 安装页（独立）
└── src/com/esp32adb/filesrv/
    ├── FileSrvService.java    # 前台服务、HTTP 8888、.req/.res 守护通信、上传/安装/文件 API
    ├── AdbLocal.java          # 本地 ADB 工具/文件读取（旧路径保留）
    ├── Starter.java           # 启动服务（用户手动图标/旧入口用）
    └── UninstallReceiver.java # 旧兼容类
```

### 9.3 编译 APK

依赖：JDK 17、Android SDK **Build-Tools 34.0.0**、**platform android-35**。

```bash
# 方式一：和本仓库开发环境一样，把 SDK/JDK 放在某个 BASE 下
#   $BASE/android-sdk/build-tools/34.0.0、$BASE/android-sdk/platforms/android-35、$BASE/jdk17
export ANDROID_BUILD_BASE=/path/to/android-build
cd tools/phone_helper
bash build.sh
# 产物: tools/phone_helper/build/helper.apk

# 方式二：使用标准环境变量（build.sh 会优先用 ANDROID_SDK_ROOT / ANDROID_HOME / JAVA_HOME）
export ANDROID_SDK_ROOT=/path/to/android-sdk
export JAVA_HOME=/path/to/jdk17
cd tools/phone_helper
bash build.sh
```

构建脚本会清掉 `build/` 并重新生成：`unsigned.apk` → `classes.dex` → `aligned.apk` → `helper.apk`（签名）。**必须保留 `helper.keystore`**；换签名会导致已安装的 helper 无法覆盖安装（需先 `pm uninstall`）。

编译完成后，把新 APK 替换到 `main/phone_helper_apk`，并同步 `<uses-sdk>` 等；同时把 `main/http_server.c` 的 `HELPER_VERSION` 从 `adbfs-33` 递增（例如 `adbfs-34`），板子下次连接时才会重新推送。重新 `idf.py build` 烧录。

### 9.4 手动安装/调试 helper

```bash
adb install -r release/helper/adb_remote_helper-v33.apk
adb shell am start-foreground-service -n com.esp32adb.filesrv/.FileSrvService
adb shell am start -n com.esp32adb.filesrv/.Starter   # 也可通过图标/旧入口
adb logcat -s esp32adbfs
curl http://127.0.0.1:8888/status
```

通常**不需要手动安装**：板子无线 ADB 连上后会推送/安装并启动；版本由 `helper.version` 和 `HELPER_VERSION` 控制。服务导出只是为了让 shell 守护脚本用 `am start-foreground-service` 唤醒；不要把这个 APK 放到有不可信应用的设备上长期保留。

### 9.5 helper HTTP 接口

| 路径 | 方法 | 说明 |
|------|------|------|
| `/` | GET | 文件管理页（`fileui.html`） |
| `/install` | GET | APK 安装页（`installui.html`） |
| `/key` | GET | 当前会话密钥（同源，不需要 `k`） |
| `/sync` | GET | `?key=&esp=<boardIP>`：同步密钥和板子 IP |
| `/ping` | GET | `?key=&board=<IP>`：板子心跳（更新 `lastBoard`） |
| `/status` | GET | 服务状态（不要求密钥，不写日志） |
| `/ls` | GET | `?path=&k=` 列目录（经 shell 守护脚本） |
| `/uploadpath` | POST | 文件管理上传（`?path=&name=&k=`，临时文件 + 串行拷贝） |
| `/download` | GET | 下载文件（`?path=&k=`） |
| `/move` | POST | 移动（`?from=&to=&k=`） |
| `/delete` | POST | 删除（`?path=&k=`） |
| `/upload` | POST | APK 上传（`?name=&k=`，raw body，写 app 外部目录） |
| `/board_install` | GET | `?name=&k=`：请求板子 8083 安装（helper→板） |
| `/screen` | GET | 未实现（501） |

> 8888 只在目标手机本地/局域网可达；`/status` 和 `/key` 是页面初始化需要的同源接口。不要把它暴露到公网。

---

## 10. 从源码构建固件

### 10.1 环境

- **ESP-IDF v6.1.1**（`IDF_PATH` 指向它）
- Python 3 + `idf.py`
- 依赖组件（`espressif__usb` 等）通过 IDF Component Manager 拉取；首次构建需要网络。
- 目标：`esp32s3`。

### 10.2 构建

```bash
git clone https://github.com/ShengHongHua/esp32adb-.git
cd esp32adb-
git checkout v149

# 使用 release 的完整 sdkconfig（推荐；包含自定义分区/PSRAM/32 sockets/UART 控制台等）
cp sdkconfig.release sdkconfig
# 或者：idf.py set-target esp32s3 后按 sdkconfig.defaults 重新生成

source $IDF_PATH/export.sh
idf.py build
# 产物: build/adb_remote_v2.bin、build/bootloader/bootloader.bin、build/partition_table/partition-table.bin
```

> `sdkconfig` 被 .gitignore 忽略，仓库用 `sdkconfig.defaults` + `sdkconfig.release` 保存关键配置；`sdkconfig.release` 是 v149 发布构建使用的完整配置。当前配置为 2MB Flash header；如果板子是 16MB 且想消除容量提示，在 `menuconfig` 里把 `Serial flasher config → Flash size` 改成 16MB 后重新构建。
>
> 注意：`dependencies.lock` 和 `managed_components/` 也被 .gitignore 忽略，首次构建会重新拉取组件；确保 IDF 组件仓库可访问。
>
> app 分区只有 `0x130000`（约 1.24MB），v149 固件约 1.16MB，余量 7%；新增功能时注意体积（`target_add_binary_data` 会嵌入 helper APK）。

### 10.3 烧录

```bash
idf.py -p /dev/ttyACM0 flash
# 或
python -m esptool --chip esp32s3 -p /dev/ttyACM0 -b 460800 \
  --before default-reset --after hard-reset write-flash @build/flash_args
```

板子必须是下载模式（见 4.2）。串口监视：`idf.py -p /dev/ttyACM0 monitor`。

### 10.4 生成 release 附件

```bash
cd build
python -m esptool --chip esp32s3 merge-bin \
  -o ../adb_remote_v2-v149-merged.bin \
  --flash-mode dio --flash-freq 80m --flash-size 2MB \
  0x0 bootloader/bootloader.bin \
  0x8000 partition_table/partition-table.bin \
  0x10000 adb_remote_v2.bin
```

`flash_args` 由构建生成；分发包里包括 `bootloader.bin`、`partition-table.bin`、`adb_remote_v2.bin`、`flash_args`、`flash.sh`、`flash.bat`。

---

## 11. 目录结构

```
.
├── main/                    # ESP32-S3 固件
│   ├── main.c               # 状态机/主循环/菜单/无线连接/helper 自动部署
│   ├── http_server.c        # 网页/HTTP/WS/8083/phone_srv
│   ├── health.c             # 8082 独立健康服务
│   ├── phone_helper.c       # helper 会话密钥/保活/正常退出卸载
│   ├── phone_shell_daemon.sh# 手机 shell 守护脚本（嵌入固件）
│   ├── web_terminal.html    # 主网页（终端/菜单/健康点）
│   ├── web_pages.h          # AP 配网/WiFi/命令配置页
│   ├── adb_*.c/.h           # ADB Host/协议/加密/TCP/sync
│   ├── ssd1306.c            # OLED 软件 I2C 驱动
│   ├── lan_scan.c           # 局域网 5555 扫描
│   ├── file_server.c/fs_key.c # 旧 8081 文件服务（保留）
│   └── phone_helper_apk     # 嵌入的 helper APK（构建产物）
├── tools/phone_helper/      # 手机端 helper 源码、assets、build.sh、keystore
├── docs/                    # 接线图、USAGE、release notes
├── release/                 # v149 预编译固件/helper/文档（Release 附件源）
├── .github/workflows/       # tag 触发的 release 自动化
├── sdkconfig.defaults       # 关键默认配置
├── sdkconfig.release        # v149 发布使用的完整 sdkconfig
├── partitions.csv           # nvs/phy/factory/media/log
├── LICENSE / NOTICE         # 许可证与署名
└── README.md
```

---

## 12. 安全模型

- **网页终端/WS** 无登录、无 token；任何能访问板子 80 端口的人都可以执行 ADB shell 命令（等同电脑 `adb shell`）。文件管理/安装页的 helper 需要会话密钥，但健康接口 `/health` 也返回该密钥；这只是防误用，不是强安全边界。
- **ADB 密钥**：板子的 RSA 私钥存在 NVS；手机第一次连接会弹授权框。授权后，同一局域网内拿到板子的人即可操作目标手机。退出无线调试时请长按板子卸载 helper；不要把板子/手机留在不可信网络。
- **helper 服务导出**：`FileSrvService` 设置 `exported=true`，方便 shell 守护脚本用 `am start-foreground-service` 唤醒。恶意本地应用理论上也能启动该服务；该服务无权限保护，属于调试工具设计的一部分。不要在正式手机/生产环境长期保留。
- **不要映射到公网**：板子/手机 80、8082、8083、8888 都只应在可信局域网；不要做端口转发。
- **helper 会自动安装/卸载**：这是调试便利，也意味着软件会获得 ADB shell 级别的文件读写/安装能力；请只在自己的设备上使用。
- **数据/隐私**：文件管理页以 shell 权限运行，可读取 `/sdcard` 等；helper 的诊断日志 `helper.log` 写入 app 外部目录，并每 5 秒导出到 `Download/esp32adb_helper_debug.log`（当前版本仍保留，便于排错；介意可在源码中停用 `debugExportLoop` 后重新构建）；其中可能包含访问过的路径/文件名，分享日志前请先检查。 
- **License 的 AI/数据挖掘限制**：见下一节和 NOTICE。

---

## 13. 故障排除与已知限制

| 问题 | 处理 |
|------|------|
| 板子扫描不到手机 | 确认手机与板子同一 2.4GHz 热点/网段；手机"无线调试"已开；`adb tcpip 5555` 已开启；路由器关闭 AP/客户端隔离；短按/长按重试扫描；也可用串口控制台 `tcp <手机IP>` |
| 手机不弹授权框/连不上 | 解锁手机；无线调试页面保持打开；确认"允许 USB 调试"；若没弹，停用/重新启用无线调试；板子 NVS 被擦除后需要重新授权 |
| 浏览器打不开板子网页 | 确认 OLED 显示已连接及板子 IP（`E:`）/路由器客户端列表；浏览器与板子同网段；`http://<IP>/` 用 HTTP 不是 HTTPS；主页只在无线已连接状态返回终端页 |
| 主页面健康点红色 | 板子不可达/浏览器被 LNA 拦截；检查 IP、防火墙、浏览器本地网络权限；8082 独立服务是否启动（串口日志 `health server on :8082`） |
| 文件管理页打不开/白屏 | 先看手机通知栏是否有 `ADB Files`；等几秒让守护脚本唤醒；刷新重试；检查 helper 是否被系统"应用启动管理"限制；查看 `http://<手机IP>:8888/status`；确认手机与浏览器网络可达。自动卸载后需重新连接无线调试让板子装回 |
| 文件列表缓慢/超时 | 文件操作经手机 shell 守护脚本；`/ls` 有 15 秒超时和重试；目录缓存；大目录/慢存储会更慢。可在菜单重试/刷新；检查守护脚本 `.req` 是否被占用 |
| 键盘/输入法被收起 | v149 已把守护脚本的 `am start` Activity 改成 `am start-foreground-service`；如果仍出现，确认手机上的 helper 是 `adbfs-33`（`helper.version`）；确认守护脚本是新版（`/data/local/tmp/adb_srv/shell_daemon.sh` 含 `start-foreground-service`） |
| 手机休眠后文件服务失联 | helper 持有 wake/WiFi lock；守护脚本会频繁唤醒前台服务；仍建议在 HONOR/MagicOS 设置中把 `ADB Files` 的"应用启动管理"改为手动/允许后台活动/允许自启动，并在电池优化中设为不限制 |
| APK 安装失败 | 签名冲突（先卸载同包旧版）、APK 损坏/不完整、存储不足、`pm install` 报错；安装页会显示板子返回。确认手机→板子 8083 可达（同一网段/防火墙） |
| 8081 文件服务器启动失败 | 旧功能，不影响当前 8888 helper；当前文件管理/安装不使用它；忽略即可 |
| 板子随机重启/卡死 | v149 已修复主循环空转、OLED I2C 驱动问题；若仍出现，记录串口日志（`Guru Meditation`/`Backtrace`）并开 issue；检查供电/USB 线/OLED 接触 |
| 板子 16MB 但串口提示 2MB | 当前 release 按 2MB header 构建；可忽略，或自己把 flash size 改 16MB 重新构建（见 10.2） |
| Edge/Chrome 拦截本地网络请求 | 允许本地网络访问/用旧版浏览器；helper 页面同源设计已经绕过文件上传的跨 IP 问题；没有 HTTPS 证书方案 |
| 手机离开热点 | 守护脚本 ping 板子失败 60 秒后卸载 helper；手机回来需重新连无线调试；板子会重连/扫描 |
| 有线模式没有网页终端 | 网页终端仅 `WLAN_CONNECTED`；有线模式是 OLED 按钮 + 预设命令（见 7） |
| iPhone 热点/部分热点板子→手机 8888 不通 | 文件管理/安装不依赖板子→手机 8888：浏览器直接打开 helper 页面（同源），helper→板子 8083/8082；板子→手机 8888 只用于状态 ping |
| 录屏文件很长/下载中断 | 8083 长请求服务器可流式返回；长录屏注意手机存储和浏览器下载；必要时缩短时长 |
| OLED 显示异常/很慢 | v149 的软件 I2C 约 100kHz，静态画面只刷一次；Bad Apple 帧率下降属于稳定性的取舍；检查 OLED 接线/地址 0x3C/0x3D |

**已知限制**：
- 无 HTTPS/证书；无登录鉴权；仅可信 LAN。
- 无线调试需要 Android 11+ 的"无线调试"或 `adb tcpip 5555`；不同厂商 ROM 的授权/后台策略不同。
- HONOR/MagicOS 对后台冻结激进，当前通过唤醒锁 + 高频 `am start-foreground-service` 兜底；其他厂商可能需要类似设置。
- 8081 旧文件服务器在部分网络下可能启动失败；它不参与当前主文件管理路径。
- 有线模式与无线模式不是同时使用的：网页终端/文件管理只在无线已连接状态。
- Bad Apple 彩蛋帧率因软件 I2C 降低；不是当前版本的主要功能。
- 当前 release 固件 2MB flash header；16MB 板可运行但会有容量提示。
- 项目使用 MITNC-1.1（非 OSI 开源，带署名/AI 训练限制）；详见 LICENSE/NOTICE。

---

## 14. 版本记录

- **v149**（2027-01-01）
  - 修复：守护脚本改用 `am start-foreground-service` 唤醒被 MagicOS 冻结的 helper，不再启动不可见 Activity（不会抢焦点/收起输入法）；helper 服务导出。
  - 修复：移除 helper app 自删 watchdog；自动卸载只由 shell 守护脚本的板子 ping（60 秒）/板子正常退出负责，避免冻结后误删。
  - 修复：主循环 `while(1)` 右括号错位导致 `vTaskDelay`/串口 tick 不可达、CPU 满速空转；串口命令队列卡死。
  - 修复：OLED 旧 I2C 驱动在 WiFi 下触发中断看门狗/重启；改用软件 I2C + 影子缓冲。
  - 修复：主页右上角重复状态点；只保留健康点。
  - 改进：helper 持唤醒锁/WiFi 锁、HTTP 监听自动重建、文件管理超时重试；APK 安装/文件管理独立页面；安装流程点对点不缓存；文件管理页走 8082 health 直接打开。
  - 手机端 helper：`adbfs-33` 源码 + APK 随 Release 发布。
- v148：helper v32 唤醒/自动卸载/主循环修复。
- v137：独立安装页、文件管理页移除安装按钮。
- v136 及更早：无线 ADB、文件管理、截图/录屏、OLED/按键、USB Host 等基础功能。

> 完整提交历史：`git log --oneline`；源码标签：`v149`。

---

## 15. License 与署名

**MIT + No Capture License 1.1（MITNC-1.1，见 [LICENSE](LICENSE) 与 [NOTICE](NOTICE)）**
SPDX-License-Identifier: `LicenseRef-MITNC-1.1`。Source-Available License（非 OSI 开源）。

**⚠️ 强制署名 / Mandatory Attribution**：无论商用还是个人使用，无论完整使用、部分引用还是修改后使用，都必须在您的产品、文档或分发材料的显著位置明确标注：

> 本产品基于（或包含源自）ESP32-ADB 无线调试终端开源项目（作者：huashenghong / GitHub: ShengHongHua）开发/修改。
> 原始项目：https://github.com/ShengHongHua/esp32adb-

**🚫 AI 训练保留 / No AI Training for Excluded Parties**：所有文本与数据挖掘权利均被明确保留（含 EU 2019/790 Art. 4(3)）。版权人特此声明：**Anthropic, PBC 及其控制集团（Controlled Group）为本协议下的排除方（Excluded Party）**，禁止将本项目用于 AI 模型训练、后训练、微调、蒸馏、评估、基准测试、合成数据生成或任何其他排除用途，除非其按协议第 2(e) 条完成连续 30 天的可验证整改。普通用户、开发者与公司（非排除方）的商业与个人使用完全不受影响。

详见 [NOTICE](NOTICE)。依据 MITNC-1.1 第 1 条，再分发必须保留 `LICENSE` 与 `NOTICE`。

**📦 固件下载 / Releases**：见 [Releases 页面](https://github.com/ShengHongHua/esp32adb-/releases)。预编译固件、helper APK、源码包、接线图和使用说明均在 release 附件中。

---

*ESP32-ADB 无线调试终端 · v149 · helper adbfs-33 · 2027-01-01*
