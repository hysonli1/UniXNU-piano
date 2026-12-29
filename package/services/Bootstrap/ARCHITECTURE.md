# package/services/Bootstrap 架构（L4）

## 1. 职责

`package/services/Bootstrap` 是 piano 的 **L4 启动编排服务**，把 L2 的早/晚启动钩子、L2.5 的启动参数与日志契约、以及 L3 驱动的 IOKit 匹配清单串成一次确定性启动：

1. 合并 legacy boot-args（`PE_boot_args()->CommandLine`）与 `/chosen` 的 `piano-boot-args` 扩展参数到 4 KiB 统一存储；
2. 安装 `DebugUtil` 的 boot-arg 查找回调，设置 `TAG_CORE` 默认级别掩码，并应用 `piano-log-*` 覆盖；
3. 初始化 4 KiB `BootLog` 环并记录 `early-bootstrap` checkpoint；
4. 运行 `board_init_run_early()`（L0_CORE..L1_SOC）与 `board_init_run_storage()`（..L2_STORAGE）；
5. 在 `start()` 中（boot-args 合并之后）从 `BootstrapDevices.def` 发布 12 个软件 `PianoBoardNub`（`piano-backlight` / `piano-touch` / `piano-power` / `piano-thermal` / `piano-keyboard` / `piano-buttons` / `piano-nulleth` / `piano-smc` / `piano-hidsensors` / `piano-policy` / `piano-usb` / `piano-adsp`，硬件 nub 挂载 `IODeviceMemory::withRange()` 窗口但不做 `map()` 或 MMIO，纯软件 L4 nub 窗口数为 0），用于 `< 16 MiB` QUPv3 引擎与 Stage 2/3 设备；
6. 把 `BootstrapDevices.def` 中的 19 条纯字符串 L3/L4 驱动匹配个性（7 条 `IOPlatformDevice` + 12 条 `PianoBoardNub`）注册进 `gIOCatalogue`；
7. 运行 `board_init_run_late()`（L5_POST_PERIPH）并 `registerService()`。

`piano_bootstrap_run` / `piano_bootstrap_run_late` 幂等；`piano_bootstrap_reset()` 复位幂等标志与 boot-args 存储（供测试/重新初始化）。

## 2. 层边界

- `build.mk`：`DEPS := Common Contracts OsProfile Qcom Board`，`INCS := . core/Common core/Contracts core/OsProfile core/Board soc/Qcom`。
- **零 L3 依赖**：本模块不 `#include` 任何 `drivers/*` 文件，也不引用 L3 符号。L3 驱动由 `piano_bootstrap_personalities()` 返回的**纯字符串** IOKit 个性（`IOClass`/`IOProviderClass`/`IONameMatch`/`CFBundleIdentifier`/`IOProbeScore`）解耦，由 IOKit 在运行时匹配。
- `BootstrapService.h/.cpp` 是纯 freestanding C++20：零 IOKit 头、零堆、零静态构造器、无浮点；`libBootstrap.a` 只含 `BootstrapService.o`，经 `archive-gate.sh` 检查 0 ctor 与 7 个导出符号。
- `xnu/BootstrapXnu.h/.cpp` 是 XNU 适配层（`KERNEL_SRCS`，`STAGE := kernel`），只包含 `../BootstrapService.h`、`BootstrapXnu.h` 与 XNU/IOKit 头；提供 `debug_bootarg_u64`、`debug_console_log_write` 两个强符号（对应 `DebugUtil.cpp` 的 weak 平台接缝），并定义 `PianoBoardNub : IOService`（`compareName` 同时匹配节点名与 `compatible` 属性）与 `PianoBootstrapService : IOService`。它不进入 `libBootstrap.a`，由 `scripts/build-piano-core.py` 与 `scripts/piano/piano.mk` 按内核标志编译。

## 3. 为什么 `gIOCatalogue->addDrivers` 在 `start()` 而不是静态构造器

- L0..L2.5 与 L4 的 `BootstrapService.cpp` 受 `archive-gate.sh` 约束：**禁止** `__GLOBAL__sub_I_` / `__mod_init_func` 静态构造器；`BootstrapXnu.cpp` 同样不定义任何静态构造器。
- 静态构造器运行在 XNU 启动极早期，此时 IOKit 注册表、`gIOCatalogue` 与平台专家匹配上下文尚未就绪；在 `PianoBootstrapService::start(IOService *provider)` 中注册才是受支持的 IOKit 生命周期位置。
- `start()` 先完成 boot-args/DebugUtil/BootLog/Board 早期初始化，再发布 12 个 `PianoBoardNub`（零 MMIO `map()`）并提交 19 条个性（`OSArray` + `OSDictionary`，`OSNumber` 分数 1000），随后跑 late 阶段并 `registerService()`；`nubsPublished_` 与内部静态标志保证重复 `start()` 不重复发布或注册。
- 在静态 XNU 内核归档（`libPianoCore.a`）中，`build-piano-core.py` 不会嵌入 `Info.plist`；`PianoBootstrapService` 通过 `patches/xnu/piano-bootstrap-personality.patch` 写入 `iokit/KernelConfigTables.cpp`（`gIOKernelConfigTables`），以 `IOProviderClass = IOPlatformExpert`、`IOMatchCategory = PianoBootstrapService`、`IOProbeScore = 1000:32` 在 `ArmDTPlatform::configure()` 调用 `registerService()` 后自动匹配启动，且不与 `IODefaultMatchCategory` 冲突。

## 4. `.bss` 缓冲与栈帧预算

内核编译带 `-Wframe-larger-than=2048`（`-Werror`）。`BootstrapXnu.cpp` 把两个大缓冲放在零初始化 `.bss`：

| 符号 | 大小 | 用途 |
|---|---|---|
| `gAdtBootArgsScratch` | `BOOTARGS_EXTENDED_MAX + 1` = 4097 B | `/chosen` `piano-boot-args` 的安全拷贝（OSData 带/不带尾部 NUL 或 OSString，截断到 4096 字符） |
| `gBootLog` | `sizeof(BootLog)` = 4640 B | `boot_log_init` / `boot_log_checkpoint` 的持久日志环 |

`piano_bootstrap_run(..., VOID *bootLogBuf, UINT32 bootLogBytes)` 仅在 `bootLogBytes >= sizeof(BootLog)` 时才把缓冲当作 `BootLog *` 初始化，避免小缓冲越界；`BootstrapService.cpp` 本身不定义大局部变量。

## 5. 文件

| 文件 | 内容 |
|---|---|
| `BootstrapDevices.def` | 声明式 X-macro 真值表：12 个 `< 16 MiB` / Batch 2–3 软件 `PianoBoardNub` 描述与 19 条字符串个性 |
| `BootstrapService.h` | C/C++ 兼容 ABI：`PianoDtPersonality`、`PianoBoardNubDesc`、`piano_bootstrap_personalities/board_nubs/run/run_late/reset/is_done/is_late_done` |
| `BootstrapService.cpp` | 展开 `BootstrapDevices.def`、boot-args 合并、DebugUtil 回调/掩码、BootLog checkpoint、Board early/storage/late 编排 |
| `Info.plist` | 仅声明 `PianoBootstrapService`（`IOClass=PianoBootstrapService`、`IOMatchCategory=PianoBootstrapService`、`IOProviderClass=IOPlatformExpert`、`CFBundleIdentifier=org.unixnu.piano.Bootstrap`） |
| `xnu/BootstrapXnu.h` | `PianoBoardNub` 与 `PianoBootstrapService` 共享声明（保证 `BootstrapXnu.cpp` 与测试 ODR 一致） |
| `xnu/BootstrapXnu.cpp` | XNU 强符号接缝 + `PianoBoardNub::compareName()` + `PublishBoardNubs()` + `PianoBootstrapService::start()` + `/chosen` 读取 + 目录个性注册 |
| `build.mk` | `STAGE := kernel`、`SRCS := BootstrapService.cpp`、`KERNEL_SRCS := xnu/BootstrapXnu.cpp`、7 个 EXPORTS |
| `tests/bootstrap_test.cpp` | C++20 + ASan/UBSan 端到端：19 条个性、12 个 `PianoBoardNub` 窗口/属性/`compareName`/零 `map()`/释放无泄漏、mock boot-args、`/chosen` OSData/OSString、幂等、late 钩子、BootLog checkpoint |
| `tests/run-host-tests.sh` | C11/C++20 头探针、生产编译 + archive-gate、mock_xnu 内核适配编译 + 端到端测试（输出 `TOTAL_CHECKS`） |

## 6. 验证

```sh
cd "<device repo>"
bash package/services/Bootstrap/tests/run-host-tests.sh
```

`tests/run-host-tests.sh` 三关全过才算完成：头探针、`libBootstrap.a` 0 ctor + 7 导出、以及用 `scripts/piano/mock_xnu` 编译 `xnu/BootstrapXnu.cpp` 并跑端到端 `start()` 测试。
