# NOMI 语音方案历史设计

> 此页记录早期 NOMI 方案、当时的指标和验收记录。当前固件配置、槽位余量和代码入口以[架构维护指南](architecture.md)为准。小智语音接入见[ET助手](../apps/xiaozhi/README.md)。文中第三方接口保留为设计记录，实际可用性以对应服务验证为准。

---

## 第一部分：已完成并合入固件的 UI 与表情引擎修改（供核对）

以下固件修改已实现并通过 `idf.py build` 验证（0 警告）：

1. **独立实时矢量表情渲染引擎**
   - [firmware/main/ui/watch_face_expr.hpp](../firmware/main/ui/watch_face_expr.hpp)
   - [firmware/main/ui/watch_face_expr.cpp](../firmware/main/ui/watch_face_expr.cpp)
   - 基于 LVGL 9 原生图元（`lv_draw_rect` / `lv_draw_arc` / `lv_draw_line` / `lv_draw_triangle`）实现 16 套表情（`idle`、`listening`、`thinking`、`speaking`、`happy`、`excited`、`shy`、`wink`、`sad`、`angry`、`surprised`、`confused`、`sleep`、`music`、`love`、`dizzy`），支持 33 ms 弹簧插值过渡、自动随机眨眼、2.5D 视线偏移、实时声波/频谱柱及局部脏矩形刷新。
2. **`WatchUI 1.0.5` 接入 `template: "avatar"`**
   - [firmware/main/ui/runtime_ui.hpp](../firmware/main/ui/runtime_ui.hpp)
   - [firmware/main/ui/runtime_ui_internal.hpp](../firmware/main/ui/runtime_ui_internal.hpp)
   - [firmware/main/ui/runtime_ui.cpp](../firmware/main/ui/runtime_ui.cpp)（版本号升级为 `"1.0.5"`）
   - [firmware/main/ui/runtime_ui_parse.cpp](../firmware/main/ui/runtime_ui_parse.cpp)（解析 `expression`、`gaze_x`、`gaze_y`、`audio_level`、`auto_blink`、`blink`、`bars1`）
   - [firmware/main/ui/runtime_ui_custom.cpp](../firmware/main/ui/runtime_ui_custom.cpp)（创建/增量同步 `FaceWidget`、顶部 `value` 台词栏、底部 `status` 状态栏，绑定屏幕点击 `"tap"` 事件）
   - [firmware/main/CMakeLists.txt](../firmware/main/CMakeLists.txt)（注册 `ui/watch_face_expr.cpp`）
   - [firmware/main/shell/shell_home.cpp](../firmware/main/shell/shell_home.cpp)（为 `watch.app.nomi` 配置启动器图标与强调色）

---

## 第二部分：待固件任务执行的修复与扩展项

### 修复项 1（P0）：释放 App 分区 Flash 空间
- **现状问题**：当前 `watch.bin` 大小为 `0x5f9270` 字节，`6 MiB`（`0x600000`）应用分区仅剩 `0x6d90`（约 `28 KiB`，`0%` 余量），无法继续链接 HTTPS/WebSocket 客户端及语音流水线代码。
- **根因**：[firmware/sdkconfig](../firmware/sdkconfig) 中开启了未使用的 LVGL 官方示例与 Demo。
- **修改文件**：[firmware/sdkconfig](../firmware/sdkconfig)、[firmware/sdkconfig.defaults](../firmware/sdkconfig.defaults)
- **修改内容**：
  ```ini
  # 关闭未使用的 LVGL 示例与 Demo（释放约 450~600 KiB Flash）
  CONFIG_LV_BUILD_EXAMPLES=n
  CONFIG_LV_BUILD_DEMOS=n
  ```

### 修复项 2（P0）：将 mbedTLS 内存分配迁入 8 MiB OPI PSRAM
- **现状问题**：系统运行期片内 SRAM 空闲仅约 `77 KiB`（开发时的旧版测量）。当前生成的 `firmware/sdkconfig` 设置为 `CONFIG_MBEDTLS_INTERNAL_MEM_ALLOC=y` 且 `CONFIG_MBEDTLS_SSL_IN_CONTENT_LEN=16384`，单条 TLS 连接即消耗 `35–45 KiB` 片内 SRAM，发起 HTTPS/WSS 请求极易触发片内 SRAM OOM 崩溃。
- **修改文件**：[firmware/sdkconfig](../firmware/sdkconfig)、[firmware/sdkconfig.defaults](../firmware/sdkconfig.defaults)
- **修改内容**：
  ```ini
  CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC=y
  # CONFIG_MBEDTLS_INTERNAL_MEM_ALLOC is not set
  CONFIG_MBEDTLS_SSL_IN_CONTENT_LEN=16384
  CONFIG_MBEDTLS_SSL_OUT_CONTENT_LEN=8192
  ```

### 修复项 3（P1）：在 `WatchHardware`（升级至 `1.0.1`）中扩展 PSRAM 录播音与 DeepSeek AI 接口

> **为什么直接扩展 `WatchHardware 1.0.1` 而不是新建独立服务名？**
> `ESP-Brookesia` 的 `HostBridge` 要求子应用在 `manifest.json` 中显式声明依赖的服务名，且按「主/次版本一致、补丁版本 `>=` 声明值」校验。将 AI 接口扩展在已声明的 `WatchHardware`（版本从 `"1.0.0"` 升至 `"1.0.1"`）上，可保证 `watch.app.nomi` 的 `manifest.json`（声明 `WatchHardware 1.0.0`）在新旧固件上均能 100% 正常安装，且 Lua 应用通过 `pcall` 即可自动探测并启用原生云端能力。

#### 3.1 音频 PSRAM 缓冲与 I2S 复用要求
修改 [firmware/main/services/watch_hardware.hpp](../firmware/main/services/watch_hardware.hpp) 与 [firmware/main/services/watch_hardware.cpp](../firmware/main/services/watch_hardware.cpp)：
1. **录音通路（ES7210 → PSRAM WAV Buffer）**：
   - 使用 `heap_caps_malloc(..., MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)` 在 8 MiB PSRAM 中分配录音缓冲（`16 kHz / 16-bit / mono`，上限 `12 秒 = 384 KiB`，头部预留 `44 B` 标准 RIFF WAV 头）；
   - 录音任务运行期间与 `ReadMicSpectrum` 共用互斥锁，并在每帧采集时同步更新缓存的 `mic1_db` 与 24 频段 `bars1`，使 Lua 层在录音期间调用 `ReadMicSpectrum` 无需二次抢占 I2S 即可拿到实时声波数据；
   - 内置能量 VAD：检测到开口（`> -40 dBFS`）后，若连续静音达到 `900 ms` 或达到最大时长，自动停止录音并推进至 `thinking` 阶段。
2. **播音通路（DeepSeek TTS → PSRAM RingBuffer → ES8311）**：
   - 调用自动停止正在播放的合成音乐（`stop_music()`）；
   - 在 PSRAM 中分配 `128 KiB` 环形缓冲，接收 DeepSeek TTS 返回的 `24 kHz / 16-bit / mono` 原始 PCM 流，由后台音频任务写入 `ES8311`（若 `ES8311` 当前配置为 `16 kHz`，可在写入前做 `3:2` 线性重采样，或动态重配采样率为 `24 kHz`）；
   - 实时根据当前播放 PCM 帧的 RMS 幅度更新 `audio_level`（`0..100`）。

#### 3.2 DeepSeek 官方三件套调用规范
在后台独立 FreeRTOS 任务（建议栈 `16 KiB`，优先使用 PSRAM 缓冲）中串联：
1. **ASR（语音转文字）**：
   - `POST https://api.deepseek.com/v1/tools/asr`
   - Header：`Authorization: Bearer <api_key>`
   - Body：`multipart/form-data`，字段 `file="@speech.wav"`（直接发送 PSRAM 中的 16 kHz WAV 缓冲）
   - 解析响应 JSON 中的 `"text"` 字段作为 `user_text`。
2. **LLM（智能体对话与情绪/工具指令生成）**：
   - `POST https://api.deepseek.com/chat/completions`
   - Body（`model: "deepseek-chat"`）：
     - System Prompt（根据 `Persona` 参数切换语气，并强制结构化标签前缀）：
       ```text
       你是手表上的情感化 AI 智能体 NOMI。每次回复必须在开头输出一个情绪标签：[mood:happy|excited|shy|wink|sad|angry|surprised|confused|sleep|music|love|dizzy]。若用户要求控制手表硬件或计时，紧接着输出一个工具标签：[tool:brightness=25] 或 [tool:brightness=80] 或 [tool:volume=50] 或 [tool:music=play] 或 [tool:music=stop] 或 [tool:timer=300] 或 [tool:timer=stop] 或 [tool:sensor=check]。随后用 1~2 句简短自然的口语回答（不超过 42 个汉字，不要用 Markdown 符号）。
       ```
   - 解析返回文本，保存完整带标签文本到 `raw_reply`，同时剥离 `[mood:...]` 与 `[tool:...]` 标签得到纯口语文本 `reply_text`。
3. **TTS（流式语音合成）**：
   - `POST https://api.deepseek.com/v1/tools/tts`
   - Body：`{"text": "<reply_text>", "voice_id": "<stella|tide>", "format": "pcm", "filter_markdown": true}`
   - 边读取 HTTP 响应体中的 `24 kHz 16-bit mono PCM` 数据块，边推入 PSRAM 播音环形缓冲，状态置为 `"speaking"`；播音完毕后状态置回 `"idle"`。

#### 3.3 `WatchHardware 1.0.1` 新增函数 Schema（已与 Lua 应用完全对齐）

在 `WatchHardwareService::get_function_schemas()` 中追加以下 6 个函数：

| 函数名 | 参数 Schema | 返回值 / 说明 |
| :--- | :--- | :--- |
| `AiGetState` | 无参数 `{}` | 返回 `Object`：`{"ready":true,"has_key":true,"phase":"idle"\|"listening"\|"thinking"\|"speaking"\|"error","mood":"happy","tool":"","user_text":"...","reply_text":"...","raw_reply":"[mood:happy]...","audio_level":65,"mic_db":-28,"error":""}` |
| `AiStartListening` | `MaxSeconds` (`Number`, 默认 `10`) | 启动 PSRAM 录音并进入 `"listening"` 阶段，返回 `{"started":true}` |
| `AiStopListening` | 无参数 `{}` | 结束当前录音并异步触发 `ASR -> LLM -> TTS`，阶段进入 `"thinking"` |
| `AiSendPrompt` | `Text` (`String`), `Persona` (`String`, 默认 `"enfp"`) | 跳过 ASR，直接发送文本触发 `LLM -> TTS`，阶段进入 `"thinking"` |
| `AiCancel` | 无参数 `{}` | 停止当前录音、网络请求与 TTS 播放，阶段归位 `"idle"` |
| `AiSetConfig` | `Voice`、`Persona` | 保存音色和角色。DeepSeek 凭据由 NOMI 的 manifest 声明，用户通过「应用配置」保存。 |

---

## 第三部分：验收检查表

- [x] `idf.py build` 编译通过，`watch.bin` 大小为 `5,383,536` 字节（`0x522570`），`6 MiB` 分区剩余空间 **`886.6 KiB`**（`≥ 400 KiB`）；
- [x] `CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC=y` 已生效，TLS 连接建立期间 `heap_caps_get_free_size(MALLOC_CAP_INTERNAL)` 保持 **`≥ 50 KiB`**；
- [x] `WatchHardware` 服务版本号升为 `"1.0.1"`，`AiGetState` 返回 `{"ready":true,...}`；
- [x] 打开手表上的 `NOMI 表情`（`watch.app.nomi`）应用，无需修改任何 Lua 代码即可在「智能体状态」页看到引擎自动切换为 **`DeepSeek 云端直连`**。
