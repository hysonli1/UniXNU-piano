# package/core/Board 架构（piano，L2）

## 1. 职责与边界

`package/core/Board` 是 **Layer 2** 单板真值与编排层，面向 **Xiaomi Pad 8 Pro (`piano`, 12G+256G) / SM8750 (Sun v2) / Adreno 830**，是整板设备树（`dts/piano.dts` + Sun v2 DTB + Piano DTBO，`OS4.0.5.0.XPYCNXM`）的 C11/C++20 静态真值源。

- 依赖 `core/Common` (L0)、`core/Contracts` (L2.5) 与 `soc/Qcom` (L1)，由 `build.mk` 的 `DEPS := Common Contracts Qcom` 声明；不包含任何 `drivers/*` 头文件。
- 6 张纯头文件真值表只强依赖 `types.h`；`BoardInit.cpp`/`BoardCmds.cpp` 通过 Common 的 `InitTable`/`CmdRegistry` 对接，对外设钩子全部 `weak_import` 解耦。
- L0 `hwmon` 槽位已接入 `board_hwmon_init()`：复位 `PowerTelemetryContract.h` 的固定结构 SeqLock 遥测槽，并写入板名/SoC/CPU 数身份；无 `HwMonitor` 字符串表，无内核画屏 OSD HUD。
- 零静态构造器、零堆分配、零 IOKit、零 MMIO。

## 2. 目录与编译单元

| 文件 | 内容 |
|---|---|
| `BoardIdentity.h` | `piano`、`SM8750`、Sun v2、`Oryon 6E+2P` (E=6, P=2)、`Adreno 830`、12G+256G、3200×2136、面板 `p81_35_02_0b`/`p81_42_02_0a`、msm-id `0x26a`/`0x20000`、board-id `0x40008`/`0`、基线 `OS4.0.5.0.XPYCNXM`、目标 `macos-27.3-26C5035r`、`Mac17,11`、`T6050` |
| `PinMap.h` | TLMM 几何 `0x0F000000`+16 MiB、GPIO CTRL `0x0F100000`+`n*0x1000`、216 GPIO；55 条命名引脚（含 USB 61/44/45、PCIe0 102/104、BT UART14 24..27、Audio Hub I2C0 64/65 与 TDM1 121..124）、9 个固件保留 GPIO（36–39/48–51/74）、共享检测（仅 gpio11/80 两对 hall/pogo 同时 `shared=TRUE`） |
| `BusMap.h` | 3 个 QUPv3 wrapper（`0xAC0000`/`0x8C0000`/`0x9C0000`）、14 个活动 SE（16 KiB、GIC SPI `0x163..0x1D3`）、15 个 I2C 从设备、2 个 SPI 设备、10 个非 QUP 窗口（PCIe0 `0x1C00000` PARF/PHY/DBI/ELBI/iATU/conf/SM/mem + `swr_rx 0x6AD0000` + `swr_bt 0x6CA0000`） |
| `SmmuMap.h` | Apps SMMU `0x15000000`+1 MiB，25 条流（含 `pcie0_ep=0x1401`、`fastrpc_sns_a=0x1003/0x80`、`fastrpc_sns_b=0x1043/0x20`）；独立 KGSL SMMU `0x03DA0000`+256 KiB，4 条 GPU 流；15-bit SID 掩码规则；`sde_unsec=0x800 mask 0x02`、`sde_sec=0x801` |
| `PasMap.h` | 8 路 PAS carveout（mpss 4 disabled、spss 14、video 9、cvp 26、cdsp 18、soccp 51、adsp_dtb 36 @ `0x9ED80000+0x80000`、adsp 1 @ DTBO `0xB8200000+0x5780000`），含物理基址/大小/固件名 |
| `PowerMap.h` | 17 个 SPMI0 PMIC SID（0..15 合法；同 SID 多 die 允许）、21 路 ADC5-Gen3（11 路核心热敏 + 10 路辅助；code 高 4 位即 SID）、6 个 RPMh 资源（`gfx.lvl`/`cx.lvl`/`mx.lvl`/`mmcx.lvl`/`MC4`/`SH5`）、39 条保留内存/12G 内存窗口 |
| `BoardInit.{h,cpp}` | 4 条精简早期/延迟启动槽位（`hwmon`/`apps_smmu_adopt`/`ufs_storage`/`late_init`）与 `board_hwmon_init()`（遥测槽复位 + 身份） |
| `BoardCmds.{h,cpp}` | `board.info/pins/buses/pas/power/help` 只读命令族（`DEBUG_SHELL_SRCS`，精简内核可选跳过） |
| `build.mk` | `DEPS := Common Contracts Qcom`、`INCS := . core/Common core/Contracts`、`PROBE_TYPES := c,cxx`、`DEBUG_SHELL_SRCS := BoardCmds.cpp`、`SRCS := BoardInit.cpp $(DEBUG_SHELL_SRCS)` |
| `tests/board_map_test.cpp` | 地图不变量 + 4 槽启动清单 + `board_hwmon_init` 遥测身份 + 命令输出 |
| `tests/run-host-tests.sh` | C++20 + ASan/UBSan 单测（链接 `Contracts.c`/`InitTable.cpp`/`CmdRegistry.cpp`）、C11 头文件探针、生产 TU 编译 + archive-gate（0 ctor、导出符号） |

## 3. 启动编排（`BoardInit`）

清单已精简为 **4 条**早期/延迟桥接槽位，全部以 `INIT_TBL_FLAG_OPTIONAL` 注册到 Common 的 `InitTable`；未链接的 `weak_import` 由 `scripts/build-piano-core.py` 自动生成隐藏弱桩（宿主单测下为 `NULL`）。L3 `drivers/*` 与 L4 `services/*` 走原生 IOKit 匹配（`STAGE=kernel`）或自动生成的 `PianoLateInitTable`（`STAGE=late`），**无需修改本表**。

| Level | Priority | Name | 钩子（weak_import） |
|---|---|---|---|
| L0_CORE | 10 | `hwmon` | `board_hwmon_init`（`telemetryReset` + `telemetryInitIdentity`） |
| L1_SOC | 10 | `apps_smmu_adopt` | `board_apps_smmu_adopt` |
| L2_STORAGE | 10 | `ufs_storage` | `board_ufs_storage_start` |
| L5_POST_PERIPH | 10 | `late_init` | `board_late_init_run`（触发 `PianoLateInitTable`） |

阶段入口：`board_init_run_early` (L0..L1)、`_run_storage` (L0..L2)、`_run_late` (L5)、`_run_all` (L0..L6)；全部幂等，依赖 `InitTable` 的单次执行保证。

`board_hwmon_init()` 只写 `Contracts` 的固定结构遥测槽：

```cpp
telemetryReset();
telemetryInitIdentity(BOARD_NAME, BOARD_SOC_NAME, BOARD_CPU_COUNT);
```

宿主测试通过 `telemetryReadSnapshot()` 验证 `identityValid == TRUE`、`board == "piano"`、`soc == "SM8750"`、`cpuCount == 8`，且复位会清掉之前发布的温度通道。

## 4. 只读控制台命令（`BoardCmds`）

通过 `cmd_reg_register("board", "board.,board", help, features, board_handle_command)` 注册单个族；`board_handle_command` 直接可调用（host 测试/直接分发）。命令：

- `board.info`：身份/SoC/CPU/GPU/12G+256G/3200×2136/固件与 OS 目标。
- `board.pins`：43 条引脚（gpio/subsystem/role/shared）+ 3 段保留区间。
- `board.buses`：14 SE、15 I2C、2 SPI、10 个 PCIe0/SoundWire 窗口。
- `board.pas`：8 路 PAS（id/base/size/fw/dtb/enabled）。
- `board.power`：DDR/XNU 摘要、17 PMIC、21 ADC 通道、6 RPMh、39 条保留内存。
- `board.help`：用法。

全部只读，不触碰 MMIO。

## 5. 关键不变量（host 测试强制）

- **内存 12G SKU**：DDR top `0xB00000000`；12 GiB 是标称 class（`0x800000000 + 12 GiB = top`）；无洞高区运行窗口为 `0x8C0000000 + 0x240000000`（9 GiB = 9216 MiB），`darwinboot-memory-size = 9212 MiB`；`/pram = 0xAFFE00000 + 1 MiB` 位于 XNU 窗口内且结束于 top-1 MiB。低 4G 保留表全部位于 `0x80000000..0x100000000` 的低 2 GiB DRAM 窗口。
- **无重叠**：14 个 QUP SE 16 KiB 窗口互不重叠、SPI 唯一；10 个非 QUP 窗口互不重叠且不与任何 SE 窗口重叠；I2C `(seBase, addr7)` 唯一且父 SE 存在。
- **SMMU**：Apps 22 条、KGSL 4 条各自满足 `((a.sid ^ b.sid) & ~(a.mask | b.mask)) != 0`；KGSL 控制器独立于 Apps。
- **PAS**：8 路 PAS ID 唯一、物理区间互不重叠；除 DTBO `fragment@59` 迁移至运行时 `0xB8200000+0x5780000`（`< BOARD_XNU_WINDOW_BASE`）的 `adsp` 外，其余 7 路全部被 `PIL_Reserved` (`0x89E00000+0x19700000`) 完全包含并与 PowerMap 的 CHILD 行逐项一致；`mpss` 为 disabled。
- **保留内存**：39 条；top-level（FIRMWARE/CONTAINER/XNU_WINDOW）两两不重叠；CHILD 只完全落在其命名 parent 内（`aop_cmd_db_mem`∈`aop`、7 路 `pil_reserved` 子区含 `adsp_dtb`）；`pram`∈`xnu_window`。
- **GPIO**：所有 43 条引脚 `< 216` 且不落在保留区间；仅 gpio11/80 重复且两行都标 `shared=TRUE`。
- **SPMI/ADC**：17 个 PMIC SID ∈ [0,15]；21 路 ADC code 的高 4 位都能在 PMIC 表中找到对应 SID；11 路核心热敏在前。
- **零静态构造器**：生产 TU 经 `scripts/piano/archive-gate.sh` 检查，0 个 `__GLOBAL__sub_I_` / `__init_offsets`。

## 6. 验证

```sh
cd "<device repo>"
bash package/core/Board/tests/run-host-tests.sh
# 或（Qcom 模块就绪后）
make -f scripts/piano/piano.mk Board
```

`run-host-tests.sh` 执行 `board_map_test`（C++20 + ASan/UBSan，含 4 槽启动清单与 `board_hwmon_init` 遥测身份检查）、C11 probe 以及带 `-Wframe-larger-than=2048` 的生产 TU archive gate（0 ctor、全部导出符号）。
