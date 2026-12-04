# ETOS

**简体中文** · [English](README.en.md)

**为圆屏手表打造的 ESP32-S3 固件与 Lua 应用平台。**

[授权](LICENSE) · 源码公开，仅供非商业学习、开发和测试

| 首次开机表盘 | 启动器 | 快捷面板 |
| :---: | :---: | :---: |
| <img src="docs/screenshots/readme/watch-face.png" width="220" alt="ETOS 首次开机提示连接 Wi-Fi 的表盘"> | <img src="docs/screenshots/readme/launcher.png" width="220" alt="显示设置、应用管理、文件和待机的 ETOS 启动器"> | <img src="docs/screenshots/readme/quick-controls.png" width="220" alt="带有亮度和音量滑块的 ETOS 快捷面板"> |

[实测硬件](#实测硬件) · [系统功能](#系统功能) · [安装到手表](#安装到手表) · [日常使用](#日常使用) · [安装和开发应用](#安装和开发应用) · [授权与分发](#授权与分发)

ETOS 提供中英文界面、圆屏手势和实体按键操作。表盘、启动器与系统服务由 ESP-IDF 固件提供，扩展应用可用 Lua 编写，并通过独立的 `.bpk` 包安装。

## 实测硬件

- **微雪 ESP32-S3-Touch-AMOLED-1.75C**。ETOS 使用的配置为 32 MiB Flash、8 MiB OPI PSRAM 和 466 × 466 圆形 AMOLED 触摸屏。本文的构建与刷机步骤适用于这块板卡。
- **Stopwatch**。这是另一台实测设备的名称，具体板卡型号待补充。

## 系统功能

| 功能 | 可以做什么 |
| --- | --- |
| **表盘与快捷控制** | 选择数字、指针、照片或天气表盘，通过快捷面板调节亮度和音量，在设置中配置息屏、按键、Wi-Fi 和蓝牙。天气数据需要配置和风天气。 |
| **离线工具** | 安装倒计时、番茄钟、秒表、计算器、呼吸放松、水平仪或麦克风频谱。倒计时和番茄钟返回表盘后也能继续计时，到点亮屏提醒。 |
| **文件、照片和音乐** | 用内置的「文件」和「图片」浏览本地内容，通过局域网浏览器导入文件或照片。安装「音乐」后可播放本地 PCM WAV。 |
| **天气与语音** | 在「应用管理」为天气填写地区、API Host 和 API Key，也可以用 [ET 助手](apps/xiaozhi/README.md) 连接小智语音服务。 |
| **更新和恢复** | USB 救援固件支持 A/B 双槽启动。日常更新写入备用槽并试启动，也可以在救援界面手动选槽。 |

| 计算器 | 番茄钟 | 表盘选择 |
| :---: | :---: | :---: |
| <img src="docs/screenshots/migrated-apps/calculator.png" width="220" alt="适配圆屏的 ETOS 计算器键盘"> | <img src="docs/screenshots/migrated-apps/pomodoro.png" width="220" alt="设为 25 分钟专注时段的 ETOS 番茄钟"> | <img src="docs/screenshots/readme/face-picker.png" width="220" alt="ETOS 待机页面中的数字表盘预览"> |

## 安装到手表

准备上述微雪板卡、一根 USB 数据线和 **ESP-IDF v6.0.3**。工具链安装见[设备刷机指南](docs/device-bringup.md#1-安装工具并构建)。从源码构建：

```bash
git clone https://github.com/lemonosagent/etos.git
cd etos
source /path/to/esp-idf/export.sh
tools/prepare-watch.sh
idf.py -C firmware build
```

**第一次安装**时，先确认设备端口和 Flash 容量。从出厂或其他固件切换时，按[备份与首次刷机步骤](docs/device-bringup.md#3-备份与首次刷机)保存该设备的整片 Flash，再擦除设备。初始化会写入引导、救援系统、ETOS 和包含中文字库的 LittleFS。已有 ETOS 手表请使用下方更新流程，旧分区布局见[保数据迁移](docs/device-bringup.md#旧版-etos-保数据迁移)。

```bash
python -m serial.tools.list_ports -v
export WATCH_PORT=/dev/cu.usbmodemXXXX  # 换成手表的实际串口
tools/flash-watch.sh init-flash "$WATCH_PORT"
```

**更新现有 ETOS**时，启动下面的本地网页刷机工具，在桌面 Chrome 或 Edge 打开 `http://127.0.0.1:8765/`，连接手表后选择构建产物 `firmware/build/watch.bin`。也可开机时按住屏幕中央进入救援模式，再运行 `tools/flash-watch.sh app-flash "$WATCH_PORT"`。设备需要已安装支持 USB 更新的救援固件。 [网页更新步骤](docs/device-bringup.md#用浏览器更新-etos) · [救援固件说明](firmware/recovery/README.md)

```bash
python3 -m http.server 8765 --bind 127.0.0.1 --directory tools/web-flash
```

## 日常使用

| 操作 | 执行方式 |
| --- | --- |
| 打开启动器 | 从表盘底边向上滑。默认也可短按 `BOOT`。 |
| 打开快捷面板 | 从顶部边缘向下滑，快速调节亮度和音量。 |
| 回到上一层 | 从屏幕左缘向右滑，或轻点页面上的返回按钮。 |
| 更换表盘 | 打开启动器中的「待机」，左右滑动预览，再点「设为默认待机」。 |
| 亮屏和熄屏 | 默认短按 `PWR`，按键绑定可在「设置 → 系统操作」里修改。 |
| 联网、校时和切换语言 | 在「设置 → 无线网络」连接 2.4 GHz Wi-Fi，表盘会自动校时。固件当前使用 UTC+8。在「设置 → 语言」选择简体中文或 English。 |
| 导入照片 | 在「图片」中选择「导入照片」，用同一网络上的手机或电脑打开表上显示的地址，输入 6 位配对码。 |

## 安装和开发应用

1. 手表与手机或电脑连接同一 Wi-Fi。在手表上打开「应用管理」，在浏览器访问表上显示的地址，输入 **4 位配对码**。
2. 上传 `.bpk` 后，从手表启动器打开应用。支持 ETOS 回调的单文件 `.lua` 也可直接上传。网页安装包上限为 512 KiB，较大的包可走 [USB 安装](docs/runtime-app-guide.md#打包并安装倒计时)。
3. 更新应用时保留同一 `package.id`、增加版本号，并勾选「替换同 ID 的应用」，可保留已保存的应用数据。

试装计算器。安装 Node.js 和 npm 后，在仓库根目录打包，再把生成的 `.bpk` 上传到应用管理网页。

```bash
npm install -g esp-brookesia-toolkit@1.1.0
mkdir -p apps/dist
brookesia pack --source-dir apps/calculator --output apps/dist/watch.app.calculator.bpk
```

自己写应用时，可以从 [倒计时示例](apps/timer/) 的 `manifest.json`、`app/app.lua` 和 `res/` 开始，用 `WatchUI` 复用圆屏控件。天气和小智 需要相应的原生固件服务。 [应用开发指南](docs/runtime-app-guide.md) · [按功能构建固件](docs/firmware-build-profiles.md) · [虚拟手表开发](docs/virtual-watch-development.md)

## 授权与分发

ETOS 原创部分允许为非商业学习、开发、评估或测试而构建、修改和分享，分发时须保留版权声明和许可全文，并标明改动。禁止商业用途和生产部署。OSI 的开源定义要求允许商业使用，因此本项目采用「源码公开」描述这份授权。 [ETOS 非商业测试许可](LICENSE) · [OSI 开源定义](https://opensource.org/osd)

第三方代码和字库适用各自的许可与权利。1.0 首发保留系统、Lua 应用、天气及语音功能，发布的固件源码不包含 AirPlay 接收器。 [字库许可](firmware/main/fonts/LICENSE.txt)

## 项目资料

| 目录 | 资料 |
| --- | --- |
| [`firmware/`](firmware/) | 主固件与板级配置 · [架构](docs/architecture.md) · [救援](firmware/recovery/README.md) |
| [`apps/`](apps/) | Lua 应用源码、清单和资源 |
| [`tools/`](tools/) | 构建、刷机和 USB 工具 |
| [`docs/`](docs/) | [圆屏设计](docs/design-system.md) · [电量与充电](docs/battery-soc-algorithm.md) |
| 硬件 | [微雪板卡资料](https://docs.waveshare.net/ESP32-S3-Touch-AMOLED-1.75C/) · [官方示例源码](https://github.com/waveshareteam/ESP32-S3-Touch-AMOLED-1.75C/tree/9b295b183746e96dad519f47575b787a014b3fec) |
| 第三方材料 | [上游署名与许可](firmware/components/iphone_bridge/README.md) · [字库许可](firmware/main/fonts/LICENSE.txt) |
