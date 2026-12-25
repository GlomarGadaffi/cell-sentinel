/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include <string.h>

#include "sf_scan.h"

#define PPB_LIMIT CS_XTAL_LIMIT_PPB

/* x * scale rounded and clamped to [lo, hi]; 0 for NaN. */
static int32_t scaled(float x, float scale, int32_t lo, int32_t hi)
{
    const double v = (double)x * (double)scale;
    if (v != v) {
        return 0;
    }
    if (v >= (double)hi) {
        return hi;
    }
    if (v <= (double)lo) {
        return lo;
    }
    return (int32_t)(v < 0.0 ? v - 0.5 : v + 0.5);
}

static bool in_range(int32_t v, int32_t lo, int32_t hi)
{
    return v >= lo && v <= hi;
}

/* The fields every observation has. */
static cs_status_t obs_common(cs_obs_t *out, int32_t khz, int32_t pci, int32_t pci_max, uint32_t scan_id,
                              uint8_t rx_gain, float signal_db, float snr_db, float cfo_hz)
{
    if (khz < 1 || (uint32_t)khz > CS_FREQ_MAX_KHZ || !in_range(pci, 0, pci_max)) {
        return CS_ERR_VALUE;
    }
    out->scan_id = scan_id;
    out->freq_khz = (uint32_t)khz;
    out->pci = (uint16_t)pci;
    out->rx_gain = rx_gain;
    out->signal_cdb = (int16_t)scaled(signal_db, 100.0f, INT16_MIN, INT16_MAX);
    out->snr_cdb = (int16_t)scaled(snr_db, 100.0f, INT16_MIN, INT16_MAX);
    out->cfo_hz = scaled(cfo_hz, 1.0f, -2000000000, 2000000000);
    return CS_OK;
}

static bool nprb_ok(int32_t n)
{
    return n == 6 || n == 15 || n == 25 || n == 50 || n == 75 || n == 100;
}

/* sib1.c's digits() takes any nibble, so the transmitter decides whether an entry is in range. */
static bool plmn_ok(const sf_lte_cell_t *in, int32_t i)
{
    const int32_t digits = in->plmn[i].mnc_digits;
    return in_range(in->plmn[i].mcc, 0, 999) && in_range(digits, 2, 3) &&
           in_range(in->plmn[i].mnc, 0, digits == 2 ? 99 : 999);
}

/* A SIB1 counts with at least one good PLMN entry: a record with HAS_SIB1 cannot carry none. */
static bool sib1_ok(const sf_lte_cell_t *in)
{
    if (!in->sib1 || !in_range(in->nplmn, 1, SF_CELL_PLMN_MAX) || in->tac > 0xFFFFu || in->cell_id > CS_CELL_ID_MAX) {
        return false;
    }
    for (int32_t i = 0; i < in->nplmn; i++) {
        if (plmn_ok(in, i)) {
            return true;
        }
    }
    return false;
}

static void sib1_fields(const sf_lte_cell_t *in, cs_obs_t *out)
{
    out->flags |= CS_OBS_HAS_SIB1;
    if (in->barred) {
        out->flags |= CS_OBS_BARRED;
    }
    out->sib_band = in_range(in->band, 0, 63) ? (uint8_t)in->band : 0u;
    out->tac = (uint16_t)in->tac;
    out->cell_id = in->cell_id;
    for (int32_t i = 0; i < in->nplmn; i++) { /* the good entries, in order */
        if (plmn_ok(in, i)) {
            out->plmn[out->nplmn].mcc = (uint16_t)in->plmn[i].mcc;
            out->plmn[out->nplmn].mnc = (uint16_t)in->plmn[i].mnc;
            out->plmn[out->nplmn].mnc_digits = (uint8_t)in->plmn[i].mnc_digits;
            out->nplmn++;
        }
    }
}

cs_status_t sf_obs_from_lte(const sf_lte_cell_t *in, uint32_t scan_id, uint8_t rx_gain, cs_obs_t *out)
{
    if (out != NULL) {
        memset(out, 0, sizeof(*out));
    }
    if (in == NULL || out == NULL) {
        return CS_ERR_ARG;
    }
    if (!in_range(in->layout, (int32_t)CS_LAYOUT_FDD, (int32_t)CS_LAYOUT_TDD_EXT)) {
        return CS_ERR_VALUE;
    }
    const cs_status_t st = obs_common(out, in->khz, in->pci, (int32_t)CS_PCI_MAX_LTE, scan_id, rx_gain,
                                      in->signal_db, in->snr_db, in->cfo_hz);
    if (st != CS_OK) {
        memset(out, 0, sizeof(*out));
        return st;
    }
    out->rat = CS_RAT_LTE;
    out->layout = (uint8_t)in->layout;
    if (in->weak) {
        out->flags |= CS_OBS_WEAK;
    }
    if (in->sib1_no_mem) {
        out->flags |= CS_OBS_SIB1_NO_MEM;
    }
    /* The scanner reads a MIB only on FDD normal CP (scan.c:375). */
    if (in->layout != (int32_t)CS_LAYOUT_FDD || !nprb_ok(in->nprb) ||
        !(in->ports == 1 || in->ports == 2 || in->ports == 4)) {
        return CS_OK;
    }
    out->flags |= CS_OBS_HAS_MIB;
    out->nprb = (uint8_t)in->nprb;
    out->ports = (uint8_t)in->ports;
    if (in_range(in->ppb, -PPB_LIMIT, PPB_LIMIT)) {
        out->xtal_ppb = in->ppb;
        if (in->xtal_ok) {
            out->flags |= CS_OBS_PRECISE;
        }
    }
    if (sib1_ok(in)) {
        sib1_fields(in, out);
    }
    return CS_OK;
}

cs_status_t sf_obs_from_nr(const sf_nr_cell_t *in, uint32_t scan_id, uint8_t rx_gain, cs_obs_t *out)
{
    if (out != NULL) {
        memset(out, 0, sizeof(*out));
    }
    if (in == NULL || out == NULL) {
        return CS_ERR_ARG;
    }
    const cs_status_t st = obs_common(out, in->khz, in->pci, (int32_t)CS_PCI_MAX_NR, scan_id, rx_gain, in->signal_db,
                                      in->snr_db, in->cfo_hz);
    if (st != CS_OK) {
        memset(out, 0, sizeof(*out));
        return st;
    }
    out->rat = CS_RAT_NR;
    if (!in->mib || (in->scs != 15 && in->scs != 30) || !in_range(in->kssb, 0, 31) || !in_range(in->coreset0, 0, 15) ||
        !in_range(in->ss0, 0, 15) || !in_range(in->ssb, 0, 63)) {
        return CS_OK;
    }
    out->flags |= CS_OBS_HAS_MIB;
    if (in->barred) {
        out->flags |= CS_OBS_BARRED;
    }
    out->nr_scs_khz = (uint8_t)in->scs;
    out->nr_kssb = (uint8_t)in->kssb;
    out->nr_coreset0 = (uint8_t)in->coreset0;
    out->nr_ss0 = (uint8_t)in->ss0;
    out->nr_ssb = (uint8_t)in->ssb;
    return CS_OK;
}

bool sf_scan_resume(uint32_t found, uint32_t cells_max, uint32_t highest_khz, uint32_t lo_khz, uint32_t hi_khz,
                    uint32_t *next_lo_khz)
{
    if (next_lo_khz == NULL || found < cells_max || highest_khz <= lo_khz || highest_khz > hi_khz) {
        return false;
    }
    *next_lo_khz = highest_khz;
    return true;
}

cs_status_t sf_stats_reset(sf_stats_t *s)
{
    if (s == NULL) {
        return CS_ERR_ARG;
    }
    memset(s, 0, sizeof(*s));
    s->rat = CS_RAT_LTE;
    return CS_OK;
}

cs_status_t sf_stats_begin(sf_stats_t *s, uint8_t rat)
{
    if (s == NULL || (rat != CS_RAT_LTE && rat != CS_RAT_NR)) {
        return CS_ERR_ARG;
    }
    s->rat = rat;
    s->ok = 0;
    s->fail = 0;
    s->searching = false;
    s->tunes = 0;
    s->not_tunable = 0;
    s->no_capture = 0;
    return CS_OK;
}

void sf_stats_tune(sf_stats_t *s, bool ok)
{
    if (s == NULL) {
        return;
    }
    if (s->tunes < UINT16_MAX) {
        s->tunes++;
    }
    if (!ok && s->not_tunable < UINT16_MAX) {
        s->not_tunable++;
    }
    s->ok = 0;
    s->fail = 0;
    s->searching = ok;
}

void sf_stats_capture(sf_stats_t *s, bool ok)
{
    if (s == NULL) {
        return;
    }
    if (!ok && s->capture_failures < UINT32_MAX) {
        s->capture_failures++;
    }
    if (!s->searching) {
        return;
    }
    if (ok) {
        if (s->rat == CS_RAT_LTE && ++s->ok >= SF_PSS_ROUND) {
            s->searching = false; /* the PSS round is complete */
        }
    } else if (++s->fail >= SF_CAPTURE_FAIL_LIMIT) {
        s->searching = false;
        if (s->no_capture < UINT16_MAX) {
            s->no_capture++;
        }
    }
}

cs_status_t sf_cov_begin(sf_cov_t *c, uint32_t scan_id, uint8_t rat, uint64_t now_ms)
{
    if (c == NULL || (rat != CS_RAT_LTE && rat != CS_RAT_NR)) {
        return CS_ERR_ARG;
    }
    memset(c, 0, sizeof(*c));
    c->scan_id = scan_id;
    c->rat = rat;
    c->start_ms = now_ms;
    return CS_OK;
}

cs_status_t sf_cov_add(sf_cov_t *c, const sf_cov_part_t *part)
{
    if (c == NULL || part == NULL || part->range.lo_khz == 0u || part->range.lo_khz > part->range.hi_khz ||
        part->range.hi_khz > CS_FREQ_MAX_KHZ) {
        return CS_ERR_ARG;
    }
    if (c->n >= SF_COV_PARTS) {
        return CS_ERR_SPACE;
    }
    c->part[c->n++] = *part;
    return CS_OK;
}

static uint16_t add16(uint16_t a, uint16_t b)
{
    const uint32_t sum = (uint32_t)a + b;
    return sum > UINT16_MAX ? (uint16_t)UINT16_MAX : (uint16_t)sum;
}

cs_status_t sf_cov_record(const sf_cov_t *c, uint8_t chunk, uint64_t now_ms, int32_t xtal_ppb, bool xtal_known,
                          uint8_t rx_gain, cs_coverage_t *out)
{
    if (out != NULL) {
        memset(out, 0, sizeof(*out));
    }
    if (c == NULL || out == NULL || c->n > SF_COV_PARTS) {
        return CS_ERR_ARG;
    }
    const uint32_t first = (uint32_t)chunk * CS_COV_RANGES_MAX;
    if (first >= c->n) {
        return CS_ERR_EMPTY;
    }
    out->scan_id = c->scan_id;
    out->rat = c->rat;
    out->start_uptime_ms = c->start_ms;
    const uint64_t took = now_ms > c->start_ms ? now_ms - c->start_ms : 0u;
    out->duration_ms = took > UINT32_MAX ? UINT32_MAX : (uint32_t)took;
    if (xtal_ppb < -PPB_LIMIT) {
        out->xtal_ppb = -PPB_LIMIT;
    } else if (xtal_ppb > PPB_LIMIT) {
        out->xtal_ppb = PPB_LIMIT;
    } else {
        out->xtal_ppb = xtal_ppb;
    }
    out->rx_gain = rx_gain;
    out->flags = xtal_known ? (uint8_t)CS_COV_XTAL_KNOWN : 0u;
    for (uint32_t i = first; i < c->n && out->nranges < CS_COV_RANGES_MAX; i++) {
        const sf_cov_part_t *p = &c->part[i];
        out->ranges[out->nranges++] = p->range;
        out->points = add16(out->points, p->points);
        out->not_tunable = add16(out->not_tunable, p->not_tunable);
        out->no_capture = add16(out->no_capture, p->no_capture);
        out->cells = add16(out->cells, p->cells);
        out->flags |= (uint8_t)(p->flags & (CS_COV_STOPPED_EARLY | CS_COV_TABLE_FULL));
    }
    /* the strict rule not_tunable + no_capture <= points */
    if (out->not_tunable > out->points) {
        out->not_tunable = out->points;
    }
    if (out->no_capture > out->points - out->not_tunable) {
        out->no_capture = (uint16_t)(out->points - out->not_tunable);
    }
    return CS_OK;
}
