/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Scanner results to records: cell mapping, scan counters and coverage. Portable C11 (no heap, no ESP-IDF or
 * NoModem headers, caller storage, not thread-safe), so it is tested on the host. The mapping follows
 * docs/ARCHITECTURE.md 6.4 and the strict rules of cell_record.h. */
#ifndef SF_SCAN_H
#define SF_SCAN_H

#include "cell_record.h"

#define SF_CELL_PLMN_MAX 6

/* The fields of the scanner's struct cell that reach a record (NoModem apps/cell_scan/main/scan.h:23-36). */
typedef struct {
    int32_t khz;
    int32_t pci;
    int32_t layout;
    int32_t nprb;          /* 0: no MIB */
    int32_t ports;
    int32_t ppb;
    float signal_db;
    float snr_db;
    float cfo_hz;
    bool xtal_ok;
    bool weak;
    bool sib1;
    bool sib1_no_mem;
    bool barred;
    int32_t band;          /* SIB1's band indicator */
    int32_t nplmn;
    struct {
        int32_t mcc;
        int32_t mnc;
        int32_t mnc_digits;
    } plmn[SF_CELL_PLMN_MAX];
    uint32_t tac;
    uint32_t cell_id;
} sf_lte_cell_t;

/* One scan_run call stops at the first raster point after its cell table has filled (NoModem scan.c, scan_stop),
 * so enough cells low in a range hide everything above them. True when the range has to be resumed: found is
 * cells_max and the call did not reach past lo_khz only. *next_lo_khz is then highest_khz (the largest frequency
 * of the cells returned): that point is scanned again, because cells beyond the table were dropped there.
 * The caller makes at most SF_SCAN_CALLS_MAX calls for one range. */
#define SF_SCAN_CALLS_MAX 4u
bool sf_scan_resume(uint32_t found, uint32_t cells_max, uint32_t highest_khz, uint32_t lo_khz, uint32_t hi_khz,
                    uint32_t *next_lo_khz);

/* The same for struct nr_cell and nr_scan's result (NoModem apps/cell_scan/main/cell_search.h, nr_scan.c). */
typedef struct {
    int32_t khz;           /* SSB frequency */
    int32_t pci;
    int32_t ssb;
    int32_t kssb;
    int32_t scs;           /* kHz */
    int32_t coreset0;
    int32_t ss0;
    float signal_db;
    float snr_db;
    float cfo_hz;
    bool mib;
    bool barred;
} sf_nr_cell_t;

/* CS_ERR_VALUE: frequency or PCI no record can carry. Details that break a rule are left out, not refused. */
cs_status_t sf_obs_from_lte(const sf_lte_cell_t *in, uint32_t scan_id, uint8_t rx_gain, cs_obs_t *out);
cs_status_t sf_obs_from_nr(const sf_nr_cell_t *in, uint32_t scan_id, uint8_t rx_gain, cs_obs_t *out);

/* Counters of one scanner call, fed by the link wraps around tune and capture. A raster point is "not
 * searched" after SF_CAPTURE_FAIL_LIMIT failed captures: in LTE only among the PSS round's captures (the first
 * SF_PSS_ROUND good ones after the tune), as scan.c's pss_round does (NoModem scan.c:154-172); in NR among all
 * captures of a tuning. */
#define SF_CAPTURE_FAIL_LIMIT 4u
#define SF_PSS_ROUND 6u

typedef struct {
    uint8_t rat;
    uint8_t ok;
    uint8_t fail;
    bool searching;
    uint16_t tunes;              /* tune calls that succeeded or failed */
    uint16_t not_tunable;
    uint16_t no_capture;
    uint32_t capture_failures;   /* since sf_stats_reset */
} sf_stats_t;

cs_status_t sf_stats_reset(sf_stats_t *s);
cs_status_t sf_stats_begin(sf_stats_t *s, uint8_t rat); /* keeps capture_failures */
void sf_stats_tune(sf_stats_t *s, bool ok);
void sf_stats_capture(sf_stats_t *s, bool ok);

/* Coverage of one scan_id, possibly of several scanner calls (the watch cycle). */
#define SF_COV_PARTS 32u       /* CS_PLAN_WATCH_MAX */

typedef struct {
    cs_range_t range;
    uint16_t points;
    uint16_t not_tunable;
    uint16_t no_capture;
    uint16_t cells;
    uint8_t flags;             /* CS_COV_STOPPED_EARLY, CS_COV_TABLE_FULL */
} sf_cov_part_t;

typedef struct {
    uint32_t scan_id;
    uint64_t start_ms;
    uint8_t rat;
    uint8_t n;                 /* 0: nothing collected */
    sf_cov_part_t part[SF_COV_PARTS];
} sf_cov_t;

cs_status_t sf_cov_begin(sf_cov_t *c, uint32_t scan_id, uint8_t rat, uint64_t now_ms);
cs_status_t sf_cov_add(sf_cov_t *c, const sf_cov_part_t *part); /* CS_ERR_SPACE when full */
/* Record number chunk (0..), CS_COV_RANGES_MAX ranges each. CS_ERR_EMPTY beyond the last. */
cs_status_t sf_cov_record(const sf_cov_t *c, uint8_t chunk, uint64_t now_ms, int32_t xtal_ppb, bool xtal_known,
                          uint8_t rx_gain, cs_coverage_t *out);

#endif
