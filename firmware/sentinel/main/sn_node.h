/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* The node's state and the ESP-IDF side's internal interfaces. One task ("sentinel", core 1) owns all of it:
 * nothing here is shared with another task or with an interrupt. */
#ifndef SN_NODE_H
#define SN_NODE_H

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "cell_record.h"
#include "scan_plan.h"
#include "sentinel_rules.h"

#include "sf_baseline.h"
#include "sf_console.h"
#include "sf_report.h"
#include "sf_scan.h"
#include "sf_selftest.h"

#define SN_FW_BUILD "0.1.0"
#define SN_RULES_CELLS 128u
#define SN_RING_SLOTS 512u
#define SN_EVENTS_MAX 16u
#define SN_RX_GAIN 40
#define SN_SHIFTS_KNOWN 3                       /* offset search with a stored crystal */
#define SN_SAVE_PERIOD_MS (6u * 3600u * 1000u)
#define SN_CAP_ADDED CS_PLAN_RANGES_MAX

typedef struct {
    /* identity, from NVS */
    uint32_t node_id;              /* 0: not provisioned */
    uint32_t boot_id;              /* 0: could not be stored, so no frames are sealed */
    uint32_t seq;
    bool have_key;
    uint8_t key[CS_KEY_LEN];
    /* radio */
    bool radio_ok;
    bool xtal_stored;
    int32_t xtal_ppb;
    /* PSRAM, allocated once at start */
    cs_rules_cell_t *cells;
    cs_ring_slot_t *slots;
    uint8_t *save_buf;             /* CS_RULES_SAVE_MAX(SN_RULES_CELLS) bytes */
    sf_seen_t *seen;

    cs_rules_t rules;
    bool rules_ok;
    cs_ring_t ring;
    bool ring_ok;
    cs_plan_t plan;
    cs_xtal_t xtal_samples;

    uint32_t scan_id;
    uint32_t scans;
    uint32_t lines_dropped;        /* console writes the host did not take */
    bool was_learning;
    sf_baseline_t baseline;        /* an unreadable stored one is not saved over */
    uint32_t table_full_said;      /* status.table_full at the last warning */
    bool have_disc;
    uint32_t last_disc_lo;
    uint64_t save_ms;
    uint64_t cov_ms[4];            /* by cs_plan_tier_t */
    bool have_cov[4];

    uint8_t nwatch;                /* what the plan's watch list holds, for `plan show` */
    uint32_t watch[CS_PLAN_WATCH_MAX];
    uint8_t nadded;                /* ranges added by `plan add` */
    cs_range_t added[SN_CAP_ADDED];

    cs_rules_t test_rules;         /* the self-test's own table */
    cs_rules_cell_t test_cells[SF_SELFTEST_CELLS];
} sn_node_t;

uint64_t sn_now_ms(void);
void sn_save_rules(sn_node_t *n);
bool sn_learning(const sn_node_t *n);
/* The node's own crystal correction into the radio (0 when none is stored). */
void sn_apply_xtal(const sn_node_t *n);
/* Store and apply; false: not stored, nothing changed. */
bool sn_set_xtal(sn_node_t *n, int32_t ppb);

/* sn_store.c: NVS. CS_ERR_EMPTY: nothing stored; CS_ERR_STATE: NVS failed. */
cs_status_t sn_store_init(void);   /* never erases: the key and the baseline are in there */
bool sn_store_up(void);
cs_status_t sn_store_load_identity(sn_node_t *n);
cs_status_t sn_store_next_boot_id(uint32_t *boot_id);
cs_status_t sn_store_node_id(uint32_t node_id);
cs_status_t sn_store_key(const uint8_t key[CS_KEY_LEN]);
cs_status_t sn_store_rules(const uint8_t *buf, size_t len);
cs_status_t sn_store_load_rules(uint8_t *buf, size_t cap, size_t *len);

/* sn_out.c: records to the ring and lines to the console. */
void sn_out_obs(sn_node_t *n, const cs_obs_t *obs);
void sn_out_coverage(sn_node_t *n, const cs_coverage_t *cov);
void sn_out_event(sn_node_t *n, const cs_event_t *ev);
void sn_out_heartbeat(sn_node_t *n, const cs_heartbeat_t *hb);
void sn_out_drain(sn_node_t *n);

/* sn_scan.c: the link wraps, the console bytes and one plan step. */
bool sn_scan_alloc(void); /* the tables, in PSRAM, once at start */
void sn_scan_attach(TaskHandle_t task);
void sn_console_poll(void);
sf_line_t *sn_console_line(void);
uint32_t sn_capture_failures(void);
void sn_scan_step(sn_node_t *n, const cs_plan_step_t *step);

/* sn_nr.c: the upstream NR scan and its results. */
void sn_nr_run(int band, bool xtal_known);
int sn_nr_count(void);
bool sn_nr_cell(int index, sf_nr_cell_t *out);
uint32_t sn_nr_points(int band);

/* sn_cmd.c */
void sn_cmd_run(sn_node_t *n, const char *line);

#endif
