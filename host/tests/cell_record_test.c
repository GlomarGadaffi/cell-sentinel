/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Codec tests. Expected bytes are the "Golden vectors" of docs/ARCHITECTURE.md section 7, expected field
 * values are the prose beside them, and every rejected value is taken from the rules in cell_record.h.
 * Wire offsets are payload offsets from cell_record.h plus the 28-byte header. */
#include "cell_record.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures = 0;

#define CHECK_AT(cond, what) \
    do { \
        if (!(cond)) { \
            failures++; \
            printf("FAIL %s:%d: %s [%s]\n", __FILE__, __LINE__, #cond, (what)); \
        } \
    } while (0)
#define CHECK(cond) CHECK_AT(cond, "")

enum { G_OBS = 0, G_COV, G_HB, G_EVT, G_ACK, G_COUNT };

static const char *const golden_hex[G_COUNT] = {
    "4353010107000000030000002900000040e20100000000005000000005000000"
    "209a1d002500010007003202280254edc0030000ddffffffa4250000e1100100"
    "0166000000000000010001000200000000000000000000000000000000000000"
    "000000000000000000000000e3cfabaf3c1e9d2d778e3975e3086b1c",

    "4353010207000000030000002a0000006ce20100000000003000000005000000"
    "e803000000000000c4090000a4250000020000000000010001042802209a1d00"
    "209a1d0060a7200060a720009fdd86b9318be67422a5ecbc0082b68d",

    "4353010307000000030000002b00000020bf0200000000003400000001060000"
    "a4250000a086010000080000000000000c000000000000000300600000000000"
    "302e312e30000000000000000000000042e5d37a2e7b5dc0af983350c63ae112",

    "4353010407000000030000002c000000400d0300000000004800000006000000"
    "60a72000650001010600030007000000611ee70363000200f401000060f00000"
    "0102000060f0ffff0000000002020000507398000000000003020000611e0000"
    "000000008d6cf6781aa85d83b52553bcc3559dd3",

    "4353010507000000000000000000000000000000000000000800000003000000"
    "29000000190ea59c1e6524b887333879c56234f7",
};

/* 124, 92, 96, 116 and 52 bytes: docs/ARCHITECTURE.md section 7 and cell_record.h. */
static const size_t golden_len[G_COUNT] = { 124u, 92u, 96u, 116u, 52u };

static uint8_t golden[G_COUNT][CS_FRAME_MAX];
static uint8_t key[CS_KEY_LEN];

static int nibble(char c)
{
    return (c >= '0' && c <= '9') ? c - '0' : c - 'a' + 10;
}

static void load_golden(void)
{
    size_t i;
    size_t j;
    for (i = 0; i < CS_KEY_LEN; i++) {
        key[i] = (uint8_t)i;
    }
    for (i = 0; i < G_COUNT; i++) {
        CHECK(strlen(golden_hex[i]) == 2u * golden_len[i]);
        for (j = 0; j < golden_len[i]; j++) {
            golden[i][j] = (uint8_t)(nibble(golden_hex[i][2u * j]) * 16 + nibble(golden_hex[i][2u * j + 1u]));
        }
    }
}

static bool all_zero(const void *p, size_t n)
{
    const uint8_t *b = (const uint8_t *)p;
    size_t i;
    for (i = 0; i < n; i++) {
        if (b[i] != 0u) {
            return false;
        }
    }
    return true;
}

static void set_header(cs_record_t *r, uint8_t type, uint32_t seq, uint64_t uptime)
{
    memset(r, 0, sizeof *r);
    r->hdr.type = type;
    r->hdr.node_id = 7u;
    r->hdr.boot_id = 3u;
    r->hdr.seq = seq;
    r->hdr.uptime_ms = uptime;
}

/* The five records as the prose of "Golden vectors" describes them. */
static void make_golden(int which, cs_record_t *r)
{
    switch (which) {
    case G_OBS: {
        cs_obs_t *o = &r->u.obs;
        set_header(r, CS_REC_OBSERVATION, 41u, 123456u);
        o->scan_id = 5u;
        o->freq_khz = 1940000u;
        o->pci = 37u;
        o->rat = CS_RAT_LTE;
        o->layout = CS_LAYOUT_FDD;
        o->flags = CS_OBS_HAS_MIB | CS_OBS_HAS_SIB1 | CS_OBS_PRECISE;
        o->nprb = 50u;
        o->ports = 2u;
        o->rx_gain = 40u;
        o->sib_band = 2u;
        o->signal_cdb = -4780;
        o->snr_cdb = 960;
        o->cfo_hz = -35;
        o->xtal_ppb = 9636;
        o->tac = 4321u;
        o->cell_id = 26113u;
        o->nplmn = 1u;
        o->plmn[0].mcc = 1u;
        o->plmn[0].mnc = 1u;
        o->plmn[0].mnc_digits = 2u;
        break;
    }
    case G_COV: {
        cs_coverage_t *c = &r->u.coverage;
        set_header(r, CS_REC_COVERAGE, 42u, 123500u);
        c->scan_id = 5u;
        c->start_uptime_ms = 1000u;
        c->duration_ms = 2500u;
        c->xtal_ppb = 9636;
        c->points = 2u;
        c->cells = 1u;
        c->rat = CS_RAT_LTE;
        c->flags = CS_COV_XTAL_KNOWN;
        c->rx_gain = 40u;
        c->nranges = 2u;
        c->ranges[0].lo_khz = 1940000u;
        c->ranges[0].hi_khz = 1940000u;
        c->ranges[1].lo_khz = 2140000u;
        c->ranges[1].hi_khz = 2140000u;
        break;
    }
    case G_HB: {
        cs_heartbeat_t *h = &r->u.heartbeat;
        set_header(r, CS_REC_HEARTBEAT, 43u, 180000u);
        h->reset_reason = 1u;
        h->flags = CS_HB_XTAL_STORED | CS_HB_PSRAM;
        h->xtal_ppb = 9636;
        h->free_heap = 100000u;
        h->min_free_stack = 2048u;
        h->scans = 12u;
        h->rules_cells = 3u;
        h->rules_cells_max = 96u;
        memcpy(h->fw_build, "0.1.0", 5u);
        break;
    }
    case G_EVT: {
        cs_event_t *e = &r->u.event;
        set_header(r, CS_REC_EVENT, 44u, 200000u);
        e->scan_id = 6u;
        e->freq_khz = 2140000u;
        e->pci = 101u;
        e->rat = CS_RAT_LTE;
        e->flags = CS_EVT_UNUSUAL;
        e->score = 6u;
        e->nreasons = 3u;
        e->reason_mask = 0x7u;
        e->tac = 7777u;
        e->plmn.mcc = 999u;
        e->plmn.mnc = 99u;
        e->plmn.mnc_digits = 2u;
        e->cell_id = 500u;
        e->signal_cdb = -4000;
        e->reasons[0].code = CS_RSN_NEW_CELL;
        e->reasons[0].points = 2u;
        e->reasons[0].observed = -4000;
        e->reasons[1].code = CS_RSN_NEW_PLMN;
        e->reasons[1].points = 2u;
        e->reasons[1].observed = 9990992;
        e->reasons[2].code = CS_RSN_NEW_TAC;
        e->reasons[2].points = 2u;
        e->reasons[2].observed = 7777;
        break;
    }
    default:
        set_header(r, CS_REC_ACK, 0u, 0u);
        r->hdr.boot_id = 0u;
        r->u.ack.boot_id = 3u;
        r->u.ack.seq = 41u;
        break;
    }
}

static bool plmn_eq(const cs_plmn_t *a, const cs_plmn_t *b)
{
    return a->mcc == b->mcc && a->mnc == b->mnc && a->mnc_digits == b->mnc_digits;
}

#define EQ(f) (a->f == b->f)

static bool record_eq(const cs_record_t *x, const cs_record_t *y)
{
    size_t i;
    if (x->hdr.type != y->hdr.type || x->hdr.node_id != y->hdr.node_id || x->hdr.boot_id != y->hdr.boot_id
        || x->hdr.seq != y->hdr.seq || x->hdr.uptime_ms != y->hdr.uptime_ms) {
        return false;
    }
    switch (x->hdr.type) {
    case CS_REC_OBSERVATION: {
        const cs_obs_t *a = &x->u.obs;
        const cs_obs_t *b = &y->u.obs;
        for (i = 0; i < CS_PLMN_MAX; i++) {
            if (!plmn_eq(&a->plmn[i], &b->plmn[i])) {
                return false;
            }
        }
        return EQ(scan_id) && EQ(freq_khz) && EQ(pci) && EQ(rat) && EQ(layout) && EQ(flags) && EQ(nprb)
            && EQ(ports) && EQ(rx_gain) && EQ(sib_band) && EQ(signal_cdb) && EQ(snr_cdb) && EQ(cfo_hz)
            && EQ(xtal_ppb) && EQ(tac) && EQ(cell_id) && EQ(nplmn) && EQ(nr_scs_khz) && EQ(nr_kssb)
            && EQ(nr_coreset0) && EQ(nr_ss0) && EQ(nr_ssb);
    }
    case CS_REC_COVERAGE: {
        const cs_coverage_t *a = &x->u.coverage;
        const cs_coverage_t *b = &y->u.coverage;
        for (i = 0; i < CS_COV_RANGES_MAX; i++) {
            if (a->ranges[i].lo_khz != b->ranges[i].lo_khz || a->ranges[i].hi_khz != b->ranges[i].hi_khz) {
                return false;
            }
        }
        return EQ(scan_id) && EQ(start_uptime_ms) && EQ(duration_ms) && EQ(xtal_ppb) && EQ(points)
            && EQ(not_tunable) && EQ(no_capture) && EQ(cells) && EQ(rat) && EQ(flags) && EQ(rx_gain)
            && EQ(nranges);
    }
    case CS_REC_HEARTBEAT: {
        const cs_heartbeat_t *a = &x->u.heartbeat;
        const cs_heartbeat_t *b = &y->u.heartbeat;
        return EQ(reset_reason) && EQ(flags) && EQ(xtal_ppb) && EQ(free_heap) && EQ(min_free_stack)
            && EQ(ring_dropped) && EQ(scans) && EQ(capture_failures) && EQ(rules_cells)
            && EQ(rules_cells_max) && EQ(events_dropped) && memcmp(a->fw_build, b->fw_build, CS_HB_FW_LEN) == 0;
    }
    case CS_REC_EVENT: {
        const cs_event_t *a = &x->u.event;
        const cs_event_t *b = &y->u.event;
        for (i = 0; i < CS_EVENT_REASONS_MAX; i++) {
            if (a->reasons[i].code != b->reasons[i].code || a->reasons[i].points != b->reasons[i].points
                || a->reasons[i].observed != b->reasons[i].observed
                || a->reasons[i].expected != b->reasons[i].expected) {
                return false;
            }
        }
        return EQ(scan_id) && EQ(freq_khz) && EQ(pci) && EQ(rat) && EQ(flags) && EQ(score) && EQ(nreasons)
            && EQ(reason_mask) && EQ(tac) && plmn_eq(&a->plmn, &b->plmn) && EQ(cell_id) && EQ(signal_cdb);
    }
    default:
        return x->u.ack.boot_id == y->u.ack.boot_id && x->u.ack.seq == y->u.ack.seq;
    }
}

static void test_golden(void)
{
    int i;
    for (i = 0; i < G_COUNT; i++) {
        cs_record_t want;
        cs_record_t got;
        cs_header_t hdr;
        uint8_t out[CS_FRAME_MAX];
        size_t n = 999u;
        size_t frame_len = 999u;

        make_golden(i, &want);
        memset(out, 0xAA, sizeof out);
        CHECK(cs_record_encode(&want, key, out, sizeof out, &n) == CS_OK);
        CHECK(n == golden_len[i]);
        CHECK(memcmp(out, golden[i], golden_len[i]) == 0);

        CHECK(cs_record_peek(golden[i], golden_len[i], &hdr, &frame_len) == CS_OK);
        CHECK(frame_len == golden_len[i]);
        CHECK(hdr.type == want.hdr.type);
        CHECK(hdr.node_id == want.hdr.node_id);
        CHECK(hdr.boot_id == want.hdr.boot_id);
        CHECK(hdr.seq == want.hdr.seq);
        CHECK(hdr.uptime_ms == want.hdr.uptime_ms);

        memset(&got, 0xAA, sizeof got);
        CHECK(cs_record_decode(golden[i], golden_len[i], key, &got) == CS_OK);
        CHECK(record_eq(&got, &want));
    }
}

/* ---- Encoder argument errors ---- */

static void expect_encode(const cs_record_t *r, size_t cap, cs_status_t status, const char *what)
{
    uint8_t out[CS_FRAME_MAX];
    size_t n = 999u;
    cs_status_t got;
    memset(out, 0xAA, sizeof out);
    got = cs_record_encode(r, key, out, cap, &n);
    CHECK_AT(got == status, what);
    if (status != CS_OK) {
        CHECK_AT(n == 0u, what);
    }
}

static void test_encode_args(void)
{
    cs_record_t r;
    uint8_t out[CS_FRAME_MAX];
    size_t n = 999u;

    make_golden(G_OBS, &r);
    CHECK(cs_record_encode(NULL, key, out, sizeof out, &n) == CS_ERR_ARG);
    CHECK(n == 0u);
    CHECK(cs_record_encode(&r, NULL, out, sizeof out, &n) == CS_ERR_ARG);
    CHECK(cs_record_encode(&r, key, NULL, sizeof out, &n) == CS_ERR_ARG);
    CHECK(cs_record_encode(&r, key, out, sizeof out, NULL) == CS_ERR_ARG);
    expect_encode(&r, 0u, CS_ERR_ARG, "zero capacity");
    expect_encode(&r, golden_len[G_OBS] - 1u, CS_ERR_SPACE, "one byte short");
    expect_encode(&r, golden_len[G_OBS], CS_OK, "exact capacity");

    /* A short buffer must not be written beyond cap. */
    memset(out, 0xAA, sizeof out);
    CHECK(cs_record_encode(&r, key, out, 10u, &n) == CS_ERR_SPACE);
    CHECK(out[10] == 0xAAu);

    r.hdr.type = 0u;
    expect_encode(&r, sizeof out, CS_ERR_TYPE, "type 0");
    r.hdr.type = 6u;
    expect_encode(&r, sizeof out, CS_ERR_TYPE, "type 6");

    make_golden(G_OBS, &r);
    r.hdr.node_id = 0u;
    expect_encode(&r, sizeof out, CS_ERR_VALUE, "node_id 0");
    make_golden(G_OBS, &r);
    r.hdr.boot_id = 0u;
    expect_encode(&r, sizeof out, CS_ERR_VALUE, "boot_id 0");
    make_golden(G_ACK, &r);
    r.hdr.boot_id = 1u;
    expect_encode(&r, sizeof out, CS_ERR_VALUE, "ack header boot_id");
    make_golden(G_ACK, &r);
    r.hdr.seq = 1u;
    expect_encode(&r, sizeof out, CS_ERR_VALUE, "ack header seq");
    make_golden(G_ACK, &r);
    r.hdr.uptime_ms = 1u;
    expect_encode(&r, sizeof out, CS_ERR_VALUE, "ack header uptime");
}

/* ---- Values the header forbids, offered to the encoder ---- */

typedef void (*mutate_fn)(cs_record_t *r);

typedef struct {
    int base;
    mutate_fn fn;
    const char *what;
} struct_case_t;

#define MUT(name, stmt) \
    static void name(cs_record_t *r) \
    { \
        stmt; \
    }
#define OBS r->u.obs
#define COV r->u.coverage
#define HB r->u.heartbeat
#define EVT r->u.event

static void to_lte_no_mib(cs_record_t *r)
{
    make_golden(G_OBS, r);
    OBS.flags = 0u;
    OBS.nprb = 0u;
    OBS.ports = 0u;
    OBS.xtal_ppb = 0;
    OBS.sib_band = 0u;
    OBS.tac = 0u;
    OBS.cell_id = 0u;
    OBS.nplmn = 0u;
    memset(OBS.plmn, 0, sizeof OBS.plmn);
}

static void to_nr(cs_record_t *r)
{
    to_lte_no_mib(r);
    OBS.rat = CS_RAT_NR;
    OBS.pci = 1007u;
    OBS.flags = CS_OBS_HAS_MIB | CS_OBS_BARRED;
    OBS.nr_scs_khz = 30u;
    OBS.nr_kssb = 31u;
    OBS.nr_coreset0 = 15u;
    OBS.nr_ss0 = 15u;
    OBS.nr_ssb = 63u;
}

MUT(o_rat0, OBS.rat = 0u)
MUT(o_rat3, OBS.rat = 3u)
MUT(o_freq0, OBS.freq_khz = 0u)
MUT(o_freq_hi, OBS.freq_khz = 6000001u)
MUT(o_pci, OBS.pci = 504u)
MUT(o_flags, OBS.flags |= 0x0040u)
MUT(o_layout, OBS.layout = 4u)
MUT(o_sib_band, OBS.sib_band = 64u)
MUT(o_xtal_hi, OBS.xtal_ppb = 50001)
MUT(o_xtal_lo, OBS.xtal_ppb = -50001)
MUT(o_nr_scs, OBS.nr_scs_khz = 15u)
MUT(o_nr_kssb, OBS.nr_kssb = 1u)
MUT(o_nr_cs0, OBS.nr_coreset0 = 1u)
MUT(o_nr_ss0, OBS.nr_ss0 = 1u)
MUT(o_nr_ssb, OBS.nr_ssb = 1u)
MUT(o_nprb0, OBS.nprb = 0u)
MUT(o_nprb7, OBS.nprb = 7u)
MUT(o_ports0, OBS.ports = 0u)
MUT(o_ports3, OBS.ports = 3u)
MUT(o_nplmn0, OBS.nplmn = 0u; memset(OBS.plmn, 0, sizeof OBS.plmn))
MUT(o_nplmn7, OBS.nplmn = 7u)
MUT(o_cell_id, OBS.cell_id = 0x10000000u)
MUT(o_mcc, OBS.plmn[0].mcc = 1000u)
MUT(o_mnc, OBS.plmn[0].mnc = 1000u; OBS.plmn[0].mnc_digits = 3u)
MUT(o_mnc2, OBS.plmn[0].mnc = 100u)
MUT(o_digits0, OBS.plmn[0].mnc_digits = 0u)
MUT(o_digits4, OBS.plmn[0].mnc_digits = 4u)
MUT(o_unused_mcc, OBS.plmn[1].mcc = 1u)
MUT(o_unused_mnc, OBS.plmn[5].mnc = 1u)
MUT(o_unused_dig, OBS.plmn[5].mnc_digits = 2u)
/* Without SIB1 every SIB1 field must be zero. Start from the golden cell and remove only the flag. */
MUT(o_nosib_all, OBS.flags &= (uint16_t)(0xFFFFu ^ CS_OBS_HAS_SIB1))
static void no_sib(cs_record_t *r)
{
    OBS.flags &= (uint16_t)(0xFFFFu ^ CS_OBS_HAS_SIB1);
    OBS.sib_band = 0u;
    OBS.tac = 0u;
    OBS.cell_id = 0u;
    OBS.nplmn = 0u;
    memset(OBS.plmn, 0, sizeof OBS.plmn);
}
MUT(o_nosib_band, no_sib(r); OBS.sib_band = 1u)
MUT(o_nosib_tac, no_sib(r); OBS.tac = 1u)
MUT(o_nosib_cell, no_sib(r); OBS.cell_id = 1u)
MUT(o_nosib_nplmn, no_sib(r); OBS.nplmn = 1u)
MUT(o_nosib_plmn, no_sib(r); OBS.plmn[0].mcc = 1u)
MUT(o_nosib_barred, no_sib(r); OBS.flags |= CS_OBS_BARRED)
MUT(n_nprb, to_lte_no_mib(r); OBS.nprb = 6u)
MUT(n_ports, to_lte_no_mib(r); OBS.ports = 1u)
MUT(n_xtal, to_lte_no_mib(r); OBS.xtal_ppb = 1)
MUT(n_precise, to_lte_no_mib(r); OBS.flags = CS_OBS_PRECISE)
MUT(n_sib1, to_lte_no_mib(r); OBS.flags = CS_OBS_HAS_SIB1; OBS.nplmn = 1u; OBS.plmn[0].mcc = 1u;
    OBS.plmn[0].mnc = 1u; OBS.plmn[0].mnc_digits = 2u)
MUT(n_barred, to_lte_no_mib(r); OBS.flags = CS_OBS_BARRED)
MUT(r_pci, to_nr(r); OBS.pci = 1008u)
MUT(r_layout, to_nr(r); OBS.layout = 1u)
MUT(r_nprb, to_nr(r); OBS.nprb = 6u)
MUT(r_ports, to_nr(r); OBS.ports = 1u)
MUT(r_xtal, to_nr(r); OBS.xtal_ppb = 1)
MUT(r_sib_band, to_nr(r); OBS.sib_band = 1u)
MUT(r_tac, to_nr(r); OBS.tac = 1u)
MUT(r_nplmn, to_nr(r); OBS.nplmn = 1u)
MUT(r_cell, to_nr(r); OBS.cell_id = 1u)
MUT(r_plmn, to_nr(r); OBS.plmn[0].mcc = 1u)
MUT(r_sib1, to_nr(r); OBS.flags |= CS_OBS_HAS_SIB1)
MUT(r_precise, to_nr(r); OBS.flags |= CS_OBS_PRECISE)
MUT(r_nomem, to_nr(r); OBS.flags |= CS_OBS_SIB1_NO_MEM)
MUT(r_scs, to_nr(r); OBS.nr_scs_khz = 60u)
MUT(r_kssb, to_nr(r); OBS.nr_kssb = 32u)
MUT(r_cs0, to_nr(r); OBS.nr_coreset0 = 16u)
MUT(r_ss0, to_nr(r); OBS.nr_ss0 = 16u)
MUT(r_ssb, to_nr(r); OBS.nr_ssb = 64u)
MUT(r_nomib_nr, to_nr(r); OBS.flags = 0u)
MUT(r_nomib_barred, to_nr(r); OBS.flags = CS_OBS_BARRED; OBS.nr_scs_khz = 0u; OBS.nr_kssb = 0u; OBS.nr_coreset0 = 0u;
    OBS.nr_ss0 = 0u; OBS.nr_ssb = 0u)

MUT(c_rat, COV.rat = 0u)
MUT(c_flags, COV.flags = 8u)
MUT(c_n0, COV.nranges = 0u; memset(COV.ranges, 0, sizeof COV.ranges))
MUT(c_n17, COV.nranges = 17u)
MUT(c_lo0, COV.ranges[0].lo_khz = 0u)
MUT(c_lo_hi, COV.ranges[1].lo_khz = 2140001u)
MUT(c_hi, COV.ranges[1].hi_khz = 6000001u)
MUT(c_counts, COV.not_tunable = 1u; COV.no_capture = 2u)
MUT(c_counts_wrap, COV.points = 100u; COV.not_tunable = 0xFFFFu; COV.no_capture = 2u)
MUT(c_xtal, COV.xtal_ppb = -50001)
MUT(c_unused_lo, COV.ranges[2].lo_khz = 1u)
MUT(c_unused_hi, COV.ranges[15].hi_khz = 1u)

MUT(h_flags, HB.flags = 16u)
MUT(h_cells, HB.rules_cells = 97u)
MUT(h_xtal, HB.xtal_ppb = 50001)
MUT(h_after_nul, HB.fw_build[6] = 'x')
MUT(h_ctrl, HB.fw_build[1] = 0x1F)
MUT(h_del, HB.fw_build[1] = 0x7F)
MUT(h_high, HB.fw_build[1] = (char)-128)

MUT(e_rat, EVT.rat = 3u)
MUT(e_freq, EVT.freq_khz = 0u)
MUT(e_pci, EVT.pci = 504u)
MUT(e_flags, EVT.flags = 2u)
MUT(e_mask0, EVT.reason_mask = 0u; EVT.nreasons = 0u; memset(EVT.reasons, 0, sizeof EVT.reasons))
MUT(e_mask_hi, EVT.reason_mask |= 1u << 19)
MUT(e_n_low, EVT.nreasons = 2u; memset(&EVT.reasons[2], 0, sizeof EVT.reasons[2]))
MUT(e_n_high, EVT.nreasons = 4u; EVT.reasons[3].code = 4u)
MUT(e_n9, EVT.nreasons = 9u)
MUT(e_code0, EVT.reasons[0].code = 0u)
MUT(e_code20, EVT.reasons[2].code = 20u)
MUT(e_code40, EVT.reasons[2].code = 40u)
MUT(e_order, EVT.reasons[1].code = 1u)
MUT(e_not_in_mask, EVT.reasons[2].code = 4u)
MUT(e_none_tac, EVT.plmn.mnc_digits = 0u; EVT.plmn.mcc = 0u; EVT.plmn.mnc = 0u; EVT.cell_id = 0u)
MUT(e_none_mcc, EVT.plmn.mnc_digits = 0u; EVT.tac = 0u; EVT.plmn.mnc = 0u; EVT.cell_id = 0u)
MUT(e_none_mnc, EVT.plmn.mnc_digits = 0u; EVT.tac = 0u; EVT.plmn.mcc = 0u; EVT.cell_id = 0u)
MUT(e_none_cell, EVT.plmn.mnc_digits = 0u; EVT.tac = 0u; EVT.plmn.mcc = 0u; EVT.plmn.mnc = 0u)
MUT(e_digits1, EVT.plmn.mnc_digits = 1u)
MUT(e_mcc, EVT.plmn.mcc = 1000u)
MUT(e_mnc, EVT.plmn.mnc = 100u)
MUT(e_cell, EVT.cell_id = 0x10000000u)
MUT(e_unused, EVT.reasons[3].observed = 1)
MUT(e_unused2, EVT.reasons[7].expected = 1)

MUT(a_boot, r->u.ack.boot_id = 0u)

#define SC(base, fn) { base, fn, #fn }
static const struct_case_t struct_bad[] = {
    SC(G_OBS, o_rat0), SC(G_OBS, o_rat3), SC(G_OBS, o_freq0), SC(G_OBS, o_freq_hi), SC(G_OBS, o_pci),
    SC(G_OBS, o_flags), SC(G_OBS, o_layout), SC(G_OBS, o_sib_band), SC(G_OBS, o_xtal_hi),
    SC(G_OBS, o_xtal_lo), SC(G_OBS, o_nr_scs), SC(G_OBS, o_nr_kssb), SC(G_OBS, o_nr_cs0),
    SC(G_OBS, o_nr_ss0), SC(G_OBS, o_nr_ssb), SC(G_OBS, o_nprb0), SC(G_OBS, o_nprb7), SC(G_OBS, o_ports0),
    SC(G_OBS, o_ports3), SC(G_OBS, o_nplmn0), SC(G_OBS, o_nplmn7), SC(G_OBS, o_cell_id), SC(G_OBS, o_mcc),
    SC(G_OBS, o_mnc), SC(G_OBS, o_mnc2), SC(G_OBS, o_digits0), SC(G_OBS, o_digits4), SC(G_OBS, o_unused_mcc),
    SC(G_OBS, o_unused_mnc), SC(G_OBS, o_unused_dig), SC(G_OBS, o_nosib_all), SC(G_OBS, o_nosib_band),
    SC(G_OBS, o_nosib_tac), SC(G_OBS, o_nosib_cell), SC(G_OBS, o_nosib_nplmn), SC(G_OBS, o_nosib_plmn),
    SC(G_OBS, o_nosib_barred), SC(G_OBS, n_nprb), SC(G_OBS, n_ports), SC(G_OBS, n_xtal),
    SC(G_OBS, n_precise), SC(G_OBS, n_sib1), SC(G_OBS, n_barred), SC(G_OBS, r_pci), SC(G_OBS, r_layout),
    SC(G_OBS, r_nprb), SC(G_OBS, r_ports), SC(G_OBS, r_xtal), SC(G_OBS, r_sib_band), SC(G_OBS, r_tac),
    SC(G_OBS, r_nplmn), SC(G_OBS, r_cell), SC(G_OBS, r_plmn), SC(G_OBS, r_sib1), SC(G_OBS, r_precise),
    SC(G_OBS, r_nomem), SC(G_OBS, r_scs), SC(G_OBS, r_kssb), SC(G_OBS, r_cs0), SC(G_OBS, r_ss0),
    SC(G_OBS, r_ssb), SC(G_OBS, r_nomib_nr), SC(G_OBS, r_nomib_barred),
    SC(G_COV, c_rat), SC(G_COV, c_flags), SC(G_COV, c_n0), SC(G_COV, c_n17), SC(G_COV, c_lo0),
    SC(G_COV, c_lo_hi), SC(G_COV, c_hi), SC(G_COV, c_counts), SC(G_COV, c_counts_wrap), SC(G_COV, c_xtal),
    SC(G_COV, c_unused_lo), SC(G_COV, c_unused_hi),
    SC(G_HB, h_flags), SC(G_HB, h_cells), SC(G_HB, h_xtal), SC(G_HB, h_after_nul), SC(G_HB, h_ctrl),
    SC(G_HB, h_del), SC(G_HB, h_high),
    SC(G_EVT, e_rat), SC(G_EVT, e_freq), SC(G_EVT, e_pci), SC(G_EVT, e_flags), SC(G_EVT, e_mask0),
    SC(G_EVT, e_mask_hi), SC(G_EVT, e_n_low), SC(G_EVT, e_n_high), SC(G_EVT, e_n9), SC(G_EVT, e_code0),
    SC(G_EVT, e_code20), SC(G_EVT, e_code40), SC(G_EVT, e_order), SC(G_EVT, e_not_in_mask),
    SC(G_EVT, e_none_tac), SC(G_EVT, e_none_mcc), SC(G_EVT, e_none_mnc), SC(G_EVT, e_none_cell),
    SC(G_EVT, e_digits1), SC(G_EVT, e_mcc), SC(G_EVT, e_mnc), SC(G_EVT, e_cell), SC(G_EVT, e_unused),
    SC(G_EVT, e_unused2),
    SC(G_ACK, a_boot),
};

static void test_struct_rules(void)
{
    size_t i;
    for (i = 0; i < sizeof struct_bad / sizeof struct_bad[0]; i++) {
        cs_record_t r;
        make_golden(struct_bad[i].base, &r);
        struct_bad[i].fn(&r);
        expect_encode(&r, CS_FRAME_MAX, CS_ERR_VALUE, struct_bad[i].what);
    }
}

/* ---- Values at the edge of what the header allows ---- */

static void round_trip(const cs_record_t *r, const char *what)
{
    uint8_t out[CS_FRAME_MAX];
    size_t n = 0u;
    cs_record_t back;
    CHECK_AT(cs_record_encode(r, key, out, sizeof out, &n) == CS_OK, what);
    CHECK_AT(cs_record_decode(out, n, key, &back) == CS_OK, what);
    CHECK_AT(record_eq(r, &back), what);
}

static void test_boundaries(void)
{
    cs_record_t rec;
    cs_record_t *r = &rec;
    size_t i;

    make_golden(G_OBS, r);
    OBS.freq_khz = 1u;
    OBS.pci = 503u;
    OBS.layout = 3u;
    OBS.sib_band = 63u;
    OBS.xtal_ppb = 50000;
    OBS.cell_id = 0x0FFFFFFFu;
    OBS.tac = 0xFFFFu;
    OBS.signal_cdb = INT16_MIN;
    OBS.snr_cdb = INT16_MAX;
    OBS.cfo_hz = INT32_MIN;
    OBS.rx_gain = 255u;
    OBS.scan_id = UINT32_MAX;
    OBS.nplmn = 6u;
    for (i = 0; i < CS_PLMN_MAX; i++) {
        OBS.plmn[i].mcc = 999u;
        OBS.plmn[i].mnc = (uint16_t)(999u - i);
        OBS.plmn[i].mnc_digits = 3u;
    }
    OBS.flags = CS_OBS_HAS_MIB | CS_OBS_HAS_SIB1 | CS_OBS_PRECISE | CS_OBS_BARRED | CS_OBS_WEAK
              | CS_OBS_SIB1_NO_MEM;
    r->hdr.seq = UINT32_MAX;
    r->hdr.boot_id = UINT32_MAX;
    r->hdr.node_id = UINT32_MAX;
    r->hdr.uptime_ms = UINT64_MAX;
    round_trip(r, "obs maxima");
    OBS.freq_khz = 6000000u;
    OBS.xtal_ppb = -50000;
    OBS.cfo_hz = INT32_MAX;
    round_trip(r, "obs other edge");

    for (i = 0; i < 6u; i++) {
        static const uint8_t nprb[6] = { 6u, 15u, 25u, 50u, 75u, 100u };
        make_golden(G_OBS, r);
        OBS.nprb = nprb[i];
        OBS.ports = (uint8_t)(i % 3u == 0u ? 1u : (i % 3u == 1u ? 2u : 4u));
        round_trip(r, "nprb and ports");
    }
    to_lte_no_mib(r);
    OBS.flags = CS_OBS_WEAK | CS_OBS_SIB1_NO_MEM;
    round_trip(r, "lte no mib");
    to_nr(r);
    round_trip(r, "nr with mib");
    OBS.nr_scs_khz = 15u;
    OBS.cfo_hz = -1;
    round_trip(r, "nr 15 kHz");
    OBS.flags = CS_OBS_WEAK;
    OBS.nr_scs_khz = 0u;
    OBS.nr_kssb = 0u;
    OBS.nr_coreset0 = 0u;
    OBS.nr_ss0 = 0u;
    OBS.nr_ssb = 0u;
    round_trip(r, "nr no mib");

    make_golden(G_COV, r);
    COV.nranges = 16u;
    for (i = 0; i < CS_COV_RANGES_MAX; i++) {
        COV.ranges[i].lo_khz = (uint32_t)(1u + i);
        COV.ranges[i].hi_khz = 6000000u;
    }
    COV.points = 0xFFFFu;
    COV.not_tunable = 0xFFF0u;
    COV.no_capture = 0x000Fu;
    COV.flags = CS_COV_FLAGS_ALL;
    COV.start_uptime_ms = UINT64_MAX;
    COV.xtal_ppb = -50000;
    round_trip(r, "coverage max");
    expect_encode(r, CS_FRAME_MAX - 1u, CS_ERR_SPACE, "203 of 204");
    COV.nranges = 1u;
    memset(&COV.ranges[1], 0, sizeof COV.ranges - sizeof COV.ranges[0]);
    round_trip(r, "coverage one range");

    make_golden(G_HB, r);
    memcpy(HB.fw_build, " ~23456789abcdef", CS_HB_FW_LEN); /* all 16, no NUL */
    HB.rules_cells = 96u;
    HB.flags = CS_HB_FLAGS_ALL;
    HB.reset_reason = 255u;
    HB.free_heap = UINT32_MAX;
    round_trip(r, "heartbeat max");
    memset(HB.fw_build, 0, sizeof HB.fw_build);
    HB.rules_cells = 0u;
    HB.rules_cells_max = 0u;
    round_trip(r, "heartbeat empty");

    make_golden(G_EVT, r);
    EVT.reason_mask = 0x7FFFFu; /* all 19 codes: 8 reasons listed */
    EVT.nreasons = 8u;
    EVT.score = 0xFFFFu;
    for (i = 0; i < CS_EVENT_REASONS_MAX; i++) {
        EVT.reasons[i].code = (uint8_t)(12u + i); /* 12..19 */
        EVT.reasons[i].points = 255u;
        EVT.reasons[i].observed = INT32_MIN;
        EVT.reasons[i].expected = INT32_MAX;
    }
    round_trip(r, "event 8 reasons");
    EVT.flags = 0u;
    EVT.tac = 0u;
    EVT.cell_id = 0u;
    memset(&EVT.plmn, 0, sizeof EVT.plmn);
    EVT.reason_mask = 1u << 18;
    EVT.nreasons = 1u;
    memset(EVT.reasons, 0, sizeof EVT.reasons);
    EVT.reasons[0].code = CS_RSN_ENV_CHANGED;
    round_trip(r, "event without identity");

    make_golden(G_ACK, r);
    r->u.ack.boot_id = UINT32_MAX;
    r->u.ack.seq = 0u;
    round_trip(r, "ack");
}

/* ---- The decoder: patched golden frames, re-sealed so that only the rules can reject them ---- */

static void reseal(uint8_t *f, size_t n)
{
    uint8_t mac[CS_SHA256_LEN];
    CHECK(cs_hmac_sha256(key, CS_KEY_LEN, f, n - CS_TAG_LEN, mac) == CS_OK);
    memcpy(f + n - CS_TAG_LEN, mac, CS_TAG_LEN);
}

static void expect_decode(const uint8_t *f, size_t n, cs_status_t status, const char *what)
{
    cs_record_t r;
    cs_status_t got;
    memset(&r, 0xAA, sizeof r);
    got = cs_record_decode(f, n, key, &r);
    CHECK_AT(got == status, what);
    if (status != CS_OK) {
        CHECK_AT(all_zero(&r, sizeof r), what);
    }
}

typedef struct {
    int base;
    size_t off;   /* payload offset */
    uint32_t val; /* written little-endian */
    size_t width;
    const char *what;
} wire_case_t;

static const wire_case_t wire_bad[] = {
    { G_OBS, 4, 0, 4, "freq 0" }, { G_OBS, 4, 6000001, 4, "freq high" }, { G_OBS, 8, 504, 2, "pci" },
    { G_OBS, 10, 0, 1, "rat 0" }, { G_OBS, 10, 3, 1, "rat 3" }, { G_OBS, 11, 4, 1, "layout" },
    { G_OBS, 12, 0x47, 2, "flag bit 6" }, { G_OBS, 12, 0x8007, 2, "flag bit 15" },
    { G_OBS, 12, 0x05, 2, "sib fields without sib1" }, { G_OBS, 12, 0x02, 2, "sib1 without mib" },
    { G_OBS, 14, 0, 1, "nprb 0" }, { G_OBS, 14, 7, 1, "nprb 7" }, { G_OBS, 15, 3, 1, "ports 3" },
    { G_OBS, 17, 64, 1, "sib_band" }, { G_OBS, 22, 1, 1, "reserved 22" }, { G_OBS, 23, 1, 1, "reserved 23" },
    { G_OBS, 28, 50001, 4, "xtal high" }, { G_OBS, 28, 0xFFFF3CAFu, 4, "xtal -50001" },
    { G_OBS, 34, 0, 1, "nplmn 0" }, { G_OBS, 34, 7, 1, "nplmn 7" }, { G_OBS, 34, 255, 1, "nplmn 255" },
    { G_OBS, 35, 15, 1, "lte scs" }, { G_OBS, 36, 0x10000000u, 4, "cell_id" }, { G_OBS, 40, 1, 1, "lte kssb" },
    { G_OBS, 41, 1, 1, "lte coreset0" }, { G_OBS, 42, 1, 1, "lte ss0" }, { G_OBS, 43, 1, 1, "lte ssb" },
    { G_OBS, 44, 1000, 2, "mcc" }, { G_OBS, 46, 100, 2, "mnc 100 of 2 digits" }, { G_OBS, 48, 4, 1, "digits 4" },
    { G_OBS, 48, 0, 1, "digits 0" }, { G_OBS, 49, 1, 1, "plmn reserved" }, { G_OBS, 50, 1, 2, "unused mcc" },
    { G_OBS, 52, 1, 2, "unused mnc" }, { G_OBS, 54, 2, 1, "unused digits" },
    { G_OBS, 55, 1, 1, "unused plmn reserved" }, { G_OBS, 79, 1, 1, "last plmn reserved" },

    { G_COV, 16, 50001, 4, "xtal" }, { G_COV, 22, 3, 2, "not_tunable over points" },
    { G_COV, 24, 3, 2, "no_capture over points" }, { G_COV, 28, 3, 1, "rat" }, { G_COV, 29, 8, 1, "flags" },
    { G_COV, 31, 0, 1, "nranges 0" }, { G_COV, 31, 1, 1, "nranges under length" },
    { G_COV, 31, 3, 1, "nranges over length" }, { G_COV, 31, 17, 1, "nranges 17" },
    { G_COV, 31, 255, 1, "nranges 255" }, { G_COV, 32, 0, 4, "lo 0" }, { G_COV, 32, 1940001, 4, "lo over hi" },
    { G_COV, 44, 6000001, 4, "hi high" },

    { G_HB, 1, 16, 1, "flags" }, { G_HB, 2, 1, 1, "reserved 2" }, { G_HB, 3, 1, 1, "reserved 3" },
    { G_HB, 4, 50001, 4, "xtal" }, { G_HB, 28, 97, 2, "cells over max" }, { G_HB, 36, 0x1F, 1, "fw control" },
    { G_HB, 36, 0x7F, 1, "fw del" }, { G_HB, 36, 0x80, 1, "fw high" }, { G_HB, 42, 'x', 1, "fw after nul" },
    { G_HB, 51, 'x', 1, "fw last after nul" },

    { G_EVT, 4, 0, 4, "freq" }, { G_EVT, 8, 504, 2, "pci" }, { G_EVT, 10, 0, 1, "rat" },
    { G_EVT, 11, 2, 1, "flags" }, { G_EVT, 14, 2, 1, "nreasons under" }, { G_EVT, 14, 4, 1, "nreasons over" },
    { G_EVT, 14, 255, 1, "nreasons 255" }, { G_EVT, 15, 1, 1, "reserved 15" }, { G_EVT, 16, 0, 4, "mask 0" },
    { G_EVT, 16, 0x80007u, 4, "mask bit 19" }, { G_EVT, 16, 0x80000007u, 4, "mask bit 31" },
    { G_EVT, 16, 0x3, 4, "three reasons, two mask bits" }, { G_EVT, 22, 1000, 2, "mcc" },
    { G_EVT, 24, 100, 2, "mnc" }, { G_EVT, 26, 0, 1, "digits 0 with identity" }, { G_EVT, 26, 1, 1, "digits 1" },
    { G_EVT, 27, 1, 1, "reserved 27" }, { G_EVT, 28, 0x10000000u, 4, "cell_id" },
    { G_EVT, 34, 1, 1, "reserved 34" }, { G_EVT, 35, 1, 1, "reserved 35" }, { G_EVT, 36, 0, 1, "code 0" },
    { G_EVT, 60, 20, 1, "code 20" }, { G_EVT, 60, 40, 1, "code 40" }, { G_EVT, 48, 1, 1, "codes not ascending" },
    { G_EVT, 60, 4, 1, "code not in mask" }, { G_EVT, 38, 1, 1, "reason reserved 2" },
    { G_EVT, 63, 1, 1, "reason reserved 3" },

    { G_ACK, 0, 0, 4, "ack boot 0" },
};

static void test_wire_rules(void)
{
    size_t i;
    size_t j;
    for (i = 0; i < sizeof wire_bad / sizeof wire_bad[0]; i++) {
        const wire_case_t *w = &wire_bad[i];
        uint8_t f[CS_FRAME_MAX];
        size_t n = golden_len[w->base];
        memcpy(f, golden[w->base], n);
        for (j = 0; j < w->width; j++) {
            f[CS_HEADER_LEN + w->off + j] = (uint8_t)(w->val >> (8u * j));
        }
        CHECK_AT(memcmp(f, golden[w->base], n) != 0, w->what);
        reseal(f, n);
        expect_decode(f, n, CS_ERR_VALUE, w->what);
        /* The tag is checked before the payload rules. */
        f[n - 1u] ^= 1u;
        expect_decode(f, n, CS_ERR_AUTH, w->what);
    }
}

/* The count must account for the whole payload: a spare entry of zero bytes beyond it is not padding, it is a
 * second encoding of the same record. */
static void test_wire_spare_entries(void)
{
    uint8_t f[CS_FRAME_MAX];
    size_t n = golden_len[G_COV]; /* two ranges: claim one and blank the second */

    memcpy(f, golden[G_COV], n);
    f[CS_HEADER_LEN + 31u] = 1u;
    memset(f + CS_HEADER_LEN + 40u, 0, 8u);
    reseal(f, n);
    expect_decode(f, n, CS_ERR_VALUE, "spare zero range");

    n = golden_len[G_EVT]; /* three reasons: claim two, two mask bits, and blank the third */
    memcpy(f, golden[G_EVT], n);
    f[CS_HEADER_LEN + 14u] = 2u;
    f[CS_HEADER_LEN + 16u] = 0x3u;
    memset(f + CS_HEADER_LEN + 60u, 0, 12u);
    reseal(f, n);
    expect_decode(f, n, CS_ERR_VALUE, "spare zero reason");
}

/* Header rules that only an authenticated frame can show: boot_id, and the all-zero ACK header. */
static void test_wire_header_rules(void)
{
    uint8_t f[CS_FRAME_MAX];
    size_t n = golden_len[G_OBS];

    memcpy(f, golden[G_OBS], n);
    memset(f + 8, 0, 4u);
    reseal(f, n);
    expect_decode(f, n, CS_ERR_VALUE, "boot_id 0");

    n = golden_len[G_ACK];
    memcpy(f, golden[G_ACK], n);
    f[8] = 1u;
    reseal(f, n);
    expect_decode(f, n, CS_ERR_VALUE, "ack boot");
    memcpy(f, golden[G_ACK], n);
    f[12] = 1u;
    reseal(f, n);
    expect_decode(f, n, CS_ERR_VALUE, "ack seq");
    memcpy(f, golden[G_ACK], n);
    f[23] = 1u;
    reseal(f, n);
    expect_decode(f, n, CS_ERR_VALUE, "ack uptime");
}

/* ---- Header errors, as seen by peek and by decode ---- */

static void expect_peek(const uint8_t *f, size_t n, cs_status_t status, const char *what)
{
    cs_header_t h;
    size_t frame_len = 999u;
    cs_status_t got;
    memset(&h, 0xAA, sizeof h);
    got = cs_record_peek(f, n, &h, &frame_len);
    CHECK_AT(got == status, what);
    if (status != CS_OK) {
        CHECK_AT(frame_len == 0u, what);
        CHECK_AT(h.type == 0u && h.node_id == 0u && h.boot_id == 0u && h.seq == 0u && h.uptime_ms == 0u, what);
    }
}

static void patched_header(int base, size_t off, uint32_t val, size_t width, cs_status_t status, const char *what)
{
    uint8_t f[CS_FRAME_MAX];
    size_t n = golden_len[base];
    size_t j;
    memcpy(f, golden[base], n);
    for (j = 0; j < width; j++) {
        f[off + j] = (uint8_t)(val >> (8u * j));
    }
    reseal(f, n);
    expect_peek(f, n, status, what);
    expect_decode(f, n, status, what);
}

static void test_header_errors(void)
{
    static const uint32_t bad_len[][2] = {
        { G_OBS, 0 },  { G_OBS, 79 }, { G_OBS, 81 },  { G_OBS, 65535 }, { G_COV, 32 },  { G_COV, 33 },
        { G_COV, 47 }, { G_COV, 168 }, { G_COV, 24 }, { G_HB, 51 },     { G_HB, 53 },   { G_EVT, 36 },
        { G_EVT, 37 }, { G_EVT, 144 }, { G_EVT, 24 }, { G_ACK, 0 },     { G_ACK, 7 },   { G_ACK, 9 },
    };
    size_t i;

    patched_header(G_OBS, 0, 0x54, 1, CS_ERR_MAGIC, "magic low");
    patched_header(G_OBS, 1, 0x52, 1, CS_ERR_MAGIC, "magic high");
    patched_header(G_OBS, 2, 0, 1, CS_ERR_VERSION, "version 0");
    patched_header(G_OBS, 2, 2, 1, CS_ERR_VERSION, "version 2");
    patched_header(G_OBS, 3, 0, 1, CS_ERR_TYPE, "type 0");
    patched_header(G_OBS, 3, 6, 1, CS_ERR_TYPE, "type 6");
    patched_header(G_OBS, 26, 1, 1, CS_ERR_VALUE, "reserved 26");
    patched_header(G_OBS, 27, 1, 1, CS_ERR_VALUE, "reserved 27");
    patched_header(G_OBS, 4, 0, 4, CS_ERR_VALUE, "node_id 0");
    for (i = 0; i < sizeof bad_len / sizeof bad_len[0]; i++) {
        patched_header((int)bad_len[i][0], 24, bad_len[i][1], 2, CS_ERR_LENGTH, "payload_len");
    }
}

static void test_lengths(void)
{
    int i;
    for (i = 0; i < G_COUNT; i++) {
        size_t n = golden_len[i];
        size_t len;
        for (len = 0; len < n; len++) {
            /* An exact-size copy, so that a checker sees any read past len. */
            uint8_t *f = (uint8_t *)malloc(len + 1u);
            CHECK(f != NULL);
            if (f == NULL) {
                return;
            }
            memcpy(f, golden[i], len);
            if (len < CS_HEADER_LEN) {
                expect_peek(f, len, CS_ERR_TRUNCATED, "short header");
                expect_decode(f, len, CS_ERR_TRUNCATED, "short header");
            } else {
                cs_header_t h;
                size_t frame_len = 0u;
                CHECK(cs_record_peek(f, len, &h, &frame_len) == CS_OK);
                CHECK(frame_len == n);
                expect_decode(f, len, CS_ERR_LENGTH, "truncated");
            }
            free(f);
        }
        {
            uint8_t longer[CS_FRAME_MAX + 1u];
            memset(longer, 0, sizeof longer);
            memcpy(longer, golden[i], n);
            expect_decode(longer, n + 1u, CS_ERR_LENGTH, "one byte too long");
        }
    }
}

static void test_bit_flips(void)
{
    int i;
    for (i = 0; i < G_COUNT; i++) {
        size_t n = golden_len[i];
        size_t bit;
        for (bit = 0; bit < 8u * n; bit++) {
            uint8_t f[CS_FRAME_MAX];
            cs_record_t r;
            cs_status_t got;
            size_t byte = bit / 8u;
            memcpy(f, golden[i], n);
            f[byte] ^= (uint8_t)(1u << (bit % 8u));
            memset(&r, 0xAA, sizeof r);
            got = cs_record_decode(f, n, key, &r);
            CHECK(got != CS_OK);
            CHECK(all_zero(&r, sizeof r));
            /* Payload and tag flips leave the header good, so the tag must be what catches them. */
            if (byte >= CS_HEADER_LEN) {
                CHECK(got == CS_ERR_AUTH);
            }
        }
    }
}

static void test_wrong_key_and_args(void)
{
    uint8_t other[CS_KEY_LEN];
    cs_record_t r;
    cs_header_t h;
    size_t n = 999u;
    int i;

    memcpy(other, key, sizeof other);
    other[31] ^= 0x80u;
    for (i = 0; i < G_COUNT; i++) {
        memset(&r, 0xAA, sizeof r);
        CHECK(cs_record_decode(golden[i], golden_len[i], other, &r) == CS_ERR_AUTH);
        CHECK(all_zero(&r, sizeof r));
    }
    memset(&r, 0xAA, sizeof r);
    CHECK(cs_record_decode(NULL, golden_len[0], key, &r) == CS_ERR_ARG);
    CHECK(all_zero(&r, sizeof r));
    memset(&r, 0xAA, sizeof r);
    CHECK(cs_record_decode(golden[0], golden_len[0], NULL, &r) == CS_ERR_ARG);
    CHECK(all_zero(&r, sizeof r));
    CHECK(cs_record_decode(golden[0], golden_len[0], key, NULL) == CS_ERR_ARG);
    CHECK(cs_record_peek(NULL, golden_len[0], &h, &n) == CS_ERR_ARG);
    CHECK(n == 0u);
    CHECK(cs_record_peek(golden[0], golden_len[0], NULL, &n) == CS_ERR_ARG);
    CHECK(cs_record_peek(golden[0], golden_len[0], &h, NULL) == CS_ERR_ARG);
}

/* ---- Random input ---- */

static uint32_t rng_state = 0x1D2C3B4Au;

static uint32_t rnd(void)
{
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 17;
    rng_state ^= rng_state << 5;
    return rng_state;
}

/* 100,000 unsealed buffers, half of them with a plausible header: none may be accepted. */
static void test_random_unsealed(void)
{
    uint32_t it;
    uint32_t reached_auth = 0u;
    for (it = 0; it < 100000u; it++) {
        size_t len = rnd() % (CS_FRAME_MAX + 9u);
        uint8_t *f;
        size_t j;
        cs_record_t r;
        cs_header_t h;
        size_t frame_len;
        cs_status_t got;

        if ((it & 1u) != 0u) {
            len = golden_len[(it >> 1) % G_COUNT];
        }
        f = (uint8_t *)malloc(len + (len == 0u ? 1u : 0u));
        CHECK(f != NULL);
        if (f == NULL) {
            return;
        }
        for (j = 0; j < len; j++) {
            f[j] = (uint8_t)rnd();
        }
        if ((it & 1u) != 0u) {
            const uint8_t *g = golden[(it >> 1) % G_COUNT];
            memcpy(f, g, 8u);
            memcpy(f + 24, g + 24, 4u);
        }
        (void)cs_record_peek(f, len, &h, &frame_len);
        got = cs_record_decode(f, len, key, &r);
        CHECK(got != CS_OK);
        if (got == CS_ERR_AUTH) {
            reached_auth++;
        }
        free(f);
    }
    CHECK(reached_auth >= 50000u);
}

/* Golden frames with random payload bytes, then sealed. Whatever is accepted must encode back to the very
 * same bytes: the decoder may not ignore or normalise anything. */
static void test_random_sealed(void)
{
    uint32_t it;
    uint32_t accepted = 0u;
    uint32_t rejected = 0u;
    for (it = 0; it < 100000u; it++) {
        int base = (int)(it % G_COUNT);
        size_t n = golden_len[base];
        size_t payload = n - CS_HEADER_LEN - CS_TAG_LEN;
        uint8_t f[CS_FRAME_MAX];
        cs_record_t r;
        uint32_t k;
        uint32_t edits = 1u + rnd() % 4u;
        cs_status_t got;

        memcpy(f, golden[base], n);
        for (k = 0; k < edits; k++) {
            size_t at = CS_HEADER_LEN + rnd() % payload;
            uint32_t how = rnd() % 3u;
            f[at] = (uint8_t)(how == 0u ? rnd() : (how == 1u ? f[at] ^ (1u << (rnd() % 8u)) : rnd() % 5u));
        }
        reseal(f, n);
        got = cs_record_decode(f, n, key, &r);
        if (got == CS_OK) {
            uint8_t out[CS_FRAME_MAX];
            size_t out_len = 0u;
            accepted++;
            CHECK(cs_record_encode(&r, key, out, sizeof out, &out_len) == CS_OK);
            CHECK(out_len == n);
            CHECK(memcmp(out, f, n) == 0);
        } else {
            rejected++;
            CHECK(got == CS_ERR_VALUE);
        }
    }
    CHECK(accepted > 1000u);
    CHECK(rejected > 1000u);
    printf("random sealed: %u accepted, %u rejected\n", (unsigned)accepted, (unsigned)rejected);
}

int main(void)
{
    load_golden();
    test_golden();
    test_encode_args();
    test_struct_rules();
    test_boundaries();
    test_wire_rules();
    test_wire_spare_entries();
    test_wire_header_rules();
    test_header_errors();
    test_lengths();
    test_bit_flips();
    test_wrong_key_and_args();
    test_random_unsealed();
    test_random_sealed();
    printf("cell_record_test: %d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
