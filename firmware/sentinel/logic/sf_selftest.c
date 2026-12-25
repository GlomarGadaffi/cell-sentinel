/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include <string.h>

#include "sf_selftest.h"

cs_status_t sf_selftest_hmac(void)
{
    /* RFC 4231 section 4.3, https://www.rfc-editor.org/rfc/rfc4231 */
    static const uint8_t key[4] = {'J', 'e', 'f', 'e'};
    static const char data[] = "what do ya want for nothing?";
    static const uint8_t want[CS_SHA256_LEN] = {
        0x5b, 0xdc, 0xc1, 0x46, 0xbf, 0x60, 0x75, 0x4e, 0x6a, 0x04, 0x24, 0x26, 0x08, 0x95, 0x75, 0xc7,
        0x5a, 0x00, 0x3f, 0x08, 0x9d, 0x27, 0x39, 0x83, 0x9d, 0xec, 0x58, 0xb9, 0x64, 0xec, 0x38, 0x43,
    };
    uint8_t mac[CS_SHA256_LEN];
    const cs_status_t st = cs_hmac_sha256(key, sizeof(key), (const uint8_t *)data, sizeof(data) - 1u, mac);
    if (st != CS_OK) {
        return st;
    }
    return memcmp(mac, want, sizeof(want)) == 0 ? CS_OK : CS_ERR_AUTH;
}

/* A made-up FDD cell with a MIB and no SIB1. */
static void test_cell(cs_obs_t *o, uint32_t freq_khz, uint16_t pci, uint32_t scan_id)
{
    memset(o, 0, sizeof(*o));
    o->scan_id = scan_id;
    o->freq_khz = freq_khz;
    o->pci = pci;
    o->rat = CS_RAT_LTE;
    o->flags = CS_OBS_HAS_MIB;
    o->nprb = 50;
    o->ports = 2;
    o->rx_gain = 40;
    o->signal_cdb = -5000;
}

/* One observation; *ev and *have as cs_rules_observe. */
static cs_status_t see(cs_rules_t *r, uint32_t freq_khz, uint16_t pci, uint32_t scan_id, cs_event_t *ev, bool *have)
{
    cs_obs_t o;
    test_cell(&o, freq_khz, pci, scan_id);
    return cs_rules_observe(r, &o, (uint64_t)scan_id * 1000u, ev, have);
}

cs_status_t sf_selftest_rules(cs_rules_t *r, cs_rules_cell_t *cells, uint16_t capacity)
{
    cs_rules_config_t cfg;
    cs_event_t ev;
    bool have = false;

    if (r == NULL || cells == NULL || capacity < SF_SELFTEST_CELLS) {
        return CS_ERR_ARG;
    }
    cs_status_t st = cs_rules_default_config(&cfg);
    if (st == CS_OK) {
        st = cs_rules_init(r, &cfg, cells, capacity);
    }
    if (st == CS_OK) {
        st = see(r, 1940000, 1, 1, &ev, &have);
    }
    if (st != CS_OK) {
        return st;
    }
    if (have) {
        return CS_ERR_STATE; /* learning emits nothing */
    }
    st = cs_rules_set_learning(r, false);
    if (st == CS_OK) {
        st = see(r, 2140000, 2, 2, &ev, &have);
    }
    if (st != CS_OK) {
        return st;
    }
    if (have) {
        return CS_ERR_STATE; /* one sighting of a new cell is not enough */
    }
    st = see(r, 2140000, 2, 3, &ev, &have);
    if (st != CS_OK) {
        return st;
    }
    const uint32_t new_cell = 1UL << ((uint32_t)CS_RSN_NEW_CELL - 1u);
    if (!have || ev.reason_mask != new_cell || ev.score != 2u || (ev.flags & CS_EVT_UNUSUAL) != 0u) {
        return CS_ERR_STATE;
    }
    return CS_OK;
}
