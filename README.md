# ESP32-ADB 无线调试终端

一个基于 **ESP32-S3** 的便携式安卓设备调试终端：不依赖电脑，通过 USB Host 直连或 WiFi 无线，独立完成 ADB 调试、文件传输、按键模拟与截屏录屏。

> A portable Android debugging terminal built on ESP32-S3. No PC required — perform ADB debugging, file transfer, key injection and screen capture over USB Host or WiFi, all from a pocket-sized device with OLED display and single-button interaction.

## ✨ 核心特性 / Features

| 特性 | 说明 |
|------|------|
| 🔌 USB Host ADB | ESP32-S3 原生 USB OTG 作 Host，直接挂载安卓设备跑完整 ADB 协议（RSA 握手、密钥管理） |
| 📡 无线调试 | WiFi STA 直连安卓设备 adbd（TCP），双方全程免数据线 |
| 🖥️ 独立交互 | OLED 屏 + 按键状态机，菜单驱动，脱离电脑独立工作 |
| 🌐 零门槛配网 | 自带 AP 热点 + DNS captive portal，手机连上热点自动弹出配置页 |
| 🔐 会话密钥轮换 | 调试会话密钥定时轮换，旧密钥即时失效，防止通道被长期滥用 |
| 📁 文件中转 | 8081 端口 HTTP 文件服务器，手机/电脑无线上传下载，密钥校验 |
| ⌨️ 按键注入 | 通过 ADB input 命令向目标设备模拟按键/文本 |
| 📸 截屏录屏 | 一条命令拉取目标设备截屏或录屏 |

## 🧩 硬件要求 / Hardware

- ESP32-S3 开发板（需带 USB OTG 口，Flash ≥ 2MB）
- SSD1306 OLED 显示屏（I2C，128×64）
- 轻触按键 ×1（GPIO 输入，低电平有效）
- USB-A 转 USB-C/OTG 线（有线调试时连接安卓设备）
引脚定义见 `main/ssd1306.h` 与 `main/btn.h`。

## 🛠️ 编译 / Build

依赖 **ESP-IDF v6.1**：

```bash
# 1. 安装 ESP-IDF v6.1（参考官方文档）
# 2. 克隆本仓库后：
cd adb_remote_v2
idf.py set-target esp32s3
idf.py build
idf.py -p /dev/ttyACM0 flash
```

## 📖 使用说明 / Usage

1. 上电后显示主菜单，短按切换选项，长按进入；
2. **有线调试**：选择有线模式 → USB 线连接安卓设备（开启 USB 调试）→ 握手成功后短按执行已配置命令；
3. **无线调试**：选择无线模式 → 首次使用会启动 `ESP32-ADB` 热点（默认密码 `12345678`）→ 手机连上后自动弹出配置页 → 填写目标设备信息后自动建立无线 ADB 连接；
4. 文件传输：浏览器访问 `http://<设备IP>:8081`，携带页面提供的密钥访问。

## ⚠️ 已知限制 / Limitations

- USB Full-Speed（12Mbps），大文件传输速度有限；
- WiFi 仅 2.4GHz，无线调试受环境干扰影响；
- 不支持视频投屏（无解码能力与带宽）。

## 📄 License

MIT + No Capture License 1.1（MITNC-1.1，见 [LICENSE](LICENSE) 与 [NOTICE](NOTICE)）。
SPDX-License-Identifier: LicenseRef-MITNC-1.1。Source-Available License（非 OSI 开源）。

**⚠️ 强制署名 / Mandatory Attribution**：无论商用还是个人使用，无论完整使用、部分引用还是修改后使用，都必须在您的产品、文档或分发材料的显著位置明确标注：

> 本产品基于（或包含源自）ESP32-ADB 无线调试终端开源项目（作者：huashenghong / GitHub: ShengHongHua）开发/修改。
> 原始项目：https://github.com/ShengHongHua/esp32adb-

**🚫 AI 训练保留 / No AI Training for Excluded Parties**：所有文本与数据挖掘权利均被明确保留（含 EU 2019/790 Art. 4(3)）。版权人特此声明：**Anthropic, PBC 及其控制集团（Controlled Group）为本协议下的排除方（Excluded Party）**，禁止将本项目用于 AI 模型训练、后训练、微调、蒸馏、评估、基准测试、合成数据生成或任何其他排除用途，除非其按协议第 2(e) 条完成连续 30 天的可验证整改。普通用户、开发者与公司（非排除方）的商业与个人使用完全不受影响。

详见 NOTICE 文件。依据 MITNC-1.1 第 1 条，再分发必须保留 LICENSE 与 NOTICE。

## 📦 固件下载 / Releases

预编译固件见 [Releases 页面](https://github.com/ShengHongHua/esp32adb-/releases)，下载后按包内说明烧录。
