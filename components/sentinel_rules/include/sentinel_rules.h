/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* On-node baseline and anomaly engine. Portable C11: no heap, no ESP-IDF headers, no global mutable
 * state. All storage is the caller's. One engine is used by one task at a time (not thread-safe).
 *
 * The engine takes observation and coverage records (cell_record.h types; it needs only the headers, not
 * the codec) and returns event payloads. It says "unusual" with reasons; it never identifies an attack.
 * The behaviour of every reason, its points and its thresholds are in docs/ARCHITECTURE.md, "Rules".
 *
 * Time: now_ms is the node's monotonic uptime. It may restart from a small value after a reboot (saved
 * state reloaded); a value lower than the previous one counts as zero elapsed time. There is no wall time.
 *
 * Levels are centi-dB relative to this node's receiver; rates are integers; no floating point is needed
 * in this interface. */
#ifndef SENTINEL_RULES_H
#define SENTINEL_RULES_H

#include "cell_record.h"

#define CS_RULES_CELL_BYTES 160u
#define CS_RULES_ENGINE_BYTES 512u
#define CS_RULES_CELLS_LIMIT 512u      /* largest capacity accepted by init */
#define CS_RULES_PLAN_MAX 8u
#define CS_RULES_FREQ_TOL_KHZ 300u     /* same rat and PCI within this: the same cell (scanner merge width) */
#define CS_RULES_SAVE_MAX(capacity) (CS_RULES_ENGINE_BYTES + (size_t)(capacity) * CS_RULES_CELL_BYTES)

/* Opaque storage. The implementation checks with _Static_assert that its types fit. */
typedef union {
    uint8_t bytes[CS_RULES_CELL_BYTES];
    uint64_t align;
} cs_rules_cell_t;

typedef union {
    uint8_t bytes[CS_RULES_ENGINE_BYTES];
    uint64_t align;
} cs_rules_t;

typedef struct {
    uint32_t learn_duration_ms;    /* learning ends by itself after this much learning time; 0: only by call */
    uint16_t report_score;         /* score at which CS_EVT_UNUSUAL is set */
    int16_t level_jump_cdb;        /* known cell above its learned level, after common shift */
    int16_t strong_new_cdb;        /* new cell above the median of learned cells near its frequency */
    int16_t env_shift_cdb;         /* common shift that means the node's surroundings changed */
    uint8_t new_confirm;           /* sightings (distinct scan_id) before a new cell with a MIB is reported */
    uint8_t new_confirm_no_mib;    /* the same, without a MIB */
    uint8_t change_confirm;        /* sightings that differ before a change on a known cell is reported, 1..8:
                                    * among its last 8 for broadcast values, consecutive for level and frequency */
    uint8_t absent_misses;         /* covering scans in a row without it before ABSENT */
    uint8_t absent_presence_pct;   /* learned presence needed before ABSENT, 0..100 */
    uint8_t short_lived_misses;    /* covering scans in a row without a new cell before it is retired; one not
                                    * yet confirmed is also kept until window_ms after it was last heard */
    bool freq_check;               /* CS_RSN_FREQ_OFFSET enabled; off until measured on hardware */
    int32_t freq_threshold_ppb;
    uint32_t window_ms;            /* how recent a sighting must be to serve as a level or frequency anchor
                                    * (STRONG_NEW falls back to stored levels); also see short_lived_misses */
    uint32_t cooldown_ms;          /* per cell: repeat an event only for a new reason or after this */
    uint8_t nplan;                 /* 0: CS_RSN_OUTSIDE_PLAN disabled */
    cs_range_t plan[CS_RULES_PLAN_MAX]; /* expected downlink frequencies */
} cs_rules_config_t;

/* learn 14 days; report 4; jump 1200 cdB; strong 1000; env 600; confirm 2/3/2; absent 5 at 90 %;
 * short-lived 3; freq_check off, 1000 ppb; window 600000 ms; cooldown 86400000 ms; nplan 0.
 * All are starting values, not fitted to data. */
cs_status_t cs_rules_default_config(cs_rules_config_t *cfg);

/* Starts empty, in learning mode. cfg is copied; cells[0..capacity) stays owned by the caller and must
 * live as long as the engine. 1 <= capacity <= CS_RULES_CELLS_LIMIT. CS_ERR_VALUE: bad config (a zero
 * confirm or miss count, change_confirm over 8, presence over 100, nplan over CS_RULES_PLAN_MAX, lo > hi). */
cs_status_t cs_rules_init(cs_rules_t *r, const cs_rules_config_t *cfg, cs_rules_cell_t *cells, uint16_t capacity);

/* true: (re)enter learning, keeping what is known and restarting the learning clock. Learning turns every
 * cell heard into baseline and emits no event. false: watch; cells retain what they learned. */
cs_status_t cs_rules_set_learning(cs_rules_t *r, bool learning);

/* One observation. At most one event: *have_event tells whether *ev was filled. obs must satisfy the
 * strict rules of cell_record.h (CS_ERR_VALUE, engine unchanged). Missing details (no MIB, no SIB1) never
 * count as a change.
 * The table: learning leaves capacity / 8 slots free. With no free slot a new cell takes the place of a pending
 * cell that is gone, else of a learned cell unheard for 3 days, else of the weakest pending cell if the new one
 * is stronger (or as strong, against an unconfirmed one). CS_ERR_SPACE: none of these, the cell was not added.
 * status.table_full counts those refusals and every learned or confirmed cell that had to go. */
cs_status_t cs_rules_observe(cs_rules_t *r, const cs_obs_t *obs, uint64_t now_ms, cs_event_t *ev,
                             bool *have_event);

/* A scan's coverage, after its observations. Counts misses for cells of cov->rat inside cov->ranges that
 * had no observation with cov->scan_id; a scan with no_capture, not_tunable, STOPPED_EARLY or TABLE_FULL
 * counts no misses. Writes up to max events to evs (max may be 0 with evs NULL), *n = number written;
 * events that did not fit are lost and counted in status.events_dropped. */
cs_status_t cs_rules_cover(cs_rules_t *r, const cs_coverage_t *cov, uint64_t now_ms, cs_event_t *evs,
                           uint16_t max, uint16_t *n);

/* Operator decisions about a cell (matched as above). accept: its latest observation becomes the baseline.
 * forget: remove it. CS_ERR_EMPTY: no such cell. */
cs_status_t cs_rules_accept(cs_rules_t *r, uint8_t rat, uint32_t freq_khz, uint16_t pci);
cs_status_t cs_rules_forget(cs_rules_t *r, uint8_t rat, uint32_t freq_khz, uint16_t pci);

typedef struct {
    bool learning;
    uint64_t learned_ms;       /* learning time accumulated */
    uint16_t capacity;
    uint16_t cells;            /* in use */
    uint16_t learned;          /* of those, part of the baseline */
    uint32_t table_full;
    uint32_t events_dropped;
} cs_rules_status_t;

cs_status_t cs_rules_status(const cs_rules_t *r, cs_rules_status_t *out);

typedef struct {
    uint32_t freq_khz;
    uint16_t pci;
    uint8_t rat;
    bool learned;              /* false: new since learning, not accepted */
    bool has_identity;         /* a SIB1 has been stored */
    cs_plmn_t plmn;
    uint16_t tac;
    uint32_t cell_id;
    uint8_t nprb;              /* 0: unknown */
    uint8_t ports;             /* 0: unknown */
    int16_t level_cdb;         /* learned (or, if not learned, latest) level */
    uint32_t sightings;
    uint32_t misses_in_row;
} cs_rules_cell_info_t;

/* index 0..status.cells-1, in no particular order; CS_ERR_EMPTY beyond. The firmware uses this to build
 * the watch list, the sim harness and `status` to show what was learned. */
cs_status_t cs_rules_cell_at(const cs_rules_t *r, uint16_t index, cs_rules_cell_info_t *out);

/* Persist across reboots. The format is private to this module, versioned, and at most
 * CS_RULES_SAVE_MAX(capacity) bytes. save: CS_ERR_SPACE if cap is too small. load: replaces the baseline,
 * mode and learning time of an initialised engine (config stays as given to init); CS_ERR_STATE for a
 * wrong version or damaged data, CS_ERR_SPACE when it holds more cells than capacity; the engine is then
 * unchanged. Integrity against storage faults is checked; authenticity is not. */
cs_status_t cs_rules_save(const cs_rules_t *r, uint8_t *buf, size_t cap, size_t *len);
cs_status_t cs_rules_load(cs_rules_t *r, const uint8_t *buf, size_t len);

#endif
