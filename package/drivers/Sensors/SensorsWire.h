/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* SensorsWire.h — freestanding, integer-only wire codecs for the ADSP SSC sensor hub.
 *
 * Three layers, all bounded and allocation-free:
 *   1. Protobuf (proto2) wire format: varint, fixed32/fixed64, length-delimited and
 *      packed/unpacked repeated values. Groups (wire types 3/4) are refused.
 *   2. QMI Service 400 (0x190, SSC/QSH "sns_client") framing: request 0x20,
 *      response 0x20, report 0x21 and jumbo report 0x22, plus the SNS request
 *      (SUID lookup 512, attribute 1, stream config 513 / on-change 514, disable 10)
 *      and event (SUID 768, sensor 1025, error 130, attributes 128) messages.
 *   3. FastRPC reverse-file listener (apps_std): read-only open/read/stat/seek/close
 *      and friends against a bounded runtime pack buffer. Write methods and write
 *      open modes are refused fail-closed; ".." path traversal is rejected.
 */
#pragma once
#ifndef SENSORS_WIRE_H
#define SENSORS_WIRE_H

#include "types.h"
#include "SensorsHardware.h"

#ifdef __cplusplus
extern "C" {
#endif

/* =====================================================================================
 * 1. Protobuf wire codec
 * ===================================================================================== */
enum {
    SNS_PB_VARINT = 0,
    SNS_PB_FIXED64 = 1,
    SNS_PB_LEN = 2,
    SNS_PB_FIXED32 = 5,
};

typedef struct SnsPbOut {
    UINT8 *buf;
    UINT32 cap;
    UINT32 len;
    BOOL overflow;
} SnsPbOut;

VOID snsPbOutInit(SnsPbOut *out, UINT8 *buf, UINT32 cap);
VOID snsPbVarint(SnsPbOut *out, UINT64 value);
VOID snsPbTag(SnsPbOut *out, UINT32 field, UINT32 wire);
VOID snsPbPutVarint(SnsPbOut *out, UINT32 field, UINT64 value);
VOID snsPbPutInt(SnsPbOut *out, UINT32 field, INT64 value);
VOID snsPbPutFixed32(SnsPbOut *out, UINT32 field, UINT32 value);
VOID snsPbPutFixed64(SnsPbOut *out, UINT32 field, UINT64 value);
VOID snsPbPutBytes(SnsPbOut *out, UINT32 field, const VOID *data, UINT32 length);
VOID snsPbPutString(SnsPbOut *out, UINT32 field, const CHAR8 *text);
/* Nested message: snsPbOpen writes the tag and reserves one length byte; snsPbClose
 * shifts the body and writes the minimal varint length. */
UINT32 snsPbOpen(SnsPbOut *out, UINT32 field);
VOID snsPbClose(SnsPbOut *out, UINT32 mark);
/* Encoded length, or 0 after an overflow. */
UINT32 snsPbDone(const SnsPbOut *out);

typedef struct SnsPbIn {
    const UINT8 *p;
    const UINT8 *end;
    BOOL error;
} SnsPbIn;

VOID snsPbInInit(SnsPbIn *in, const UINT8 *data, UINT32 length);
/* Next field: 1 with number/wire, 0 at the end, -1 on malformed input. */
INT32 snsPbNext(SnsPbIn *in, UINT32 *field, UINT32 *wire);
INT32 snsPbVarintValue(SnsPbIn *in, UINT32 wire, UINT64 *value);
INT32 snsPbFixed32Value(SnsPbIn *in, UINT32 wire, UINT32 *value);
INT32 snsPbFixed64Value(SnsPbIn *in, UINT32 wire, UINT64 *value);
INT32 snsPbBytesValue(SnsPbIn *in, UINT32 wire, const UINT8 **data, UINT32 *length);
INT32 snsPbSkip(SnsPbIn *in, UINT32 wire);
INT32 snsPbFixed32Values(SnsPbIn *in, UINT32 wire, UINT32 *out, UINT32 max,
                         UINT32 *count, UINT32 *more);
INT32 snsPbVarintValues(SnsPbIn *in, UINT32 wire, INT64 *out, UINT32 max,
                        UINT32 *count, UINT32 *more);

/* =====================================================================================
 * 2. QMI Service 400 and SNS messages
 * ===================================================================================== */
#define SNS_QMI_SERVICE        SNS_QRTR_SERVICE /* 0x190 = 400 */
#define SNS_QMI_HEADER         ((UINT32)7u)
#define SNS_QMI_MAX_PAYLOAD    ((UINT32)1000u)
#define SNS_QMI_MAX_JUMBO      ((UINT32)10240u)

enum {
    SNS_QMI_REQUEST = 0x20,
    SNS_QMI_RESPONSE = 0x20,
    SNS_QMI_REPORT = 0x21,
    SNS_QMI_JUMBO_REPORT = 0x22,
};

enum {
    SNS_MSG_ATTR_REQ = 1,
    SNS_MSG_FLUSH_REQ = 2,
    SNS_MSG_DISABLE_REQ = 10,
    SNS_MSG_ATTR_EVENT = 128,
    SNS_MSG_FLUSH_EVENT = 129,
    SNS_MSG_ERROR_EVENT = 130,
    SNS_MSG_SUID_REQ = 512,
    SNS_MSG_SENSOR_CONFIG = 513,
    SNS_MSG_ON_CHANGE_CONFIG = 514,
    SNS_MSG_SUID_EVENT = 768,
    SNS_MSG_SUID_DONE_EVENT = 769,
    SNS_MSG_SENSOR_EVENT = 1025,
};

enum {
    SNS_ATTR_NAME = 0,
    SNS_ATTR_VENDOR = 1,
    SNS_ATTR_TYPE = 2,
    SNS_ATTR_AVAILABLE = 3,
    SNS_ATTR_VERSION = 4,
    SNS_ATTR_API = 5,
    SNS_ATTR_RATES = 6,
    SNS_ATTR_STREAM_TYPE = 16,
    SNS_ATTR_PHYSICAL = 21,
};

enum {
    SNS_DELIVERY_WAKEUP = 0,
    SNS_DELIVERY_NO_WAKEUP = 1,
    SNS_PROC_APSS = 1,
};

typedef struct SnsSuid {
    UINT64 low;
    UINT64 high;
} SnsSuid;

extern const SnsSuid kSnsSuidLookup; /* SUID sensor itself: 0xabababababababab twice */
BOOL snsSuidEqual(const SnsSuid *a, const SnsSuid *b);

/* ---- QMI framing ---------------------------------------------------------------- */
typedef struct SnsQmi {
    UINT8 type;
    UINT16 transaction;
    UINT16 message;
    const UINT8 *tlvs;
    UINT32 length;
} SnsQmi;

INT32 snsQmiParse(const UINT8 *data, UINT32 length, SnsQmi *m);
const UINT8 *snsQmiTlv(const SnsQmi *m, UINT8 type, UINT32 *size);

typedef struct SnsQmiResponse {
    UINT16 result;
    UINT16 error;
    BOOL hasClient;
    UINT64 clientId;
    BOOL hasStatus;
    UINT32 status;
} SnsQmiResponse;

INT32 snsQmiResponseParse(const SnsQmi *m, SnsQmiResponse *out);
BOOL snsQmiResponseOk(const SnsQmiResponse *r);
INT32 snsQmiReportParse(const SnsQmi *m, BOOL *hasClient, UINT64 *clientId,
                        const UINT8 **message, UINT32 *length);
/* Wraps a sns_client_request_msg into a QMI request (jumbo < 0 omits TLV 0x10). */
UINT32 snsQmiBuildRequest(UINT8 *out, UINT32 cap, UINT16 transaction,
                          const UINT8 *message, UINT32 length, INT32 jumbo);

/* ---- SNS request builders ------------------------------------------------------- */
UINT32 snsBuildSsuidReq(UINT8 *out, UINT32 cap, const CHAR8 *dataType,
                        BOOL registerUpdates, BOOL defaultOnly);
UINT32 snsBuildSensorConfig(UINT8 *out, UINT32 cap, UINT32 rateBits);
UINT32 snsBuildClientRequest(UINT8 *out, UINT32 cap, const SnsSuid *suid,
                             UINT32 msgId, UINT32 delivery, const UINT8 *payload,
                             UINT32 payloadLength, INT64 batchPeriodUs);

/* ---- event stream --------------------------------------------------------------- */
typedef struct SnsEvent {
    UINT32 msgId;
    UINT64 timestamp;
    const UINT8 *payload;
    UINT32 length;
} SnsEvent;

typedef struct SnsEvents {
    SnsSuid suid;
    BOOL hasSuid;
    SnsPbIn cursor;
} SnsEvents;

INT32 snsEventsOpen(SnsEvents *events, const UINT8 *message, UINT32 length);
INT32 snsEventsNext(SnsEvents *events, SnsEvent *event);

#define SNS_MAX_SAMPLE_VALUES ((UINT32)16u)
typedef struct SnsSensorSample {
    UINT32 data[SNS_MAX_SAMPLE_VALUES]; /* IEEE-754 float bit patterns */
    UINT32 count;
    UINT32 more;
    INT64 status;                       /* -1 when absent */
} SnsSensorSample;

INT32 snsParseSensorEvent(const UINT8 *payload, UINT32 length, SnsSensorSample *out);

#define SNS_MAX_SUIDS      ((UINT32)8u)
#define SNS_TYPE_MAX       ((UINT32)32u)
typedef struct SnsSuidEvent {
    CHAR8 dataType[SNS_TYPE_MAX];
    SnsSuid suid[SNS_MAX_SUIDS];
    UINT32 count;
    UINT32 more;
} SnsSuidEvent;

INT32 snsParseSuidEvent(const UINT8 *payload, UINT32 length, SnsSuidEvent *out);
INT32 snsParseErrorEvent(const UINT8 *payload, UINT32 length, INT64 *error);

typedef struct SnsAttrSummary {
    UINT32 seen;         /* attributes parsed */
    CHAR8 name[SNS_TYPE_MAX];
    INT32 available;     /* -1 when absent */
    INT32 streamType;    /* -1 when absent */
    INT32 version;       /* -1 when absent */
    INT32 physical;      /* -1 when absent */
} SnsAttrSummary;

VOID snsAttrSummaryInit(SnsAttrSummary *out);
INT32 snsParseAttrEvent(const UINT8 *payload, UINT32 length, SnsAttrSummary *out);

/* =====================================================================================
 * 3. Read-only runtime pack and FastRPC apps_std listener
 * ===================================================================================== */
typedef struct SnsPackEntry {
    UINT64 offset;   /* absolute offset in the pack */
    UINT64 size;
    UINT32 nameOffset;
    UINT32 flags;
} SnsPackEntry;

typedef struct SnsPack {
    const UINT8 *bytes;
    UINT32 size;
    UINT32 entries;
    UINT32 namesArea;
    UINT32 entriesAt;
    UINT32 namesAt;
    UINT32 dataAt;
} SnsPack;

/* Validates the whole header/table/names (magic, total size, checksum, sorted unique
 * canonical names, in-bounds file ranges). 0 ok, -1 invalid. */
INT32 snsPackOpen(SnsPack *pack, const UINT8 *bytes, UINT32 size);
INT32 snsPackEntryAt(const SnsPack *pack, UINT32 index, SnsPackEntry *entry,
                     const CHAR8 **name);
INT32 snsPackFind(const SnsPack *pack, const CHAR8 *canonicalPath,
                  SnsPackEntry *entry, UINT32 *index, const CHAR8 **name);
/* Canonicalizes an absolute DSP path: rejects relative paths, any ".." segment and
 * embedded NUL; removes "." and duplicate/trailing slashes. Returns 0, or -1. */
INT32 snsPackCanonicalPath(const CHAR8 *input, UINT32 length, CHAR8 *out, UINT32 cap);
/* Reads a bounded range of one pack file into `out` (0 ok, -1 refused). */
INT32 snsPackRead(const SnsPack *pack, const SnsPackEntry *entry, UINT64 position,
                  UINT8 *out, UINT32 length, UINT32 *got);

/* ---- FastRPC apps_std call blob ------------------------------------------------- */
#define SNS_RPC_MAX_BUFFERS ((UINT32)8u)
#define SNS_RPC_MAX_FILES   ((UINT32)16u)

enum {
    SNS_RPC_OK = 0,
    SNS_RPC_EFAILED = 1,
    SNS_RPC_ENOMEMORY = 2,
    SNS_RPC_EBADPARM = 14,
    SNS_RPC_EUNSUPPORTED = 20,
    SNS_RPC_EBADSIZE = 0x4d,
};

enum {
    SNS_STD_FOPEN = 0,
    SNS_STD_FFLUSH = 2,
    SNS_STD_FCLOSE = 3,
    SNS_STD_FREAD = 4,
    SNS_STD_FWRITE = 5,
    SNS_STD_FTELL = 8,
    SNS_STD_FSEEK = 9,
    SNS_STD_FLEN = 10,
    SNS_STD_REWIND = 11,
    SNS_STD_FEOF = 12,
    SNS_STD_FERROR = 13,
    SNS_STD_CLEARERR = 14,
    SNS_STD_PRINT_STRING = 15,
    SNS_STD_SETENV = 17,
    SNS_STD_UNSETENV = 18,
    SNS_STD_FILEEXISTS = 22,
    SNS_STD_FSYNC = 23,
    SNS_STD_FREMOVE = 24,
    SNS_STD_MKDIR = 29,
    SNS_STD_RMDIR = 30,
    SNS_STD_STAT = 31,
    SNS_STD_FTRUNC = 32,
    SNS_STD_FRENAME = 33,
};

typedef struct SnsRpcCall {
    UINT32 method;
    UINT32 inCount;
    UINT32 outCount;
    const UINT8 *inData[SNS_RPC_MAX_BUFFERS];
    UINT32 inLength[SNS_RPC_MAX_BUFFERS];
    UINT8 *outData[SNS_RPC_MAX_BUFFERS];
    UINT32 outCapacity[SNS_RPC_MAX_BUFFERS];
    UINT32 outLength[SNS_RPC_MAX_BUFFERS];
    INT32 result;
} SnsRpcCall;

/* Unpacks a FastRPC local-call input blob (sc = method<<24 | inCount<<16 |
 * outCount<<8) and lays out the out buffers in outBlob. Returns an SNS_RPC_* status. */
INT32 snsRpcUnpack(const UINT8 *blob, UINT32 length, UINT32 sc, UINT8 *outBlob,
                   UINT32 outCapacity, SnsRpcCall *call);
/* Packs the answer blob: each out buffer as u32 length + aligned bytes; empty answer
 * when call->result != 0. */
UINT32 snsRpcPackAnswer(const SnsRpcCall *call, UINT8 *out, UINT32 capacity);

typedef struct SnsRpc {
    const SnsPack *pack;
    BOOL fileUsed[SNS_RPC_MAX_FILES];
    UINT32 fileEntry[SNS_RPC_MAX_FILES];
    UINT64 filePosition[SNS_RPC_MAX_FILES];
    UINT32 calls;
    UINT32 opens;
    UINT32 reads;
    UINT32 bytes;
    UINT32 missing;
    UINT32 refused;
} SnsRpc;

VOID snsRpcInit(SnsRpc *rpc, const SnsPack *pack);
/* Serves one already-unpacked apps_std call. Sets call->result / outLength and returns
 * the same SNS_RPC_* status. Every mutation method is refused fail-closed. */
INT32 snsRpcServe(SnsRpc *rpc, SnsRpcCall *call);

#ifdef __cplusplus
}
#endif
#endif /* SENSORS_WIRE_H */
