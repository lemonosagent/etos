# 子应用开发指南

手表通过 ESP-Brookesia System Core 安装和运行 Lua 应用。应用可以用 `WatchUI` 直接使用手表的原生组件，也可以用 JSON 和 `SystemGui` 描述自己的布局。两种界面都可通过 `SystemTimer` 安排回调、通过 `SystemCore` 访问应用私有存储。仓库的 [Timer 应用](../apps/timer/) 包含可打包的 manifest、Lua 入口和界面资源。

## 声明系统服务

要使用底部导航、亮度、音量、实体键事件或[无线接口](#应用联网与蓝牙)，在应用的 `manifest.json` 中声明 `WatchSystem`。已有其他服务时，把此项追加到 `services`。

```json
{
  "package": {
    "id": "example.watch.controls",
    "name": {"en": "Controls"},
    "version": "1.0.0",
    "systems": ["core"]
  },
  "runtime": {"type": "Lua", "entry": "app/app.lua", "resource_dir": "res"},
  "services": [{"name": "WatchSystem", "version": "1.0.0"}]
}
```

在 `brookesia_app.on_start` 中用 `brookesia.start_service("WatchSystem")` 获取句柄。用 `brookesia.call_function(handle, name, params_json)` 调用，可用 `watch_json.decode` 将返回的 JSON 字符串转为 Lua 表。`success` 表示调用结果，查询结果在 `data` 中，失败原因在 `error` 中。亮度和音量请求在系统 UI 线程执行，可在稍后的回调中调用 `GetControls` 读取更新后的状态。

| 接口 | JSON 参数 | 行为 |
| --- | --- | --- |
| `GetControls` | `{}` | 返回 `brightness`、`volume`、`speaker_available`、生效的 `bottom_mode`、`language`（`zh-CN` 或 `en`）和 `power_mode`。亮度为亮屏时使用的值。 |
| `SetBrightness` | `{"Percent":70}` | 设置全局亮度，整数范围 5–100。亮屏后继续使用此亮度。 |
| `SetVolume` | `{"Percent":40}` | 设置全局音量，整数范围 0–100。0 为静音，由系统应用到扬声器。 |
| `SetBottomMode` | `{"Mode":"hidden"}` | 仅在此应用拥有前台应用界面时覆盖底部短横线和手势。 |
| `OpenLauncher` | `{}` | 关闭调用它的前台应用，并返回应用菜单。若使用 `disabled`，可把此接口接到应用内退出控件。 |
| `RequestBackground` | `{"Kind":"timer"}` / `{"Kind":"audio"}` / `{"Kind":"receiver"}` | **（WatchSystem 1.0.4）** 前台应用在用户启动活动时申请唯一后台名额。返回 `granted: true` 时可启动。返回 `granted: false` 时等待 `BackgroundDecision` 事件，确认 `owner` 是本应用且 `proceed: true` 后再启动。 |
| `SetBackgroundTask` | `{"Kind":"timer","Label":"倒计时","RemainingMs":120000,"DurationMs":120000,"DoneText":"计时结束","Color":"accent"}` 或 `{"Kind":"audio","Label":"Neon Drift","Color":"purple"}` | 启动原生计时，或将当前播放登记为后台任务。退出后固件继续托管。计时到期后由固件唤醒屏幕并处理提醒。 |
| `ClearBackgroundTask` | `{"Kind":"timer"}` / `{"Kind":"audio"}` / `{"Kind":"all"}` | 应用在用户暂停、取消或重置时撤销托管。计时自然结束由固件处理，重新开始时调用 `SetBackgroundTask`。 |
| `GetBackgroundTask` | `{"Kind":"timer"}` / `{"Kind":"audio"}` | 应用可查询自己托管的计时。WatchSystem 1.0.3 起，计时还返回 `completed` 和单调时钟的 `deadline_ms`，用于恢复到期状态和显示剩余时间。 |
| `SetStandbyMode` | `{"Mode":"dimmed"}`、`{"Mode":"background"}` 或 `{"Mode":"default"}` | **（WatchSystem 1.0.2）** 为当前应用申请近黑屏、黑屏运行或恢复系统默认息屏。用户在应用管理中选择的模式优先生效。 |

亮度和音量与「设置」及下拉快捷面板共用同一配置，设备应用成功后保存到 NVS。应用把这些调用绑定到用户明确的操作即可。按键绑定、电源菜单和关机动作由系统设置统一管理。

## 息屏与后台运行

番茄钟、倒计时和音乐在启动活动前申请同一个后台名额。如果已有活动，系统先结束它，再允许新活动启动，并提示结束了哪个应用。可点表盘上的后台活动胶囊，或打开「设置 → 后台活动」，查看、打开或手动结束当前活动。

番茄钟和倒计时到期后自动亮屏。系统音量高于 0 时循环响铃，触摸屏幕任意位置并松手即可停止。响铃期间暂停自动息屏，提醒条在约 8 秒后收起，声音会继续播放。提醒条可见时，点它可同时停止响铃并打开对应应用。

默认息屏后进入轻睡眠，触摸屏幕或按右上角 PWR 键可唤醒。黑屏满 30 分钟后进入深睡眠，按 PWR 键重新启动到表盘。轻睡眠暂时关闭 Wi-Fi，唤醒后按原配置重连。原生计时可定时结束轻睡眠并推迟深睡眠。USB 数据连接、运行中的应用管理或文件传输服务和后台音频会让设备保持黑屏运行。

需要近黑屏或黑屏运行的应用可在 `manifest.json` 的 `settings.fields` 添加 `{"key":"standby_mode","label":"息屏模式","type":"standby"}`。选择「由应用申请」时，应用可用 `SetStandbyMode` 申请近黑屏。近黑屏以低亮度保留应用界面，触摸或 PWR 键可恢复亮度。通用 Lua 应用需要用户在「应用管理」网页中选择「黑屏后台运行」才能在息屏后继续工作，退出应用时 Lua VM 仍会释放。



## 应用联网与蓝牙

需要连接已保存的 Wi‑Fi 时，应用通过 `WatchSystem` 通知 ETOS。系统负责选网、连接、处理失败和回收临时连接。应用查询结果，再调用天气、语音或文件传输等业务服务。manifest 的 `services` 用来声明接口版本，使用 Wi‑Fi 联网通知接口时填写 `{"name":"WatchSystem","version":"1.0.7"}`。已有 `WatchSystem` 条目时，更新该条目的版本。应用可以直接发送联网通知，无需在「应用管理」预先授权。

### 连接已保存的 Wi‑Fi（WatchSystem 1.0.7）

| 接口 | JSON 参数 | 行为 |
| --- | --- | --- |
| `GetWiFiState` | `{}` | 返回 `enabled`、`connected`、`connecting` 和 `state`。手表取得 Wi‑Fi 地址后，`connected` 为 `true`，应用可开始访问局域网。云端服务仍可能因 DNS、TLS 或服务端错误失败。 |
| `RequestWiFiConnection` | `{}` | 在 `on_start` 或亮屏前台通知系统需要联网。系统异步尝试最近使用的已保存网络一次，复用已有连接或正在进行的连接，同一次打开应用期间合并重复通知。`success: true` 表示系统已收到通知。 |

| `state` | 应用怎么处理 |
| --- | --- |
| `connected` | 继续启动依赖网络的功能。 |
| `connecting` | 显示连接中，在定时回调中继续查询。 |
| `disabled`、`disconnected` | 需要联网时申请一次，然后在后续回调查询。请求刚入队时仍可能读到这两个值。 |
| `no_saved_network` | 请用户在「设置 → 无线网络」连接并保存网络。 |
| `hotspot`、`busy` | 当前处于系统热点模式，或无线正被扫描、临时热点占用。提示用户检查当前无线活动。 |
| `authentication_failed`、`timeout`、`failed` | 提示检查密码、信号或无线设置。有缓存或离线功能时继续显示。 |

Wi‑Fi 原先关闭时，系统可临时开启，连接失败、应用离开前台或系统休眠时回收。用户原有的开关偏好保留。

从 WatchSystem 1.0.8 起，Lua 可以用 `require("watch_wifi")` 复用等待逻辑。`wifi.request(system, on_ready, on_error)` 查询现有连接，按需通知系统，连接就绪后运行 `on_ready`，失败时将状态传给 `on_error`。在 `brookesia_app.on_timer(_, name)` 调用 `wifi.on_timer(name)`，返回 `true` 表示已处理这个定时回调。`wifi.pending()` 可用于显示等待状态，`wifi.message(state, is_chinese)` 返回提示，`wifi.cancel()` 只取消应用的等待回调。声明依赖 `WatchSystem 1.0.8` 即可使用此模块。

下面的 Lua 入口在启动时申请一次，每 500 毫秒查一次状态，最多等 12 秒。把 `report` 中连接就绪的分支替换成应用实际的联网操作。文件浏览、照片查看等离线可用的应用，把这段启动逻辑放到用户选择上传或传输的动作里。

```lua
brookesia_app = {}
local system, timer, timer_id, checks

local function call(service, name, params)
    local raw = brookesia.call_function(service, name, params or "{}")
    return type(raw) == "string" and watch_json.decode(raw) or {}
end

local function stop_waiting()
    if timer_id then
        call(timer, "Stop", string.format('{"TimerId":%d}', timer_id))
        timer_id = nil
    end
end

local function report(state)
    if state == "connected" then
        -- 此处调用需要网络的业务服务。
        brookesia.print("Wi-Fi ready")
    else
        brookesia.print("Wi-Fi: " .. state)
    end
end

function brookesia_app.on_start()
    system = assert(brookesia.start_service("WatchSystem"))
    timer = assert(brookesia.start_service("SystemTimer"))
    local wifi = call(system, "GetWiFiState").data or {}
    if wifi.connected then
        report("connected")
    else
        local request = call(system, "RequestWiFiConnection")
        if request.success then
            checks = 0
            local poll = call(timer, "StartPeriodic", '{"Name":"wifi","IntervalMs":500}')
            timer_id = poll.data
            if not timer_id then report(poll.error or "timer_failed") end
        else
            report(request.error or "request_failed")
        end
    end
    return true
end

function brookesia_app.on_timer(_, name)
    if name ~= "wifi" or not timer_id then return end
    local result = call(system, "GetWiFiState")
    local wifi = result.data or {}
    checks = checks + 1
    if wifi.connected or wifi.state == "no_saved_network" or wifi.state == "hotspot"
            or wifi.state == "busy" or not result.success or checks >= 24 then
        stop_waiting()
        report(wifi.state or result.error or "failed")
    end
end

function brookesia_app.on_stop()
    stop_waiting()
    return true
end
```

### 开启手表热点（WatchSystem 1.0.5）

| 接口 | JSON 参数 | 行为 |
| --- | --- | --- |
| `RequestWiFiHotspot` | `{}` | 亮屏前台应用可申请临时热点。成功返回 `active`、`ssid`、`ip`、`shared` 和 `password`。系统已有热点时可复用，此时 `shared: true`，密码请在系统设置查看。 |
| `GetWiFiHotspot` | `{}` | 查询调用应用的热点。未持有时返回 `active: false`。 |
| `ReleaseWiFiHotspot` | `{}` | 释放本应用的使用权。退出时系统也会回收。 |

热点用于让手机或电脑连接手表。同一时刻只有一个应用或托管接收器能持有热点。

### 扫描并连接 BLE 设备（WatchSystem 1.0.6）

| 接口 | JSON 参数 | 行为 |
| --- | --- | --- |
| `RequestBluetooth` | `{}` | 在应用进入亮屏前台后申请，例如用户点「连接设备」时。系统设置或另一应用正在持有蓝牙时返回 `Bluetooth busy`。 |
| `ScanBluetooth` | `{}` | 启动 8 秒扫描，发现附近可连接的 BLE 设备。 |
| `GetBluetoothState` | `{}` | 未持有时返回 `active: false`。持有时返回 `state`、`connected` 及 `devices`。每台设备含 `name`、`address`、`rssi`，最多 8 台。 |
| `ConnectBluetooth` | `{"Address":"AA:BB:CC:DD:EE:FF"}` | 连接用户从本应用扫描结果中选定的地址。通过后续查询确认连接完成。 |
| `DisconnectBluetooth` | `{}` | 断开设备，保留本应用的蓝牙使用权。 |
| `ReleaseBluetooth` | `{}` | 结束扫描或连接并释放使用权。应用退出时系统也会回收。 |

扫描和连接异步完成。用 `GetBluetoothState` 查询 `ready`、`scanning`、`connecting`、`connected` 或 `connect_failed`。确认连接成功应检查 `state == "connected"`，`connected` 字段在连接建立过程中也可以包含目标地址。此接口管理 BLE 链路，设备的 GATT 服务和数据协议由对应的系统服务提供。

「设置 → 蓝牙」也可以扫描、连接和断开。手动建立的连接可在离开设置后继续保持。

### 现有应用的联网入口

| 应用和版本 | 通知系统的时机 |
| --- | --- |
| [应用管理 1.0.4](../apps/config/) | 打开时启动网页管理。已有可访问地址时直接启服务，否则通知系统联网。拿到地址后自动启动并显示配对码。 |
| [ET 助手（小智）1.0.8](../apps/xiaozhi/) | 打开时检查 Wi‑Fi。连接就绪后启动 `WatchXiaozhi.StartAuto`，失败时显示原因。 |
| [天气 1.2.6](../apps/weather/) | 打开即显示缓存。配置齐全时按需通知系统联网，连上后刷新。表盘天气继续使用缓存与系统已有连接。 |
| [文件 1.0.7](../apps/files/)和[图片 1.0.1](../apps/photos/) | 点「网页传输」或「导入照片」时检查网络。若已有可用地址，例如系统热点，则直接用该地址。两者各自显示本次传输的六位配对码。文件浏览和照片查看可离线使用。 |
| [ET 助手（NOMI）1.0.9](../apps/nomi/) | DeepSeek 已配置时，在云端语音、提示词请求或云端自动聆听需要联网时通知系统。表情和设备控制仍可离线使用。 |

应用管理、文件和图片随固件发布。升级固件后，小智、天气和 NOMI 可用同 ID 应用包升级。

其余 13 个 Lua 应用可离线运行。音乐从共享目录读取本地音频，倒计时和番茄钟的后台托管也无需申请无线。系统设置和表盘由固件维护。

### 验收场景

- Wi‑Fi 已连、Wi‑Fi 关闭但保存过网络、没有已保存网络、无线忙和连接超时。检查界面能等待并说明失败原因，退出后临时无线按系统规则回收。
- 使用热点或 BLE 时测试接口返回占用。关闭功能或退出应用，确认系统设置可以重新扫描或连接。
- 网页传输在局域网内验证地址与配对码。托管接收器在回到表盘后验证连接仍可用，停止后再检查释放。

虚拟手表的 `ETOS-Sim` 可验证联网流程，外部云服务和 BLE 设备协议再用真机验收。 [虚拟手表开发与测试](virtual-watch-development.md)

## 声明应用图标与主题色

扩展应用在 `manifest.json` 的 `runtime.launcher_icon` 指定启动图标，路径相对于应用包根目录。图标使用 64 × 64 像素 PNG，支持透明背景，单个文件最多 32 KiB。

```json
{
  "runtime": {
    "type": "Lua",
    "entry": "app/app.lua",
    "resource_dir": "res",
    "launcher_icon": "res/launcher.png"
  }
}
```

旧应用省略该字段时，启动器直接读取资源目录中的 `launcher.png`。设置、待机、文件、应用管理和图片属于系统内置应用，其图标随固件发布。

没有可用图片时，启动器使用 `res/profile.json` 中的 `icon_id` 作为回退，格式为 `"<icon>:<color>"` 或 `"<icon>"`。

```json
{
  "icon_id": "bell:danger"
}
```

- **支持的 `<icon>` 标识**：
  - `dial`（内置表盘矢量图标）、`plus`、`bell`、`charge`、`power`、`gps`、`edit`、`audio`、`loop`、`play`、`refresh`、`eye`、`folder`、`file`、`wifi`、`settings`、`list`、`image`、`download`、`upload`、`trash`、`ok`。
- **支持的 `<color>` 标识**：
  - 语义色 Token：`accent`（薄荷青 `#10D9A0`）、`info`（冰川蓝 `#3B82F6`）、`danger`（珊瑚红 `#F43F5E`）、`warn`（琥珀橙 `#F59E0B`）、`purple`（电光紫 `#A855F7`）、`muted`（冷灰蓝 `#8A99AD`）；
  - 或自定义十六进制颜色：`#RRGGBB`（如 `"play:#A855F7"`）。
- **未配置时的自动回退**：若 `res/profile.json` 为 `{}` 或未声明 `icon_id`，系统自动取应用名称首字母并根据包 ID 哈希分配语义主题色。

## 申请高内存启动

启动时需要大量内存的应用可以在 `manifest.json` 中声明 `runtime.launch_memory`。

```json
{
  "runtime": {
    "type": "Lua",
    "entry": "app/app.lua",
    "resource_dir": "res",
    "launch_memory": "high"
  }
}
```

亮屏启动时，系统先显示「正在加载…」，再释放滚动图像缓存等可回收资源。等待内存期间保留加载页，启动成功或失败后关闭。省略字段或填写 `"normal"` 时使用常规启动。星轨跳跳 1.2.1 使用高内存启动。 [应用清单](../apps/jump/manifest.json)

## 复用系统组件（WatchUI 1.0.5）

在 `manifest.json` 的 `services` 中声明 `{"name":"WatchUI","version":"1.0.5"}`（向下兼容 `1.0.0`–`1.0.4`）。在 `brookesia_app.on_start` 中启动 `WatchUI`，订阅 `ActionReady`，再调用 `ShowPage`。整体圆屏几何、5 级 Icon 与视觉基准见 [设计与交互规范](design-system.md)。

| 接口 | JSON 参数 | 行为 |
| --- | --- | --- |
| `ShowPage` | `{"Page":{...}}` | 创建或替换调用方的页面（支持 `list`、`ring`、圆形 `keypad`，以及 `canvas`、`crosshair`、`level`、`spectrum`、`avatar` 模板）。 |
| `SetText` | `{"Values":{"value":"01:59","toggle":"Pause"}}` | 更新已有的文本标签，保留列表当前位置。 |
| `Update` | `{"Patch":{"values":{...},"ring_percent":75,"ring_color":"accent","dots_filled":2,"active_segment":"seg-1","action_icons":{"toggle":"pause"},"selected_row":"preset-120","bubble_x":0,"bubble_y":0,"level_ok":true,"bars1":[...],"bars2":[...],"expression":"happy","gaze_x":0,"gaze_y":0,"audio_level":50,"auto_blink":true,"blink":true}}` | 增量更新读数、外圈进度环、分段胶囊、进度点、圆形按钮图标、水平仪气泡、双麦频谱柱或实时矢量表情状态，无需重建页面。 |
| `ShowToast` | `{"Text":"已保存","Kind":"success"}` | 在顶部安全区显示全局 Toast 胶囊（`Kind` 支持 `info` / `success` / `warn` / `error`），2.2 秒自动消失。 |
| `TakeAction` | `{}` | 取出调用方下一次有效点按的组件 ID 或 `"$back"`，返回空字符串表示队列已读完。 |

`WatchUI 1.0.7` 支持通过 `Update` 原地更新已有的行副标题并保留列表滚动位置。例如 `{"Patch":{"row_subtitles":{"transport":"TCP"}}}` 将 `transport` 行的副标题更新为 `TCP`。该行须在 `ShowPage` 时提供非空的 `subtitle`，后续可用空字符串隐藏副标题。

### 原生硬件与视觉模板（`WatchUI 1.0.3` / `1.0.5`）
- `template: "canvas"`：PSRAM 466×466 RGB565 指绘全屏画布，内置 6 色色板与一键清空按钮（[画板](../apps/draw/app/app.lua)）；
- `template: "crosshair"`：全屏光学准星与刻度环，点击切换暗色/亮色高对比模式（[十字准星](../apps/crosshair/app/app.lua)）；
- `template: "level"`：同心雷达圆环与动态气泡，支持 `Update` 传入 `bubble_x` / `bubble_y`（`-100..100`）与 `level_ok`（[水平仪](../apps/level/app/app.lua)）；
- `template: "spectrum"`：上下对称双组 24 频段柱状频谱，支持 `Update` 传入 `bars1` / `bars2`（`0..100`）（[麦克风频谱](../apps/spectrum/app/app.lua)）；
- `template: "avatar"`（`1.0.5`）：NOMI 风格 16 套实时矢量表情（`idle` / `listening` / `thinking` / `speaking` / `happy` / `excited` / `shy` / `wink` / `sad` / `angry` / `surprised` / `confused` / `sleep` / `music` / `love` / `dizzy`），支持 `expression`、`gaze_x`/`gaze_y`（`-100..100`）、`audio_level`（`0..100`）、`bars1`、`auto_blink`、`blink` 与轻触 `"tap"` 事件（[NOMI 表情](../apps/nomi/app/app.lua)）。

## 硬件与共享文件服务（`WatchHardware` / `WatchFiles`）

- `WatchFiles 1.0.0`（[文件管理应用](../apps/files/app/app.lua)）：
  - `List`（`{"Path":"music","Kind":"audio"}`）：列出 `/littlefs/<Path>` 下的多级共享文件夹与文件（自动隔离系统保护目录 `apps/` 与 `system/`），返回每项的 `name`、`rel_path`、`fs_path`（如 `"/littlefs/music/etos_chime.wav"`）、`type`（`dir`/`file`）、`kind`（`dir`/`audio`/`image`/`text`/`file`）和 `size`；
  - `Resolve`（`{"Path":"music/etos_chime.wav"}`）：供音乐、图片或文本等其他应用连接进来校验并获取可直接访问的 VFS 路径 `fs_path`；
  - `ReadText`（`{"Path":"documents/readme.txt","MaxBytes":512}`）：读取共享文本文件内容；
  - `Mkdir` / `Delete`：在共享目录中创建多级文件夹或删除文件/子目录；
  - `HttpServerControl`（`{"Action":"start"|"stop"|"toggle"}`）与 `HttpServerStatus`：按需启停端口 `80` 上的内置 HTTP 网页文件管理服务（电脑浏览器访问 `http://<手表IP>` 即可拖拽/多选上传文件、新建多级目录、下载或删除文件）。
- `WatchHardware 1.0.1`：
  - `ReadButtons`：实时读取 `BOOT`（GPIO0）与 `PWR`（GPIO3）电平与按下状态；
  - `ReadImu`：读取共享 I2C 总线上的 QMI8658 六轴加速度计，返回 `ax`/`ay`/`az` 与 `pitch`/`roll`/`tilt`；
  - `ReadMicSpectrum`：采集 ES7210 双麦克风（16 kHz 立体声）并计算双通道 dBFS 与 24 频段 Goertzel 频谱；
  - `MusicControl` / `MusicStatus`：通过 ES8311 扬声器实时合成播放 4 首内置旋律，或传入 `{"Action":"play_file","Path":"/littlefs/music/xxx.wav"}` 直接流式播放共享目录中的 16-bit PCM WAV 音频（支持 8–48 kHz 单/双声道自动重采样）。

### 子页返回与 `$back` 事件
在 `Page` 中设置 `"can_back": true` 时，系统会在圆屏左上安全弧内自动绘制 `<` 返回胶囊，并将**点按 `<`** 与 **左侧 42 px 边缘右滑** 统一投递为 `"$back"` 动作到应用队列（不再直接关闭应用）。根页面省略 `can_back` 或设为 `false` 时，左缘右滑由系统关闭应用并返回四宫格启动器。子应用**无需**在列表底部手写「返回」行。

### 仪表环模板（`template: "ring"`）
适合倒计时、番茄钟、运动与媒体播放类应用（见 [番茄钟示例](../apps/pomodoro/app/app.lua) 与 [倒计时示例](../apps/timer/app/app.lua)）：
- `ring`: `{"percent": 0..100, "color": "accent"|"danger"|"info"|"warn"|"purple"}` — 渲染贴合外圈的 10 px 进度弧；
- `segments`: 1–3 枚顶部分段切换胶囊（`{"id", "title", "active": true}`）；
- `value`: 80 px 等宽数字大读数（`watch_hero_80`）；`dots`: `{"total": 1..6, "filled": 0..6}`；`status`: 底部状态说明；
- 从 `WatchUI 1.0.8` 起，可以用 `sub_value` 在状态上方显示一行 20 px 的读数说明，如音乐曲名。可通过 `Update` 中的 `values.sub_value` 更新。
- `actions`: 1–3 枚底部圆形动作按钮（`primary: true` 为 84 px 主 FAB，其余为 64 px 副钮），`icon` 支持 `play` / `pause` / `reset` / `skip` / `minus` / `plus` / `settings` / `list` / `check` / `backspace`。

### 列表模板与圆屏按键区
- `WatchUI` 统一使用 20 px 正文、28 px 页面标题及 48 px 大读数。包含长文件名、地址或说明的页面可用 `template: "reader"`，允许列表卡片换行。
- 列表页支持 `title`、`can_back`、`value`、`status`、`buttons`（最多 2 枚）和 `rows`（最多 20 行）。每行支持 `id`、`title`、可选 `subtitle`、`value`、`icon`、`selected: true`（高亮并显示对勾）与 `action: true`。无副标题和左侧图标时自动采用 68 px 紧凑单选卡片，列表自带底部安全留白与右侧弧形滚动条。
- 圆屏按键区（`keypad`）接受 1–5 行、每行 1–4 枚**圆形按键**（自动按每行数量居中，贴合圆屏弦宽，如计算器 `4-4-4-4-3` 排布），支持可选 `sub_value` 算式预览、按键 `icon` 以及 `style`（`"num"` / `"op"` / `"muted"` / `"accent"`）。完整示例见 [计算器](../apps/calculator/app/app.lua)。

## 底部导航（双轨模型）

底边上滑默认开启且**底部白横线默认隐藏**（用户可在「设置 → 系统操作」改为显示或停用）。手指从屏幕底边 38 px 范围内上滑 ≥ 60 px：
- 在**表盘**上：进入四宫格启动器；
- 在**快捷控制面板**上：对称收回至原页面；
- 在**启动器、设置或任意子应用**内：统一返回**表盘主页**。

系统默认值由用户在「设置 → 系统操作」选择。应用可通过 `SetBottomMode` 设置一次前台覆盖。切到系统页面时采用系统设置，退出应用后清除该应用的覆盖。系统全局停用手势时，应用的覆盖无法重新开启手势。

| 模式 | 短横线 | 底边上滑 |
| --- | --- | --- |
| `inherit` | 沿用系统默认 | 沿用系统默认 |
| `visible` | 显示 | 返回应用菜单 |
| `hidden` | 隐藏 | 返回应用菜单 |
| `disabled` | 隐藏 | 停用 |

保留 `inherit` 时可以省略调用。临时使用全屏手势的应用可切换到 `disabled`，完成交互后再切回 `inherit`。

## 实体键

两颗键分别识别 `single`、`double` 和 `hold`。单击等待约 280 毫秒以区分双击，单键按住至少 700 毫秒并松开后发出长按事件。用户在「设置 → 系统操作」里逐项选择按键行为，可设为无操作、亮屏／熄屏、应用菜单、快捷设置、返回或交给应用。将某个动作设为「交给应用」后，`WatchSystem.Button` 只在应用前台且系统面板未打开时发送。熄屏时，有绑定的按键先唤醒屏幕。

| 默认绑定 | 单击 | 双击 | 长按 |
| --- | --- | --- | --- |
| PWR | 亮屏／熄屏 | 快捷设置 | 无操作 |
| BOOT | 应用菜单 | 返回 | 无操作 |

两键同时持续按住 5 秒打开系统电源菜单。松开两键后可点左侧圆形关机键或右侧圆形重启键，下方可取消。需要从死机恢复时，只按住 PWR 10 秒，屏幕熄灭后松手。AXP2101 在硬件中独立计时并重新上电。进入电源菜单后应及时松开两键，持续按住 BOOT 跨过重新上电可能进入下载模式。

```lua
brookesia_app = {}

local controls

local function call(name, params)
    local raw = brookesia.call_function(controls, name, params or "{}")
    assert(type(raw) == "string" and raw:match('"success"%s*:%s*true'), tostring(raw))
    return raw
end

function brookesia_app.on_start()
    controls = assert(brookesia.start_service("WatchSystem"))
    call("SetBottomMode", '{"Mode":"hidden"}')
    assert(brookesia.subscribe_event(controls, "Button"))
    return true
end

function brookesia_app.on_action(action)
    if action == "quiet" then
        call("SetVolume", '{"Percent":25}')
    elseif action == "brighter" then
        call("SetBrightness", '{"Percent":70}')
    elseif action == "exit" then
        call("OpenLauncher")
    end
end

function brookesia_app.on_event(service, event, items_json)
    if service == "WatchSystem" and event == "Button" then
        -- items_json 例如 {"button":"BOOT","gesture":"double"}。
        brookesia.print("Button", items_json)
    end
end
```

运行时退出时释放应用的服务句柄和订阅。应用应在自己的界面关闭前保存需要持久化的业务状态，尤其不要依赖强制断电时执行退出回调。

界面预览（LVGL 渲染）。[底部手势](screenshots/system-controls/system-controls-zh.png) · [按键列表](screenshots/system-controls/system-buttons-zh.png) · [按键绑定](screenshots/system-controls/system-binding-zh.png) · [电源菜单](screenshots/system-controls/power-menu-zh.png)

## 应用私有存储

用 `brookesia.start_service("SystemCore")` 取得存储服务句柄。`SystemCore`、`SystemGui` 和 `SystemTimer` 由框架默认授予，无需在 manifest 额外声明。存储位置使用 `{"Kind":"AppData","RelativePath":"preset.txt"}`，系统根据调用方自动选取应用目录。

| 位置 | 用途 |
| --- | --- |
| `AppData` | 应用设置和需要持久化的内部状态。 |
| `AppFiles` | 应用管理的用户文件。 |
| `AppCache` | 可重新生成的缓存。 |

使用 `StorageStat` 检查文件是否存在，`StorageRead` 读取文本，`StorageWrite` 写入文本，`StorageRename` 移动文件。目录可用 `StorageList`、`StorageMkdir` 和 `StorageRemove` 操作。`StorageStat`、`StorageRead` 等接受 `Location`；写入另带 `Data`，重命名传 `From` 和 `To`。路径以所选目录为起点。

倒计时把用户选中的预设秒数写入 `AppData/preset.tmp`，再替换 `AppData/preset.txt`。重开应用时优先读取已保存的预设。计时进度保存在运行状态中。同一包 ID 更新或重装会沿用应用数据，用户也可从系统「存储」手动清理已卸载应用的数据。

## 打包并安装倒计时

设备需要先完成[首次初始化](device-bringup.md)。应用包由 ESP-Brookesia Toolkit 生成，USB CLI 负责安装。激活 ESP-IDF 的 Python 环境后，安装 USB CLI。Toolkit 需要 Node.js 和 npm。 [乐鑫 Toolkit](https://docs.espressif.com/projects/esp-brookesia/en/latest/system/toolkit.html) · [USB CLI](https://docs.espressif.com/projects/esp-brookesia/en/latest/system/usb_cli.html)

```bash
npm install -g esp-brookesia-toolkit@1.1.0
python -m pip install brookesia-usb==0.1.1
```

从项目根目录执行下面的命令。`WATCH_PORT` 使用实际串口，先关闭串口监视器。安装前需将固件更新到支持 `WatchSystem 1.0.4` 的版本。见[倒计时清单](../apps/timer/manifest.json)。

```bash
mkdir -p apps/dist
brookesia pack --source-dir apps/timer --output apps/dist/watch.app.timer-0.5.3.bpk
brookesia-usb --port "$WATCH_PORT" status
brookesia-usb --port "$WATCH_PORT" install apps/dist/watch.app.timer-0.5.3.bpk
```

应用安装后从启动器打开。需要升级时保留 `package.id`，更新 manifest 版本后打包。同 ID 替换和重装可沿用私有数据。卸载入口在手表的「设置 → 应用列表」。`apps/dist/` 是生成目录，历史版本如需回退应另行保存。打包发布前检查归档文件列表，应用目录保持仅含清单、代码和资源，避免把本地临时文件打进包。

## 排查应用无法打开

安装完成后从启动器复现一次。退出串口监视器，通过 USB 查看应用条目中的 `last_error` 和当前内存状态。

```bash
brookesia-usb --port "$WATCH_PORT" call SystemCore ListApps '{}'
brookesia-usb --port "$WATCH_PORT" call WatchDiagnostics GetMemoryStats '{}'
```

- 启动器提示正在等待内存时，结合串口的资源回收日志，检查工作任务是否结束，以及片内 RAM、PSRAM 的空闲量和最大连续块。 [启动前的资源回收与内存门槛](architecture.md#内存与故障隔离)
- `last_error` 含 `Document action must be unique` 时，检查整个 `SystemGui` 文档。不同节点各用独立的 action ID，共用业务逻辑时可让多个 ID 在 Lua 中进入同一个处理函数。若报 Lua 启动回调失败，按 `last_error` 检查对应的代码和资源路径。
- 若安装流程仍在处理归档或扫描 LittleFS，先看安装结果和对应的串口日志，再判断启动失败。安装完成后重开应用，验证从启动器返回并再次打开仍能成功。

## 从官方演示迁移应用

计算器和番茄钟用 Lua 与 ETOS 圆屏组件实现，以 1.75C 出厂演示的功能为参照。 [微雪官方示例](https://github.com/waveshareteam/ESP32-S3-Touch-AMOLED-1.75C/tree/main/examples/esp-idf/03_esp-brookesia)

| 应用 | 源码 | 系统接口 |
| --- | --- | --- |
| 计算器 | [watch.app.calculator](../apps/calculator/) | 使用共享圆屏按键区，提供四则运算、小数、百分比、取反、退格和清空。 |
| 番茄钟 | [watch.app.pomodoro](../apps/pomodoro/) | 使用共同的页面、按钮和列表，提供专注、短休息和长休息。自定义时长存到 `AppData/durations.txt`，同 ID 重装后可继续使用。 |

实机界面截图见[计算器](screenshots/migrated-apps/calculator.png)和[番茄钟](screenshots/migrated-apps/pomodoro.png)。

应用名称在启动器和应用列表中采用 manifest 的本地化名称。应用界面在启动时通过 `WatchSystem.GetControls` 读取语言。番茄钟在活跃计时期间由固件托管任务，返回表盘后继续走表。阶段结束后由用户开启下一轮。

每个应用保持自己的 `manifest.json`、`app/` 和 `res/`，用同一工具分别打包。安装完可跳到「设置 → 应用列表」选中单个应用卸载。应用代码随包移除，之后可在「存储」手动清理已卸载应用的私有数据。支持圆屏按键区的固件只需部署一次。

```bash
brookesia pack --source-dir apps/calculator --output apps/dist/watch.app.calculator-1.1.1.bpk
brookesia pack --source-dir apps/pomodoro --output apps/dist/watch.app.pomodoro-1.2.3.bpk
brookesia-usb --port "$WATCH_PORT" install apps/dist/watch.app.calculator-1.1.1.bpk
brookesia-usb --port "$WATCH_PORT" install apps/dist/watch.app.pomodoro-1.2.3.bpk
```

绘图和十字准星可作为画布与触摸示例，按键测试、水平仪、频谱和音乐展示硬件服务的用法。语音应用的 Wi-Fi 和首次绑定流程见[ET助手](../apps/xiaozhi/README.md)。

### 通过网页安装和配置应用

手表和电脑或手机连接同一 Wi-Fi 后，打开手表的「应用管理」，在浏览器访问表上显示的地址并输入 4 位配对码。进入网页后可查看已安装应用、安装新应用或编辑应用配置。

- 已生成 `.bpk` 时直接上传。包内可包含应用资源、服务依赖和配置声明。
- 单个使用 `brookesia_app.on_start` 等回调的 ETOS `.lua` 可直接选择。输入显示名称、应用 ID 和版本后，网页会自动生成安装包。
- 网页安装包最大 512 KiB，最多 128 个条目。单条展开最大 1 MiB，全部展开最大 4 MiB。超过网页限制的应用包使用 USB 安装。同 ID 升级时勾选「替换同 ID 的应用」，已有应用数据和配置会保留。内置应用更新时仍需更新固件。

每次启动管理服务时会生成新配对码。网页使用 HTTP，请在可信局域网中操作。退出应用或关闭管理服务会结束网页访问，已经开始的安装会继续。网页文件传输和应用管理共用端口，一次只能开启一个。

### 应用配置与第三方凭据

在应用的 `manifest.json` 顶层声明可选的 `settings.fields`。系统按已安装应用的 manifest ID 区分字段。下面的天气应用示例会生成城市和服务密钥两个输入框。

```json
{"settings":{"fields":[
  {"key":"city","label":"城市","type":"text"},
  {"key":"weather_token","label":"天气服务 Token","type":"secret"}
]}}
```

含配置字段的 manifest 最大 16 KiB，每个应用最多声明 16 个字段。字段名最多 48 个 ASCII 字母、数字、点、短横线或下划线，字段值最多 512 个 UTF-8 字节。包中只放声明。保存单个字段即可生效，清除按钮删除该值。

Lua 应用在 manifest 的 services 中声明 `WatchFiles` 版本 `1.1.0`，在自身运行时回调里读取字段：

```lua
local files = assert(brookesia.start_service("WatchFiles"))
local result = brookesia.call_function(files, "ReadAppSetting", '{"Key":"weather_token"}')
-- 返回标准服务结果，data 为字符串；尚未填写时为空串。
```

系统从调用方身份确定应用，网页仅显示 secret 字段是否已配置。配置值存入 NVS，会跨重启和应用升级保留。当前开发板未开启 NVS 加密。旧版 NOMI 助手使用同一配置入口，沿用已保存的 DeepSeek 凭据，原生网络请求在手表内部取值。
