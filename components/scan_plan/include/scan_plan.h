/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* What to tune next, and which crystal value to trust. Portable C11: no heap, no ESP-IDF headers, caller
 * storage, not thread-safe. All frequencies in kHz, LTE on the 100 kHz raster. */
#ifndef SCAN_PLAN_H
#define SCAN_PLAN_H

#include "cell_record.h"

#define CS_PLAN_BYTES 768u
#define CS_PLAN_RANGES_MAX 16u
#define CS_PLAN_WATCH_MAX 32u
#define CS_PLAN_NR_MAX 8u
#define CS_PLAN_STEP_KHZ 100u
#define CS_PLAN_SLICE_KHZ 10000u      /* a slice holds hi - lo <= this (101 points) */
#define CS_PLAN_SLOW_PERIOD_MS 2700000u /* a sweep of the slow set starts every 45 min */
#define CS_PLAN_REACH_LO_KHZ 1840000u
#define CS_PLAN_REACH_HI_KHZ 2780000u

typedef enum {
    CS_PLAN_US = 1,      /* preloaded US downlink set; refuses uplink ranges */
    CS_PLAN_EMPTY = 2    /* caller adds every range; only the radio's reach is enforced */
} cs_plan_profile_t;

typedef enum {
    CS_TIER_WATCH = 1,   /* one known frequency */
    CS_TIER_DISCOVER = 2,
    CS_TIER_SLOW = 3
} cs_plan_tier_t;

typedef struct {
    uint8_t rat;           /* CS_RAT_* */
    uint8_t tier;          /* cs_plan_tier_t */
    uint8_t nr_band;       /* NR steps only, else 0 */
    bool end_of_watch;     /* last watch step of this cycle: emit the watch coverage record */
    cs_range_t range;      /* LTE: what to pass to the scanner; NR: the band's downlink edges */
} cs_plan_step_t;

typedef union {
    uint8_t bytes[CS_PLAN_BYTES];
    uint64_t align;
} cs_plan_t;

/* US profile:
 *   discover: LTE 1930000-1995000, 2110000-2180000, 2350000-2360000
 *   slow:     LTE 1995000-2020000, 2180000-2200000, 2496000-2690000; NR bands 25, 66, 30, 41
 * Refused in the US profile (CS_ERR_VALUE): any range overlapping 1840000-1915000 or 2305000-2315000
 * (phone uplink or nothing to hear), and NR bands other than 25, 30, 41, 66, 70. */
cs_status_t cs_plan_init(cs_plan_t *p, cs_plan_profile_t profile);
/* tier is DISCOVER or SLOW; 100 kHz multiples inside the radio's reach. CS_ERR_SPACE when full. */
cs_status_t cs_plan_add_range(cs_plan_t *p, cs_plan_tier_t tier, uint32_t lo_khz, uint32_t hi_khz);
cs_status_t cs_plan_add_nr_band(cs_plan_t *p, uint8_t band); /* slow tier */
/* Watch list: rat LTE only. Adding a frequency already there is CS_OK. The same uplink rules apply. */
cs_status_t cs_plan_watch_add(cs_plan_t *p, uint32_t freq_khz);
cs_status_t cs_plan_watch_clear(cs_plan_t *p);

/* The next step. One cycle = every watch frequency (ascending), then one other step: the next slice or NR
 * band of a slow sweep while one is running (one starts when CS_PLAN_SLOW_PERIOD_MS has passed, the first
 * after one full discovery round), else the next discovery slice. Slices run lo..lo+9900, the next starts
 * 100 kHz later; a remainder with hi - lo <= 10000 is taken whole. CS_ERR_EMPTY: nothing configured.
 * The same inputs give the same sequence. */
cs_status_t cs_plan_next(cs_plan_t *p, uint64_t now_ms, cs_plan_step_t *step);

/* The US profile's expected downlinks for cs_rules_config_t.plan: 1930000-1995000, 2110000-2200000,
 * 2350000-2360000, 2496000-2690000. For CS_PLAN_EMPTY, *n = 0. CS_ERR_SPACE if max is too small. */
cs_status_t cs_plan_expected(const cs_plan_t *p, cs_range_t *ranges, uint8_t max, uint8_t *n);

/* Crystal value policy. The node does not use the upstream rule (trust the strongest cell, rewrite on
 * 1 ppm): a transmitter with a wrong carrier could then move the node's reference. Instead a value is
 * derived once from the median of several precise measurements and afterwards changes only by operator
 * command. */
#define CS_XTAL_SAMPLES 9u
#define CS_XTAL_MIN_SAMPLES 3u
#define CS_XTAL_MAX_PPB 25000      /* the scanner's SCAN_XTAL_MAX_PPB */

typedef struct {                   /* zero-initialise, or cs_xtal_reset */
    int32_t ppb[CS_XTAL_SAMPLES];
    uint32_t freq_khz[CS_XTAL_SAMPLES];
    uint16_t pci[CS_XTAL_SAMPLES];
    uint8_t n;
} cs_xtal_t;

cs_status_t cs_xtal_reset(cs_xtal_t *x);
/* One precise measurement of one cell. One sample per (freq_khz, pci), the latest kept; when full, further
 * cells are ignored with CS_ERR_SPACE. |ppb| over CS_XTAL_MAX_PPB: CS_ERR_VALUE. */
cs_status_t cs_xtal_add(cs_xtal_t *x, uint32_t freq_khz, uint16_t pci, int32_t ppb);
/* Median of the samples (mean of the middle two for an even count, rounded toward zero).
 * CS_ERR_EMPTY with fewer than CS_XTAL_MIN_SAMPLES distinct cells. */
cs_status_t cs_xtal_value(const cs_xtal_t *x, int32_t *ppb);

#endif
