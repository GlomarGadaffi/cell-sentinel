/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* scan_plan against scan_plan.h and docs/ARCHITECTURE.md section 4.1. Expected slices are worked out by hand
 * from the range edges: 15 discovery slices (1453 points), 25 slow LTE slices (2393 points). */
#include <stdio.h>
#include <string.h>

#include "scan_plan.h"

static int failures;
#define CHECK(c)                                                  \
    do {                                                          \
        if (!(c)) {                                               \
            failures++;                                           \
            printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c);    \
        }                                                         \
    } while (0)

typedef struct {
    uint32_t lo;
    uint32_t hi;
} span_t;

static const span_t disc[15] = {
    {1930000, 1939900}, {1940000, 1949900}, {1950000, 1959900}, {1960000, 1969900}, {1970000, 1979900},
    {1980000, 1989900}, {1990000, 1995000},
    {2110000, 2119900}, {2120000, 2129900}, {2130000, 2139900}, {2140000, 2149900}, {2150000, 2159900},
    {2160000, 2169900}, {2170000, 2180000},
    {2350000, 2360000},
};

static const span_t slow[25] = {
    {1995000, 2004900}, {2005000, 2014900}, {2015000, 2020000},
    {2180000, 2189900}, {2190000, 2200000},
    {2496000, 2505900}, {2506000, 2515900}, {2516000, 2525900}, {2526000, 2535900}, {2536000, 2545900},
    {2546000, 2555900}, {2556000, 2565900}, {2566000, 2575900}, {2576000, 2585900}, {2586000, 2595900},
    {2596000, 2605900}, {2606000, 2615900}, {2616000, 2625900}, {2626000, 2635900}, {2636000, 2645900},
    {2646000, 2655900}, {2656000, 2665900}, {2666000, 2675900}, {2676000, 2685900}, {2686000, 2690000},
};

static const struct {
    uint8_t band;
    span_t edges;
} nr_us[4] = {
    {25, {1930000, 1995000}}, {66, {2110000, 2200000}}, {30, {2350000, 2360000}}, {41, {2496000, 2690000}},
};

static cs_plan_t plan;

static bool next_is(uint64_t now, uint8_t rat, uint8_t tier, uint32_t lo, uint32_t hi, uint8_t band, bool end)
{
    cs_plan_step_t s;
    if (cs_plan_next(&plan, now, &s) != CS_OK) {
        printf("  next failed\n");
        return false;
    }
    if (s.rat != rat || s.tier != tier || s.range.lo_khz != lo || s.range.hi_khz != hi || s.nr_band != band ||
        s.end_of_watch != end) {
        printf("  got rat %u tier %u %lu-%lu band %u end %d, want rat %u tier %u %lu-%lu band %u end %d\n", s.rat,
               s.tier, (unsigned long)s.range.lo_khz, (unsigned long)s.range.hi_khz, s.nr_band, (int)s.end_of_watch,
               rat, tier, (unsigned long)lo, (unsigned long)hi, band, (int)end);
        return false;
    }
    return true;
}

static void discovery_round(uint64_t now)
{
    for (int i = 0; i < 15; i++) {
        CHECK(next_is(now, CS_RAT_LTE, CS_TIER_DISCOVER, disc[i].lo, disc[i].hi, 0, false));
    }
}

static void slow_sweep(uint64_t now)
{
    for (int i = 0; i < 25; i++) {
        CHECK(next_is(now, CS_RAT_LTE, CS_TIER_SLOW, slow[i].lo, slow[i].hi, 0, false));
    }
    for (int i = 0; i < 4; i++) {
        CHECK(next_is(now, CS_RAT_NR, CS_TIER_SLOW, nr_us[i].edges.lo, nr_us[i].edges.hi, nr_us[i].band, false));
    }
}

static void test_point_counts(void)
{
    uint32_t points = 0;
    for (int i = 0; i < 15; i++) {
        points += (disc[i].hi - disc[i].lo) / 100U + 1U;
    }
    CHECK(points == 1453U);
    points = 0;
    for (int i = 0; i < 25; i++) {
        points += (slow[i].hi - slow[i].lo) / 100U + 1U;
    }
    CHECK(points == 2393U);
}

static void test_us_sequence(void)
{
    const uint64_t t0 = 5000;
    CHECK(cs_plan_init(&plan, CS_PLAN_US) == CS_OK);
    discovery_round(t0);
    slow_sweep(t0); /* the first sweep follows one full discovery round */
    discovery_round(t0 + 1000);
    /* 45 min after the sweep started, not a millisecond earlier */
    discovery_round(t0 + CS_PLAN_SLOW_PERIOD_MS - 1U);
    slow_sweep(t0 + CS_PLAN_SLOW_PERIOD_MS);
    CHECK(next_is(t0 + CS_PLAN_SLOW_PERIOD_MS, CS_RAT_LTE, CS_TIER_DISCOVER, disc[0].lo, disc[0].hi, 0, false));
}

static void test_time_goes_back(void)
{
    CHECK(cs_plan_init(&plan, CS_PLAN_US) == CS_OK);
    discovery_round(9000000);
    slow_sweep(9000000);
    discovery_round(10); /* uptime restarted: counts as no time passed */
    discovery_round(10 + CS_PLAN_SLOW_PERIOD_MS - 1U);
    slow_sweep(10 + CS_PLAN_SLOW_PERIOD_MS);
}

static void test_watch_cycle(void)
{
    CHECK(cs_plan_init(&plan, CS_PLAN_US) == CS_OK);
    CHECK(cs_plan_watch_add(&plan, 2140000) == CS_OK);
    CHECK(cs_plan_watch_add(&plan, 1940000) == CS_OK);
    CHECK(cs_plan_watch_add(&plan, 1940000) == CS_OK); /* already there */
    for (int i = 0; i < 2; i++) {
        CHECK(next_is(0, CS_RAT_LTE, CS_TIER_WATCH, 1940000, 1940000, 0, false));
        CHECK(next_is(0, CS_RAT_LTE, CS_TIER_WATCH, 2140000, 2140000, 0, true));
        CHECK(next_is(0, CS_RAT_LTE, CS_TIER_DISCOVER, disc[i].lo, disc[i].hi, 0, false));
    }
    CHECK(cs_plan_watch_clear(&plan) == CS_OK);
    CHECK(next_is(0, CS_RAT_LTE, CS_TIER_DISCOVER, disc[2].lo, disc[2].hi, 0, false));
    /* added again in the middle: a new cycle starts with the watch list */
    CHECK(cs_plan_watch_add(&plan, 1955000) == CS_OK);
    CHECK(next_is(0, CS_RAT_LTE, CS_TIER_WATCH, 1955000, 1955000, 0, true));
    CHECK(next_is(0, CS_RAT_LTE, CS_TIER_DISCOVER, disc[3].lo, disc[3].hi, 0, false));
}

static void test_refusals(void)
{
    static const span_t bad[] = {
        {1840000, 1915000}, {1915000, 1930000}, {1850000, 1860000}, {1900000, 2000000},
        {2305000, 2315000}, {2300000, 2305000}, {2315000, 2320000},
    };
    CHECK(cs_plan_init(&plan, CS_PLAN_US) == CS_OK);
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        CHECK(cs_plan_add_range(&plan, CS_TIER_DISCOVER, bad[i].lo, bad[i].hi) == CS_ERR_VALUE);
    }
    CHECK(cs_plan_watch_add(&plan, 1850000) == CS_ERR_VALUE);
    CHECK(cs_plan_watch_add(&plan, 1915000) == CS_ERR_VALUE);
    CHECK(cs_plan_watch_add(&plan, 2310000) == CS_ERR_VALUE);
    CHECK(cs_plan_add_nr_band(&plan, 3) == CS_ERR_VALUE);
    CHECK(cs_plan_add_nr_band(&plan, 39) == CS_ERR_VALUE);
    CHECK(cs_plan_add_nr_band(&plan, 70) == CS_OK);
    CHECK(cs_plan_add_nr_band(&plan, 70) == CS_OK);
    /* just outside the refused ranges */
    CHECK(cs_plan_add_range(&plan, CS_TIER_SLOW, 1915100, 1920000) == CS_OK);
    CHECK(cs_plan_add_range(&plan, CS_TIER_SLOW, 2315100, 2320000) == CS_OK);
    /* domain */
    CHECK(cs_plan_add_range(&plan, CS_TIER_WATCH, 2000000, 2001000) == CS_ERR_ARG);
    CHECK(cs_plan_add_range(&plan, CS_TIER_DISCOVER, 2000050, 2001000) == CS_ERR_ARG);
    CHECK(cs_plan_add_range(&plan, CS_TIER_DISCOVER, 2001000, 2000000) == CS_ERR_ARG);
    CHECK(cs_plan_add_range(&plan, CS_TIER_DISCOVER, 1839900, 1930000) == CS_ERR_ARG);
    CHECK(cs_plan_add_range(&plan, CS_TIER_DISCOVER, 2700000, 2780100) == CS_ERR_ARG);
    CHECK(cs_plan_watch_add(&plan, 2000050) == CS_ERR_ARG);
    CHECK(cs_plan_watch_add(&plan, 2800000) == CS_ERR_ARG);

    CHECK(cs_plan_init(&plan, CS_PLAN_EMPTY) == CS_OK);
    CHECK(cs_plan_add_range(&plan, CS_TIER_DISCOVER, 1840000, 1880000) == CS_OK);
    CHECK(cs_plan_watch_add(&plan, 1850000) == CS_OK);
    CHECK(cs_plan_add_nr_band(&plan, 3) == CS_OK);
}

static void test_args_and_space(void)
{
    cs_plan_step_t s;
    static cs_plan_t zero;
    CHECK(cs_plan_init(NULL, CS_PLAN_US) == CS_ERR_ARG);
    CHECK(cs_plan_init(&plan, (cs_plan_profile_t)0) == CS_ERR_ARG);
    CHECK(cs_plan_init(&plan, CS_PLAN_US) == CS_OK);
    CHECK(cs_plan_next(NULL, 0, &s) == CS_ERR_ARG);
    CHECK(cs_plan_next(&plan, 0, NULL) == CS_ERR_ARG);
    CHECK(cs_plan_next(&zero, 0, &s) == CS_ERR_STATE);
    /* the US profile preloads 6 ranges, the table holds 16 */
    for (uint32_t i = 0; i < 10; i++) {
        CHECK(cs_plan_add_range(&plan, CS_TIER_DISCOVER, 2000000 + i * 1000, 2000000 + i * 1000) == CS_OK);
    }
    CHECK(cs_plan_add_range(&plan, CS_TIER_DISCOVER, 2000000, 2000000) == CS_ERR_SPACE);
    for (uint32_t i = 0; i < CS_PLAN_WATCH_MAX; i++) {
        CHECK(cs_plan_watch_add(&plan, 1930000 + i * 100) == CS_OK);
    }
    CHECK(cs_plan_watch_add(&plan, 1990000) == CS_ERR_SPACE);
    CHECK(cs_plan_watch_add(&plan, 1930000) == CS_OK);
}

static void test_empty_profile(void)
{
    cs_plan_step_t s;
    memset(&s, 0xff, sizeof(s));
    CHECK(cs_plan_init(&plan, CS_PLAN_EMPTY) == CS_OK);
    CHECK(cs_plan_next(&plan, 0, &s) == CS_ERR_EMPTY);
    CHECK(s.rat == 0 && s.range.lo_khz == 0 && s.range.hi_khz == 0);
    /* watch list only: it repeats */
    CHECK(cs_plan_watch_add(&plan, 1850000) == CS_OK);
    CHECK(next_is(0, CS_RAT_LTE, CS_TIER_WATCH, 1850000, 1850000, 0, true));
    CHECK(next_is(0, CS_RAT_LTE, CS_TIER_WATCH, 1850000, 1850000, 0, true));
    /* slice edges: a remainder of 10000 or less is taken whole */
    CHECK(cs_plan_init(&plan, CS_PLAN_EMPTY) == CS_OK);
    CHECK(cs_plan_add_range(&plan, CS_TIER_DISCOVER, 2000000, 2010100) == CS_OK);
    CHECK(cs_plan_add_range(&plan, CS_TIER_DISCOVER, 2020000, 2020000) == CS_OK);
    for (int i = 0; i < 2; i++) {
        CHECK(next_is(0, CS_RAT_LTE, CS_TIER_DISCOVER, 2000000, 2009900, 0, false));
        CHECK(next_is(0, CS_RAT_LTE, CS_TIER_DISCOVER, 2010000, 2010100, 0, false));
        CHECK(next_is(0, CS_RAT_LTE, CS_TIER_DISCOVER, 2020000, 2020000, 0, false));
    }
    /* slow ranges only: nothing else to do, so the sweep repeats */
    CHECK(cs_plan_init(&plan, CS_PLAN_EMPTY) == CS_OK);
    CHECK(cs_plan_add_range(&plan, CS_TIER_SLOW, 2000000, 2000100) == CS_OK);
    CHECK(next_is(0, CS_RAT_LTE, CS_TIER_SLOW, 2000000, 2000100, 0, false));
    CHECK(next_is(0, CS_RAT_LTE, CS_TIER_SLOW, 2000000, 2000100, 0, false));
}

/* A range added while a sweep is in its NR part is not taken for a slow slice. */
static void test_add_during_sweep(void)
{
    CHECK(cs_plan_init(&plan, CS_PLAN_EMPTY) == CS_OK);
    CHECK(cs_plan_add_range(&plan, CS_TIER_SLOW, 2000000, 2000100) == CS_OK);
    CHECK(cs_plan_add_nr_band(&plan, 3) == CS_OK);
    CHECK(next_is(0, CS_RAT_LTE, CS_TIER_SLOW, 2000000, 2000100, 0, false));
    CHECK(cs_plan_add_range(&plan, CS_TIER_DISCOVER, 2100000, 2100100) == CS_OK);
    CHECK(next_is(0, CS_RAT_NR, CS_TIER_SLOW, 1805000, 1880000, 3, false));
    CHECK(next_is(0, CS_RAT_LTE, CS_TIER_DISCOVER, 2100000, 2100100, 0, false));
}

static void test_never_uplink(void)
{
    cs_plan_step_t s;
    CHECK(cs_plan_init(&plan, CS_PLAN_US) == CS_OK);
    for (uint32_t i = 0; i < 2000; i++) {
        CHECK(cs_plan_next(&plan, (uint64_t)i * 30000U, &s) == CS_OK);
        CHECK(s.range.lo_khz > 1915000U);
        CHECK(!(s.range.lo_khz <= 2315000U && s.range.hi_khz >= 2305000U));
        if (s.rat == CS_RAT_LTE) {
            CHECK(s.range.hi_khz - s.range.lo_khz <= CS_PLAN_SLICE_KHZ);
            CHECK(s.range.lo_khz % 100U == 0U && s.range.hi_khz % 100U == 0U);
        }
    }
}

static void test_expected(void)
{
    static const span_t want[4] = {{1930000, 1995000}, {2110000, 2200000}, {2350000, 2360000}, {2496000, 2690000}};
    cs_range_t r[8];
    uint8_t n = 99;
    CHECK(cs_plan_init(&plan, CS_PLAN_US) == CS_OK);
    CHECK(cs_plan_expected(&plan, r, 8, &n) == CS_OK);
    CHECK(n == 4);
    for (int i = 0; i < 4 && n == 4; i++) {
        CHECK(r[i].lo_khz == want[i].lo && r[i].hi_khz == want[i].hi);
    }
    CHECK(cs_plan_expected(&plan, r, 3, &n) == CS_ERR_SPACE);
    CHECK(n == 0);
    CHECK(cs_plan_expected(&plan, NULL, 8, &n) == CS_ERR_ARG);
    CHECK(cs_plan_init(&plan, CS_PLAN_EMPTY) == CS_OK);
    n = 99;
    CHECK(cs_plan_expected(&plan, r, 8, &n) == CS_OK);
    CHECK(n == 0);
}

static void test_xtal(void)
{
    static cs_xtal_t x;
    int32_t v = 123;
    CHECK(cs_xtal_reset(&x) == CS_OK);
    CHECK(cs_xtal_value(&x, &v) == CS_ERR_EMPTY);
    CHECK(v == 0);
    CHECK(cs_xtal_add(&x, 1940000, 1, 9000) == CS_OK);
    CHECK(cs_xtal_add(&x, 1940000, 2, 11000) == CS_OK);
    CHECK(cs_xtal_add(&x, 1940000, 2, 9500) == CS_OK); /* same cell: the latest */
    CHECK(cs_xtal_value(&x, &v) == CS_ERR_EMPTY);      /* two distinct cells only */
    CHECK(cs_xtal_add(&x, 2140000, 1, 20000) == CS_OK);
    CHECK(cs_xtal_value(&x, &v) == CS_OK);
    CHECK(v == 9500);

    CHECK(cs_xtal_reset(&x) == CS_OK);
    CHECK(cs_xtal_add(&x, 1940000, 1, -7) == CS_OK);
    CHECK(cs_xtal_add(&x, 1940000, 2, -5) == CS_OK);
    CHECK(cs_xtal_add(&x, 1940000, 3, -2) == CS_OK);
    CHECK(cs_xtal_add(&x, 1940000, 4, 100) == CS_OK);
    CHECK(cs_xtal_value(&x, &v) == CS_OK);
    CHECK(v == -3); /* (-5 + -2) / 2 = -3.5, toward zero */

    CHECK(cs_xtal_add(&x, 1940000, 9, 25000) == CS_OK);
    CHECK(cs_xtal_add(&x, 1940000, 10, -25000) == CS_OK);
    CHECK(cs_xtal_add(&x, 1940000, 11, 25001) == CS_ERR_VALUE);
    CHECK(cs_xtal_add(&x, 1940000, 11, -25001) == CS_ERR_VALUE);
    for (uint16_t p = 20; p < 23; p++) {
        CHECK(cs_xtal_add(&x, 1940000, p, 0) == CS_OK);
    }
    CHECK(x.n == CS_XTAL_SAMPLES);
    CHECK(cs_xtal_add(&x, 1940000, 99, 0) == CS_ERR_SPACE);
    CHECK(cs_xtal_add(&x, 1940000, 1, 7) == CS_OK); /* a known cell can still be updated */

    CHECK(cs_xtal_add(NULL, 1940000, 1, 0) == CS_ERR_ARG);
    CHECK(cs_xtal_add(&x, 0, 1, 0) == CS_ERR_ARG);
    CHECK(cs_xtal_value(&x, NULL) == CS_ERR_ARG);
    CHECK(cs_xtal_value(NULL, &v) == CS_ERR_ARG);
    CHECK(cs_xtal_reset(NULL) == CS_ERR_ARG);
}

int main(void)
{
    test_point_counts();
    test_us_sequence();
    test_time_goes_back();
    test_watch_cycle();
    test_refusals();
    test_args_and_space();
    test_empty_profile();
    test_add_during_sweep();
    test_never_uplink();
    test_expected();
    test_xtal();
    printf("%d failures\n", failures);
    return failures == 0 ? 0 : 1;
}
