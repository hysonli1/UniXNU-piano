# package/core/Board 架构（piano，L2）

## 1. 职责与边界

`package/core/Board` 是 **Layer 2** 单板真值与编排层，面向 **Xiaomi Pad 8 Pro (`piano`, 12G+256G) / SM8750 (Sun v2) / Adreno 830**，是整板设备树（`dts/piano.dts` + Sun v2 DTB + Piano DTBO，`OS4.0.5.0.XPYCNXM`）的 C11/C++20 静态真值源。

- 仅依赖 `core/Common` (L0) 与 `soc/Qcom` (L1, 由 `build.mk` 的 `DEPS := Common Qcom` 声明)，不包含任何 `drivers/*` 头文件。
- 6 张纯头文件真值表只强依赖 `types.h`；`PianoBoardInit.cpp`/`PianoBoardCmds.cpp` 通过 Common 的 `PianoInitTable`/`PianoCmdRegistry` 对接，对外设钩子全部 `weak_import` 解耦。
- 不写 `hwmonitor/`；L0 `hwmon` 槽位留给任务 3 决策（见 §3）。
- 零静态构造器、零堆分配、零 IOKit、零 MMIO。

## 2. 目录与编译单元

| 文件 | 内容 |
|---|---|
| `PianoBoardIdentity.h` | `piano`、`SM8750`、Sun v2、`Oryon 6E+2P` (E=6, P=2)、`Adreno 830`、12G+256G、3200×2136、面板 `p81_35_02_0b`/`p81_42_02_0a`、msm-id `0x26a`/`0x20000`、board-id `0x40008`/`0`、基线 `OS4.0.5.0.XPYCNXM`、目标 `macos-27.3-26C5035r`、`Mac17,11`、`T6050` |
| `PianoPinMap.h` | TLMM 几何 `0x0F000000`+16 MiB、GPIO CTRL `0x0F100000`+`n*0x1000`、216 GPIO；30 条命名引脚、9 个固件保留 GPIO（36–39/48–51/74）、共享检测（仅 gpio11/80 两对 hall/pogo 同时 `shared=TRUE`） |
| `PianoBusMap.h` | 3 个 QUPv3 wrapper（`0xAC0000`/`0x8C0000`/`0x9C0000`）、14 个活动 SE（16 KiB、GIC SPI `0x163..0x1D3`）、15 个 I2C 从设备、2 个 SPI 设备、10 个非 QUP 窗口（PCIe0 `0x1C00000` PARF/PHY/DBI/ELBI/iATU/conf/SM/mem + `swr_rx 0x6AD0000` + `swr_bt 0x6CA0000`） |
| `PianoSmmuMap.h` | Apps SMMU `0x15000000`+1 MiB，22 条流；独立 KGSL SMMU `0x03DA0000`+256 KiB，4 条 GPU 流；15-bit SID 掩码规则；`sde_unsec=0x800 mask 0x02`、`sde_sec=0x801` |
| `PianoPasMap.h` | 7 路 PAS carveout（mpss 4 disabled、spss 14、video 9、cvp 26、cdsp 18、soccp 51、adsp 1），含物理基址/大小/固件名 |
| `PianoPowerMap.h` | 17 个 SPMI0 PMIC SID（0..15 合法；同 SID 多 die 允许）、21 路 ADC5-Gen3（11 路核心热敏 + 10 路辅助；code 高 4 位即 SID）、6 个 RPMh 资源（`gfx.lvl`/`cx.lvl`/`mx.lvl`/`mmcx.lvl`/`MC4`/`SH5`）、39 条保留内存/12G 内存窗口 |
| `PianoBoardInit.{h,cpp}` | 21 条 L0..L6 启动清单，向 `PianoInitTable` 注册；5 个阶段入口 |
| `PianoBoardCmds.{h,cpp}` | `board.info/pins/buses/pas/power/help` 只读命令族，注册进 `PianoCmdRegistry` |
| `build.mk` | `DEPS := Common Qcom`、`INCS := . core/Common`、`PROBE_TYPES := c,cxx`、`SRCS := PianoBoardInit.cpp PianoBoardCmds.cpp`，产出 `libBoard.a` 并导出门禁符号 |
| `tests/board_map_test.cpp` | 地图不变量 + 启动清单 + 命令输出，5532 checks |
| `tests/run-host-tests.sh` | C++20 + ASan/UBSan 单测、C11 头文件探针、生产 TU 编译 + archive-gate（0 ctor、导出符号） |

## 3. 启动编排（`PianoBoardInit`）

清单共 **21 条**，全部以 `PIANO_INIT_FLAG_OPTIONAL` 注册到 Common 的 `PianoInitTable`；`PianoBoardInit.cpp` 启动时把每个驱动器钩子解析为 `weak_import` 地址，未链接的归档为 `NULL`，注册时自动跳过。

| Level | Priority | Name | 钩子（weak_import） |
|---|---|---|---|
| L0_CORE | 10 | `hwmon` | **NULL（待任务 3 决策）**；未调用 `hw_mon_init`/`hw_mon_set_platform_identity` |
| L1_SOC | 10 | `apps_smmu_adopt` | `piano_apps_smmu_adopt` |
| L2_STORAGE | 10 | `ufs_storage` | `piano_ufs_storage_start` |
| L3_EARLY_SERVICES | 10/20/30 | `gpu_bringup`/`video`/`display` | `piano_gpu_bringup`/`piano_video_module_init`/`piano_display_module_init` |
| L4_PERIPHERALS | 10..110 | `keystore`,`backlight`,`usb_debug`,`touch`,`buttons`,`keyboard`,`sensors`,`battery`,`audio`,`charging`,`bluetooth`,`wifi`,`power_reset` | `piano_keystore_probe`,`piano_backlight_probe`,`piano_usb_debug_probe`,`piano_touch_probe`,`piano_buttons_probe`,`piano_keyboard_probe`,`piano_sensors_probe`,`piano_battery_probe`,`piano_audio_probe`,`piano_charging_init`,`piano_bt_probe_init`,`piano_wifi_phase_a_init`,`piano_power_halt_restart_init` |
| L5_POST_PERIPH | 10 | `display_post` | `piano_display_post_init` |
| L6_LATE_GPU | 10 | `gpu_late_start` | `piano_gpu_late_start` |

阶段入口：`piano_board_init_run_early` (L0..L1)、`_run_bsd` (L0..L3)、`_run_peripherals` (L0..L4)、`_run_post_peripherals` (L5)、`_run_late_gpu` (L6)、`_run_all` (L0..L6)；全部幂等，依赖 `PianoInitTable` 的单次执行保证。

**对接 Common 的函数（父代理联调确认）**：`piano_init_register_table`、`piano_init_run_range`、`piano_init_run_level`、`piano_init_run_all`、`piano_init_entry_count`，以及仅测试用的 `piano_init_reset_for_test`、`piano_init_get_record`、`piano_init_has_run`。任务 3 若采用 HWMonitor，需把 `hw_mon_set_platform_identity(PIANO_BOARD_NAME, PIANO_BOARD_SOC_NAME, PIANO_BOARD_CPU_MODEL, PIANO_BOARD_CPU_COUNT)` 与 `hw_mon_init()` 接入 L0 `hwmon`（当前刻意留空）。

## 4. 只读控制台命令（`PianoBoardCmds`）

通过 `piano_cmd_register("board", "board.,board", help, features, piano_board_handle_command)` 注册单个族；`piano_board_handle_command` 直接可调用（host 测试/直接分发）。命令：

- `board.info`：身份/SoC/CPU/GPU/12G+256G/3200×2136/固件与 OS 目标。
- `board.pins`：30 条引脚（gpio/subsystem/role/shared）+ 3 段保留区间。
- `board.buses`：14 SE、15 I2C、2 SPI、10 个 PCIe0/SoundWire 窗口。
- `board.pas`：7 路 PAS（id/base/size/fw/dtb/enabled）。
- `board.power`：DDR/XNU 摘要、17 PMIC、21 ADC 通道、6 RPMh、39 条保留内存。
- `board.help`：用法。

全部只读，不触碰 MMIO。

## 5. 关键不变量（host 测试强制）

- **内存 12G SKU**：DDR top `0xB00000000`；12 GiB 是标称 class（`0x800000000 + 12 GiB = top`）；无洞高区运行窗口为 `0x8C0000000 + 0x240000000`（9 GiB = 9216 MiB），`darwinboot-memory-size = 9212 MiB`；`/pram = 0xAFFE00000 + 1 MiB` 位于 XNU 窗口内且结束于 top-1 MiB。低 4G 保留表全部位于 `0x80000000..0x100000000` 的低 2 GiB DRAM 窗口。
- **无重叠**：14 个 QUP SE 16 KiB 窗口互不重叠、SPI 唯一；10 个非 QUP 窗口互不重叠且不与任何 SE 窗口重叠；I2C `(seBase, addr7)` 唯一且父 SE 存在。
- **SMMU**：Apps 22 条、KGSL 4 条各自满足 `((a.sid ^ b.sid) & ~(a.mask | b.mask)) != 0`；KGSL 控制器独立于 Apps。
- **PAS**：7 路 PAS ID 唯一、物理区间互不重叠、全部被 `PIL_Reserved` (0x89E00000 + 0x19700000) 完全包含，并与 PowerMap 的 CHILD 行逐项一致；`mpss` 为 disabled。
- **保留内存**：39 条；top-level（FIRMWARE/CONTAINER/XNU_WINDOW）两两不重叠；CHILD 只完全落在其命名 parent 内（`aop_cmd_db_mem`∈`aop`、7 路 PAS∈`pil_reserved`）；`pram`∈`xnu_window`。
- **GPIO**：所有 30 条引脚 `< 216` 且不落在保留区间；仅 gpio11/80 重复且两行都标 `shared=TRUE`。
- **SPMI/ADC**：17 个 PMIC SID ∈ [0,15]；21 路 ADC code 的高 4 位都能在 PMIC 表中找到对应 SID；11 路核心热敏在前。
- **零静态构造器**：生产 TU 经 `scripts/piano/archive-gate.sh` 检查，0 个 `__GLOBAL__sub_I_` / `__init_offsets`。

## 6. 验证

```sh
cd "<device repo>"
bash package/core/Board/tests/run-host-tests.sh
# 或（Qcom 模块就绪后）
make -f scripts/piano/piano.mk Board
```

`run-host-tests.sh` 当前结果：`board_map_test: 5532 checks, 0 failures`，C11 probe PASS，生产 TU archive gate PASS。`make` 的 `Board` 目标需要 `soc/Qcom/build.mk` 先注册（DEPS 按 DAG 要求声明为 Common Qcom）。
