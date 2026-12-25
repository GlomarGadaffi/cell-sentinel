/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Serial output text and reporting rates. Portable C11: no heap, caller storage, not thread-safe.
 * JSON form: docs/ARCHITECTURE.md 6.4 and 6.6. Rates: 4.2. */
#ifndef SF_REPORT_H
#define SF_REPORT_H

#include "cell_record.h"

#define SF_TEXT_MAX 768u              /* holds any line below */
#define SF_SEEN_MAX 128u
#define SF_OBS_PERIOD_MS 300000u
#define SF_COV_PERIOD_MS 300000u
#define SF_HEARTBEAT_PERIOD_MS 60000u
#define SF_SAME_CELL_KHZ 300u

/* Each writes one whole line, "\n" and NUL included, into buf; *len excludes the NUL. CS_ERR_SPACE when it
 * does not fit. The JSON lines start "CSJ ". */
cs_status_t sf_json_obs(const cs_obs_t *o, uint64_t ms, char *buf, size_t cap, size_t *len);
cs_status_t sf_json_cov(const cs_coverage_t *c, uint64_t ms, char *buf, size_t cap, size_t *len);
cs_status_t sf_json_event(const cs_event_t *e, uint64_t ms, char *buf, size_t cap, size_t *len);
/* The line for a person: "unusual: ..." with the reasons. CS_ERR_STATE for an event below the report score. */
cs_status_t sf_alert_line(const cs_event_t *e, char *buf, size_t cap, size_t *len);
/* "unknown reason" outside 1..CS_RSN_COUNT. */
const char *sf_reason_name(uint8_t code);

/* True when something with this period has not been done, or was done period_ms ago or longer. A now_ms below
 * last_ms (uptime restarted) is due. */
bool sf_due(uint64_t now_ms, uint64_t last_ms, bool have_last, uint32_t period_ms);

/* Which observations to send: each cell at most once per SF_OBS_PERIOD_MS, at once when a detail it carries
 * differs from the last one sent. A missing detail is not a difference. */
typedef struct {
    uint64_t sent_ms;
    uint32_t freq_khz;
    uint16_t pci;
    uint8_t rat;
    cs_obs_t known;            /* the details last sent */
} sf_seen_entry_t;

typedef struct {
    uint16_t n;
    sf_seen_entry_t e[SF_SEEN_MAX];
} sf_seen_t;

cs_status_t sf_seen_reset(sf_seen_t *s);
/* *send: emit this observation now (and it is recorded as sent). A full table forgets the oldest. */
cs_status_t sf_seen_obs(sf_seen_t *s, const cs_obs_t *o, uint64_t now_ms, bool *send);

#endif
