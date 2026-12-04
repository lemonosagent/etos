# ETOS 按功能选择固件组件

ETOS 在编译前确定固件能力，CMake 和组件管理器按依赖构建，链接器继续删除未引用的函数和数据。应用清单中的 `services` 可以自动决定是否编译小智语音和天气服务；板卡定义决定音频芯片驱动。

这属于构建时的条件编译和静态裁剪。烧录后安装 Lua 应用不能临时增加缺失的原生服务，需要重新构建并升级固件。已链接不等于运行时正在使用，不能按最近有没有打开应用来删除能力。

## 构建入口

在项目根目录运行 [构建脚本](../tools/build-watch.py)。它会使用当前 ESP-IDF 环境，或者查找 `WATCH_IDF_EXPORT`、本机 ETOS 环境脚本及 ESP-IDF v6.0.3 的标准安装路径。

```bash
# 保留默认原生能力，按本板卡裁剪音频芯片驱动
python3 tools/build-watch.py --profile full

# 只为倒计时和计算器准备可用原生服务
python3 tools/build-watch.py --apps timer,calculator

# 按应用清单选择小智语音所需的原生依赖
python3 tools/build-watch.py --apps xiaozhi

# 应用之外单独保留天气数据，供表盘使用
python3 tools/build-watch.py --apps timer,calculator --enable weather

# 查看功能和驱动推导结果，不执行编译
python3 tools/build-watch.py --apps xiaozhi,nomi --plan

# 公共核心构建，保持可选服务关闭
python3 tools/build-watch.py --profile core
```

应用名是 `apps/` 下的目录名。文件、应用管理和照片三个内嵌系统应用始终保留。`--apps` 决定原生能力集合，不会自动把这些扩展 Lua 应用打包或安装到设备。

`--profile full` 也可搭配 `--disable weather` 等选项缩减能力。若指定应用依赖某服务，脚本会拒绝将该服务关闭；未知应用或未知服务也会报错，不会静默生成不满足应用需求的固件。

## 能力与依赖

| 功能开关 | 自动识别的服务 | 关闭时不编译的原生实现和依赖 |
| --- | --- | --- |
| `xiaozhi` | `WatchXiaozhi` | 小智服务及其 bootstrap/channel、Opus、MQTT、WebSocket 客户端依赖 |
| `weather` | `WatchWeather` | QWeather 请求和天气服务；表盘天气缓存为空，天气接口测试返回不可用 |

链接器会保留其他能力仍需要的共用实现。例如 HTTP 客户端和 TLS 也供天气及其他 AI 服务使用，关闭小智并不等于关闭全机网络。

禁用服务不会注册到服务管理器，因此应用的服务依赖检查仍能识别缺失的能力。少量无操作的清理接口保留，供公共 Shell 停止应用、休眠和查询连接状态使用；它们不会启动接收器或导入被禁用的协议栈。

显示、触摸、Shell、应用管理、文件存储、Lua 运行时、原生 WatchUI/WatchHardware 以及它们的 Brookesia 依赖仍是公共核心。照片和 PNG/JPEG 页面能力继续保留。通用 GUI、DataFlow、RTTI、异常等组件内部功能没有仅凭“似乎没用到”就直接关闭。

## 断言诊断与体积

默认使用 `--diagnostics compact`：保留断言条件和失败时的终止行为，去掉断言表达式与长函数签名等详细文字，失败位置通过回溯地址定位。它不关闭运行检查，小智和天气仍由功能配置决定。

需要完整断言文字时使用 `--diagnostics full`。两种模式分别构建并比较镜像，避免将删除产品功能算作公共代码优化的收益。

```bash
python3 tools/build-watch.py --profile full --diagnostics compact
python3 tools/build-watch.py --profile full --diagnostics full
```

## 板卡驱动自动选择

脚本读取当前 1.75C 板卡的 `board_devices.yaml`，收集 `type: audio_codec` 的芯片，再读取解析版本 `esp_codec_dev/Kconfig` 中的驱动开关，生成驱动配置。当前自动保留 ES8311 和 ES7210，关闭其他音频芯片及未使用的 ADC/Dummy 等接口。

这使新驱动进入组件默认选项时，不会自动把它加到本板型固件。更换板卡需要同步板级准备逻辑和板卡标识；不能把当前脚本当作任意 ESP32 板卡的通用生成器。

```bash
# 保留组件上游的全部驱动默认值，用于同源码的体积对比
python3 tools/build-watch.py --profile full --no-board-trim
```

## 构建目录与配置隔离

默认输出位于 `firmware/build/profiles/<配置名及摘要>/`。每个配置拥有独立的 `sdkconfig`、组件锁文件、构建缓存和镜像，功能切换不会把别的配置的选项沿用过来，也不会覆盖普通 `firmware/build/watch.bin`。

每次构建会生成：

| 文件 | 内容 |
| --- | --- |
| `watch-build-plan.json` | 应用、启用的功能、可用服务、板卡驱动和请求的 Kconfig 值 |
| `sdkconfig.profile` | 自动生成的功能和驱动设置 |
| `sdkconfig` | ESP-IDF 实际接受的配置 |
| `dependencies.lock` | 当前构建的依赖解析结果 |
| `watch-build-result.json` | 固件大小、SHA256 和最终功能集合 |
| `watch.bin` | 当前配置的应用固件 |
| `littlefs_data.bin` | 独立的数据分区镜像 |

构建后脚本检查实际 `sdkconfig` 是否符合请求，发现依赖强制打开/关闭而不匹配时会报错。`--build-dir` 可以指定专用输出目录；脚本不会覆盖没有构建计划标记的已有 `sdkconfig`。

配置拥有独立输出和锁文件，但工程的 `managed_components` 和板级生成文件仍共用，构建脚本用工程级锁串行执行，避免组件下载或清理与另一个配置的编译互相干扰；直接运行的 idf.py 不受此锁保护，不应与配置构建同时修改组件目录。

默认 full 配置启用小智和天气。NOMI 通过 WatchHardware 使用本地表情、设备控制和原生 AI。

不指定 `--build-dir` 的成功构建会记录为当前默认烧录配置，`tools/flash-watch.sh` 会跟随它；指定专用构建目录时，只有加 `--activate` 才会切换默认配置。验证构建不会自动切换。也可用 `WATCH_BUILD_DIR` 显式指定已生成的配置。

更新设备的应用镜像时，使用当前激活的配置，或显式选择已生成的配置目录。旧配置先用相同参数重跑 `tools/build-watch.py`，让生成的 `sdkconfig` 同步 USB 复位修复。

```bash
source /path/to/esp-idf/export.sh

tools/flash-watch.sh app-flash "$WATCH_PORT"

WATCH_BUILD_DIR=firmware/build/profiles/实际配置目录 \
  tools/flash-watch.sh app-flash "$WATCH_PORT"
```

`app-flash` 和 `flash` 由设备端救援固件选择备用槽、校验镜像并试启动。新设备的 `init-flash` 按仓库默认布局写入分区表、救援固件和 LittleFS 种子镜像。 [设备初始化与升级](device-bringup.md#日常升级故障与恢复)

## 编译实现

- `firmware/main/Kconfig.projbuild` 定义小智和天气两项可选能力，直接使用 `idf.py` 时默认启用。
- `main/CMakeLists.txt` 按能力选择源文件，组件清单的条件依赖选择 小智所需的 Opus、MQTT 和 WebSocket 组件。
- `app_main.cpp` 只注册启用的服务，禁用服务的清理调用由小型无操作实现承接。
- 工程启用 ESP-IDF `MINIMAL_BUILD`，只构建 main 的依赖闭包。Brookesia 插件仍通过显式组件依赖保留。
- ELF 链接器继续执行函数和数据段的垃圾回收。若上游注册表引用了实现，必须通过对应 Kconfig 或功能依赖切断引用，不能把链接裁剪当成运行行为推断。

## 验证

构建选择测试：

```bash
source /path/to/esp-idf/export.sh
python -m unittest discover -s tools/tests -v
```
