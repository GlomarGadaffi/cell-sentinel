/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Scan plan and crystal policy (scan_plan.h). */
#include <string.h>

#include "scan_plan.h"

#define PLAN_MAGIC 0x43535031u /* "CSP1" */

/* US profile: docs/research/us-bands.md. */
#define US_UPLINK_LO_KHZ 1840000u /* PCS uplink starts below the radio's reach; refused up to 1915 */
#define US_UPLINK_HI_KHZ 1915000u
#define US_WCS_UL_LO_KHZ 2305000u
#define US_WCS_UL_HI_KHZ 2315000u

typedef struct {
    uint32_t lo;
    uint32_t hi;
    uint8_t tier;
} plan_range_t;

typedef struct {
    uint32_t magic;
    uint8_t profile;
    uint8_t nranges;
    uint8_t nnr;
    uint8_t nwatch;
    uint8_t nr[CS_PLAN_NR_MAX];
    plan_range_t range[CS_PLAN_RANGES_MAX];
    uint32_t watch[CS_PLAN_WATCH_MAX]; /* ascending */
    /* position */
    uint32_t watch_after;   /* last watch frequency given in this cycle, 0 at its start */
    uint32_t disc_next;     /* kHz of the next discovery slice, 0: the range's start */
    uint8_t disc_index;     /* index into range[] */
    bool other_due;         /* the watch list is done: the cycle's other step is next */
    bool disc_round_done;
    bool slow_running;
    bool slow_ran;
    uint8_t slow_index;     /* into range[]; past nranges: into nr[] */
    uint8_t slow_nr;
    uint32_t slow_next;
    uint64_t slow_start_ms;
} plan_t;

_Static_assert(sizeof(plan_t) <= CS_PLAN_BYTES, "plan_t does not fit in cs_plan_t");

/* NR bands (partly) in reach, with downlink edges (3GPP TS 38.101-1 table 5.2-1; values as listed in
 * https://en.wikipedia.org/wiki/5G_NR_frequency_bands). The same band numbers as nr_scan.c's table. */
static const struct {
    uint8_t band;
    uint32_t lo;
    uint32_t hi;
} nr_bands[] = {
    {1, 2110000, 2170000},  {3, 1805000, 1880000},  {7, 2620000, 2690000},  {25, 1930000, 1995000},
    {30, 2350000, 2360000}, {34, 2010000, 2025000}, {38, 2570000, 2620000}, {39, 1880000, 1920000},
    {40, 2300000, 2400000}, {41, 2496000, 2690000}, {66, 2110000, 2200000}, {70, 1995000, 2020000},
};
#define NR_BANDS (sizeof(nr_bands) / sizeof(nr_bands[0]))

static plan_t *impl(cs_plan_t *p)
{
    return (plan_t *)(void *)p->bytes;
}

static const plan_t *cimpl(const cs_plan_t *p)
{
    return (const plan_t *)(const void *)p->bytes;
}

static bool valid(const plan_t *p)
{
    return p->magic == PLAN_MAGIC && p->nranges <= CS_PLAN_RANGES_MAX && p->nnr <= CS_PLAN_NR_MAX &&
           p->nwatch <= CS_PLAN_WATCH_MAX;
}

static bool refused(const plan_t *p, uint32_t lo, uint32_t hi)
{
    if (p->profile != (uint8_t)CS_PLAN_US) {
        return false;
    }
    return (lo <= US_UPLINK_HI_KHZ && hi >= US_UPLINK_LO_KHZ) || (lo <= US_WCS_UL_HI_KHZ && hi >= US_WCS_UL_LO_KHZ);
}

static bool in_domain(uint32_t lo, uint32_t hi)
{
    return lo <= hi && lo >= CS_PLAN_REACH_LO_KHZ && hi <= CS_PLAN_REACH_HI_KHZ && lo % CS_PLAN_STEP_KHZ == 0u &&
           hi % CS_PLAN_STEP_KHZ == 0u;
}

cs_status_t cs_plan_add_range(cs_plan_t *p, cs_plan_tier_t tier, uint32_t lo_khz, uint32_t hi_khz)
{
    if (p == NULL || (tier != CS_TIER_DISCOVER && tier != CS_TIER_SLOW) || !in_domain(lo_khz, hi_khz)) {
        return CS_ERR_ARG;
    }
    plan_t *s = impl(p);
    if (!valid(s)) {
        return CS_ERR_STATE;
    }
    if (refused(s, lo_khz, hi_khz)) {
        return CS_ERR_VALUE;
    }
    if (s->nranges >= CS_PLAN_RANGES_MAX) {
        return CS_ERR_SPACE;
    }
    s->range[s->nranges].lo = lo_khz;
    s->range[s->nranges].hi = hi_khz;
    s->range[s->nranges].tier = (uint8_t)tier;
    s->nranges++;
    return CS_OK;
}

static int nr_index(uint8_t band)
{
    for (size_t i = 0; i < NR_BANDS; i++) {
        if (nr_bands[i].band == band) {
            return (int)i;
        }
    }
    return -1;
}

cs_status_t cs_plan_add_nr_band(cs_plan_t *p, uint8_t band)
{
    if (p == NULL) {
        return CS_ERR_ARG;
    }
    plan_t *s = impl(p);
    if (!valid(s)) {
        return CS_ERR_STATE;
    }
    if (s->profile == (uint8_t)CS_PLAN_US && band != 25u && band != 30u && band != 41u && band != 66u && band != 70u) {
        return CS_ERR_VALUE;
    }
    if (nr_index(band) < 0) {
        return CS_ERR_ARG;
    }
    for (uint8_t i = 0; i < s->nnr; i++) {
        if (s->nr[i] == band) {
            return CS_OK;
        }
    }
    if (s->nnr >= CS_PLAN_NR_MAX) {
        return CS_ERR_SPACE;
    }
    s->nr[s->nnr++] = band;
    return CS_OK;
}

cs_status_t cs_plan_init(cs_plan_t *p, cs_plan_profile_t profile)
{
    static const plan_range_t us[] = {
        {1930000, 1995000, CS_TIER_DISCOVER}, {2110000, 2180000, CS_TIER_DISCOVER},
        {2350000, 2360000, CS_TIER_DISCOVER}, {1995000, 2020000, CS_TIER_SLOW},
        {2180000, 2200000, CS_TIER_SLOW},     {2496000, 2690000, CS_TIER_SLOW},
    };
    static const uint8_t us_nr[] = {25, 66, 30, 41};

    if (p == NULL || (profile != CS_PLAN_US && profile != CS_PLAN_EMPTY)) {
        return CS_ERR_ARG;
    }
    memset(p, 0, sizeof(*p));
    plan_t *s = impl(p);
    s->magic = PLAN_MAGIC;
    s->profile = (uint8_t)profile;
    if (profile == CS_PLAN_EMPTY) {
        return CS_OK;
    }
    for (size_t i = 0; i < sizeof(us) / sizeof(us[0]); i++) {
        const cs_status_t st = cs_plan_add_range(p, (cs_plan_tier_t)us[i].tier, us[i].lo, us[i].hi);
        if (st != CS_OK) {
            return st;
        }
    }
    for (size_t i = 0; i < sizeof(us_nr) / sizeof(us_nr[0]); i++) {
        const cs_status_t st = cs_plan_add_nr_band(p, us_nr[i]);
        if (st != CS_OK) {
            return st;
        }
    }
    return CS_OK;
}

cs_status_t cs_plan_watch_add(cs_plan_t *p, uint32_t freq_khz)
{
    if (p == NULL || !in_domain(freq_khz, freq_khz)) {
        return CS_ERR_ARG;
    }
    plan_t *s = impl(p);
    if (!valid(s)) {
        return CS_ERR_STATE;
    }
    if (refused(s, freq_khz, freq_khz)) {
        return CS_ERR_VALUE;
    }
    uint8_t at = 0;
    while (at < s->nwatch && s->watch[at] < freq_khz) {
        at++;
    }
    if (at < s->nwatch && s->watch[at] == freq_khz) {
        return CS_OK;
    }
    if (s->nwatch >= CS_PLAN_WATCH_MAX) {
        return CS_ERR_SPACE;
    }
    for (uint8_t i = s->nwatch; i > at; i--) {
        s->watch[i] = s->watch[i - 1u];
    }
    s->watch[at] = freq_khz;
    s->nwatch++;
    return CS_OK;
}

cs_status_t cs_plan_watch_clear(cs_plan_t *p)
{
    if (p == NULL) {
        return CS_ERR_ARG;
    }
    plan_t *s = impl(p);
    if (!valid(s)) {
        return CS_ERR_STATE;
    }
    s->nwatch = 0;
    s->watch_after = 0;
    return CS_OK;
}

/* The first range of the tier at index from or later; nranges if none. */
static uint8_t tier_range(const plan_t *s, uint8_t from, cs_plan_tier_t tier)
{
    uint8_t i = from;
    while (i < s->nranges && s->range[i].tier != (uint8_t)tier) {
        i++;
    }
    return i;
}

/* The slice of range r that starts at next (0: its start). Returns the following start, 0 when r is done. */
static uint32_t slice(const plan_range_t *r, uint32_t next, cs_range_t *out)
{
    const uint32_t lo = next != 0u ? next : r->lo;
    out->lo_khz = lo;
    if (r->hi - lo <= CS_PLAN_SLICE_KHZ) {
        out->hi_khz = r->hi;
        return 0u;
    }
    out->hi_khz = lo + CS_PLAN_SLICE_KHZ - CS_PLAN_STEP_KHZ;
    return lo + CS_PLAN_SLICE_KHZ;
}

static void discovery_step(plan_t *s, cs_plan_step_t *step)
{
    const plan_range_t *r = &s->range[s->disc_index];
    step->rat = CS_RAT_LTE;
    step->tier = CS_TIER_DISCOVER;
    s->disc_next = slice(r, s->disc_next, &step->range);
    if (s->disc_next != 0u) {
        return;
    }
    s->disc_index = tier_range(s, (uint8_t)(s->disc_index + 1u), CS_TIER_DISCOVER);
    if (s->disc_index >= s->nranges) {
        s->disc_index = tier_range(s, 0, CS_TIER_DISCOVER);
        s->disc_round_done = true;
    }
}

static void slow_start(plan_t *s, uint64_t now_ms)
{
    s->slow_running = true;
    s->slow_ran = true;
    s->slow_start_ms = now_ms;
    s->slow_index = tier_range(s, 0, CS_TIER_SLOW);
    s->slow_next = 0;
    s->slow_nr = 0;
}

static void slow_step(plan_t *s, cs_plan_step_t *step)
{
    step->tier = CS_TIER_SLOW;
    s->slow_index = tier_range(s, s->slow_index, CS_TIER_SLOW); /* a range may have been added since */
    if (s->slow_index < s->nranges) {
        step->rat = CS_RAT_LTE;
        s->slow_next = slice(&s->range[s->slow_index], s->slow_next, &step->range);
        if (s->slow_next == 0u) {
            s->slow_index = tier_range(s, (uint8_t)(s->slow_index + 1u), CS_TIER_SLOW);
        }
    } else {
        const int i = nr_index(s->nr[s->slow_nr]); /* only known bands are stored */
        step->rat = CS_RAT_NR;
        step->nr_band = s->nr[s->slow_nr];
        step->range.lo_khz = i >= 0 ? nr_bands[i].lo : 0u;
        step->range.hi_khz = i >= 0 ? nr_bands[i].hi : 0u;
        s->slow_nr++;
    }
    if (s->slow_index >= s->nranges && s->slow_nr >= s->nnr) {
        s->slow_running = false;
    }
}

/* The cycle's non-watch step. False when the plan has none. */
static bool other_step(plan_t *s, uint64_t now_ms, cs_plan_step_t *step)
{
    const bool have_disc = tier_range(s, 0, CS_TIER_DISCOVER) < s->nranges;
    const bool have_slow = tier_range(s, 0, CS_TIER_SLOW) < s->nranges || s->nnr > 0u;

    if (have_slow && !s->slow_running) {
        if (s->slow_ran && now_ms < s->slow_start_ms) {
            s->slow_start_ms = now_ms; /* uptime restarted: count from here */
        }
        const bool due = s->slow_ran ? now_ms - s->slow_start_ms >= CS_PLAN_SLOW_PERIOD_MS
                                     : (s->disc_round_done || !have_disc);
        if (due || (!have_disc && s->nwatch == 0u)) {
            slow_start(s, now_ms);
        }
    }
    if (s->slow_running) {
        slow_step(s, step);
        return true;
    }
    if (have_disc) {
        if (s->range[s->disc_index].tier != (uint8_t)CS_TIER_DISCOVER) {
            s->disc_index = tier_range(s, 0, CS_TIER_DISCOVER);
            s->disc_next = 0;
        }
        discovery_step(s, step);
        return true;
    }
    return false;
}

static bool watch_step(plan_t *s, cs_plan_step_t *step)
{
    uint8_t i = 0;
    while (i < s->nwatch && s->watch[i] <= s->watch_after) {
        i++;
    }
    if (i >= s->nwatch) {
        return false;
    }
    step->rat = CS_RAT_LTE;
    step->tier = CS_TIER_WATCH;
    step->range.lo_khz = s->watch[i];
    step->range.hi_khz = s->watch[i];
    s->watch_after = s->watch[i];
    if (i + 1u >= s->nwatch) {
        step->end_of_watch = true;
        s->watch_after = 0;
        s->other_due = true;
    }
    return true;
}

cs_status_t cs_plan_next(cs_plan_t *p, uint64_t now_ms, cs_plan_step_t *step)
{
    if (step != NULL) {
        memset(step, 0, sizeof(*step));
    }
    if (p == NULL || step == NULL) {
        return CS_ERR_ARG;
    }
    plan_t *s = impl(p);
    if (!valid(s)) {
        return CS_ERR_STATE;
    }
    if (!s->other_due && watch_step(s, step)) {
        return CS_OK;
    }
    if (other_step(s, now_ms, step)) {
        s->other_due = false;
        s->watch_after = 0;
        return CS_OK;
    }
    /* nothing but the watch list */
    s->other_due = false;
    s->watch_after = 0;
    return watch_step(s, step) ? CS_OK : CS_ERR_EMPTY;
}

cs_status_t cs_plan_expected(const cs_plan_t *p, cs_range_t *ranges, uint8_t max, uint8_t *n)
{
    static const cs_range_t us[] = {
        {1930000, 1995000}, {2110000, 2200000}, {2350000, 2360000}, {2496000, 2690000},
    };
    const uint8_t count = (uint8_t)(sizeof(us) / sizeof(us[0]));

    if (n != NULL) {
        *n = 0;
    }
    if (p == NULL || ranges == NULL || n == NULL) {
        return CS_ERR_ARG;
    }
    const plan_t *s = cimpl(p);
    if (!valid(s)) {
        return CS_ERR_STATE;
    }
    if (s->profile != (uint8_t)CS_PLAN_US) {
        return CS_OK;
    }
    if (max < count) {
        return CS_ERR_SPACE;
    }
    for (uint8_t i = 0; i < count; i++) {
        ranges[i] = us[i];
    }
    *n = count;
    return CS_OK;
}

cs_status_t cs_xtal_reset(cs_xtal_t *x)
{
    if (x == NULL) {
        return CS_ERR_ARG;
    }
    memset(x, 0, sizeof(*x));
    return CS_OK;
}

cs_status_t cs_xtal_add(cs_xtal_t *x, uint32_t freq_khz, uint16_t pci, int32_t ppb)
{
    if (x == NULL || freq_khz == 0u) {
        return CS_ERR_ARG;
    }
    if (x->n > CS_XTAL_SAMPLES) {
        return CS_ERR_STATE;
    }
    if (ppb < -CS_XTAL_MAX_PPB || ppb > CS_XTAL_MAX_PPB) {
        return CS_ERR_VALUE;
    }
    uint8_t i = 0;
    while (i < x->n && !(x->freq_khz[i] == freq_khz && x->pci[i] == pci)) {
        i++;
    }
    if (i >= CS_XTAL_SAMPLES) {
        return CS_ERR_SPACE;
    }
    x->freq_khz[i] = freq_khz;
    x->pci[i] = pci;
    x->ppb[i] = ppb;
    if (i == x->n) {
        x->n++;
    }
    return CS_OK;
}

cs_status_t cs_xtal_value(const cs_xtal_t *x, int32_t *ppb)
{
    int32_t v[CS_XTAL_SAMPLES];

    if (ppb != NULL) {
        *ppb = 0;
    }
    if (x == NULL || ppb == NULL) {
        return CS_ERR_ARG;
    }
    if (x->n > CS_XTAL_SAMPLES) {
        return CS_ERR_STATE;
    }
    if (x->n < CS_XTAL_MIN_SAMPLES) {
        return CS_ERR_EMPTY;
    }
    for (uint8_t i = 0; i < x->n; i++) { /* insertion sort */
        uint8_t j = i;
        while (j > 0u && v[j - 1u] > x->ppb[i]) {
            v[j] = v[j - 1u];
            j--;
        }
        v[j] = x->ppb[i];
    }
    const uint8_t mid = (uint8_t)(x->n / 2u);
    *ppb = (x->n % 2u) != 0u ? v[mid] : (v[mid - 1u] + v[mid]) / 2;
    return CS_OK;
}
