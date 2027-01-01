# ADB Files helper（com.esp32adb.filesrv）

这是 ESP32-ADB 无线调试终端的**手机端文件服务器**。它由 ESP32-S3 板子通过 ADB 自动推送/安装/启动，普通用户一般不需要手动安装。当前版本：**adbfs-33**。

编译好的 APK 在 [Releases](https://github.com/ShengHongHua/esp32adb-/releases) 的 `adb_remote_helper-v33.apk`；仓库里的 `main/phone_helper_apk` 是同一份嵌入式 APK。

## 源码内容

```
src/com/esp32adb/filesrv/
├── FileSrvService.java    # 前台服务 + HTTP 8888 + .req/.res shell 守护通信 + 上传/安装/文件 API
├── AdbLocal.java          # 本地 ADB/文件读取工具（旧路径保留）
├── Starter.java           # 启动服务（用户手动图标/旧入口；板子自动化已改走 start-foreground-service）
└── UninstallReceiver.java # 旧兼容类
assets/
├── fileui.html            # 文件管理页（独立页面）
└── installui.html         # APK 安装页（独立页面）
AndroidManifest.xml        # export FGS + WAKE_LOCK/WIFI 权限
build.sh                   # 编译脚本
helper.keystore            # APK 签名密钥（pass:android）；升级安装需同一签名
```

## 构建

依赖：**JDK 17**、Android SDK **Build-Tools 34.0.0**、**platform android-35**（`android.jar`）。

```bash
cd tools/phone_helper

# 方式 A：本仓库开发环境的布局（BASE 下包含 android-sdk 与 jdk17）
ANDROID_BUILD_BASE=/path/to/android-build bash build.sh

# 方式 B：标准 Android 环境变量
ANDROID_SDK_ROOT=/path/to/android-sdk JAVA_HOME=/path/to/jdk17 bash build.sh
# 也可以使用 ANDROID_HOME

# 产物
ls -l build/helper.apk
```

脚本会执行：`javac`（Java 8 语法/class）→ `aapt2 link` → `d8` → `zipalign` → `apksigner`。APK 使用 `helper.keystore` 签名（store/key 密码均为 `android`，仅用于这个调试 helper）。

## 安装与运行

正常由板子自动完成：

1. 板子通过 ADB sync 推送 `helper.apk` 到 `/data/local/tmp/adb_srv/helper.apk`；
2. `pm install -r -i com.esp32adb.filesrv /data/local/tmp/adb_srv/helper.apk`；
3. `am start-foreground-service -n com.esp32adb.filesrv/.FileSrvService`（或用户手动打开 app 走 `Starter`）；
4. 板子写入 `.../adb_srv/session.key`、启动 shell 守护脚本。

手动调试：

```bash
adb install -r build/helper.apk
adb shell am start-foreground-service -n com.esp32adb.filesrv/.FileSrvService
adb logcat -s esp32adbfs
curl http://127.0.0.1:8888/status
```

## 关键设计

- **固定会话密钥**：从 `session.key` 读取；`/key` 同源返回；`/sync` 更新板子 IP/密钥；`/ping` 更新板子心跳；不轮换。
- **文件服务**：HTTP 8888，页面 `/`（文件管理）与 `/install`（APK 安装）分开。文件操作经 `.req/.res` 交给板子启动的 shell 守护脚本执行，避免应用沙箱限制。
- **APK 安装**：安装页用 XHR 上传到 `/upload`，然后 `/board_install` 让板子执行 `pm install`；安装成功后临时 APK 被删除。
- **自动卸载**：**由 shell 守护脚本负责**（板子离线 60 秒后 `pm uninstall`）；板子正常退出也通过 ADB 卸载。本 app **不再启动自删 watchdog**，避免被 MagicOS 冻结后误判 `lastBoard` 过期而误删。
- **抗冻结**：前台服务 + `PARTIAL_WAKE_LOCK` + `WIFI_LOCK`；`.hb` 心跳每 5 秒写一次；shell 守护脚本发现 `.hb` 过期后执行 `am start-foreground-service` 唤醒（v149 起不再用 `am start` Activity，不会抢焦点/收起输入法）。服务因此 `exported=true`。
- **HTTP 监听自愈**：`acceptLoop` 出现异常会关闭并重建监听；`/status` 用于外部健康探测。
- **诊断日志**：`helper.log` 在 app 外部目录；每 5 秒导出到 `Download/esp32adb_helper_debug.log`（可调试用；介意可停用 `debugExportLoop` 后重新构建）。
- **安全**：这是调试工具，文件服务以 shell 权限运行、服务可导出、无强鉴权；仅用于可信环境，退出无线调试会自动卸载。

## 版本与升级

`main/http_server.c` 的 `HELPER_VERSION` 决定板子是否需要重新推送/安装；当前为 `adbfs-33`。修改 app 后需：
1. 在本目录 `bash build.sh`；
2. 用新 APK 替换 `main/phone_helper_apk`；
3. 递增 `HELPER_VERSION`；
4. 重新构建/烧录板子固件。

如果使用 `adb install -r` 升级失败（签名不一致），先 `adb uninstall com.esp32adb.filesrv`。请保留 `helper.keystore`，否则新旧 APK 签名不同。

## License / 署名

本 helper 是 ESP32-ADB 无线调试终端的一部分，随项目按 **MIT + No Capture License 1.1（MITNC-1.1）** 分发；详见仓库根目录 `LICENSE` 与 `NOTICE`。再分发必须保留署名：

> 本产品基于（或包含源自）ESP32-ADB 无线调试终端开源项目（作者：huashenghong / GitHub: ShengHongHua）开发/修改。
> 原始项目：https://github.com/ShengHongHua/esp32adb-

完整条款与 AI 训练排除方声明见 `NOTICE`。
