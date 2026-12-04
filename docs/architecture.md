# ETOS 架构与代码维护指南

ETOS 运行在微雪 ESP32-S3-Touch-AMOLED-1.75C 上。固件负责启动、设备驱动、表盘、导航和应用服务。Lua 包提供应用界面与业务逻辑。首次烧录、设备配置和恢复见[新设备刷机与初始化](device-bringup.md)，清单、存储 API 和打包见[子应用开发指南](runtime-app-guide.md)。

## 技术基线

| 层级 | 当前基线 |
| --- | --- |
| MCU 与板卡 | ESP32-S3、32 MiB Flash、8 MiB OPI PSRAM。466 × 466 CO5300 AMOLED、CST9217 触摸和 AXP2101 电源管理 |
| 构建 | ESP-IDF 6.0.3，`esp32s3`。板定义 `esp32_s3_touch_amoled_1_75c`，来自 Brookesia HAL Boards 0.8.2 |
| 运行时 | Brookesia System Core 0.8.7、GUI LVGL 0.8.7、Lua Runtime 0.8.3、USB Service 0.8.1。具体解析版本见 [dependencies.lock](../firmware/dependencies.lock) |
| 显示 | LVGL 使用两个各 32 行 RGB565 局部缓冲，合计约 58 KiB。屏幕、触摸和绘制调度复用板级驱动 |
| 音频与无线 | ES7210 输入和 ES8311 输出，固件协调音乐、频谱和语音会话。系统 Wi-Fi STA 负责连接和 SNTP |

板定义基础配置为 16 MB，ETOS 在 [sdkconfig.defaults](../firmware/sdkconfig.defaults) 覆盖为 32 MB 与项目分区表。生成的 `sdkconfig` 是当前实际构建配置。 [微雪硬件文档](https://docs.waveshare.net/ESP32-S3-Touch-AMOLED-1.75C/) · [ESP-IDF 分区表](https://docs.espressif.com/projects/esp-idf/en/v6.0.3/esp32s3/api-guides/partition-tables.html)

## 源码入口

| 要修改的职责 | 入口与边界 |
| --- | --- |
| 启动顺序与设备就绪 | [app_main.cpp](../firmware/main/app_main.cpp) 装配服务、启动显示、初始化 System Core 和 Shell |
| 开机画面 | [shell/boot_cover.cpp](../firmware/main/shell/boot_cover.cpp) 管理启动图、进度环和 LVGL、PSRAM 资源 |
| 应用发现与启动恢复 | [app_index.cpp](../firmware/main/app_index.cpp) 注册内置和已安装包。[app_slots.cpp](../firmware/main/app_slots.cpp) 负责名额、持久名册和启动缓存，[app_storage.cpp](../firmware/main/app_storage.cpp) 负责私有目录迁移与清理 |
| 应用启动与资源回收 | 启动前停止前台应用、释放界面资源并检查可分配内存。工作任务结束后由系统回收。 [app_launch.cpp](../firmware/main/shell/app_launch.cpp) · [worker_task.cpp](../firmware/main/worker_task.cpp) |
| 表盘、启动器与系统设置 | [shell/](../firmware/main/shell/) 管理页面、手势、实体键和刷新。[settings.cpp](../firmware/main/settings.cpp) 管理 NVS 用户偏好、Wi-Fi 和 SNTP |
| 共享 UI | [ui/](../firmware/main/ui/) 提供原生组件、触摸和滚动缓存，`runtime_ui*` 负责解析和渲染 Lua 的页面描述 |
| 系统服务 | [services/](../firmware/main/services/) 处理硬件、后台任务、文件、网页应用管理、天气和语音。公开版本和参数在各服务的 schema 中定义 |
| 板级、打包和上游适配 | [firmware/cmake/](../firmware/cmake/) 管理 Brookesia 编译期适配和初始化烧录。[prepare-watch.sh](../tools/prepare-watch.sh) 生成板级配置 |
| 可交付应用和主机工具 | [apps/](../apps/) 按包维护 `manifest.json`、`app/`、`res/`。[tools/](../tools/) 包含串口烧录与按功能构建工具 |

`dependencies.lock`、`sdkconfig.defaults`、`partitions.csv` 和 `littlefs/` 都是构建输入。 `build/`、`managed_components/`、`components/gen_bmgr_codes/`、`sdkconfig` 和 `apps/dist/` 由工具生成。内置文件、应用管理、照片的 Lua 源码也属于固件构建输入，CMake 把三个包的 manifest、profile 和入口嵌进固件。

## 启动与应用生命周期

```mermaid
flowchart TD
    Services["设备与 ETOS 服务启动"] --> Display["初始化显示并展示开机画面"]
    Display --> Core["System Core 启动与内部存储挂载"]
    Core --> Index["注册内置应用并恢复已安装应用索引"]
    Index --> Shell["创建表盘、事件队列和手势"]
    Shell --> Ready["撤下开机画面并启用应用启动"]
    Ready --> Launch["用户打开应用后创建 Lua VM"]
    Launch --> Stop["退出时释放 VM 和应用界面"]
```

扩展应用索引在首次显示表盘前同步恢复。固件扫描 `/littlefs/apps`，用 NVS 名册和 LittleFS 缓存加速注册。缓存不可用时读包的 manifest 和 profile。卷不可用或目录读取失败会阻止索引就绪，Shell 空闲时约每 5 秒重试。个别包损坏时启动可继续，USB 安装可用于修复。首次升级缺少名册时沿用已有应用，后续索引优先恢复名册里的应用。

启动器保留五个系统 ID。设置和时钟由原生 Shell 提供，文件、应用管理和照片从固件资源装载。正常布局为 4 页、每页 4 格，最多新装 11 个扩展应用，隐藏应用也占名额。同 ID 更新沿用名额，历史超额安装有恢复路径。

Lua 应用按需启动。退到表盘或切换应用时，System Core 适配负责结束回调、回收 VM，`WatchCore` 按应用释放 UI 和服务资源。计时、音乐和镜像接收器共用系统的一个后台名额。前台应用调用 `WatchSystem.RequestBackground` 申请名额，Shell 负责结束原活动并报告切换结果。倒计时以单调时钟计算剩余时间，重开应用时查询托管状态恢复显示。番茄钟和倒计时到期后由 Shell 唤醒屏幕，在非静音状态下由硬件服务循环响铃，直到用户触摸并松开屏幕。 [后台计时接口](runtime-app-guide.md#息屏与后台运行)

### 内存与故障隔离

| 环节 | 系统行为 |
| --- | --- |
| 启动前 | 停止前台应用，获得 LVGL 锁后回收上一页、图片缓存、滚动快照和待机照片，等待媒体任务交还缓冲。检查片内 RAM 至少空闲 24 KiB、最大块 8 KiB，PSRAM 至少空闲 640 KiB、最大块 128 KiB。启动器每 125 ms 重试，最多等待 3 秒 |
| 启动与退出 | 系统任务同步调用把分配失败转为可返回的错误。启动失败撤销界面和 VM，退出回调失败仍执行清理。C++ 异常处理预留 1 KiB |
| 应用运行 | Lua VM 的分配上限为 1 MiB，回调也有指令预算。内存或指令预算失败后安排关闭应用。应用页面渲染抛出异常时，Shell 清理页面并尝试关闭应用 |
| 可回收内存 | 滚动快照检查 PSRAM 余量后才生成。徽章、相册、待机图、天气和语音任务结束后由现有系统任务回收。停止镜像时，接收器的停止方在收到完成信号后回收网络任务 |

此前一次模拟器构建中，8 MiB 物理 PSRAM 约有 2.6 MiB 进入动态堆，其余空间主要映射固件代码与只读数据。该配置在表盘就绪时约有 62–103 KiB 片内 RAM 和 1.57–1.64 MiB PSRAM 空闲。带照片表盘的启动回收曾释放约 690 KiB。排查时通过 `WatchDiagnostics.GetMemoryStats` 同时采集空闲量、最低空闲量和最大连续块，区分容量不足与碎片化。通过 `SystemCore.ListApps` 的 `last_error` 查看系统记录的启动失败原因。 [应用无法打开时的排查步骤](runtime-app-guide.md#排查应用无法打开)

Lua VM、原生服务和驱动共享地址空间。应用预算和任务错误边界能隔离可恢复的分配失败。原生内存破坏和驱动卡住仍可能影响整机。

## 部署、数据与兼容性

USB 和配对后的局域网应用管理网页共用 System Core 安装器。它检查保留 ID、名额与服务约束，并完成暂存、替换和失败恢复。ETOS 在替换完成后同步名册。局域网上传包限制为 512 KiB、最多 128 条目，单项展开不超过 1 MiB、总展开不超过 4 MiB。网页用 HTTP，文件传输和应用管理共享 80 端口，各自只在对应服务开着时对外提供入口。日常在可信局域网配对使用即可。

| 区域 | 归属与升级行为 |
| --- | --- |
| `bootmgr` | 1.375 MiB 的常驻启动和救援系统。开机验证并交接 A/B，必要时停留在 USB 刷机界面 |
| `ota_0`、`ota_1` | 各 6 MiB。日常更新写备用槽，试启动通过后才确认可用 |
| NVS，24 KiB | 设备偏好、Wi-Fi、应用配置凭据和已安装名册分别由相应模块持有。保存的应用密钥随普通固件更新保留，当前配置未启用 NVS 加密 |
| `/littlefs/apps/<id>` | 扩展应用安装目录。包卸载会删除安装目录 |
| `/littlefs/system/app-data/<id>/{data,files,cache}` | 同 ID 更新、卸载后重装可继续使用。ETOS 会在相应私有目录初始化时迁移旧版数据。设置中的清理功能删除已卸载且无磁盘安装包的残留 |
| `/littlefs/pictures`、`/littlefs/system/fonts` | 初始照片与 20、28 px 中文字库随种子镜像烧录。 [USB 更新字库](device-bringup.md#已有设备补装或更新中文字库) |
| LittleFS，18.5 MiB | 安装包、共享文件、缓存和安装暂存共享可用容量。当前实现按共享卷空间工作，逐应用配额仍是待实现项 |

ESP32-S3 二级引导位于 Flash `0x0`。仓库默认分区与实机曾采用的尾置 BootMgr 布局见设备指南。 [默认分区与带 BootMgr 的设备](device-bringup.md#默认分区与带-bootmgr-的设备)

应用通常在 manifest 声明最低可用服务版本。安装时由 Brookesia 按同主版本、同次版本、提供方补丁版本不低于声明的规则校验。改动 Lua 时，优先从包内清单和固件 schema 双向核对。

外置中文字库合计约 1.07 MiB。固件启动时从 LittleFS 载入各档的字形索引到 PSRAM，字形像素按需读取并缓存。完整字库占用数据卷，基础中文字库和数字表盘字体跟随固件镜像。重启后，字库加载器校验并启用经 USB 上传的暂存字库。 [字库加载器](../firmware/main/ui/watch_font_store.cpp)

## 维护风险与验证重点

| 优先级 | 依据与影响 | 变更时的验收 |
| --- | --- | --- |
| 高 · 首次落盘和布局迁移 | LittleFS 禁用挂载失败自动格式化。日常 `flash` 只更新备用系统槽和启动记录。布局迁移前的全量备份用于恢复 | 初始化或迁移后存储已挂载、照片和字库可读。用普通升级验证 Wi-Fi、应用和共享文件仍在 |
| 高 · 固件槽与片内 SRAM | 应用槽余量随构建配置而变。PSRAM XiP 和 mbedTLS 外部内存分配为内部 RAM 腾出空间，显示 DMA、关键任务和无线仍使用内部 SRAM | 查 `idf.py build` 的槽位余量，涉及显示、Wi-Fi、TLS 或音频时采集 `WatchDiagnostics.GetMemoryStats` 的最低空闲值与最大块 |
| 高 · 上游接口耦合 | CMake 适配锁定版本源码，生成文件写入构建目录。适配覆盖存储迁移、安装、Lua 资源、USB 分包、应用状态和生命周期故障处理。 [CMake 适配](../firmware/cmake/) | 组件升级后先构建，检查替换规则及语义，再测旧版数据迁移，USB/网页替换、安装中断、重启与卸载 |
| 中 · 启动索引与 UI 响应 | 首次恢复在表盘前同步执行，扩展包越多，慢路径读盘越多。失败重试在 Shell 循环中执行 | 记录空白、满 11 个扩展和缓存失效时的冷启动时长。用开机日志区分 `Boot cache indexed` 和 `Full scan indexed` |
| 中 · 前台服务与共享硬件 | Shell 掌握全局导航，`WatchCore` 在前台应用停止时清理文件服务和语音。获准后台运行的镜像接收器由 `WatchIPhone` 持有。USB 串口与 USB HID 模式存在切换，麦克风、扬声器与 Wi-Fi 由多个应用共享 | 应用切换和连续退出时检查服务释放、USB 串口重新枚举、音频互斥以及 LAN 端口收回 |

后续拆分可沿现有边界推进。`shell_loop.cpp` 负责事件分发、LVGL 更新和多个后台状态，适合先把互不依赖的行为提取成可验证的单元。`watch_files.cpp` 包含共享卷操作、HTTP 文件传输、照片验证和服务 schema，可以沿 HTTP 与服务层分离。做这两处变更时分别核对 LVGL 锁边界和 HTTP 会话关闭流程。

早期滚动性能记录可供对照。同一段约 240 ms 的固定快划轨迹按 12 ms 周期注入板载显示服务，设置列表从 3 帧提高到 6 帧，平均帧处理耗时从 66 ms 降到 34 ms，最大单帧位移从 84 px 降到 36 px。该数据覆盖绘制和显示提交，本轮整理未重测。

## 验证入口

- 构建、备用槽更新和首次烧录见[设备指南](device-bringup.md)。
- [宿主测试](../firmware/tests/) 包含电量估计、按键状态机、Lua VM 资源、USB 请求历史和小智音频包。电量编译示例见[电量算法文档](battery-soc-algorithm.md#42-主机侧单元测试)，Lua 测试需链接已解析的 Lua 源码。
- 实机重点覆盖冷启动和重启、表盘导航、亮度及休眠、Wi-Fi 校时、应用安装替换及卸载、后台任务恢复。涉及音频或 USB 时再执行该模块的专项回归。 [圆屏设计与交互规范](design-system.md) · [ET助手](../apps/xiaozhi/README.md) · [iPhone Bridge](../firmware/components/iphone_bridge/README.md)
