# 新设备刷机与初始化

适用板型为微雪 **ESP32-S3-Touch-AMOLED-1.75C**，ETOS 配置使用 **32 MiB Flash、8 MiB OPI PSRAM、466 × 466 AMOLED**。准备一根支持数据传输的 USB 线。以下命令以 macOS 和 Bash 或 Zsh 为例。Linux 一般使用 `/dev/ttyACM*`，烧录时显式指定实际端口。 [微雪硬件资料](https://docs.waveshare.net/ESP32-S3-Touch-AMOLED-1.75C/) · [ESP32-S3 串口连接](https://docs.espressif.com/projects/esp-idf/en/v6.0.3/esp32s3/get-started/establish-serial-connection.html)

## 1. 安装工具并构建

已安装 ESP-IDF v6.0.3 时，直接加载现有安装路径的 `export.sh`。新电脑可以将工具链装到以下位置，完成后回到本项目根目录。 [ESP-IDF v6.0.3](https://github.com/espressif/esp-idf/releases/tag/v6.0.3)

```bash
git clone --branch v6.0.3 --recursive https://github.com/espressif/esp-idf.git "$HOME/esp-idf-v6.0.3"
"$HOME/esp-idf-v6.0.3/install.sh" esp32s3
source "$HOME/esp-idf-v6.0.3/export.sh"
idf.py --version
```

```bash
tools/prepare-watch.sh
idf.py -C firmware build
```

`prepare-watch.sh` 在首次准备时下载组件并用 Board Manager 生成 1.75C 板级配置。ESP-IDF 先加载板级默认值，再加载项目的 `firmware/sdkconfig.defaults`。已有的 `firmware/sdkconfig` 含本地选项，若来自其他板型或旧分区方案，先备份该文件再重新构建。移动源码后重新生成板级配置，因为生成清单包含本机路径。

构建结束后核对以下产物及有效配置。写入位置由构建目标从分区表生成，命令无需手填偏移。

```bash
grep -E 'CONFIG_IDF_TARGET=|CONFIG_ESPTOOLPY_FLASHSIZE=|CONFIG_SPIRAM_MODE_OCT=|CONFIG_PARTITION_TABLE_FILENAME=|CONFIG_ESP_SYSTEM_BBPLL_RECALIB' firmware/sdkconfig
idf.py -C firmware/recovery build
ls -lh firmware/build/watch.bin firmware/build/littlefs_data.bin firmware/recovery/build/watch_recovery.bin
```

有效值应包含 `esp32s3`、`32MB`、OPI PSRAM 与 `partitions.csv`，并显示 `# CONFIG_ESP_SYSTEM_BBPLL_RECALIB is not set`。两个工程共用分区表，分别生成 ETOS 和常驻救援镜像。18.5 MiB 的 LittleFS 种子镜像从 `firmware/littlefs/` 生成，包含 20 和 28 px 中文字库。 [仓库分区表](../firmware/partitions.csv)

## 2. 找到端口并确认设备

在插线前后对比端口列表，关闭串口监视器、电脑端伴侣和其他占用该端口的工具。把示例端口替换成实际值。

```bash
python -m serial.tools.list_ports -v
export WATCH_PORT=/dev/cu.usbmodemXXXX
python -m esptool --chip esp32s3 --port "$WATCH_PORT" flash-id
```

核对识别到的芯片为 ESP32-S3、Flash 为 32 MB。刷机连接失败或程序崩溃导致串口消失时，按微雪说明让板子完全断电，再按住 **BOOT** 上电进入下载模式。重新查询端口。手动进入下载模式后，写完松开 BOOT 并断电重启。 [微雪刷机 FAQ](https://docs.waveshare.net/ESP32-S3-Touch-AMOLED-1.75C/FAQ/)

## 3. 备份与首次刷机

空白设备直接执行下面的初始化烧录。出厂设备或从其他固件切换时，先保留**该设备自己的** 32 MiB Flash 备份。备份可能包含个人数据与凭据，请保存在工作区外。

```bash
backup_dir="$(mktemp -d "$HOME/etos-backup.XXXXXX")"
python -m esptool --chip esp32s3 --port "$WATCH_PORT" read-flash 0 ALL "$backup_dir/flash.bin" &&
  test "$(wc -c < "$backup_dir/flash.bin" | tr -d '[:space:]')" -eq 33554432 &&
  (cd "$backup_dir" && shasum -a 256 flash.bin > SHA256SUMS) &&
  printf 'Backup verified by size and hashed at %s\n' "$backup_dir"
```

从出厂或其他固件全新安装 ETOS 时，先确认备份和目标端口，再擦除原有固件、设置和文件。空白设备跳过擦除。已有旧版 ETOS 要保留数据时，使用下方的保数据迁移流程。

```bash
idf.py -C firmware -p "$WATCH_PORT" erase-flash
```

写入 ETOS 固件和 LittleFS 种子镜像。该动作会覆盖 LittleFS 整个卷，供新设备或明确重建存储时使用。

```bash
tools/flash-watch.sh init-flash "$WATCH_PORT"
```

初始化只接受擦除后且分区表为空的设备。脚本写入引导、救援系统、A 槽和 LittleFS，B 槽留空供第一次更新使用。

### 旧版 ETOS 保数据迁移

先构建主系统和救援系统，并用 ESP-IDF Python 安装 `littlefs-python`。这套迁移适用于原先只有 A/B 槽和 18 MiB LittleFS 的 ETOS 布局。迁移程序校验同一设备的整片备份，搬迁 LittleFS 并验证扩容后的镜像。NVS 留在原位置，旧 A 槽的 ETOS 迁入 B，更新版 ETOS 试启动于 A。首次迁移若中断，可用下方的整片恢复命令回到迁移前。

```bash
python tools/watch-layout.py --backup "$backup_dir" --output "$backup_dir/migrated.bin"
python tools/watch-layout.py --backup "$backup_dir" --port "$WATCH_PORT"
```

## 4. 首次启动验收

```bash
idf.py -C firmware -p "$WATCH_PORT" monitor
```

串口若因复位更换编号，重新设置 `WATCH_PORT`。需要完整启动日志时连接监视器后复位设备。核对日志中的 `Flash 33554432 bytes, PSRAM 8388608 bytes`，以及 `Ready: 466x466`、`internal storage /littlefs (mounted)`。用 **Ctrl+]** 退出监视器，释放串口。

- 开机进表盘，点亮和熄屏正常。底边上滑打开启动器，左缘返回，顶部下滑进入快捷面板。检查触摸、亮度、扬声器和电池状态。
- 启动器可见时钟、设置、文件、应用管理、照片五项。可通过图片应用的网页导入上传照片，并在设置的存储页核对容量。
- 启动日志有两条 `WatchFonts: Loaded /littlefs/system/fonts/watch_zh_*.wfnt`。切换中文后查看设置列表和一个中文应用，确认字形完整。
- 如需中文，在设置里切换语言。打开无线网络并连接 2.4 GHz Wi-Fi，确认获取 IPv4，等表盘完成 SNTP 校时。当前固件使用 UTC+8。
- 安装倒计时包后回到表盘，确认计时结束会亮屏并循环响铃，触摸屏幕后停止。检查重启后能重新打开，以及同 ID 升级保留预设。 [子应用打包与安装](runtime-app-guide.md#打包并安装倒计时)

安装 USB 工具后也可用以下命令检查系统响应。日志监视器和 USB CLI 共用同一物理串口。

```bash
brookesia-usb --port "$WATCH_PORT" status
brookesia-usb --port "$WATCH_PORT" call WatchDiagnostics GetState '{}'
```

## 已有设备补装或更新中文字库

手表已能启动且 LittleFS 已挂载时，用 USB 单独更新两份字库。关闭串口监视器，用[子应用指南](runtime-app-guide.md#打包并安装倒计时)中的方式安装 `brookesia-usb`，然后执行以下命令。

```bash
tools/flash-watch.sh install-fonts "$WATCH_PORT"
```

命令将两份字库上传至 `/littlefs/usb/system/fonts/`。全部上传成功后，从手表电源菜单重启。固件验证暂存文件的格式和索引后逐份替换 `/littlefs/system/fonts/` 下的字库，应用、照片、音乐等现有数据随卷保留。上传中断可重跑命令，再统一重启。检查启动日志中的 `Promoted USB font` 和 `Loaded`。缺少可用的外置字库时，系统使用固件里的 20 px 基础字库。

随固件编译的数字表盘字体随 `app-flash` 更新。可通过手表的文件网页导入自己的照片。编辑字形覆盖范围时，先构建以取得 LVGL 的源字体，再在项目根目录执行 `python3 firmware/main/fonts/generate.py`。该命令需要 Node.js 和 npm，生成外置字库和内置基础字库，生成后重新构建即可。 [生成脚本](../firmware/main/fonts/generate.py) · [字库许可](../firmware/main/fonts/LICENSE.txt)

## 日常升级、故障与恢复

### 用浏览器更新 ETOS

网页刷机适用于已安装 ETOS A/B 布局和救援固件的手表。先生成要更新的 `watch.bin`，再从仓库根目录启动本地静态服务。

```bash
python3 -m http.server 8765 --bind 127.0.0.1 --directory tools/web-flash
```

1. 用桌面版 Chrome 或 Edge 打开 [ETOS 网页刷机](http://127.0.0.1:8765/)。用 USB 数据线连接手表，关闭串口监视器及其他占用串口的程序。
2. 点「连接手表」并选中对应串口。网页会请求手表进入救援模式。如果自动重连失败，等救援画面出现后再点一次「连接手表」。也可以重启手表，在开机时按住屏幕中央进入救援模式。
3. 选择构建生成的独立 `watch.bin`，例如 `firmware/build/watch.bin` 或[构建配置目录](firmware-build-profiles.md#构建目录与配置隔离)中的同名文件。点「开始更新」。固件由浏览器直接通过 USB 发给手表，手表选择备用槽、校验镜像并试启动。更新后在手表上确认表盘正常显示。

### 命令行升级与恢复

| 场景 | 操作 |
| --- | --- |
| 已装支持 USB 升级的 BootMgr，更新应用固件 | `tools/flash-watch.sh app-flash "$WATCH_PORT"` 或 `flash`，由救援固件写入备用槽并试启动。 |
| 手动选系统或救援 | 开机时按住触摸屏中央，或从 ETOS 调用 `WatchSystem.RestartToRecovery`。[救援固件使用说明](../firmware/recovery/README.md) |
| 当前设备缺少外置中文字库 | `tools/flash-watch.sh install-fonts "$WATCH_PORT"`，完成后重启加载。 |
| 已擦除的设备首次安装 | `tools/flash-watch.sh init-flash "$WATCH_PORT"`，写入含 LittleFS 的新布局。 |
| ETOS 启动但 LittleFS 挂载失败 | 确认初始化是否写入种子镜像。已有数据时先备份并核对分区布局，确认可以清空后再执行初始化。固件关闭了挂载失败时自动格式化。 |
| 复位后 USB 串口仍列出但没有响应 | 检查当前镜像是否关闭启动时 BBPLL 重校准，按下方步骤验证 USB 通信。 [复位后 USB 无响应](#复位后-usb-无响应) |
| 回退到原来的固件和数据 | 校验同一设备的完整备份后从 `0x0` 恢复。恢复会覆盖当前 ETOS 和数据。 [从全量备份恢复](#从全量备份恢复) |

### 默认分区与带 BootMgr 的设备

两种布局的 ESP32-S3 二级引导都位于 `0x0`，分区表位于 `0x8000`。BootMgr 是 `app/factory` 类型的恢复应用。当前仓库默认把 BootMgr 放在 A/B 槽之前。先前实机迁移使用尾置 BootMgr，地址见下表。新设备初始化使用仓库默认布局。 [仓库分区表](../firmware/partitions.csv)

| 区域 | 仓库默认布局 | 已迁移的 BootMgr 布局 |
| --- | --- | --- |
| NVS | `0x9000`，24 KiB | `0x9000`，24 KiB |
| OTA 启动选择（`otadata`） | `0xF000`，8 KiB | `0xF000`，8 KiB |
| PHY 初始化数据 | `0x11000`，4 KiB | `0x11000`，4 KiB |
| `ota_0`（A） | `0x180000`，6 MiB | `0x20000`，6 MiB |
| `ota_1`（B） | `0x780000`，6 MiB | `0x620000`，6 MiB |
| `littlefs_data` | `0xD80000`，18.5 MiB | `0xC20000`，18.5 MiB |
| BootMgr（`app/factory`） | `0x20000`，1.375 MiB | `0x1EA0000`，1.375 MiB |

日常更新由设备上的 BootMgr 选择备用槽，主机发送独立 `watch.bin`。在尾置 BootMgr 的设备上，先进入救援模式，通过 `tools/watch-recovery.py` 的 `status` 命令确认支持 `RECOVERY/1`。ESP-IDF 构建输出里的裸烧录命令可能按 `app/factory` 地址写入主镜像，覆盖 BootMgr。项目已在 `idf.py` 中拦截该操作。 [救援固件使用说明](../firmware/recovery/README.md)

需要改布局且保留数据时，在下载模式备份并校验同一设备最新的完整 Flash。从备份按旧表提取各分区镜像，按新表写入并校验两个应用槽、LittleFS 和 BootMgr，最后更新分区表。重启后验证系统启动、LittleFS 挂载与 USB 诊断。 [从全量备份恢复](#从全量备份恢复)

### 复位后 USB 无响应

ESP-IDF 6.0.3 的二级引导已校准 BBPLL。应用接管时再次校准会中断 USB Serial/JTAG 时钟，macOS 有时仍列出 `/dev/cu.usbmodem*`。项目默认关闭 `CONFIG_ESP_SYSTEM_BBPLL_RECALIB`。旧的 `sdkconfig` 可能保留原值。普通构建可在 `idf.py -C firmware menuconfig` 中搜索并关闭 `Re-calibration BBPLL at startup`。按功能构建时，重新运行 `tools/build-watch.py` 生成配置，再用烧录脚本更新。烧录后连续复位，用 `WatchDiagnostics.GetState` 确认每次都能返回。 [项目默认配置](../firmware/sdkconfig.defaults) · [按功能构建固件](firmware-build-profiles.md)

诊断时先退出串口监视器和伴侣程序，重新插拔 USB 后刷新端口列表，再运行 `brookesia-usb --port "$WATCH_PORT" call WatchDiagnostics GetState '{}'`。若应用侧仍无法连接，按 BOOT 流程进入下载模式，再用 `flash-id` 确认 ROM 下载口可以通信。 [找端口并确认设备](#2-找到端口并确认设备)

### 从全量备份恢复

恢复自己的全量备份前，先把 `backup_dir` 设置为实际备份目录并再次核对端口。普通开发板使用以下命令。设备启用了 Flash 加密或安全启动时，按相应的 ESP-IDF 安全配置处理。

```bash
(cd "$backup_dir" && shasum -a 256 -c SHA256SUMS) &&
  python -m esptool --chip esp32s3 --port "$WATCH_PORT" write-flash 0x0 "$backup_dir/flash.bin"
```

也可以使用微雪为同型号提供的出厂测试镜像恢复演示环境。出厂测试镜像和 ETOS 的分区布局不同，按镜像提供方的说明恢复。 [微雪出厂镜像与烧录说明](https://docs.waveshare.net/ESP32-S3-Touch-AMOLED-1.75C/Firmware-Flashing/)
