<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# package/services/NullEthernet 架构（L4）

## 1. 职责与背景

`package/services/NullEthernet` 是 piano（Xiaomi Pad 8 Pro，SM8750 "sun"，macOS 27.3）的
**L4 纯软件空以太网服务**：提供一个内置、无硬件后台的 en0 身份——固定本地管理 MAC
`02:50:49:41:4e:01`（"PIAN"）、1 Gbps 全双工链路、所有 TX 包丢弃。

参考实现（`refs/tablets/mccding_Snapdragon8Elite-Hackintosh/drivers/PianoNullEthernet/PianoNullEthernet.cpp`，
BSD-2-Clause-Patent）说明了它为什么存在：`IOTimeSyncClockManager` 从内置网络接口的 MAC
推导 TimeSync clock identifier；没有内置接口时 TimeSync clock 不注册，`clocksyncd` 等待它，
而 `WindowServer`（QuartzCore 的 TimeSync clock）又等待 `clocksyncd`，登录会话因此永远不显示。
参考实现还承担 Wi-Fi 接管 en0 时的"启动级永久让位"职责：Wi-Fi 通过
`callPlatformFunction("PianoNullEthernetStandDown")` 让空接口同步下线，且该让位在整个启动周期内
不可被 `IOResources` 的重新匹配撤销。

本模块重建这些可移植语义（固定身份、link 状态、内置标记、无 BSD wait 特性标志、TX 丢弃计数、
启动级 stand-down 锁存），以 IORegistry 属性 + C ABI 暴露。参考实现中
`IOEthernetController` / `IOEthernetInterface` 的接口层（medium 字典、`attachInterface`、
`detachInterface`、`publishResource("PianoNullEthernet")`、IONetworkFamily 的 `outputPacket`）
依赖网络族头文件，`scripts/piano/mock_xnu/` 不提供这些头，也不在本 L4 模块范围内；后续网络栈集成
需在 L3/IONetworkFamily 一侧连接（见 §8）。

## 2. 层边界

- `build.mk`：`DEPS := Common Contracts Board`，`INCS := . core/Common core/Contracts core/Board`，
  `IQUOTES := .`，`PROBE_TYPES := cxx,c`，`SRCS := NullEthernetService.cpp`，
  `KERNEL_SRCS := xnu/NullEthernetXnu.cpp`，15 个显式 `EXPORTS`。
  不使用 `HOST_ONLY_SRCS` / `DEBUG_SHELL_SRCS` / `BRINGUP_SRCS`，生产源文件无 `weak_import`。
- **零 L3 驱动/兄弟 L4 服务 `#include`**。只通过 `BootArgsContract.h`（`FEATURE_SW_NULL_ETH`、
  `featureGetStage`）和纯字符串 IORegistry 属性交互。
- `NullEthernetService.h/.cpp` 是纯 freestanding C++20：零 IOKit 头、零堆、零静态构造器、无浮点。
  `libNullEthernet.a` 只含 `NullEthernetService.o`，经 `archive-gate.sh` 检查 0 ctor 与 15 个导出符号。
- `xnu/NullEthernetXnu.h/.cpp` 是 XNU 适配层（`KERNEL_SRCS`），只包含 `<IOKit/...>`、
  `<libkern/c++/...>`、`../NullEthernetService.h` 与自身头；主机测试用
  `scripts/piano/mock_xnu` 编译。平台差异全部由 IOKit/mock 头吸收，生产源文件无 `#ifdef` 分支
  （仅头文件保护与 C ABI 的 `extern "C"` 守卫）。

## 3. 常量与匹配

| 项 | 值 |
|---|---|
| 特性开关 | `FEATURE_SW_NULL_ETH`，boot-arg `piano-nulleth`，默认 `0` (`DRV_STAGE_INERT`) |
| 固定 MAC | `{ 0x02, 0x50, 0x49, 0x41, 0x4E, 0x01 }`，本地管理、单播（首字节 bit1=1、bit0=0） |
| 链路速率 | `PIANO_NULLETH_LINK_SPEED = 1000000000ULL`（1 Gbps 全双工） |
| 特性标志 | `PIANO_NULLETH_FEATURE_NO_BSD_WAIT = 0x001`（`kIONetworkFeatureNoBSDWait`） |
| link status | `PIANO_NULLETH_LINK_STATUS_VALID = 0x1`（`IFM_AVALID`）、`ACTIVE = 0x2`（`IFM_ACTIVE`） |
| 平台函数 | `PIANO_NULLETH_PFN_STAND_DOWN = "PianoNullEthernetStandDown"` |
| IOKit 匹配 | `PianoNullEthernetService` / `PianoBoardNub` / `"xiaomi,piano-nulleth"`（`BootstrapDevices.def` 已声明，probeScore 1000） |

`BootstrapDevices.def` 已发布 0 MMIO 窗口的 `piano-nulleth` nub 以及对应 personality；本模块
不修改共享文件，也不包含 Bootstrap。

## 4. 阶段阶梯

`featureGetStage(FEATURE_SW_NULL_ETH)` 从 Contracts 的统一 boot-args 存储读取；缺省、非法或越界值
一律回退为 INERT（由 Contracts 保证，本模块再显式校验一次）。

| Stage | 核心 `piano_nulleth_init()` | `active` | `linkUp` | `IOLinkStatus` | XNU `probe()` / `start()` |
|---|---|---|---|---|---|
| 0 `INERT`（默认） | 返回 `TRUE`，stage 保持 INERT | `FALSE` | `FALSE` | VALID | `probe()` 返回 `nullptr`；`start()` 返回 `false`，且 **0 次** `mapDeviceMemoryWithIndex()` |
| 1 `SURVEY` | 校验固定 MAC/config（单播、本地管理、6 字节、速率/特性标志非零），不碰硬件 | `FALSE` | `FALSE` | VALID | 匹配（score 1000）、`start()` 发布属性并 `registerService()` |
| 2 `INIT` | 在 stage 1 基础上准备接口软件状态 | `FALSE` | `FALSE` | VALID | 同 stage 1（link 仍 down） |
| 3 `ACTIVE` | 在 stage 2 基础上拉起链路 | `TRUE` | `TRUE` | VALID \| ACTIVE | 同 stage 1，`PianoNullEthernetActive = 1`，TX 丢弃开始计数 |

要点：

- nub 窗口数为 0，服务自身从不调用 `mapDeviceMemoryWithIndex()` / `getDeviceMemoryWithIndex()`。
  XNU `start()` 在 stage 0 于 `IOService::start()` 之前直接拒绝，`probe()` 也在任何映射之前拒绝。
- `piano_nulleth_drop_tx()` 只在 stage 3（`active && linkUp`）递增并返回新的累计值；其他阶段返回当前
  值不变。`piano_nulleth_stop()` / stand-down 之后不再计数，但累计值保留。
- stage 0 的 `piano_nulleth_init()` 返回 `TRUE`（无事可做，与同级 L3 `Backlight` 的约定一致）；
  "stage 0 拒绝"由 XNU `probe()`/`start()` 与 `init()` 的锁存检查保证。

## 5. 启动级 `stoodDown` 锁存

- `piano_nulleth_stand_down()` 或 `callPlatformFunction("PianoNullEthernetStandDown", ...)`
  把 `.bss` 全局 `gStoodDown` 置 `TRUE`，同步把 `active`/`linkUp` 置 `FALSE`、stage 置 INERT。
- 锁存期间 `piano_nulleth_init()` 返回 `FALSE`；XNU `init()` 返回 `false`、`probe()` 返回
  `nullptr`、`start()` 返回 `false`——任何 `IOResources` 重新匹配/新实例都不能重新认领 en0。
- `piano_nulleth_stop()`（XNU `stop()`/`free()` 调用）只关闭运行时状态（active/link/ stage），
  **不清除** `gStoodDown`，也不清 TX 累计值。
- 只有显式的 `piano_nulleth_reset()`（供主机测试/重新初始化）清除锁存、stage 与 TX 累计值。
- 与参考实现的差异：参考实现的 `callPlatformFunction` 在 `fInterface == nullptr` 时直接返回
  `kIOReturnSuccess` 而不置 `sStoodDown`；本实现按规格"调用即置锁存"，即使服务尚未 `start()`。

## 6. IORegistry 属性

在 `PianoNullEthernetService`（`this`）上发布：

| 属性 | 类型 | 值 |
|---|---|---|
| `IOMACAddress` | `OSData`（6 字节） | 固定 MAC |
| `IOBuiltin` | `OSBoolean` | `kOSBooleanTrue`（`OSBoolean::withBoolean(true)`） |
| `IOLinkStatus` | `OSNumber` 32-bit | `VALID`，stage 3 时 `VALID \| ACTIVE` |
| `IOLinkSpeed` | `OSNumber` 64-bit | `1000000000` |
| `IOFeatures` | `OSNumber` 32-bit | `0x001`（NoBSDWait） |
| `PianoNullEthernetActive` | `OSNumber` 32-bit | `0` / `1` |
| `PianoNullEthernetStoodDown` | `OSNumber` 32-bit | `0` / `1` |
| `PianoNullEthernetTxDrops` | `OSNumber` 64-bit | 丢弃的 TX 累计值 |

静态属性（MAC、Builtin、Speed、Features）在 `start()` 成功路径发布一次；状态属性在 `start()`、
`stop()` 与 stand-down 时刷新（stand-down 会带上最新的 `PianoNullEthernetTxDrops`）。

## 7. XNU 适配层与 `callPlatformFunction`

`class PianoNullEthernetService : public IOService`（`OSDeclareDefaultStructors` /
`OSDefineMetaClassAndStructors(PianoNullEthernetService, IOService)`）：

- `init(dictionary)`：先 `IOService::init()`；若 `piano_nulleth_is_stood_down()` 为真则返回 `false`
  （拒绝同一启动内创建新实例）。
- `probe(provider, score)`：`provider == nullptr`、锁存已置或 `featureGetStage == INERT` 时返回
  `nullptr`；否则 `*score = 1000` 并返回 `this`。全程零 map。
- `start(provider)`：`provider == nullptr` / 锁存 / stage 0 时返回 `false`；已启动则幂等返回 `true`。
  否则 `IOService::start()` → `piano_nulleth_init()` → 发布属性 → `registerService()`。任一发布失败
  调用 `stop(provider)` 并返回 `false`。
- `stop(provider)`：`piano_nulleth_stop()`（保留锁存与 TX 累计）→ 刷新状态属性 →
  `IOService::stop(provider)`。
- `free()`：`piano_nulleth_stop()`（保留锁存）→ `IOService::free()`。不释放/清空锁存。
- `callPlatformFunction(const OSSymbol *, ...)` 与 `callPlatformFunction(const char *, ...)`：
  函数名等于 `"PianoNullEthernetStandDown"` 时执行 `standDown()`：`piano_nulleth_stand_down()`、
  刷新状态属性、撤销服务（`NullEthernetWithdraw(this)`，见下）、`started_ = false`，返回
  `kIOReturnSuccess`。未知名字（以及 `nullptr`）委托给 `IOService::callPlatformFunction`
  （mock 对未知 C 字符串返回 `kIOReturnUnsupported`、对空 `OSSymbol` 返回
  `kIOReturnBadArgument`）。
- **`unregisterService()` 的头文件差异**：规格要求调用 `unregisterService()`，`mock_xnu` 的
  `IOService` 也提供它；但本机 XNU/KDK 的 `IOService.h`（以及 `refs` 中的 XNU 源码）只有
  `registerService()` 与 `terminate()`，没有 `unregisterService()`。为了同一份 `KERNEL_SRCS`
  既能在 mock 上测试、也能在真实内核头文件下编译，`NullEthernetWithdraw()` 用 SFINAE 重载
  探测成员：存在时调用 `unregisterService()`（mock 路径、以及将来补上该 API 的 IOService），
  否则调用 `terminate(kIOServiceSynchronous)`（同步撤销服务）。没有 `#ifdef` 分支；真实
  内核集成若提供 `unregisterService()` 会自动走前者。这也解释了为什么本模块能在
  `clang++ -fsyntax-only` 的真实 Kernel.framework 头文件下编译通过。

服务不持有任何 `IOMemoryMap`/`IODeviceMemory`，也没有 `#ifdef PIANO_HOST_TEST` 之类的分支。

## 8. 与参考实现（mccding/PianoNullEthernet）的对照与发现

- 参考实现直接继承 `IOEthernetController`（`#define __PRIVATE_SPI__` + IONetworkFamily 头）：
  - `getHardwareAddress()` 返回固定 `IOEthernetAddress`；
  - `start()` 创建 `IONetworkMedium`（`kIOMediumEthernetAuto | kIOMediumOptionFullDuplex`，
    速率 `1000 * 1000000ULL` = 1e9）→ `publishMediumDictionary` → `setSelectedMedium` →
    `setLinkStatus(kIONetworkLinkValid | kIONetworkLinkActive, medium, linkSpeed)` →
    `attachInterface(..., false)` → `fInterface->setProperty(kIOBuiltin, true)` →
    `fInterface->registerService(kIOServiceSynchronous)` → `publishResource("PianoNullEthernet")`；
  - `outputPacket()`：`++fTxDrops; freePacket(packet); return kIOReturnOutputDropped;`
  - `enable()`/`disable()`/`setPromiscuousMode()`/`setMulticastMode()`/`setMulticastList()`
    返回 `kIOReturnSuccess`；
  - `getFeatures()` 返回 `kIONetworkFeatureNoBSDWait`（值 0x001），避免在 `IOResources` 的
    首次匹配里启动时 `start()` 等待 IOBSD 却被 `IOResources` 自身未匹配卡死的死锁；
  - `sStoodDown` 是**函数级静态变量（boot-wide）**，`callPlatformFunction` 中
    `detachInterface(fInterface, true)` 同步解绑接口（使 IONetworkStack 丢弃 en0 名字），
    `stop()` 只解绑接口、不清 `sStoodDown`；
  - 参考实现的 `publishResource("PianoNullEthernet")` 用于放行
    `IOTimeSyncRootService` 的 gate（descriptor 在 `tooling/k27/kext/PianoNullEthernet.json`）。
- 本 L4 实现保留上述固定 MAC / 1 Gbps / 内置 / NoBSDWait / 启动级锁存 / TX 丢弃计数语义；由于
  `mock_xnu` 没有 IONetworkFamily，且本模块必须能在宿主与内核两种构建中编译，接口层改为在
  `PianoNullEthernetService` 上发布属性。`publishResource("PianoNullEthernet")`、
  `IONetworkMedium` 字典、`attachInterface`/`detachInterface` 未在本模块复现——后续把本服务接入
  `IOEthernetController`（或 IONetworkFamily 适配器）时，必须同时接上 resource gate 与接口
  同步 detach，否则 TimeSync 放行与 en0 让位语义不完整。
- 真实 XNU 的 `IOService` 没有 `unregisterService()`；若直接用该名字调用，真实内核构建会失败
  （`clang++ -fsyntax-only` 对 Kernel.framework 头文件已实测：仅此一处报错）。宿主 `mock_xnu`
  新增了 `unregisterService()`，本模块用上面的 SFINAE 重载在两条路径下都保持正确语义。
- 参考实现的 MAC 末字节为 `0x01`（"PIAN" + 序号 1），链路速率写法为 `1000 * 1000000ULL`，
  两者与本模块常量一致。

## 9. 文件

| 文件 | 内容 |
|---|---|
| `NullEthernetService.h` | C/C++ 兼容 ABI：常量、属性/平台函数键名、`piano_nulleth_*` 15 个函数 |
| `NullEthernetService.cpp` | 固定 MAC/速率/特性常量、stage 状态机、boot-wide 锁存、TX 丢弃计数（零堆、零静态构造器） |
| `xnu/NullEthernetXnu.h` | `PianoNullEthernetService : IOService` 声明（核心与 XNU 测试共享同一类布局） |
| `xnu/NullEthernetXnu.cpp` | IOService 生命周期、属性发布、两个 `callPlatformFunction` 重载、stand-down |
| `build.mk` | `DEPS := Common Contracts Board`、`SRCS`/`KERNEL_SRCS`、15 个 `EXPORTS` |
| `tests/nulleth_test.cpp` | 核心状态机 + 常量 + 锁存/stop/reset/TX 计数主机测试（ASan/UBSan） |
| `tests/nulleth_xnu_test.cpp` | 对 `scripts/piano/mock_xnu` 的 IOService 端到端测试（stage 0..3、属性、锁存、两个重载、stop/free） |
| `tests/run-host-tests.sh` | 头探针、生产编译 + archive-gate、内核适配编译 + 端到端测试（源 `host-test-common.sh`，输出 `TOTAL_CHECKS`） |
| `ARCHITECTURE.md` | 本文件 |

## 10. 验证

```sh
cd "$WS/UniXNU-piano"
make -f scripts/piano/piano.mk NullEthernet
bash scripts/check-device.sh --only NullEthernet --full
```

`tests/run-host-tests.sh` 由 `scripts/piano/host-test-common.sh` 驱动：C11/C++20 头探针 →
`SRCS` 非 ASan 生产编译（`-Wall -Wextra -Werror -fno-exceptions -fno-rtti
-Wframe-larger-than=2048`，零静态构造器）→ archive-gate（15 导出）→ `KERNEL_SRCS` 对
`mock_xnu` 的生产编译 → ASan/UBSan 两个测试二进制，最终打印 `TOTAL_CHECKS: <N>`。
