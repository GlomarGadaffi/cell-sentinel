/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Rule engine tests. Expected reasons, points, observed and expected values are worked out by hand from
 * docs/ARCHITECTURE.md section 8 and sentinel_rules.h, and in one case from the golden event vector of
 * section 7. All identities are made up (MCC 001 or 999). */
#include <stdio.h>
#include <string.h>

#include "sentinel_rules.h"

#define CAP 16u
#define EV_MAX 32u
#define STEP_MS 30000u
#define BIT(code) (1u << ((code) - 1u))
#define MHZ(x) ((uint32_t)((x) * 1000))

static int g_fail;
static int g_checks;
static const char *g_test = "";

#define CHECK(cond)                                                                                        \
    do {                                                                                                   \
        g_checks++;                                                                                        \
        if (!(cond)) {                                                                                     \
            g_fail++;                                                                                      \
            if (g_fail <= 60) {                                                                            \
                printf("FAIL %s line %d: %s\n", g_test, __LINE__, #cond);                                  \
            }                                                                                              \
        }                                                                                                  \
    } while (0)

typedef struct {
    cs_rules_t eng;
    cs_rules_cell_t cells[CAP];
    cs_rules_config_t cfg;
    uint64_t now;
    uint32_t scan;
    cs_event_t ev[EV_MAX]; /* events of the current round */
    unsigned nev;
} fx_t;

static fx_t g_fx; /* one fixture at a time */

/* ---- builders ---------------------------------------------------------------------------------- */

static cs_obs_t lte(uint32_t freq, uint16_t pci, int16_t level)
{
    cs_obs_t o;
    memset(&o, 0, sizeof o);
    o.freq_khz = freq;
    o.pci = pci;
    o.rat = CS_RAT_LTE;
    o.layout = CS_LAYOUT_FDD;
    o.flags = CS_OBS_HAS_MIB;
    o.nprb = 50;
    o.ports = 2;
    o.rx_gain = 40;
    o.signal_cdb = level;
    o.snr_cdb = 900;
    return o;
}

static cs_plmn_t plmn2(uint16_t mcc, uint16_t mnc)
{
    cs_plmn_t p;
    p.mcc = mcc;
    p.mnc = mnc;
    p.mnc_digits = 2;
    return p;
}

static cs_obs_t sib(cs_obs_t o, uint16_t mcc, uint16_t mnc, uint16_t tac, uint32_t cell_id)
{
    o.flags |= CS_OBS_HAS_SIB1;
    o.nplmn = 1;
    memset(o.plmn, 0, sizeof o.plmn);
    o.plmn[0] = plmn2(mcc, mnc);
    o.tac = tac;
    o.cell_id = cell_id;
    return o;
}

static cs_obs_t no_mib(cs_obs_t o)
{
    o.flags &= CS_OBS_WEAK;
    o.nprb = 0;
    o.ports = 0;
    o.xtal_ppb = 0;
    o.sib_band = 0;
    o.tac = 0;
    o.cell_id = 0;
    o.nplmn = 0;
    memset(o.plmn, 0, sizeof o.plmn);
    return o;
}

static cs_obs_t precise(cs_obs_t o, int32_t ppb)
{
    o.flags |= CS_OBS_PRECISE;
    o.xtal_ppb = ppb;
    return o;
}

static cs_obs_t nr(uint32_t freq, uint16_t pci, int16_t level)
{
    cs_obs_t o;
    memset(&o, 0, sizeof o);
    o.freq_khz = freq;
    o.pci = pci;
    o.rat = CS_RAT_NR;
    o.flags = CS_OBS_HAS_MIB;
    o.rx_gain = 40;
    o.signal_cdb = level;
    o.nr_scs_khz = 30;
    o.nr_kssb = 2;
    o.nr_coreset0 = 2;
    o.nr_ss0 = 1;
    return o;
}

static cs_coverage_t cov_all(uint32_t scan, uint8_t rat)
{
    cs_coverage_t c;
    memset(&c, 0, sizeof c);
    c.scan_id = scan;
    c.rat = rat;
    c.points = 100;
    c.nranges = 1;
    c.ranges[0].lo_khz = 1840000u;
    c.ranges[0].hi_khz = 2780000u;
    return c;
}

/* ---- event checking ---------------------------------------------------------------------------- */

static const cs_reason_t *reason(const cs_event_t *e, unsigned code)
{
    static const cs_reason_t none = {0, 0, 0, 0};
    unsigned i;
    for (i = 0; i < e->nreasons && i < CS_EVENT_REASONS_MAX; i++) {
        if (e->reasons[i].code == code) {
            return &e->reasons[i];
        }
    }
    return &none;
}

/* The strict rules of an event payload, from cell_record.h. */
static void check_wire_rules(const cs_event_t *e, uint16_t report_score)
{
    unsigned i, bits = 0, sum = 0, last = 0;
    for (i = 0; i < 32u; i++) {
        bits += (e->reason_mask >> i) & 1u;
    }
    CHECK(e->rat == CS_RAT_LTE || e->rat == CS_RAT_NR);
    CHECK(e->freq_khz >= 1u && e->freq_khz <= CS_FREQ_MAX_KHZ);
    CHECK(e->reason_mask != 0u);
    CHECK((e->reason_mask >> CS_RSN_COUNT) == 0u);
    CHECK((e->flags & ~CS_EVT_UNUSUAL) == 0u);
    CHECK(((e->flags & CS_EVT_UNUSUAL) != 0u) == (e->score >= report_score));
    CHECK(e->nreasons == (bits < CS_EVENT_REASONS_MAX ? bits : CS_EVENT_REASONS_MAX));
    for (i = 0; i < CS_EVENT_REASONS_MAX; i++) {
        const cs_reason_t *q = &e->reasons[i];
        if (i < e->nreasons) {
            CHECK(q->code > last && q->code <= CS_RSN_COUNT);
            CHECK(q->code >= 1u && (e->reason_mask & BIT(q->code)) != 0u);
            last = q->code;
            sum += q->points;
        } else {
            CHECK(q->code == 0u && q->points == 0u && q->observed == 0 && q->expected == 0);
        }
    }
    if (bits <= CS_EVENT_REASONS_MAX) {
        CHECK(e->score == sum);
    }
    if (e->plmn.mnc_digits == 0u) {
        CHECK(e->tac == 0u && e->plmn.mcc == 0u && e->plmn.mnc == 0u && e->cell_id == 0u);
    } else {
        CHECK(e->plmn.mnc_digits == 2u || e->plmn.mnc_digits == 3u);
        CHECK(e->plmn.mcc <= 999u && e->plmn.mnc <= 999u && e->cell_id <= CS_CELL_ID_MAX);
    }
}

/* ---- fixture ----------------------------------------------------------------------------------- */

static cs_rules_config_t manual_config(void)
{
    cs_rules_config_t c;
    memset(&c, 0, sizeof c);
    CHECK(cs_rules_default_config(&c) == CS_OK);
    c.learn_duration_ms = 0;
    return c;
}

static void fx_init(fx_t *f, const cs_rules_config_t *cfg, uint16_t cap)
{
    memset(f, 0, sizeof *f);
    f->cfg = *cfg;
    f->now = 1000;
    CHECK(cs_rules_init(&f->eng, cfg, f->cells, cap) == CS_OK);
}

static void next_scan(fx_t *f)
{
    f->scan++;
    f->now += STEP_MS;
    f->nev = 0;
}

static cs_status_t see(fx_t *f, cs_obs_t o)
{
    cs_event_t e;
    bool have = true;
    cs_status_t st;
    o.scan_id = f->scan;
    st = cs_rules_observe(&f->eng, &o, f->now, &e, &have);
    if (have) {
        CHECK(st == CS_OK);
        check_wire_rules(&e, f->cfg.report_score);
        CHECK(e.scan_id == f->scan && e.pci == o.pci && e.rat == o.rat);
        if (f->nev < EV_MAX) {
            f->ev[f->nev++] = e;
        }
    }
    return st;
}

static void cover_rec(fx_t *f, const cs_coverage_t *c)
{
    cs_event_t e[EV_MAX];
    uint16_t n = 999, i;
    CHECK(cs_rules_cover(&f->eng, c, f->now, e, EV_MAX, &n) == CS_OK);
    CHECK(n <= EV_MAX);
    for (i = 0; i < n && i < EV_MAX; i++) {
        check_wire_rules(&e[i], f->cfg.report_score);
        if (f->nev < EV_MAX) {
            f->ev[f->nev++] = e[i];
        }
    }
}

static void cover(fx_t *f)
{
    cs_coverage_t c = cov_all(f->scan, CS_RAT_LTE);
    cover_rec(f, &c);
}

/* One scan: the observations, then coverage of the whole reach. Returns the number of events. */
static unsigned round_of(fx_t *f, const cs_obs_t *obs, unsigned n)
{
    unsigned i;
    next_scan(f);
    for (i = 0; i < n; i++) {
        CHECK(see(f, obs[i]) == CS_OK);
    }
    cover(f);
    return f->nev;
}

static unsigned one(fx_t *f, cs_obs_t o)
{
    return round_of(f, &o, 1);
}

static void learn(fx_t *f, const cs_obs_t *obs, unsigned n, unsigned scans)
{
    unsigned i;
    for (i = 0; i < scans; i++) {
        CHECK(round_of(f, obs, n) == 0u);
    }
    CHECK(cs_rules_set_learning(&f->eng, false) == CS_OK);
}

/* The standard neighbourhood: one operator, one tracking area, three carriers. Median level -5100. */
static void base_cells(cs_obs_t b[3])
{
    b[0] = sib(lte(MHZ(1940), 10, -5000), 1, 1, 100, 1001);
    b[1] = sib(lte(MHZ(2140), 20, -5200), 1, 1, 100, 1002);
    b[2] = sib(lte(MHZ(2355), 30, -5100), 1, 1, 100, 1003);
}

static void setup(fx_t *f, cs_obs_t b[3])
{
    cs_rules_config_t c = manual_config();
    fx_init(f, &c, CAP);
    base_cells(b);
    learn(f, b, 3, 12);
}

/* The neighbourhood with cell `idx` replaced by `o`. */
static unsigned with(fx_t *f, const cs_obs_t b[3], unsigned idx, cs_obs_t o)
{
    cs_obs_t r[3];
    memcpy(r, b, sizeof r);
    r[idx] = o;
    return round_of(f, r, 3);
}

/* The neighbourhood plus one extra cell. */
static unsigned plus(fx_t *f, const cs_obs_t b[3], cs_obs_t extra)
{
    cs_obs_t r[4];
    memcpy(r, b, 3 * sizeof r[0]);
    r[3] = extra;
    return round_of(f, r, 4);
}

static bool find_cell(const fx_t *f, uint32_t freq, uint16_t pci, cs_rules_cell_info_t *out)
{
    cs_rules_status_t s;
    uint16_t i;
    if (cs_rules_status(&f->eng, &s) != CS_OK) {
        return false;
    }
    for (i = 0; i < s.cells; i++) {
        if (cs_rules_cell_at(&f->eng, i, out) == CS_OK && out->freq_khz == freq && out->pci == pci) {
            return true;
        }
    }
    return false;
}

static cs_rules_status_t status_of(const fx_t *f)
{
    cs_rules_status_t s;
    memset(&s, 0, sizeof s);
    CHECK(cs_rules_status(&f->eng, &s) == CS_OK);
    return s;
}

/* A new cell heard `scans` times next to the standard neighbourhood; returns the events of the last scan. */
static unsigned hear_new(fx_t *f, const cs_obs_t b[3], cs_obs_t extra, unsigned scans)
{
    unsigned i, n = 0;
    for (i = 0; i < scans; i++) {
        n = plus(f, b, extra);
    }
    return n;
}

/* ---- golden vector ------------------------------------------------------------------------------ */

static void test_golden_event(void)
{
    cs_rules_config_t c = manual_config();
    cs_obs_t b[3], x;
    const cs_event_t *e = &g_fx.ev[0];
    g_test = "golden_event";
    fx_init(&g_fx, &c, CAP);
    base_cells(b);
    b[0].signal_cdb = b[1].signal_cdb = b[2].signal_cdb = -4500; /* -4000 is then not STRONG_NEW */
    learn(&g_fx, b, 3, 3);
    x = sib(lte(MHZ(2140), 101, -4000), 999, 99, 7777, 500);
    g_fx.scan = 4;
    CHECK(plus(&g_fx, b, x) == 0u);
    CHECK(plus(&g_fx, b, x) == 1u);
    CHECK(e->scan_id == 6u && e->freq_khz == 2140000u && e->pci == 101u && e->rat == CS_RAT_LTE);
    CHECK(e->flags == CS_EVT_UNUSUAL && e->score == 6u && e->nreasons == 3u && e->reason_mask == 7u);
    CHECK(e->tac == 7777u && e->plmn.mcc == 999u && e->plmn.mnc == 99u && e->plmn.mnc_digits == 2u);
    CHECK(e->cell_id == 500u && e->signal_cdb == -4000);
    CHECK(e->reasons[0].code == 1u && e->reasons[0].points == 2u && e->reasons[0].observed == -4000 &&
          e->reasons[0].expected == 0);
    CHECK(e->reasons[1].code == 2u && e->reasons[1].points == 2u && e->reasons[1].observed == 9990992 &&
          e->reasons[1].expected == 0);
    CHECK(e->reasons[2].code == 3u && e->reasons[2].points == 2u && e->reasons[2].observed == 7777 &&
          e->reasons[2].expected == 0);
}

/* ---- one test per reason ------------------------------------------------------------------------ */

static void test_quiet_neighbourhood(void)
{
    cs_obs_t b[3];
    unsigned i;
    g_test = "quiet_neighbourhood";
    setup(&g_fx, b);
    for (i = 0; i < 40; i++) {
        CHECK(round_of(&g_fx, b, 3) == 0u);
    }
    CHECK(status_of(&g_fx).cells == 3u && status_of(&g_fx).learned == 3u);
    CHECK(!status_of(&g_fx).learning);
}

static void test_new_cell(void)
{
    cs_obs_t b[3], x;
    cs_rules_cell_info_t info;
    unsigned i;
    g_test = "new_cell";

    setup(&g_fx, b); /* suspicious: a new cell with a MIB, on the second scan */
    x = lte(MHZ(1940), 99, -5100);
    CHECK(plus(&g_fx, b, x) == 0u);
    CHECK(plus(&g_fx, b, x) == 1u);
    CHECK(g_fx.ev[0].reason_mask == BIT(CS_RSN_NEW_CELL) && g_fx.ev[0].score == 2u && g_fx.ev[0].flags == 0u);
    CHECK(reason(&g_fx.ev[0], CS_RSN_NEW_CELL)->observed == -5100);
    CHECK(reason(&g_fx.ev[0], CS_RSN_NEW_CELL)->expected == 0);
    CHECK(g_fx.ev[0].plmn.mnc_digits == 0u && g_fx.ev[0].signal_cdb == -5100);
    for (i = 0; i < 10; i++) {
        CHECK(plus(&g_fx, b, x) == 0u); /* no repeat */
    }
    CHECK(find_cell(&g_fx, MHZ(1940), 99, &info) && !info.learned && info.sightings == 12u);

    setup(&g_fx, b); /* benign: heard in one scan only */
    CHECK(plus(&g_fx, b, x) == 0u);
    for (i = 0; i < 25; i++) {
        CHECK(round_of(&g_fx, b, 3) == 0u);
    }
    CHECK(!find_cell(&g_fx, MHZ(1940), 99, &info));

    setup(&g_fx, b); /* benign: twice in the same scan is one scan */
    next_scan(&g_fx);
    CHECK(see(&g_fx, x) == CS_OK);
    CHECK(see(&g_fx, x) == CS_OK);
    CHECK(g_fx.nev == 0u);

    setup(&g_fx, b); /* without a MIB three scans are needed */
    x = no_mib(lte(MHZ(1940), 99, -5100));
    CHECK(plus(&g_fx, b, x) == 0u);
    CHECK(plus(&g_fx, b, x) == 0u);
    CHECK(plus(&g_fx, b, x) == 1u);
    CHECK(g_fx.ev[0].reason_mask == BIT(CS_RSN_NEW_CELL));

    setup(&g_fx, b); /* benign: a learned cell one raster point away is the same cell */
    x = b[0];
    x.freq_khz += 300;
    for (i = 0; i < 5; i++) {
        CHECK(with(&g_fx, b, 0, x) == 0u);
    }
    CHECK(status_of(&g_fx).cells == 3u);
    x.freq_khz += 100; /* 400 kHz is another cell */
    CHECK(plus(&g_fx, b, x) == 0u);
    CHECK(plus(&g_fx, b, x) == 1u);
    CHECK((g_fx.ev[0].reason_mask & BIT(CS_RSN_NEW_CELL)) != 0u);
}

static void test_new_plmn_and_tac(void)
{
    cs_obs_t b[3], x;
    g_test = "new_plmn_and_tac";

    setup(&g_fx, b); /* benign: known PLMN and TAC */
    x = sib(lte(MHZ(1940), 99, -5100), 1, 1, 100, 4000);
    CHECK(hear_new(&g_fx, b, x, 2) == 1u);
    CHECK(g_fx.ev[0].reason_mask == BIT(CS_RSN_NEW_CELL));

    setup(&g_fx, b); /* suspicious: known PLMN, unknown TAC */
    x = sib(lte(MHZ(1940), 99, -5100), 1, 1, 7777, 4000);
    CHECK(hear_new(&g_fx, b, x, 2) == 1u);
    CHECK(g_fx.ev[0].reason_mask == (BIT(CS_RSN_NEW_CELL) | BIT(CS_RSN_NEW_TAC)));
    CHECK(g_fx.ev[0].score == 4u && g_fx.ev[0].flags == CS_EVT_UNUSUAL);
    CHECK(reason(&g_fx.ev[0], CS_RSN_NEW_TAC)->observed == 7777);
    CHECK(reason(&g_fx.ev[0], CS_RSN_NEW_TAC)->points == 2u);

    setup(&g_fx, b); /* a three-digit MNC is another PLMN than the same number with two */
    x = sib(lte(MHZ(1940), 99, -5100), 1, 1, 100, 4000);
    x.plmn[0].mnc_digits = 3;
    CHECK(hear_new(&g_fx, b, x, 2) == 1u);
    CHECK((g_fx.ev[0].reason_mask & BIT(CS_RSN_NEW_PLMN)) != 0u);
    CHECK(reason(&g_fx.ev[0], CS_RSN_NEW_PLMN)->observed == 10013); /* 001/001: 1*10000 + 1*10 + 3 */

    setup(&g_fx, b); /* benign: network sharing, the PLMN is second in a learned cell's list */
    {
        cs_obs_t shared[3];
        cs_rules_config_t c = manual_config();
        memcpy(shared, b, sizeof shared);
        shared[0].nplmn = 2;
        shared[0].plmn[1] = plmn2(1, 2);
        fx_init(&g_fx, &c, CAP);
        learn(&g_fx, shared, 3, 12);
        x = sib(lte(MHZ(1940), 99, -5100), 1, 2, 100, 4000);
        CHECK(hear_new(&g_fx, shared, x, 2) == 1u);
        CHECK((g_fx.ev[0].reason_mask & (BIT(CS_RSN_NEW_PLMN) | BIT(CS_RSN_NEW_TAC))) == 0u);
    }
}

static void test_strong_new(void)
{
    cs_obs_t b[3], x, far[4];
    cs_rules_config_t c;
    unsigned i;
    g_test = "strong_new";

    setup(&g_fx, b); /* suspicious: 1000 cdB over the median of -5100 */
    x = lte(MHZ(1940), 99, -4100);
    CHECK(hear_new(&g_fx, b, x, 2) == 1u);
    CHECK(g_fx.ev[0].reason_mask == (BIT(CS_RSN_NEW_CELL) | BIT(CS_RSN_STRONG_NEW)));
    CHECK(g_fx.ev[0].score == 4u && g_fx.ev[0].flags == CS_EVT_UNUSUAL);
    CHECK(reason(&g_fx.ev[0], CS_RSN_STRONG_NEW)->observed == -4100);
    CHECK(reason(&g_fx.ev[0], CS_RSN_STRONG_NEW)->expected == -5100);

    setup(&g_fx, b); /* benign: 999 cdB over */
    x = lte(MHZ(1940), 99, -4101);
    CHECK(hear_new(&g_fx, b, x, 2) == 1u);
    CHECK(g_fx.ev[0].reason_mask == BIT(CS_RSN_NEW_CELL));

    /* anchors within 100 MHz are preferred: two weak low carriers, two strong high ones */
    far[0] = lte(MHZ(1940), 1, -7000);
    far[1] = lte(MHZ(1950), 2, -7000);
    far[2] = lte(MHZ(2600), 3, -4000);
    far[3] = lte(MHZ(2610), 4, -4000);
    c = manual_config();
    fx_init(&g_fx, &c, CAP);
    learn(&g_fx, far, 4, 3);
    for (i = 0; i < 2; i++) {
        next_scan(&g_fx);
        CHECK(see(&g_fx, far[0]) == CS_OK && see(&g_fx, far[1]) == CS_OK);
        CHECK(see(&g_fx, far[2]) == CS_OK && see(&g_fx, far[3]) == CS_OK);
        CHECK(see(&g_fx, lte(MHZ(2605), 50, -3500)) == CS_OK); /* 500 over its neighbours: benign */
        CHECK(see(&g_fx, lte(MHZ(1945), 51, -5900)) == CS_OK); /* 1100 over its neighbours */
        cover(&g_fx);
    }
    CHECK(g_fx.nev == 2u);
    CHECK(g_fx.ev[0].pci == 50u && g_fx.ev[0].reason_mask == BIT(CS_RSN_NEW_CELL));
    CHECK(g_fx.ev[1].pci == 51u && (g_fx.ev[1].reason_mask & BIT(CS_RSN_STRONG_NEW)) != 0u);
    CHECK(reason(&g_fx.ev[1], CS_RSN_STRONG_NEW)->expected == -7000);

    setup(&g_fx, b); /* anchors unheard for longer than the window: their learned levels still serve */
    g_fx.now += 700000;
    x = lte(MHZ(1940), 99, -2000);
    CHECK(one(&g_fx, x) == 0u);
    CHECK(one(&g_fx, x) == 1u);
    CHECK(g_fx.ev[0].reason_mask == (BIT(CS_RSN_NEW_CELL) | BIT(CS_RSN_STRONG_NEW)));
    CHECK(reason(&g_fx.ev[0], CS_RSN_STRONG_NEW)->expected == -5100);

    setup(&g_fx, b); /* benign: the anchors were measured with another receiver gain */
    x = lte(MHZ(1940), 99, -2000);
    x.rx_gain = 60;
    CHECK(hear_new(&g_fx, b, x, 2) == 1u);
    CHECK((g_fx.ev[0].reason_mask & BIT(CS_RSN_STRONG_NEW)) == 0u);
}

static void test_identity_changed(void)
{
    cs_obs_t b[3], x, plain;
    cs_rules_cell_info_t info;
    unsigned i;
    g_test = "identity_changed";

    setup(&g_fx, b); /* suspicious: another cell identity on the same key, twice */
    x = sib(b[0], 1, 1, 100, 5001);
    CHECK(with(&g_fx, b, 0, x) == 0u);
    CHECK(with(&g_fx, b, 0, x) == 1u);
    CHECK(g_fx.ev[0].reason_mask == BIT(CS_RSN_IDENTITY_CHANGED));
    CHECK(g_fx.ev[0].score == 4u && g_fx.ev[0].flags == CS_EVT_UNUSUAL);
    CHECK(reason(&g_fx.ev[0], CS_RSN_IDENTITY_CHANGED)->observed == 5001);
    CHECK(reason(&g_fx.ev[0], CS_RSN_IDENTITY_CHANGED)->expected == 1001);
    CHECK(g_fx.ev[0].cell_id == 5001u && g_fx.ev[0].tac == 100u);
    CHECK(find_cell(&g_fx, MHZ(1940), 10, &info) && info.learned && info.cell_id == 1001u); /* baseline kept */

    setup(&g_fx, b); /* benign: one odd decode, then the usual value again */
    CHECK(with(&g_fx, b, 0, x) == 0u);
    for (i = 0; i < 8; i++) {
        CHECK(with(&g_fx, b, 0, b[0]) == 0u);
    }

    setup(&g_fx, b); /* two different odd values: both differ from the baseline, the latest is reported */
    CHECK(with(&g_fx, b, 0, x) == 0u);
    CHECK(with(&g_fx, b, 0, sib(b[0], 1, 1, 100, 6001)) == 1u);
    CHECK(reason(&g_fx.ev[0], CS_RSN_IDENTITY_CHANGED)->observed == 6001);

    setup(&g_fx, b); /* a scan without SIB1 neither confirms nor resets */
    plain = lte(MHZ(1940), 10, -5000);
    CHECK(with(&g_fx, b, 0, x) == 0u);
    for (i = 0; i < 3; i++) {
        CHECK(with(&g_fx, b, 0, plain) == 0u);
    }
    CHECK(with(&g_fx, b, 0, x) == 1u);

    setup(&g_fx, b); /* missing details are never a change */
    for (i = 0; i < 5; i++) {
        CHECK(with(&g_fx, b, 0, plain) == 0u);
        CHECK(with(&g_fx, b, 0, no_mib(plain)) == 0u);
    }
    CHECK(find_cell(&g_fx, MHZ(1940), 10, &info) && info.has_identity && info.cell_id == 1001u);
    CHECK(info.nprb == 50u && info.ports == 2u);
}

static void test_plmn_changed(void)
{
    cs_obs_t b[3], x, four[4];
    cs_rules_config_t c;
    g_test = "plmn_changed";

    setup(&g_fx, b); /* suspicious: unknown operator on a known cell */
    x = sib(b[0], 999, 99, 100, 1001);
    CHECK(with(&g_fx, b, 0, x) == 0u);
    CHECK(with(&g_fx, b, 0, x) == 1u);
    CHECK(g_fx.ev[0].reason_mask ==
          (BIT(CS_RSN_PLMN_CHANGED) | BIT(CS_RSN_NEW_PLMN) | BIT(CS_RSN_NEW_TAC)));
    CHECK(g_fx.ev[0].score == 8u);
    CHECK(reason(&g_fx.ev[0], CS_RSN_PLMN_CHANGED)->observed == 9990992);
    CHECK(reason(&g_fx.ev[0], CS_RSN_PLMN_CHANGED)->expected == 10012); /* 001/01 */

    /* a known operator's PLMN: only the change */
    memcpy(four, b, 3 * sizeof b[0]);
    four[3] = sib(lte(MHZ(2150), 40, -5100), 1, 2, 100, 2001);
    c = manual_config();
    fx_init(&g_fx, &c, CAP);
    learn(&g_fx, four, 4, 12);
    four[0] = sib(four[0], 1, 2, 100, 1001);
    CHECK(round_of(&g_fx, four, 4) == 0u);
    CHECK(round_of(&g_fx, four, 4) == 1u);
    CHECK(g_fx.ev[0].reason_mask == BIT(CS_RSN_PLMN_CHANGED) && g_fx.ev[0].score == 4u);

}

static void test_tac_changed(void)
{
    cs_obs_t b[3], x, four[4];
    cs_rules_config_t c;
    g_test = "tac_changed";

    setup(&g_fx, b);
    x = sib(b[0], 1, 1, 101, 1001);
    CHECK(with(&g_fx, b, 0, x) == 0u);
    CHECK(with(&g_fx, b, 0, x) == 1u);
    CHECK(g_fx.ev[0].reason_mask == (BIT(CS_RSN_TAC_CHANGED) | BIT(CS_RSN_NEW_TAC)));
    CHECK(g_fx.ev[0].score == 6u);
    CHECK(reason(&g_fx.ev[0], CS_RSN_TAC_CHANGED)->observed == 101);
    CHECK(reason(&g_fx.ev[0], CS_RSN_TAC_CHANGED)->expected == 100);

    /* to a tracking area another cell of the operator already uses */
    memcpy(four, b, 3 * sizeof b[0]);
    four[3] = sib(lte(MHZ(2150), 40, -5100), 1, 1, 200, 2001);
    c = manual_config();
    fx_init(&g_fx, &c, CAP);
    learn(&g_fx, four, 4, 12);
    four[0] = sib(four[0], 1, 1, 200, 1001);
    CHECK(round_of(&g_fx, four, 4) == 0u);
    CHECK(round_of(&g_fx, four, 4) == 1u);
    CHECK(g_fx.ev[0].reason_mask == BIT(CS_RSN_TAC_CHANGED) && g_fx.ev[0].score == 4u);
}

static void test_identity_reused(void)
{
    cs_obs_t b[3], x;
    g_test = "identity_reused";

    setup(&g_fx, b); /* suspicious: a learned cell's identity on another frequency */
    x = sib(lte(MHZ(2145), 99, -5100), 1, 1, 100, 1001);
    CHECK(hear_new(&g_fx, b, x, 2) == 1u);
    CHECK(g_fx.ev[0].reason_mask ==
          (BIT(CS_RSN_NEW_CELL) | BIT(CS_RSN_IDENTITY_REUSED) | BIT(CS_RSN_NEW_CHANNEL)));
    CHECK(g_fx.ev[0].score == 6u);
    CHECK(reason(&g_fx.ev[0], CS_RSN_IDENTITY_REUSED)->observed == 2145000);
    CHECK(reason(&g_fx.ev[0], CS_RSN_IDENTITY_REUSED)->expected == 1940000);

    setup(&g_fx, b); /* a learned cell takes over another learned cell's identity */
    x = sib(b[0], 1, 1, 100, 1002);
    CHECK(with(&g_fx, b, 0, x) == 0u);
    CHECK(with(&g_fx, b, 0, x) == 1u);
    CHECK(g_fx.ev[0].reason_mask == (BIT(CS_RSN_IDENTITY_CHANGED) | BIT(CS_RSN_IDENTITY_REUSED)));
    CHECK(reason(&g_fx.ev[0], CS_RSN_IDENTITY_REUSED)->expected == 2140000);

    setup(&g_fx, b); /* benign: the same cell id under another operator is another identity */
    x = sib(lte(MHZ(1940), 99, -5100), 999, 1, 100, 1001);
    CHECK(hear_new(&g_fx, b, x, 2) == 1u);
    CHECK((g_fx.ev[0].reason_mask & BIT(CS_RSN_IDENTITY_REUSED)) == 0u);
}

static void test_level_jump(void)
{
    cs_obs_t b[3], x;
    unsigned i;
    g_test = "level_jump";

    setup(&g_fx, b); /* suspicious: 1200 cdB above the learned level */
    x = b[0];
    x.signal_cdb = -3800;
    CHECK(with(&g_fx, b, 0, x) == 0u);
    CHECK(with(&g_fx, b, 0, x) == 1u);
    CHECK(g_fx.ev[0].reason_mask == BIT(CS_RSN_LEVEL_JUMP) && g_fx.ev[0].score == 2u);
    CHECK(reason(&g_fx.ev[0], CS_RSN_LEVEL_JUMP)->observed == -3800);
    CHECK(reason(&g_fx.ev[0], CS_RSN_LEVEL_JUMP)->expected == -5000);

    setup(&g_fx, b); /* benign: 1199 cdB, and single spikes */
    x.signal_cdb = -3801;
    for (i = 0; i < 6; i++) {
        CHECK(with(&g_fx, b, 0, x) == 0u);
    }
    x.signal_cdb = -2000;
    for (i = 0; i < 4; i++) {
        CHECK(with(&g_fx, b, 0, b[0]) == 0u);
        CHECK(with(&g_fx, b, 0, x) == 0u);
    }

    setup(&g_fx, b); /* benign: a large drop is not a jump */
    x.signal_cdb = -8000;
    for (i = 0; i < 6; i++) {
        CHECK(with(&g_fx, b, 0, x) == 0u);
    }
}

static unsigned shifted(fx_t *f, const cs_obs_t b[3], int a, int rest)
{
    cs_obs_t r[3];
    memcpy(r, b, sizeof r);
    r[0].signal_cdb = (int16_t)(r[0].signal_cdb + a);
    r[1].signal_cdb = (int16_t)(r[1].signal_cdb + rest);
    r[2].signal_cdb = (int16_t)(r[2].signal_cdb + rest);
    return round_of(f, r, 3);
}

static void test_common_shift_and_environment(void)
{
    cs_obs_t b[3], x;
    unsigned i, total, jumps, envs;
    g_test = "environment";

    setup(&g_fx, b); /* the node was moved: everything is 1500 cdB stronger */
    total = jumps = envs = 0;
    for (i = 0; i < 8; i++) {
        unsigned n = shifted(&g_fx, b, 1500, 1500), k;
        for (k = 0; k < n; k++) {
            total++;
            jumps += (g_fx.ev[k].reason_mask & BIT(CS_RSN_LEVEL_JUMP)) != 0u;
            envs += (g_fx.ev[k].reason_mask & BIT(CS_RSN_ENV_CHANGED)) != 0u;
        }
        if (n != 0u) {
            CHECK(g_fx.ev[0].score == 0u && g_fx.ev[0].flags == 0u);
            CHECK(reason(&g_fx.ev[0], CS_RSN_ENV_CHANGED)->points == 0u);
            CHECK(reason(&g_fx.ev[0], CS_RSN_ENV_CHANGED)->observed == 1500);
            CHECK(reason(&g_fx.ev[0], CS_RSN_ENV_CHANGED)->expected == 0);
        }
    }
    CHECK(total == 1u && envs == 1u && jumps == 0u); /* logged once per cooldown */

    setup(&g_fx, b); /* benign: everything 500 cdB stronger, below env_shift and jump */
    for (i = 0; i < 6; i++) {
        CHECK(shifted(&g_fx, b, 500, 500) == 0u);
    }

    setup(&g_fx, b); /* one cell 1500 up while the others rose 500: 1000 relative, no jump */
    for (i = 0; i < 4; i++) {
        CHECK(shifted(&g_fx, b, 1500, 500) == 0u);
    }
    setup(&g_fx, b); /* 1700 up against a shift of 500: 1200 relative */
    CHECK(shifted(&g_fx, b, 500, 500) == 0u);
    CHECK(shifted(&g_fx, b, 1700, 500) == 0u);
    CHECK(shifted(&g_fx, b, 1700, 500) == 1u);
    CHECK(g_fx.ev[0].reason_mask == BIT(CS_RSN_LEVEL_JUMP));

    setup(&g_fx, b); /* a new cell is not "strong" just because the whole environment got stronger */
    for (i = 0; i < 3; i++) {
        (void)shifted(&g_fx, b, 1500, 1500);
    }
    x = lte(MHZ(1940), 99, -3600); /* 1500 above the old median, level with its neighbours now */
    for (i = 0; i < 2; i++) {
        cs_obs_t r[4];
        unsigned k;
        for (k = 0; k < 3; k++) {
            r[k] = b[k];
            r[k].signal_cdb = (int16_t)(r[k].signal_cdb + 1500);
        }
        r[3] = x;
        (void)round_of(&g_fx, r, 4);
    }
    CHECK(g_fx.nev == 1u && g_fx.ev[0].pci == 99u);
    CHECK((g_fx.ev[0].reason_mask & BIT(CS_RSN_STRONG_NEW)) == 0u);
    CHECK((g_fx.ev[0].reason_mask & BIT(CS_RSN_ENV_CHANGED)) != 0u);

    { /* benign for ENV: only two cells to judge by */
        cs_rules_config_t c = manual_config();
        cs_obs_t two[2];
        base_cells(b);
        two[0] = b[0];
        two[1] = b[1];
        fx_init(&g_fx, &c, CAP);
        learn(&g_fx, two, 2, 12);
        two[0].signal_cdb = -4100;
        two[1].signal_cdb = -4300;
        for (i = 0; i < 4; i++) {
            CHECK(round_of(&g_fx, two, 2) == 0u);
        }
    }
}

static void test_width_and_ports(void)
{
    cs_obs_t b[3], x;
    unsigned i;
    g_test = "width_and_ports";

    setup(&g_fx, b);
    x = b[0];
    x.nprb = 25;
    CHECK(with(&g_fx, b, 0, x) == 0u);
    CHECK(with(&g_fx, b, 0, x) == 1u);
    CHECK(g_fx.ev[0].reason_mask == BIT(CS_RSN_WIDTH_CHANGED) && g_fx.ev[0].score == 2u);
    CHECK(reason(&g_fx.ev[0], CS_RSN_WIDTH_CHANGED)->observed == 25);
    CHECK(reason(&g_fx.ev[0], CS_RSN_WIDTH_CHANGED)->expected == 50);

    setup(&g_fx, b);
    x = b[0];
    x.ports = 4;
    CHECK(with(&g_fx, b, 0, x) == 0u);
    CHECK(with(&g_fx, b, 0, x) == 1u);
    CHECK(g_fx.ev[0].reason_mask == BIT(CS_RSN_PORTS_CHANGED) && g_fx.ev[0].score == 2u);
    CHECK(reason(&g_fx.ev[0], CS_RSN_PORTS_CHANGED)->observed == 4);
    CHECK(reason(&g_fx.ev[0], CS_RSN_PORTS_CHANGED)->expected == 2);

    setup(&g_fx, b); /* benign: one odd MIB between good ones */
    CHECK(with(&g_fx, b, 0, x) == 0u);
    for (i = 0; i < 8; i++) {
        CHECK(with(&g_fx, b, 0, b[0]) == 0u);
    }

    setup(&g_fx, b); /* section 8: one port, no SIB1, stronger, on a real cell's key */
    x = lte(MHZ(1940), 10, -3500);
    x.ports = 1;
    CHECK(with(&g_fx, b, 0, x) == 0u);
    CHECK(with(&g_fx, b, 0, x) == 1u);
    CHECK(g_fx.ev[0].reason_mask == (BIT(CS_RSN_LEVEL_JUMP) | BIT(CS_RSN_PORTS_CHANGED)));
    CHECK(g_fx.ev[0].score == 4u && g_fx.ev[0].flags == CS_EVT_UNUSUAL);

    { /* a cell learned without a MIB: the first MIB is stored, not reported */
        cs_rules_config_t c = manual_config();
        cs_obs_t q = no_mib(lte(MHZ(1940), 10, -5000));
        cs_rules_cell_info_t info;
        fx_init(&g_fx, &c, CAP);
        learn(&g_fx, &q, 1, 5);
        for (i = 0; i < 4; i++) {
            CHECK(one(&g_fx, lte(MHZ(1940), 10, -5000)) == 0u);
        }
        CHECK(find_cell(&g_fx, MHZ(1940), 10, &info) && info.nprb == 50u && info.ports == 2u);
    }
}

static void test_barred(void)
{
    cs_obs_t b[3], x, plain;
    g_test = "barred";
    setup(&g_fx, b);
    x = b[0];
    x.flags |= CS_OBS_BARRED;
    CHECK(with(&g_fx, b, 0, x) == 0u);
    CHECK(with(&g_fx, b, 0, x) == 1u);
    CHECK(g_fx.ev[0].reason_mask == BIT(CS_RSN_BARRED_CHANGED) && g_fx.ev[0].score == 1u);
    CHECK(g_fx.ev[0].flags == 0u);
    CHECK(reason(&g_fx.ev[0], CS_RSN_BARRED_CHANGED)->observed == 1);
    CHECK(reason(&g_fx.ev[0], CS_RSN_BARRED_CHANGED)->expected == 0);

    setup(&g_fx, b); /* without SIB1 the LTE barred state is unknown, not "not barred" */
    plain = lte(MHZ(1940), 10, -5000);
    CHECK(with(&g_fx, b, 0, x) == 0u);
    CHECK(with(&g_fx, b, 0, plain) == 0u);
    CHECK(with(&g_fx, b, 0, b[0]) == 0u);
    CHECK(with(&g_fx, b, 0, x) == 1u); /* two of the last three SIB1s were barred */
}

static void test_nr(void)
{
    cs_rules_config_t c = manual_config();
    cs_obs_t n0, x;
    cs_coverage_t cv;
    unsigned i;
    g_test = "nr";
    n0 = nr(MHZ(2130), 500, -5000);
    fx_init(&g_fx, &c, CAP);
    learn(&g_fx, &n0, 1, 12);

    for (i = 0; i < 4; i++) { /* benign: the beam index changes freely */
        x = n0;
        x.nr_ssb = (uint8_t)(i + 1u);
        CHECK(one(&g_fx, x) == 0u);
    }
    x = n0;
    x.nr_kssb = 4;
    CHECK(one(&g_fx, x) == 0u);
    CHECK(one(&g_fx, x) == 1u);
    CHECK(g_fx.ev[0].reason_mask == BIT(CS_RSN_NR_MIB_CHANGED) && g_fx.ev[0].score == 1u);
    CHECK(reason(&g_fx.ev[0], CS_RSN_NR_MIB_CHANGED)->observed == 0x1E040201);
    CHECK(reason(&g_fx.ev[0], CS_RSN_NR_MIB_CHANGED)->expected == 0x1E020201);

    /* barred on NR needs only the MIB */
    fx_init(&g_fx, &c, CAP);
    learn(&g_fx, &n0, 1, 12);
    x = n0;
    x.flags |= CS_OBS_BARRED;
    CHECK(one(&g_fx, x) == 0u);
    CHECK(one(&g_fx, x) == 1u);
    CHECK(g_fx.ev[0].reason_mask == BIT(CS_RSN_BARRED_CHANGED));

    /* an LTE cell with the same PCI and frequency is another cell, and NR coverage counts NR only */
    fx_init(&g_fx, &c, CAP);
    for (i = 0; i < 12; i++) { /* presence needs coverage of the cell's own rat */
        next_scan(&g_fx);
        CHECK(see(&g_fx, n0) == CS_OK);
        cv = cov_all(g_fx.scan, CS_RAT_NR);
        cover_rec(&g_fx, &cv);
    }
    CHECK(cs_rules_set_learning(&g_fx.eng, false) == CS_OK);
    next_scan(&g_fx);
    CHECK(see(&g_fx, lte(MHZ(2130), 500, -5000)) == CS_OK);
    CHECK(status_of(&g_fx).cells == 2u);
    for (i = 0; i < 6; i++) {
        next_scan(&g_fx);
        cv = cov_all(g_fx.scan, CS_RAT_LTE);
        cover_rec(&g_fx, &cv);
        CHECK(g_fx.nev == 0u);
    }
    for (i = 0; i < 5; i++) {
        next_scan(&g_fx);
        cv = cov_all(g_fx.scan, CS_RAT_NR);
        cover_rec(&g_fx, &cv);
    }
    CHECK(g_fx.nev == 1u && g_fx.ev[0].rat == CS_RAT_NR && g_fx.ev[0].reason_mask == BIT(CS_RSN_ABSENT));
}

static void test_outside_plan(void)
{
    cs_rules_config_t c = manual_config();
    cs_obs_t b[3], x;
    g_test = "outside_plan";
    c.nplan = 2;
    c.plan[0].lo_khz = 1930000;
    c.plan[0].hi_khz = 1995000;
    c.plan[1].lo_khz = 2110000;
    c.plan[1].hi_khz = 2360000;
    base_cells(b);

    fx_init(&g_fx, &c, CAP);
    learn(&g_fx, b, 3, 12);
    x = lte(MHZ(2496), 99, -5100);
    CHECK(hear_new(&g_fx, b, x, 2) == 1u);
    CHECK(g_fx.ev[0].reason_mask == (BIT(CS_RSN_NEW_CELL) | BIT(CS_RSN_OUTSIDE_PLAN)));
    CHECK(g_fx.ev[0].score == 4u);
    CHECK(reason(&g_fx.ev[0], CS_RSN_OUTSIDE_PLAN)->observed == 2496000);

    fx_init(&g_fx, &c, CAP);
    learn(&g_fx, b, 3, 12);
    x = lte(1995000, 99, -5100); /* benign: the edge is inside */
    CHECK(hear_new(&g_fx, b, x, 2) == 1u);
    CHECK(g_fx.ev[0].reason_mask == BIT(CS_RSN_NEW_CELL));

    fx_init(&g_fx, &c, CAP);
    learn(&g_fx, b, 3, 12);
    x = lte(1995100, 99, -5100);
    CHECK(hear_new(&g_fx, b, x, 2) == 1u);
    CHECK((g_fx.ev[0].reason_mask & BIT(CS_RSN_OUTSIDE_PLAN)) != 0u);
}

static void test_new_channel(void)
{
    cs_obs_t b[3], x;
    g_test = "new_channel";

    setup(&g_fx, b);
    x = sib(lte(2140400, 99, -5100), 1, 1, 100, 4000);
    CHECK(hear_new(&g_fx, b, x, 2) == 1u);
    CHECK(g_fx.ev[0].reason_mask == (BIT(CS_RSN_NEW_CELL) | BIT(CS_RSN_NEW_CHANNEL)));
    CHECK(g_fx.ev[0].score == 3u && g_fx.ev[0].flags == 0u);
    CHECK(reason(&g_fx.ev[0], CS_RSN_NEW_CHANNEL)->observed == 2140400);

    setup(&g_fx, b); /* benign: the operator already uses this carrier */
    x = sib(lte(2140300, 99, -5100), 1, 1, 100, 4000);
    CHECK(hear_new(&g_fx, b, x, 2) == 1u);
    CHECK(g_fx.ev[0].reason_mask == BIT(CS_RSN_NEW_CELL));
}

/* Carriers at 9600, 9650 and 9550 ppb, frequency check on. */
static void setup_freq(fx_t *f, cs_obs_t b[3], bool check)
{
    cs_rules_config_t c = manual_config();
    c.freq_check = check;
    base_cells(b);
    b[0] = precise(b[0], 9600);
    b[1] = precise(b[1], 9650);
    b[2] = precise(b[2], 9550);
    fx_init(f, &c, CAP);
    learn(f, b, 3, 12);
}

static void test_freq_offset(void)
{
    cs_obs_t b[3], x, moved[3];
    unsigned i, k;
    g_test = "freq_offset";

    /* suspicious: a new cell 2000 ppb above the others (lower correction value) */
    setup_freq(&g_fx, b, true);
    x = precise(lte(MHZ(1940), 99, -5100), 7600);
    CHECK(hear_new(&g_fx, b, x, 2) == 1u);
    CHECK(g_fx.ev[0].reason_mask == (BIT(CS_RSN_NEW_CELL) | BIT(CS_RSN_FREQ_OFFSET)));
    CHECK(g_fx.ev[0].score == 4u);
    CHECK(reason(&g_fx.ev[0], CS_RSN_FREQ_OFFSET)->observed == 2000); /* median 9600 - 7600 */
    CHECK(reason(&g_fx.ev[0], CS_RSN_FREQ_OFFSET)->expected == 0);

    setup_freq(&g_fx, b, true); /* benign: 900 ppb */
    x = precise(lte(MHZ(1940), 99, -5100), 8700);
    CHECK(hear_new(&g_fx, b, x, 2) == 1u);
    CHECK(g_fx.ev[0].reason_mask == BIT(CS_RSN_NEW_CELL));

    setup_freq(&g_fx, b, false); /* benign: the check is off by default */
    x = precise(lte(MHZ(1940), 99, -5100), 7600);
    CHECK(hear_new(&g_fx, b, x, 2) == 1u);
    CHECK(g_fx.ev[0].reason_mask == BIT(CS_RSN_NEW_CELL));

    setup_freq(&g_fx, b, true); /* a learned cell moves against the others */
    x = precise(b[0], 7600);
    CHECK(with(&g_fx, b, 0, x) == 0u);
    CHECK(with(&g_fx, b, 0, x) == 1u);
    CHECK(g_fx.ev[0].reason_mask == BIT(CS_RSN_FREQ_OFFSET) && g_fx.ev[0].score == 2u);
    CHECK(reason(&g_fx.ev[0], CS_RSN_FREQ_OFFSET)->observed == 1950); /* median of 7600 9650 9550, - 7600 */
    CHECK(reason(&g_fx.ev[0], CS_RSN_FREQ_OFFSET)->expected == 0);

    setup_freq(&g_fx, b, true); /* benign: the node's own crystal drifts, all cells move together */
    for (k = 0; k < 3; k++) {
        moved[k] = b[k];
        moved[k].xtal_ppb += 3000;
    }
    for (i = 0; i < 6; i++) {
        CHECK(round_of(&g_fx, moved, 3) == 0u);
    }

    setup_freq(&g_fx, b, true); /* benign: not PRECISE, so not evaluated */
    x = precise(b[0], 7600);
    x.flags = (uint16_t)(x.flags & ~CS_OBS_PRECISE);
    for (i = 0; i < 4; i++) {
        CHECK(with(&g_fx, b, 0, x) == 0u);
    }
}

static unsigned miss_first(fx_t *f, const cs_obs_t b[3])
{
    return round_of(f, &b[1], 2);
}

static void test_absent(void)
{
    cs_obs_t b[3];
    cs_coverage_t cv;
    cs_rules_cell_info_t info;
    unsigned i, k;
    g_test = "absent";

    setup(&g_fx, b); /* suspicious: an always present cell is missed five times */
    for (i = 0; i < 4; i++) {
        CHECK(miss_first(&g_fx, b) == 0u);
    }
    CHECK(find_cell(&g_fx, MHZ(1940), 10, &info) && info.misses_in_row == 4u);
    CHECK(miss_first(&g_fx, b) == 1u);
    CHECK(g_fx.ev[0].reason_mask == BIT(CS_RSN_ABSENT) && g_fx.ev[0].score == 1u);
    CHECK(g_fx.ev[0].pci == 10u && g_fx.ev[0].freq_khz == MHZ(1940) && g_fx.ev[0].cell_id == 1001u);
    CHECK(reason(&g_fx.ev[0], CS_RSN_ABSENT)->observed == 5);
    CHECK(reason(&g_fx.ev[0], CS_RSN_ABSENT)->expected == 100);
    for (i = 0; i < 10; i++) {
        CHECK(miss_first(&g_fx, b) == 0u); /* not repeated within the cooldown */
    }
    CHECK(round_of(&g_fx, b, 3) == 0u);
    CHECK(find_cell(&g_fx, MHZ(1940), 10, &info) && info.misses_in_row == 0u);

    setup(&g_fx, b); /* benign: heard again after four misses */
    for (k = 0; k < 2; k++) {
        for (i = 0; i < 4; i++) {
            CHECK(miss_first(&g_fx, b) == 0u);
        }
        CHECK(round_of(&g_fx, b, 3) == 0u);
    }

    setup(&g_fx, b); /* benign: scans that could not look count no misses */
    for (i = 0; i < 20; i++) {
        next_scan(&g_fx);
        CHECK(see(&g_fx, b[1]) == CS_OK && see(&g_fx, b[2]) == CS_OK);
        cv = cov_all(g_fx.scan, CS_RAT_LTE);
        switch (i % 5u) {
        case 0: cv.no_capture = 1; break;
        case 1: cv.not_tunable = 1; break;
        case 2: cv.flags = CS_COV_STOPPED_EARLY; break;
        case 3: cv.flags = CS_COV_TABLE_FULL; break;
        default: cv.ranges[0].lo_khz = 2000000u; break; /* did not look at 1940 MHz */
        }
        cover_rec(&g_fx, &cv);
        CHECK(g_fx.nev == 0u);
    }
    CHECK(find_cell(&g_fx, MHZ(1940), 10, &info) && info.misses_in_row == 0u);

    setup(&g_fx, b); /* one scan id in two coverage records is one scan */
    for (i = 0; i < 4; i++) {
        next_scan(&g_fx);
        cv = cov_all(g_fx.scan, CS_RAT_LTE);
        cover_rec(&g_fx, &cv);
        cover_rec(&g_fx, &cv);
        CHECK(g_fx.nev == 0u);
    }

    { /* benign: a cell that is often missed, and a cell with too little history */
        cs_rules_config_t c = manual_config();
        fx_init(&g_fx, &c, CAP);
        base_cells(b);
        for (i = 0; i < 24; i++) {
            (void)round_of(&g_fx, (i & 1u) != 0u ? b : &b[1], (i & 1u) != 0u ? 3u : 2u);
        }
        CHECK(cs_rules_set_learning(&g_fx.eng, false) == CS_OK);
        for (i = 0; i < 12; i++) {
            CHECK(miss_first(&g_fx, b) == 0u);
        }
        fx_init(&g_fx, &c, CAP);
        learn(&g_fx, b, 3, 9);
        for (i = 0; i < 12; i++) {
            CHECK(miss_first(&g_fx, b) == 0u);
        }
    }
}

static void test_short_lived(void)
{
    cs_obs_t b[3], x;
    cs_rules_cell_info_t info;
    unsigned i;
    g_test = "short_lived";

    setup(&g_fx, b); /* a reported strong cell goes away */
    x = sib(lte(MHZ(1940), 99, -4000), 999, 99, 7777, 500);
    CHECK(hear_new(&g_fx, b, x, 4) == 0u);
    CHECK(round_of(&g_fx, b, 3) == 0u);
    CHECK(round_of(&g_fx, b, 3) == 0u);
    CHECK(round_of(&g_fx, b, 3) == 1u);
    CHECK(g_fx.ev[0].reason_mask == BIT(CS_RSN_SHORT_LIVED) && g_fx.ev[0].pci == 99u);
    /* previous score: NEW_CELL 2 + NEW_PLMN 2 + NEW_TAC 2 + STRONG_NEW 2 = 8 */
    CHECK(g_fx.ev[0].score == 9u && g_fx.ev[0].flags == CS_EVT_UNUSUAL);
    CHECK(reason(&g_fx.ev[0], CS_RSN_SHORT_LIVED)->points == 9u);
    CHECK(reason(&g_fx.ev[0], CS_RSN_SHORT_LIVED)->observed == 4);
    CHECK(reason(&g_fx.ev[0], CS_RSN_SHORT_LIVED)->expected == 0);
    CHECK(g_fx.ev[0].cell_id == 500u && g_fx.ev[0].tac == 7777u);
    CHECK(!find_cell(&g_fx, MHZ(1940), 99, &info) && status_of(&g_fx).cells == 3u);

    /* coming and going within the cooldown says nothing new */
    for (i = 0; i < 3; i++) {
        CHECK(hear_new(&g_fx, b, x, 2) == 0u);
        CHECK(plus(&g_fx, b, x) == 0u);
        CHECK(round_of(&g_fx, b, 3) == 0u);
        CHECK(round_of(&g_fx, b, 3) == 0u);
        CHECK(round_of(&g_fx, b, 3) == 0u);
    }
    g_fx.now += 86400000u; /* after the cooldown it is news again */
    CHECK(plus(&g_fx, b, x) == 0u);
    CHECK(plus(&g_fx, b, x) == 1u);
    CHECK((g_fx.ev[0].reason_mask & BIT(CS_RSN_NEW_CELL)) != 0u);

    setup(&g_fx, b); /* benign: a weak new cell scores 2, gone it scores 3 and stays below the report score */
    x = no_mib(lte(MHZ(1940), 99, -5300));
    CHECK(hear_new(&g_fx, b, x, 3) == 1u);
    (void)round_of(&g_fx, b, 3);
    (void)round_of(&g_fx, b, 3);
    CHECK(round_of(&g_fx, b, 3) == 1u);
    CHECK(g_fx.ev[0].score == 3u && g_fx.ev[0].flags == 0u);

    setup(&g_fx, b); /* never confirmed: dropped without a word once unheard for the window */
    CHECK(plus(&g_fx, b, lte(MHZ(1940), 99, -4000)) == 0u);
    for (i = 0; i < 25; i++) {
        CHECK(round_of(&g_fx, b, 3) == 0u);
    }
    CHECK(status_of(&g_fx).cells == 3u);
}

/* ---- repetition, first decode, gradual change --------------------------------------------------- */

static void test_cooldown(void)
{
    cs_obs_t b[3], x;
    unsigned i;
    g_test = "cooldown";
    setup(&g_fx, b);
    x = sib(b[0], 1, 1, 100, 5001);
    CHECK(with(&g_fx, b, 0, x) == 0u);
    CHECK(with(&g_fx, b, 0, x) == 1u);
    for (i = 0; i < 10; i++) {
        CHECK(with(&g_fx, b, 0, x) == 0u);
    }
    x.ports = 4; /* a new reason: one event with everything that holds */
    CHECK(with(&g_fx, b, 0, x) == 0u);
    CHECK(with(&g_fx, b, 0, x) == 1u);
    CHECK(g_fx.ev[0].reason_mask == (BIT(CS_RSN_IDENTITY_CHANGED) | BIT(CS_RSN_PORTS_CHANGED)));
    CHECK(g_fx.ev[0].score == 6u);
    CHECK(with(&g_fx, b, 0, x) == 0u);
    g_fx.now += 86400000u;
    (void)with(&g_fx, b, 0, x);
    CHECK(g_fx.nev == 1u && g_fx.ev[0].score == 6u);
    CHECK(with(&g_fx, b, 0, x) == 0u);
}

static void test_first_sib_after_learning(void)
{
    cs_rules_config_t c = manual_config();
    cs_obs_t b[3], four[4], x;
    cs_rules_cell_info_t info;
    unsigned i;
    g_test = "first_sib";
    base_cells(b);
    memcpy(four, b, 3 * sizeof b[0]);
    four[3] = lte(MHZ(2150), 40, -5600); /* never decoded while learning */
    fx_init(&g_fx, &c, CAP);
    learn(&g_fx, four, 4, 12);
    CHECK(find_cell(&g_fx, MHZ(2150), 40, &info) && !info.has_identity);
    four[3] = sib(four[3], 1, 1, 100, 1004);
    for (i = 0; i < 4; i++) {
        CHECK(round_of(&g_fx, four, 4) == 0u);
    }
    CHECK(find_cell(&g_fx, MHZ(2150), 40, &info) && info.has_identity && info.cell_id == 1004u);

    four[3] = lte(MHZ(2150), 40, -5600);
    fx_init(&g_fx, &c, CAP);
    learn(&g_fx, four, 4, 12);
    x = sib(four[3], 999, 99, 5, 9);
    four[3] = x;
    CHECK(round_of(&g_fx, four, 4) == 0u);
    CHECK(round_of(&g_fx, four, 4) == 1u);
    CHECK(g_fx.ev[0].reason_mask == (BIT(CS_RSN_NEW_PLMN) | BIT(CS_RSN_NEW_TAC)));
    CHECK(g_fx.ev[0].score == 4u);
    for (i = 0; i < 3; i++) {
        CHECK(round_of(&g_fx, four, 4) == 0u);
    }
    CHECK(find_cell(&g_fx, MHZ(2150), 40, &info) && !info.has_identity); /* reported, so not baseline */
}

static void test_gradual_change(void)
{
    cs_obs_t b[3], x;
    cs_rules_cell_info_t info;
    unsigned i;
    g_test = "gradual_change";
    setup(&g_fx, b);
    x = b[0];
    for (i = 0; i < 300; i++) { /* 2.99 dB over 300 scans is followed */
        x.signal_cdb = (int16_t)(-5000 + (int)i);
        CHECK(with(&g_fx, b, 0, x) == 0u);
    }
    CHECK(find_cell(&g_fx, MHZ(1940), 10, &info) && info.level_cdb > -4800 && info.level_cdb <= -4700);

    setup(&g_fx, b); /* a sudden step is not absorbed into the baseline */
    x = b[0];
    x.signal_cdb = -3500;
    for (i = 0; i < 200; i++) {
        (void)with(&g_fx, b, 0, x);
    }
    CHECK(find_cell(&g_fx, MHZ(1940), 10, &info) && info.level_cdb == -5000);

    setup(&g_fx, b); /* another receiver gain restarts the level statistics instead of looking like a jump */
    x = b[0];
    x.signal_cdb = -2000;
    x.rx_gain = 50;
    for (i = 0; i < 4; i++) {
        CHECK(with(&g_fx, b, 0, x) == 0u);
    }
    CHECK(find_cell(&g_fx, MHZ(1940), 10, &info) && info.level_cdb == -2000);
}

/* ---- evasion: a rogue that keeps the engine from confirming, counting or storing it -------------- */

/* Events with `code` over `n` rounds in which cell 0 of the neighbourhood shows seq[i % len]. */
static unsigned replay_cell0(fx_t *f, const cs_obs_t b[3], const cs_obs_t *seq, unsigned len, unsigned n,
                             unsigned code)
{
    unsigned i, k, hits = 0;
    for (i = 0; i < n; i++) {
        const unsigned m = with(f, b, 0, seq[i % len]);
        for (k = 0; k < m; k++) {
            hits += (g_fx.ev[k].reason_mask & BIT(code)) != 0u;
        }
    }
    return hits;
}

static void test_identity_that_will_not_hold_still(void)
{
    cs_obs_t b[3], seq[2];
    unsigned i, total;
    g_test = "rotating_identity";

    setup(&g_fx, b); /* two false cell identities in turn */
    seq[0] = sib(b[0], 1, 1, 100, 555);
    seq[1] = sib(b[0], 1, 1, 100, 556);
    CHECK(replay_cell0(&g_fx, b, seq, 2, 100, CS_RSN_IDENTITY_CHANGED) == 1u); /* once per cooldown */

    setup(&g_fx, b); /* a new identity and tracking area on every sighting */
    total = 0;
    for (i = 0; i < 100; i++) {
        const unsigned n = with(&g_fx, b, 0, sib(b[0], 1, 1, (uint16_t)(200u + i), 2000u + i));
        if (i == 1u) {
            CHECK(n == 1u && g_fx.ev[0].score >= 4u && g_fx.ev[0].cell_id == 2001u); /* the latest value */
        }
        total += n;
    }
    CHECK(total == 1u);

    setup(&g_fx, b); /* the false one every other sighting, the real one between */
    seq[0] = sib(b[0], 1, 1, 100, 555);
    seq[1] = b[0];
    CHECK(replay_cell0(&g_fx, b, seq, 2, 100, CS_RSN_IDENTITY_CHANGED) == 1u);

    setup(&g_fx, b); /* another network, every other sighting */
    seq[0] = sib(b[0], 999, 99, 7777, 500);
    seq[1] = b[0];
    CHECK(replay_cell0(&g_fx, b, seq, 2, 100, CS_RSN_PLMN_CHANGED) == 1u);

    setup(&g_fx, b); /* port count alternating with the real one */
    seq[0] = b[0];
    seq[0].ports = 4;
    seq[1] = b[0];
    CHECK(replay_cell0(&g_fx, b, seq, 2, 100, CS_RSN_PORTS_CHANGED) == 1u);

    setup(&g_fx, b); /* two differing among the last eight sightings is the limit: 7 apart counts ... */
    CHECK(with(&g_fx, b, 0, sib(b[0], 1, 1, 100, 555)) == 0u);
    for (i = 0; i < 6; i++) {
        CHECK(with(&g_fx, b, 0, b[0]) == 0u);
    }
    CHECK(with(&g_fx, b, 0, sib(b[0], 1, 1, 100, 555)) == 1u);

    setup(&g_fx, b); /* ... and 8 apart does not (benign: rare odd decodes) */
    for (i = 0; i < 40; i++) {
        CHECK(with(&g_fx, b, 0, (i % 8u) == 0u ? sib(b[0], 1, 1, 100, 555) : b[0]) == 0u);
    }
}

static void test_added_network(void)
{
    cs_obs_t b[3], x, shared[3];
    cs_rules_config_t c = manual_config();
    g_test = "added_plmn";

    setup(&g_fx, b); /* suspicious: a learned cell starts to list a second, unknown network */
    x = b[0];
    x.nplmn = 2;
    x.plmn[1] = plmn2(999, 99);
    CHECK(with(&g_fx, b, 0, x) == 0u);
    CHECK(with(&g_fx, b, 0, x) == 1u);
    CHECK(g_fx.ev[0].reason_mask == (BIT(CS_RSN_NEW_PLMN) | BIT(CS_RSN_PLMN_CHANGED)));
    CHECK(g_fx.ev[0].score == 6u && g_fx.ev[0].flags == CS_EVT_UNUSUAL);
    CHECK(reason(&g_fx.ev[0], CS_RSN_PLMN_CHANGED)->observed == 9990992);
    CHECK(reason(&g_fx.ev[0], CS_RSN_PLMN_CHANGED)->expected == 10012);
    CHECK(reason(&g_fx.ev[0], CS_RSN_NEW_PLMN)->observed == 9990992);

    setup(&g_fx, b); /* suspicious: a new weak cell whose unknown network is listed second */
    x = sib(lte(MHZ(1940), 99, -5300), 1, 1, 100, 4000);
    x.nplmn = 2;
    x.plmn[1] = plmn2(999, 99);
    CHECK(hear_new(&g_fx, b, x, 2) == 1u);
    CHECK(g_fx.ev[0].reason_mask == (BIT(CS_RSN_NEW_CELL) | BIT(CS_RSN_NEW_PLMN)));
    CHECK(g_fx.ev[0].score == 4u);
    CHECK(reason(&g_fx.ev[0], CS_RSN_NEW_PLMN)->observed == 9990992);

    memcpy(shared, b, sizeof shared); /* benign: the same list in another order, or a shorter one */
    shared[0].nplmn = 2;
    shared[0].plmn[1] = plmn2(1, 2);
    fx_init(&g_fx, &c, CAP);
    learn(&g_fx, shared, 3, 12);
    x = shared[0];
    x.plmn[0] = plmn2(1, 2);
    x.plmn[1] = plmn2(1, 1);
    CHECK(with(&g_fx, shared, 0, x) == 0u);
    CHECK(with(&g_fx, shared, 0, x) == 0u);
    CHECK(with(&g_fx, shared, 0, b[0]) == 0u);
    CHECK(with(&g_fx, shared, 0, b[0]) == 0u);

    fx_init(&g_fx, &c, CAP); /* suspicious: the learned first network is gone */
    learn(&g_fx, shared, 3, 12);
    x = sib(shared[0], 1, 2, 100, 1001);
    CHECK(with(&g_fx, shared, 0, x) == 0u);
    CHECK(with(&g_fx, shared, 0, x) == 1u);
    CHECK(g_fx.ev[0].reason_mask == BIT(CS_RSN_PLMN_CHANGED));
}

static void test_logged_reasons_do_not_hide_an_unusual_one(void)
{
    cs_obs_t b[3], ports, level, both;
    unsigned i;
    g_test = "preburn";
    setup(&g_fx, b);
    ports = b[0];
    ports.ports = 1;
    level = b[0];
    level.signal_cdb = -3000;
    both = level;
    both.ports = 1;
    CHECK(with(&g_fx, b, 0, ports) == 0u);
    CHECK(with(&g_fx, b, 0, ports) == 1u);
    CHECK(g_fx.ev[0].score == 2u && g_fx.ev[0].flags == 0u);
    for (i = 0; i < 9; i++) { /* long enough for the port sightings to stop counting */
        CHECK(with(&g_fx, b, 0, b[0]) == 0u);
    }
    CHECK(with(&g_fx, b, 0, level) == 0u);
    CHECK(with(&g_fx, b, 0, level) == 1u);
    CHECK(g_fx.ev[0].score == 2u && g_fx.ev[0].flags == 0u);
    CHECK(with(&g_fx, b, 0, both) == 0u);
    CHECK(with(&g_fx, b, 0, both) == 1u); /* score 4: not reported as such before */
    CHECK(g_fx.ev[0].score == 4u && g_fx.ev[0].flags == CS_EVT_UNUSUAL);
    CHECK(g_fx.ev[0].reason_mask == (BIT(CS_RSN_LEVEL_JUMP) | BIT(CS_RSN_PORTS_CHANGED)));
    for (i = 0; i < 20; i++) {
        CHECK(with(&g_fx, b, 0, both) == 0u); /* and then once per cooldown */
    }
}

static void test_slow_ramp(void)
{
    cs_obs_t b[3], x;
    cs_rules_cell_info_t info;
    unsigned i, k, unusual = 0;
    g_test = "slow_ramp";
    setup(&g_fx, b);
    x = b[0];
    x.ports = 1;
    for (i = 1; i <= 160; i++) { /* a one-port copy raising its power 0.15 dB a sighting, to +20 dB */
        unsigned n;
        x.signal_cdb = (int16_t)(-5000 + (int)(i < 134u ? i : 134u) * 15);
        n = with(&g_fx, b, 0, x);
        for (k = 0; k < n; k++) {
            unusual += (g_fx.ev[k].flags & CS_EVT_UNUSUAL) != 0u;
        }
    }
    CHECK(unusual == 1u);
    /* the learned level may follow by 3 dB and no further */
    CHECK(find_cell(&g_fx, MHZ(1940), 10, &info) && info.level_cdb == -4700);
}

static void test_table_under_pressure(void)
{
    cs_rules_config_t c = manual_config();
    cs_obs_t b[3], x, all[CAP + 1u];
    cs_rules_cell_info_t info;
    unsigned i, k, n, hits;
    g_test = "table_pressure";
    base_cells(b);
    x = sib(lte(MHZ(2150), 400, -3000), 999, 99, 7777, 500);

    setup(&g_fx, b); /* decoys heard once each while learning cannot take every slot */
    CHECK(cs_rules_set_learning(&g_fx.eng, true) == CS_OK);
    for (i = 0; i < CAP; i++) {
        next_scan(&g_fx);
        (void)see(&g_fx, lte(MHZ(1960), (uint16_t)(100u + i), -6000));
    }
    CHECK(cs_rules_set_learning(&g_fx.eng, false) == CS_OK);
    CHECK(status_of(&g_fx).cells == CAP - CAP / 8u);
    CHECK(status_of(&g_fx).table_full != 0u);
    hits = 0;
    for (i = 0; i < 3; i++) {
        next_scan(&g_fx);
        CHECK(see(&g_fx, x) == CS_OK);
        hits += g_fx.nev;
    }
    CHECK(hits == 1u);

    memcpy(all, b, 3 * sizeof b[0]); /* confirmed decoys on air after learning */
    for (i = 3; i < CAP; i++) {
        all[i] = lte(MHZ(1960), (uint16_t)(100u + i), (int16_t)(-6000 + (int)i));
    }
    setup(&g_fx, b);
    for (i = 0; i < 3; i++) {
        (void)round_of(&g_fx, all, CAP);
    }
    CHECK(status_of(&g_fx).cells == CAP && status_of(&g_fx).table_full == 0u);
    all[CAP] = x;
    hits = 0;
    for (i = 0; i < 6; i++) {
        next_scan(&g_fx);
        CHECK(see(&g_fx, x) == CS_OK); /* the stronger newcomer displaces the weakest decoy and stays */
        for (k = 0; k < CAP; k++) {
            (void)see(&g_fx, all[k]);
        }
        for (n = 0; n < g_fx.nev; n++) {
            hits += g_fx.ev[n].pci == 400u;
        }
        cover(&g_fx);
    }
    CHECK(hits == 1u);
    CHECK(find_cell(&g_fx, MHZ(2150), 400, &info) && info.sightings == 6u);
    CHECK(!find_cell(&g_fx, MHZ(1960), 103, &info));
    CHECK(status_of(&g_fx).table_full != 0u);

    fx_init(&g_fx, &c, 4); /* a learned cell unheard for three days gives way */
    all[3] = lte(MHZ(2150), 40, -5000);
    memcpy(all, b, 3 * sizeof b[0]);
    learn(&g_fx, all, 4, 3);
    g_fx.now += 3u * 86400000u;
    (void)round_of(&g_fx, b, 3);
    next_scan(&g_fx);
    CHECK(see(&g_fx, lte(MHZ(2160), 98, -5100)) == CS_OK);
    CHECK(!find_cell(&g_fx, MHZ(2150), 40, &info) && find_cell(&g_fx, MHZ(1940), 10, &info));
}

/* ---- evasions found by the second review ---------------------------------------------------------- */

/* `rounds` scans of the neighbourhood in which `x` is on air in every `period`th. Returns how many events at the
 * report score named it, and in *logged the others. */
static unsigned pulse(fx_t *f, const cs_obs_t b[3], cs_obs_t x, unsigned period, unsigned rounds,
                      unsigned *logged)
{
    unsigned i, k, unusual = 0;
    *logged = 0;
    for (i = 0; i < rounds; i++) {
        const unsigned n = (i % period) == 0u ? plus(f, b, x) : round_of(f, b, 3);
        for (k = 0; k < n; k++) {
            if (f->ev[k].pci == x.pci && f->ev[k].flags == CS_EVT_UNUSUAL) {
                unusual++;
            } else {
                (*logged)++;
            }
        }
    }
    return unusual;
}

static void test_pulsing_new_cell(void)
{
    cs_obs_t b[3], x;
    cs_rules_cell_info_t info;
    unsigned logged = 0;
    g_test = "pulsing";
    x = sib(lte(MHZ(1960), 77, -1000), 999, 99, 7777, 500);

    /* One scan in four (30 s every 2 min): reported as new, then as short-lived, once each in the cooldown. */
    setup(&g_fx, b);
    CHECK(pulse(&g_fx, b, x, 4, 40, &logged) == 2u && logged == 0u);

    /* A gap of exactly the window (20 scans of 30 s) is still the same cell: its second sighting confirms it. */
    setup(&g_fx, b);
    CHECK(pulse(&g_fx, b, x, 20, 21, &logged) == 1u && logged == 0u);

    /* The limit that remains: one scan longer and it is forgotten between appearances. */
    setup(&g_fx, b);
    CHECK(pulse(&g_fx, b, x, 21, 210, &logged) == 0u && logged == 0u);
    CHECK(!find_cell(&g_fx, MHZ(1960), 77, &info) || info.sightings == 1u);
}

/* The real cells are jammed (or otherwise unheard) for longer than the window, then a cell without SIB1 appears. */
static void test_jam_then_new_cell(void)
{
    cs_obs_t b[3], x;
    cs_rules_cell_info_t info;
    unsigned i;
    g_test = "jam_then_new";
    x = lte(MHZ(1960), 77, -4100);
    x.ports = 1;

    setup(&g_fx, b); /* 30 minutes of nothing */
    for (i = 0; i < 60; i++) {
        (void)round_of(&g_fx, NULL, 0);
    }
    CHECK(one(&g_fx, x) == 0u);
    CHECK(one(&g_fx, x) == 1u);
    CHECK(g_fx.ev[0].reason_mask == (BIT(CS_RSN_NEW_CELL) | BIT(CS_RSN_STRONG_NEW)));
    CHECK(g_fx.ev[0].score == 4u && g_fx.ev[0].flags == CS_EVT_UNUSUAL);
    CHECK(reason(&g_fx.ev[0], CS_RSN_STRONG_NEW)->expected == -5100);

    setup(&g_fx, b); /* benign: 999 cdB over the learned median */
    g_fx.now += 1800000;
    x.signal_cdb = -4101;
    CHECK(one(&g_fx, x) == 0u);
    CHECK(one(&g_fx, x) == 1u);
    CHECK(g_fx.ev[0].reason_mask == BIT(CS_RSN_NEW_CELL));

    /* A RAT with fewer than two learned cells has no reference: the documented limit. */
    setup(&g_fx, b);
    for (i = 0; i < 2; i++) {
        next_scan(&g_fx);
        CHECK(see(&g_fx, nr(MHZ(1960), 501, 3000)) == CS_OK);
        {
            cs_coverage_t c = cov_all(g_fx.scan, CS_RAT_NR);
            cover_rec(&g_fx, &c);
        }
    }
    CHECK(g_fx.nev == 1u && g_fx.ev[0].reason_mask == BIT(CS_RSN_NEW_CELL) && g_fx.ev[0].score == 2u);
    CHECK(find_cell(&g_fx, MHZ(1960), 501, &info));
}

/* A learned cell whose SIB1 was never read, then shows the identity another learned cell has. */
static void test_first_sib_with_a_reused_identity(void)
{
    cs_rules_config_t c = manual_config();
    cs_obs_t b[3], four[4];
    cs_rules_cell_info_t info;
    unsigned i, n = 0;
    g_test = "first_sib_reused";
    base_cells(b);
    memcpy(four, b, 3 * sizeof b[0]);
    four[3] = lte(MHZ(2150), 40, -5600);
    fx_init(&g_fx, &c, CAP);
    learn(&g_fx, four, 4, 12);
    four[3] = sib(four[3], 1, 1, 100, 1001); /* the identity of the cell on 1940 */
    CHECK(round_of(&g_fx, four, 4) == 0u);
    CHECK(round_of(&g_fx, four, 4) == 1u);
    CHECK(g_fx.ev[0].pci == 40u && g_fx.ev[0].reason_mask == BIT(CS_RSN_IDENTITY_REUSED));
    CHECK(g_fx.ev[0].score == 3u && g_fx.ev[0].flags == 0u);
    CHECK(reason(&g_fx.ev[0], CS_RSN_IDENTITY_REUSED)->observed == 2150000);
    CHECK(reason(&g_fx.ev[0], CS_RSN_IDENTITY_REUSED)->expected == 1940000);
    for (i = 0; i < 20; i++) {
        n += round_of(&g_fx, four, 4);
    }
    CHECK(n == 0u);
    CHECK(find_cell(&g_fx, MHZ(2150), 40, &info) && !info.has_identity); /* not taken into the baseline */
}

/* The documented limit of the common shift: a transmitter that raises half of the learned cells moves it. */
static void test_common_shift_can_be_driven(void)
{
    unsigned k, i, unusual;
    g_test = "driven_shift";
    for (k = 1; k <= 2u; k++) {
        cs_rules_config_t c = manual_config();
        cs_obs_t four[4];
        base_cells(four);
        four[3] = sib(lte(MHZ(2150), 40, -5100), 1, 1, 100, 1004);
        fx_init(&g_fx, &c, CAP);
        learn(&g_fx, four, 4, 12);
        for (i = 0; i < k; i++) {
            four[i].signal_cdb = (int16_t)(four[i].signal_cdb + 2000);
            four[i].ports = 4;
        }
        unusual = 0;
        for (i = 0; i < 10; i++) {
            const unsigned n = round_of(&g_fx, four, 4);
            unsigned j;
            for (j = 0; j < n; j++) {
                unusual += g_fx.ev[j].flags == CS_EVT_UNUSUAL;
            }
        }
        CHECK(k == 1u ? unusual == 1u : unusual == 0u);
    }
}

/* ---- learning, operator actions, table, persistence, arguments ---------------------------------- */

static void test_learning(void)
{
    cs_rules_config_t c = manual_config();
    cs_obs_t b[3], x;
    cs_rules_cell_info_t info;
    cs_rules_status_t s;
    uint64_t before;
    unsigned i;
    g_test = "learning";
    base_cells(b);

    fx_init(&g_fx, &c, CAP); /* learning emits nothing, whatever it hears */
    CHECK(status_of(&g_fx).learning && status_of(&g_fx).cells == 0u && status_of(&g_fx).capacity == CAP);
    for (i = 0; i < 12; i++) {
        x = sib(b[0], 999, 99, (uint16_t)i, i);
        x.signal_cdb = (int16_t)(-9000 + (int)i * 700);
        CHECK(with(&g_fx, b, 0, x) == 0u);
    }
    for (i = 0; i < 8; i++) {
        CHECK(round_of(&g_fx, &b[1], 2) == 0u);
    }
    CHECK(status_of(&g_fx).learned == 3u);

    c.learn_duration_ms = 100000; /* ends by itself after that much learning time */
    fx_init(&g_fx, &c, CAP);
    for (i = 0; i < 4; i++) {
        CHECK(round_of(&g_fx, b, 3) == 0u);
    }
    s = status_of(&g_fx);
    CHECK(s.learning && s.learned_ms == 3u * STEP_MS); /* the first call adds nothing */
    CHECK(round_of(&g_fx, b, 3) == 0u);
    s = status_of(&g_fx);
    CHECK(!s.learning && s.learned_ms >= 100000u);

    /* re-entering learning keeps what is known, restarts the clock and takes changes into the baseline */
    CHECK(cs_rules_set_learning(&g_fx.eng, true) == CS_OK);
    s = status_of(&g_fx);
    CHECK(s.learning && s.learned_ms == 0u && s.cells == 3u && s.learned == 3u);
    x = sib(b[0], 1, 1, 100, 5001);
    CHECK(with(&g_fx, b, 0, x) == 0u);
    CHECK(cs_rules_set_learning(&g_fx.eng, false) == CS_OK);
    for (i = 0; i < 4; i++) {
        CHECK(with(&g_fx, b, 0, x) == 0u);
    }
    CHECK(find_cell(&g_fx, MHZ(1940), 10, &info) && info.cell_id == 5001u);

    /* a clock that goes backwards counts as no time */
    c.learn_duration_ms = 0;
    fx_init(&g_fx, &c, CAP);
    CHECK(round_of(&g_fx, b, 3) == 0u);
    CHECK(round_of(&g_fx, b, 3) == 0u);
    before = status_of(&g_fx).learned_ms;
    g_fx.now = 5;
    CHECK(see(&g_fx, b[0]) == CS_OK);
    CHECK(status_of(&g_fx).learned_ms == before);
    g_fx.now = 105;
    CHECK(see(&g_fx, b[0]) == CS_OK);
    CHECK(status_of(&g_fx).learned_ms == before + 100u);
}

static void test_accept_and_forget(void)
{
    cs_obs_t b[3], x, changed;
    cs_rules_cell_info_t info;
    unsigned i;
    g_test = "accept_forget";
    setup(&g_fx, b);
    x = sib(lte(2145000, 99, -4000), 999, 99, 7777, 500);
    changed = sib(b[0], 1, 1, 100, 5001);
    for (i = 0; i < 2; i++) {
        cs_obs_t r[4];
        r[0] = changed;
        r[1] = b[1];
        r[2] = b[2];
        r[3] = x;
        (void)round_of(&g_fx, r, 4);
    }
    CHECK(g_fx.nev == 2u);
    CHECK(cs_rules_accept(&g_fx.eng, CS_RAT_LTE, 2145100, 99) == CS_OK); /* matched within 300 kHz */
    CHECK(cs_rules_accept(&g_fx.eng, CS_RAT_LTE, 1940000, 10) == CS_OK);
    CHECK(find_cell(&g_fx, 2145000, 99, &info) && info.learned && info.level_cdb == -4000 &&
          info.plmn.mcc == 999u && info.tac == 7777u && info.cell_id == 500u);
    CHECK(find_cell(&g_fx, MHZ(1940), 10, &info) && info.cell_id == 5001u);
    g_fx.now += 90000000u;
    for (i = 0; i < 4; i++) {
        cs_obs_t r[4];
        r[0] = changed;
        r[1] = b[1];
        r[2] = b[2];
        r[3] = x;
        CHECK(round_of(&g_fx, r, 4) == 0u);
    }

    CHECK(cs_rules_accept(&g_fx.eng, CS_RAT_LTE, 1940000, 11) == CS_ERR_EMPTY);
    CHECK(cs_rules_accept(&g_fx.eng, CS_RAT_NR, 1940000, 10) == CS_ERR_EMPTY);
    CHECK(cs_rules_forget(&g_fx.eng, CS_RAT_LTE, 2145000, 99) == CS_OK);
    CHECK(cs_rules_forget(&g_fx.eng, CS_RAT_LTE, 2145000, 99) == CS_ERR_EMPTY);
    CHECK(status_of(&g_fx).cells == 3u && status_of(&g_fx).learned == 3u);
    CHECK(cs_rules_accept(&g_fx.eng, 7, 2145000, 99) == CS_ERR_ARG);
    CHECK(cs_rules_forget(NULL, CS_RAT_LTE, 2145000, 99) == CS_ERR_ARG);
}

static void test_table_full(void)
{
    cs_rules_config_t c = manual_config();
    cs_obs_t b[3];
    cs_rules_cell_info_t info;
    unsigned i;
    g_test = "table_full";
    base_cells(b);

    fx_init(&g_fx, &c, 3); /* learned cells are never evicted */
    learn(&g_fx, b, 3, 12);
    next_scan(&g_fx);
    CHECK(see(&g_fx, lte(MHZ(2150), 99, -4000)) == CS_ERR_SPACE);
    CHECK(g_fx.nev == 0u && status_of(&g_fx).table_full == 1u && status_of(&g_fx).cells == 3u);
    CHECK(see(&g_fx, b[0]) == CS_OK); /* known cells still update */

    fx_init(&g_fx, &c, 4); /* the oldest unconfirmed cell makes room */
    learn(&g_fx, b, 3, 12);
    next_scan(&g_fx);
    CHECK(see(&g_fx, lte(MHZ(2150), 99, -5100)) == CS_OK);
    next_scan(&g_fx);
    CHECK(see(&g_fx, lte(MHZ(2160), 98, -5100)) == CS_OK);
    CHECK(status_of(&g_fx).cells == 4u && status_of(&g_fx).table_full == 0u);
    CHECK(!find_cell(&g_fx, MHZ(2150), 99, &info) && find_cell(&g_fx, MHZ(2160), 98, &info));
    CHECK(find_cell(&g_fx, MHZ(1940), 10, &info));

    fx_init(&g_fx, &c, 4); /* a confirmed, reported cell is not evicted */
    learn(&g_fx, b, 3, 12);
    for (i = 0; i < 2; i++) {
        next_scan(&g_fx);
        CHECK(see(&g_fx, lte(MHZ(2150), 99, -5100)) == CS_OK);
    }
    next_scan(&g_fx);
    CHECK(see(&g_fx, lte(MHZ(2160), 98, -5100)) == CS_ERR_SPACE);
    CHECK(find_cell(&g_fx, MHZ(2150), 99, &info));
}

static void test_events_that_do_not_fit(void)
{
    cs_obs_t b[3];
    cs_coverage_t cv;
    cs_event_t e[1];
    uint16_t n;
    unsigned i;
    g_test = "dropped";
    setup(&g_fx, b);
    for (i = 0; i < 5; i++) { /* all three disappear together */
        next_scan(&g_fx);
        cv = cov_all(g_fx.scan, CS_RAT_LTE);
        n = 7;
        CHECK(cs_rules_cover(&g_fx.eng, &cv, g_fx.now, e, 1, &n) == CS_OK);
    }
    CHECK(n == 1u && status_of(&g_fx).events_dropped == 2u);

    setup(&g_fx, b);
    for (i = 0; i < 5; i++) {
        next_scan(&g_fx);
        cv = cov_all(g_fx.scan, CS_RAT_LTE);
        n = 7;
        CHECK(cs_rules_cover(&g_fx.eng, &cv, g_fx.now, NULL, 0, &n) == CS_OK);
        CHECK(n == 0u);
    }
    CHECK(status_of(&g_fx).events_dropped == 3u);
}

static void test_more_than_eight_reasons(void)
{
    cs_obs_t b[3], x;
    g_test = "nine_reasons";
    setup_freq(&g_fx, b, true);
    x = precise(sib(b[0], 999, 99, 7777, 5001), 7600);
    x.flags |= CS_OBS_BARRED;
    x.nprb = 25;
    x.ports = 4;
    x.signal_cdb = -3000;
    CHECK(with(&g_fx, b, 0, x) == 0u);
    CHECK(with(&g_fx, b, 0, x) == 1u);
    CHECK(g_fx.ev[0].reason_mask ==
          (BIT(CS_RSN_NEW_PLMN) | BIT(CS_RSN_NEW_TAC) | BIT(CS_RSN_IDENTITY_CHANGED) |
           BIT(CS_RSN_PLMN_CHANGED) | BIT(CS_RSN_LEVEL_JUMP) | BIT(CS_RSN_WIDTH_CHANGED) |
           BIT(CS_RSN_PORTS_CHANGED) | BIT(CS_RSN_BARRED_CHANGED) | BIT(CS_RSN_FREQ_OFFSET)));
    CHECK(g_fx.ev[0].nreasons == 8u && g_fx.ev[0].score == 21u); /* 2+2+4+4+2+2+2+1+2 */
}

#define SAVE_BYTES CS_RULES_SAVE_MAX(CAP)

static uint8_t g_save[SAVE_BYTES];
static uint8_t g_again[SAVE_BYTES];
static fx_t g_other;

static bool same_cells(const fx_t *a, const fx_t *b)
{
    cs_rules_status_t s = status_of(a), t = status_of(b);
    uint16_t i;
    if (s.cells != t.cells || s.learned != t.learned || s.learning != t.learning || s.learned_ms != t.learned_ms) {
        return false;
    }
    for (i = 0; i < s.cells; i++) {
        cs_rules_cell_info_t x, y;
        if (cs_rules_cell_at(&a->eng, i, &x) != CS_OK || cs_rules_cell_at(&b->eng, i, &y) != CS_OK) {
            return false;
        }
        if (x.freq_khz != y.freq_khz || x.pci != y.pci || x.rat != y.rat || x.learned != y.learned ||
            x.has_identity != y.has_identity || x.plmn.mcc != y.plmn.mcc || x.plmn.mnc != y.plmn.mnc ||
            x.plmn.mnc_digits != y.plmn.mnc_digits || x.tac != y.tac || x.cell_id != y.cell_id ||
            x.nprb != y.nprb || x.ports != y.ports || x.level_cdb != y.level_cdb ||
            x.sightings != y.sightings || x.misses_in_row != y.misses_in_row) {
            return false;
        }
    }
    return true;
}

static void test_save_and_load(void)
{
    cs_rules_config_t c = manual_config();
    cs_obs_t b[3], x, changed;
    size_t len = 0, len2 = 0, k;
    unsigned i, wrong = 0;
    cs_rules_cell_info_t info;
    g_test = "save_load";
    setup(&g_fx, b);
    x = sib(lte(MHZ(2150), 99, -4000), 999, 99, 7777, 500);
    CHECK(hear_new(&g_fx, b, x, 2) == 1u);

    CHECK(cs_rules_save(&g_fx.eng, g_save, sizeof g_save, &len) == CS_OK);
    CHECK(len > 0u && len <= CS_RULES_SAVE_MAX(4));
    CHECK(cs_rules_save(&g_fx.eng, g_again, len - 1u, &len2) == CS_ERR_SPACE && len2 == 0u);
    CHECK(cs_rules_save(&g_fx.eng, g_again, len, &len2) == CS_OK && len2 == len);
    CHECK(memcmp(g_save, g_again, len) == 0);

    fx_init(&g_other, &c, CAP);
    CHECK(cs_rules_load(&g_other.eng, g_save, len) == CS_OK);
    CHECK(same_cells(&g_fx, &g_other));
    CHECK(!status_of(&g_other).learning);

    /* damaged input leaves the engine as it was */
    fx_init(&g_other, &c, CAP);
    CHECK(see(&g_other, lte(MHZ(1960), 7, -5000)) == CS_OK);
    for (k = 0; k < len; k++) {
        memcpy(g_again, g_save, len);
        g_again[k] ^= (uint8_t)(1u << (k % 8u));
        wrong += cs_rules_load(&g_other.eng, g_again, len) != CS_ERR_STATE;
    }
    for (k = 0; k < len; k++) {
        wrong += cs_rules_load(&g_other.eng, g_save, k) != CS_ERR_STATE;
    }
    memcpy(g_again, g_save, len);
    g_again[len] = 0;
    wrong += cs_rules_load(&g_other.eng, g_again, len + 1u) != CS_ERR_STATE;
    CHECK(wrong == 0u);
    CHECK(status_of(&g_other).cells == 1u && status_of(&g_other).learning);
    CHECK(find_cell(&g_other, MHZ(1960), 7, &info));

    fx_init(&g_other, &c, 3); /* four cells do not fit into three */
    CHECK(cs_rules_load(&g_other.eng, g_save, len) == CS_ERR_SPACE);
    CHECK(status_of(&g_other).cells == 0u && status_of(&g_other).learning);

    /* after a reboot: uptime starts again, the baseline and the cooldown survive */
    fx_init(&g_other, &c, CAP);
    CHECK(cs_rules_load(&g_other.eng, g_save, len) == CS_OK);
    g_other.scan = 0;
    g_other.now = 100;
    for (i = 0; i < 4; i++) {
        CHECK(plus(&g_other, b, x) == 0u);
    }
    changed = sib(b[0], 1, 1, 100, 5001);
    CHECK(with(&g_other, b, 0, changed) == 0u);
    CHECK(with(&g_other, b, 0, changed) == 1u);
    CHECK(g_other.ev[0].reason_mask == BIT(CS_RSN_IDENTITY_CHANGED));

    CHECK(cs_rules_load(&g_other.eng, NULL, len) == CS_ERR_ARG);
    CHECK(cs_rules_save(&g_fx.eng, NULL, len, &len2) == CS_ERR_ARG);
}

static void test_arguments(void)
{
    cs_rules_config_t c = manual_config(), bad;
    cs_obs_t o, v;
    cs_event_t e;
    cs_coverage_t cv;
    cs_rules_cell_info_t info;
    uint16_t n;
    bool have;
    unsigned i;
    static cs_rules_t zeroed;
    cs_rules_status_t s;
    g_test = "arguments";

    CHECK(c.report_score == 4u && c.level_jump_cdb == 1200 && c.strong_new_cdb == 1000 && c.env_shift_cdb == 600);
    CHECK(c.new_confirm == 2u && c.new_confirm_no_mib == 3u && c.change_confirm == 2u);
    CHECK(c.absent_misses == 5u && c.absent_presence_pct == 90u && c.short_lived_misses == 3u);
    CHECK(!c.freq_check && c.freq_threshold_ppb == 1000 && c.window_ms == 600000u);
    CHECK(c.cooldown_ms == 86400000u && c.nplan == 0u);
    CHECK(cs_rules_default_config(&bad) == CS_OK && bad.learn_duration_ms == 1209600000u);
    CHECK(cs_rules_default_config(NULL) == CS_ERR_ARG);

    CHECK(cs_rules_init(NULL, &c, g_fx.cells, CAP) == CS_ERR_ARG);
    CHECK(cs_rules_init(&g_fx.eng, NULL, g_fx.cells, CAP) == CS_ERR_ARG);
    CHECK(cs_rules_init(&g_fx.eng, &c, NULL, CAP) == CS_ERR_ARG);
    CHECK(cs_rules_init(&g_fx.eng, &c, g_fx.cells, 0) == CS_ERR_ARG);
    CHECK(cs_rules_init(&g_fx.eng, &c, g_fx.cells, CS_RULES_CELLS_LIMIT + 1u) == CS_ERR_ARG);
    for (i = 0; i < 9; i++) {
        bad = c;
        switch (i) {
        case 0: bad.new_confirm = 0; break;
        case 1: bad.new_confirm_no_mib = 0; break;
        case 2: bad.change_confirm = 0; break;
        case 3: bad.absent_misses = 0; break;
        case 4: bad.short_lived_misses = 0; break;
        case 5: bad.absent_presence_pct = 101; break;
        case 6: bad.nplan = CS_RULES_PLAN_MAX + 1u; break;
        case 7: bad.nplan = 1; bad.plan[0].lo_khz = 2; bad.plan[0].hi_khz = 1; break;
        default: bad.nplan = 2; bad.plan[0].lo_khz = 1; bad.plan[0].hi_khz = 2;
                 bad.plan[1].lo_khz = 9; bad.plan[1].hi_khz = 8; break;
        }
        CHECK(cs_rules_init(&g_fx.eng, &bad, g_fx.cells, CAP) == CS_ERR_VALUE);
    }
    CHECK(cs_rules_status(&zeroed, &s) == CS_ERR_STATE);
    CHECK(cs_rules_set_learning(&zeroed, false) == CS_ERR_STATE);

    fx_init(&g_fx, &c, CAP);
    o = sib(lte(MHZ(1940), 10, -5000), 1, 1, 100, 1001);
    CHECK(cs_rules_observe(NULL, &o, 1, &e, &have) == CS_ERR_ARG && !have);
    CHECK(cs_rules_observe(&g_fx.eng, NULL, 1, &e, &have) == CS_ERR_ARG);
    CHECK(cs_rules_observe(&g_fx.eng, &o, 1, NULL, &have) == CS_ERR_ARG);
    CHECK(cs_rules_observe(&g_fx.eng, &o, 1, &e, NULL) == CS_ERR_ARG);
    for (i = 0; i < 24; i++) { /* every one breaks a strict rule of cell_record.h */
        v = o;
        switch (i) {
        case 0: v.rat = 0; break;
        case 1: v.freq_khz = 0; break;
        case 2: v.freq_khz = CS_FREQ_MAX_KHZ + 1u; break;
        case 3: v.pci = CS_PCI_MAX_LTE + 1u; break;
        case 4: v.flags |= 0x40u; break;
        case 5: v.sib_band = 64; break;
        case 6: v.xtal_ppb = CS_XTAL_LIMIT_PPB + 1; break;
        case 7: v.layout = 4; break;
        case 8: v.nr_kssb = 1; break;
        case 9: v = no_mib(o); v.nprb = 50; break;
        case 10: v = no_mib(o); v.flags |= CS_OBS_PRECISE; break;
        case 11: v = no_mib(o); v.flags |= CS_OBS_BARRED; break;
        case 12: v.nprb = 7; break;
        case 13: v.ports = 3; break;
        case 14: v.nplmn = 0; break;
        case 15: v.nplmn = CS_PLMN_MAX + 1u; break;
        case 16: v.cell_id = CS_CELL_ID_MAX + 1u; break;
        case 17: v.plmn[0].mcc = 1000; break;
        case 18: v.plmn[0].mnc = 100; break;
        case 19: v.plmn[1] = plmn2(1, 2); break;
        case 20: v = lte(MHZ(1940), 10, -5000); v.tac = 1; break;
        case 21: v = nr(MHZ(2130), CS_PCI_MAX_NR + 1u, 0); break;
        case 22: v = nr(MHZ(2130), 1, 0); v.nr_scs_khz = 60; break;
        default: v = nr(MHZ(2130), 1, 0); v.nprb = 50; break;
        }
        CHECK(cs_rules_observe(&g_fx.eng, &v, 1, &e, &have) == CS_ERR_VALUE && !have);
    }
    CHECK(status_of(&g_fx).cells == 0u);
    v = nr(MHZ(2130), CS_PCI_MAX_NR, 0);
    CHECK(cs_rules_observe(&g_fx.eng, &v, 1, &e, &have) == CS_OK);

    cv = cov_all(1, CS_RAT_LTE);
    CHECK(cs_rules_cover(&g_fx.eng, NULL, 1, &e, 1, &n) == CS_ERR_ARG);
    CHECK(cs_rules_cover(&g_fx.eng, &cv, 1, NULL, 1, &n) == CS_ERR_ARG);
    CHECK(cs_rules_cover(&g_fx.eng, &cv, 1, &e, 1, NULL) == CS_ERR_ARG);
    for (i = 0; i < 6; i++) {
        cv = cov_all(1, CS_RAT_LTE);
        switch (i) {
        case 0: cv.rat = 3; break;
        case 1: cv.nranges = 0; break;
        case 2: cv.nranges = CS_COV_RANGES_MAX + 1u; break;
        case 3: cv.ranges[0].lo_khz = cv.ranges[0].hi_khz + 1u; break;
        case 4: cv.flags = 0x08u; break;
        default: cv.no_capture = 60; cv.not_tunable = 41; break;
        }
        n = 5;
        CHECK(cs_rules_cover(&g_fx.eng, &cv, 1, &e, 1, &n) == CS_ERR_VALUE && n == 0u);
    }
    CHECK(cs_rules_cell_at(&g_fx.eng, 0, &info) == CS_OK && info.rat == CS_RAT_NR && info.pci == CS_PCI_MAX_NR);
    CHECK(cs_rules_cell_at(&g_fx.eng, 1, &info) == CS_ERR_EMPTY && info.freq_khz == 0u);
    CHECK(cs_rules_cell_at(&g_fx.eng, 0, NULL) == CS_ERR_ARG);
}

/* Seeded random but valid input: every event obeys the wire rules and the table stays within bounds. */
static uint32_t g_rng = 2463534242u;

static uint32_t rnd(uint32_t n)
{
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 17;
    g_rng ^= g_rng << 5;
    return g_rng % n;
}

static void test_random_input(void)
{
    cs_rules_config_t c = manual_config();
    unsigned i;
    size_t len;
    g_test = "random";
    c.freq_check = true;
    c.learn_duration_ms = 600000;
    c.cooldown_ms = 100000;
    c.absent_presence_pct = 30;
    fx_init(&g_fx, &c, 8);
    for (i = 0; i < 40000 && g_fail == 0; i++) {
        cs_obs_t o = lte(MHZ(1940) + 100u * rnd(12), (uint16_t)rnd(5), (int16_t)((int)rnd(6000) - 7000));
        cs_status_t st;
        if (rnd(4) != 0u) {
            o = sib(o, (uint16_t)(rnd(2) != 0u ? 1u : 999u), (uint16_t)rnd(3), (uint16_t)rnd(3), rnd(6));
        } else if (rnd(2) != 0u) {
            o = no_mib(o);
        } else {
            o = nr(MHZ(2130), (uint16_t)rnd(3), o.signal_cdb);
            o.nr_kssb = (uint8_t)rnd(2);
        }
        if (o.rat == CS_RAT_LTE && (o.flags & CS_OBS_HAS_MIB) != 0u) {
            o = precise(o, (int32_t)rnd(6000));
            o.ports = (uint8_t)(rnd(8) == 0u ? 4u : 2u);
        }
        if (rnd(3) == 0u) {
            next_scan(&g_fx);
        }
        g_fx.nev = 0;
        st = see(&g_fx, o);
        CHECK(st == CS_OK || st == CS_ERR_SPACE);
        if (rnd(3) == 0u) {
            cs_coverage_t cv = cov_all(g_fx.scan, (uint8_t)(rnd(3) == 0u ? CS_RAT_NR : CS_RAT_LTE));
            cover_rec(&g_fx, &cv);
            next_scan(&g_fx);
        }
        if (rnd(500) == 0u) {
            CHECK(cs_rules_save(&g_fx.eng, g_save, sizeof g_save, &len) == CS_OK);
            CHECK(cs_rules_load(&g_fx.eng, g_save, len) == CS_OK);
        }
        if (rnd(200) == 0u) {
            (void)cs_rules_accept(&g_fx.eng, o.rat, o.freq_khz, o.pci);
        }
        if (rnd(200) == 0u) {
            (void)cs_rules_forget(&g_fx.eng, o.rat, o.freq_khz, o.pci);
        }
        CHECK(status_of(&g_fx).cells <= 8u);
    }
}

int main(void)
{
    test_golden_event();
    test_quiet_neighbourhood();
    test_new_cell();
    test_new_plmn_and_tac();
    test_strong_new();
    test_identity_changed();
    test_plmn_changed();
    test_tac_changed();
    test_identity_reused();
    test_level_jump();
    test_common_shift_and_environment();
    test_width_and_ports();
    test_barred();
    test_nr();
    test_outside_plan();
    test_new_channel();
    test_freq_offset();
    test_absent();
    test_short_lived();
    test_cooldown();
    test_first_sib_after_learning();
    test_gradual_change();
    test_learning();
    test_accept_and_forget();
    test_table_full();
    test_events_that_do_not_fit();
    test_identity_that_will_not_hold_still();
    test_added_network();
    test_logged_reasons_do_not_hide_an_unusual_one();
    test_slow_ramp();
    test_table_under_pressure();
    test_pulsing_new_cell();
    test_jam_then_new_cell();
    test_first_sib_with_a_reused_identity();
    test_common_shift_can_be_driven();
    test_more_than_eight_reasons();
    test_save_and_load();
    test_arguments();
    test_random_input();
    printf("sentinel_rules: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail == 0 ? 0 : 1;
}
