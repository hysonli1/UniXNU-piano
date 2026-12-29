/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Nt36532Protocol.h — portable Novatek NT36532E host-download (THP) protocol layer.
 *
 * The controller is the touch half of the piano TDDI on qupv3_se2_spi (0x00A88000, CS0,
 * 19.2 MHz, mode 0) and raises GPIO162 for every frame.  It has no touch-firmware flash:
 * the host resets the touch MCU, finds its trim ID, writes the firmware into SRAM with a
 * hardware CRC check, then the MCU streams 40 x 60 int16 electrode matrices behind IRQ.
 *
 * Framing (UPSTREAM vendor flow, see refs/.../drivers/PianoTouch/Nt36532.h):
 *   page select  {0xff, addr >> 15, addr >> 7}
 *   write        {0x80 | (addr & 0x7f), data...}   (chunked by bus.maxWrite)
 *   read         {addr & 0x7f, dummy, 0...}        (data from the third byte)
 * Identify: engine reset 0x7fff80 <- 0x5a; per hardware table {trim, swrst} (3 tables,
 *   5 tries each) swrst <- 0x69, 6 zero bytes at trim, 6 bytes back: NT36532 when bytes
 *   3..5 are 32 65 03 (byte 0 == 0x0e is the "E"); ENB_CASC 0x1fb12c bit 0 clear selects
 *   cascade: event buffer 0x11c400, poll info 0x1093d8 (else 0x125800 / none).
 * Download: bootloader reset; ILM/DLM bank descriptors + golden CRCs; auto copy
 *   0x1fc925 <- 0x56 when the image has a cascaded second header (polled back to 0);
 *   every partition, size + 1 bytes; 6 zero bytes at event + 0x60, {0xae, 0} at
 *   event + 0x50; BOOT_RDY 0x1fb50d <- 1; poll reset state (event + 0x60) 0xa0..0xaf.
 * Start: payload length from poll info bytes 2..3; firmware info at event + 0x78;
 *   calibrated when the reset state reaches 0xa3; host commands {0xbf, cmd, 0, value
 *   LE16} at event + 0x50 (0x04 = 0 stylus off, 0x19 = 1 idle baseline, 0x01 = 2 mode).
 *
 * Freestanding C++20: types.h / Board headers only, no libc/STL, no heap, no FP, no
 * static constructors.  The caller owns every buffer (tx/rx and the image records).
 */
#pragma once
#ifndef PIANO_TOUCH_NT36532_PROTOCOL_H
#define PIANO_TOUCH_NT36532_PROTOCOL_H

#include "types.h"
#include "PianoBoardIdentity.h"
#include "PianoBusMap.h"
#include "PianoPinMap.h"

namespace piano_touch {

/* Board wiring reused from the authoritative Board truth tables. */
constexpr UINT32 kTouchSpiSeBase     = (UINT32)PIANO_BOARD_BUS_SE2_SPI_BASE; /* 0x00A88000 */
constexpr UINT32 kTouchSpiSpeedHz    = 19200000u;
constexpr UINT32 kTouchSpiChipSelect = 0u;
constexpr UINT32 kTouchSpiMode       = 0u;
constexpr UINT32 kTouchIrqGpio       = (UINT32)PIANO_BOARD_PIN_TOUCH_IRQ_GPIO; /* 162 */
constexpr UINT32 kTouchPanelIdGpio   = (UINT32)PIANO_BOARD_PIN_LCD_ID_GPIO;    /* 100 */
static_assert(kTouchSpiSeBase == 0x00A88000u, "touch SPI engine must be qupv3_se2_spi");
static_assert(kTouchIrqGpio == 162u, "touch IRQ must be GPIO162");
static_assert(kTouchPanelIdGpio == 100u, "panel ID strap must be GPIO100");

/* One chip-select-framed full-duplex transfer of len bytes (rx null: TX only); 0 = done.
 * maxWrite / maxRead bound the data bytes one transfer may carry after its offset byte. */
struct TouchSpiBus {
    VOID *ctx;
    INT32 (*xfer)(VOID *ctx, const UINT8 *tx, UINT8 *rx, UINT32 len);
    VOID (*sleepMs)(VOID *ctx, UINT32 ms);
    UINT32 maxWrite;
    UINT32 maxRead;
};

enum : INT32 {
    kTouchOk         = 0,
    kTouchErrBus     = -5,
    kTouchErrParam   = -22,
    kTouchErrChip    = -19,
    kTouchErrImage   = -8,
    kTouchErrTimeout = -110,
    kTouchErrState   = -71,
};

/* Controller registers / memory map (all verified against the vendor host-download flow). */
constexpr UINT32 kEngReset          = 0x7FFF80u;
constexpr UINT32 kEnbCasc           = 0x1FB12Cu;
constexpr UINT32 kSwrst             = 0x1FB43Eu;
constexpr UINT32 kBootRdy           = 0x1FB50Du;
constexpr UINT32 kTxAutoCopyEn      = 0x1FC925u;
constexpr UINT32 kIlmDes            = 0x1FB528u;
constexpr UINT32 kIlmLength         = 0x1FB518u;
constexpr UINT32 kIlmGolden         = 0x1FB500u;
constexpr UINT32 kDlmDes            = 0x1FB52Cu;
constexpr UINT32 kDlmLength         = 0x1FB530u;
constexpr UINT32 kDlmGolden         = 0x1FB504u;
constexpr UINT32 kEventCascadeE     = 0x11C400u;
constexpr UINT32 kEventSingle       = 0x125800u;
constexpr UINT32 kPollInfoCascadeE  = 0x1093D8u;

enum : UINT8 {
    kEvHostCmd       = 0x50u,
    kEvResetComplete = 0x60u,
    kEvFwInfo        = 0x78u,
};
enum : UINT8 {
    kResetStateInit       = 0xA0u,
    kResetStateCalibrated = 0xA3u,
    kResetStateMax        = 0xAFu,
};
enum : UINT8 {
    kCmdOpMode       = 0x01u,
    kCmdStylus       = 0x04u,
    kCmdIdleBaseline = 0x19u,
};
constexpr UINT16 kIdleBaselineUpdate = 1u;

struct NtHwRegs {
    UINT32 trim;
    UINT32 swrst;
};
constexpr NtHwRegs kNtHwRegs[3] = {
    { 0x1FB104u, 0x1FB43Eu },
    { 0x03F004u, 0x03F0FEu },
    { 0x01F64Eu, 0x01F01Au },
};

/* THP transport and frame limits. */
constexpr UINT32 kTouchTransportBytes = 257u; /* frame[0] zero + 256-byte transport block */
constexpr UINT32 kTouchDefaultPayload = 5160u;
constexpr UINT32 kTouchMaxFrame       = 8192u;
constexpr UINT32 kTouchMaxPayload     = kTouchMaxFrame - kTouchTransportBytes - 1u;

/* Firmware image limits.  TOUCH-001: the 864-byte all-zero stub must never be accepted. */
constexpr UINT32 kTouchFirmwareMinBytes = 65536u; /* 64 KiB hard floor */
constexpr UINT32 kTouchStubBytes        = 864u;   /* the historical all-zero stub object */
constexpr UINT32 kTouchImageMax         = 0x100000u;
constexpr UINT32 kTouchMaxPartitions    = 32u;

/* --------------------------------------------------------------------------------------------
 * Little-endian helpers
 * -------------------------------------------------------------------------------------------- */

inline UINT16 le16(const UINT8 *p)
{
    return (UINT16)((UINT32)p[0] | ((UINT32)p[1] << 8));
}

inline UINT32 le32(const UINT8 *p)
{
    return (UINT32)p[0] | ((UINT32)p[1] << 8) | ((UINT32)p[2] << 16) | ((UINT32)p[3] << 24);
}

inline VOID put16(UINT8 *p, UINT32 v)
{
    p[0] = (UINT8)v;
    p[1] = (UINT8)(v >> 8);
}

inline VOID put32(UINT8 *p, UINT32 v)
{
    put16(p, v);
    put16(p + 2, v >> 16);
}

inline VOID fillBytes(UINT8 *p, UINT8 v, UINT32 n)
{
    for (UINT32 i = 0; i < n; ++i) {
        p[i] = v;
    }
}

inline VOID copyBytes(UINT8 *d, const UINT8 *s, UINT32 n)
{
    for (UINT32 i = 0; i < n; ++i) {
        d[i] = s[i];
    }
}

/* --------------------------------------------------------------------------------------------
 * Firmware image (vendor host-download .bin layout)
 * -------------------------------------------------------------------------------------------- */

struct TouchPartition {
    UINT32 bin;  /* offset of the partition data in the image file */
    UINT32 sram; /* controller SRAM address */
    UINT32 size; /* payload size in bytes */
    UINT32 crc;  /* ILM/DLM: computed CRC-32; info/overlay: the record's stored CRC */
};

struct TouchFirmwareImage {
    UINT32 bytes;        /* image size bounded by the trailing "NVT"/"MOD" 4 KiB sector */
    UINT32 count;        /* partitions: ILM, DLM, info, overlay */
    BOOL cascade2nd;     /* a cascaded second header: the download uses auto copy */
    UINT8 version;
    TouchPartition part[kTouchMaxPartitions];
};

struct TouchFirmwareInfo {
    UINT32 bytes;
    UINT32 partitionCount;
    UINT32 infoCount;
    UINT32 overlayCount;
    UINT32 crcVerified;       /* info/overlay records whose stored CRC matched */
    UINT32 totalUploadBytes;  /* sum of (size + 1) over the partitions */
    UINT32 ilmSize;
    UINT32 dlmSize;
    UINT32 ilmCrc;
    UINT32 dlmCrc;
    BOOL cascade2nd;
    UINT8 version;
};

/* The vendor's word-wise CRC-32 (polynomial 0x04c11db7, no reflection) over
 * (len + 4) / 4 little-endian words; bytes beyond avail read as 0. */
inline UINT32 crc32Words(const UINT8 *d, UINT32 len, UINT32 avail)
{
    UINT32 sum = 0xFFFFFFFFu;
    const UINT32 words = (len + 4u) / 4u;
    for (UINT32 i = 0; i < words; ++i) {
        UINT32 w = 0u;
        for (UINT32 b = 0; b < 4u; ++b) {
            const UINT32 at = i * 4u + b;
            if (at < avail) {
                w |= (UINT32)d[at] << (8u * b);
            }
        }
        sum ^= w;
        for (UINT32 j = 0; j < 32u; ++j) {
            sum = (sum & 0x80000000u) ? ((sum << 1) ^ 0x04C11DB7u) : (sum << 1);
        }
    }
    return sum;
}

inline VOID touchZeroMemory(VOID *p, UINTN bytes)
{
    UINT8 *b = (UINT8 *)p;
    for (UINTN i = 0; i < bytes; ++i) {
        b[i] = 0u;
    }
}

/* Parse the vendor image layout: 0, or kErrImage / kErrParam.  Only sizes, addresses
 * and CRCs are derived; no byte of the image is ever logged. */
inline INT32 parseImage(const UINT8 *d, UINT32 bytes, TouchFirmwareImage &im)
{
    touchZeroMemory(&im, sizeof(im));
    if (d == 0 || bytes < kTouchFirmwareMinBytes || bytes > kTouchImageMax) {
        return kTouchErrParam;
    }
    UINT32 bounded = 0u;
    for (UINT32 s = bytes / 4096u; s > 0u && bounded == 0u; --s) {
        const UINT8 *e = d + s * 4096u - 3u;
        if ((e[0] == 'N' && e[1] == 'V' && e[2] == 'T') ||
            (e[0] == 'M' && e[1] == 'O' && e[2] == 'D')) {
            bounded = s * 4096u;
        }
    }
    if (bounded == 0u) {
        return kTouchErrImage;
    }
    im.bytes = bounded;
    const UINT32 ver = bounded - 4096u;
    if ((UINT8)(d[ver] ^ d[ver + 1u]) != 0xFFu) {
        return kTouchErrImage;
    }
    im.version = d[ver];

    const UINT32 end = le32(d);
    if (end < 0x30u || end > bytes) {
        return kTouchErrImage;
    }
    im.cascade2nd = ((d[0x20] & 0x02u) != 0u) ? TRUE : FALSE;
    UINT32 info = 0u;
    UINT32 pos = 0x30u;
    if (im.cascade2nd) {
        while (pos < end / 2u) {
            ++info;
            pos += 0x10u;
        }
        ++info;
    } else {
        while (pos < end) {
            ++info;
            pos += 0x10u;
        }
    }
    const UINT32 overlay = (d[0x28] & 0x10u) ? (UINT32)(d[0x28] & 0x0Fu) : 0u;
    const UINT32 count = 2u + overlay + info;
    if (count > kTouchMaxPartitions) {
        return kTouchErrImage;
    }
    BOOL header = FALSE;
    pos = 0x30u;
    for (UINT32 l = 0; l < count; ++l) {
        TouchPartition &p = im.part[l];
        if (l < 2u) {
            p.bin = le32(d + l * 12u);
            p.sram = le32(d + 4u + l * 12u);
            p.size = le32(d + 8u + l * 12u);
            if ((UINT64)p.bin + (UINT64)((p.size + 4u) / 4u) * 4u > (UINT64)bytes) {
                return kTouchErrImage;
            }
            p.crc = crc32Words(d + p.bin, p.size, bytes - p.bin);
        } else {
            /* A record after the header keeps the previous position unless a cascaded
             * second header sits at end - 0x10. */
            if (l < 2u + info) {
                if (!header) {
                    pos = 0x30u + 0x10u * (l - 2u);
                } else if (im.cascade2nd) {
                    pos = end - 0x10u;
                }
            } else {
                pos = im.part[1].bin + 0x10u * (l - 2u - info);
            }
            if ((UINT64)pos + 16u > (UINT64)bytes) {
                return kTouchErrImage;
            }
            p.sram = le32(d + pos);
            p.size = le32(d + pos + 4u);
            p.bin = le32(d + pos + 8u);
            p.crc = le32(d + pos + 12u);
            if (l < 2u + info && p.bin < end && p.size != 0u) {
                header = TRUE;
            }
        }
        if ((UINT64)p.bin + (UINT64)p.size > (UINT64)bytes) {
            return kTouchErrImage;
        }
    }
    if (im.part[0].size == 0u || im.part[1].size == 0u) {
        return kTouchErrImage;
    }
    im.count = count;
    return kTouchOk;
}

/* TOUCH-001 firmware gate.  Rejects NULL, the 864-byte stub and any truncated image
 * (hard 64 KiB floor), requires a trailing "NVT"/"MOD" 4 KiB sector with a valid
 * version + complement, valid ILM/DLM records with non-zero sizes, and verifies the
 * info/overlay partition bounds and stored CRC-32 values.  Fills *out when non-null. */
inline INT32 validateFirmwareImage(const UINT8 *d, UINT32 bytes, TouchFirmwareInfo *out)
{
    if (out != 0) {
        touchZeroMemory(out, sizeof(*out));
    }
    if (d == 0) {
        return kTouchErrParam;
    }
    if (bytes < kTouchFirmwareMinBytes || bytes == kTouchStubBytes) {
        return kTouchErrImage;
    }
    if (bytes > kTouchImageMax) {
        return kTouchErrParam;
    }
    TouchFirmwareImage im;
    const INT32 rc = parseImage(d, bytes, im);
    if (rc != kTouchOk) {
        return rc;
    }
    if (im.part[0].size == 0u || im.part[1].size == 0u) {
        return kTouchErrImage;
    }
    UINT32 crcVerified = 0u;
    UINT32 upload = 0u;
    for (UINT32 l = 0; l < im.count; ++l) {
        const TouchPartition &p = im.part[l];
        if (l >= 2u) {
            if (p.size != 0u) {
                const UINT32 crc = crc32Words(d + p.bin, p.size, bytes - p.bin);
                if (crc != p.crc) {
                    return kTouchErrImage;
                }
                ++crcVerified;
            }
        }
        if (p.size != 0u) {
            upload += p.size + 1u;
        }
    }
    if (out != 0) {
        const UINT32 overlay = (d[0x28] & 0x10u) ? (UINT32)(d[0x28] & 0x0Fu) : 0u;
        out->bytes = im.bytes;
        out->partitionCount = im.count;
        out->overlayCount = overlay;
        out->infoCount = (im.count >= 2u + overlay) ? (im.count - 2u - overlay) : 0u;
        out->crcVerified = crcVerified;
        out->totalUploadBytes = upload;
        out->ilmSize = im.part[0].size;
        out->dlmSize = im.part[1].size;
        out->ilmCrc = im.part[0].crc;
        out->dlmCrc = im.part[1].crc;
        out->cascade2nd = im.cascade2nd;
        out->version = im.version;
    }
    return kTouchOk;
}

/* --------------------------------------------------------------------------------------------
 * Chip transport state (all buffers caller-owned)
 * -------------------------------------------------------------------------------------------- */

struct Nt36532Chip {
    TouchSpiBus bus;
    UINT8 *tx; /* >= 3 and maxWrite + 1 bytes */
    UINT8 *rx; /* >= maxRead + 2 bytes */
    UINT32 txBytes;
    UINT32 rxBytes;
    /* identify */
    UINT8 id[6];
    INT32 table;
    UINT32 tries;
    BOOL cascade;
    BOOL e;
    UINT32 eventBuf;
    UINT32 pollInfo;
    /* download evidence */
    UINT32 attempt;
    UINT32 stage;
    UINT32 polls;
    INT32 stageRc;
    UINT8 resetState;
    UINT8 autoCopy;
    UINT32 written;
    /* start */
    UINT32 payload;
    UINT32 payloadReported;
    UINT8 fwVersion;
    UINT8 xNum;
    UINT8 yNum;
    UINT8 calibrated;
    BOOL fwInfoValid;
    INT32 stylusRc;
    INT32 baselineRc;
    INT32 modeRc;
    /* probeState */
    UINT8 probeVersion;
    UINT8 probeComplement;
    UINT8 probeReset;
};

inline VOID ntSleepMs(Nt36532Chip &c, UINT32 ms)
{
    if (c.bus.sleepMs != 0 && ms != 0u) {
        c.bus.sleepMs(c.bus.ctx, ms);
    }
}

inline INT32 ntRaw(Nt36532Chip &c, UINT32 len, BOOL read)
{
    if (c.bus.xfer == 0 || c.tx == 0) {
        return kTouchErrParam;
    }
    if (read && c.rx == 0) {
        return kTouchErrParam;
    }
    return c.bus.xfer(c.bus.ctx, c.tx, read ? c.rx : 0, len) ? kTouchErrBus : kTouchOk;
}

inline INT32 ntSetPage(Nt36532Chip &c, UINT32 addr)
{
    c.tx[0] = 0xFFu;
    c.tx[1] = (UINT8)(addr >> 15);
    c.tx[2] = (UINT8)(addr >> 7);
    return ntRaw(c, 3u, FALSE);
}

/* Write len bytes from addr on, in transfers of at most maxWrite data bytes, each after
 * its own page select. */
inline INT32 ntWrite(Nt36532Chip &c, UINT32 addr, const UINT8 *data, UINT32 len)
{
    if (len == 0u || c.txBytes < 3u || c.bus.maxWrite == 0u || data == 0) {
        return kTouchErrParam;
    }
    UINT32 chunk = c.bus.maxWrite;
    if (chunk > c.txBytes - 1u) {
        chunk = c.txBytes - 1u;
    }
    for (UINT32 done = 0; done < len;) {
        const UINT32 n = (len - done < chunk) ? (len - done) : chunk;
        INT32 r = ntSetPage(c, addr + done);
        if (r != kTouchOk) {
            return r;
        }
        c.tx[0] = (UINT8)(0x80u | ((addr + done) & 0x7Fu));
        copyBytes(c.tx + 1, data + done, n);
        r = ntRaw(c, n + 1u, FALSE);
        if (r != kTouchOk) {
            return r;
        }
        done += n;
    }
    return kTouchOk;
}

inline INT32 ntWriteByte(Nt36532Chip &c, UINT32 addr, UINT8 v)
{
    return ntWrite(c, addr, &v, 1u);
}

inline INT32 ntWrite3(Nt36532Chip &c, UINT32 addr, UINT32 v)
{
    const UINT8 b[3] = { (UINT8)v, (UINT8)(v >> 8), (UINT8)(v >> 16) };
    return ntWrite(c, addr, b, 3u);
}

inline INT32 ntWrite4(Nt36532Chip &c, UINT32 addr, UINT32 v)
{
    const UINT8 b[4] = { (UINT8)v, (UINT8)(v >> 8), (UINT8)(v >> 16), (UINT8)(v >> 24) };
    return ntWrite(c, addr, b, 4u);
}

/* Read len bytes from addr on, in transfers of at most maxRead data bytes, each after its
 * own page select; the data starts at the third byte. */
inline INT32 ntRead(Nt36532Chip &c, UINT32 addr, UINT8 *out, UINT32 len)
{
    if (len == 0u || out == 0 || c.rxBytes < 3u || c.txBytes < 3u || c.bus.maxRead == 0u) {
        return kTouchErrParam;
    }
    UINT32 chunk = c.bus.maxRead;
    if (chunk > c.rxBytes - 2u) {
        chunk = c.rxBytes - 2u;
    }
    if (chunk > c.txBytes - 2u) {
        chunk = c.txBytes - 2u;
    }
    for (UINT32 done = 0; done < len;) {
        const UINT32 n = (len - done < chunk) ? (len - done) : chunk;
        INT32 r = ntSetPage(c, addr + done);
        if (r != kTouchOk) {
            return r;
        }
        fillBytes(c.tx, 0u, n + 2u);
        c.tx[0] = (UINT8)((addr + done) & 0x7Fu);
        r = ntRaw(c, n + 2u, TRUE);
        if (r != kTouchOk) {
            return r;
        }
        copyBytes(out + done, c.rx + 2, n);
        done += n;
    }
    return kTouchOk;
}

inline BOOL ntTrimMatches(const UINT8 id[6], BOOL *e)
{
    if (id[3] != 0x32u || id[4] != 0x65u || id[5] != 0x03u) {
        return FALSE;
    }
    if (e != 0) {
        *e = (id[0] == 0x0Eu) ? TRUE : FALSE;
    }
    return TRUE;
}

/* Engine reset, then the trim-ID loop over the three hardware tables (5 tries each);
 * selects the memory map.  kErrChip when no table answers with an NT36532 ID. */
inline INT32 ntIdentify(Nt36532Chip &c)
{
    INT32 r = ntWriteByte(c, kEngReset, 0x5Au);
    if (r != kTouchOk) {
        return r;
    }
    ntSleepMs(c, 11u);
    c.table = -1;
    c.tries = 0u;
    for (UINT32 t = 0; t < 3u && c.table < 0; ++t) {
        for (UINT32 k = 0; k < 5u; ++k) {
            ++c.tries;
            r = ntWriteByte(c, kNtHwRegs[t].swrst, 0x69u);
            if (r != kTouchOk) {
                return r;
            }
            ntSleepMs(c, 5u);
            const UINT8 zero[6] = { 0u, 0u, 0u, 0u, 0u, 0u };
            r = ntWrite(c, kNtHwRegs[t].trim, zero, 6u);
            if (r != kTouchOk) {
                return r;
            }
            r = ntRead(c, kNtHwRegs[t].trim, c.id, 6u);
            if (r != kTouchOk) {
                return r;
            }
            if (ntTrimMatches(c.id, &c.e)) {
                c.table = (INT32)t;
                break;
            }
            ntSleepMs(c, 10u);
        }
    }
    if (c.table < 0) {
        return kTouchErrChip;
    }
    UINT8 casc = 0u;
    r = ntRead(c, kEnbCasc, &casc, 1u);
    if (r != kTouchOk) {
        return r;
    }
    c.cascade = ((casc & 1u) == 0u) ? TRUE : FALSE;
    c.eventBuf = (c.e && c.cascade) ? kEventCascadeE : kEventSingle;
    c.pollInfo = (c.e && c.cascade) ? kPollInfoCascadeE : 0u;
    return kTouchOk;
}

inline INT32 ntResetState(Nt36532Chip &c, UINT8 *state)
{
    UINT8 b[5] = { 0u, 0u, 0u, 0u, 0u };
    const INT32 r = ntRead(c, c.eventBuf + kEvResetComplete, b, 5u);
    *state = b[0];
    return r;
}

/* Host download with the hardware CRC check; kTouchOk once the reset state is
 * 0xa0..0xaf.  Three attempts. */
inline INT32 ntDownload(Nt36532Chip &c, const TouchFirmwareImage &im, const UINT8 *fw,
                        UINT32 fwBytes)
{
    if (c.eventBuf == 0u || im.count < 2u || fw == 0 || im.part[0].size == 0u ||
        im.part[1].size == 0u) {
        return kTouchErrParam;
    }
    INT32 rc = kTouchErrTimeout;
    for (c.attempt = 1u; c.attempt <= 3u; ++c.attempt) {
        c.written = 0u;
        c.stage = 1u;
        rc = ntWriteByte(c, kSwrst, 0x69u);
        if (rc == kTouchOk) {
            ntSleepMs(c, 5u);
            c.stage = 2u;
            rc = ntWrite3(c, kIlmDes, im.part[0].sram);
            if (rc == kTouchOk) {
                rc = ntWrite3(c, kIlmLength, im.part[0].size);
            }
            if (rc == kTouchOk) {
                rc = ntWrite4(c, kIlmGolden, im.part[0].crc);
            }
            if (rc == kTouchOk) {
                rc = ntWrite3(c, kDlmDes, im.part[1].sram);
            }
            if (rc == kTouchOk) {
                rc = ntWrite3(c, kDlmLength, im.part[1].size);
            }
            if (rc == kTouchOk) {
                rc = ntWrite4(c, kDlmGolden, im.part[1].crc);
            }
            if (rc == kTouchOk && im.cascade2nd) {
                c.stage = 3u;
                rc = ntWriteByte(c, kTxAutoCopyEn, 0x56u);
            }
            if (rc == kTouchOk) {
                c.stage = 4u;
                for (UINT32 i = 0; i < im.count && rc == kTouchOk; ++i) {
                    const TouchPartition &p = im.part[i];
                    if (p.size == 0u) {
                        continue;
                    }
                    /* size + 1 bytes, as the vendor flow writes them; a byte beyond
                     * the image goes out as 0. */
                    const UINT32 total = p.size + 1u;
                    for (UINT32 done = 0; done < total && rc == kTouchOk;) {
                        UINT32 n = total - done;
                        if (n > c.txBytes - 1u) {
                            n = c.txBytes - 1u;
                        }
                        if (n > c.bus.maxWrite) {
                            n = c.bus.maxWrite;
                        }
                        rc = ntSetPage(c, p.sram + done);
                        if (rc != kTouchOk) {
                            break;
                        }
                        c.tx[0] = (UINT8)(0x80u | ((p.sram + done) & 0x7Fu));
                        for (UINT32 k = 0; k < n; ++k) {
                            const UINT64 at = (UINT64)p.bin + (UINT64)done + (UINT64)k;
                            c.tx[1u + k] = (at < (UINT64)fwBytes) ? fw[at] : 0u;
                        }
                        rc = ntRaw(c, n + 1u, FALSE);
                        if (rc == kTouchOk) {
                            done += n;
                            c.written += n;
                        }
                    }
                }
            }
            if (rc == kTouchOk && im.cascade2nd) {
                c.stage = 5u;
                rc = kTouchErrTimeout;
                for (c.polls = 1u; c.polls <= 200u; ++c.polls) {
                    const INT32 r = ntRead(c, kTxAutoCopyEn, &c.autoCopy, 1u);
                    if (r != kTouchOk) {
                        rc = r;
                        break;
                    }
                    if (c.autoCopy == 0u) {
                        rc = kTouchOk;
                        break;
                    }
                    ntSleepMs(c, 1u);
                }
            }
            if (rc == kTouchOk) {
                c.stage = 6u;
                const UINT8 zero[6] = { 0u, 0u, 0u, 0u, 0u, 0u };
                const UINT8 crcOn[2] = { 0xAEu, 0x00u };
                rc = ntWrite(c, c.eventBuf + kEvResetComplete, zero, 6u);
                if (rc == kTouchOk) {
                    rc = ntWrite(c, c.eventBuf + kEvHostCmd, crcOn, 2u);
                }
            }
            if (rc == kTouchOk) {
                c.stage = 7u;
                rc = ntWriteByte(c, kBootRdy, 1u);
            }
            if (rc == kTouchOk) {
                ntSleepMs(c, 5u);
                c.stage = 8u;
                rc = kTouchErrTimeout;
                for (c.polls = 1u; c.polls <= 11u; ++c.polls) {
                    const INT32 r = ntResetState(c, &c.resetState);
                    if (r != kTouchOk) {
                        rc = r;
                        break;
                    }
                    if (c.resetState >= kResetStateInit && c.resetState <= kResetStateMax) {
                        rc = kTouchOk;
                        break;
                    }
                    ntSleepMs(c, 10u);
                }
            }
        }
        if (rc == kTouchOk) {
            c.stageRc = kTouchOk;
            return kTouchOk;
        }
        c.stageRc = rc;
    }
    c.attempt = 3u;
    return (rc != kTouchOk) ? rc : kTouchErrTimeout;
}

/* A host command {0xbf, cmd, 0, value LE16} at event + 0x50; kTouchOk when the firmware
 * has cleared its first byte (5 tries, 20 ms). */
inline INT32 ntHostCommand(Nt36532Chip &c, UINT8 cmd, UINT16 value)
{
    ntSleepMs(c, 35u);
    for (UINT32 t = 0; t < 5u; ++t) {
        const UINT8 b[5] = { 0xBFu, cmd, 0x00u, (UINT8)value, (UINT8)(value >> 8) };
        INT32 r = ntWrite(c, c.eventBuf + kEvHostCmd, b, 5u);
        if (r != kTouchOk) {
            return r;
        }
        ntSleepMs(c, 20u);
        UINT8 st = 0xFFu;
        r = ntRead(c, c.eventBuf + kEvHostCmd, &st, 1u);
        if (r != kTouchOk) {
            return r;
        }
        if (st == 0u) {
            return kTouchOk;
        }
    }
    return kTouchErrTimeout;
}

/* After the download: payload length, firmware info, calibration wait (reset state
 * 0xa3), then stylus scanning off, idle baseline update and operating mode.  The order
 * and values are the stock driver's / piano Ubuntu's. */
inline INT32 ntStart(Nt36532Chip &c, BOOL baseline, UINT32 mode, BOOL stylusOff)
{
    UINT8 b[40];
    fillBytes(b, 0u, (UINT32)sizeof(b));
    c.payload = kTouchDefaultPayload;
    c.payloadReported = 0u;
    if (c.pollInfo != 0u) {
        INT32 r = ntRead(c, c.pollInfo, b, 40u);
        if (r != kTouchOk) {
            return r;
        }
        c.payloadReported = (UINT32)b[2] | ((UINT32)b[3] << 8);
        if (c.payloadReported >= 64u && c.payloadReported <= kTouchMaxPayload) {
            c.payload = c.payloadReported;
        }
    }
    INT32 r = ntRead(c, c.eventBuf + kEvFwInfo, b, 38u);
    if (r != kTouchOk) {
        return r;
    }
    c.fwVersion = b[0];
    c.fwInfoValid = ((UINT8)(b[0] + b[1]) == 0xFFu) ? TRUE : FALSE;
    c.xNum = b[2];
    c.yNum = b[3];
    c.calibrated = 0u;
    for (c.polls = 1u; c.polls <= 50u; ++c.polls) {
        r = ntResetState(c, &c.resetState);
        if (r != kTouchOk) {
            return r;
        }
        if (c.resetState >= kResetStateCalibrated && c.resetState <= kResetStateMax) {
            c.calibrated = 1u;
            break;
        }
        ntSleepMs(c, 10u);
    }
    c.stylusRc = 1;
    c.baselineRc = 1;
    c.modeRc = 1;
    if (stylusOff) {
        c.stylusRc = ntHostCommand(c, kCmdStylus, 0u);
        if (c.stylusRc == kTouchErrBus) {
            return kTouchErrBus;
        }
    }
    if (baseline) {
        c.baselineRc = ntHostCommand(c, kCmdIdleBaseline, kIdleBaselineUpdate);
        if (c.baselineRc == kTouchErrBus) {
            return kTouchErrBus;
        }
    }
    if (mode <= 0xFFFFu) {
        c.modeRc = ntHostCommand(c, kCmdOpMode, (UINT16)mode);
        if (c.modeRc == kTouchErrBus) {
            return kTouchErrBus;
        }
    }
    return kTouchOk;
}

/* After suspend / display back on: whether the controller still runs the image start()
 * saw, by reads only. */
inline INT32 ntProbeState(Nt36532Chip &c, BOOL *kept)
{
    *kept = FALSE;
    UINT8 b[4] = { 0u, 0u, 0u, 0u };
    INT32 r = ntRead(c, c.eventBuf + kEvFwInfo, b, 4u);
    if (r != kTouchOk) {
        return r;
    }
    r = ntResetState(c, &c.probeReset);
    if (r != kTouchOk) {
        return r;
    }
    c.probeVersion = b[0];
    c.probeComplement = b[1];
    *kept = (c.fwInfoValid && (UINT8)(b[0] + b[1]) == 0xFFu && b[0] == c.fwVersion &&
             b[2] == c.xNum && b[3] == c.yNum &&
             c.probeReset >= kResetStateInit && c.probeReset <= kResetStateMax)
                ? TRUE
                : FALSE;
    return kTouchOk;
}

inline UINT32 ntFrameBytes(const Nt36532Chip &c)
{
    return kTouchTransportBytes + c.payload;
}

/* frame[0] = 0, frame[1..] = the event buffer from its first byte (the vendor driver's
 * layout, which the packet offsets are on). */
inline INT32 ntReadFrame(Nt36532Chip &c, UINT8 *frame)
{
    frame[0] = 0u;
    return ntRead(c, c.eventBuf, frame + 1, ntFrameBytes(c) - 1u);
}

/* --------------------------------------------------------------------------------------------
 * THP packet layer
 * -------------------------------------------------------------------------------------------- */

enum class TouchFrameKind : UINT8 {
    data = 0,
    handshake = 1,
    watchdog = 2,
};

/* A 257-byte transport block: byte 0 is the zero prefix, bytes 1..256 the transport
 * block.  All 0x77 = handshake, all 0xfd/0xfe = watchdog, anything else = data. */
inline TouchFrameKind ntFrameKind(const UINT8 *frame)
{
    BOOL hand = TRUE;
    BOOL wdt = TRUE;
    for (UINT32 i = 1u; i < 7u; ++i) {
        if (frame[i] != 0x77u) {
            hand = FALSE;
        }
        if (frame[i] != 0xFDu && frame[i] != 0xFEu) {
            wdt = FALSE;
        }
    }
    if (hand) {
        return TouchFrameKind::handshake;
    }
    if (wdt) {
        return TouchFrameKind::watchdog;
    }
    return TouchFrameKind::data;
}

/* 1 the checksum matches, 0 it does not, -1 the length fields are inconsistent. */
inline INT32 ntPacketChecksum(const UINT8 *p, UINT32 len)
{
    if (p == 0 || len < 20u) {
        return -1;
    }
    const UINT16 sum16 = le16(p + 4u);
    const UINT16 inv16 = le16(p + 12u);
    const UINT32 words = le32(p + 8u);
    const UINT32 invWords = le32(p + 16u);
    if (inv16 != (UINT16)(~sum16) || invWords != (UINT32)(~words)) {
        return -1;
    }
    if (words == 0u || words > (len - 20u) / 4u) {
        return -1;
    }
    UINT32 s = 0u;
    for (UINT32 i = 0; i < words * 2u; ++i) {
        s += (UINT32)le16(p + 20u + i * 2u);
    }
    return ((UINT16)(~s + 1u) == sum16) ? 1 : 0;
}

struct TouchPacketFields {
    UINT8 marker;
    UINT8 scanMode;
    UINT8 cols;
    UINT8 rows;
    UINT8 type;
    UINT16 counter;
    UINT16 frameNo;
};

inline TouchPacketFields ntPacketFields(const UINT8 *p)
{
    TouchPacketFields f;
    f.marker = p[0];
    f.scanMode = p[24];
    f.cols = p[48];
    f.rows = p[49];
    f.type = p[56];
    f.counter = le16(p + 2u);
    f.frameNo = le16(p + 28u);
    return f;
}

} /* namespace piano_touch */

#endif /* PIANO_TOUCH_NT36532_PROTOCOL_H */
