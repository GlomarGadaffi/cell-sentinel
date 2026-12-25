/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Strict encoder and decoder for the records of cell_record.h. The rules live in the check_* functions,
 * which both directions use; the get_* functions add the rules that only exist on the wire (reserved bytes
 * and counts that must match the length). */
#include "cell_record.h"

#include <string.h>

#include "cr_wire.h"

#define PLMN_WIRE_LEN 6u
#define RANGE_WIRE_LEN 8u
#define REASON_WIRE_LEN 12u
#define OBS_PLMN_OFF 44u
#define SIB_BAND_MAX 63u

static bool all_zero(const uint8_t *p, size_t len)
{
    size_t i;
    for (i = 0u; i < len; i++) {
        if (p[i] != 0u) {
            return false;
        }
    }
    return true;
}

static bool xtal_ok(int32_t ppb)
{
    return ppb >= -CS_XTAL_LIMIT_PPB && ppb <= CS_XTAL_LIMIT_PPB;
}

static bool rat_ok(uint8_t rat)
{
    return rat == CS_RAT_LTE || rat == CS_RAT_NR;
}

static bool freq_ok(uint32_t khz)
{
    return khz >= 1u && khz <= CS_FREQ_MAX_KHZ;
}

static bool pci_ok(uint8_t rat, uint16_t pci)
{
    return pci <= (rat == CS_RAT_LTE ? CS_PCI_MAX_LTE : CS_PCI_MAX_NR);
}

static bool plmn_valid(const cs_plmn_t *p)
{
    if (p->mcc > 999u || p->mnc > 999u) {
        return false;
    }
    return p->mnc_digits == 3u || (p->mnc_digits == 2u && p->mnc < 100u);
}

static bool plmn_zero(const cs_plmn_t *p)
{
    return p->mcc == 0u && p->mnc == 0u && p->mnc_digits == 0u;
}

/* ---- Field rules ---- */

static bool check_obs_radio_lte(const cs_obs_t *o)
{
    if (o->layout > CS_LAYOUT_TDD_EXT || o->nr_scs_khz != 0u || o->nr_kssb != 0u || o->nr_coreset0 != 0u
        || o->nr_ss0 != 0u || o->nr_ssb != 0u) {
        return false;
    }
    if ((o->flags & CS_OBS_HAS_MIB) == 0u) {
        return o->nprb == 0u && o->ports == 0u && o->xtal_ppb == 0
               && (o->flags & (CS_OBS_PRECISE | CS_OBS_HAS_SIB1 | CS_OBS_BARRED)) == 0u;
    }
    if (o->nprb != 6u && o->nprb != 15u && o->nprb != 25u && o->nprb != 50u && o->nprb != 75u
        && o->nprb != 100u) {
        return false;
    }
    return o->ports == 1u || o->ports == 2u || o->ports == 4u;
}

static bool check_obs_sib1(const cs_obs_t *o)
{
    bool has_sib1 = (o->flags & CS_OBS_HAS_SIB1) != 0u;
    uint32_t used;
    uint32_t i;

    if (has_sib1) {
        if (o->nplmn < 1u || o->nplmn > CS_PLMN_MAX || o->cell_id > CS_CELL_ID_MAX) {
            return false;
        }
    } else if (o->sib_band != 0u || o->tac != 0u || o->nplmn != 0u || o->cell_id != 0u
               || (o->flags & CS_OBS_BARRED) != 0u) {
        return false;
    }
    used = o->nplmn;
    for (i = 0u; i < CS_PLMN_MAX; i++) {
        if (i < used ? !plmn_valid(&o->plmn[i]) : !plmn_zero(&o->plmn[i])) {
            return false;
        }
    }
    return true;
}

static bool check_obs_nr(const cs_obs_t *o)
{
    uint32_t i;

    if (o->layout != 0u || o->nprb != 0u || o->ports != 0u || o->xtal_ppb != 0 || o->sib_band != 0u
        || o->tac != 0u || o->nplmn != 0u || o->cell_id != 0u
        || (o->flags & (CS_OBS_HAS_SIB1 | CS_OBS_PRECISE | CS_OBS_SIB1_NO_MEM)) != 0u) {
        return false;
    }
    for (i = 0u; i < CS_PLMN_MAX; i++) {
        if (!plmn_zero(&o->plmn[i])) {
            return false;
        }
    }
    if ((o->flags & CS_OBS_HAS_MIB) == 0u) {
        return o->nr_scs_khz == 0u && o->nr_kssb == 0u && o->nr_coreset0 == 0u && o->nr_ss0 == 0u
               && o->nr_ssb == 0u && (o->flags & CS_OBS_BARRED) == 0u;
    }
    return (o->nr_scs_khz == 15u || o->nr_scs_khz == 30u) && o->nr_kssb <= 31u && o->nr_coreset0 <= 15u
           && o->nr_ss0 <= 15u && o->nr_ssb <= 63u;
}

static bool check_obs(const cs_obs_t *o)
{
    if (!rat_ok(o->rat) || !freq_ok(o->freq_khz) || !pci_ok(o->rat, o->pci)
        || (o->flags & ~(uint32_t)CS_OBS_FLAGS_ALL) != 0u || o->sib_band > SIB_BAND_MAX || !xtal_ok(o->xtal_ppb)) {
        return false;
    }
    if (o->rat == CS_RAT_NR) {
        return check_obs_nr(o);
    }
    return check_obs_radio_lte(o) && check_obs_sib1(o);
}

static bool check_coverage(const cs_coverage_t *c)
{
    uint32_t i;

    if (!rat_ok(c->rat) || (c->flags & ~(uint32_t)CS_COV_FLAGS_ALL) != 0u || c->nranges < 1u
        || c->nranges > CS_COV_RANGES_MAX || !xtal_ok(c->xtal_ppb)
        || (uint32_t)c->not_tunable + (uint32_t)c->no_capture > (uint32_t)c->points) {
        return false;
    }
    for (i = 0u; i < CS_COV_RANGES_MAX; i++) {
        const cs_range_t *r = &c->ranges[i];
        if (i < c->nranges) {
            if (!freq_ok(r->lo_khz) || !freq_ok(r->hi_khz) || r->lo_khz > r->hi_khz) {
                return false;
            }
        } else if (r->lo_khz != 0u || r->hi_khz != 0u) {
            return false;
        }
    }
    return true;
}

static bool check_heartbeat(const cs_heartbeat_t *h)
{
    bool ended = false;
    uint32_t i;

    if ((h->flags & ~(uint32_t)CS_HB_FLAGS_ALL) != 0u || h->rules_cells > h->rules_cells_max
        || !xtal_ok(h->xtal_ppb)) {
        return false;
    }
    for (i = 0u; i < CS_HB_FW_LEN; i++) {
        uint8_t ch = (uint8_t)h->fw_build[i];
        if (ch == 0u) {
            ended = true;
        } else if (ended || ch < 0x20u || ch > 0x7Eu) {
            return false;
        }
    }
    return true;
}

static uint32_t reasons_listed(uint32_t mask)
{
    uint32_t n = 0u;
    uint32_t i;
    for (i = 0u; i < CS_RSN_COUNT; i++) {
        n += (mask >> i) & 1u;
    }
    return n < CS_EVENT_REASONS_MAX ? n : CS_EVENT_REASONS_MAX;
}

static bool check_event(const cs_event_t *e)
{
    uint32_t previous = 0u;
    uint32_t i;

    if (!rat_ok(e->rat) || !freq_ok(e->freq_khz) || !pci_ok(e->rat, e->pci)
        || (e->flags & ~(uint32_t)CS_EVT_UNUSUAL) != 0u || e->reason_mask == 0u
        || (e->reason_mask >> CS_RSN_COUNT) != 0u || e->nreasons != reasons_listed(e->reason_mask)) {
        return false;
    }
    for (i = 0u; i < CS_EVENT_REASONS_MAX; i++) {
        const cs_reason_t *r = &e->reasons[i];
        if (i < e->nreasons) {
            if (r->code <= previous || r->code > CS_RSN_COUNT
                || ((e->reason_mask >> (r->code - 1u)) & 1u) == 0u) {
                return false;
            }
            previous = r->code;
        } else if (r->code != 0u || r->points != 0u || r->observed != 0 || r->expected != 0) {
            return false;
        }
    }
    if (e->plmn.mnc_digits == 0u) {
        return e->tac == 0u && e->plmn.mcc == 0u && e->plmn.mnc == 0u && e->cell_id == 0u;
    }
    return plmn_valid(&e->plmn) && e->cell_id <= CS_CELL_ID_MAX;
}

static bool type_ok(uint8_t type)
{
    return type >= (uint8_t)CS_REC_OBSERVATION && type <= (uint8_t)CS_REC_ACK;
}

static bool check_record(const cs_record_t *rec)
{
    const cs_header_t *h = &rec->hdr;

    if (h->node_id == 0u) {
        return false;
    }
    if (h->type == (uint8_t)CS_REC_ACK) {
        if (h->boot_id != 0u || h->seq != 0u || h->uptime_ms != 0u) {
            return false;
        }
    } else if (h->boot_id == 0u) {
        return false;
    }
    switch (h->type) {
    case CS_REC_OBSERVATION:
        return check_obs(&rec->u.obs);
    case CS_REC_COVERAGE:
        return check_coverage(&rec->u.coverage);
    case CS_REC_HEARTBEAT:
        return check_heartbeat(&rec->u.heartbeat);
    case CS_REC_EVENT:
        return check_event(&rec->u.event);
    case CS_REC_ACK:
        return rec->u.ack.boot_id != 0u;
    default:
        return false;
    }
}

/* ---- Lengths ---- */

/* Is len = fixed + n * step with 1 <= n <= max_n? */
static bool len_in_steps(uint32_t len, uint32_t fixed, uint32_t step, uint32_t max_n)
{
    return len >= fixed + step && len <= fixed + max_n * step && (len - fixed) % step == 0u;
}

static bool payload_len_ok(uint8_t type, uint32_t len)
{
    switch (type) {
    case CS_REC_OBSERVATION:
        return len == CS_OBS_LEN;
    case CS_REC_COVERAGE:
        return len_in_steps(len, CS_COVERAGE_FIXED_LEN, RANGE_WIRE_LEN, CS_COV_RANGES_MAX);
    case CS_REC_HEARTBEAT:
        return len == CS_HEARTBEAT_LEN;
    case CS_REC_EVENT:
        return len_in_steps(len, CS_EVENT_FIXED_LEN, REASON_WIRE_LEN, CS_EVENT_REASONS_MAX);
    case CS_REC_ACK:
        return len == CS_ACK_LEN;
    default:
        return false;
    }
}

/* rec has passed check_record, so the counts are in range. */
static uint32_t payload_len_of(const cs_record_t *rec)
{
    switch (rec->hdr.type) {
    case CS_REC_OBSERVATION:
        return CS_OBS_LEN;
    case CS_REC_COVERAGE:
        return CS_COVERAGE_FIXED_LEN + (uint32_t)rec->u.coverage.nranges * RANGE_WIRE_LEN;
    case CS_REC_HEARTBEAT:
        return CS_HEARTBEAT_LEN;
    case CS_REC_EVENT:
        return CS_EVENT_FIXED_LEN + (uint32_t)rec->u.event.nreasons * REASON_WIRE_LEN;
    default:
        return CS_ACK_LEN;
    }
}

/* ---- Serialise. The payload area is zeroed first, which writes every reserved byte. ---- */

static void put_obs(uint8_t *p, const cs_obs_t *o)
{
    uint32_t i;

    cr_put32(p + 0, o->scan_id);
    cr_put32(p + 4, o->freq_khz);
    cr_put16(p + 8, o->pci);
    p[10] = o->rat;
    p[11] = o->layout;
    cr_put16(p + 12, o->flags);
    p[14] = o->nprb;
    p[15] = o->ports;
    p[16] = o->rx_gain;
    p[17] = o->sib_band;
    cr_put16(p + 18, (uint16_t)o->signal_cdb);
    cr_put16(p + 20, (uint16_t)o->snr_cdb);
    cr_put32(p + 24, (uint32_t)o->cfo_hz);
    cr_put32(p + 28, (uint32_t)o->xtal_ppb);
    cr_put16(p + 32, o->tac);
    p[34] = o->nplmn;
    p[35] = o->nr_scs_khz;
    cr_put32(p + 36, o->cell_id);
    p[40] = o->nr_kssb;
    p[41] = o->nr_coreset0;
    p[42] = o->nr_ss0;
    p[43] = o->nr_ssb;
    for (i = 0u; i < CS_PLMN_MAX; i++) {
        uint8_t *q = p + OBS_PLMN_OFF + i * PLMN_WIRE_LEN;
        cr_put16(q + 0, o->plmn[i].mcc);
        cr_put16(q + 2, o->plmn[i].mnc);
        q[4] = o->plmn[i].mnc_digits;
    }
}

static void put_coverage(uint8_t *p, const cs_coverage_t *c)
{
    uint32_t i;

    cr_put32(p + 0, c->scan_id);
    cr_put64(p + 4, c->start_uptime_ms);
    cr_put32(p + 12, c->duration_ms);
    cr_put32(p + 16, (uint32_t)c->xtal_ppb);
    cr_put16(p + 20, c->points);
    cr_put16(p + 22, c->not_tunable);
    cr_put16(p + 24, c->no_capture);
    cr_put16(p + 26, c->cells);
    p[28] = c->rat;
    p[29] = c->flags;
    p[30] = c->rx_gain;
    p[31] = c->nranges;
    for (i = 0u; i < c->nranges && i < CS_COV_RANGES_MAX; i++) {
        uint8_t *q = p + CS_COVERAGE_FIXED_LEN + i * RANGE_WIRE_LEN;
        cr_put32(q + 0, c->ranges[i].lo_khz);
        cr_put32(q + 4, c->ranges[i].hi_khz);
    }
}

static void put_heartbeat(uint8_t *p, const cs_heartbeat_t *h)
{
    p[0] = h->reset_reason;
    p[1] = h->flags;
    cr_put32(p + 4, (uint32_t)h->xtal_ppb);
    cr_put32(p + 8, h->free_heap);
    cr_put32(p + 12, h->min_free_stack);
    cr_put32(p + 16, h->ring_dropped);
    cr_put32(p + 20, h->scans);
    cr_put32(p + 24, h->capture_failures);
    cr_put16(p + 28, h->rules_cells);
    cr_put16(p + 30, h->rules_cells_max);
    cr_put32(p + 32, h->events_dropped);
    memcpy(p + 36, h->fw_build, CS_HB_FW_LEN);
}

static void put_event(uint8_t *p, const cs_event_t *e)
{
    uint32_t i;

    cr_put32(p + 0, e->scan_id);
    cr_put32(p + 4, e->freq_khz);
    cr_put16(p + 8, e->pci);
    p[10] = e->rat;
    p[11] = e->flags;
    cr_put16(p + 12, e->score);
    p[14] = e->nreasons;
    cr_put32(p + 16, e->reason_mask);
    cr_put16(p + 20, e->tac);
    cr_put16(p + 22, e->plmn.mcc);
    cr_put16(p + 24, e->plmn.mnc);
    p[26] = e->plmn.mnc_digits;
    cr_put32(p + 28, e->cell_id);
    cr_put16(p + 32, (uint16_t)e->signal_cdb);
    for (i = 0u; i < e->nreasons && i < CS_EVENT_REASONS_MAX; i++) {
        uint8_t *q = p + CS_EVENT_FIXED_LEN + i * REASON_WIRE_LEN;
        q[0] = e->reasons[i].code;
        q[1] = e->reasons[i].points;
        cr_put32(q + 4, (uint32_t)e->reasons[i].observed);
        cr_put32(q + 8, (uint32_t)e->reasons[i].expected);
    }
}

static void put_payload(uint8_t *p, const cs_record_t *rec)
{
    switch (rec->hdr.type) {
    case CS_REC_OBSERVATION:
        put_obs(p, &rec->u.obs);
        break;
    case CS_REC_COVERAGE:
        put_coverage(p, &rec->u.coverage);
        break;
    case CS_REC_HEARTBEAT:
        put_heartbeat(p, &rec->u.heartbeat);
        break;
    case CS_REC_EVENT:
        put_event(p, &rec->u.event);
        break;
    default:
        cr_put32(p + 0, rec->u.ack.boot_id);
        cr_put32(p + 4, rec->u.ack.seq);
        break;
    }
}

/* ---- Parse. len has passed payload_len_ok. false: a reserved byte is set or a count is wrong. ---- */

static bool get_obs(const uint8_t *p, cs_obs_t *o)
{
    uint32_t i;

    o->scan_id = cr_get32(p + 0);
    o->freq_khz = cr_get32(p + 4);
    o->pci = cr_get16(p + 8);
    o->rat = p[10];
    o->layout = p[11];
    o->flags = cr_get16(p + 12);
    o->nprb = p[14];
    o->ports = p[15];
    o->rx_gain = p[16];
    o->sib_band = p[17];
    o->signal_cdb = cr_get_s16(p + 18);
    o->snr_cdb = cr_get_s16(p + 20);
    o->cfo_hz = cr_get_s32(p + 24);
    o->xtal_ppb = cr_get_s32(p + 28);
    o->tac = cr_get16(p + 32);
    o->nplmn = p[34];
    o->nr_scs_khz = p[35];
    o->cell_id = cr_get32(p + 36);
    o->nr_kssb = p[40];
    o->nr_coreset0 = p[41];
    o->nr_ss0 = p[42];
    o->nr_ssb = p[43];
    if (!all_zero(p + 22, 2u)) {
        return false;
    }
    for (i = 0u; i < CS_PLMN_MAX; i++) {
        const uint8_t *q = p + OBS_PLMN_OFF + i * PLMN_WIRE_LEN;
        o->plmn[i].mcc = cr_get16(q + 0);
        o->plmn[i].mnc = cr_get16(q + 2);
        o->plmn[i].mnc_digits = q[4];
        if (q[5] != 0u) {
            return false;
        }
    }
    return true;
}

static bool get_coverage(const uint8_t *p, uint32_t len, cs_coverage_t *c)
{
    uint32_t n = (len - CS_COVERAGE_FIXED_LEN) / RANGE_WIRE_LEN;
    uint32_t i;

    c->scan_id = cr_get32(p + 0);
    c->start_uptime_ms = cr_get64(p + 4);
    c->duration_ms = cr_get32(p + 12);
    c->xtal_ppb = cr_get_s32(p + 16);
    c->points = cr_get16(p + 20);
    c->not_tunable = cr_get16(p + 22);
    c->no_capture = cr_get16(p + 24);
    c->cells = cr_get16(p + 26);
    c->rat = p[28];
    c->flags = p[29];
    c->rx_gain = p[30];
    c->nranges = p[31];
    if ((uint32_t)c->nranges != n) {
        return false;
    }
    for (i = 0u; i < n && i < CS_COV_RANGES_MAX; i++) {
        const uint8_t *q = p + CS_COVERAGE_FIXED_LEN + i * RANGE_WIRE_LEN;
        c->ranges[i].lo_khz = cr_get32(q + 0);
        c->ranges[i].hi_khz = cr_get32(q + 4);
    }
    return true;
}

static bool get_heartbeat(const uint8_t *p, cs_heartbeat_t *h)
{
    h->reset_reason = p[0];
    h->flags = p[1];
    h->xtal_ppb = cr_get_s32(p + 4);
    h->free_heap = cr_get32(p + 8);
    h->min_free_stack = cr_get32(p + 12);
    h->ring_dropped = cr_get32(p + 16);
    h->scans = cr_get32(p + 20);
    h->capture_failures = cr_get32(p + 24);
    h->rules_cells = cr_get16(p + 28);
    h->rules_cells_max = cr_get16(p + 30);
    h->events_dropped = cr_get32(p + 32);
    memcpy(h->fw_build, p + 36, CS_HB_FW_LEN);
    return all_zero(p + 2, 2u);
}

static bool get_event(const uint8_t *p, uint32_t len, cs_event_t *e)
{
    uint32_t n = (len - CS_EVENT_FIXED_LEN) / REASON_WIRE_LEN;
    uint32_t i;

    e->scan_id = cr_get32(p + 0);
    e->freq_khz = cr_get32(p + 4);
    e->pci = cr_get16(p + 8);
    e->rat = p[10];
    e->flags = p[11];
    e->score = cr_get16(p + 12);
    e->nreasons = p[14];
    e->reason_mask = cr_get32(p + 16);
    e->tac = cr_get16(p + 20);
    e->plmn.mcc = cr_get16(p + 22);
    e->plmn.mnc = cr_get16(p + 24);
    e->plmn.mnc_digits = p[26];
    e->cell_id = cr_get32(p + 28);
    e->signal_cdb = cr_get_s16(p + 32);
    if (p[15] != 0u || p[27] != 0u || !all_zero(p + 34, 2u) || (uint32_t)e->nreasons != n) {
        return false;
    }
    for (i = 0u; i < n && i < CS_EVENT_REASONS_MAX; i++) {
        const uint8_t *q = p + CS_EVENT_FIXED_LEN + i * REASON_WIRE_LEN;
        e->reasons[i].code = q[0];
        e->reasons[i].points = q[1];
        e->reasons[i].observed = cr_get_s32(q + 4);
        e->reasons[i].expected = cr_get_s32(q + 8);
        if (!all_zero(q + 2, 2u)) {
            return false;
        }
    }
    return true;
}

static bool get_payload(const uint8_t *p, uint32_t len, cs_record_t *rec)
{
    switch (rec->hdr.type) {
    case CS_REC_OBSERVATION:
        return get_obs(p, &rec->u.obs);
    case CS_REC_COVERAGE:
        return get_coverage(p, len, &rec->u.coverage);
    case CS_REC_HEARTBEAT:
        return get_heartbeat(p, &rec->u.heartbeat);
    case CS_REC_EVENT:
        return get_event(p, len, &rec->u.event);
    default:
        rec->u.ack.boot_id = cr_get32(p + 0);
        rec->u.ack.seq = cr_get32(p + 4);
        return true;
    }
}

/* The header checks that need no key. hdr and payload_len are written only on CS_OK. */
static cs_status_t parse_header(const uint8_t *buf, size_t len, cs_header_t *hdr, uint32_t *payload_len)
{
    uint32_t plen;

    if (len < CS_HEADER_LEN) {
        return CS_ERR_TRUNCATED;
    }
    if (cr_get16(buf + 0) != CS_MAGIC) {
        return CS_ERR_MAGIC;
    }
    if (buf[2] != CS_VERSION) {
        return CS_ERR_VERSION;
    }
    if (!type_ok(buf[3])) {
        return CS_ERR_TYPE;
    }
    if (!all_zero(buf + 26, 2u) || cr_get32(buf + 4) == 0u) {
        return CS_ERR_VALUE;
    }
    plen = cr_get16(buf + 24);
    if (!payload_len_ok(buf[3], plen)) {
        return CS_ERR_LENGTH;
    }
    hdr->type = buf[3];
    hdr->node_id = cr_get32(buf + 4);
    hdr->boot_id = cr_get32(buf + 8);
    hdr->seq = cr_get32(buf + 12);
    hdr->uptime_ms = cr_get64(buf + 16);
    *payload_len = plen;
    return CS_OK;
}

/* Time does not depend on where the first difference is. */
static bool tag_matches(const uint8_t *a, const uint8_t *b)
{
    uint32_t diff = 0u;
    uint32_t i;
    for (i = 0u; i < CS_TAG_LEN; i++) {
        diff |= (uint32_t)(a[i] ^ b[i]);
    }
    return diff == 0u;
}

static cs_status_t encode_fail(cs_status_t status, uint8_t *out, size_t cap)
{
    if (out != NULL) {
        memset(out, 0, cap < CS_FRAME_MAX ? cap : CS_FRAME_MAX);
    }
    return status;
}

cs_status_t cs_record_encode(const cs_record_t *rec, const uint8_t key[CS_KEY_LEN], uint8_t *out, size_t cap,
                             size_t *out_len)
{
    uint8_t mac[CS_SHA256_LEN];
    uint32_t plen;
    size_t body_len;
    cs_status_t status;

    if (out_len != NULL) {
        *out_len = 0u;
    }
    if (rec == NULL || key == NULL || out == NULL || out_len == NULL || cap == 0u) {
        return encode_fail(CS_ERR_ARG, out, cap);
    }
    if (!type_ok(rec->hdr.type)) {
        return encode_fail(CS_ERR_TYPE, out, cap);
    }
    if (!check_record(rec)) {
        return encode_fail(CS_ERR_VALUE, out, cap);
    }
    plen = payload_len_of(rec);
    body_len = (size_t)CS_HEADER_LEN + plen;
    if (cap < body_len + CS_TAG_LEN) {
        return encode_fail(CS_ERR_SPACE, out, cap);
    }

    memset(out, 0, body_len);
    cr_put16(out + 0, CS_MAGIC);
    out[2] = CS_VERSION;
    out[3] = rec->hdr.type;
    cr_put32(out + 4, rec->hdr.node_id);
    cr_put32(out + 8, rec->hdr.boot_id);
    cr_put32(out + 12, rec->hdr.seq);
    cr_put64(out + 16, rec->hdr.uptime_ms);
    cr_put16(out + 24, (uint16_t)plen);
    put_payload(out + CS_HEADER_LEN, rec);

    status = cs_hmac_sha256(key, CS_KEY_LEN, out, body_len, mac);
    if (status != CS_OK) {
        return encode_fail(status, out, cap);
    }
    memcpy(out + body_len, mac, CS_TAG_LEN);
    *out_len = body_len + CS_TAG_LEN;
    return CS_OK;
}

cs_status_t cs_record_peek(const uint8_t *buf, size_t len, cs_header_t *hdr, size_t *frame_len)
{
    uint32_t plen = 0u;
    cs_status_t status;

    if (hdr != NULL) {
        memset(hdr, 0, sizeof *hdr);
    }
    if (frame_len != NULL) {
        *frame_len = 0u;
    }
    if (buf == NULL || hdr == NULL || frame_len == NULL) {
        return CS_ERR_ARG;
    }
    status = parse_header(buf, len, hdr, &plen);
    if (status == CS_OK) {
        *frame_len = (size_t)CS_HEADER_LEN + plen + CS_TAG_LEN;
    }
    return status;
}

cs_status_t cs_record_decode(const uint8_t *buf, size_t len, const uint8_t key[CS_KEY_LEN], cs_record_t *out)
{
    cs_header_t hdr;
    uint8_t mac[CS_SHA256_LEN];
    uint32_t plen = 0u;
    size_t body_len;
    cs_status_t status;

    if (out != NULL) {
        memset(out, 0, sizeof *out);
    }
    if (buf == NULL || key == NULL || out == NULL) {
        return CS_ERR_ARG;
    }
    status = parse_header(buf, len, &hdr, &plen);
    if (status != CS_OK) {
        return status;
    }
    body_len = (size_t)CS_HEADER_LEN + plen;
    if (len != body_len + CS_TAG_LEN) {
        return CS_ERR_LENGTH;
    }
    status = cs_hmac_sha256(key, CS_KEY_LEN, buf, body_len, mac);
    if (status != CS_OK) {
        return status;
    }
    if (!tag_matches(mac, buf + body_len)) {
        return CS_ERR_AUTH;
    }
    out->hdr = hdr;
    if (!get_payload(buf + CS_HEADER_LEN, plen, out) || !check_record(out)) {
        memset(out, 0, sizeof *out);
        return CS_ERR_VALUE;
    }
    return CS_OK;
}
