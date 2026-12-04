# 电池充电配置与电量估算算法

本文档说明 ETOS 手表固件针对 **X-Powers AXP2101** 电源管理芯片的充电配置策略、软件电量估算（SOC）算法设计及调试方法。

---

## 1. 硬件能力边界与问题根因

### 1.1 AXP2101 遥测能力

| 指标 | 是否支持 | 来源寄存器 | 说明 |
| --- | --- | --- | --- |
| 电池电压 `VBAT` | 支持 | `0x34–0x35` | 14-bit ADC，1 mV/LSB |
| 外部供电 `VBUS` / 系统电压 `VSYS` | 支持 | `0x38–0x39` / `0x3A–0x3B` | 14-bit ADC |
| 电流方向（充/放/待机） | 支持 | `REG_STATUS2 (0x01)` bits `[6:5]` | `01` 充电、`10` 放电、`00` 待机 |
| 充电阶段 | 支持 | `REG_STATUS2 (0x01)` bits `[2:0]` | `0` 涓流、`1` 预充、`2` CC、`3` CV、`4` Full、`5` 未充 |
| 芯片内置电量计 | 支持 | `REG_PERCENTAGE (0xA4)` | 芯片出厂默认曲线（按 4.2V 满电标定） |
| 实时充放电电流（mA）/ 库仑计 | **不支持** | 无 | AXP2101 硬件移除了电流 ADC 与库仑计 |

### 1.2 为什么此前充满仍卡在 95%

1. **充电截止电压与内置电量计曲线不匹配**：板级 BSP（`waveshare/esp32_s3_touch_amoled_1_75c/power_manager.c`）将恒压充电目标 `REG_CV_CHG_SET (0x64)` 设为 `0x02`（**4.1V**），而 AXP2101 内置电量计 `REG 0xA4` 默认按标准 **4.2V** 锂电曲线计算。电池充到 4.10V 停充后，在 4.2V 曲线中恰好只对应约 **92%–95%**。
2. **充电终止电流检测位被清零**：BSP 初始化写入 `REG_ITERM_CHG_SET (0x63) = 0x01`，只设置了 25 mA 阈值，却把 bit 4（`ITERM_EN`）写为 `0`，影响可靠的充满判停（`phase == 4`）。
3. **缺少软件满电锚定与滤波**：原实现直接透传 `REG 0xA4`，未处理插拔 USB 时的内阻压降跳变、负载撤销后的电压回弹以及电芯老化后的静置回落。

### 1.3 为什么保留 4.1V 充电策略

相比 4.2V，**4.1V 截止电压**（约对应化学容量的 90%）牺牲约 8%–10% 单次续航，但能显著减缓高电压区间电解液氧化和 SEI 增厚，将循环寿命延长 1.5–2 倍，并大幅降低开发板长期插 USB 调试/浮充时的鼓包风险。因此固件**保留 BSP 的 4.1V 设定**，通过开启 `ITERM_EN` 与软件 SOC 算法解决电量显示问题。

---

## 2. PMU 初始化修正

在不修改 `managed_components` 的前提下，固件在 [axp2101_battery.c](../firmware/main/axp2101_battery.c) 首次访问 PMU 时完成以下配置：

| 寄存器 | 地址 | 操作 | 说明 |
| --- | --- | --- | --- |
| `REG_ITERM_CHG_SET` | `0x63` | 置位 bit 4（`ITERM_EN`） | 保留 BSP 25 mA 阈值（`0x01 → 0x11`），启用截止电流判满 |
| `REG_CV_CHG_SET` | `0x64` | 只读不改 | 读取当前 CV 目标电压（BSP 默认 `0x02` = `4100 mV`），供算法自动选择 OCV 曲线 |

---

## 3. 软件电量估算算法（`battery_soc`）

核心实现为无 ESP-IDF 依赖的纯 C 模块：[battery_soc.h](../firmware/main/battery_soc.h) / [battery_soc.c](../firmware/main/battery_soc.c)。内部以 **0.01% 精度（`0..10000` centi-percent）** 维护电量状态，输出四舍五入后的 `0..100` 整数百分比。

### 3.1 处理流程

```mermaid
flowchart LR
    A["采样 VBAT / 充电阶段 / now_ms"] --> B["IR 内阻压降补偿"]
    B --> C["时间自适应 EMA 滤波<br/>(tau = 8s)"]
    C --> D["非线性分段 OCV-SOC 查表<br/>(4.1V / 4.2V 自动切换)"]
    D --> E["状态机单调性与限速约束<br/>(FULL 锚定 / CV 兜底 / 防回弹)"]
    E --> F["输出 0~100%"]
```

### 3.2 分段线性 OCV-SOC 查找表

主曲线针对 **4.1V CV** 标定，将 **4050 mV 映射为 100%**（在 4.10V 上限下预留 50 mV 余量，兼容电池老化后停充回弹更大与 ADC 误差），3400 mV 映射为 0%。若检测到 `REG 0x64 >= 4180 mV`（如改为 4.2V），自动切换到内置 4.2V 曲线（4150 mV 映射为 100%）。

| SOC (%) | 4.1V 模式 OCV (mV) | 4.2V 模式 OCV (mV) |
| ---: | ---: | ---: |
| 100 | 4050 | 4150 |
| 95 | 4010 | 4110 |
| 90 | 3970 | 4060 |
| 80 | 3905 | 3980 |
| 70 | 3845 | 3910 |
| 60 | 3795 | 3850 |
| 50 | 3755 | 3800 |
| 40 | 3725 | 3760 |
| 30 | 3695 | 3720 |
| 20 | 3660 | 3680 |
| 10 | 3600 | 3610 |
| 5 | 3530 | 3530 |
| 0 | 3400 | 3400 |

### 3.3 充放电内阻（IR）补偿

按手表常见 300–500 mAh 锂聚电池（内阻约 200–250 mΩ）与 200 mA 恒流充电估算：

| 阶段 | 电压补偿 | 目的 |
| --- | ---: | --- |
| `CHARGING_CC`（涓流/预充/恒流） | `-55 mV` | 抵消充电电流引起的端电压虚高，防止插上 USB 瞬间电量暴涨 |
| `CHARGING_CV`（恒压） | `-25 mV` | 恒压期电流逐步衰减，补偿量同步减半 |
| `DISCHARGING`（放电） | `+20 mV` | 补偿屏幕与主控带载压降 |
| `FULL` / `IDLE` | `0 mV` | 近似静置开路电压 |

### 3.4 电压滤波与充放切换

* 正常采样间隔内使用时间自适应 EMA：$\alpha = \frac{\Delta t}{\Delta t + \tau}$，其中 $\tau = 8000\,\text{ms}$。1 秒采样时有效平滑瞬态毛刺；息屏休眠数十分钟后唤醒时，大 $\Delta t$ 会让滤波电压快速贴合当前真实电压。
* 在**充电 ↔ 放电切换瞬间**（插拔 USB），电压滤波器立即对齐到新补偿后的 OCV，同时**保持当前 SOC 不变**，确保插拔线瞬间百分比零跳变。

### 3.5 状态机约束与边界处理

| 状态 | 方向约束 | 最大变化速率 | 特殊逻辑 |
| --- | --- | --- | --- |
| `FULL` | 只升不降 | 1% / 3 s | 平滑收敛至 **100%** 并锁定；冷启动直接处于 `FULL` 时立即报 100% |
| `CHARGING_CC` / `CHARGING_CV` | 只升不降 | 1% / 15 s | 未充满前上限封顶 **99%**；若 `CV` 阶段电压持续处于 `target_mv - 25 mV` 以上满 **5 分钟**（老化电芯漏电导致 `ITERM` 延迟触发），放开上限收敛至 100% |
| `DISCHARGING` | 只降不升 | 1% / 20 s（`VBAT <= 3500 mV` 时加速至 1% / 5 s） | 彻底消除息屏、关闭 Wi-Fi 或拔线后的电压回弹倒涨；低电段加快收敛避免延误告警 |
| `IDLE`（外接供电未充放） | 双向微调 | 1% / 30 s | `±3%` 死区内保持不动 |
| 异常电压 / 无电池 | — | — | 无电池时重置估计器；`VBAT` 超出 `2500–4600 mV` 时保留上次估计值或回退到 `REG 0xA4` |

---

## 4. 遥测诊断与单元测试

### 4.1 设备遥测字段

`DiagnosticsService` 的 `GetPowerTelemetry` 会同时输出硬件寄存器与算法结果，便于实机标定对比：

* `percentage`：软件算法最终输出电量（0–100）
* `raw_gauge_percentage`：AXP2101 `REG 0xA4` 原始值
* `battery_mv` / `vbus_mv` / `system_mv`：实时 ADC 电压（mV）
* `status1` / `status2`：充放电状态与方向
* `iprechg_cfg` (`0x61`) / `icc_cfg` (`0x62`) / `iterm_cfg` (`0x63`) / `cv_cfg` (`0x64`)：充电器配置寄存器

### 4.2 主机侧单元测试

测试用例位于 [watch_battery_soc_test.cpp](../firmware/tests/watch_battery_soc_test.cpp)，可在宿主机直接运行验证：

```bash
clang -std=c11 -Wall -Wextra -Werror -Ifirmware/main -c firmware/main/battery_soc.c -o /tmp/battery_soc.o
clang++ -std=c++20 -Wall -Wextra -Werror -Ifirmware/main firmware/tests/watch_battery_soc_test.cpp /tmp/battery_soc.o -o /tmp/watch_battery_soc_test
/tmp/watch_battery_soc_test
```

---

## 5. 相关文件

* [firmware/main/battery_soc.h](../firmware/main/battery_soc.h) / [firmware/main/battery_soc.c](../firmware/main/battery_soc.c) — SOC 估算算法实现
* [firmware/main/axp2101_battery.h](../firmware/main/axp2101_battery.h) / [firmware/main/axp2101_battery.c](../firmware/main/axp2101_battery.c) — AXP2101 驱动包装、PMU 配置修正与遥测读取
* [firmware/main/services/watch_services.cpp](../firmware/main/services/watch_services.cpp) — `GetPowerTelemetry` 诊断接口
* [firmware/main/shell/shell_loop.cpp](../firmware/main/shell/shell_loop.cpp) — UI 电量与“已充满”状态展示
* [firmware/tests/watch_battery_soc_test.cpp](../firmware/tests/watch_battery_soc_test.cpp) — 主机单元测试
