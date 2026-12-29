/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* piano Layer 2 board console command manifest implementation.
 *
 * Registers the read-only `board.*` family into Layer 0 PianoCmdRegistry
 * (package/core/Common/debug/PianoCmdRegistry.h) and renders the board truth tables without
 * MMIO, libc formatting, heap allocation or static constructors.
 */
#include "types.h"
#include "PianoBoardCmds.h"

#include "PianoBoardIdentity.h"
#include "PianoPinMap.h"
#include "PianoBusMap.h"
#include "PianoSmmuMap.h"
#include "PianoPasMap.h"
#include "PianoPowerMap.h"

namespace {

#define PIANO_BOARD_CMD_LINE_MAX 384u

inline BOOL isSpace(CHAR8 c)
{
    return ((c == ' ') || (c == '\t') || (c == '\r') || (c == '\n')) ? TRUE : FALSE;
}

BOOL tokenEquals(const CHAR8 *cmd, const CHAR8 *lit)
{
    if ((cmd == nullptr) || (lit == nullptr)) {
        return FALSE;
    }
    while (isSpace(*cmd) != FALSE) {
        ++cmd;
    }
    while (*lit != '\0') {
        if (*cmd != *lit) {
            return FALSE;
        }
        ++cmd;
        ++lit;
    }
    while (isSpace(*cmd) != FALSE) {
        ++cmd;
    }
    return (*cmd == '\0') ? TRUE : FALSE;
}

const CHAR8 *safeStr(const CHAR8 *s)
{
    return (s != nullptr) ? s : "(none)";
}

UINTN appendStr(CHAR8 *dst, UINTN cap, UINTN pos, const CHAR8 *src)
{
    if ((dst == nullptr) || (src == nullptr) || (cap == 0u)) {
        return pos;
    }
    while ((*src != '\0') && (pos + 1u < cap)) {
        dst[pos++] = *src++;
    }
    dst[(pos < cap) ? pos : (cap - 1u)] = '\0';
    return pos;
}

UINTN appendDec(CHAR8 *dst, UINTN cap, UINTN pos, UINT64 value)
{
    CHAR8 digits[24];
    UINTN count = 0u;

    do {
        digits[count++] = (CHAR8)('0' + (CHAR8)(value % 10u));
        value /= 10u;
    } while ((value != 0u) && (count < sizeof(digits)));

    while ((count > 0u) && (pos + 1u < cap)) {
        dst[pos++] = digits[--count];
    }
    if (cap > 0u) {
        dst[(pos < cap) ? pos : (cap - 1u)] = '\0';
    }
    return pos;
}

UINTN appendHex(CHAR8 *dst, UINTN cap, UINTN pos, UINT64 value, UINT32 minDigits)
{
    static const CHAR8 kHex[] = "0123456789ABCDEF";
    CHAR8 digits[16];
    UINT32 count = 0u;

    do {
        digits[count++] = kHex[value & 0xFu];
        value >>= 4;
    } while ((value != 0u) && (count < sizeof(digits)));

    while ((count < minDigits) && (count < sizeof(digits))) {
        digits[count++] = '0';
    }
    while ((count > 0u) && (pos + 1u < cap)) {
        dst[pos++] = digits[--count];
    }
    if (cap > 0u) {
        dst[(pos < cap) ? pos : (cap - 1u)] = '\0';
    }
    return pos;
}

UINTN appendHexField(CHAR8 *dst, UINTN cap, UINTN pos, UINT64 value, UINT32 minDigits)
{
    pos = appendStr(dst, cap, pos, "0x");
    return appendHex(dst, cap, pos, value, minDigits);
}

const CHAR8 *busProtoName(PianoBoardBusProto proto)
{
    switch (proto) {
    case PIANO_BOARD_BUS_PROTO_I2C:
        return "i2c";
    case PIANO_BOARD_BUS_PROTO_SPI:
        return "spi";
    case PIANO_BOARD_BUS_PROTO_UART:
        return "uart";
    default:
        return "?";
    }
}

const CHAR8 *adcKindName(PianoBoardAdcKind kind)
{
    switch (kind) {
    case PIANO_BOARD_ADC_THERMISTOR:
        return "thermistor";
    case PIANO_BOARD_ADC_VOLTAGE:
        return "voltage";
    case PIANO_BOARD_ADC_CURRENT:
        return "current";
    case PIANO_BOARD_ADC_TEMP:
        return "temp";
    default:
        return "?";
    }
}

const CHAR8 *rpmhKindName(PianoBoardRpmhKind kind)
{
    switch (kind) {
    case PIANO_BOARD_RPMH_ARC:
        return "arc";
    case PIANO_BOARD_RPMH_BCM:
        return "bcm";
    default:
        return "?";
    }
}

const CHAR8 *memKindName(PianoBoardMemKind kind)
{
    switch (kind) {
    case PIANO_BOARD_MEM_FIRMWARE:
        return "firmware";
    case PIANO_BOARD_MEM_CONTAINER:
        return "container";
    case PIANO_BOARD_MEM_CHILD:
        return "child";
    case PIANO_BOARD_MEM_XNU_WINDOW:
        return "xnu-window";
    case PIANO_BOARD_MEM_PRAM:
        return "pram";
    default:
        return "?";
    }
}

VOID emitHelp(PianoCmdEmitFn emit, VOID *ctx)
{
    emit(ctx, "board: read-only piano board truth-table commands\r\n");
    emit(ctx, "  board.info   identity, SoC, CPU layout, GPU, display, firmware baseline\r\n");
    emit(ctx, "  board.pins   TLMM pins, reserved GPIO ranges, TLMM geometry\r\n");
    emit(ctx, "  board.buses  QUPv3 SEs, I2C/SPI devices, PCIe0 and SoundWire windows\r\n");
    emit(ctx, "  board.pas    PAS carveouts (ID, base, size, firmware, enabled)\r\n");
    emit(ctx, "  board.power  SPMI PMICs, ADC5-Gen3 channels, RPMh resources, reserved memory\r\n");
    emit(ctx, "  board.help   this text\r\n");
}

VOID emitInfo(PianoCmdEmitFn emit, VOID *ctx)
{
    CHAR8 line[PIANO_BOARD_CMD_LINE_MAX];
    UINTN pos = 0u;

    emit(ctx, "board: " PIANO_BOARD_MODEL "\r\n");
    emit(ctx, "board: soc=" PIANO_BOARD_SOC_NAME " platform=" PIANO_BOARD_SOC_PLATFORM
              " cpu=" PIANO_BOARD_CPU_MODEL " " PIANO_BOARD_CPU_CLUSTER_LAYOUT "\r\n");

    pos = appendStr(line, sizeof(line), pos, "board: cpus=");
    pos = appendDec(line, sizeof(line), pos, PIANO_BOARD_CPU_COUNT);
    pos = appendStr(line, sizeof(line), pos, " (E=");
    pos = appendDec(line, sizeof(line), pos, PIANO_BOARD_CPU_E_COUNT);
    pos = appendStr(line, sizeof(line), pos, " P=");
    pos = appendDec(line, sizeof(line), pos, PIANO_BOARD_CPU_P_COUNT);
    pos = appendStr(line, sizeof(line), pos, ") gpu=" PIANO_BOARD_GPU_NAME "\r\n");
    emit(ctx, line);

    pos = 0u;
    pos = appendStr(line, sizeof(line), pos, "board: ram=");
    pos = appendDec(line, sizeof(line), pos, PIANO_BOARD_RAM_GIB);
    pos = appendStr(line, sizeof(line), pos, "GiB storage=");
    pos = appendDec(line, sizeof(line), pos, PIANO_BOARD_STORAGE_GIB);
    pos = appendStr(line, sizeof(line), pos, "GiB display=");
    pos = appendDec(line, sizeof(line), pos, PIANO_BOARD_DISPLAY_WIDTH);
    pos = appendStr(line, sizeof(line), pos, "x");
    pos = appendDec(line, sizeof(line), pos, PIANO_BOARD_DISPLAY_HEIGHT);
    (VOID)appendStr(line, sizeof(line), pos, "\r\n");
    emit(ctx, line);

    emit(ctx, "board: panels=" PIANO_BOARD_PANEL_PRIMARY "/" PIANO_BOARD_PANEL_SECONDARY
              " msm-id=0x26a/0x20000 board-id=0x40008/0\r\n");
    emit(ctx, "board: firmware=" PIANO_BOARD_FIRMWARE_BASELINE " target=" PIANO_BOARD_OS_PROFILE
              " model=" PIANO_BOARD_ATT_MACHINE_MODEL " chip=" PIANO_BOARD_ATT_CHIP_ID "\r\n");
}

VOID emitPins(PianoCmdEmitFn emit, VOID *ctx)
{
    CHAR8 line[PIANO_BOARD_CMD_LINE_MAX];
    UINTN index;

    emit(ctx, "board.pins: TLMM=0x0F000000+0x01000000 gpio_base=0x0F100000 stride=0x1000 "
              "count=216\r\n");

    for (index = 0u; index < ARRAY_SIZE(kPianoBoardPins); ++index) {
        const PianoBoardPin *pin = &kPianoBoardPins[index];
        UINTN pos = 0u;

        pos = appendStr(line, sizeof(line), pos, "  pin ");
        pos = appendStr(line, sizeof(line), pos, safeStr(pin->name));
        pos = appendStr(line, sizeof(line), pos, " gpio=");
        pos = appendDec(line, sizeof(line), pos, pin->gpio);
        pos = appendStr(line, sizeof(line), pos, " sub=");
        pos = appendStr(line, sizeof(line), pos, safeStr(pin->subsystem));
        pos = appendStr(line, sizeof(line), pos, " role=");
        pos = appendStr(line, sizeof(line), pos, safeStr(pin->role));
        if (pin->shared != FALSE) {
            pos = appendStr(line, sizeof(line), pos, " shared");
        }
        (VOID)appendStr(line, sizeof(line), pos, "\r\n");
        emit(ctx, line);
    }

    emit(ctx, "  reserved gpio ranges (firmware-owned, never claim):\r\n");
    for (index = 0u; index < ARRAY_SIZE(kPianoReservedGpioRanges); ++index) {
        UINTN pos = 0u;
        pos = appendStr(line, sizeof(line), pos, "  reserved ");
        pos = appendDec(line, sizeof(line), pos, kPianoReservedGpioRanges[index].first);
        if (kPianoReservedGpioRanges[index].count > 1u) {
            pos = appendStr(line, sizeof(line), pos, "..");
            pos = appendDec(line, sizeof(line), pos,
                            kPianoReservedGpioRanges[index].first +
                                kPianoReservedGpioRanges[index].count - 1u);
        }
        pos = appendStr(line, sizeof(line), pos, "\r\n");
        emit(ctx, line);
    }
}

VOID emitBuses(PianoCmdEmitFn emit, VOID *ctx)
{
    CHAR8 line[PIANO_BOARD_CMD_LINE_MAX];
    UINTN index;

    emit(ctx, "board.buses: QUPv3 SEs (16 KiB each), PCIe0 (WCN7860) and SoundWire windows\r\n");

    for (index = 0u; index < ARRAY_SIZE(kPianoBoardQupSe); ++index) {
        const PianoBoardQupSe *se = &kPianoBoardQupSe[index];
        UINTN pos = 0u;

        pos = appendStr(line, sizeof(line), pos, "  se ");
        pos = appendStr(line, sizeof(line), pos, safeStr(se->name));
        pos = appendStr(line, sizeof(line), pos, " base=");
        pos = appendHexField(line, sizeof(line), pos, se->base, 8u);
        pos = appendStr(line, sizeof(line), pos, " size=");
        pos = appendHexField(line, sizeof(line), pos, se->size, 4u);
        pos = appendStr(line, sizeof(line), pos, " spi=");
        pos = appendHexField(line, sizeof(line), pos, se->gicSpi, 3u);
        pos = appendStr(line, sizeof(line), pos, " proto=");
        pos = appendStr(line, sizeof(line), pos, busProtoName(se->protocol));
        pos = appendStr(line, sizeof(line), pos, " owner=");
        pos = appendStr(line, sizeof(line), pos, safeStr(se->owner));
        pos = appendStr(line, sizeof(line), pos, " device=");
        pos = appendStr(line, sizeof(line), pos, safeStr(se->device));
        (VOID)appendStr(line, sizeof(line), pos, "\r\n");
        emit(ctx, line);
    }

    for (index = 0u; index < ARRAY_SIZE(kPianoBoardI2cDevices); ++index) {
        const PianoBoardI2cDevice *dev = &kPianoBoardI2cDevices[index];
        UINTN pos = 0u;

        pos = appendStr(line, sizeof(line), pos, "  i2c ");
        pos = appendStr(line, sizeof(line), pos, safeStr(dev->name));
        pos = appendStr(line, sizeof(line), pos, " se=");
        pos = appendHexField(line, sizeof(line), pos, dev->seBase, 8u);
        pos = appendStr(line, sizeof(line), pos, " addr=");
        pos = appendHexField(line, sizeof(line), pos, dev->addr7, 2u);
        pos = appendStr(line, sizeof(line), pos, " sub=");
        pos = appendStr(line, sizeof(line), pos, safeStr(dev->subsystem));
        (VOID)appendStr(line, sizeof(line), pos, "\r\n");
        emit(ctx, line);
    }

    for (index = 0u; index < ARRAY_SIZE(kPianoBoardSpiDevices); ++index) {
        const PianoBoardSpiDevice *dev = &kPianoBoardSpiDevices[index];
        UINTN pos = 0u;

        pos = appendStr(line, sizeof(line), pos, "  spi ");
        pos = appendStr(line, sizeof(line), pos, safeStr(dev->name));
        pos = appendStr(line, sizeof(line), pos, " se=");
        pos = appendHexField(line, sizeof(line), pos, dev->seBase, 8u);
        pos = appendStr(line, sizeof(line), pos, " cs=");
        pos = appendDec(line, sizeof(line), pos, dev->chipSelect);
        pos = appendStr(line, sizeof(line), pos, " max_hz=");
        pos = appendDec(line, sizeof(line), pos, dev->maxHz);
        pos = appendStr(line, sizeof(line), pos, " note=");
        pos = appendStr(line, sizeof(line), pos, safeStr(dev->note));
        (VOID)appendStr(line, sizeof(line), pos, "\r\n");
        emit(ctx, line);
    }

    for (index = 0u; index < ARRAY_SIZE(kPianoBoardBusWindows); ++index) {
        const PianoBoardBusWindow *win = &kPianoBoardBusWindows[index];
        UINTN pos = 0u;

        pos = appendStr(line, sizeof(line), pos, "  window ");
        pos = appendStr(line, sizeof(line), pos, safeStr(win->name));
        pos = appendStr(line, sizeof(line), pos, " base=");
        pos = appendHexField(line, sizeof(line), pos, win->base, 8u);
        pos = appendStr(line, sizeof(line), pos, " size=");
        pos = appendHexField(line, sizeof(line), pos, win->size, 1u);
        pos = appendStr(line, sizeof(line), pos, " device=");
        pos = appendStr(line, sizeof(line), pos, safeStr(win->device));
        (VOID)appendStr(line, sizeof(line), pos, "\r\n");
        emit(ctx, line);
    }
}

VOID emitPas(PianoCmdEmitFn emit, VOID *ctx)
{
    CHAR8 line[PIANO_BOARD_CMD_LINE_MAX];
    UINTN index;

    emit(ctx, "board.pas: PAS / PIL carveouts\r\n");
    for (index = 0u; index < ARRAY_SIZE(kPianoPasRegions); ++index) {
        const PianoBoardPasRegion *region = &kPianoPasRegions[index];
        UINTN pos = 0u;

        pos = appendStr(line, sizeof(line), pos, "  pas ");
        pos = appendStr(line, sizeof(line), pos, safeStr(region->name));
        pos = appendStr(line, sizeof(line), pos, " id=");
        pos = appendHexField(line, sizeof(line), pos, region->pasId, 1u);
        pos = appendStr(line, sizeof(line), pos, " base=");
        pos = appendHexField(line, sizeof(line), pos, region->carveoutPhys, 8u);
        pos = appendStr(line, sizeof(line), pos, " size=");
        pos = appendHexField(line, sizeof(line), pos, region->carveoutSize, 1u);
        pos = appendStr(line, sizeof(line), pos, " fw=");
        pos = appendStr(line, sizeof(line), pos, safeStr(region->firmware));
        pos = appendStr(line, sizeof(line), pos, " dtb=");
        pos = appendStr(line, sizeof(line), pos, safeStr(region->dtbFirmware));
        pos = appendStr(line, sizeof(line), pos, " enabled=");
        pos = appendDec(line, sizeof(line), pos, (region->enabled != FALSE) ? 1u : 0u);
        (VOID)appendStr(line, sizeof(line), pos, "\r\n");
        emit(ctx, line);
    }
}

VOID emitPower(PianoCmdEmitFn emit, VOID *ctx)
{
    CHAR8 line[PIANO_BOARD_CMD_LINE_MAX];
    UINTN index;

    emit(ctx, "board.power: ddr_top=0xB00000000 class=12GiB high=0x800000000..0xB00000000 "
              "xnu=0x8C0000000+0x240000000 (9216 MiB) darwinboot=9212 MiB "
              "pram=0xAFFE00000+0x100000\r\n");

    for (index = 0u; index < ARRAY_SIZE(kPianoSpmiPmics); ++index) {
        const PianoBoardPmic *pmic = &kPianoSpmiPmics[index];
        UINTN pos = 0u;

        pos = appendStr(line, sizeof(line), pos, "  pmic ");
        pos = appendStr(line, sizeof(line), pos, safeStr(pmic->name));
        pos = appendStr(line, sizeof(line), pos, " sid=");
        pos = appendDec(line, sizeof(line), pos, pmic->sid);
        pos = appendStr(line, sizeof(line), pos, " role=");
        pos = appendStr(line, sizeof(line), pos, safeStr(pmic->role));
        (VOID)appendStr(line, sizeof(line), pos, "\r\n");
        emit(ctx, line);
    }

    for (index = 0u; index < ARRAY_SIZE(kPianoBoardAdcChannels); ++index) {
        const PianoBoardAdcChannel *adc = &kPianoBoardAdcChannels[index];
        UINTN pos = 0u;

        pos = appendStr(line, sizeof(line), pos, "  adc ");
        pos = appendStr(line, sizeof(line), pos, safeStr(adc->name));
        pos = appendStr(line, sizeof(line), pos, " code=");
        pos = appendHexField(line, sizeof(line), pos, adc->code, 3u);
        pos = appendStr(line, sizeof(line), pos, " kind=");
        pos = appendStr(line, sizeof(line), pos, adcKindName(adc->kind));
        (VOID)appendStr(line, sizeof(line), pos, "\r\n");
        emit(ctx, line);
    }

    for (index = 0u; index < ARRAY_SIZE(kPianoRpmhResources); ++index) {
        const PianoBoardRpmhResource *rpmh = &kPianoRpmhResources[index];
        UINTN pos = 0u;

        pos = appendStr(line, sizeof(line), pos, "  rpmh ");
        pos = appendStr(line, sizeof(line), pos, safeStr(rpmh->name));
        pos = appendStr(line, sizeof(line), pos, " kind=");
        pos = appendStr(line, sizeof(line), pos, rpmhKindName(rpmh->kind));
        pos = appendStr(line, sizeof(line), pos, " sub=");
        pos = appendStr(line, sizeof(line), pos, safeStr(rpmh->subsystem));
        (VOID)appendStr(line, sizeof(line), pos, "\r\n");
        emit(ctx, line);
    }

    for (index = 0u; index < ARRAY_SIZE(kPianoReservedMemory); ++index) {
        const PianoBoardReservedMem *mem = &kPianoReservedMemory[index];
        UINTN pos = 0u;

        pos = appendStr(line, sizeof(line), pos, "  mem ");
        pos = appendStr(line, sizeof(line), pos, safeStr(mem->name));
        pos = appendStr(line, sizeof(line), pos, " base=");
        pos = appendHexField(line, sizeof(line), pos, mem->physBase, 8u);
        pos = appendStr(line, sizeof(line), pos, " size=");
        pos = appendHexField(line, sizeof(line), pos, mem->size, 1u);
        pos = appendStr(line, sizeof(line), pos, " kind=");
        pos = appendStr(line, sizeof(line), pos, memKindName(mem->kind));
        pos = appendStr(line, sizeof(line), pos, " no_map=");
        pos = appendDec(line, sizeof(line), pos, (mem->noMap != FALSE) ? 1u : 0u);
        pos = appendStr(line, sizeof(line), pos, " parent=");
        pos = appendStr(line, sizeof(line), pos, safeStr(mem->parent));
        (VOID)appendStr(line, sizeof(line), pos, "\r\n");
        emit(ctx, line);
    }
}

} /* namespace */

extern "C" BOOL piano_board_handle_command(const CHAR8 *cmd, PianoCmdEmitFn emit, VOID *ctx)
{
    if ((cmd == nullptr) || (emit == nullptr)) {
        return FALSE;
    }
    if ((tokenEquals(cmd, "board.help") != FALSE) || (tokenEquals(cmd, "board") != FALSE)) {
        emitHelp(emit, ctx);
        return TRUE;
    }
    if (tokenEquals(cmd, "board.info") != FALSE) {
        emitInfo(emit, ctx);
        return TRUE;
    }
    if (tokenEquals(cmd, "board.pins") != FALSE) {
        emitPins(emit, ctx);
        return TRUE;
    }
    if (tokenEquals(cmd, "board.buses") != FALSE) {
        emitBuses(emit, ctx);
        return TRUE;
    }
    if (tokenEquals(cmd, "board.pas") != FALSE) {
        emitPas(emit, ctx);
        return TRUE;
    }
    if (tokenEquals(cmd, "board.power") != FALSE) {
        emitPower(emit, ctx);
        return TRUE;
    }
    return FALSE;
}

extern "C" VOID piano_board_cmds_register_all(VOID)
{
    (VOID)piano_cmd_register(
        PIANO_BOARD_CMD_FAMILY,
        "board.,board",
        "  board: board.info / board.pins / board.buses / board.pas / board.power / board.help",
        "board.info board.pins board.buses board.pas board.power board.help",
        piano_board_handle_command);
}
