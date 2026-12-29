# package/services/HidSensors 架构（L4）

## 1. 职责

`package/services/HidSensors` 是 piano 的 **L4 HID 传感器服务**：把 L2.5 遥测槽
（`PowerTelemetryContract.h` 的 `telemetryReadSnapshot()` + `Contracts.c`）里的温度与双电池
数据，按 Apple Silicon 的 6 个 IOHID 传感器语义（usage page/usage、产品名、16.16 定点值）
对外暴露。它是**纯 L2.5 消费者**：

- 零硬件 MMIO、零 `mapDeviceMemoryWithIndex()`、零 L3 驱动/兄弟服务 include；
- `HidSensorsService.cpp` 只 include `types.h`、本模块头与 `PowerTelemetryContract.h`；
- 不订阅/轮询任何硬件，只读取 `telemetryReadSnapshot()` 的稳定快照；
- 新鲜度与定点换算全部复用 `HidSensorContract.h` 的内联真值函数
  （`hidSensorReadFresh()`、`hidSensorFixed16_16()`、`timeContractIsFresh()`）。

feature switch：`FEATURE_SW_HIDSENSOR`（boot-arg `piano-hidsensor`，模块名 `HidSensors`，
默认 stage 0 = INERT，见 `package/core/Contracts/FeatureSwitches.def`）。

## 2. 六个传感器（`HID_SENSOR_SENSOR_COUNT == 6`）

| index | 名称（`HID_SENSOR_NAME_*`） | usage page / usage | 输入 → 16.16 输出 |
| --- | --- | --- | --- |
| 0 | `eACC MTR Temp Sensor0` | `0xFF00` / `5` | `tempEaccMc / 1000` → °C |
| 1 | `pACC MTR Temp Sensor0` | `0xFF00` / `5` | `tempPaccMc / 1000` → °C |
| 2 | `GPU MTR Temp Sensor0` | `0xFF00` / `5` | `tempGpuMc / 1000` → °C |
| 3 | `gas gauge battery` | `0xFF00` / `5` | `tempBattMc / 1000` → °C |
| 4 | `Battery Current` | `0xFF08` / `2` | `sum(有效 pack*Ma) / 1000` → A |
| 5 | `Battery Voltage` | `0xFF08` / `3` | `avg(有效 pack*Mv) / 1000` → V |

- 温度为**有符号**毫摄氏度；负值按 `hidSensorFixed16_16()` 的对称舍入规则，饱和到
  `INT32_MAX` / `INT32_MIN`（`0x7FFFFFFF` / `-0x80000000`）。
- 电流单位是 mA：双包有效时分子为 `pack0Ma + pack1Ma`、分母 `1000`；只有一包有效时只用该包
  （分母仍为 `1000`）。
- 电压单位是 mV：双包有效时分子为 `pack0Mv + pack1Mv`、分母 `2000`（即两包平均 mV 再 /1000）；
  只有一包有效时分子为该包 mV、分母 `1000`。
- 两包都无效（`pack0Valid == FALSE && pack1Valid == FALSE`）时，index 4/5 视为无效通道，
  不计算、不伪造 0。

静态描述符真值表是导出的只读常量数组
`extern const HidSensorDescriptor piano_hidsensors_descriptor[6]`（名称/usage page/usage），
另提供 `piano_hidsensors_descriptors()` 访问器（stage ≥ INIT 才返回该表）。

## 3. Stage ladder 与真值规则

| Stage | `piano_hidsensors_init()` | activeMask | 描述符访问器 | `refresh()` / `read()` |
| --- | --- | --- | --- | --- |
| 0 `INERT` | 立即返回 TRUE；**零** `telemetryReadSnapshot()` | 0 | NULL | 返回 FALSE，不读遥测 |
| 1 `SURVEY` | 只读一次快照填 survey 元数据 | 0 | NULL | 返回 FALSE，不读遥测 |
| 2 `INIT` | 同 stage 1（一次 survey 快照） | 0 | 返回表 | 返回 FALSE，不读遥测（gated） |
| 3 `ACTIVE` | 同 stage 1；live 状态初始为空 | 0 | 返回表 | 实时：读快照、重算 6 路、更新 mask |

- **Survey 元数据**（`HidSensorSurvey`，`piano_hidsensors_survey()` 返回内部只读指针）：
  `snapshotReadable`、`identityValid`、`board[16]`、`soc[16]`、`cpuCount`、`channelMask`、
  `sampleContinuousUs`。`channelMask` 只表示快照中**存在**的通道（`has* == TRUE`，或至少一个
  pack 有效），**不表示新鲜**；新鲜由 `activeMask` 表示。stage 1 的 survey 只读一次；stage 1/2
  的 gated `refresh()`/`read()` 不重读快照。进入 ACTIVE 后每次成功 refresh 用最新快照更新
  survey 元数据；快照读取不稳定时 `snapshotReadable` 置 FALSE（其余字段保留上次成功值）。
- **新鲜度窗口**：默认 `PIANO_HIDSENSORS_DEFAULT_MAX_AGE_US = 10,000,000`（连续时钟，10 s）。
  `piano_hidsensors_set_max_age_us(us)` 可改（0 表示只接受 `nowUs == sampleContinuousUs`）；
  配置在 `init()` 中保留，`reset()` 恢复默认 10 s。`piano_hidsensors_max_age_us()` 查询当前值。
- **真值撤回**：`hidSensorReadFresh()` 对以下情况一律返回 `{ valid = FALSE, fixed16_16 = 0 }`，
  并让本次刷新**从零重算** `activeMask`（因此对应位被清除，绝不沿用旧值、绝不伪造 0）：
  - 快照不稳定（`telemetryReadSnapshot() == FALSE`）；
  - 通道缺失/无效（`has* == FALSE`，或两包均无效）；
  - 样点时间倒退（`nowUs < sampleContinuousUs`）；
  - `nowUs - sampleContinuousUs > maxAgeUs` 过期。
- **`refresh(nowUs)`**：仅 ACTIVE；每次读一个快照、对 6 路同时求值并整体替换
  `activeMask`/缓存读数。返回 TRUE 表示读到了稳定快照（即使所有通道都过期/缺失）。
- **`read(index, nowUs, out)`**：先清零 `*out`；仅 ACTIVE 且 index < 6 且 `out != NULL` 时，
  以该 `nowUs` 先执行一次 refresh（保证 `activeMask` 与返回读数同一时刻一致），再返回该路
  缓存读数：有效才返回 TRUE。非法 index / NULL / 非 ACTIVE 一律 FALSE + 零化。
- **`last_reading(index, out)`**：返回最近一次 refresh/read 的缓存读数，不读遥测；与
  `activeMask` 一致。XNU 包装层用它在一次 refresh 后发布 6 个属性，避免 6 次重复读快照。

## 4. 文件与层边界

| 文件 | 内容 |
| --- | --- |
| `HidSensorsService.h` | C11/C++20 兼容 C ABI：`HidSensorDescriptor`、`HidSensorSurvey`、`piano_hidsensors_descriptor[6]`、全部 `piano_hidsensors_*` 原型、属性键常量；零 IOKit/驱动头 |
| `HidSensorsService.cpp` | freestanding C++20 核心 + C ABI；单一零初始化 `.bss` 状态（`CoreState`），零堆、零浮点、零静态构造器；导出的描述符表是常量初始化只读数据 |
| `xnu/HidSensorsXnu.h` | `PianoHidSensorsService : IOService` 共享声明（内核与 mock 主机测试 ODR 一致） |
| `xnu/HidSensorsXnu.cpp` | XNU/IOKit 适配：`probe`/`start`/`stop`/`free`、`refreshAt`、`readSensor`、属性发布（`OSNumber`/`OSString`），编译时对 `scripts/piano/mock_xnu` 零 `#ifdef` 死代码 |
| `build.mk` | `DEPS := Common Contracts Board`、`PROBE_TYPES := cxx,c`、`INCS := . core/Common core/Contracts core/Board`、`IQUOTES := .`、`SRCS := HidSensorsService.cpp`、`KERNEL_SRCS := xnu/HidSensorsXnu.cpp`、12 个显式 `EXPORTS`；无 `HOST_ONLY_SRCS`/`DEBUG_SHELL_SRCS`/`BRINGUP_SRCS`，无 `weak_import` |
| `tests/hidsensors_test.cpp` | 核心 C ABI 端到端：描述符/usage、stage 0..3、survey、部分电池包、缺失通道、饱和/负数舍入、10 s 默认窗口、可配窗口、倒退时间、过期清 bit、`last_reading`、边界参数 |
| `tests/hidsensors_xnu_test.cpp` | 包装层 + mock_xnu：stage 0 probe/start 零 map、stage 1/2 属性与门控、stage 3 发布数值/`refreshAt`/`readSensor`、属性过期 `"absent"` 标记、stop/restart；全程 `mockMapCount() == 0` |
| `tests/run-host-tests.sh` | source `scripts/piano/host-test-common.sh`；C11/C++20 头探针、生产编译 + archive-gate（0 ctor、12 导出）、内核适配编译 + 两个 ASan/UBSan 测试，输出 `TOTAL_CHECKS: <N>` |

`build.mk` 不需要额外 include 路径：L4 层只使用 L0–L2.5 的公开头。

## 5. 导出的 C ABI（`EXPORTS`，共 12 个）

`piano_hidsensors_descriptor`（只读数组符号）、`piano_hidsensors_init`、`piano_hidsensors_reset`、
`piano_hidsensors_stage`、`piano_hidsensors_descriptors`、`piano_hidsensors_survey`、
`piano_hidsensors_refresh`、`piano_hidsensors_read`、`piano_hidsensors_last_reading`、
`piano_hidsensors_active_mask`、`piano_hidsensors_set_max_age_us`、`piano_hidsensors_max_age_us`。

## 6. `PianoHidSensorsService`（`xnu/HidSensorsXnu.{h,cpp}`）

匹配 L4 Bootstrap 注册的软件 `PianoBoardNub`：`IONameMatch = "xiaomi,piano-hidsensors"`、
`IOClass = PianoHidSensorsService`、`IOProviderClass = PianoBoardNub`、bundle id
`org.unixnu.piano.HidSensors`（见 `package/services/Bootstrap/BootstrapDevices.def`，本模块不修改它）。
该 nub **0 个设备内存窗口**；本类在任何 stage 都**从不调用** `mapDeviceMemoryWithIndex()`。

- `probe(provider, score)`：`provider == NULL` 或 stage 0 → `nullptr`（score 不变、零 map）；
  stage 1..3 → 设置 `score = 1000` 并返回 `this`。
- `start(provider)`：stage 0 直接返回 `false`（零 map、不注册）；已 started 返回 `true`；
  否则 `IOService::start()` → `piano_hidsensors_init()` → `started_ = true` →
  `publishMetadata()` → 若 ACTIVE，再用 `archTimerNowUs()` 执行一次 live refresh 并
  `publishState()` → `registerService()`。
- `stop(provider)` / `free()`：`piano_hidsensors_reset()`、`started_ = false`、调用父类。
- `refreshAt(nowUs)`：未 started → `false`；否则 `piano_hidsensors_refresh(nowUs)` 并
  `publishState()`（非 ACTIVE / 快照失败 / 过期时属性同步撤回）；返回核心 refresh 的结果。
- `readSensor(index, nowUs, out)`：先清零 `*out`；未 started → `false`；调用
  `piano_hidsensors_read()`；ACTIVE 下随后 `publishState()` 保持属性与最新读数一致。
- **零 `#ifdef` 主机/内核分叉**：仅用 `#if __has_include(<libkern/c++/OSNumber.h>)` /
  `OSString.h` 做真实 XNU 头文件兼容探测（与现有模块一致），全部逻辑单一路径。

### 属性

| 键 | 类型 | 发布时机 / 含义 |
| --- | --- | --- |
| `SensorCount` | `OSNumber`(32) | 恒为 6，stage ≥ SURVEY |
| `ActiveSensorMask` | `OSNumber`(32) | 最近 refresh/read 的新鲜有效位（bit i = sensor i）；stage 1/2 恒 0，过期/失败后清 0 |
| `PrimaryUsagePage` | `OSNumber`(32) | `0xFF00`（温度页，主导 usage） |
| `PrimaryUsage` | `OSNumber`(32) | `5`（温度 usage） |
| `SurveySnapshotReadable` | `OSNumber`(32) | survey 快照是否可读（0/1） |
| `SurveyChannelMask` | `OSNumber`(32) | survey 快照的通道存在位（不含新鲜语义） |
| `HidSensor<i>Name` | `OSString` | 静态描述符名称，仅 stage ≥ INIT 发布 |
| `HidSensor<i>UsagePage` | `OSNumber`(32) | 静态 usage page，仅 stage ≥ INIT 发布 |
| `HidSensor<i>Usage` | `OSNumber`(32) | 静态 usage，仅 stage ≥ INIT 发布 |
| `HidSensor<i>Value` | `OSNumber`(32) 或 `OSString "absent"` | **仅 ACTIVE**：该路 fresh/valid 时为 16.16 有符号读数（按 32 位位型存于 OSNumber）；失效/过期/缺失时写 `"absent"` 标记而不是旧值 |

**为什么 stale 用 `"absent"` 而不是 `removeProperty`**：已核对
`scripts/piano/mock_xnu/IOKit/IOService.h` 的 `IORegistryEntry` 只提供
`setProperty`/`getProperty`，**没有** `removeProperty()` 与 `hasProperty()`。为了让内核构建与
主机 mock 走同一路径（不引入死 `#ifdef` 或不可测试的内核分支），属性撤回采用显式类型化标记：
消费者必须检查属性为 `OSNumber` 且 `ActiveSensorMask` 对应位为 1；旧值不会以数字形式残留。
`ActiveSensorMask` 是有效性的权威来源。

## 7. 内存 / 栈帧 / 静态构造器

- `HidSensorsService.cpp` 的唯一全局状态 `CoreState gCore` 是零初始化 `.bss`（无构造函数、
  无默认成员初始化器）；描述符表为常量初始化只读数据。
- `SRCS` 零堆、零 STL、零浮点；使用 `-Wframe-larger-than=2048` 约束栈帧（本模块局部变量均为
  小结构体）。
- `KERNEL_SRCS` 在 mock_xnu 主机编译下同样零 `__GLOBAL__sub_I_` / `__mod_init_func`。
- 无 `weak_import`、无 `SYSCTL_*`、无 retired-board 标识符。

## 8. 验证

```sh
cd "<device repo>"
make -f scripts/piano/piano.mk HidSensors
bash package/services/HidSensors/tests/run-host-tests.sh
bash scripts/check-device.sh --only HidSensors --full
```

`run-host-tests.sh` 通过 `host-test-common.sh` 完成：头探针、生产编译 + archive-gate（0 ctor、
12 导出符号）、内核包装编译（mock_xnu）、两个 ASan/UBSan 测试。会话验证结果：
`hidsensors_test` 307 checks + `hidsensors_xnu_test` 212 checks = `TOTAL_CHECKS: 519`。
