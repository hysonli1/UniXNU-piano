/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* BtProtocol.h — freestanding HCI H4 framing and Qualcomm (QCA) controller set-up protocol.
 *
 * Pure C++20, zero IOKit, zero heap, zero static constructors, zero logging of any
 * Bluetooth device address. The module implements:
 *   - H4 command/ACL encoders and an incremental bounded decoder (IBS bytes 0xFC/0xFD/0xFE
 *     are reported as their own packet type at packet boundaries; invalid bytes resync;
 *     a frame larger than kH4MaxFrame is skipped whole and counted);
 *   - command-complete / command-status views and the QCA vendor reply parsers;
 *   - QCA vendor command builders, baud code table, the WCN7860 peripheral baud frame,
 *     firmware file naming (gngbtfw<rom>.mbn, gngbtnv<rom>.b<board> / .bin) and the
 *     download plan (ELF patch = mode 3, TLV patch = header mode, NVM = mode 0);
 *   - the NVM tag patcher (tags 17 HCI transport / baud, 27 sleep enables, 2 default address);
 *   - the BD_ADDR validator and the stable locally administered fallback derivation;
 *   - the QCA set-up state machine (reset, version, periphal baud, baud upgrade, rampatch,
 *     board id, NVM, logging off, reset, build info, address, reset, local version).
 *
 * The state machine never writes, stores or formats address bytes into the result or any
 * log: it compares them and writes them to the controller; only booleans are reported.
 * Firmware files are provided by an injected reader (runtime image/ files); nothing is
 * bundled with this module.
 */
#pragma once
#ifndef BLUETOOTH_BT_PROTOCOL_H
#define BLUETOOTH_BT_PROTOCOL_H

#include "types.h"
#include "BtHardware.h"

namespace bt {

/* ============================================================================================
 * 1. HCI H4
 * ============================================================================================ */
constexpr UINT32 kH4MaxFrame = 4u + 2064u;  /* header + full-MTU ACL payload */
constexpr UINT32 kHciEventMax = 2u + 255u;  /* event header + 255 parameter bytes */
constexpr UINT32 kH4CommandHeader = 3u;
constexpr UINT32 kH4AclHeader = 4u;
constexpr UINT32 kH4EventHeader = 2u;
constexpr UINT32 kH4MaxCommandFrame = 4u + 255u;

constexpr UINT8 kH4Command = 0x01u;
constexpr UINT8 kH4Acl = 0x02u;
constexpr UINT8 kH4Sco = 0x03u;
constexpr UINT8 kH4Event = 0x04u;
constexpr UINT8 kH4Iso = 0x05u;

/* Qualcomm in-band sleep single bytes (not H4 indicators). */
constexpr UINT8 kIbsWakeAck = 0xFCu;
constexpr UINT8 kIbsWakeInd = 0xFDu;
constexpr UINT8 kIbsSleepInd = 0xFEu;

constexpr UINT8 kHciEvCommandComplete = 0x0Eu;
constexpr UINT8 kHciEvCommandStatus = 0x0Fu;
constexpr UINT8 kHciEvHardwareError = 0x10u;
constexpr UINT8 kHciEvVendor = 0xFFu;

static inline BOOL h4IsIbs(UINT8 value)
{
    return (value == kIbsWakeAck || value == kIbsWakeInd || value == kIbsSleepInd) ? TRUE : FALSE;
}

struct H4Stats {
    UINT64 packets;
    UINT64 ibs;
    UINT64 resyncs;
    UINT64 oversized;
    UINT64 bytes;
};

struct H4Decoder {
    UINT8    buf[kH4MaxFrame];
    UINT8    type;       /* 0 = between packets; else the H4 indicator */
    UINT32   have;       /* bytes stored (or consumed while skipping) */
    UINT32   need;       /* total header + payload bytes of the current frame */
    UINT32   header;     /* header bytes of the current frame */
    BOOL     skip;
    H4Stats  stats;
};

/* Sink: type is the H4 indicator (0x01..0x05) or an IBS byte (with length 0); packet
 * points into the decoder buffer and holds the frame without its indicator byte. */
typedef VOID (*H4Sink)(VOID *ctx, UINT8 type, const UINT8 *packet, UINT32 length);

VOID h4DecoderInit(H4Decoder *decoder);
VOID h4DecoderReset(H4Decoder *decoder);
UINT32 h4DecoderFeed(H4Decoder *decoder, const UINT8 *in, UINT32 length,
                     H4Sink sink, VOID *sinkCtx);
BOOL h4DecoderIdle(const H4Decoder *decoder);

/* Encoders return the frame length, 0 when it does not fit (or a pointer argument is
 * missing with a nonzero length). */
UINT32 h4EncodeCommand(UINT8 *out, UINT32 cap, UINT16 opcode, const UINT8 *params, UINT8 paramLen);
UINT32 h4EncodeAcl(UINT8 *out, UINT32 cap, UINT16 handle, UINT8 flags,
                   const UINT8 *data, UINT16 length);

static inline UINT16 hciLe16(const UINT8 *p)
{
    return (UINT16)((UINT16)p[0] | ((UINT16)p[1] << 8));
}
static inline UINT32 hciLe32(const UINT8 *p)
{
    return (UINT32)p[0] | ((UINT32)p[1] << 8) | ((UINT32)p[2] << 16) | ((UINT32)p[3] << 24);
}

/* Views over an event packet (no H4 indicator, as delivered by H4Decoder). */
struct HciCommandComplete {
    UINT16       opcode;
    UINT8        numCompleted;
    UINT8        status;    /* first return parameter, or 0 when there is none */
    const UINT8 *ret;       /* return parameters (starting with status when retLen > 0) */
    UINT32       retLen;
};

struct HciCommandStatus {
    UINT16 opcode;
    UINT8  status;
};

BOOL hciParseCommandComplete(const UINT8 *event, UINT32 length, HciCommandComplete *out);
BOOL hciParseCommandStatus(const UINT8 *event, UINT32 length, HciCommandStatus *out);

/* ============================================================================================
 * 2. QCA vendor protocol
 * ============================================================================================ */
constexpr UINT16 kOpReset = 0x0C03u;
constexpr UINT16 kOpReadLocalVersion = 0x1001u;
constexpr UINT16 kOpReadBdAddr = 0x1009u;
constexpr UINT16 kOpEdl = 0xFC00u;
constexpr UINT16 kOpPreShutdown = 0xFC08u;
constexpr UINT16 kOpNvmAccess = 0xFC0Bu;
constexpr UINT16 kOpWriteBdAddr = 0xFC14u;
constexpr UINT16 kOpLogging = 0xFC17u;
constexpr UINT16 kOpSetBaud = 0xFC48u;

constexpr UINT8 kEdlVersion = 0x19u;
constexpr UINT8 kEdlTlvSegment = 0x1Eu;
constexpr UINT8 kEdlBuildInfo = 0x20u;
constexpr UINT8 kEdlBoardId = 0x23u;
constexpr UINT8 kEdlPatchConfig = 0x28u;
constexpr UINT8 kLoggingSubOp = 0x14u;
constexpr UINT16 kManufacturerQualcomm = 0x001Du;
constexpr UINT32 kBuildInfoMax = 64u;
constexpr UINT32 kPeriFrameBytes = 7u;

struct BaudCodeEntry {
    UINT32 baud;
    UINT8  code;
};
constexpr BaudCodeEntry kBaudCodes[] = {
    { 115200u, 0x00u }, { 57600u, 0x01u },  { 38400u, 0x02u },  { 19200u, 0x03u },
    { 9600u, 0x04u },   { 230400u, 0x05u }, { 250000u, 0x06u }, { 460800u, 0x07u },
    { 500000u, 0x08u }, { 720000u, 0x09u }, { 921600u, 0x0Au }, { 1000000u, 0x0Bu },
    { 1250000u, 0x0Cu }, { 2000000u, 0x0Du }, { 3000000u, 0x0Eu }, { 4000000u, 0x0Fu },
    { 1600000u, 0x10u }, { 3200000u, 0x11u }, { 3500000u, 0x12u },
};
constexpr UINT32 kBaudCodeCount = 19u;
constexpr UINT8 kBaudCodeMax = 0x11u; /* 3.2 Mbit/s: codes above it are refused */

BOOL qcaBaudCode(UINT32 baud, UINT8 *outCode);
/* Largest supported baud <= requested (never exceeds it); always at least 115200. */
UINT32 qcaSelectBaud(UINT32 requested, UINT8 *outCode);
UINT32 qcaPeriBaudFrame(UINT8 out[kPeriFrameBytes], UINT8 code);

/* Command builders (return the H4 frame length, 0 when it does not fit). */
UINT32 qcaEncodeEdl(UINT8 *out, UINT32 cap, UINT8 subCommand);
UINT32 qcaEncodeSegment(UINT8 *out, UINT32 cap, const UINT8 *data, UINT32 length);
UINT32 qcaEncodeSetBaud(UINT8 *out, UINT32 cap, UINT8 code);
UINT32 qcaEncodeDisableLogging(UINT8 *out, UINT32 cap);
UINT32 qcaEncodeWriteBdAddr(UINT8 *out, UINT32 cap, const UINT8 address[6]);
UINT32 qcaEncodePlain(UINT8 *out, UINT32 cap, UINT16 opcode);

struct QcaVersion {
    UINT32 product;
    UINT32 soc;
    UINT32 controller;  /* (soc << 16) | rom */
    UINT16 patch;
    UINT16 rom;
    UINT8  romCode;     /* file-name code, 0x20 for ROM 0x0200 */
};

struct LocalVersion {
    UINT8  hci;
    UINT8  lmp;
    UINT16 hciRevision;
    UINT16 manufacturer;
    UINT16 lmpSubversion;
};

BOOL qcaEdlReply(const HciCommandComplete *cc, UINT8 subCommand);
BOOL qcaParseVersion(const UINT8 *event, UINT32 length, QcaVersion *out);
BOOL qcaParseBoardId(const UINT8 *event, UINT32 length, UINT16 *outBoardId);
BOOL qcaParseBuildInfo(const UINT8 *event, UINT32 length, CHAR8 *out, UINT32 cap);
BOOL qcaSegmentAck(const UINT8 *event, UINT32 length);
BOOL qcaParseLocalVersion(const UINT8 *event, UINT32 length, LocalVersion *out);

/* File names and paths. Board id 0 / 0xffff select the generic .bin file. */
BOOL qcaRampatchName(CHAR8 *out, UINT32 cap, UINT8 rom);
BOOL qcaNvmName(CHAR8 *out, UINT32 cap, UINT8 rom, UINT16 boardId);
BOOL qcaFirmwarePath(CHAR8 *out, UINT32 cap, const CHAR8 *fileName);

/* Download plan. */
enum FirmwareKind : UINT8 {
    kFirmwareUnknown = 0,
    kFirmwareElf = 1,
    kFirmwareTlvPatch = 2,
    kFirmwareTlvNvm = 3,
};

struct DownloadPlan {
    BOOL        ok;
    FirmwareKind kind;
    UINT32      bytes;
    UINT32      segments;
    UINT8       mode;   /* 0 every segment acked; 1 no vendor event; 2 no CC; 3 neither */
};

BOOL qcaPlanDownload(const UINT8 *head, UINT32 headBytes, UINT32 fileBytes, BOOL nvm,
                     DownloadPlan *out);
BOOL qcaSegmentWaits(const DownloadPlan *plan, UINT32 index, UINT32 bytes);

/* NVM tag patch (in place). ibs/deepSleep: 1 set, 0 clear, -1 keep. */
constexpr UINT16 kTagBdAddr = 2u;
constexpr UINT16 kTagHci = 17u;
constexpr UINT16 kTagDeepSleep = 27u;

struct NvmInfo {
    BOOL    ok;
    const CHAR8 *why;
    UINT32  tags;
    BOOL    hasBdAddr;
    BOOL    hasHci;
    BOOL    hasSleep;
    UINT8   hciBefore;
    UINT8   hciAfter;
    UINT8   baudBefore;
    UINT8   baudAfter;
    UINT8   sleepBefore;
    UINT8   sleepAfter;
    UINT32  addressOffset; /* offset of the six default-address bytes, never their value */
};

BOOL qcaPatchNvm(UINT8 *file, UINT32 bytes, UINT8 baudCode, INT32 ibs, INT32 deepSleep,
                 NvmInfo *out);

/* ============================================================================================
 * 3. BD_ADDR: validation and stable locally administered fallback (never logged)
 * ============================================================================================ */
/* Address bytes are kept in HCI order (LSO first, as Read BD_ADDR returns them). A valid
 * public/random address is unicast (bit 0 of byte 0 clear), not all-zero and not all-ones. */
BOOL addressValid(const UINT8 address[6]);
/* FNV-1a (64-bit) over the fixed domain "unixnu-bluetooth" then `seed`; the first six
 * hash bytes become the address. Byte 0 bit 0 is cleared (unicast) and bit 1 set (locally
 * administered). Needs a nonzero seed of at least 8 bytes. */
BOOL addressDeriveLocal(const UINT8 *seed, UINT32 seedLen, UINT8 out[6]);

/* ============================================================================================
 * 4. QCA controller set-up state machine
 * ============================================================================================ */
typedef struct QcaIo {
    VOID *ctx;
    /* 0 on success, negative on transport failure. */
    INT32 (*send)(VOID *ctx, const UINT8 *bytes, UINT32 length);
    INT32 (*drain)(VOID *ctx, UINT32 timeoutMs);
    /* >0 event length (HCI event packet without indicator), 0 timeout, <0 transport error. */
    INT32 (*pollEvent)(VOID *ctx, UINT8 *event, UINT32 cap, UINT32 timeoutMs);
    INT32 (*setBaud)(VOID *ctx, UINT32 baud, BOOL flowOn);
    VOID  (*sleepMs)(VOID *ctx, UINT32 ms);
    BOOL  (*fwSize)(VOID *ctx, const CHAR8 *path, UINT32 *outBytes);
    BOOL  (*fwRead)(VOID *ctx, const CHAR8 *path, UINT32 offset, UINT8 *dst, UINT32 length);
    VOID  (*step)(VOID *ctx, UINT32 step, const CHAR8 *name);
} QcaIo;

enum QcaOptionFlags : UINT32 {
    kQcaOptPeri           = 1u << 0, /* send the WCN7860 peripheral baud frame */
    kQcaOptResetFirst     = 1u << 1, /* HCI_Reset at 115200 before the version (not fatal) */
    kQcaOptVerifyBaud     = 1u << 2, /* read the version again at the new speed */
    kQcaOptRequireFirmware = 1u << 3, /* missing reader/file fails the set-up */
    kQcaOptPrivateAddress = 1u << 4, /* privateAddress holds a candidate unit address */
};

typedef struct QcaOptions {
    UINT32 operBaud;          /* selected operating baud (must be a table baud or 115200) */
    UINT32 flags;
    UINT8  ibs;               /* 0 clear, 1 set the NVM HCI transport IBS bit */
    UINT8  deepSleep;         /* 0 clear, 1 set the NVM sleep tag */
    UINT8  privateAddress[6]; /* HCI order; only used with kQcaOptPrivateAddress */
    UINT8  seed[16];          /* fallback derivation seed; driver fills with >= 8 bytes */
    UINT32 seedLen;
    UINT16 fallbackBoardId;   /* used when the board id is unread / 0 / 0xffff */
    UINT32 commandTimeoutMs;
    UINT32 finalSegmentTimeoutMs;
    UINT8 *nvmBuffer;         /* caller-lends NVM buffer (kFirmwareMaxBytes) */
    UINT32 nvmBufferBytes;
} QcaOptions;

enum QcaSetupStep : UINT32 {
    kStepReset0 = 400u,
    kStepVersion = 401u,
    kStepPeriBaud = 402u,
    kStepBaud = 403u,
    kStepRampatch = 404u,
    kStepBoardId = 405u,
    kStepNvm = 406u,
    kStepLogging = 407u,
    kStepReset = 408u,
    kStepBuildInfo = 409u,
    kStepAddress = 410u,
    kStepReset2 = 411u,
    kStepLocalVersion = 412u,
    kStepDone = 413u,
};

enum QcaSetupError : INT32 {
    kQcaOk = 0,
    kQcaErrArg = -2,
    kQcaErrTransport = -3,
    kQcaErrTimeout = -4,
    kQcaErrBadReply = -5,
    kQcaErrStatus = -6,
    kQcaErrHardware = -7,
    kQcaErrNoFile = -8,
    kQcaErrBadFile = -9,
    kQcaErrBaud = -10,
};

struct QcaResult {
    INT32  step;             /* step in progress / where it failed */
    INT32  error;
    QcaVersion version;
    QcaVersion versionAtSpeed;
    UINT32 baud;
    UINT16 boardId;
    UINT16 fallbackBoardId;
    BOOL   boardIdRead;
    BOOL   boardIdOverride;
    BOOL   nvmFallback;
    CHAR8  rampatch[24];
    CHAR8  nvm[24];
    CHAR8  build[kBuildInfoMax];
    UINT32 rampatchBytes;
    UINT32 nvmBytes;
    UINT32 rampatchSegments;
    UINT32 nvmSegments;
    UINT32 acks;
    UINT32 unmatched;
    NvmInfo nvmInfo;
    LocalVersion local;
    BOOL   addressRead;
    BOOL   addressKept;
    BOOL   addressWritten;
    BOOL   addressVerified;
    BOOL   addressRewritten;
    BOOL   addressDerived;
    UINT8  addressKind;      /* 0 none, 1 controller default, 2 private, 3 derived local */
    INT32  reset0;
    UINT8  reset0Status;
    UINT16 lastOpcode;
    UINT8  lastStatus;
    UINT8  hardwareError;
    UINT32 commandsSent;
    UINT32 eventsSeen;
};

struct QcaState {
    UINT32     step;
    QcaOptions options;
    QcaResult  result;
    UINT8      target[6];    /* address to enforce; never copied to the result */
    UINT8      fallback[6];
    BOOL       haveTarget;
    BOOL       haveFallback;
    BOOL       done;
};

const CHAR8 *qcaErrorName(INT32 error);

VOID qcaOptionsInit(QcaOptions *options);
VOID qcaSetupInit(QcaState *state, const QcaOptions *options);
/* Performs the next set-up step. Returns 0 while more steps remain, 1 when complete and
 * a negative QcaSetupError otherwise. Results are recorded in state->result. */
INT32 qcaSetupStep(QcaState *state, const QcaIo *io);

} /* namespace bt */

#endif /* BLUETOOTH_BT_PROTOCOL_H */
