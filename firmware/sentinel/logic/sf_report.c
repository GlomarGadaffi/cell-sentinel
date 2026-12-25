/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "sf_report.h"

/* A line being built; once something does not fit, bad stays set. */
typedef struct {
    char *buf;
    size_t cap;
    size_t at;
    bool bad;
} text_t;

#if defined(__GNUC__)
__attribute__((format(printf, 2, 3)))
#endif
static void put(text_t *t, const char *fmt, ...)
{
    va_list ap;
    if (t->bad) {
        return;
    }
    va_start(ap, fmt);
    const int n = vsnprintf(t->buf + t->at, t->cap - t->at, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= t->cap - t->at) {
        t->bad = true;
        return;
    }
    t->at += (size_t)n;
}

static cs_status_t text_begin(text_t *t, char *buf, size_t cap, size_t *len)
{
    if (len != NULL) {
        *len = 0;
    }
    if (buf == NULL || len == NULL || cap == 0u) {
        return CS_ERR_ARG;
    }
    t->buf = buf;
    t->cap = cap;
    t->at = 0;
    t->bad = false;
    buf[0] = '\0';
    return CS_OK;
}

static cs_status_t text_end(const text_t *t, size_t *len)
{
    if (t->bad) {
        t->buf[0] = '\0';
        return CS_ERR_SPACE;
    }
    *len = t->at;
    return CS_OK;
}

static const char *rat_name(uint8_t rat)
{
    return rat == CS_RAT_NR ? "nr" : "lte";
}

static const char *truth(bool b)
{
    return b ? "true" : "false";
}

cs_status_t sf_json_obs(const cs_obs_t *o, uint64_t ms, char *buf, size_t cap, size_t *len)
{
    text_t t;
    const cs_status_t st = text_begin(&t, buf, cap, len);
    if (st != CS_OK) {
        return st;
    }
    if (o == NULL || o->nplmn > CS_PLMN_MAX) {
        return CS_ERR_ARG;
    }
    put(&t, "CSJ {\"t\":\"obs\",\"ms\":%llu,\"scan_id\":%lu,\"rat\":\"%s\",\"freq_khz\":%lu,\"pci\":%u,\"layout\":%u",
        (unsigned long long)ms, (unsigned long)o->scan_id, rat_name(o->rat), (unsigned long)o->freq_khz,
        (unsigned)o->pci, (unsigned)o->layout);
    put(&t, ",\"mib\":%s,\"sib1\":%s,\"precise\":%s", truth((o->flags & CS_OBS_HAS_MIB) != 0u),
        truth((o->flags & CS_OBS_HAS_SIB1) != 0u), truth((o->flags & CS_OBS_PRECISE) != 0u));
    put(&t, ",\"barred\":%s,\"weak\":%s,\"sib1_no_mem\":%s", truth((o->flags & CS_OBS_BARRED) != 0u),
        truth((o->flags & CS_OBS_WEAK) != 0u), truth((o->flags & CS_OBS_SIB1_NO_MEM) != 0u));
    put(&t, ",\"nprb\":%u,\"ports\":%u,\"rx_gain\":%u,\"sib_band\":%u,\"signal_cdb\":%d,\"snr_cdb\":%d",
        (unsigned)o->nprb, (unsigned)o->ports, (unsigned)o->rx_gain, (unsigned)o->sib_band, (int)o->signal_cdb,
        (int)o->snr_cdb);
    put(&t, ",\"cfo_hz\":%ld,\"xtal_ppb\":%ld,\"tac\":%u,\"cell_id\":%lu,\"plmns\":[", (long)o->cfo_hz,
        (long)o->xtal_ppb, (unsigned)o->tac, (unsigned long)o->cell_id);
    for (uint8_t i = 0; i < o->nplmn; i++) {
        put(&t, "%s[%u,%u,%u]", i != 0u ? "," : "", (unsigned)o->plmn[i].mcc, (unsigned)o->plmn[i].mnc,
            (unsigned)o->plmn[i].mnc_digits);
    }
    put(&t, "],\"nr_scs_khz\":%u,\"nr_kssb\":%u,\"nr_coreset0\":%u,\"nr_ss0\":%u,\"nr_ssb\":%u}\n",
        (unsigned)o->nr_scs_khz, (unsigned)o->nr_kssb, (unsigned)o->nr_coreset0, (unsigned)o->nr_ss0,
        (unsigned)o->nr_ssb);
    return text_end(&t, len);
}

cs_status_t sf_json_cov(const cs_coverage_t *c, uint64_t ms, char *buf, size_t cap, size_t *len)
{
    text_t t;
    const cs_status_t st = text_begin(&t, buf, cap, len);
    if (st != CS_OK) {
        return st;
    }
    if (c == NULL || c->nranges > CS_COV_RANGES_MAX) {
        return CS_ERR_ARG;
    }
    put(&t, "CSJ {\"t\":\"cov\",\"ms\":%llu,\"scan_id\":%lu,\"rat\":\"%s\",\"ranges\":[", (unsigned long long)ms,
        (unsigned long)c->scan_id, rat_name(c->rat));
    for (uint8_t i = 0; i < c->nranges; i++) {
        put(&t, "%s[%lu,%lu]", i != 0u ? "," : "", (unsigned long)c->ranges[i].lo_khz,
            (unsigned long)c->ranges[i].hi_khz);
    }
    put(&t, "],\"start_ms\":%llu,\"duration_ms\":%lu,\"points\":%u,\"not_tunable\":%u,\"no_capture\":%u",
        (unsigned long long)c->start_uptime_ms, (unsigned long)c->duration_ms, (unsigned)c->points,
        (unsigned)c->not_tunable, (unsigned)c->no_capture);
    put(&t, ",\"cells\":%u,\"xtal_ppb\":%ld,\"rx_gain\":%u,\"stopped_early\":%s,\"table_full\":%s,\"xtal_known\":%s}\n",
        (unsigned)c->cells, (long)c->xtal_ppb, (unsigned)c->rx_gain,
        truth((c->flags & CS_COV_STOPPED_EARLY) != 0u), truth((c->flags & CS_COV_TABLE_FULL) != 0u),
        truth((c->flags & CS_COV_XTAL_KNOWN) != 0u));
    return text_end(&t, len);
}

cs_status_t sf_json_event(const cs_event_t *e, uint64_t ms, char *buf, size_t cap, size_t *len)
{
    text_t t;
    const cs_status_t st = text_begin(&t, buf, cap, len);
    if (st != CS_OK) {
        return st;
    }
    if (e == NULL || e->nreasons > CS_EVENT_REASONS_MAX) {
        return CS_ERR_ARG;
    }
    put(&t, "CSJ {\"t\":\"event\",\"ms\":%llu,\"rat\":\"%s\",\"freq_khz\":%lu,\"pci\":%u,\"score\":%u,\"reasons\":[",
        (unsigned long long)ms, rat_name(e->rat), (unsigned long)e->freq_khz, (unsigned)e->pci, (unsigned)e->score);
    for (uint8_t i = 0; i < e->nreasons; i++) {
        put(&t, "%s[%u,%u,%ld,%ld]", i != 0u ? "," : "", (unsigned)e->reasons[i].code,
            (unsigned)e->reasons[i].points, (long)e->reasons[i].observed, (long)e->reasons[i].expected);
    }
    put(&t, "]}\n");
    return text_end(&t, len);
}

const char *sf_reason_name(uint8_t code)
{
    static const char *const names[CS_RSN_COUNT] = {
        "new cell",
        "new PLMN",
        "new TAC",
        "strong new cell",
        "cell identity changed",
        "PLMN changed",
        "TAC changed",
        "identity seen on another cell",
        "level jump",
        "bandwidth changed",
        "antenna ports changed",
        "barred flag changed",
        "NR MIB changed",
        "outside the expected spectrum",
        "new channel",
        "frequency offset",
        "absent",
        "short lived",
        "surroundings changed",
    };
    if (code < 1u || code > CS_RSN_COUNT) {
        return "unknown reason";
    }
    return names[code - 1u];
}

cs_status_t sf_alert_line(const cs_event_t *e, char *buf, size_t cap, size_t *len)
{
    text_t t;
    const cs_status_t st = text_begin(&t, buf, cap, len);
    if (st != CS_OK) {
        return st;
    }
    if (e == NULL || e->nreasons > CS_EVENT_REASONS_MAX) {
        return CS_ERR_ARG;
    }
    if ((e->flags & CS_EVT_UNUSUAL) == 0u) {
        return CS_ERR_STATE;
    }
    put(&t, "unusual: %s %lu.%03lu MHz PCI %u, score %u: ", rat_name(e->rat), (unsigned long)(e->freq_khz / 1000u),
        (unsigned long)(e->freq_khz % 1000u), (unsigned)e->pci, (unsigned)e->score);
    for (uint8_t i = 0; i < e->nreasons; i++) {
        put(&t, "%s%s", i != 0u ? "; " : "", sf_reason_name(e->reasons[i].code));
    }
    put(&t, "\n");
    return text_end(&t, len);
}

bool sf_due(uint64_t now_ms, uint64_t last_ms, bool have_last, uint32_t period_ms)
{
    return !have_last || now_ms < last_ms || now_ms - last_ms >= period_ms;
}

cs_status_t sf_seen_reset(sf_seen_t *s)
{
    if (s == NULL) {
        return CS_ERR_ARG;
    }
    memset(s, 0, sizeof(*s));
    return CS_OK;
}

static bool same_identity(const cs_obs_t *a, const cs_obs_t *b)
{
    if (a->nplmn != b->nplmn || a->tac != b->tac || a->cell_id != b->cell_id) {
        return false;
    }
    for (uint8_t i = 0; i < a->nplmn && i < CS_PLMN_MAX; i++) {
        if (a->plmn[i].mcc != b->plmn[i].mcc || a->plmn[i].mnc != b->plmn[i].mnc ||
            a->plmn[i].mnc_digits != b->plmn[i].mnc_digits) {
            return false;
        }
    }
    return true;
}

/* A detail present in o that known lacks or has differently. */
static bool differs(const cs_obs_t *known, const cs_obs_t *o)
{
    if (o->layout != known->layout) {
        return true;
    }
    if ((o->flags & CS_OBS_HAS_MIB) != 0u) {
        if ((known->flags & CS_OBS_HAS_MIB) == 0u || o->nprb != known->nprb || o->ports != known->ports ||
            o->nr_scs_khz != known->nr_scs_khz || o->nr_kssb != known->nr_kssb ||
            o->nr_coreset0 != known->nr_coreset0 || o->nr_ss0 != known->nr_ss0) {
            return true;
        }
        /* NR carries the barred flag in the MIB */
        if (o->rat == CS_RAT_NR && ((o->flags ^ known->flags) & CS_OBS_BARRED) != 0u) {
            return true;
        }
    }
    if ((o->flags & CS_OBS_HAS_SIB1) != 0u) {
        if ((known->flags & CS_OBS_HAS_SIB1) == 0u || !same_identity(known, o) ||
            ((o->flags ^ known->flags) & CS_OBS_BARRED) != 0u) {
            return true;
        }
    }
    return false;
}

/* Keep what was known where the new observation says nothing. */
static void remember(cs_obs_t *known, const cs_obs_t *o)
{
    const cs_obs_t old = *known;
    *known = *o;
    if ((o->flags & CS_OBS_HAS_SIB1) == 0u && (old.flags & CS_OBS_HAS_SIB1) != 0u) {
        known->flags |= (uint16_t)(old.flags & (CS_OBS_HAS_SIB1 | CS_OBS_BARRED));
        known->nplmn = old.nplmn;
        known->tac = old.tac;
        known->cell_id = old.cell_id;
        memcpy(known->plmn, old.plmn, sizeof(known->plmn));
    }
    if ((o->flags & CS_OBS_HAS_MIB) == 0u && (old.flags & CS_OBS_HAS_MIB) != 0u) {
        known->flags |= (uint16_t)(old.flags & (CS_OBS_HAS_MIB | CS_OBS_BARRED));
        known->nprb = old.nprb;
        known->ports = old.ports;
        known->nr_scs_khz = old.nr_scs_khz;
        known->nr_kssb = old.nr_kssb;
        known->nr_coreset0 = old.nr_coreset0;
        known->nr_ss0 = old.nr_ss0;
    }
}

static bool same_cell(const sf_seen_entry_t *e, const cs_obs_t *o)
{
    const uint32_t d = e->freq_khz > o->freq_khz ? e->freq_khz - o->freq_khz : o->freq_khz - e->freq_khz;
    return e->rat == o->rat && e->pci == o->pci && d <= SF_SAME_CELL_KHZ;
}

cs_status_t sf_seen_obs(sf_seen_t *s, const cs_obs_t *o, uint64_t now_ms, bool *send)
{
    if (send != NULL) {
        *send = false;
    }
    if (s == NULL || o == NULL || send == NULL || s->n > SF_SEEN_MAX) {
        return CS_ERR_ARG;
    }
    uint16_t i = 0;
    while (i < s->n && !same_cell(&s->e[i], o)) {
        i++;
    }
    sf_seen_entry_t *e;
    if (i < s->n) {
        e = &s->e[i];
        if (!sf_due(now_ms, e->sent_ms, true, SF_OBS_PERIOD_MS) && !differs(&e->known, o)) {
            return CS_OK;
        }
        remember(&e->known, o);
    } else {
        if (s->n < SF_SEEN_MAX) {
            i = s->n++;
        } else {
            i = 0;
            for (uint16_t k = 1; k < s->n; k++) {
                if (s->e[k].sent_ms < s->e[i].sent_ms) {
                    i = k;
                }
            }
        }
        e = &s->e[i];
        e->known = *o;
    }
    e->rat = o->rat;
    e->pci = o->pci;
    e->freq_khz = o->freq_khz;
    e->sent_ms = now_ms;
    *send = true;
    return CS_OK;
}
