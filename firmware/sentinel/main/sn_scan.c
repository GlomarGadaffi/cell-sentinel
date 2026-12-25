/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* One plan step: the upstream scanner, its results into records, rules and coverage. Also the link wraps
 * (main/CMakeLists.txt): they count tunes and captures, and keep console input from aborting a scan. */
#include <string.h>

#include "esp_heap_caps.h"

#include <esp_sdr/esp_sdr.h>
#include <esp_sdr/esp_sdr_rx.h>

#include "scan.h"
#include "sdr_os.h"

#include "sn_node.h"

#define P sdr_console_printf
#define SN_POLL_BYTES 128

static TaskHandle_t s_task;
static sf_stats_t s_stats;
static sf_line_t s_line;
/* In PSRAM: the internal RAM is needed for the scanner's buffers. Steps run only after sn_scan_alloc() succeeded
 * (node_task: rules_ok). */
typedef struct {
    struct cell cells[SCAN_CELLS_MAX];
    cs_event_t events[SN_EVENTS_MAX];
    sf_cov_t watch;  /* the watch cycle in progress */
    sf_cov_t single; /* a discovery, slow or NR step */
} sn_scan_tables_t;
static sn_scan_tables_t *s_tab;

int __real_sdr_console_getc(void);
int __wrap_sdr_console_getc(void);
int __real_esp_sdr_set_freq(uint32_t mhz);
int __wrap_esp_sdr_set_freq(uint32_t mhz);
int __real_esp_sdr_rx_capture_at(enum esp_sdr_rate rate, size_t count, struct esp_sdr_rx_burst *burst,
                                 uint64_t at_cycle, uint32_t max_wait_us, uint64_t *t0_out);
int __wrap_esp_sdr_rx_capture_at(enum esp_sdr_rate rate, size_t count, struct esp_sdr_rx_burst *burst,
                                 uint64_t at_cycle, uint32_t max_wait_us, uint64_t *t0_out);

bool sn_scan_alloc(void)
{
    if (s_tab == NULL) {
        s_tab = heap_caps_calloc(1, sizeof(*s_tab), MALLOC_CAP_SPIRAM);
    }
    return s_tab != NULL;
}

void sn_scan_attach(TaskHandle_t task)
{
    s_task = task;
    (void)sf_stats_reset(&s_stats);
    (void)sf_line_reset(&s_line);
}

sf_line_t *sn_console_line(void)
{
    return &s_line;
}

uint32_t sn_capture_failures(void)
{
    return s_stats.capture_failures;
}

/* Take typed bytes until a line is whole; the rest waits in the console's FIFO (USB holds the host off). */
void sn_console_poll(void)
{
    if (xTaskGetCurrentTaskHandle() != s_task) {
        return;
    }
    for (int i = 0; i < SN_POLL_BYTES && !s_line.ready; i++) {
        const int c = __real_sdr_console_getc();
        if (c < 0) {
            break;
        }
        (void)sf_line_feed(&s_line, c);
    }
}

/* scan_run aborts on any console byte (scan.c:415): it never sees one. */
int __wrap_sdr_console_getc(void)
{
    sn_console_poll();
    return -1;
}

int __wrap_esp_sdr_set_freq(uint32_t mhz)
{
    const int rc = __real_esp_sdr_set_freq(mhz);
    if (xTaskGetCurrentTaskHandle() == s_task) {
        sf_stats_tune(&s_stats, rc == 0);
        sn_console_poll();
    }
    return rc;
}

int __wrap_esp_sdr_rx_capture_at(enum esp_sdr_rate rate, size_t count, struct esp_sdr_rx_burst *burst,
                                 uint64_t at_cycle, uint32_t max_wait_us, uint64_t *t0_out)
{
    /* nothing before the real call: its caller has set the cycle it starts at */
    const int rc = __real_esp_sdr_rx_capture_at(rate, count, burst, at_cycle, max_wait_us, t0_out);
    if (xTaskGetCurrentTaskHandle() == s_task) {
        sf_stats_capture(&s_stats, rc == 0);
    }
    return rc;
}

static void handle_obs(sn_node_t *n, const cs_obs_t *obs)
{
    static cs_event_t ev;
    bool have = false;
    bool send = false;
    const uint64_t now = sn_now_ms();

    cs_status_t st = cs_rules_observe(&n->rules, obs, now, &ev, &have);
    if (st != CS_OK && st != CS_ERR_SPACE) { /* a full table is counted by the engine */
        P("rules: observation refused (status %d)\n", (int)st);
    }
    st = sf_seen_obs(n->seen, obs, now, &send);
    if (st == CS_OK && send) {
        sn_out_obs(n, obs);
    }
    if (have) {
        sn_out_event(n, &ev);
    }
    /* The crystal is derived once, while learning, from several cells. */
    if (!n->xtal_stored && (obs->flags & CS_OBS_PRECISE) != 0u && sn_learning(n)) {
        st = cs_xtal_add(&n->xtal_samples, obs->freq_khz, obs->pci, obs->xtal_ppb);
        if (st != CS_OK && st != CS_ERR_SPACE && st != CS_ERR_VALUE) {
            P("crystal: sample refused (status %d)\n", (int)st);
        }
    }
}

/* Coverage to the rules always, to the log once per period and tier. */
static void flush_coverage(sn_node_t *n, sf_cov_t *cov, uint8_t tier)
{
    static cs_coverage_t rec;
    cs_event_t *const events = s_tab->events;
    const uint64_t now = sn_now_ms();

    if (cov->n == 0u || tier >= sizeof(n->cov_ms) / sizeof(n->cov_ms[0])) {
        return;
    }
    const bool due = sf_due(now, n->cov_ms[tier], n->have_cov[tier], SF_COV_PERIOD_MS);
    for (uint8_t chunk = 0; chunk < (SF_COV_PARTS + CS_COV_RANGES_MAX - 1u) / CS_COV_RANGES_MAX; chunk++) {
        uint16_t count = 0;
        if (sf_cov_record(cov, chunk, now, n->xtal_stored ? n->xtal_ppb : 0, n->xtal_stored, SN_RX_GAIN, &rec) !=
            CS_OK) {
            break;
        }
        const cs_status_t st = cs_rules_cover(&n->rules, &rec, now, events, SN_EVENTS_MAX, &count);
        if (st != CS_OK) {
            P("rules: coverage refused (status %d)\n", (int)st);
        }
        for (uint16_t i = 0; i < count && i < SN_EVENTS_MAX; i++) {
            sn_out_event(n, &events[i]);
        }
        if (due) {
            sn_out_coverage(n, &rec);
        }
    }
    if (due) {
        n->cov_ms[tier] = now;
        n->have_cov[tier] = true;
    }
    cov->n = 0;
}

static int32_t copy_plmn(sf_lte_cell_t *out, const struct sib1_info *si)
{
    const int32_t n = si->nplmn < 0 ? 0 : (si->nplmn > SF_CELL_PLMN_MAX ? SF_CELL_PLMN_MAX : si->nplmn);
    for (int32_t i = 0; i < n; i++) {
        out->plmn[i].mcc = si->plmn[i].mcc;
        out->plmn[i].mnc = si->plmn[i].mnc;
        out->plmn[i].mnc_digits = si->plmn[i].mnc_digits;
    }
    return n;
}

static void from_cell(const struct cell *c, sf_lte_cell_t *out)
{
    memset(out, 0, sizeof(*out));
    out->khz = c->khz;
    out->pci = c->pci;
    out->layout = (int32_t)c->layout;
    out->nprb = c->nprb;
    out->ports = c->ports;
    out->ppb = c->ppb;
    out->signal_db = c->signal_db;
    out->snr_db = c->snr_db;
    out->cfo_hz = c->cfo_hz;
    out->xtal_ok = c->xtal_ok;
    out->weak = c->weak;
    out->sib1 = c->sib1;
    out->sib1_no_mem = c->sib1_no_mem;
    if (c->sib1) {
        out->barred = c->si.barred;
        out->band = c->si.band;
        out->nplmn = copy_plmn(out, &c->si);
        out->tac = c->si.tac;
        out->cell_id = c->si.cell_id;
    }
}

/* One scan_run call over lo..hi and its cells into the rules. Returns the cells found. */
static uint32_t scan_from(sn_node_t *n, uint32_t lo_khz, uint32_t hi_khz, uint32_t scan_id, uint32_t *highest_khz)
{
    static sf_lte_cell_t in;
    static cs_obs_t obs;
    const int32_t range[1][2] = {{(int32_t)lo_khz, (int32_t)hi_khz}};

    *highest_khz = 0;
    int found = scan_run(range, 1, (int)CS_PLAN_STEP_KHZ, n->xtal_stored ? SN_SHIFTS_KNOWN : CS_SHIFTS_WIDE,
                         s_tab->cells, SCAN_CELLS_MAX);
    sn_apply_xtal(n); /* scan_run may have taken a cell's correction (scan.c:455-458) */
    if (found < 0) {
        found = 0;
    } else if (found > SCAN_CELLS_MAX) {
        found = SCAN_CELLS_MAX;
    }
    for (int i = 0; i < found; i++) {
        if (s_tab->cells[i].khz > 0 && (uint32_t)s_tab->cells[i].khz > *highest_khz) {
            *highest_khz = (uint32_t)s_tab->cells[i].khz;
        }
        from_cell(&s_tab->cells[i], &in);
        if (sf_obs_from_lte(&in, scan_id, SN_RX_GAIN, &obs) == CS_OK) {
            handle_obs(n, &obs);
        }
    }
    return (uint32_t)found;
}

/* scan_run stops when its cell table is full; the rest of the range is then scanned by further calls, so that
 * many cells low in a slice do not hide one above them. */
static void run_lte(sn_node_t *n, const cs_plan_step_t *step, sf_cov_t *cov)
{
    static sf_cov_part_t part;
    const uint32_t expected = (step->range.hi_khz - step->range.lo_khz) / CS_PLAN_STEP_KHZ + 1u;
    uint32_t lo = step->range.lo_khz;
    uint32_t cells = 0;
    uint32_t resumed = 0; /* points scanned twice */
    bool more = true;

    if (sf_stats_begin(&s_stats, CS_RAT_LTE) != CS_OK) {
        return;
    }
    for (uint32_t call = 0; call < SF_SCAN_CALLS_MAX && more; call++) {
        uint32_t highest = 0;
        if (call != 0u) {
            resumed++;
        }
        const uint32_t found = scan_from(n, lo, step->range.hi_khz, cov->scan_id, &highest);
        cells += found;
        more = sf_scan_resume(found, SCAN_CELLS_MAX, highest, lo, step->range.hi_khz, &lo);
    }
    const uint32_t points = s_stats.tunes > resumed ? s_stats.tunes - resumed : 0u;
    memset(&part, 0, sizeof(part));
    part.range = step->range;
    part.points = (uint16_t)points;
    part.not_tunable = s_stats.not_tunable;
    part.no_capture = s_stats.no_capture;
    part.cells = (uint16_t)cells;
    part.flags = (uint8_t)((more ? CS_COV_TABLE_FULL : 0u) | (points < expected ? CS_COV_STOPPED_EARLY : 0u));
    if (sf_cov_add(cov, &part) != CS_OK) {
        P("coverage: a range was not recorded\n");
    }
}

static void run_nr(sn_node_t *n, const cs_plan_step_t *step, sf_cov_t *cov)
{
    static sf_nr_cell_t in;
    static cs_obs_t obs;
    static sf_cov_part_t part;

    if (sf_stats_begin(&s_stats, CS_RAT_NR) != CS_OK) {
        return;
    }
    sn_nr_run(step->nr_band, n->xtal_stored);
    sn_apply_xtal(n);
    const int found = sn_nr_count();
    for (int i = 0; i < found; i++) {
        if (sn_nr_cell(i, &in) && sf_obs_from_nr(&in, cov->scan_id, SN_RX_GAIN, &obs) == CS_OK) {
            handle_obs(n, &obs);
        }
    }
    memset(&part, 0, sizeof(part));
    part.range = step->range;
    part.points = (uint16_t)sn_nr_points(step->nr_band);
    /* counted per tuning, not per point: any value above 0 stops the rules counting misses */
    part.not_tunable = s_stats.not_tunable;
    part.no_capture = s_stats.no_capture;
    part.cells = (uint16_t)found;
    part.flags = (uint8_t)(found >= SCAN_CELLS_MAX ? CS_COV_TABLE_FULL : 0u);
    if (sf_cov_add(cov, &part) != CS_OK) {
        P("coverage: a band was not recorded\n");
    }
}

/* Every LTE frequency in the rule table, learned cells first. */
static void rebuild_watch(sn_node_t *n)
{
    static cs_rules_cell_info_t info;
    cs_rules_status_t st;

    if (cs_rules_status(&n->rules, &st) != CS_OK || cs_plan_watch_clear(&n->plan) != CS_OK) {
        return;
    }
    n->nwatch = 0;
    for (int pass = 0; pass < 2; pass++) {
        for (uint16_t i = 0; i < st.cells && i < SN_RULES_CELLS; i++) {
            if (cs_rules_cell_at(&n->rules, i, &info) != CS_OK || info.rat != CS_RAT_LTE ||
                info.learned != (pass == 0)) {
                continue;
            }
            const uint32_t khz = (info.freq_khz + CS_PLAN_STEP_KHZ / 2u) / CS_PLAN_STEP_KHZ * CS_PLAN_STEP_KHZ;
            uint8_t k = 0;
            while (k < n->nwatch && n->watch[k] != khz) {
                k++;
            }
            if (k < n->nwatch) {
                continue;
            }
            /* a full list or a refused frequency: that cell is found by discovery only */
            if (cs_plan_watch_add(&n->plan, khz) == CS_OK && n->nwatch < CS_PLAN_WATCH_MAX) {
                n->watch[n->nwatch++] = khz;
            }
        }
    }
}

static void derive_crystal(sn_node_t *n)
{
    int32_t ppb = 0;
    if (n->xtal_stored || !sn_learning(n) || cs_xtal_value(&n->xtal_samples, &ppb) != CS_OK) {
        return;
    }
    if (sn_set_xtal(n, ppb)) {
        P("crystal: %ld ppb from %u cells, stored\n", (long)ppb, (unsigned)n->xtal_samples.n);
    }
}

void sn_scan_step(sn_node_t *n, const cs_plan_step_t *step)
{
    const uint64_t now = sn_now_ms();

    if (step->tier == CS_TIER_WATCH) {
        if (s_tab->watch.n == 0u && sf_cov_begin(&s_tab->watch, ++n->scan_id, CS_RAT_LTE, now) != CS_OK) {
            return;
        }
        run_lte(n, step, &s_tab->watch);
        n->scans++;
        if (step->end_of_watch) {
            flush_coverage(n, &s_tab->watch, CS_TIER_WATCH);
        }
        return;
    }
    flush_coverage(n, &s_tab->watch, CS_TIER_WATCH); /* if the plan changed in the middle of a cycle */
    if (sf_cov_begin(&s_tab->single, ++n->scan_id, step->rat, now) != CS_OK) {
        return;
    }
    if (step->rat == CS_RAT_NR) {
        run_nr(n, step, &s_tab->single);
    } else {
        run_lte(n, step, &s_tab->single);
    }
    n->scans++;
    flush_coverage(n, &s_tab->single, step->tier);
    if (step->tier == CS_TIER_DISCOVER) {
        if (n->have_disc && step->range.lo_khz <= n->last_disc_lo) {
            derive_crystal(n); /* a whole discovery round is behind us */
        }
        n->have_disc = true;
        n->last_disc_lo = step->range.lo_khz;
    }
    rebuild_watch(n); /* a cycle ends here */
}
