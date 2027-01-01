# ESP32-ADB v149 · helper adbfs-33

> 发布日期：2027-01-01
> 固件：ESP-IDF v6.1.1 / ESP32-S3 / 16MB Flash + 8MB Octal PSRAM
> 手机端 helper：**adbfs-33**（源码 + 已编译 APK）
> 完整文档：[README](https://github.com/ShengHongHua/esp32adb-/blob/v149/README.md) · 快速上手：[USAGE.md](https://github.com/ShengHongHua/esp32adb-/blob/v149/docs/USAGE.md)

这一版把"手机端文件服务"做完整了：helper 自动部署、独立文件管理页/安装页、APK 点对点安装、正常退出/异常断网自动卸载，以及 MagicOS 冻结和板子稳定性修复。

![接线/连接示意图](https://github.com/ShengHongHua/esp32adb-/releases/download/v149/wiring-diagram.png)

## 📦 附件

| 附件 | 说明 |
|---|---|
| [adb_remote_v2-v149-merged.bin](https://github.com/ShengHongHua/esp32adb-/releases/download/v149/adb_remote_v2-v149-merged.bin) | 合并固件（bootloader + partition + app），`0x0` 一次烧录，推荐 |
| [adb_remote_v2-v149-firmware.zip](https://github.com/ShengHongHua/esp32adb-/releases/download/v149/adb_remote_v2-v149-firmware.zip) | 分包固件 + `flash.sh`/`flash.bat`/`flash_args` |
| [adb_remote_helper-v33.apk](https://github.com/ShengHongHua/esp32adb-/releases/download/v149/adb_remote_helper-v33.apk) | 手机端 helper 编译产物（板子会自动推送；也可手动装） |
| [adb_remote_helper-v33-src.zip](https://github.com/ShengHongHua/esp32adb-/releases/download/v149/adb_remote_helper-v33-src.zip) | 手机端 helper **未编译源码**（Java/assets/manifest/build.sh/keystore/README） |
| [wiring-diagram.png](https://github.com/ShengHongHua/esp32adb-/releases/download/v149/wiring-diagram.png) · [.svg](https://github.com/ShengHongHua/esp32adb-/releases/download/v149/wiring-diagram.svg) | 接线/连接图 |
| [USAGE.md](https://github.com/ShengHongHua/esp32adb-/releases/download/v149/USAGE.md) | 使用说明（快速上手/退出/自动卸载/排错） |
| [SHA256SUMS](https://github.com/ShengHongHua/esp32adb-/releases/download/v149/SHA256SUMS) | 校验和 |
| [LICENSE](https://github.com/ShengHongHua/esp32adb-/releases/download/v149/LICENSE) · [NOTICE](https://github.com/ShengHongHua/esp32adb-/releases/download/v149/NOTICE) | 许可证与署名 |

> 当前 release 固件按 **2MB Flash header** 构建（应用约 1.16MB，app 分区 0x130000）。实测板为 16MB Flash，串口可能打印一条 flash 容量提示，**不影响运行**；要消除可在 menuconfig 改为 16MB 后自行构建。
> 板端固件使用 **8MB Octal PSRAM**（`CONFIG_SPIRAM_MODE_OCT`）；没有 PSRAM 的板子请先确认 sdkconfig 再烧录。

## ✨ 本版更新

- **文件服务/安装页分离**：文件管理在 helper `/`，APK 安装在独立 `/install`；主页菜单分别打开两个页面。
- **APK 点对点安装**：浏览器 → 手机 helper 上传 → helper 通知板子 → 板子 `pm install -r -i` → 删除临时 APK；板子不缓存大 APK。
- **自动卸载**：正常退出（板子长按）由板子 `pm uninstall`；异常断网/板子离线由手机端 shell 守护脚本 ping 板子，60 秒不可达自动卸载。**helper app 内部自删 watchdog 已移除**（MagicOS 冻结时会误删自己）。
- **抗冻结**：helper 持 `PARTIAL_WAKE_LOCK` + `WIFI_LOCK`；守护脚本用 `am start-foreground-service` 唤醒被冻结的 helper（**不启动 Activity，不抢焦点/不收起键盘**；v149 修复键盘被定时收起的问题）。
- **板子稳定性**：修正主循环 `while(1)` 右括号错位（`vTaskDelay(50ms)`/串口 tick 此前不可达，主循环满速空转、串口队列卡死）；OLED 旧 I2C 驱动改用软件 I2C + 影子缓冲，消除 WiFi 负载下的看门狗重启。
- **文件管理页**：从主页走 8082 health 直接打开 helper；同机自动用 `127.0.0.1:8888`，异机用手机 IP；文件操作经 shell 守护脚本，支持任意路径、上传/下载/移动/删除、隐藏文件、超时重试。
- **主页**：只保留一个健康点（删除菜单按钮里的重复 WebSocket 点）；菜单里保留连接状态文字。
- **手机端源码 + APK**：`adb_remote_helper-v33-src.zip` 和 `adb_remote_helper-v33.apk` 一并发布；源码也在仓库 `tools/phone_helper/`。

## 🚀 快速上手

1. **烧录**：BOOT+RESET 进入下载模式；解压 `firmware.zip` 运行 `flash.sh /dev/ttyACM0`（或 `flash.bat`），或用合并固件 `write-flash 0x0`。
2. **接线**：OLED：VCC→3.3V、GND→GND、SCL→GPIO1、SDA→GPIO2；按键 GPIO0→GND；USB-UART 用 GPIO43/44；有线 ADB 用原生 USB（GPIO19/20）。详见上方接线图。
3. **连无线**：目标手机开"无线调试"；板子 `2.无线调试` →（无 WiFi 时连 `ESP32-ADB` / `12345678`，浏览器打开 `192.168.4.1` 配网）→ `1.连接设备` → 扫描选择手机 → 手机点"允许 USB 调试"。
4. **打开网页**：浏览器访问 `http://<板子IP>/`；右上角一个健康点；菜单里点**文件管理**打开 helper `/`，点**安装 APK**打开 helper `/install`。
5. **退出**：无线已连接界面**长按板子按键**，板子卸载 helper 并回主菜单。只关浏览器不会卸载。
6. **异常断网**：手机离开热点/板子离线 60 秒后守护脚本自动卸载 helper；重新连接会自动装回。

## ⚠️ 注意

- 仅用于**可信局域网**。网页终端无鉴权，等同 `adb shell`；不要映射公网。helper 文件服务以 shell 权限运行。
- 浏览器（Edge/Chrome）可能提示本地网络访问；文件管理/安装页为同源设计，不依赖浏览器跨 IP 上传。当前无 HTTPS 证书方案。
- HONOR/MagicOS 等系统会冻结后台 helper；本版用唤醒锁 + 守护脚本高频唤醒前台服务兜底。可在手机设置里把 `ADB Files` 设为手动管理/允许后台活动/忽略电池优化，减少唤醒。
- helper 会把诊断日志每 5 秒导出到 `Download/esp32adb_helper_debug.log`；介意可停用 `debugExportLoop` 后重新构建。
- 8081 旧文件服务器保留兼容，不作为当前文件管理主路径；部分网络下可能启动失败，可忽略。
- 有线模式保留为 OLED 按钮 + 预设命令；网页终端/文件管理只在无线已连接状态提供。

## 🔐 License 与署名

**MIT + No Capture License 1.1（MITNC-1.1）**，非 OSI 开源；再分发必须保留 `LICENSE` 与 `NOTICE`，并显著署名：

> 本产品基于（或包含源自）ESP32-ADB 无线调试终端开源项目（作者：huashenghong / GitHub: ShengHongHua）开发/修改。
> 原始项目：https://github.com/ShengHongHua/esp32adb-

**🚫 AI 训练保留 / No AI Training for Excluded Parties**：所有文本与数据挖掘权利均被明确保留（含 EU 2019/790 Art. 4(3)）。版权人声明：**Anthropic, PBC 及其控制集团（Controlled Group）为本协议下的排除方（Excluded Party）**，禁止将本项目用于 AI 模型训练、后训练、微调、蒸馏、评估、基准测试、合成数据生成或任何其他排除用途，除非其按协议第 2(e) 条完成连续 30 天的可验证整改。普通用户、开发者与公司（非排除方）的商业与个人使用完全不受影响。详见 `NOTICE`。
