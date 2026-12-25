/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Observation record, strict codec, authenticated framing and the node's store-and-forward ring.
 * Portable C11: no heap, no ESP-IDF headers, no global mutable state (every function is re-entrant).
 *
 * Only cell broadcast values and node health go into a record. No field about a phone or subscriber
 * may ever be added.
 *
 * Wire format, version 1. All integers little-endian, two's complement for signed; bit 0 is the least
 * significant bit. A frame is  header (28 bytes) | payload (payload_len bytes) | tag (16 bytes).
 * tag = the first 16 bytes of HMAC-SHA-256(node key, header || payload).
 * The byte layout of each payload is given above its struct as  offset:size name.
 * Reserved bytes are written as zero and rejected when not zero.
 * docs/ARCHITECTURE.md, "Golden vectors", holds reference frames produced independently of this code.
 *
 * Header:  0:2 magic=0x5343 (bytes 'C','S')  2:1 version=1  3:1 type  4:4 node_id (not 0)
 *          8:4 boot_id  12:4 seq  16:8 uptime_ms  24:2 payload_len  26:2 reserved
 * boot_id is at least 1 and seq starts at 0 in each boot, except in an ACK frame, whose header carries
 * boot_id = 0, seq = 0 and uptime_ms = 0. seq does not wrap within one boot. */
#ifndef CELL_RECORD_H
#define CELL_RECORD_H

#include "cs_status.h"

#define CS_MAGIC 0x5343u
#define CS_VERSION 1u
#define CS_HEADER_LEN 28u
#define CS_TAG_LEN 16u
#define CS_KEY_LEN 32u
#define CS_SHA256_LEN 32u

#define CS_OBS_LEN 80u
#define CS_COVERAGE_FIXED_LEN 32u   /* plus 8 bytes per range */
#define CS_HEARTBEAT_LEN 52u
#define CS_EVENT_FIXED_LEN 36u      /* plus 12 bytes per reason */
#define CS_ACK_LEN 8u
#define CS_PAYLOAD_MAX 160u
#define CS_FRAME_MAX (CS_HEADER_LEN + CS_PAYLOAD_MAX + CS_TAG_LEN) /* 204 */

/* A serial line: "CSF " + 2 * frame bytes (lower-case hex) + "\n" + NUL. */
#define CS_LINE_MAX (4u + 2u * CS_FRAME_MAX + 2u)

typedef enum {
    CS_REC_OBSERVATION = 1,
    CS_REC_COVERAGE = 2,
    CS_REC_HEARTBEAT = 3,
    CS_REC_EVENT = 4,
    CS_REC_ACK = 5
} cs_rec_type_t;

#define CS_RAT_LTE 1u
#define CS_RAT_NR 2u

/* Same numbering as the scanner's enum cs_layout. NR records use 0. */
#define CS_LAYOUT_FDD 0u
#define CS_LAYOUT_FDD_EXT 1u
#define CS_LAYOUT_TDD 2u
#define CS_LAYOUT_TDD_EXT 3u

#define CS_FREQ_MAX_KHZ 6000000u
#define CS_XTAL_LIMIT_PPB 50000     /* |xtal_ppb| <= this */
#define CS_PCI_MAX_LTE 503u
#define CS_PCI_MAX_NR 1007u
#define CS_CELL_ID_MAX 0x0FFFFFFFu  /* LTE cell identity is 28 bits */

typedef struct {
    uint16_t mcc;        /* 0..999 */
    uint16_t mnc;        /* 0..999; below 100 when mnc_digits is 2 */
    uint8_t mnc_digits;  /* 2 or 3; 0 in an unused entry */
} cs_plmn_t;             /* wire, 6 bytes: 0:2 mcc 2:2 mnc 4:1 mnc_digits 5:1 reserved */

#define CS_PLMN_MAX 6u

#define CS_OBS_HAS_MIB 0x0001u
#define CS_OBS_HAS_SIB1 0x0002u     /* LTE only; requires HAS_MIB */
#define CS_OBS_PRECISE 0x0004u      /* xtal_ppb from the reference signals (scanner xtal_ok); LTE with MIB */
#define CS_OBS_BARRED 0x0008u       /* requires SIB1 (LTE) or MIB (NR) */
#define CS_OBS_WEAK 0x0010u         /* weak synchronisation signal */
#define CS_OBS_SIB1_NO_MEM 0x0020u  /* LTE: 15/20 MHz SIB1 decoder had no memory */
#define CS_OBS_FLAGS_ALL 0x003Fu

/* 0:4 scan_id 4:4 freq_khz 8:2 pci 10:1 rat 11:1 layout 12:2 flags 14:1 nprb 15:1 ports 16:1 rx_gain
 * 17:1 sib_band 18:2 signal_cdb 20:2 snr_cdb 22:2 reserved 24:4 cfo_hz 28:4 xtal_ppb 32:2 tac
 * 34:1 nplmn 35:1 nr_scs_khz 36:4 cell_id 40:1 nr_kssb 41:1 nr_coreset0 42:1 nr_ss0 43:1 nr_ssb
 * 44:36 plmn[6]
 *
 * Strict rules (encoder and decoder both enforce them, CS_ERR_VALUE):
 *  - rat is LTE or NR; 1 <= freq_khz <= CS_FREQ_MAX_KHZ; pci within the rat's maximum; flags within
 *    CS_OBS_FLAGS_ALL; sib_band <= 63; |xtal_ppb| <= CS_XTAL_LIMIT_PPB.
 *  - LTE: layout 0..3; nr_* all zero. Without HAS_MIB: nprb, ports, xtal_ppb zero and no PRECISE,
 *    HAS_SIB1 or BARRED. With HAS_MIB: nprb in {6,15,25,50,75,100}, ports in {1,2,4}.
 *  - SIB1 fields: with HAS_SIB1, nplmn 1..6, cell_id <= CS_CELL_ID_MAX, plmn entries below nplmn valid
 *    and the rest zero. Without it: sib_band, tac, nplmn, cell_id, all plmn entries and BARRED (LTE) zero.
 *  - NR: layout, nprb, ports, xtal_ppb, sib_band, tac, nplmn, cell_id, plmn zero; no HAS_SIB1, PRECISE
 *    or SIB1_NO_MEM. With HAS_MIB: nr_scs_khz 15 or 30, nr_kssb <= 31, nr_coreset0 <= 15, nr_ss0 <= 15,
 *    nr_ssb <= 63. Without it: nr_* zero and no BARRED. */
typedef struct {
    uint32_t scan_id;    /* matches the coverage record that follows these observations */
    uint32_t freq_khz;   /* LTE: raster point; NR: SSB frequency */
    uint16_t pci;
    uint8_t rat;
    uint8_t layout;
    uint16_t flags;      /* CS_OBS_* */
    uint8_t nprb;        /* LTE bandwidth in resource blocks from the MIB */
    uint8_t ports;       /* LTE antenna ports from the MIB */
    uint8_t rx_gain;     /* receiver gain table index in force */
    uint8_t sib_band;    /* band indicator from SIB1 when below 64, else 0; not part of cell identity */
    int16_t signal_cdb;  /* relative level in 0.01 dB; not dBm, not comparable between nodes */
    int16_t snr_cdb;     /* 0.01 dB */
    int32_t cfo_hz;      /* carrier offset from freq_khz as measured, Hz at RF */
    int32_t xtal_ppb;    /* crystal correction that would null this cell (scanner struct cell ppb) */
    uint16_t tac;
    uint32_t cell_id;
    uint8_t nplmn;
    cs_plmn_t plmn[CS_PLMN_MAX];
    uint8_t nr_scs_khz;  /* SIB1 subcarrier spacing from the NR MIB */
    uint8_t nr_kssb;
    uint8_t nr_coreset0;
    uint8_t nr_ss0;
    uint8_t nr_ssb;      /* beam index; changes freely, rules ignore it */
} cs_obs_t;

#define CS_COV_STOPPED_EARLY 0x01u
#define CS_COV_TABLE_FULL 0x02u
#define CS_COV_XTAL_KNOWN 0x04u
#define CS_COV_FLAGS_ALL 0x07u
#define CS_COV_RANGES_MAX 16u

/* What was looked at. Closes scan_id: it follows that scan's observations.
 * 0:4 scan_id 4:8 start_uptime_ms 12:4 duration_ms 16:4 xtal_ppb 20:2 points 22:2 not_tunable
 * 24:2 no_capture 26:2 cells 28:1 rat 29:1 flags 30:1 rx_gain 31:1 nranges 32:8*n {4 lo_khz, 4 hi_khz}
 * Strict: rat valid; flags within CS_COV_FLAGS_ALL; 1 <= nranges <= 16; 1 <= lo <= hi <= CS_FREQ_MAX_KHZ;
 * not_tunable + no_capture <= points; |xtal_ppb| <= CS_XTAL_LIMIT_PPB. Unused ranges[] entries are zero. */
typedef struct {
    uint32_t scan_id;
    uint64_t start_uptime_ms;
    uint32_t duration_ms;
    int32_t xtal_ppb;       /* crystal correction in force */
    uint16_t points;
    uint16_t not_tunable;
    uint16_t no_capture;    /* points where the radio returned nothing: not searched */
    uint16_t cells;
    uint8_t rat;
    uint8_t flags;          /* CS_COV_* */
    uint8_t rx_gain;
    uint8_t nranges;
    cs_range_t ranges[CS_COV_RANGES_MAX];
} cs_coverage_t;

#define CS_HB_LEARNING 0x01u
#define CS_HB_XTAL_STORED 0x02u
#define CS_HB_PSRAM 0x04u
#define CS_HB_TABLE_FULL 0x08u /* the rule table has had no room for a cell since the start (status.table_full) */
#define CS_HB_FLAGS_ALL 0x0Fu
#define CS_HB_FW_LEN 16u

/* 0:1 reset_reason 1:1 flags 2:2 reserved 4:4 xtal_ppb 8:4 free_heap 12:4 min_free_stack
 * 16:4 ring_dropped 20:4 scans 24:4 capture_failures 28:2 rules_cells 30:2 rules_cells_max
 * 32:4 events_dropped 36:16 fw_build
 * Strict: flags within CS_HB_FLAGS_ALL; rules_cells <= rules_cells_max; |xtal_ppb| <= CS_XTAL_LIMIT_PPB;
 * fw_build is bytes 0x20..0x7E followed only by zero bytes (all 16 may be used; then there is no NUL). */
typedef struct {
    uint8_t reset_reason;
    uint8_t flags;
    int32_t xtal_ppb;
    uint32_t free_heap;        /* internal RAM, bytes */
    uint32_t min_free_stack;   /* smallest high-water mark over the app's tasks, bytes */
    uint32_t ring_dropped;
    uint32_t scans;
    uint32_t capture_failures;
    uint16_t rules_cells;
    uint16_t rules_cells_max;
    uint32_t events_dropped;
    char fw_build[CS_HB_FW_LEN];
} cs_heartbeat_t;

/* Reason codes. Bit (code - 1) of reason_mask. Points and the meaning of observed/expected are in
 * docs/ARCHITECTURE.md, "Reasons". PLMN values are coded as mcc*10000 + mnc*10 + mnc_digits. */
typedef enum {
    CS_RSN_NEW_CELL = 1,
    CS_RSN_NEW_PLMN = 2,
    CS_RSN_NEW_TAC = 3,
    CS_RSN_STRONG_NEW = 4,
    CS_RSN_IDENTITY_CHANGED = 5,
    CS_RSN_PLMN_CHANGED = 6,
    CS_RSN_TAC_CHANGED = 7,
    CS_RSN_IDENTITY_REUSED = 8,
    CS_RSN_LEVEL_JUMP = 9,
    CS_RSN_WIDTH_CHANGED = 10,
    CS_RSN_PORTS_CHANGED = 11,
    CS_RSN_BARRED_CHANGED = 12,
    CS_RSN_NR_MIB_CHANGED = 13,
    CS_RSN_OUTSIDE_PLAN = 14,
    CS_RSN_NEW_CHANNEL = 15,
    CS_RSN_FREQ_OFFSET = 16,
    CS_RSN_ABSENT = 17,
    CS_RSN_SHORT_LIVED = 18,
    CS_RSN_ENV_CHANGED = 19
} cs_reason_code_t;

#define CS_RSN_COUNT 19u
#define CS_EVENT_REASONS_MAX 8u
#define CS_EVT_UNUSUAL 0x01u   /* score reached the node's report threshold */

typedef struct {
    uint8_t code;      /* cs_reason_code_t */
    uint8_t points;
    int32_t observed;
    int32_t expected;  /* 0 when there is no baseline value */
} cs_reason_t;         /* wire, 12 bytes: 0:1 code 1:1 points 2:2 reserved 4:4 observed 8:4 expected */

/* 0:4 scan_id 4:4 freq_khz 8:2 pci 10:1 rat 11:1 flags 12:2 score 14:1 nreasons 15:1 reserved
 * 16:4 reason_mask 20:2 tac 22:2 mcc 24:2 mnc 26:1 mnc_digits 27:1 reserved 28:4 cell_id
 * 32:2 signal_cdb 34:2 reserved 36:12*n reasons
 * Strict: rat, freq_khz, pci as for observations; flags within CS_EVT_UNUSUAL; reason_mask non-zero and
 * within bits 0..CS_RSN_COUNT-1; nreasons = min(number of mask bits, 8); codes strictly ascending and each
 * set in the mask; identity: mnc_digits 0 means none (then tac, mcc, mnc, cell_id zero), else 2 or 3 with
 * valid mcc/mnc/cell_id. Unused reasons[] entries are zero. */
typedef struct {
    uint32_t scan_id;
    uint32_t freq_khz;
    uint16_t pci;
    uint8_t rat;
    uint8_t flags;
    uint16_t score;
    uint8_t nreasons;
    uint32_t reason_mask;
    uint16_t tac;          /* identity observed (first PLMN) */
    cs_plmn_t plmn;
    uint32_t cell_id;
    int16_t signal_cdb;
    cs_reason_t reasons[CS_EVENT_REASONS_MAX];
} cs_event_t;

/* 0:4 boot_id 4:4 seq. Highest (boot_id, seq) the receiver has committed for header.node_id.
 * Strict: boot_id at least 1. */
typedef struct {
    uint32_t boot_id;
    uint32_t seq;
} cs_ack_t;

typedef struct {
    uint8_t type;        /* cs_rec_type_t */
    uint32_t node_id;
    uint32_t boot_id;
    uint32_t seq;
    uint64_t uptime_ms;  /* node uptime when the record was queued; the node has no wall clock */
} cs_header_t;

typedef struct {
    cs_header_t hdr;
    union {
        cs_obs_t obs;
        cs_coverage_t coverage;
        cs_heartbeat_t heartbeat;
        cs_event_t event;
        cs_ack_t ack;
    } u;                 /* member selected by hdr.type */
} cs_record_t;

/* FIPS 180-4 SHA-256 and RFC 2104 HMAC. data may be NULL only when len is 0; key_len may be any value
 * including 0 (keys over 64 bytes are hashed first). out receives 32 bytes. CS_ERR_ARG on NULL, and on
 * len or key_len above 65536. */
cs_status_t cs_sha256(const uint8_t *data, size_t len, uint8_t out[CS_SHA256_LEN]);
cs_status_t cs_hmac_sha256(const uint8_t *key, size_t key_len, const uint8_t *data, size_t len,
                           uint8_t out[CS_SHA256_LEN]);

/* Validate rec and write one complete frame into out[0..cap). *out_len = frame length.
 * rec, key and out are the caller's and are not retained. CS_ERR_TYPE, CS_ERR_VALUE, CS_ERR_SPACE. */
cs_status_t cs_record_encode(const cs_record_t *rec, const uint8_t key[CS_KEY_LEN], uint8_t *out, size_t cap,
                             size_t *out_len);

/* Parse a header without authenticating it, to find the sender's key and the length on a byte stream.
 * Returns CS_ERR_TRUNCATED while len < CS_HEADER_LEN; then checks magic, version, type, reserved,
 * node_id and that payload_len is possible for the type (CS_ERR_LENGTH). *frame_len may exceed len.
 * Nothing peek returns may be trusted before cs_record_decode succeeds. */
cs_status_t cs_record_peek(const uint8_t *buf, size_t len, cs_header_t *hdr, size_t *frame_len);

/* Decode exactly one frame: len must equal the frame length (CS_ERR_LENGTH). Order of checks: header as
 * in peek, then the tag in constant time (CS_ERR_AUTH), then the payload's strict rules (CS_ERR_VALUE).
 * *out is zeroed on any error. */
cs_status_t cs_record_decode(const uint8_t *buf, size_t len, const uint8_t key[CS_KEY_LEN], cs_record_t *out);

/* Replay protection, one state per sending node; zero-initialise before first use. Call only after
 * cs_record_decode succeeded. Accepts and records (boot_id, seq) if boot_id is greater than the last, or
 * equal with a greater seq; otherwise CS_ERR_REPLAY. Gaps are allowed. ACK headers: CS_ERR_ARG. */
typedef struct {
    bool seen;
    uint32_t boot_id;
    uint32_t seq;
} cs_replay_t;

cs_status_t cs_replay_check(cs_replay_t *state, const cs_header_t *hdr);

/* "CSF <hex>\n" plus NUL into line[0..cap). *line_len excludes the NUL. frame_len is 1..CS_FRAME_MAX. */
cs_status_t cs_frame_to_line(const uint8_t *frame, size_t frame_len, char *line, size_t cap, size_t *line_len);

/* Store-and-forward ring of sealed frames, oldest first, in caller-provided slots. When full, a push
 * drops the oldest frame and counts it. Not thread-safe: one task owns it, or the caller locks. */
typedef struct {
    uint8_t len;                  /* 0: empty */
    uint8_t data[CS_FRAME_MAX];
} cs_ring_slot_t;

typedef struct {                  /* fields are private to cell_record */
    cs_ring_slot_t *slots;        /* caller's storage; must outlive the ring */
    uint16_t capacity;
    uint16_t head;
    uint16_t count;
    uint32_t dropped;             /* saturates at UINT32_MAX */
} cs_ring_t;

cs_status_t cs_ring_init(cs_ring_t *ring, cs_ring_slot_t *slots, uint16_t capacity);
/* Copies the frame. len is CS_HEADER_LEN + CS_TAG_LEN .. CS_FRAME_MAX. CS_OK also when it had to drop. */
cs_status_t cs_ring_push(cs_ring_t *ring, const uint8_t *frame, size_t len);
/* index 0 is the oldest. *frame points into the ring and is valid until the next push, pop or release.
 * CS_ERR_EMPTY when index >= count. */
cs_status_t cs_ring_peek(const cs_ring_t *ring, uint16_t index, const uint8_t **frame, size_t *len);
cs_status_t cs_ring_pop(cs_ring_t *ring); /* drop the oldest, not counted as dropped; CS_ERR_EMPTY */
/* Remove, oldest first, every frame whose header (boot_id, seq) is not newer than the ack. */
cs_status_t cs_ring_release(cs_ring_t *ring, const cs_ack_t *ack);
cs_status_t cs_ring_stats(const cs_ring_t *ring, uint16_t *count, uint32_t *dropped);

#endif
