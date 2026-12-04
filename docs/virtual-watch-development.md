# ETOS 虚拟手表开发与测试

虚拟手表在 Apple Silicon Mac 上使用乐鑫 `esp-emu` 1.2.0 运行 ESP32-S3 版 ETOS。Python 板级模型通过 TCP 协同仿真提供 466 × 466 圆屏、触摸、PWR／BOOT、I²C 设备和 I²S 音频。可以在浏览器里调试表盘、启动器、Lua 应用和应用管理网页。 [乐鑫 esp-emu 1.2.0](https://github.com/espressif/esp-emulator/releases/tag/v1.2.0)

## 打开或启动虚拟手表

从仓库根目录执行命令。实例已运行时，直接打开[虚拟手表](http://127.0.0.1:6010/)。也可以查看帧更新、亮度、触摸计数和虚拟 Wi-Fi 状态。

```bash
curl -fsS http://127.0.0.1:6010/status | python3 -m json.tool
```

没有运行实例时，用现有的持久化入口前台启动。启动日志输出到当前终端。

```bash
firmware/build/qemu/run-etos-persistent.sh
```

这个入口从 `device-apps-portal-run` 读取种子实例目录，首跑使用其中的 `flash.bin`。之后会优先读取 `firmware/build/qemu/portal-state/flash.bin`，保留 Flash 里的应用、设置和文件。用 **Ctrl+C** 正常退出并等待 `Saved simulator Flash to …`；如果从后台启动，对确认过的 `etos_board.py` 进程发送 `SIGTERM` 并检查同一条日志。持久化镜像仅在模拟器成功退出后写回。需要回到种子状态时，先退出，再将持久化的 `flash.bin` 改名备份。

直接用 `run-etos-board.sh` 启动时，需要带 `--state-image` 才会保存本次 Flash 写入。测试应用升级或设置持久化前，先确认实例的启动参数。

通过网页用鼠标拖动模拟滑动。黑屏时短按 **PWR**，亮屏后可从底部上滑打开启动器、从左缘滑动返回。浏览器标签页隐藏后，模拟器在没有帧请求、触摸或应用管理请求时默认约 30 秒暂停。回到前台并恢复取帧后继续运行。测试长计时、息屏或后台任务时，可在启动命令末尾加 `--idle-pause 0`。

## 安装与回归 Lua 应用

1. 在模拟器网页勾选 **Wi-Fi**，等状态连上 `ETOS-Sim`。
2. 在虚拟表的启动器打开「应用管理」并启用，保持页面显示。右侧浏览器面板会加载管理页，输入表上显示的 4 位配对码。
3. 用 Brookesia Toolkit 打包。首次安装 Toolkit 的命令见[子应用开发指南](runtime-app-guide.md#打包并安装倒计时)。以计算器为例：

   ```bash
   mkdir -p apps/dist
   brookesia pack --source-dir apps/calculator --output apps/dist/watch.app.calculator.bpk
   ```

4. 在「安装应用」里上传 `.bpk`。管理页也接受单文件 ETOS `.lua`，上限为 512 KiB。更新同一应用时保留 manifest 的 `package.id`，递增版本，并勾选「替换同 ID 的应用」。
5. 在启动器打开应用，检查圆屏排版、触摸和返回行为。涉及持久化的改动，先写入测试数据，再验证退出重开、同 ID 更新，以及正常停止模拟器后重启。

虚拟手表现有镜像可能早于工作区里的应用版本。安装提示缺少服务或版本不满足时，对照应用清单与模拟器固件的服务版本，先更新模拟器固件。

## 修改并构建模拟器固件

本机模拟器目录为 `firmware/build/qemu/`，其中的源码、脚本、镜像和运行状态都由 `.gitignore` 忽略。新克隆的仓库需要从现有环境的备份恢复本地板级脚本和模拟器源码。清理构建目录前，把要保留的文件备份到 `firmware/build/` 之外。

| 本地路径（相对于 `firmware/build/qemu/`） | 用途 |
| --- | --- |
| `run-etos-32m.sh`、`run-etos-board.sh`、`run-etos-persistent.sh` | 芯片、外设模型和持久化启动入口 |
| `board-support/` | Python 外设模型、浏览器镜像页和应用管理转发 |
| `official-esp-emu/` | 官方发布的 `esp-emu` 二进制和校验文件 |
| `source/firmware/`、`sdkconfig-wifi`、`dependencies-wifi.lock` | 模拟器固件源码副本、ESP-IDF 配置和依赖锁 |
| `wifi-guest/` | 该配置的构建产物，包括 `watch.bin`、`watch.elf`、`littlefs_data.bin` 和 `init-flash_args` |
| `device-apps-portal-run`、它指向的实例目录、`portal-state/` | 种子镜像位置与持久化状态。移动工程后检查指针文件中的绝对路径 |

源码副本的 `main/shell/shell_loop.cpp` 将浏览器 Wi-Fi 开关接到固件，`main/services/config_portal.cpp` 允许本机模拟器页面嵌入应用管理。把要测试的仓库改动合并进副本时保留这两处适配。真机版本继续使用仓库根目录的 `firmware/` 构建。

加载本机 ESP-IDF v6.0.3，在独立目录构建现有源码副本。迁移目录后需要重新生成板级配置，可在 `source/` 下执行其 `tools/prepare-watch.sh`。新建工具链可参照[设备指南](device-bringup.md#1-安装工具并构建)。

```bash
source "$HOME/.espressif/etos-export.sh"
sim_dir="$PWD/firmware/build/qemu"
sim_run="$(mktemp -d "$sim_dir/dev.XXXXXX")"
cp "$sim_dir/sdkconfig-wifi" "$sim_run/sdkconfig"
cp "$sim_dir/dependencies-wifi.lock" "$sim_run/dependencies.lock"
idf.py -C "$sim_dir/source/firmware" -B "$sim_run/build" \
  -D "SDKCONFIG=$sim_run/sdkconfig" \
  -D "WATCH_DEPENDENCIES_LOCK=$sim_run/dependencies.lock" build
```

使用生成的 `init-flash_args` 合并引导、分区表、OTA 初始数据、应用和 LittleFS 种子，填充到 32 MiB。每次新建测试目录，保持已有实例及其持久化镜像可供回退。

```bash
(
  cd "$sim_run/build" &&
    python -m esptool --chip esp32s3 merge-bin --pad-to-size 32MB \
      -o "$sim_run/seed.bin" @init-flash_args
)
test "$(wc -c < "$sim_run/seed.bin" | tr -d '[:space:]')" -eq 33554432
```

合并成功后，结束占用应用管理端口的实例，再用同次构建的 ELF 启动新实例。再次用相同的 `sim_run` 路径启动可接着使用上次写回的 Flash。

```bash
"$sim_dir/run-etos-board.sh" --portal \
  --flash "$sim_run/seed.bin" --state-image "$sim_run/flash.bin" \
  --elf "$sim_run/build/watch.elf" --speaker "$sim_run/speaker.wav"
```

日志应显示 `Flash 33554432 bytes, PSRAM 8388608 bytes`、`Ready: 466x466` 和 `internal storage /littlefs (mounted)`。新合并镜像使用本次构建生成的 LittleFS，额外应用可通过管理页重新安装。

## 排查与验收

| 现象或测试目标 | 检查方式 |
| --- | --- |
| `6010` 网页打不开或启动提示端口占用 | 用 `lsof -nP -iTCP -sTCP:LISTEN` 核对本机 `6010`（屏幕）、`6000`（协同仿真）、`59440`（应用管理面板）、`59439`（转发到客体 HTTP）。带 `--portal` 的实例固定使用 `6010`、`59440` 和 `59439`。只测屏幕和触摸时可省略 `--portal`，用 `--http-port` 和 `--cosim-port` 指定独立端口。 |
| 应用管理面板空白 | 先勾选左侧 Wi-Fi，再在虚拟表上打开并启用「应用管理」。`curl -fsS http://127.0.0.1:6010/portal` 返回的 `url` 有地址时，转发已就绪。 |
| 圆屏黑屏 | 短按 **PWR**，查看 `/status` 的 `brightness` 与 `updates`，再对照启动日志中的 `Ready: 466x466`。 |
| 应用或设置重启后消失 | 确认使用了 `--state-image`，退出时有 `Saved simulator Flash to …` 日志，重启使用同一个持久化路径。 |
| 音频管线 | 用 `--mic` 注入 16 kHz、16 位、双声道 PCM WAV，用 `--speaker` 指定扬声器采集文件。持久化入口默认从 `etos-virtual-mic-test.wav` 回放，输出到 `portal-state/speaker.wav`。 |

真实供电与充电、休眠功耗和唤醒时序、屏幕观感、麦克风与扬声器效果、USB／BLE 和真实 Wi-Fi 环境用实机验收。 [新设备刷机与初始化](device-bringup.md)
