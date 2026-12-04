# ETOS 启动与救援固件

独立的 ESP-IDF 6.0.3 项目，适用 ESP32-S3-Touch-AMOLED-1.75C。固件直接驱动显示和触摸，在屏幕上显示 A/B 槽状态。先点可用槽，再点屏幕上的启动按钮确认重启。USB 支持查看状态、写入 ETOS 镜像、重启进指定槽，以及只读导出 LittleFS。

## 构建

从仓库根目录执行。构建会检查镜像是否小于或等于 1.375 MiB。

```bash
idf.py -C firmware/recovery build
```

输出为 `firmware/recovery/build/watch_recovery.bin`。正式布局把它放在 `bootmgr`，与 ETOS 共用 [分区表](../partitions.csv)。开机先运行救援系统；正常情况下自动选槽并重启交接。有明确救援请求或没有可启动系统时，停在救援页。日常写入通过 USB 救援系统进行，裸 `idf.py flash` 会被拦截。

A/B 同时可用时自动启动标有 `DEFAULT` 的槽。需要切换时，开机按住屏幕中央，或者从 ETOS 发出救援请求。点选槽位并确认会把它设为默认并启动；USB 的 `once` 可以只启动这一次。

A/B 槽可分别给当前镜像命名。连接网页刷机后，在对应槽输入名称并保存，也可使用下方的 USB 命令。名称最多 24 个字符，支持英文字母、数字、空格、点、短横线和下划线。名称保存在 NVS 中，重启后恢复。未命名、清空名称或换成不同镜像时，救援屏幕显示镜像标识。 [网页刷机](../../docs/device-bringup.md#用浏览器更新-etos)

新镜像只试启动一次。ETOS 启动时使用 RTC 硬件看门狗，待显示、LittleFS 和主界面通过检查后才确认试启动。已确认过的镜像连续两次在启动阶段崩溃、遇到看门狗复位或自检失败时会暂停自动启动。故障记录跟随镜像标识。有共同的存储错误时，救援固件只读探测 LittleFS，确认挂载失败便停在救援页，USB 仍可导出数据。旧版 ETOS 继续支持原有镜像校验和 ESP-IDF 试启动回滚；要采集完整的启动记录，需要配套升级引导、救援和 ETOS。

## USB 操作

连接 USB 并启动救援固件后，使用 ESP-IDF 的 Python 或安装了 pyserial 的环境执行。

```bash
python tools/watch-recovery.py --port "$WATCH_PORT" status
python tools/watch-recovery.py --port "$WATCH_PORT" names
python tools/watch-recovery.py --port "$WATCH_PORT" rename A "Stable"
python tools/watch-recovery.py --port "$WATCH_PORT" rename B "Jump test"
python tools/watch-recovery.py --port "$WATCH_PORT" health
python tools/watch-recovery.py --port "$WATCH_PORT" boot A
python tools/watch-recovery.py --port "$WATCH_PORT" once B
python tools/watch-recovery.py --port "$WATCH_PORT" flash auto firmware/build/watch.bin
python tools/watch-recovery.py --port "$WATCH_PORT" boot default
python tools/watch-recovery.py --port "$WATCH_PORT" backup littlefs.bin --size 19398656
```

备份大小以 `status` 的 `littlefs` 字段为准。刷机只接受独立的 ETOS 应用镜像，`auto` 保留当前可启动槽。刷完校验后，`boot default` 启动新选中的槽。主系统提供 USB 调用 `WatchSystem.RestartToRecovery`，下次开机暂留救援页。

`rename B` 清空 B 槽的名称。
