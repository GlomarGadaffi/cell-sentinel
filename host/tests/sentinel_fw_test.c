/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* The portable logic of firmware/sentinel, without other modules' code. Expected values come from
 * cell_record.h's strict rules, docs/ARCHITECTURE.md 4.2, 6.4 and 6.6, and NoModem's pss_round. */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "../../firmware/sentinel/logic/sf_baseline.c"
#include "../../firmware/sentinel/logic/sf_console.c"
#include "../../firmware/sentinel/logic/sf_report.c"
#include "../../firmware/sentinel/logic/sf_scan.c"

static int failures;
#define CHECK(c)                                                  \
    do {                                                          \
        if (!(c)) {                                               \
            failures++;                                           \
            printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c);    \
        }                                                         \
    } while (0)

static sf_lte_cell_t full_cell(void)
{
    sf_lte_cell_t c;
    memset(&c, 0, sizeof(c));
    c.khz = 1940000;
    c.pci = 37;
    c.layout = 0;
    c.nprb = 50;
    c.ports = 2;
    c.ppb = 9636;
    c.signal_db = -47.8f;
    c.snr_db = 9.6f;
    c.cfo_hz = -35.4f;
    c.xtal_ok = true;
    c.sib1 = true;
    c.band = 2;
    c.nplmn = 1;
    c.plmn[0].mcc = 1;
    c.plmn[0].mnc = 1;
    c.plmn[0].mnc_digits = 2;
    c.tac = 4321;
    c.cell_id = 26113;
    return c;
}

static void test_map_lte(void)
{
    sf_lte_cell_t c = full_cell();
    cs_obs_t o;
    CHECK(sf_obs_from_lte(&c, 5, 40, &o) == CS_OK);
    CHECK(o.scan_id == 5 && o.freq_khz == 1940000 && o.pci == 37 && o.rat == CS_RAT_LTE && o.layout == 0);
    CHECK(o.flags == (CS_OBS_HAS_MIB | CS_OBS_HAS_SIB1 | CS_OBS_PRECISE));
    CHECK(o.nprb == 50 && o.ports == 2 && o.rx_gain == 40 && o.sib_band == 2);
    CHECK(o.signal_cdb == -4780 && o.snr_cdb == 960 && o.cfo_hz == -35 && o.xtal_ppb == 9636);
    CHECK(o.tac == 4321 && o.cell_id == 26113 && o.nplmn == 1);
    CHECK(o.plmn[0].mcc == 1 && o.plmn[0].mnc == 1 && o.plmn[0].mnc_digits == 2);
    CHECK(o.nr_scs_khz == 0);

    c.barred = true;
    c.weak = true;
    c.sib1_no_mem = true;
    CHECK(sf_obs_from_lte(&c, 5, 40, &o) == CS_OK);
    CHECK(o.flags == (CS_OBS_HAS_MIB | CS_OBS_HAS_SIB1 | CS_OBS_PRECISE | CS_OBS_BARRED | CS_OBS_WEAK |
                      CS_OBS_SIB1_NO_MEM));

    /* no MIB: nothing that needs it, whatever the other fields say */
    c = full_cell();
    c.nprb = 0;
    c.barred = true;
    CHECK(sf_obs_from_lte(&c, 5, 40, &o) == CS_OK);
    CHECK(o.flags == 0 && o.nprb == 0 && o.ports == 0 && o.xtal_ppb == 0);
    CHECK(o.tac == 0 && o.cell_id == 0 && o.nplmn == 0 && o.plmn[0].mnc_digits == 0 && o.sib_band == 0);

    /* a MIB only happens on FDD normal CP */
    c = full_cell();
    c.layout = 2;
    CHECK(sf_obs_from_lte(&c, 5, 40, &o) == CS_OK);
    CHECK(o.layout == 2 && o.flags == 0 && o.nprb == 0);
    c = full_cell();
    c.ports = 3;
    CHECK(sf_obs_from_lte(&c, 5, 40, &o) == CS_OK);
    CHECK(o.flags == 0);

    /* a first PLMN entry without MCC gives -1 (sib1.c:39-42): the SIB1 is not decoded */
    c = full_cell();
    c.plmn[0].mcc = -1;
    c.barred = true;
    CHECK(sf_obs_from_lte(&c, 5, 40, &o) == CS_OK);
    CHECK(o.flags == (CS_OBS_HAS_MIB | CS_OBS_PRECISE));
    CHECK(o.tac == 0 && o.cell_id == 0 && o.nplmn == 0 && o.plmn[0].mcc == 0);
    c = full_cell();
    c.plmn[0].mnc = 100; /* two digits cannot be 100 */
    CHECK(sf_obs_from_lte(&c, 5, 40, &o) == CS_OK);
    CHECK((o.flags & CS_OBS_HAS_SIB1) == 0);

    /* A transmitter controls the digits (sib1.c digits() takes any nibble), so one bad entry must not take the
     * cell identity, TAC and good networks with it. MNC nibbles F,F read as 165. */
    c = full_cell();
    c.nplmn = 2;
    c.plmn[1].mcc = 1;
    c.plmn[1].mnc = 165;
    c.plmn[1].mnc_digits = 2;
    CHECK(sf_obs_from_lte(&c, 5, 40, &o) == CS_OK);
    CHECK((o.flags & CS_OBS_HAS_SIB1) != 0 && o.tac == 4321 && o.cell_id == 26113 && o.nplmn == 1);
    CHECK(o.plmn[0].mcc == 1 && o.plmn[0].mnc == 1 && o.plmn[1].mcc == 0 && o.plmn[1].mnc_digits == 0);

    /* bad first and middle entries: the good ones keep their order */
    c = full_cell();
    c.nplmn = 4;
    c.plmn[0].mcc = 1000;
    c.plmn[1].mcc = 999;
    c.plmn[1].mnc = 99;
    c.plmn[1].mnc_digits = 2;
    c.plmn[2].mcc = 1;
    c.plmn[2].mnc = 1000;
    c.plmn[2].mnc_digits = 3;
    c.plmn[3].mcc = 1;
    c.plmn[3].mnc = 2;
    c.plmn[3].mnc_digits = 2;
    CHECK(sf_obs_from_lte(&c, 5, 40, &o) == CS_OK);
    CHECK((o.flags & CS_OBS_HAS_SIB1) != 0 && o.nplmn == 2 && o.cell_id == 26113);
    CHECK(o.plmn[0].mcc == 999 && o.plmn[0].mnc == 99 && o.plmn[1].mcc == 1 && o.plmn[1].mnc == 2);
    CHECK(o.plmn[2].mcc == 0 && o.plmn[2].mnc_digits == 0);

    c = full_cell();
    c.ppb = 60000; /* outside +-50000: neither value nor PRECISE */
    CHECK(sf_obs_from_lte(&c, 5, 40, &o) == CS_OK);
    CHECK(o.xtal_ppb == 0 && (o.flags & CS_OBS_PRECISE) == 0);
    c.ppb = -50000;
    CHECK(sf_obs_from_lte(&c, 5, 40, &o) == CS_OK);
    CHECK(o.xtal_ppb == -50000 && (o.flags & CS_OBS_PRECISE) != 0);

    c = full_cell();
    c.signal_db = 400.0f;
    c.snr_db = -400.0f;
    CHECK(sf_obs_from_lte(&c, 5, 40, &o) == CS_OK);
    CHECK(o.signal_cdb == 32767 && o.snr_cdb == -32768);
    c.signal_db = nanf("");
    CHECK(sf_obs_from_lte(&c, 5, 40, &o) == CS_OK);
    CHECK(o.signal_cdb == 0);

    c = full_cell();
    c.band = 64; /* "a band above 64" */
    CHECK(sf_obs_from_lte(&c, 5, 40, &o) == CS_OK);
    CHECK(o.sib_band == 0);

    c = full_cell();
    c.pci = 504;
    CHECK(sf_obs_from_lte(&c, 5, 40, &o) == CS_ERR_VALUE);
    CHECK(o.freq_khz == 0 && o.flags == 0);
    c = full_cell();
    c.khz = 0;
    CHECK(sf_obs_from_lte(&c, 5, 40, &o) == CS_ERR_VALUE);
    CHECK(sf_obs_from_lte(NULL, 5, 40, &o) == CS_ERR_ARG);
}

static void test_map_nr(void)
{
    sf_nr_cell_t c;
    cs_obs_t o;
    memset(&c, 0, sizeof(c));
    c.khz = 1974050;
    c.pci = 1007;
    c.mib = true;
    c.barred = true;
    c.scs = 30;
    c.kssb = 4;
    c.coreset0 = 6;
    c.ss0 = 2;
    c.ssb = 3;
    c.signal_db = -51.25f;
    c.snr_db = 3.5f;
    c.cfo_hz = 210.6f;
    CHECK(sf_obs_from_nr(&c, 9, 40, &o) == CS_OK);
    CHECK(o.rat == CS_RAT_NR && o.freq_khz == 1974050 && o.pci == 1007 && o.layout == 0 && o.scan_id == 9);
    CHECK(o.flags == (CS_OBS_HAS_MIB | CS_OBS_BARRED));
    CHECK(o.nr_scs_khz == 30 && o.nr_kssb == 4 && o.nr_coreset0 == 6 && o.nr_ss0 == 2 && o.nr_ssb == 3);
    CHECK(o.signal_cdb == -5125 && o.snr_cdb == 350 && o.cfo_hz == 211);
    CHECK(o.nprb == 0 && o.ports == 0 && o.xtal_ppb == 0 && o.nplmn == 0);

    c.mib = false;
    CHECK(sf_obs_from_nr(&c, 9, 40, &o) == CS_OK);
    CHECK(o.flags == 0 && o.nr_scs_khz == 0 && o.nr_kssb == 0 && o.nr_ssb == 0);
    c.mib = true;
    c.scs = 45;
    CHECK(sf_obs_from_nr(&c, 9, 40, &o) == CS_OK);
    CHECK(o.flags == 0 && o.nr_scs_khz == 0);
    c.pci = 1008;
    CHECK(sf_obs_from_nr(&c, 9, 40, &o) == CS_ERR_VALUE);
}

static void captures(sf_stats_t *s, int n, bool ok)
{
    for (int i = 0; i < n; i++) {
        sf_stats_capture(s, ok);
    }
}

static void test_stats(void)
{
    sf_stats_t s;
    CHECK(sf_stats_reset(&s) == CS_OK);
    CHECK(sf_stats_begin(&s, CS_RAT_LTE) == CS_OK);
    captures(&s, 4, false); /* before any tune: not a raster point */
    CHECK(s.no_capture == 0 && s.capture_failures == 4);
    sf_stats_tune(&s, true);
    captures(&s, 3, false);
    captures(&s, 6, true); /* three failures are retried: searched */
    captures(&s, 9, false); /* after the PSS round: MIB captures */
    CHECK(s.no_capture == 0);
    sf_stats_tune(&s, true);
    captures(&s, 2, true);
    captures(&s, 4, false); /* the fourth failure of the round: not searched */
    captures(&s, 4, false);
    CHECK(s.no_capture == 1);
    sf_stats_tune(&s, false);
    CHECK(s.tunes == 3 && s.not_tunable == 1 && s.no_capture == 1);
    CHECK(s.capture_failures == 4 + 3 + 9 + 8);
    CHECK(sf_stats_begin(&s, CS_RAT_NR) == CS_OK);
    CHECK(s.tunes == 0 && s.no_capture == 0 && s.capture_failures == 24);
    sf_stats_tune(&s, true);
    captures(&s, 18, true);
    captures(&s, 4, false);
    captures(&s, 4, false); /* one tuning counts once */
    CHECK(s.no_capture == 1);
    CHECK(sf_stats_begin(&s, 3) == CS_ERR_ARG);
    CHECK(sf_stats_begin(NULL, CS_RAT_LTE) == CS_ERR_ARG);
}

static void test_coverage(void)
{
    static sf_cov_t c;
    cs_coverage_t r;
    CHECK(sf_cov_begin(&c, 77, CS_RAT_LTE, 1000) == CS_OK);
    CHECK(sf_cov_record(&c, 0, 2000, 0, false, 40, &r) == CS_ERR_EMPTY);
    for (uint32_t i = 0; i < 20; i++) {
        sf_cov_part_t p;
        memset(&p, 0, sizeof(p));
        p.range.lo_khz = 1930000 + i * 100;
        p.range.hi_khz = p.range.lo_khz;
        p.points = 1;
        p.cells = 2;
        p.no_capture = (uint16_t)(i == 17 ? 1 : 0);
        p.not_tunable = (uint16_t)(i == 3 ? 1 : 0);
        p.flags = (uint8_t)(i == 18 ? CS_COV_TABLE_FULL : 0);
        CHECK(sf_cov_add(&c, &p) == CS_OK);
    }
    CHECK(sf_cov_record(&c, 0, 3500, 9636, true, 40, &r) == CS_OK);
    CHECK(r.scan_id == 77 && r.rat == CS_RAT_LTE && r.nranges == 16);
    CHECK(r.start_uptime_ms == 1000 && r.duration_ms == 2500 && r.xtal_ppb == 9636 && r.rx_gain == 40);
    CHECK(r.points == 16 && r.cells == 32 && r.not_tunable == 1 && r.no_capture == 0);
    CHECK(r.flags == CS_COV_XTAL_KNOWN);
    CHECK(r.ranges[0].lo_khz == 1930000 && r.ranges[15].hi_khz == 1931500);
    CHECK(sf_cov_record(&c, 1, 3500, 0, false, 40, &r) == CS_OK);
    CHECK(r.scan_id == 77 && r.nranges == 4 && r.points == 4 && r.cells == 8);
    CHECK(r.no_capture == 1 && r.not_tunable == 0 && r.flags == CS_COV_TABLE_FULL && r.xtal_ppb == 0);
    CHECK(r.ranges[0].lo_khz == 1931600 && r.ranges[4].lo_khz == 0 && r.ranges[4].hi_khz == 0);
    CHECK(sf_cov_record(&c, 2, 3500, 0, false, 40, &r) == CS_ERR_EMPTY);
    for (uint32_t i = 20; i < SF_COV_PARTS; i++) {
        sf_cov_part_t p;
        memset(&p, 0, sizeof(p));
        p.range.lo_khz = p.range.hi_khz = 1960000;
        CHECK(sf_cov_add(&c, &p) == CS_OK);
    }
    {
        sf_cov_part_t p;
        memset(&p, 0, sizeof(p));
        p.range.lo_khz = p.range.hi_khz = 1960000;
        CHECK(sf_cov_add(&c, &p) == CS_ERR_SPACE);
    }
}

static void test_json(void)
{
    static char buf[SF_TEXT_MAX];
    sf_lte_cell_t c = full_cell();
    cs_obs_t o;
    cs_coverage_t cov;
    cs_event_t e;
    size_t len = 0;
    static const char want_obs[] =
        "CSJ {\"t\":\"obs\",\"ms\":123456,\"scan_id\":5,\"rat\":\"lte\",\"freq_khz\":1940000,\"pci\":37,"
        "\"layout\":0,\"mib\":true,\"sib1\":true,\"precise\":true,\"barred\":false,\"weak\":false,"
        "\"sib1_no_mem\":false,\"nprb\":50,\"ports\":2,\"rx_gain\":40,\"sib_band\":2,\"signal_cdb\":-4780,"
        "\"snr_cdb\":960,\"cfo_hz\":-35,\"xtal_ppb\":9636,\"tac\":4321,\"cell_id\":26113,\"plmns\":[[1,1,2]],"
        "\"nr_scs_khz\":0,\"nr_kssb\":0,\"nr_coreset0\":0,\"nr_ss0\":0,\"nr_ssb\":0}\n";
    CHECK(sf_obs_from_lte(&c, 5, 40, &o) == CS_OK);
    CHECK(sf_json_obs(&o, 123456, buf, sizeof(buf), &len) == CS_OK);
    CHECK(strcmp(buf, want_obs) == 0);
    CHECK(len == sizeof(want_obs) - 1U);
    CHECK(sf_json_obs(&o, 123456, buf, len, &len) == CS_ERR_SPACE); /* no room for the NUL */
    CHECK(len == 0);
    CHECK(sf_json_obs(&o, 123456, buf, 40, &len) == CS_ERR_SPACE);

    /* the longest observation fits */
    o.scan_id = UINT32_MAX;
    o.freq_khz = CS_FREQ_MAX_KHZ;
    o.cfo_hz = INT32_MIN;
    o.xtal_ppb = -50000;
    o.nplmn = 6;
    for (int i = 0; i < 6; i++) {
        o.plmn[i].mcc = 999;
        o.plmn[i].mnc = 999;
        o.plmn[i].mnc_digits = 3;
    }
    CHECK(sf_json_obs(&o, UINT64_MAX, buf, sizeof(buf), &len) == CS_OK);

    memset(&cov, 0, sizeof(cov));
    cov.scan_id = 5;
    cov.rat = CS_RAT_LTE;
    cov.start_uptime_ms = 1000;
    cov.duration_ms = 2500;
    cov.xtal_ppb = 9636;
    cov.points = 2;
    cov.cells = 1;
    cov.flags = CS_COV_XTAL_KNOWN;
    cov.rx_gain = 40;
    cov.nranges = 2;
    cov.ranges[0].lo_khz = cov.ranges[0].hi_khz = 1940000;
    cov.ranges[1].lo_khz = cov.ranges[1].hi_khz = 2140000;
    CHECK(sf_json_cov(&cov, 123500, buf, sizeof(buf), &len) == CS_OK);
    CHECK(strcmp(buf, "CSJ {\"t\":\"cov\",\"ms\":123500,\"scan_id\":5,\"rat\":\"lte\","
                      "\"ranges\":[[1940000,1940000],[2140000,2140000]],\"start_ms\":1000,\"duration_ms\":2500,"
                      "\"points\":2,\"not_tunable\":0,\"no_capture\":0,\"cells\":1,\"xtal_ppb\":9636,\"rx_gain\":40,"
                      "\"stopped_early\":false,\"table_full\":false,\"xtal_known\":true}\n") == 0);
    cov.nranges = 16;
    for (int i = 0; i < 16; i++) {
        cov.ranges[i].lo_khz = cov.ranges[i].hi_khz = CS_FREQ_MAX_KHZ;
    }
    CHECK(sf_json_cov(&cov, UINT64_MAX, buf, sizeof(buf), &len) == CS_OK);
    cov.nranges = 17;
    CHECK(sf_json_cov(&cov, 0, buf, sizeof(buf), &len) == CS_ERR_ARG);

    memset(&e, 0, sizeof(e));
    e.rat = CS_RAT_LTE;
    e.freq_khz = 2140000;
    e.pci = 101;
    e.score = 6;
    e.flags = CS_EVT_UNUSUAL;
    e.nreasons = 3;
    e.reason_mask = 7;
    e.reasons[0].code = 1;
    e.reasons[0].points = 2;
    e.reasons[0].observed = -4000;
    e.reasons[1].code = 2;
    e.reasons[1].points = 2;
    e.reasons[1].observed = 9990992;
    e.reasons[2].code = 3;
    e.reasons[2].points = 2;
    e.reasons[2].observed = 7777;
    CHECK(sf_json_event(&e, 200000, buf, sizeof(buf), &len) == CS_OK);
    CHECK(strcmp(buf, "CSJ {\"t\":\"event\",\"ms\":200000,\"rat\":\"lte\",\"freq_khz\":2140000,\"pci\":101,"
                      "\"score\":6,\"reasons\":[[1,2,-4000,0],[2,2,9990992,0],[3,2,7777,0]]}\n") == 0);
    CHECK(sf_alert_line(&e, buf, sizeof(buf), &len) == CS_OK);
    CHECK(strcmp(buf, "unusual: lte 2140.000 MHz PCI 101, score 6: new cell; new PLMN; new TAC\n") == 0);
    e.flags = 0;
    CHECK(sf_alert_line(&e, buf, sizeof(buf), &len) == CS_ERR_STATE);
    for (uint8_t code = 1; code <= CS_RSN_COUNT; code++) {
        CHECK(strcmp(sf_reason_name(code), "unknown reason") != 0);
        CHECK(strstr(sf_reason_name(code), "IMSI") == NULL);
    }
    CHECK(strcmp(sf_reason_name(0), "unknown reason") == 0);
    CHECK(strcmp(sf_reason_name(20), "unknown reason") == 0);
}

static void test_due(void)
{
    CHECK(sf_due(0, 0, false, 1000));
    CHECK(!sf_due(1999, 1000, true, 1000));
    CHECK(sf_due(2000, 1000, true, 1000));
    CHECK(sf_due(5, 1000, true, 1000));
}

static void test_seen(void)
{
    static sf_seen_t s;
    sf_lte_cell_t c = full_cell();
    cs_obs_t o, bare;
    bool send = false;
    CHECK(sf_seen_reset(&s) == CS_OK);
    CHECK(sf_obs_from_lte(&c, 1, 40, &o) == CS_OK);
    c.nprb = 0;
    CHECK(sf_obs_from_lte(&c, 1, 40, &bare) == CS_OK);

    CHECK(sf_seen_obs(&s, &o, 1000, &send) == CS_OK);
    CHECK(send);
    CHECK(sf_seen_obs(&s, &o, 2000, &send) == CS_OK);
    CHECK(!send);
    CHECK(sf_seen_obs(&s, &bare, 3000, &send) == CS_OK); /* missing detail: no change */
    CHECK(!send);
    CHECK(sf_seen_obs(&s, &o, 300999, &send) == CS_OK);
    CHECK(!send);
    CHECK(sf_seen_obs(&s, &bare, 301000, &send) == CS_OK); /* the period */
    CHECK(send);
    CHECK(sf_seen_obs(&s, &o, 302000, &send) == CS_OK); /* the details are still known */
    CHECK(!send);
    o.tac = 4322;
    CHECK(sf_seen_obs(&s, &o, 303000, &send) == CS_OK);
    CHECK(send);
    o.cell_id = 1;
    CHECK(sf_seen_obs(&s, &o, 304000, &send) == CS_OK);
    CHECK(send);
    o.plmn[0].mcc = 999;
    CHECK(sf_seen_obs(&s, &o, 305000, &send) == CS_OK);
    CHECK(send);
    o.nprb = 100;
    CHECK(sf_seen_obs(&s, &o, 306000, &send) == CS_OK);
    CHECK(send);
    o.ports = 4;
    CHECK(sf_seen_obs(&s, &o, 307000, &send) == CS_OK);
    CHECK(send);
    o.flags |= CS_OBS_BARRED;
    CHECK(sf_seen_obs(&s, &o, 308000, &send) == CS_OK);
    CHECK(send);
    o.freq_khz += 300; /* the same cell */
    CHECK(sf_seen_obs(&s, &o, 309000, &send) == CS_OK);
    CHECK(!send);
    o.freq_khz += 400; /* another */
    CHECK(sf_seen_obs(&s, &o, 310000, &send) == CS_OK);
    CHECK(send);

    /* first without, then with identity */
    CHECK(sf_seen_reset(&s) == CS_OK);
    CHECK(sf_seen_obs(&s, &bare, 1, &send) == CS_OK);
    CHECK(send);
    o.freq_khz = bare.freq_khz;
    CHECK(sf_seen_obs(&s, &o, 2, &send) == CS_OK);
    CHECK(send);

    /* full table: the one sent longest ago is forgotten */
    CHECK(sf_seen_reset(&s) == CS_OK);
    for (uint16_t i = 0; i <= SF_SEEN_MAX; i++) {
        bare.pci = i;
        CHECK(sf_seen_obs(&s, &bare, 1000U + i, &send) == CS_OK);
        CHECK(send);
    }
    bare.pci = 1;
    CHECK(sf_seen_obs(&s, &bare, 5000, &send) == CS_OK);
    CHECK(!send);
    bare.pci = 0;
    CHECK(sf_seen_obs(&s, &bare, 5000, &send) == CS_OK);
    CHECK(send);
}

static bool feed(sf_line_t *l, const char *text)
{
    bool ready = false;
    for (; *text != '\0'; text++) {
        ready = sf_line_feed(l, (unsigned char)*text) || ready;
    }
    return ready;
}

static void test_line(void)
{
    static sf_line_t l;
    char many[200];
    CHECK(sf_line_reset(&l) == CS_OK);
    CHECK(!feed(&l, "\r\n\n"));
    CHECK(feed(&l, "statux\bs\r"));
    CHECK(strcmp(l.buf, "status") == 0);
    CHECK(sf_line_feed(&l, 'x')); /* ignored while ready */
    CHECK(strcmp(l.buf, "status") == 0);
    CHECK(sf_line_reset(&l) == CS_OK);
    CHECK(!feed(&l, "junk"));
    CHECK(!sf_line_feed(&l, 0x03));
    CHECK(feed(&l, "help\n"));
    CHECK(strcmp(l.buf, "help") == 0);
    CHECK(sf_line_reset(&l) == CS_OK);
    memset(many, 'a', sizeof(many) - 2U);
    many[sizeof(many) - 2U] = '\n';
    many[sizeof(many) - 1U] = '\0';
    CHECK(!feed(&l, many)); /* too long: dropped */
    CHECK(feed(&l, "status\n"));
    CHECK(strcmp(l.buf, "status") == 0);
}

static sf_cmd_t cmd;
static bool parses(const char *line, sf_cmd_kind_t kind)
{
    return sf_cmd_parse(line, &cmd) == CS_OK && cmd.kind == kind;
}
static bool refused(const char *line)
{
    return sf_cmd_parse(line, &cmd) == CS_ERR_VALUE;
}

static void test_commands(void)
{
    static const char hex[] = "000102030405060708090a0b0c0d0e0f101112131415161718191A1B1C1D1E1F";
    char line[96];
    CHECK(parses("help", SF_CMD_HELP));
    CHECK(parses("selftest", SF_CMD_SELFTEST));
    CHECK(parses("  status  ", SF_CMD_STATUS));
    CHECK(parses("learn", SF_CMD_LEARN_SHOW));
    CHECK(parses("learn on", SF_CMD_LEARN_ON));
    CHECK(parses("learn off", SF_CMD_LEARN_OFF));
    CHECK(parses("learn accept lte 1940 37", SF_CMD_ACCEPT));
    CHECK(cmd.rat == CS_RAT_LTE && cmd.freq_khz == 1940000 && cmd.pci == 37);
    CHECK(parses("learn forget nr 1974.05 1007", SF_CMD_FORGET));
    CHECK(cmd.rat == CS_RAT_NR && cmd.freq_khz == 1974050 && cmd.pci == 1007);
    CHECK(parses("plan", SF_CMD_PLAN_SHOW));
    CHECK(parses("plan show", SF_CMD_PLAN_SHOW));
    CHECK(parses("plan add 2000 2010.5", SF_CMD_PLAN_ADD));
    CHECK(cmd.lo_khz == 2000000 && cmd.hi_khz == 2010500);
    CHECK(parses("plan reset", SF_CMD_PLAN_RESET));
    CHECK(parses("node 7", SF_CMD_NODE));
    CHECK(cmd.node_id == 7);
    CHECK(parses("node 4294967295", SF_CMD_NODE));
    CHECK(cmd.node_id == 4294967295U);
    CHECK(parses("xtal", SF_CMD_XTAL_SHOW));
    CHECK(parses("xtal set -9636", SF_CMD_XTAL_SET));
    CHECK(cmd.ppb == -9636);
    CHECK(parses("xtal set 50000", SF_CMD_XTAL_SET));
    CHECK(parses("xtal clear", SF_CMD_XTAL_CLEAR));
    (void)snprintf(line, sizeof(line), "key %s", hex);
    CHECK(parses(line, SF_CMD_KEY));
    for (int i = 0; i < 32; i++) {
        CHECK(cmd.key[i] == i);
    }
    CHECK(sf_cmd_parse("", &cmd) == CS_ERR_EMPTY);
    CHECK(sf_cmd_parse("   ", &cmd) == CS_ERR_EMPTY);
    CHECK(sf_cmd_parse(NULL, &cmd) == CS_ERR_ARG);
    line[strlen(line) - 1] = '\0'; /* 63 digits */
    CHECK(refused(line));
    line[10] = 'g';
    CHECK(refused(line));
    CHECK(cmd.key[0] == 0 && cmd.key[31] == 0);
    CHECK(refused("scan"));
    CHECK(refused("status now"));
    CHECK(refused("learn maybe"));
    CHECK(refused("learn accept gsm 900 1"));
    CHECK(refused("learn accept lte 1940 504"));
    CHECK(refused("learn accept nr 1940 1008"));
    CHECK(refused("learn accept lte -1940 1"));
    CHECK(refused("learn accept lte 1940. 1"));
    CHECK(refused("learn accept lte 1940.0001 1"));
    CHECK(refused("learn accept lte 6001 1"));
    CHECK(refused("learn accept lte 1940"));
    CHECK(refused("plan add 2000"));
    CHECK(refused("plan add 2000 x"));
    CHECK(refused("node 0"));
    CHECK(refused("node 4294967296"));
    CHECK(refused("node 7x"));
    CHECK(refused("xtal set 50001"));
    CHECK(refused("xtal set -"));
    CHECK(refused("xtal set 99999999999999999999"));
    CHECK(refused("one two three four five six seven"));
}

/* scan_run's loop as NoModem scan.c:431-462 has it, reduced to what decides where it stops: 100 kHz points, at
 * most 6 cells a point, a full table ends the call before the next point. `per[i]` cells sit on point i.
 * Returns the cells found, *highest their largest frequency, *reached whether the target's point was scanned. */
static uint32_t fake_scan(const uint8_t *per, uint32_t base, uint32_t lo, uint32_t hi, uint32_t target,
                          uint32_t *highest, bool *reached)
{
    uint32_t n = 0;
    *highest = 0;
    for (uint32_t khz = lo; khz <= hi && n < 32U; khz += 100U) {
        for (uint32_t i = 0; i < per[(khz - base) / 100U] && i < 6U && n < 32U; i++) {
            n++;
            *highest = khz;
        }
        if (khz == target) {
            *reached = true;
        }
    }
    return n;
}

/* Calls made to cover the range; *reached as above, *more: the last call still had to be resumed. */
static uint32_t scan_range(const uint8_t *per, uint32_t lo, uint32_t hi, uint32_t target, bool *reached, bool *more)
{
    uint32_t calls = 0;
    uint32_t at = lo;
    *reached = false;
    *more = true;
    while (*more && calls < SF_SCAN_CALLS_MAX) {
        uint32_t highest = 0;
        const uint32_t n = fake_scan(per, lo, at, hi, target, &highest, reached);
        uint32_t next = 0;
        calls++;
        *more = sf_scan_resume(n, 32U, highest, at, hi, &next);
        if (*more) {
            CHECK(next > at && next <= hi);
            at = next;
        }
    }
    return calls;
}

static void test_resume_after_a_full_table(void)
{
    static uint8_t per[100];
    const uint32_t lo = 1930000U;
    const uint32_t hi = 1939900U;
    const uint32_t target = 1939000U;
    bool reached = false;
    bool more = false;
    uint32_t next = 0;

    memset(per, 0, sizeof(per));
    CHECK(scan_range(per, lo, hi, target, &reached, &more) == 1U && reached && !more);

    memset(per, 6, 6); /* 36 decoys below the target */
    CHECK(scan_range(per, lo, hi, target, &reached, &more) == 2U);
    CHECK(reached && !more);

    memset(per, 6, sizeof(per)); /* decoys everywhere: bounded, and said to be incomplete */
    CHECK(scan_range(per, lo, hi, target, &reached, &more) == SF_SCAN_CALLS_MAX);
    CHECK(!reached && more);

    CHECK(!sf_scan_resume(31U, 32U, 1935000U, lo, hi, &next)); /* not full */
    CHECK(sf_scan_resume(32U, 32U, hi, lo, hi, &next) && next == hi); /* filled on the last point */
    CHECK(!sf_scan_resume(32U, 32U, lo, lo, hi, &next)); /* no progress: never loops */
    CHECK(!sf_scan_resume(32U, 32U, hi + 100U, lo, hi, &next));
    CHECK(!sf_scan_resume(32U, 32U, 1935000U, lo, hi, NULL));
}

static void test_baseline_that_cannot_be_read(void)
{
    static const cs_status_t fine[] = {CS_OK, CS_ERR_EMPTY};
    static const cs_status_t broken[] = {CS_ERR_STATE, CS_ERR_SPACE, CS_ERR_VALUE, CS_ERR_ARG};
    for (size_t i = 0; i < sizeof(fine) / sizeof(fine[0]); i++) {
        sf_baseline_t b = {false};
        sf_baseline_loaded(&b, fine[i]);
        CHECK(sf_baseline_may_autosave(&b));
    }
    for (size_t i = 0; i < sizeof(broken) / sizeof(broken[0]); i++) {
        sf_baseline_t b = {false};
        sf_baseline_loaded(&b, broken[i]);
        CHECK(!sf_baseline_may_autosave(&b)); /* the stored copy stays */
        sf_baseline_decided(&b);
        CHECK(sf_baseline_may_autosave(&b));
    }
    CHECK(!sf_baseline_may_autosave(NULL));
}

int main(void)
{
    test_map_lte();
    test_map_nr();
    test_stats();
    test_coverage();
    test_json();
    test_due();
    test_seen();
    test_line();
    test_commands();
    test_resume_after_a_full_table();
    test_baseline_that_cannot_be_read();
    printf("%d failures\n", failures);
    return failures == 0 ? 0 : 1;
}
