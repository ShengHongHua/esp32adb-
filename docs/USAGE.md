# ESP32-ADB 使用说明（v149 / helper adbfs-33）

> 面向使用者的快速上手。完整原理、构建、故障排查见仓库 [README.md](../README.md)。

## 1. 准备

**硬件**：ESP32-S3 板（实测 16MB Flash / 8MB Octal PSRAM，CH343/CH9102 USB-UART，SSD1306 OLED，BOOT 按键，原生 USB OTG）。

**接线**：

![接线图](wiring-diagram.png)

| 信号 | ESP32-S3 | 连接 | 备注 |
|---|---|---|---|
| OLED VCC | 3.3V | OLED VCC | 不要接 5V |
| OLED GND | GND | OLED GND | 共地 |
| OLED SCL | GPIO1 | OLED SCL | 软件 I2C（固件 bit-bang），约 100kHz |
| OLED SDA | GPIO2 | OLED SDA | 同上 |
| BOOT 按键 | GPIO0 | 按键 → GND | 低有效；同时是下载模式 BOOT 引脚 |
| UART TX | GPIO43 | USB-UART 桥 RXD | 烧录/串口日志，115200 |
| UART RX | GPIO44 | USB-UART 桥 TXD | 烧录/串口日志 |
| USB D- | GPIO19 | 原生 USB-OTG D- | 有线 ADB（可选） |
| USB D+ | GPIO20 | 原生 USB-OTG D+ | 有线 ADB（可选） |
| 5V / GND | 5V / GND | USB-OTG VBUS / GND | 有线调试时给手机供电；共地 |

**软件**：Python 3 + `esptool`；浏览器（Edge/Chrome）；目标 Android 手机；2.4GHz 热点/路由器（手机与板子同网段）。首次连接可能需要手机确认"允许 USB 调试"。

## 2. 烧录

1. 进入下载模式：**按住 BOOT，点一下 RESET**，松开 RESET，再松开 BOOT；或按住 BOOT 再插 USB。
2. 解压 `adb_remote_v2-v149-firmware.zip`：
   - Windows：双击 `flash.bat`（默认 COM3，可改）。
   - Linux/macOS：`chmod +x flash.sh && ./flash.sh /dev/ttyACM0`。
   - 或用合并固件：`python -m esptool --chip esp32s3 -p <PORT> -b 460800 --before default-reset --after hard-reset write-flash --flash-mode dio --flash-freq 80m --flash-size 16MB 0x0 adb_remote_v2-v149-merged.bin`。
3. 烧录后按 RESET，OLED 显示主菜单。串口波特率 115200。

> 当前 release 固件按 2MB Flash header 构建；16MB 板会打印一条 flash 容量提示，**不影响运行**。要消除提示可在 `menuconfig` 改 flash size 后自行构建。

## 3. 连接无线调试

1. 目标手机打开开发者选项 → **USB 调试** + **无线调试**；保持解锁。
2. 板子主菜单：短按选到 **2.无线调试**，长按进入。
   - 还没配 WiFi：板子开 AP `ESP32-ADB` / 密码 `12345678`，手机或电脑连上它，浏览器打开 `http://192.168.4.1/`（没有自动弹窗，需要手动访问），选择 WiFi 并输入密码；板子保存后自动重启。重启后重新进入 `2.无线调试`。
   - 已配 WiFi：连接成功后进入无线子菜单。
3. 无线子菜单：短按选 **1.连接设备**，长按进入。板子扫描同网段开放 5555 的设备，OLED 列出目标手机 IP；短按选择，长按连接。
4. 手机上若弹出 **"允许 USB 调试吗？"**，点允许（建议勾"始终允许使用这台计算机进行调试"）。
5. OLED 显示 `P:<手机IP> / E:<板子IP>` 表示已连接。浏览器访问 `http://<板子IP>/`。

> 目标手机只支持 USB 调试时，需要先在电脑上跑一次 `adb tcpip 5555`；或使用板子的"端口启停"菜单（旧功能）。

## 4. 网页与 helper

- 主页面是网页终端，可直接输入 Android shell 命令。右上角**一个**健康点：绿=在线且 ADB 已连，黄=在线未连 ADB，红=板子不可达。
- 右上角菜单：截图、文件管理、安装 APK、卸载应用、按键/点击/滑动、音量、录屏。
- 无线 ADB 一连上，板子会自动安装手机端 **ADB Files**（helper，8888 端口）。手机通知栏会出现低优先级常驻通知。
- **文件管理**：点菜单 → 打开目标手机 helper 的 `/`，默认 `/sdcard`；支持任意路径、上传/下载/移动/删除/隐藏文件、目录缓存与超时重试。
- **安装 APK**：点菜单 → 打开独立的 `/install` 页；选择 APK → 页面直接上传到手机 helper → helper 请板子 `pm install -r -i` → 安装成功后删除 APK。板子不缓存大 APK。
- 浏览器若拦截弹窗，请在终端/浏览器允许弹窗后重试。若 Edge/Chrome 拦截本地网络请求，可允许该页面的本地网络访问（文件管理/安装页是同源，不依赖跨 IP 上传）。
- 主页面通过健康接口判断"浏览器与目标手机是否同一台"：同一台用 `127.0.0.1:8888`，否则用 `http://<手机IP>:8888`。

## 5. 退出与自动卸载

| 场景 | 行为 |
|---|---|
| 无线已连接，**长按板子按键** | 退出无线调试，板子通过 ADB 卸载 helper，回主菜单 |
| 手机离开热点 / 板子掉电 / 断网 > 60 秒 | 手机 shell 守护脚本 ping 板子失败 60 秒后自动 `pm uninstall com.esp32adb.filesrv` |
| 板子重启/重新烧录 | 旧 helper 会按上述规则自动卸载；重新连接后自动装新版 |
| 只关闭浏览器 | **不会**卸载 helper；请用板子长按退出或等异常断网规则 |

板子正常退出和异常断网都依赖 shell 权限；helper app 自己不再自删（避免 MagicOS 冻结后误删）。

## 6. 手机系统提示（HONOR/MagicOS 等）

某些 ROM 会在锁屏/后台时冻结 helper，即使它是前台服务并持有唤醒锁。当前版本由 shell 守护脚本频繁用 `am start-foreground-service` 唤醒它（不启动 Activity，不抢焦点/不收起键盘）。为减少唤醒，建议在手机设置中把 **ADB Files**：

- 应用启动管理 → 手动管理 → 允许自启动 / 允许关联启动 / 允许后台活动；
- 电池优化 → 不限制 / 允许后台高耗电；
- 休眠时保持 WLAN 连接。

## 7. 常见问题

| 现象 | 处理 |
|---|---|
| 板子扫不到手机 | 确认同一 2.4GHz 网段、手机无线调试已开、5555 可达；关闭路由器 AP/客户端隔离；重新扫描 |
| 手机没弹授权 | 解锁手机，保持无线调试页面打开；关/开一次无线调试；板子 NVS 被擦除后会重新弹 |
| 网页打不开 | 确认 OLED 显示板子 IP，浏览器同网段，访问 `http://<IP>/`；终端页仅在无线已连接状态返回 |
| 健康点红色 | 板子不可达/被浏览器 LNA 拦截；确认 8082 服务已启动（串口日志 `health server on :8082`） |
| 文件管理页白屏/打不开 | 看通知栏是否有 `ADB Files`；等几秒让守护脚本唤醒；刷新；检查手机能否访问板子 8083；helper 被系统冻结时按第 6 节设置 |
| 文件列表超时 | 文件操作走手机 shell，目录大/存储慢会慢；页面有 15 秒超时和重试，可刷新 |
| 键盘被收起 | v149 已去掉定时 `am start` Activity；确认 helper 是 `adbfs-33` 且手机端脚本是新版（含 `am start-foreground-service`） |
| APK 安装失败 | 检查 APK 完整/签名冲突（先卸载同包旧版）/存储空间；安装页会显示板子返回；确认手机能连板子 8083 |
| 8081 文件服务报错 | 旧版保留功能，当前主文件管理走 8888 helper，可忽略 |
| 板子 16MB 提示 2MB | 当前 release 的 2MB header；可忽略或自行改为 16MB 重新构建 |
| 手机离开热点后 helper 没了 | 正常：60 秒自动卸载；回来重新连无线调试会装回 |

## 8. 安全与许可

- 仅用于**可信局域网**。网页终端没有登录鉴权；任何能访问板子的人都能执行 ADB shell 命令。不要映射到公网，不要长期把 helper 留在他人手机上。
- 手机 helper 是 shell 权限文件服务：可读写 `/sdcard` 等，会写 `Download/esp32adb_helper_debug.log` 诊断日志；退出无线调试会自动卸载。
- 许可证：**MIT + No Capture License 1.1（MITNC-1.1，非 OSI 开源）**。再分发必须保留 `LICENSE` 与 `NOTICE`，并显著署名：

> 本产品基于（或包含源自）ESP32-ADB 无线调试终端开源项目（作者：huashenghong / GitHub: ShengHongHua）开发/修改。
> 原始项目：https://github.com/ShengHongHua/esp32adb-

完整条款、强制署名及 AI 训练排除方声明见仓库的 `LICENSE` 与 `NOTICE`。

---

*ESP32-ADB v149 · helper adbfs-33 · 2027-01-01*
