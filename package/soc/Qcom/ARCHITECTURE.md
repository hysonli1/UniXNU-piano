# package/soc/Qcom 架构（SM8750 / Sun v2 / Pakala，piano）

## 1. 职责与边界

`package/soc/Qcom` 是 **Layer 1** Qualcomm SM8750（Xiaomi Pad 8 Pro，`piano`）片上硅片基座：
独占片上控制器寄存器几何、共享总线/电源协议原语、安全加载与 SMMU 接管。它只依赖
`core/Common/types.h`（L0），不包含 `core/Board/`（L2）或 `drivers/`（L3）；板级接线
（PMIC 在哪条 SPMI 总线、GPIO 归属、PAS carveout/固件路径、时钟源）由上层以参数或
`QcomRegIo` 回调传入。全部代码纯回调、无堆分配、无静态构造器、无 IOKit/XNU 头文件。

`QcomSocConfig.h` 是本层唯一的片上物理基址/窗口/GIC SPI 真源。所有基址来自
**OS4.0.5.0.XPYCNXM_17.0** 实机固件 DTB+DTBO 核验；窗口内的寄存器偏移来自 SM8750
寄存器事实（见各 IP 头注释）。未核验的值显式标记 `TBD-LIGHTUP` 或 `verified = FALSE`，
绝不当作已核验常量使用。

构建：`build.mk`（`DEPS := Common`，`PROBE_TYPES := cxx,c`）区分 `QCOM_CORE_SRCS`（24 个核心与仲裁文件，默认进入精简内核）与 `BRINGUP_SRCS`（6 个 `TBD-LIGHTUP` 骨架，`--with-bringup-soc` 才进入内核），宿主单测编译全部 30 个源文件并运行 `tests/qcom_soc_test.cpp`。

与 `UniXNU-sm8750-common/kits/Sm8750Platform` 分工：GPU GMU/GPUCC/GPU-SMMU/ZAP/cmd-db 等已实机验证原语由 `Sm8750Platform` 提供；本层 `arbiter/` 拥有全平台唯一共享总线锁（SPMI/SCM/RPMh DRV-2/GCC/SMMU/MM/WCN）与 `PianoIrq` 中断复接，禁止各 L3 驱动各自维护私有锁池或从 GPU 驱动借锁字。

## 2. 17 个 IP 子目录

| IP | 文件 | 职责与关键符号 |
|---|---|---|
| `arbiter/` | `QcomBusArbiter.{h,cpp}`, `PianoIrq.{h,cpp}` | 全平台共享总线锁（SPMI 20ms/SCM 30s 超时接管、RPMh 单例防毒化 TCS、GCC `0x52008` 投票锁、SMMU UFS SID `0x60` Bank 0/1 辅助、MM 16 槽投票聚合、WCN 引用计数）及 SPI 风暴保护 + TLMM SPI 208 多脚复接。 |
| `rpmh/` | `QcomRpmh.{h,cpp}` | AOP `cmd-db` (0x81C60000) 解析；APPS RSC DRV-2 (0x16520000) TCS 布局 v2/v3、`0xD00/0x2A0` 租借位图（含超时永久 poison，绝不复用）。 |
| `spmi/` | `QcomSpmiV7.{h,cpp}` | 双总线 SPMI v7（CORE/CHNLS/OBSRVR 共享，CNFG0/1 与 INTR0/1 各自）；0x2000 APID 映射，PPID→APID（EE0 优先），observer 读/owner-channel 写、PPID→APID、ReadStable（两次一致），写通道 EE0 门禁。 |
| `clk/` | `QcomClk.{h,cpp}`, `SunClkTable.h` | GCC/DISPCC/GPUCC/VIDEOCC/CAMCC 只置位投票（OR-only + 回读）、branch 使能与 halt/NOC-FSM/HWCG 轮询、GDSC SW_COLLAPSE/PWR_ON 序列；`SunClkTable.h` 列出已核验表项与 `verified=FALSE` 占位项。 |
| `pinctrl/` | `QcomTlmm.{h,cpp}` | TLMM (0x0F000000, 0x202000, SPI 208) 与 LPI TLMM (0x07760000)：4 KiB/脚 CFG/IO/INTR_CFG/INTR_STATUS；CFG 只改 0x23FF 字段（保留 EGPIO/reserved 位），reserved 位图守卫，IRQ raw 接口，EGPIO claim。 |
| `geni/` | `QcomGeni{Se,I2c,Spi,Uart}.{h,c}` | QUPv3 GENI 公共引擎（FIFO 几何、QUP 默认、packing、cancel/abort）；I2C 同步 FIFO 读写（≤8B 命令）、SPI 单次 FIFO 传输（8-bit×4）、UART 8N1 配置与轮询 putc/getc。 |
| `ipc/` | `QcomSmem.c`, `QcomSmp2p.c`, `QcomGlink.c`, `QcomQmp.c`, `QcomIpcc.c` + 头 | SMEM `$TOC/$PRT` 分区与 item 分配（TCSR mutex #3 锁定助手）；SMP2P 条目/RAISE/RESTART；GLINK FIFO 协议引擎；AOSS QMP 邮箱握手；IPCC doorbell（CFG/SEND/RECV_*，SPI 229）。 |
| `scm/` | `QcomScm.{h,cpp}`, `QcomPas.{h,cpp}`, `QcomMdt.{h,c}` | SMC SiP 序列化调用（INTERRUPTED 续调、V2_EBUSY 30 ms 退避、锁），PAS INIT_IMAGE/MEM_SETUP/AUTH_RESET/SHUTDOWN 包装；ELF32/64 MDT 解析（hash/reloc/carveout/metadata）；PAS 生命周期（map→metadata→PAS_INIT→load→zero→clean→MEM_SETUP→**unmap**→AUTH_RESET）。 |
| `smmu/` | `IoSmmuPgtable.{h,cpp}`, `QcomAppsSmmu.{h,cpp}` | 4 KiB/16 KiB stage-1 页表构建（块/页、walk/translate/unmap、allocator 回调）；Apps SMMU (0x15000000, 0x100000) IDR 几何、CB base=(pages+bank)*0x1000、context 接管（CBAR coherent、TTBR/TTBCR/MAIR、SCTLR=0x67、per-CB TLBI）、SMR/S2CR 流接管与重叠 SID 守卫。 |
| `tsens/` | `QcomTsens.{h,cpp}` | 4 个 TSENS v2 控制器（TM 0x0C228000..0x0C22B000；SROT 0x0C222000..0x0C225000；SPI 0x303..306 / 0x1E4..1E7）只读解码：0xA0+4n、VALID bit21、有符号 12-bit deci-C、合理性 (-40..125°C)、陈旧度跟踪。 |
| `adc/` | `QcomAdc5Gen3.{h,cpp}` | PMK8550 ADC5-Gen3 SDAM (PPID 0x090)：7 字节命令编码（DIG_PARAM 保留校准位、decimation/ settle 索引）、Gen3/4 code 校验、NTC B=3435 模型表→milli°C、电压换算。 |
| `scmi/` | `QcomScmiPerf.{h,cpp}` | CPUCP SCMI shmem 通道（0x17B4E000/0x17B4E200，status/flags/length/header/payload，doorbell 回调）、token 匹配/超时/错误；PERF 0x13（DESCRIBE_LEVELS/LEVEL_SET/LEVEL_GET）、CLK 0x14（RATE_SET/GET）、QCOM 0x80 透传。 |
| `ufs/` | `QcomUfsHc.{h,cpp}` | UFSHCI 4.0 (0x01D84000, 0x3000)：CAP/VER/HCS/HCE、IS/IE、UTRL/UTMRL base+doorbell、UIC DME_GET/SET（HCS.UCRDY→UICCMD→IS.UCCS→UCMDARG2 结果）、LINK_STARTUP/Hibern8 exit；PHY 窗口 0x01D80000 待 vendor SERDES 表校准。 |
| `usb/` | `QcomUsbHw.{h,cpp}` | DWC3 (0x0A600000，GSNPSID core 0xD93C 检查、软复位、QSCRATCH UTMI/PIPE mux)、M31 eUSB2 PHY 字节寄存器初始化表（piano 实测）、QMP combo PHY (0x088E8000) 模式/复位/PCS 启动骨架、GCC/TSSR USB2/USB3 clkref + PHY GDSC + branch 使能。 |
| `pcie/` | `QcomPcieRc.{h,cpp}` | PCIe0 PARF (0x01C00000)/PHY (0x01C06000, v7 layout PCS 0x400)/DBI/iATU/ELBI：device-type RC 检查、LTSSM 使能+L0 等待、iATU region 编程、BDF→SID bypass+CRC8(0x07) hash、PME_Turn_Off。 |
| `dpu/` | `QcomDpuRegs.h`, `QcomDpuScanout.{h,cpp}` | SM8750 DPU（catalog core 12.0，CTL 0x15000、INTF 0x34000、VIG 0x4000/0x6000）与 Dual-DSI/PHY 寄存器图；VIG0/1+CTL+INTF 快照、split-pipe 检测、双管原子 flip（CTL_INTF_FLUSH→CTL_FLUSH=INTF|VIG0|VIG1）。 |
| `gpr/` | `QcomGpr.{h,c}`, `QcomLpassRegs.h`, `QcomLpass.c` | AudioReach GPR 24 字节头编解码与 SPF probe 状态机；LPASS/SoundWire 寄存器（SWR RX 0x06AD0000/SPI 0x9B，SWR BT 0x06CA0000/SPI 0x8A、QDSP6SS 等）与 SWR reset/enable。 |
| `iris/` | `QcomIris35Regs.h`, `QcomIris35Power.{h,cpp}` | Iris VPU 3.5（0x0AA00000, 0xF0000, SPI 174）/VIDEOCC (0x0AAF0000) 寄存器图；上电骨架 PLL0→CC branches→MVS0C GDSC→MVS0C branch→MVS0 GDSC→MVS0 branch→wrapper boot（SPARE0/QTBL/X2RPMH/CTRL_INIT），下电严格逆序。 |

## 3. 核心数据流与状态机

- **TZ 加载**：`qcomPasLoad()` 先用 `qcom_mdt_check_carveout()` 校验，构建 metadata 并调用
  `PAS_INIT_IMAGE`，逐 PT_LOAD 拷贝/清零/clean，`PAS_MEM_SETUP`，**先 unmap** 再
  `AUTH_AND_RESET`。任何一步失败都 unmap 并返回错误。
- **SMMU 接管**：先 `IoSmmuPgtableInit()` 建表并 `qcomAppsSmmuAttachDomain()` 启用 context
  （SCTLR.M 已置位的固件翻译拒绝修改）；再 `qcomAppsSmmuTakeStream()` 写 S2CR→SMR，任何
  重叠且非本映射的 SMR 都被拒绝；TLB 只做 per-context TLBIALL+TLBSYNC，不发全局
  TLBIALLNSNH。
- **共享控制器**：RPMh 用调用者持有的 `QcomRpmhPool` 软件位图 + 硬件静默检查租借 TCS；
  SPMI 由调用者串行化一个事务（命令存储→状态轮询→数据读取）；TLMM/QcomClk 只做有界
  RMW，不提供清共享投票位的接口。

## 4. 已由 OS4.0.5.0.XPYCNXM_17.0 固件核验的基址（摘要）

GICv3 DIST/REDIST、GCC/DISPCC(+MX)/GPUCC/VIDEOCC/CAMCC、TLMM/LPI TLMM、QUP hub/QUP1/QUP2 的
wrap 与 SE 基址、APPS_RSC DRV0/1/2（SPI 3/4/5，DRV-2 TCS +0xD00/0x2A0）、CMD_DB、AOSS_QMP、
MSM_IMEM 各偏移、PCIE_PDC、SPMI 双总线五窗口、IPCC/TCSR_MUTEX/SMEM、APPS/KGSL SMMU、
TSENS0..3 TM/SROT、SCMI shmem TX/RX、UFS HC/PHY、USB0 DWC3/EUSB2/QMP DP PHY/TCSR_USB_DYN、
PCIe0 PARF/PHY/DWC/ELBI/iATU/CONF/PCIE_SM、MDSS MDP/VBIF/REGDMA/SWFUSE、DSI0/1 host/PHY/PLL、
IRIS35/CVP_EVASS、GPU GX/GMU/RSCC/CX_DBGC/CX_MISC、LPASS SWR RX/BT、ADSP/CDSP QDSP6SS、SOCCP、
SPSS。完整常量与 GIC SPI/INTID 均在 `QcomSocConfig.h`。

## 5. 点亮时必须真机实测校准（TBD-LIGHTUP / verified=FALSE）

1. **SunClk 具体 bit**：`SunClkTable.h` 中 `dispcc_mdss_core_gdsc`、`videocc_*`、`camcc_*`
   为占位（offset 0，`verified=FALSE`，`qcomSunClockEnable` 拒绝）。DISPCC/GPUCC/VIDEOCC 的
   RCG/PLL 分频与选源（MDP/AHB/DSI 像素时钟）也需按实机读回补齐；`QcomClk` 只提供通用序列。
2. **SMMU 流/CB 数量与固件占用**：IDR0/1/2 读回的 NUMSMR/NUMCB/tablePages/IAS、哪些 SMR
   被固件占用、哪些 context bank 已使能，必须在 `qcomAppsSmmuInit`/`TakeStream` 前实测；
   本模块按 IDR 动态推导但未硬编码数量。SMMU-500 errata 的 ACTLR.CPRE 处理也未在通用序列中。
3. **SCMI 频点表与 mailbox doorbell**：PERF DESCRIBE_LEVELS 的 domain 数/level 表/频率值、
   CLK 的 clockId 表、CPUCP doorbell 寄存器地址与完成语义都需用 CPUCP 实测；`QcomScmiChannel`
   的 ring 回调地址目前由调用者提供（`QcomSocConfig.h` 未放未核验地址）。
4. **ADC5 NTC 曲线与 SDAM 通道表**：`qcomAdc5ResistanceToMilliC` 现用 B=3435/R25=100k 模型表，
   各热敏通道（board/skin/charger/connector）需以 piano PMIC 实测曲线替换；通道 PPID/APID
   与 SID/ADC 通道号需按 piano DTS 填入 `QcomAdc5Channel`。
5. **USB/QMP/PCIe/UFS PHY 的 vendor SERDES 表**：M31 eUSB2 初始化字节序列已按 piano 实测
   收录；QMP combo（USB3/DP）与 PCIe QMP v7 的 PLL/SERDES/TX/RX 表、UFS QMP PHY 表尚未录入，
   当前只做到 PCS 电源/启动、复位/锁相轮询与 link 等待骨架。
6. **DPU 版本/时序**：`QcomDpuRegs.h` 按 piano SM8750 捕获的 DPU core 12.0 偏移（CTL 0x15000、
   INTF 0x34000）；若后续资料把它称为 11.x，以实机寄存器为准。DSI PHY v7.2 的 PLL/时序表与
   DPU 的 LM/DSPP/DSC 编程仍需点亮阶段补齐；`QcomDpuFlipDualVig` 只覆盖扫描出地址/stride/flush。

## 6. 验证

```
cd ".../unixnu-piano/UniXNU-piano"
bash package/soc/Qcom/tests/run-host-tests.sh
python3 scripts/piano/check-modules.py
```

`tests/run-host-tests.sh` 用严格告警选项编译 `build.mk` 列出的全部 28 个源文件及
`tests/qcom_soc_test.cpp`，并检查：零裸定宽类型、每个源文件/头文件/测试直接
`#include "types.h"`、无全局对象构造器（Mach-O `__mod_init_func` 段为空）、无禁用关键词、全部
断言 PASS。单测覆盖 17 个 IP：cmd-db 解析/TCS 租借与拒绝、SPMI v7 事务与 ReadStable、
时钟投票/分支/GDSC、TLMM RMW/保留位/保留脚、GENI I2C/SPI/UART 伪引擎、SMEM/SMP2P/QMP/
IPCC/GLINK 最小往返、SCM 重试与 MDT/PAS 顺序、4K/16K 页表与 SMMU 流守卫、TSENS 有符号/陈旧、
ADC 命令与 NTC/电压、SCMI PERF/CLK 通道、UFS UIC/UFSHCI 序列、USB/QMP/M31 表、PCIe
iATU/LTSSM、DPU split-pipe/flip、GPR SPF、Iris 上/下电顺序。
