# package/drivers/UfsStorage 架构（L3，piano / SM8750 UFS 4.0）

## 1. 职责与边界

`UfsStorage` 是 **L3 驱动模块**，负责 piano（Xiaomi Pad 8 Pro，SM8750）UFS 4.0 存储的
阶段化启动、31+1 异步槽位引擎、以及 **Android + macOS 双启动** 场景下 LUN 0 的严格写保护。
它只通过注入的 `UfsPlatformOps` 访问平台（`QcomRegIo` 寄存器回调、`read4k`、`setListBase`、
`enableIrq`），不持有映射原语、不直接调用任何 IOKit/XNU 接口、无 `weak_import`。

- **依赖**：`DEPS := Common Contracts Qcom Board`（L0..L2.5），不依赖任何其它 driver/service。
- **构建**：`build.mk`，`SRCS := UfsStorageDriver.cpp`，`PROBE_TYPES := cxx,c`，
  `EXPORTS` 为 7 个 `extern "C"` 符号。宿主测试只在 `tests/run-host-tests.sh` 中编译。
- **约束**：零堆分配、零浮点、零静态构造器（`.bss` 零初始化状态）、无 libc/STL 头文件、
  栈帧 < 2048 B、`piano-ufs` 默认 `0`（INERT）时零 MMIO / 零回调。

## 2. 文件

| 文件 | 内容 |
|---|---|
| `UfsAsyncEngine.h` | 纯 C++20 头：256-PRDT 几何常量与 `static_assert`、`ufsBatchChunkBlocks()`、Auto-Hibern8 检测、cache-then-FUA 策略、31+1 `UfsSlotPool`、`UfsAsyncEngine`（含 STORAGE-002 快照式完成路径）。 |
| `UfsDualBootGuard.h` | 纯 C++20 头：4 KiB LBA 的 LUN 0 主 GPT 解析器（调用者提供 ≥16 KiB scratch）、UTF-16LE 名称解码、分区 denylist、`UfsWriteGuard` 注册与写授权判定。 |
| `UfsStorageDriver.h` | C11 与 C++20 均可解析的公共 ABI：`UfsPlatformOps` 与 7 个导出函数。 |
| `UfsStorageInternal.h` | 仅 C++：`UfsDriverState` 状态布局（生产 TU 与宿主测试共用）。 |
| `UfsStorageDriver.cpp` | 阶段机实现、boot-arg 读取、`QcomUfsHc` 调用、`.bss` 状态。 |
| `tests/ufs_storage_test.cpp` | 宿主回归测试（引擎、GPT/写保护、完整 C ABI 阶段行为）。 |

## 3. 阶段阶梯（`piano-ufs`，默认 0）

| Stage | 行为 |
|---|---|
| `0 INERT` | `piano_ufs_storage_start()` 立即返回：零 MMIO 读写、零 `read4k`/`setListBase`/`enableIrq` 调用；`check_write` 恒 FALSE；mode 为 `RAM_VOLATILE`。 |
| `1 SURVEY` | 只读 `qcomUfsProbe` + 只读 LUN 0 GPT 扫描（若绑定 `read4k`）；**零控制器写**；不 enable、不设 list base、不使能 IRQ；`check_write` 恒 FALSE。 |
| `2 INIT` | probe + `qcomUfsEnable`（写 HCE=1 等就绪）+ list base 编程（`utrBasePa`/`utmrBasePa` 非零时；优先 `setListBase` 回调，否则 `qcomUfsSetListBase`）+ 记录 GIC SPI INTID `297`（SPI `265`，`enableIrq` 回调收到 297）+ 按 `CAP.NUTRS+1` 初始化 31+1 槽池；`check_write` 恒 FALSE。 |
| `3 ACTIVE` | 在 INIT 之上：记录 `piano-ufs-mode`（`0=RAM_VOLATILE`、`1=OFFICIAL_MULTI_WINDOW`、`2=SINGLE_APFS_CONTAINER`）、从 GPT 注册 macOS 写窗口（按分区名或显式 LBA 区间）、写保护门控 `stage==ACTIVE && piano-ufs-write==1`。 |

`piano-ufs-mode` 只记录发布策略（`piano_ufs_storage_publish_mode()`）；写授权只由
stage 3 + `piano-ufs-write=1` + GPT 窗口/denylist 规则决定，与 mode 无关。

`piano_ufs_storage_reset()` 是纯软件复位：清空运行态并回到 INERT，保留已绑定的 ops，
不产生任何 MMIO/回调。`piano_ufs_storage_bind_ops(NULL)` 解除绑定。

## 4. STORAGE-001 不变量（256-PRDT / 批处理 / Hibern8 / FUA）

- 几何常量：`kMaxPrds=256`、`kUcdStride=8192`、`kDataOffset=12288`、`kUtrdSize=32`、
  `kPrdtOffset=512`、`kPrdEntrySize=16`、`kSectorBytes=4096`，由 `static_assert` 保证
  `kPrdtOffset + kMaxPrds*kPrdEntrySize <= kUcdStride`、`kDataOffset >= kUcdStride`、
  UCD/data 4 KiB 对齐、PRDT 16 B / UTRD 32 B 对齐、`kXferMaxBlocks == kMaxPrds`。
- `ufsBatchChunkBlocks(blockCount)`（4 KiB 扇区）：`0 -> 0`；`<=256 -> blockCount`（单槽）；
  `257..1024 -> 128`（512 KiB）；`>1024 -> 256`（1 MiB，含 4..8 MiB 区间）。
- Auto-Hibern8：`ufsAutoHibern8Error(is, autoHibern8, manualHibern8)` 仅当
  `autoHibern8 && !manualHibern8 && (is & 0x60) != 0` 时为 TRUE（UHES|UHXS）。
- cache-then-FUA：新页/批量写 **从不置 FUA**；flush 先对整个 LUN 发 `SYNCHRONIZE CACHE(10)`
  （CDB 0x35）排空，再发带 FUA（CDB[1] bit 3）的写。`ufsWritePolicy()` 给出两者标志，
  `ufsBuildSyncCache10Cdb()` / `ufsBuildRw10Cdb()` 生成 CDB。

## 5. STORAGE-002 不变量（快照后再归还槽位）

`UfsAsyncEngine::complete()` 先把槽位的 `cb` 与 `ctx` 拷入局部变量，再清除槽位元数据、
把槽位归还池（`pool_.give()` / `giveRecovery()`），最后才用**局部快照**调用
`cb(ctx, status, ocs, live)`。因此回调内同步重新分配刚归还的槽位并覆盖其 `cb`/`ctx`
不会改变正在进行的投递。`completeMask()` 先收集待完成槽位列表再逐个 `complete()`，
多完成/重入投递保持同样顺序。

## 6. 31+1 槽池

32 槽控制器上槽 `0..30` 为普通数据池，槽 `31` 为错误处理保留（`poolMask=0x7FFFFFFF`）。
`tryAlloc()`/`tryAllocBatch()` 永不发放恢复槽；31 个数据槽全部耗尽后
`tryTakeRecovery()` 仍返回 31。`init(1..32)` 均合法：`count>1` 时保留槽 `count-1`，
`count==1` 时唯一槽兼作恢复槽。

## 7. 双启动写保护（Android + macOS only，无 Windows 启动支持）

`UfsWriteGuard` 仅在以下条件全部满足时放行 `piano_ufs_storage_check_write()`：

1. `lun == 0`；任何 `lun != 0` 一律拒绝。
2. `stage == PIANO_DRV_STAGE_ACTIVE (3)` 且 `piano-ufs-write == 1`。
3. `blocks != 0` 且 `lba + blocks` 不回绕。
4. 区间 `[lba, lba+blocks-1]` 完全落在 `[firstUsable, lastUsable]` 内：主 GPT
   `[0, firstUsable-1]` 与备份 GPT `[lastUsable+1, backupLba]` 永不写入。
5. 区间严格位于某个已注册并校验过的 macOS 窗口（`macos_apfs` 整分区，或 `userdata`
   等非 denylist 分区内的显式子窗口）内；该窗口不与任何 denylist 分区重叠。
6. 窗口所属容器分区与窗口名都不在 denylist 中；写时还会对 GPT 重新校验。

GPT 解析（`ufsGptParse`，只读、调用者 scratch）校验：`"EFI PART"`、revision `0x00010000`、
headerSize `92..4096`、reserved `0`、`myLba == 1`、`entrySize == 128`、header CRC-32
（CRC 字段置零）与 entries CRC-32（`count*128`）、`entriesLba >= 2`、
`firstUsable >= entriesLba + entryBlocks`、`lastUsable >= firstUsable`、
`backupLba > lastUsable`、`backupLba - lastUsable > entryBlocks`、
`backupLba <= 0xFFFFFFFF`（READ(10) 可达）；每个已用分区的 `[first,last]` 在 usable
范围内且互不重叠。分区名从 UTF-16LE 解码为 ASCII，按大小写不敏感精确匹配。

Denylist：`xbl xbl_a xbl_b xbl_config abl boot boot_a boot_b init_boot vendor_boot dtbo
vbmeta super persist modemst1 modemst2 fsg fsc misc metadata frp cust rescue efs`
以及 Windows/NTFS 名 `win windows esp_win msftdata`。

## 8. 导出 ABI（`extern "C"`）

```c
VOID piano_ufs_storage_start(VOID);
VOID piano_ufs_storage_reset(VOID);
VOID piano_ufs_storage_bind_ops(const UfsPlatformOps *ops);
PianoDriverStage piano_ufs_storage_stage(VOID);
PianoStoragePublishMode piano_ufs_storage_publish_mode(VOID);
BOOL piano_ufs_storage_write_enabled(VOID);
BOOL piano_ufs_storage_check_write(UINT32 lun, UINT64 lba, UINT32 blocks);
```

`piano_ufs_storage_start` 与 `package/core/Board/PianoBoardInit.cpp` 的 weak hook 同名同签名。
`piano_ufs_storage_write_enabled()` 仅表示 `stage == ACTIVE && piano-ufs-write == 1`；
最终写授权以 `piano_ufs_storage_check_write()` 为准（还需有效 GPT 与已注册窗口）。
