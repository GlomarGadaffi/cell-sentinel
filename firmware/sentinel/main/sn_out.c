/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Records: sealed into the ring and written as "CSF <hex>" lines; the same content as "CSJ <json>" lines for
 * the bench. Whole lines go through sdr_console_write, which the scanner's own output also uses. */
#include <string.h>

#include "sdr_os.h"

#include "sn_node.h"

static cs_record_t s_rec;
static uint8_t s_frame[CS_FRAME_MAX];
static char s_line[CS_LINE_MAX];
static char s_text[SF_TEXT_MAX];

static void write_line(sn_node_t *n, const char *text, size_t len)
{
    if (sdr_console_write(text, len) != 0) {
        n->lines_dropped++;
    }
}

/* Without a node id, a key and a stored boot count nothing is sealed. */
static bool sealing(const sn_node_t *n)
{
    return n->node_id != 0u && n->have_key && n->boot_id != 0u && n->ring_ok && n->seq != UINT32_MAX;
}

/* s_rec.hdr.type and s_rec.u are filled. */
static void seal(sn_node_t *n)
{
    size_t len = 0;
    s_rec.hdr.node_id = n->node_id;
    s_rec.hdr.boot_id = n->boot_id;
    s_rec.hdr.seq = n->seq;
    s_rec.hdr.uptime_ms = sn_now_ms();
    cs_status_t st = cs_record_encode(&s_rec, n->key, s_frame, sizeof(s_frame), &len);
    if (st == CS_OK) {
        st = cs_ring_push(&n->ring, s_frame, len);
    }
    if (st == CS_OK) {
        n->seq++;
    } else {
        sdr_console_printf("record type %u not queued (status %d)\n", (unsigned)s_rec.hdr.type, (int)st);
    }
}

void sn_out_obs(sn_node_t *n, const cs_obs_t *obs)
{
    size_t len = 0;
    if (sealing(n)) {
        memset(&s_rec, 0, sizeof(s_rec));
        s_rec.hdr.type = CS_REC_OBSERVATION;
        s_rec.u.obs = *obs;
        seal(n);
    }
    if (sf_json_obs(obs, sn_now_ms(), s_text, sizeof(s_text), &len) == CS_OK) {
        write_line(n, s_text, len);
    }
}

void sn_out_coverage(sn_node_t *n, const cs_coverage_t *cov)
{
    size_t len = 0;
    if (sealing(n)) {
        memset(&s_rec, 0, sizeof(s_rec));
        s_rec.hdr.type = CS_REC_COVERAGE;
        s_rec.u.coverage = *cov;
        seal(n);
    }
    if (sf_json_cov(cov, sn_now_ms(), s_text, sizeof(s_text), &len) == CS_OK) {
        write_line(n, s_text, len);
    }
}

void sn_out_event(sn_node_t *n, const cs_event_t *ev)
{
    size_t len = 0;
    if (sealing(n)) {
        memset(&s_rec, 0, sizeof(s_rec));
        s_rec.hdr.type = CS_REC_EVENT;
        s_rec.u.event = *ev;
        seal(n);
    }
    if (sf_json_event(ev, sn_now_ms(), s_text, sizeof(s_text), &len) == CS_OK) {
        write_line(n, s_text, len);
    }
    if (sf_alert_line(ev, s_text, sizeof(s_text), &len) == CS_OK) {
        write_line(n, s_text, len);
    }
}

void sn_out_heartbeat(sn_node_t *n, const cs_heartbeat_t *hb)
{
    if (sealing(n)) {
        memset(&s_rec, 0, sizeof(s_rec));
        s_rec.hdr.type = CS_REC_HEARTBEAT;
        s_rec.u.heartbeat = *hb;
        seal(n);
    }
}

/* A frame leaves the ring when the console took all of it; serial has no acknowledgement. */
void sn_out_drain(sn_node_t *n)
{
    if (!n->ring_ok) {
        return;
    }
    for (uint32_t i = 0; i < SN_RING_SLOTS; i++) {
        const uint8_t *frame = NULL;
        size_t frame_len = 0;
        size_t line_len = 0;
        if (cs_ring_peek(&n->ring, 0, &frame, &frame_len) != CS_OK ||
            cs_frame_to_line(frame, frame_len, s_line, sizeof(s_line), &line_len) != CS_OK) {
            return;
        }
        if (sdr_console_write(s_line, line_len) != 0) {
            n->lines_dropped++;
            return; /* no host: keep the frame */
        }
        if (cs_ring_pop(&n->ring) != CS_OK) {
            return;
        }
    }
}
