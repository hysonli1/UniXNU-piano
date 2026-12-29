# package/services/AppleSmc 架构（L4）

## 1. 职责

`package/services/AppleSmc` 是 piano（Xiaomi Pad 8 Pro，SM8750，macOS 27.3）的 **L4 AppleSMC 桥接服务**。
主板上没有 SMC，本服务以普通 `IOService`（**绝不继承 `AppleSMCFamily`**）代替 `AppleSMC.kext` 的角色，
向 `powerd`（clientType 1）与 `libSMC`（clientType 0，需显式 opt-in）提供 macOS 27.3 的
`0x50`（80 字节）/`0xA8`（168 字节）`SMCKeyData` 线协议，并把充电上限写入转交给 `PowerBattery`：

1. 用 `SmcBridgeContract.h` 的 `smcBridgeShouldPublish()` 做 **DT 冲突护栏**：`/chosen` 或 provider
   上存在 `"usb-c-smc-pwr"` 时拒绝发布/启动（不 `registerService()`）；
2. 用 `smcBridgeClientAllowed()` 做 **调用者权限门**：默认只允许 `clientType == 1` 且
   `CALLER_PRIV_PLATFORM_ENTITLED`（`isPlatformBinary && hasSocLimitEnt && hasSmcAccessEnt`）；
   `clientType == 0` 默认拒绝，只有显式 opt-in 才允许；其他类型一律拒绝；
3. 用 `smcBridgeHandleCall()` / `smcBridgeValidChargeLimit()` 实现键语义：
   `CHLS` / `BSCL` / `MSHP` / `BSEC` / `BSEI`；
4. Stage 3 的合法 `WRITE_BYTES` 通过可注入 sink 写入 `PowerBattery`
   （XNU 适配层调用 `callPlatformFunction(CROSS_PFN_POWER_CHARGE_LIMIT, false, &percentU32, nullptr, nullptr, nullptr)`）；
5. 发布 `PianoSmcActive`、`PianoSmcCollisionRefused`、`PianoSmcChargeLimitPct`、`PianoSmcHpmEnabled` 四个
   IORegistry 属性。

## 2. 层边界

- `build.mk`：`DEPS := Common Contracts Board`，`INCS := . core/Common core/Contracts core/Board`，
  `SRCS := AppleSmcService.cpp`，`KERNEL_SRCS := xnu/AppleSmcXnu.cpp`，14 个显式 `EXPORTS`。
- **零 L3/L4 依赖**：不 `#include` 任何 `drivers/*` 或 sibling `services/*`，不引用它们的符号。
  与 `PowerBattery` 的唯一耦合是运行时 `callPlatformFunction(CROSS_PFN_POWER_CHARGE_LIMIT, ...)` 字符串。
- `AppleSmcService.h/.cpp` + `AppleSmcProtocol.h` 是纯 freestanding C++20/C11：零 IOKit 头、零堆分配、
  零静态构造器、零浮点、无 `weak_import`；`libAppleSmc.a` 只含 `AppleSmcService.o`。
- `xnu/AppleSmcXnu.h/.cpp` 是内核适配层（`KERNEL_SRCS`），只包含 `../AppleSmcService.h`、
  `AppleSmcXnu.h`、Contracts 头与 IOKit/XNU 头；提供 `PianoAppleSmcService : IOService`，
  只匹配 Bootstrap 发布的软件 `PianoBoardNub` `"xiaomi,piano-smc"`（**0 个 MMIO 窗口**，
  从不调用 `mapDeviceMemoryWithIndex()`）。host 测试用 `scripts/piano/mock_xnu` 编译同一份源码。

## 3. 线协议（macOS 27.3 `SMCKeyData`，`AppleSmcProtocol.h`）

`0x50` 与 `0xA8` 共享 `0x30` 字节头；`0xA8` 把 `bytes[]` 从 32 字节扩到 120 字节（`0x30 + 120 == 0xA8`）。
多字节字段按 little-endian 主机序（arm64）存放。偏移与参考
`refs/tablets/onepluspad-2pro-macos/drivers/soc/power/SmcChargeLimit.h` 的 `SmcKeyData`
及 `tests/smc.cpp` 完全一致，并由头文件 `static_assert` 与测试双重固定：

| 偏移 | 大小 | 字段 | 含义 |
| --- | --- | --- | --- |
| `0x00` | 4 | `key` | FourCC（主机序 U32，例如 `'CHLS'` = `0x43484C53`，线上字节 `53 4C 48 43`） |
| `0x04` | 6 | `vers[6]` | 版本 |
| `0x0a` | 2 | `reserved0[2]` | 保留 |
| `0x0c` | 16 | `pLimit[16]` | keyInfo 描述区 |
| `0x1c` | 4 | `dataSize` | keyInfo.dataSize |
| `0x20` | 4 | `dataType` | keyInfo.dataType |
| `0x24` | 1 | `dataAttributes` | 属性 |
| `0x25` | 3 | `reserved1[3]` | 保留 |
| `0x28` | 1 | `result` | SMC 结果：`0x00` OK / `0x81` BadParam / `0x84` NotFound / `0xB8` IndexOOB |
| `0x29` | 1 | `status` | 状态（响应中保持 0） |
| `0x2a` | 1 | `data8` | 命令选择：`5` READ_BYTES、`6` WRITE_BYTES、`8` GET_KEY_FROM_INDEX、`9` READ_KEYINFO |
| `0x2b` | 1 | `reserved2` | 保留 |
| `0x2c` | 4 | `data32` | cmd 8 的 index |
| `0x30` | 32 / 120 | `bytes[]` | payload（`0x50` 低 32 字节；`0xA8` 低 32 字节为命令数据，其余响应中清零） |

`PianoSmcKeyData`（`0x50`，80 字节）与 `PianoSmcKeyDataV2`（`0xA8`，168 字节）都带精确
`sizeof`/`offsetof` 断言；`offsetof(PianoSmcKeyData, bytes) + 120 == 0xA8` 与参考一致。
`pianoSmcWireDecode`/`pianoSmcWireEncode` 只接受这两个长度（入/出必须相等），整块先清零再逐字段写，
`0xA8` 的 `0x50..0xA7` 响应恒为 0；`inBuf == outBuf`（原地）安全，因为先解码再编码。

## 4. 键语义（全部委托 `SmcBridgeContract.h`）

| key / 命令 | 行为 | result |
| --- | --- | --- |
| 任意 key，`cmd 8`（GET_KEY_FROM_INDEX） | 立即返回，不枚举任何键（停止 PerfPowerServices 自旋）；`key=0`、`dataSize=0`、`data8=8` | `0xB8` |
| `'MSHP'` READ_KEYINFO/READ_BYTES，HPM 关闭（默认） | NotFound，**不返回假 0**（避免 smcSupportsHPM 缓存 false-zero） | `0x84` |
| `'MSHP'`，HPM 开启 | KEYINFO：`dataSize=1`；READ_BYTES：payload `[1]`，`dataSize=1` | `0x00` |
| `'CHLS'` / `'BSCL'` READ_KEYINFO | `dataSize=2` | `0x00` |
| `'CHLS'` / `'BSCL'` READ_BYTES | `dataSize=2`，`bytes[0]=chargeLimit`、`bytes[1]=chargeFlags` | `0x00` |
| `'CHLS'` / `'BSCL'` WRITE_BYTES，`dataSize==2` | 校验 `0` 或 `55..100`（`smcBridgeValidChargeLimit`）；Stage 3 且 sink 接受后提交 `chargeLimit`/`chargeFlags` | `0x00` |
| `'CHLS'` / `'BSCL'` WRITE_BYTES，非法值或 `dataSize != 2` | 拒绝，状态与 sink 均不受影响 | `0x81` |
| `'BSEC'` / `'BSEI'` READ_BYTES | 只读 1 字节：`bsecEnabled` / `bseiValue` | `0x00` |
| 其他 key/命令 | NotFound，响应 key/dataSize 回显、payload 清零 | `0x84` |

错误优先级：调用者权限门 → 阶段（0/1 全部拒绝）→ 线长度 → Stage 2 只读 → 值/键语义。
线长度非法（NULL、`inLen != outLen`、非 `0x50`/`0xA8`）返回 `PIANO_SMC_CALL_BAD_ARGUMENT`；
若输出缓冲本身是合法的 `0x50`/`0xA8`，则在其中清零并写入 `result = 0x81`
（`SMC_BRIDGE_RES_BAD_PARAM`）；若输出长度本身非法则完全不写。

## 5. 阶段阶梯（`FEATURE_SW_SMC`，boot-arg `"piano-smc"`）

| Stage | 启动行为 | XNU `probe()` / `start()` | 客户端调用 |
| --- | --- | --- | --- |
| 0 `INERT`（默认） | 无任何操作 | `probe()` 返回 `nullptr`；`start()` 返回 `false`，**0 次** `mapDeviceMemoryWithIndex()`、不注册 | 全部 `NOT_READY` |
| 1 `SURVEY` | 仅检查 `/chosen` 与 provider 的 `"usb-c-smc-pwr"` 冲突护栏；无冲突则发布属性并 `registerService()` | 无冲突时启动成功 | 全部拒绝（`kIOReturnNotReady`） |
| 2 `INIT` | 只读绑定 SMC 状态 | 启动成功 | 读正常；任意 `WRITE_BYTES` 返回 `kIOReturnNotPermitted` / `NOT_PERMITTED`，不改状态、不调 sink |
| 3 `ACTIVE` | 完整运行时服务 | 启动成功 | 鉴权后的 `0x50`/`0xA8` 调用；合法 `CHLS`/`BSCL` 写提交状态并转发 sink |

Stage 0 的 `probe()`/`start()` 判断发生在任何映射或 `IOService::start()` 之前。DT 冲突时
（Stage 1..3）`piano_smc_init()` 返回 `FALSE`，stage 回到 `INERT`，`PianoSmcCollisionRefused = 1`、
`PianoSmcActive = 0`，且不调用 `registerService()`。

## 6. 充电上限写入（事务性 + 运行时 sink）

- 核心 API `piano_smc_set_charge_limit_sink(sink, ctx)` 注入 `BOOL (*)(VOID *, UINT8 pct)`。
  `SRCS` 内没有任何 L3/L4 引用；host 测试用记录型假 sink。
- Stage 3 的 `CHLS`/`BSCL` `WRITE_BYTES`：先把 `SmcState` 复制到临时副本，调用
  `smcBridgeHandleCall()` 校验/计算，再调用 sink(新百分比)。只有 sink 返回 `TRUE` 才提交 `SmcState`；
  sink 缺失或拒绝则本次调用返回 `PIANO_SMC_CALL_FAILED`（XNU `kIOReturnError`）、输出 `0x81`、
  `chargeLimit/chargeFlags` 与 `PianoSmcChargeLimitPct` 保持旧值。不会把「拒绝」误报成成功。
- XNU 适配层在 `start()` 绑定 C 链接 trampoline `PianoSmcXnuChargeLimitSink`，其
  `PianoAppleSmcService::forwardChargeLimit(pct)` 以 `UINT32 value = pct` 调
  `chargeLimitTarget_->callPlatformFunction(CROSS_PFN_POWER_CHARGE_LIMIT, false, &value, nullptr, nullptr, nullptr)`，
  与 `PowerBattery` 的 `const UINT32 *` 参数约定一致；返回 `kIOReturnSuccess` 才算 sink 接受。
- `setChargeLimitTarget(IOService *)` 是非拥有引用；未绑定 target 时所有充电写返回 `kIOReturnError`。

## 7. XNU 适配层（`PianoAppleSmcService : IOService`）

- `init()` 归零 `chargeLimitTarget_`/`started_`；`free()` 重置核心并调用父类。
- `probe(provider, score)`：provider 为空或 `featureGetStage(FEATURE_SW_SMC) == INERT` 时返回 `nullptr`
  （不动 `*score`）；否则 `*score = 1000` 并返回 `this`。
- `start(provider)`：Stage 0 直接 `false`，零映射；否则先 `IOService::start(provider)`，再检查
  `IORegistryEntry::fromPath("/chosen", gIODTPlane)` 与 provider 的 `"usb-c-smc-pwr"` 属性
  （存在即冲突，与属性值类型无关）。无冲突时 `piano_smc_init(FALSE)`、绑定 sink、发布四个属性、
  `registerService()`；冲突时发布 `PianoSmcCollisionRefused = 1` 等属性后返回 `false`。
- `stop(provider)`：`started_ = false`、`piano_smc_reset()`（清空 stage/状态/冲突/设置/sink），
  再调用父类 `stop`。
- `handleKeyCall(clientType, creds, inBuf, inLen, outBuf, outLen)`：host/mock 友好的 key 调用入口
  （不依赖 mock_xnu 中缺失的 `IOUserClient` 头）。未启动返回 `kIOReturnNotReady`；否则调用
  `piano_smc_call()` 并映射：`OK → kIOReturnSuccess`，`BAD_ARGUMENT → kIOReturnBadArgument`，
  `NOT_PRIVILEGED`/`NOT_PERMITTED → kIOReturnNotPermitted`（mock_xnu 无 `kIOReturnNotPrivileged`），
  `NOT_READY → kIOReturnNotReady`，`FAILED → kIOReturnError`。成功调用后刷新属性。
- 属性（`OSNumber`，32 位）：`PianoSmcActive`（已成功启动/注册为 1，冲突或未启动为 0）、
  `PianoSmcCollisionRefused`（冲突为 1）、`PianoSmcChargeLimitPct`（当前 0 或 55..100）、
  `PianoSmcHpmEnabled`（HPM 开启为 1，默认 0）。每次成功 key 调用与 `setHpmEnabled()` 后刷新。
- 配置/测试入口：`setAllowType0(bool)`、`setHpmEnabled(bool)`、`stage()`、`chargeLimitPct()`。

## 8. 文件

| 文件 | 内容 |
| --- | --- |
| `AppleSmcProtocol.h` | 纯 freestanding `0x50`/`0xA8` KeyData 结构、精确偏移断言、LE 线编解码 |
| `AppleSmcService.h` | C11 兼容 C ABI：属性/客户端常量、`PianoSmcCallStatus`、sink 类型、`piano_smc_*` 声明 |
| `AppleSmcService.cpp` | freestanding 核心：阶段阶梯、冲突裁决、权限门、线协议分发、事务性充电写 |
| `xnu/AppleSmcXnu.h` | `PianoAppleSmcService : IOService` 声明 + host 测试入口 |
| `xnu/AppleSmcXnu.cpp` | XNU 适配层：`/chosen`+provider 冲突检查、属性、PFN 转发、`kIOReturn` 映射 |
| `build.mk` | `DEPS := Common Contracts Board`、`PROBE_TYPES := cxx,c`、`SRCS`/`KERNEL_SRCS`/14 个 `EXPORTS` |
| `tests/applesmc_test.cpp` | 核心 ASan/UBSan 测试：offset、codec、权限门、阶段阶梯、键语义、bad size、原地缓冲 |
| `tests/applesmc_xnu_test.cpp` | mock_xnu 端到端：Stage 0/1/2/3、`/chosen`/provider 冲突、属性、PFN 转发、回滚 |
| `tests/run-host-tests.sh` | C11/C++20 头探针、production/archive gate、上述两个测试（输出 `TOTAL_CHECKS`） |

## 9. 验证

```sh
cd "<device repo>"            # UniXNU-piano
make -f scripts/piano/piano.mk AppleSmc
bash package/services/AppleSmc/tests/run-host-tests.sh
bash scripts/check-device.sh --only AppleSmc --full
```

host 测试验证上述全部合同行为；未进行真机/内核启动验证，`PianoSmcActive` 等属性只在 mock IOKit 上验证。
