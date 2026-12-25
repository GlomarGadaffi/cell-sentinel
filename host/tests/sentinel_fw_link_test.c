/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* The firmware's logic against the real codec and rule engine: what it builds must be accepted by both.
 * Needs components cell_record and sentinel_rules. */
#include <stdio.h>
#include <string.h>

#include "../../firmware/sentinel/logic/sf_report.c"
#include "../../firmware/sentinel/logic/sf_scan.c"
#include "../../firmware/sentinel/logic/sf_selftest.c"

static int failures;
#define CHECK(c)                                                  \
    do {                                                          \
        if (!(c)) {                                               \
            failures++;                                           \
            printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c);    \
        }                                                         \
    } while (0)

static const uint8_t key[CS_KEY_LEN] = {1, 2, 3};

static bool encodes(uint8_t type, const cs_obs_t *o, const cs_coverage_t *c)
{
    static cs_record_t rec;
    static uint8_t frame[CS_FRAME_MAX];
    size_t n = 0;
    memset(&rec, 0, sizeof(rec));
    rec.hdr.type = type;
    rec.hdr.node_id = 7;
    rec.hdr.boot_id = 1;
    if (o != NULL) {
        rec.u.obs = *o;
    }
    if (c != NULL) {
        rec.u.coverage = *c;
    }
    return cs_record_encode(&rec, key, frame, sizeof(frame), &n) == CS_OK;
}

/* Every mix of awkward scanner values gives a record the codec's strict rules accept. */
static void test_mapping_is_always_encodable(void)
{
    static const int32_t nprbs[] = {0, 6, 25, 50, 100, 99};
    static const int32_t portses[] = {0, 1, 2, 3, 4};
    static const int32_t ppbs[] = {0, 9636, -50000, 50001, INT32_MIN};
    static const int32_t mccs[] = {-1, 1, 999, 1650};
    static const int32_t digits[] = {2, 3, 4};
    unsigned count = 0;
    for (size_t a = 0; a < 6; a++) {
        for (size_t b = 0; b < 5; b++) {
            for (size_t p = 0; p < 5; p++) {
                for (size_t m = 0; m < 4; m++) {
                    for (size_t d = 0; d < 3; d++) {
                        for (int layout = -1; layout <= 4; layout++) {
                            sf_lte_cell_t c;
                            cs_obs_t o;
                            memset(&c, 0, sizeof(c));
                            c.khz = 1940000;
                            c.pci = 503;
                            c.layout = layout;
                            c.nprb = nprbs[a];
                            c.ports = portses[b];
                            c.ppb = ppbs[p];
                            c.xtal_ok = true;
                            c.sib1 = true;
                            c.barred = true;
                            c.weak = true;
                            c.sib1_no_mem = true;
                            c.band = 200;
                            c.nplmn = (int32_t)m + 4;
                            for (int i = 0; i < 6; i++) {
                                c.plmn[i].mcc = mccs[m];
                                c.plmn[i].mnc = 999;
                                c.plmn[i].mnc_digits = digits[d];
                            }
                            c.tac = 0x10000U + (uint32_t)m - 1U;
                            c.cell_id = 0x0FFFFFFFU + (uint32_t)d;
                            const cs_status_t st = sf_obs_from_lte(&c, 1, 40, &o);
                            if (layout < 0 || layout > 3) {
                                CHECK(st == CS_ERR_VALUE);
                            } else {
                                CHECK(st == CS_OK && encodes(CS_REC_OBSERVATION, &o, NULL));
                                count++;
                            }
                        }
                    }
                }
            }
        }
    }
    CHECK(count == 6U * 5U * 5U * 4U * 3U * 4U);
    for (int32_t v = -2; v <= 70; v++) {
        sf_nr_cell_t c;
        cs_obs_t o;
        memset(&c, 0, sizeof(c));
        c.khz = 1974050;
        c.pci = 1;
        c.mib = true;
        c.barred = true;
        c.scs = (v % 2) != 0 ? 15 : 30;
        c.kssb = v;
        c.coreset0 = v;
        c.ss0 = v;
        c.ssb = v;
        CHECK(sf_obs_from_nr(&c, 1, 40, &o) == CS_OK && encodes(CS_REC_OBSERVATION, &o, NULL));
    }
}

static void test_coverage_is_encodable(void)
{
    static sf_cov_t c;
    cs_coverage_t r;
    CHECK(sf_cov_begin(&c, 1, CS_RAT_LTE, 1000) == CS_OK);
    for (uint32_t i = 0; i < SF_COV_PARTS; i++) {
        sf_cov_part_t p;
        memset(&p, 0, sizeof(p));
        p.range.lo_khz = p.range.hi_khz = 1930000 + i * 100;
        p.points = 1;
        p.no_capture = 1;
        CHECK(sf_cov_add(&c, &p) == CS_OK);
    }
    CHECK(sf_cov_record(&c, 0, 2000, 60000, true, 40, &r) == CS_OK);
    CHECK(encodes(CS_REC_COVERAGE, NULL, &r));
    CHECK(sf_cov_record(&c, 1, 2000, 0, false, 40, &r) == CS_OK);
    CHECK(encodes(CS_REC_COVERAGE, NULL, &r));
}

static void test_selftest(void)
{
    static cs_rules_t r;
    static cs_rules_cell_t cells[SF_SELFTEST_CELLS];
    CHECK(sf_selftest_hmac() == CS_OK);
    CHECK(sf_selftest_rules(&r, cells, SF_SELFTEST_CELLS) == CS_OK);
    CHECK(sf_selftest_rules(&r, cells, SF_SELFTEST_CELLS) == CS_OK); /* repeatable */
    CHECK(sf_selftest_rules(&r, cells, 1) == CS_ERR_ARG);
    CHECK(sf_selftest_rules(NULL, cells, SF_SELFTEST_CELLS) == CS_ERR_ARG);
}

int main(void)
{
    test_mapping_is_always_encodable();
    test_coverage_is_encodable();
    test_selftest();
    printf("%d failures\n", failures);
    return failures == 0 ? 0 : 1;
}
