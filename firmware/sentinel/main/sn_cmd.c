/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Console commands (sf_console.h parses them). Nothing is echoed, so a typed key never comes back. Lines stay
 * under 160 characters: longer ones make the console writer use the heap. */
#include <string.h>

#include "esp_heap_caps.h"

#include <esp_sdr/esp_sdr.h>
#include <esp_sdr/esp_sdr_rx.h>

#include "board_xtal.h"
#include "scan.h"
#include "sdr_os.h"

#include "sf_selftest.h"
#include "sn_node.h"

#define P sdr_console_printf

static void help(void)
{
    P("selftest | status | help\n");
    P("learn [on | off | accept <lte|nr> <MHz> <pci> | forget <lte|nr> <MHz> <pci>]\n");
    P("plan [show | add <lo MHz> <hi MHz> | reset]\n");
    P("node <id> | key <64 hex> | xtal [set <ppb> | clear]\n");
}

static void selftest(const sn_node_t *n)
{
    static cs_rules_t rules;
    static cs_rules_cell_t cells[SF_SELFTEST_CELLS];

    if (n->radio_ok) {
        scan_selftest(); /* synthetic cells through the search; prints its own count of wrong ones */
    } else {
        P("selftest: cell search skipped, the radio did not start\n");
    }
    const cs_status_t mac = sf_selftest_hmac();
    const cs_status_t seq = sf_selftest_rules(&rules, cells, SF_SELFTEST_CELLS);
    P("selftest: HMAC %s (status %d), rules %s (status %d)\n", mac == CS_OK ? "ok" : "BAD", (int)mac,
      seq == CS_OK ? "ok" : "BAD", (int)seq);
}

static void show_cell(const cs_rules_cell_info_t *c)
{
    P("cell %s %lu.%03lu PCI %u %s level %d cdB seen %lu missed %lu\n", c->rat == CS_RAT_NR ? "nr" : "lte",
      (unsigned long)(c->freq_khz / 1000u), (unsigned long)(c->freq_khz % 1000u), (unsigned)c->pci,
      c->learned ? "learned" : "new", (int)c->level_cdb, (unsigned long)c->sightings,
      (unsigned long)c->misses_in_row);
    if (c->has_identity) {
        P("  PLMN %03u/%0*u TAC %u cell %lu, %u PRB, %u ports\n", (unsigned)c->plmn.mcc, (int)c->plmn.mnc_digits,
          (unsigned)c->plmn.mnc, (unsigned)c->tac, (unsigned long)c->cell_id, (unsigned)c->nprb, (unsigned)c->ports);
    }
}

static void status(const sn_node_t *n)
{
    static cs_rules_cell_info_t info;
    cs_rules_status_t st;
    uint16_t queued = 0;
    uint32_t dropped = 0;

    P("node %lu boot %lu seq %lu key %s\n", (unsigned long)n->node_id, (unsigned long)n->boot_id,
      (unsigned long)n->seq, n->have_key ? "set" : "not set");
    P("radio %s, crystal %ld ppb (%s), scans %lu, capture failures %lu\n", n->radio_ok ? "up" : "DOWN",
      (long)esp_sdr_get_freq_corr_ppb(), n->xtal_stored ? "stored" : "not set", (unsigned long)n->scans,
      (unsigned long)sn_capture_failures());
    P("heap free %u largest %u, PSRAM free %u, stack unused %u\n",
      (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
      (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
      (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM), (unsigned)uxTaskGetStackHighWaterMark(NULL));
    if (n->ring_ok && cs_ring_stats(&n->ring, &queued, &dropped) == CS_OK) {
        P("ring %u queued, %lu dropped; %lu lines not taken by the host\n", (unsigned)queued, (unsigned long)dropped,
          (unsigned long)n->lines_dropped);
    }
    if (!n->rules_ok || cs_rules_status(&n->rules, &st) != CS_OK) {
        P("rules: not running\n");
        return;
    }
    P("%s, learned for %llu s; cells %u/%u (%u in the baseline), table full %lu, events lost %lu\n",
      st.learning ? "learning" : "watching", (unsigned long long)(st.learned_ms / 1000u), (unsigned)st.cells,
      (unsigned)st.capacity, (unsigned)st.learned, (unsigned long)st.table_full, (unsigned long)st.events_dropped);
    if (!sf_baseline_may_autosave(&n->baseline)) {
        P("the stored baseline could not be read and is kept; a `learn` command replaces it\n");
    }
    for (uint16_t i = 0; i < st.cells && i < SN_RULES_CELLS; i++) {
        if (cs_rules_cell_at(&n->rules, i, &info) == CS_OK) {
            show_cell(&info);
        }
    }
}

static void learn(sn_node_t *n, const sf_cmd_t *cmd)
{
    cs_status_t st;
    if (!n->rules_ok) {
        P("learn: the rules are not running\n");
        return;
    }
    if (cmd->kind == SF_CMD_LEARN_SHOW) {
        P("%s\n", sn_learning(n) ? "learning" : "watching");
        return;
    }
    if (cmd->kind == SF_CMD_LEARN_ON || cmd->kind == SF_CMD_LEARN_OFF) {
        st = cs_rules_set_learning(&n->rules, cmd->kind == SF_CMD_LEARN_ON);
    } else if (cmd->kind == SF_CMD_ACCEPT) {
        st = cs_rules_accept(&n->rules, cmd->rat, cmd->freq_khz, cmd->pci);
    } else {
        st = cs_rules_forget(&n->rules, cmd->rat, cmd->freq_khz, cmd->pci);
    }
    if (st != CS_OK) {
        P("learn: %s (status %d)\n", st == CS_ERR_EMPTY ? "no such cell" : "failed", (int)st);
        return;
    }
    n->was_learning = sn_learning(n);
    sf_baseline_decided(&n->baseline);
    sn_save_rules(n); /* an operator's decision must survive a reset */
    P("learn: done, %s\n", n->was_learning ? "learning" : "watching");
}

static void plan_show(const sn_node_t *n)
{
    P("US discovery: 1930-1995 2110-2180 2350-2360 MHz\n");
    P("US slow, every 45 min: 1995-2020 2180-2200 2496-2690 MHz, NR n25 n66 n30 n41\n");
    for (uint8_t i = 0; i < n->nadded; i++) {
        P("added: %lu.%lu-%lu.%lu MHz\n", (unsigned long)(n->added[i].lo_khz / 1000u),
          (unsigned long)(n->added[i].lo_khz % 1000u / 100u), (unsigned long)(n->added[i].hi_khz / 1000u),
          (unsigned long)(n->added[i].hi_khz % 1000u / 100u));
    }
    P("watch list: %u frequencies\n", (unsigned)n->nwatch);
    for (uint8_t i = 0; i < n->nwatch; i++) {
        P("watch %lu.%lu\n", (unsigned long)(n->watch[i] / 1000u), (unsigned long)(n->watch[i] % 1000u / 100u));
    }
}

/* Additions last until the next reset of the board. */
static void plan(sn_node_t *n, const sf_cmd_t *cmd)
{
    cs_status_t st;
    if (cmd->kind == SF_CMD_PLAN_SHOW) {
        plan_show(n);
        return;
    }
    if (cmd->kind == SF_CMD_PLAN_RESET) {
        st = cs_plan_init(&n->plan, CS_PLAN_US);
        if (st == CS_OK) {
            n->nadded = 0;
            n->nwatch = 0;
            n->have_disc = false;
        }
        P("plan reset: status %d\n", (int)st);
        return;
    }
    st = cs_plan_add_range(&n->plan, CS_TIER_DISCOVER, cmd->lo_khz, cmd->hi_khz);
    if (st == CS_OK && n->nadded < SN_CAP_ADDED) {
        n->added[n->nadded].lo_khz = cmd->lo_khz;
        n->added[n->nadded].hi_khz = cmd->hi_khz;
        n->nadded++;
    }
    if (st == CS_OK) {
        P("plan add: added to discovery\n");
    } else if (st == CS_ERR_VALUE) {
        P("plan add: refused, phone uplink or nothing to hear there\n");
    } else {
        P("plan add: give 100 kHz steps within 1840-2780 MHz (status %d)\n", (int)st);
    }
}

static void xtal(sn_node_t *n, const sf_cmd_t *cmd)
{
    if (cmd->kind == SF_CMD_XTAL_SET) {
        if (sn_set_xtal(n, cmd->ppb)) {
            P("xtal: %ld ppb stored\n", (long)cmd->ppb);
        }
        return;
    }
    if (cmd->kind == SF_CMD_XTAL_CLEAR) {
        if (!sn_store_up() || board_xtal_clear() != 0) {
            P("xtal: NOT cleared (NVS error)\n");
            return;
        }
        n->xtal_stored = false;
        n->xtal_ppb = 0;
        sn_apply_xtal(n);
        if (cs_xtal_reset(&n->xtal_samples) != CS_OK) {
            P("xtal: samples not reset\n");
        }
        P("xtal: cleared\n");
        return;
    }
    if (n->xtal_stored) {
        P("xtal: %ld ppb (stored)\n", (long)n->xtal_ppb);
    } else {
        P("xtal: nothing stored; %u samples\n", (unsigned)n->xtal_samples.n);
    }
}

static void provision(sn_node_t *n, const sf_cmd_t *cmd)
{
    if (cmd->kind == SF_CMD_NODE) {
        if (sn_store_node_id(cmd->node_id) != CS_OK) {
            P("node: NOT stored (NVS error)\n");
            return;
        }
        n->node_id = cmd->node_id;
        P("node %lu stored\n", (unsigned long)n->node_id);
        return;
    }
    if (sn_store_key(cmd->key) != CS_OK) {
        P("key: NOT stored (NVS error)\n");
        return;
    }
    memcpy(n->key, cmd->key, sizeof(n->key));
    n->have_key = true;
    P("key stored\n");
}

static void dispatch(sn_node_t *n, const sf_cmd_t *cmd)
{
    switch (cmd->kind) {
    case SF_CMD_HELP:
        help();
        break;
    case SF_CMD_SELFTEST:
        selftest(n);
        break;
    case SF_CMD_STATUS:
        status(n);
        break;
    case SF_CMD_LEARN_SHOW:
    case SF_CMD_LEARN_ON:
    case SF_CMD_LEARN_OFF:
    case SF_CMD_ACCEPT:
    case SF_CMD_FORGET:
        learn(n, cmd);
        break;
    case SF_CMD_PLAN_SHOW:
    case SF_CMD_PLAN_ADD:
    case SF_CMD_PLAN_RESET:
        plan(n, cmd);
        break;
    case SF_CMD_NODE:
    case SF_CMD_KEY:
        provision(n, cmd);
        break;
    case SF_CMD_XTAL_SHOW:
    case SF_CMD_XTAL_SET:
    case SF_CMD_XTAL_CLEAR:
        xtal(n, cmd);
        break;
    default:
        P("unknown command\n");
        break;
    }
}

void sn_cmd_run(sn_node_t *n, const char *line)
{
    static sf_cmd_t cmd;
    const cs_status_t st = sf_cmd_parse(line, &cmd);
    if (st == CS_OK) {
        dispatch(n, &cmd);
    } else if (st != CS_ERR_EMPTY) {
        P("unknown command or bad argument; `help` lists them\n");
    }
    memset(&cmd, 0, sizeof(cmd)); /* it may hold the key */
}
