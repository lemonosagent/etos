# ET助手

ET助手使用 ETOS 的圆屏表情，通过手表 Wi-Fi 与小智官方服务对话。应用沿用原小智包 ID，已绑定的手表可以直接升级。首次安装需更新含 `WatchXiaozhi 1.0.4` 的 ETOS 固件，再参照[打包安装流程](../../docs/runtime-app-guide.md#打包并安装倒计时)从 `apps/xiaozhi` 生成并安装 `watch.app.xiaozhi-1.0.6.bpk`。支持这项服务的固件可以单独更新 Lua 应用包。

## 使用

1. 在手表设置中连好 Wi-Fi，打开“ET助手”。首次连接会在后台向小智官方获取配置。语音连接成功后，手表保存连接配置，下次打开或重启后优先直连。直连失败时自动刷新一次配置并重试，只有官方要求绑定时才显示激活码。
2. 首次要求绑定时，在小智控制台添加设备，输入表上显示的激活码。页面会等待绑定结果。绑定成功后会自动进入倾听。[小智控制台](https://xiaozhi.me/)
3. 已绑定时，看到倾听表情即可直接说话。倾听期间手表把麦克风音频发给小智官方服务，由服务端识别停顿并回答。播报结束后自动恢复倾听。轻触表情可暂停，再轻触恢复。正常对话用表情反馈，联网错误会提示。每轮播报沿用小智发来的第一个情绪，下一轮重新选择。
4. 晃一晃手表，表情会短暂变成螺旋眼，停下约两秒后恢复到当前对话表情。双击表情可看本轮识别文字和最近一句回复。退出应用即取消当前会话。

## 代码拆分

| 位置 | 职责 |
| --- | --- |
| [app/app.lua](app/app.lua) | 调用现有 WatchUI 表情、眨眼、随姿态移动的视线及音量动画，呈现绑定码和对话文字 |
| [watch_xiaozhi.cpp](../../firmware/main/services/watch_xiaozhi.cpp) | 管理连续语音对话与工作任务，将倾听、思考、播报、取消和错误状态提供给 Lua |
| [bootstrap.cpp](../../firmware/main/services/xiaozhi/bootstrap.cpp) | 使用手表 MAC 和 NVS 中的 UUID 查询官方配置，处理首次绑定。ETOS 自行管理固件更新 |
| [channel.cpp](../../firmware/main/services/xiaozhi/channel.cpp) | 根据配置连接 MQTT/TLS 与 AES-CTR UDP 音频通道，或连接 WSS，支持 WebSocket 1、2、3 版音频封装 |
| [voice.hpp](../../firmware/main/services/xiaozhi/voice.hpp) | 调用 ETOS 的 ES7210 和 ES8311 驱动，以 16 kHz 单声道录音，按 60 ms 编码 Opus，解码回复并送扬声器 |

这一版使用自动断句的半双工语音和 v1 设备绑定。上游的唤醒词、回声消除、MCP 工具和整机更新属于后续功能。对接依据见[官方绑定规范](https://github.com/78/xiaozhi-esp32/blob/main/docs/ota.md)、[MQTT 与 UDP 协议](https://github.com/78/xiaozhi-esp32/blob/main/docs/mqtt-udp.md)和 [WebSocket 协议](https://github.com/78/xiaozhi-esp32/blob/main/docs/websocket.md)。
