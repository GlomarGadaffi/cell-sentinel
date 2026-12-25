/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Run the rule engine over recorded frames (docs/ARCHITECTURE.md, section 6.3).
 *
 *   sentinel_rules_replay IN OUT KEYHEX LEARN_MS [--freq-check]
 *
 * IN holds concatenated frames. Observations and coverage records drive the engine in file order, with the
 * header uptime as the clock; other record types are ignored. OUT receives one event frame per event.
 * Exit 0, or 1 with one line on stderr. */
#include <stdio.h>
#include <string.h>

#include "sentinel_rules.h"

#define REPLAY_CELLS 128u

/* The expected US downlinks of scan_plan.h (this tool does not link scan_plan). */
static const cs_range_t US_PLAN[] = {
    {1930000u, 1995000u}, {2110000u, 2200000u}, {2350000u, 2360000u}, {2496000u, 2690000u}};

static cs_rules_t g_rules;
static cs_rules_cell_t g_cells[REPLAY_CELLS];
static cs_event_t g_events[REPLAY_CELLS]; /* one coverage record yields at most one event per cell */

typedef struct {
    FILE *out;
    const uint8_t *key;
    uint32_t seq;
} sink_t;

static int fail(const char *what)
{
    (void)fprintf(stderr, "sentinel_rules_replay: %s\n", what);
    return 1;
}

static int hex_digit(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

static bool parse_key(const char *text, uint8_t key[CS_KEY_LEN])
{
    unsigned i;
    if (strlen(text) != 2u * CS_KEY_LEN) {
        return false;
    }
    for (i = 0; i < CS_KEY_LEN; i++) {
        const int hi = hex_digit(text[2u * i]);
        const int lo = hex_digit(text[2u * i + 1u]);
        if (hi < 0 || lo < 0) {
            return false;
        }
        key[i] = (uint8_t)(hi * 16 + lo);
    }
    return true;
}

static bool parse_u32(const char *text, uint32_t *value)
{
    uint64_t v = 0;
    unsigned i;
    for (i = 0; i < 10u && text[i] >= '0' && text[i] <= '9'; i++) {
        v = v * 10u + (uint64_t)(text[i] - '0');
    }
    if (i == 0u || text[i] != '\0' || v > UINT32_MAX) {
        return false;
    }
    *value = (uint32_t)v;
    return true;
}

static bool write_event(sink_t *sink, const cs_header_t *from, const cs_event_t *ev)
{
    cs_record_t rec;
    uint8_t frame[CS_FRAME_MAX];
    size_t len = 0;
    memset(&rec, 0, sizeof rec);
    rec.hdr.type = CS_REC_EVENT;
    rec.hdr.node_id = from->node_id;
    rec.hdr.boot_id = from->boot_id;
    rec.hdr.seq = sink->seq;
    rec.hdr.uptime_ms = from->uptime_ms;
    rec.u.event = *ev;
    if (cs_record_encode(&rec, sink->key, frame, sizeof frame, &len) != CS_OK) {
        return false;
    }
    sink->seq++;
    return fwrite(frame, 1, len, sink->out) == len;
}

/* NULL on success, else what went wrong. */
static const char *feed(const cs_record_t *rec, sink_t *sink)
{
    uint16_t n = 0, i;
    if (rec->hdr.type == CS_REC_OBSERVATION) {
        bool have = false;
        const cs_status_t st = cs_rules_observe(&g_rules, &rec->u.obs, rec->hdr.uptime_ms, &g_events[0], &have);
        if (st != CS_OK && st != CS_ERR_SPACE) { /* a full table is a result, not a failure */
            return "the engine refused an observation";
        }
        n = have ? 1u : 0u;
    } else if (rec->hdr.type == CS_REC_COVERAGE) {
        if (cs_rules_cover(&g_rules, &rec->u.coverage, rec->hdr.uptime_ms, g_events, REPLAY_CELLS, &n) != CS_OK) {
            return "the engine refused a coverage record";
        }
    }
    for (i = 0; i < n && i < REPLAY_CELLS; i++) {
        if (!write_event(sink, &rec->hdr, &g_events[i])) {
            return "cannot write an event";
        }
    }
    return NULL;
}

/* Reads until end of file; each pass consumes one frame, so the file length bounds the loop. */
static const char *replay(FILE *in, sink_t *sink)
{
    for (;;) {
        uint8_t frame[CS_FRAME_MAX];
        cs_header_t hdr;
        cs_record_t rec;
        size_t frame_len = 0;
        const char *error;
        const size_t got = fread(frame, 1, CS_HEADER_LEN, in);
        if (got == 0u) {
            return ferror(in) != 0 ? "read error" : NULL;
        }
        if (got != CS_HEADER_LEN) {
            return "truncated frame header";
        }
        if (cs_record_peek(frame, got, &hdr, &frame_len) != CS_OK || frame_len <= CS_HEADER_LEN ||
            frame_len > CS_FRAME_MAX) {
            return "bad frame header";
        }
        if (fread(frame + CS_HEADER_LEN, 1, frame_len - CS_HEADER_LEN, in) != frame_len - CS_HEADER_LEN) {
            return "truncated frame";
        }
        if (cs_record_decode(frame, frame_len, sink->key, &rec) != CS_OK) {
            return "a frame does not decode (wrong key or invalid content)";
        }
        error = feed(&rec, sink);
        if (error != NULL) {
            return error;
        }
    }
}

static bool start_engine(uint32_t learn_ms, bool freq_check)
{
    cs_rules_config_t cfg;
    unsigned i;
    if (cs_rules_default_config(&cfg) != CS_OK) {
        return false;
    }
    cfg.learn_duration_ms = learn_ms;
    cfg.freq_check = freq_check;
    cfg.nplan = (uint8_t)(sizeof US_PLAN / sizeof US_PLAN[0]);
    for (i = 0; i < cfg.nplan; i++) {
        cfg.plan[i] = US_PLAN[i];
    }
    return cs_rules_init(&g_rules, &cfg, g_cells, REPLAY_CELLS) == CS_OK;
}

int main(int argc, char **argv)
{
    uint8_t key[CS_KEY_LEN];
    uint32_t learn_ms = 0;
    sink_t sink;
    FILE *in;
    const char *error;

    if ((argc != 5 && argc != 6) || (argc == 6 && strcmp(argv[5], "--freq-check") != 0)) {
        return fail("usage: sentinel_rules_replay IN OUT KEYHEX LEARN_MS [--freq-check]");
    }
    if (!parse_key(argv[3], key)) {
        return fail("KEYHEX must be 64 hex digits");
    }
    if (!parse_u32(argv[4], &learn_ms)) {
        return fail("LEARN_MS must be a number of milliseconds below 2^32");
    }
    if (!start_engine(learn_ms, argc == 6)) {
        return fail("cannot start the engine");
    }
    in = fopen(argv[1], "rb");
    if (in == NULL) {
        return fail("cannot open IN");
    }
    sink.out = fopen(argv[2], "wb");
    sink.key = key;
    sink.seq = 0;
    if (sink.out == NULL) {
        (void)fclose(in);
        return fail("cannot open OUT");
    }
    error = replay(in, &sink);
    if (fclose(in) != 0 && error == NULL) {
        error = "cannot close IN";
    }
    if (fclose(sink.out) != 0 && error == NULL) {
        error = "cannot close OUT";
    }
    return error == NULL ? 0 : fail(error);
}
